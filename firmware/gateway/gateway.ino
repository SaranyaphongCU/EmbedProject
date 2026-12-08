/**
 * MagicShelf gateway (ESP32-S3), hardened and multitasking version.
 * Updated:
 *  - Appends telemetry to "SensorLog!A2"
 *  - Reads local DHT sensor on GPIO 1 and digital LDR (DO) on GPIO 2
 *  - Disables DRV8825 motor driver outputs when idle to prevent overheating
 */

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <ArduinoOTA.h>
#include <time.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "secrets.h"  // copy secrets.h.example -> secrets.h and fill it in
#include "protocol.h"
#include "command_parse.h"
#include <AccelStepper.h>  // library: AccelStepper
#include <ESP32Servo.h>    // library: ESP32Servo
#include "capture.cpp"

#include <ESP_Google_Sheet_Client.h>
#include <DHT.h>  // library: "DHT sensor library" by Adafruit

#define QUEUE_CAPACITY 500
#define RAW_QUEUE_CAPACITY 32
#define UPLOAD_LIMIT 50
#define GATEWAY_ID_PREFIX "gw-"
#define WIFI_CONNECT_TIMEOUT_MS 20000

// ---- Local Sensors (attached directly to Gateway GPIO) ----------------------------------
#define DHT_PIN 1                       // DHT DATA pin
#define DHT_TYPE DHT22                  // เปลี่ยนเป็น DHT11 หากใช้รุ่นสีฟ้า DHT11
#define LDR_DO_PIN 2                    // LDR Digital Output (DO) pin
#define LOCAL_SENSOR_INTERVAL_MS 10000  // อ่านค่าทุก 10 วินาที

static DHT dht(DHT_PIN, DHT_TYPE);

IPAddress apIP(192, 168, 4, 1);
IPAddress apGateway(192, 168, 4, 1);
IPAddress apSubnet(255, 255, 255, 0);

const char PRIVATE_KEY[] PROGMEM = PRIVATE_KEY_PEM;
const char spreadsheetId[] = SPREADSHEET_ID;

const char *ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 0;
const int daylightOffset_sec = 0;

// A validated telemetry sample as stored in the queue (timestamp added here).
struct TelemetryRecord {
  uint32_t timestamp;  // NTP epoch at reception
  MsTelemetry t;
};

struct RawFrame {
  uint8_t len;
  uint8_t data[MS_FRAME_SIZE];
};

// ---- Motor: stepper rail (DRV8825) + book-pusher servo ----------------------------------
#define MOTOR_STEP_PIN 5
#define MOTOR_DIR_PIN 6
#define MOTOR_EN_PIN 7   // DRV8825 ENABLE, active LOW
#define SERVO_PIN 4
static const float RAIL_WIDTH_MM = 300.0f;   // usable travel
#define MOTOR_MICROSTEP 16
static const float STEPS_PER_MM = 200.0f * MOTOR_MICROSTEP / (20.0f * 2.0f);  // 200 steps/rev, GT2 20T = 40 mm/rev
static const float MOTOR_MAX_SPEED_MM_S = 40.0f;  // 3,200 steps/s (นุ่มและเงียบสนิท)
static const float MOTOR_ACCEL_MM_S2 = 20.0f;
static const float MOTOR_MAX_SPEED = MOTOR_MAX_SPEED_MM_S * STEPS_PER_MM;  // steps/s
static const float MOTOR_ACCEL = MOTOR_ACCEL_MM_S2 * STEPS_PER_MM;         // steps/s^2
static const int SERVO_REST_ANGLE = 140;
static const int SERVO_PUSH_ANGLE = 20;

static AccelStepper stepper(AccelStepper::DRIVER, MOTOR_STEP_PIN, MOTOR_DIR_PIN);
static Servo bookServo;
static QueueHandle_t motorQueue;  // one pending move (percent); extra commands are refused

static QueueHandle_t rawQueue;
static QueueHandle_t telemetryQueue;
static SemaphoreHandle_t netMutex;

// Who holds the network lock and since when, so a stalled task can say who it is waiting for.
static const char *volatile netHolder = "none";
static volatile uint32_t netHolderSince = 0;

static bool netLock(const char *who, uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    if (xSemaphoreTake(netMutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
      netHolder = who;
      netHolderSince = millis();
      return true;
    }
    uint32_t waited = millis() - t0;
    if (waited >= 3000 && (waited / 1000) % 5 == 3) {
      Serial.printf("[NET] %s waiting %lu ms for the net lock, held by %s for %lu ms\n", who,
                    (unsigned long)waited, netHolder, (unsigned long)(millis() - netHolderSince));
    }
  }
  return false;
}

static void netUnlock() {
  netHolder = "none";
  xSemaphoreGive(netMutex);
}
static MsSeqTracker seqTracker;

static volatile bool timeReady = false;
static volatile uint32_t statRxFrames = 0, statBadFrames = 0, statRawDropped = 0;
static volatile uint32_t statQueueDropped = 0, statDuplicates = 0, statRowsSent = 0, statSheetFailures = 0;

static TaskHandle_t hDecode, hSheets, hBackend, hCamera, hWeb, hMonitor, hMotor, hLocalSensor;

WebServer gwServer(8080);

static const uint8_t kNodeMacs[][6] = NODE_MAC_LIST;

GatewaySnapshot::Config snapCfg = {
    nullptr,        // deviceId, filled in setup()
    "192.168.4.2",  // camera IP on the gateway SoftAP
    8080,           // camera HTTP port
    DRIVE_FOLDER_ID,
    4UL * 1024UL * 1024UL};
GatewaySnapshot snapshotMgr(snapCfg);

void tokenStatusCallback(TokenInfo info);

// --------------------------------------------------------------------------
// Device id
// --------------------------------------------------------------------------
static char gateway_id[sizeof(GATEWAY_ID_PREFIX) + 12];

const char *getDeviceId() {
  static bool initialized = false;
  if (initialized) return gateway_id;
  uint8_t baseMac[6];
  if (esp_wifi_get_mac(WIFI_IF_STA, baseMac) == ESP_OK) {
    snprintf(gateway_id, sizeof(gateway_id), "%s%02x%02x%02x%02x%02x%02x", GATEWAY_ID_PREFIX,
             baseMac[0], baseMac[1], baseMac[2], baseMac[3], baseMac[4], baseMac[5]);
    initialized = true;
  } else {
    gateway_id[0] = '\0';
  }
  return gateway_id;
}

// --------------------------------------------------------------------------
// Wi-Fi, time, ESP-NOW, OTA setup
// --------------------------------------------------------------------------
static void setupWifi() {
  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to Wi-Fi");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
    Serial.print(".");
    delay(300);
  }
  Serial.println();

  uint8_t chan = 1;
  if (WiFi.status() == WL_CONNECTED) {
    chan = WiFi.channel();
    Serial.printf("Uplink up, IP %s, channel %d\n", WiFi.localIP().toString().c_str(), chan);
  } else {
    Serial.println("[WARN] Uplink not connected yet; starting SoftAP on channel 1");
  }

  WiFi.softAPConfig(apIP, apGateway, apSubnet);
  if (WiFi.softAP(AP_SSID, AP_PASSWORD, chan, 0, 4)) {
    Serial.print("SoftAP started, IP ");
    Serial.println(WiFi.softAPIP());
  } else {
    Serial.println("[Error] Failed to start SoftAP");
  }
}

static void onDataRecv(const uint8_t *mac, const uint8_t *data, int len) {
  statRxFrames++;
  if (data == nullptr || len <= 0 || len > (int)MS_FRAME_SIZE) {
    statBadFrames++;
    return;
  }
  bool known = false;
  for (size_t i = 0; mac != nullptr && i < sizeof(kNodeMacs) / sizeof(kNodeMacs[0]); i++) {
    if (memcmp(mac, kNodeMacs[i], 6) == 0) known = true;
  }
  if (!known) {
    statBadFrames++;
    return;
  }
  RawFrame f;
  f.len = (uint8_t)len;
  memcpy(f.data, data, len);
  if (xQueueSend(rawQueue, &f, 0) != pdTRUE) statRawDropped++;
}

static void setupESPNow() {
  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return;
  }
#if MS_ESPNOW_ENCRYPT
  esp_now_set_pmk((const uint8_t *)ESPNOW_PMK);
#endif
  for (size_t i = 0; i < sizeof(kNodeMacs) / sizeof(kNodeMacs[0]); i++) {
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, kNodeMacs[i], 6);
    peer.channel = 0;  // follow the current channel
    peer.ifidx = WIFI_IF_AP;
#if MS_ESPNOW_ENCRYPT
    peer.encrypt = true;
    memcpy(peer.lmk, ESPNOW_LMK, 16);
#else
    peer.encrypt = false;
#endif
    if (esp_now_add_peer(&peer) != ESP_OK) {
      Serial.printf("[WARN] could not add node peer %u\n", (unsigned)i);
    }
  }
  esp_now_register_recv_cb(onDataRecv);
}

static void setupOTA() {
  ArduinoOTA.setHostname("magicshelf-gateway");
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() { Serial.println("[OTA] start"); });
  ArduinoOTA.onEnd([]() { Serial.println("[OTA] done, rebooting"); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[OTA] error %u (old firmware keeps running)\n", (unsigned)e); });
  ArduinoOTA.begin();
}

// --------------------------------------------------------------------------
// Sheets helpers
// --------------------------------------------------------------------------
static void getFormattedTimeStr(uint32_t epoch, char *buf, size_t maxLen) {
  time_t raw = (time_t)epoch;
  struct tm ti;
  gmtime_r(&raw, &ti);
  strftime(buf, maxLen, "%Y-%m-%d %H:%M:%S", &ti);
}

static int getRSSI() {
  wifi_ap_record_t info;
  if (esp_wifi_sta_get_ap_info(&info) == 0) return info.rssi;
  return 0;
}

// Columns: A time, B gateway id, C node id, D gateway rssi, E node rssi,
// F-I unchanged placeholders (0), J raw JSON, K temperature, L humidity, M distance,
// N smoke, O ldr, P status_flags.
static void addTelemetryRow(FirebaseJson &valueRange, int rowIndex, const TelemetryRecord &r, int gateway_rssi) {
  char path[32];
  char timeStr[25];
  getFormattedTimeStr(r.timestamp, timeStr, sizeof(timeStr));
  const MsTelemetry &t = r.t;

  char tStr[16], hStr[16], dStr[16];
  if (t.status_flags & MS_FLAG_DHT_FAIL) {
    strcpy(tStr, "null");
    strcpy(hStr, "null");
  } else {
    snprintf(tStr, sizeof(tStr), "%.1f", t.temperature);
    snprintf(hStr, sizeof(hStr), "%.1f", t.humidity);
  }
  if (t.status_flags & MS_FLAG_DIST_FAIL) strcpy(dStr, "null");
  else snprintf(dStr, sizeof(dStr), "%.1f", t.distance);

  char rawJson[256];
  snprintf(rawJson, sizeof(rawJson),
           "{\"gw\":\"%s\",\"node\":\"%s\",\"gw_rssi\":%d,\"node_rssi\":%d,\"t\":%s,\"h\":%s,\"d\":%s,\"smoke\":%u,\"ldr\":%u,\"flags\":%u}",
           getDeviceId(), t.node_id, gateway_rssi, t.node_rssi, tStr, hStr, dStr,
           (unsigned)t.smoke, (unsigned)t.ldr, (unsigned)t.status_flags);

  auto setField = [&](int col, const char *val) {
    snprintf(path, sizeof(path), "values/[%d]/[%d]", rowIndex, col);
    valueRange.set(path, val);
  };
  auto setFieldNum = [&](int col, double val) {
    snprintf(path, sizeof(path), "values/[%d]/[%d]", rowIndex, col);
    valueRange.set(path, val);
  };

  setField(0, timeStr);
  setField(1, getDeviceId());
  setField(2, t.node_id);
  setFieldNum(3, gateway_rssi);
  setFieldNum(4, t.node_rssi);
  setFieldNum(5, 0);
  setFieldNum(6, 0);
  setFieldNum(7, 0);
  setFieldNum(8, 0);
  setField(9, rawJson);
  if (t.status_flags & MS_FLAG_DHT_FAIL) {
    setField(10, "");
    setField(11, "");
  } else {
    setFieldNum(10, t.temperature);
    setFieldNum(11, t.humidity);
  }
  if (t.status_flags & MS_FLAG_DIST_FAIL) setField(12, "");
  else setFieldNum(12, t.distance);
  setFieldNum(13, t.smoke);
  setFieldNum(14, t.ldr);
  setFieldNum(15, t.status_flags);
}

// --------------------------------------------------------------------------
// Backend polling
// --------------------------------------------------------------------------
static bool fetchCommandJson(String &payload) {
  if (strlen(FIREBASE_COMMAND_URL) == 0 || WiFi.status() != WL_CONNECTED || !timeReady) return false;

  WiFiClientSecure client;
  msUseVerifiedTls(client);

  HTTPClient https;
  https.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  https.setTimeout(5000);
  if (!https.begin(client, FIREBASE_COMMAND_URL)) {
    Serial.println("[CMD] HTTPS begin failed");
    return false;
  }
  int httpCode = https.GET();
  if (httpCode != 200) {
    Serial.printf("[CMD] HTTP error: %d (%s)\n", httpCode, httpCode < 0 ? HTTPClient::errorToString(httpCode).c_str() : "status");
    https.end();
    return false;
  }
  payload = https.getString();
  https.end();
  return true;
}

static void setupMotor() {
  stepper.setEnablePin(MOTOR_EN_PIN);
  stepper.setPinsInverted(true, false, true);  // enable pin active LOW
  stepper.setMinPulseWidth(5);                  // DRV8825 needs >= 1.9 us; 5 us as in the motor test
  stepper.setMaxSpeed(MOTOR_MAX_SPEED);
  stepper.setAcceleration(MOTOR_ACCEL);
  stepper.setCurrentPosition(0);                // the carriage must be at the home end at power-up
  stepper.disableOutputs();                     // ปิดไฟมอเตอร์ทันทีตอนเปิดเครื่องเพื่อกันร้อน
  bookServo.attach(SERVO_PIN);
  bookServo.write(SERVO_REST_ANGLE);
  motorQueue = xQueueCreate(1, sizeof(float));
}

static void onMoveCommand(float percent) {
  if (xQueueSend(motorQueue, &percent, 0) == pdTRUE) {
    Serial.printf("[CMD] move -> %.1f %% queued for the motor\n", percent);
  } else {
    Serial.printf("[CMD] move -> %.1f %% dropped: the motor is still busy with the previous move\n", percent);
  }
}

// --------------------------------------------------------------------------
// Tasks
// --------------------------------------------------------------------------
static void taskDecode(void *) {
  RawFrame f;
  for (;;) {
    if (xQueueReceive(rawQueue, &f, portMAX_DELAY) != pdTRUE) continue;
    TelemetryRecord rec;
    uint16_t seq = 0;
    MsDecodeResult res = ms_decode(f.data, f.len, &rec.t, &seq);
    if (res != MS_DECODE_OK) {
      statBadFrames++;
      Serial.printf("[RX] dropped frame (decode error %d, len %u)\n", (int)res, (unsigned)f.len);
      continue;
    }
    if (ms_seq_check(&seqTracker, rec.t.node_id, seq) == MS_SEQ_DUPLICATE) {
      statDuplicates++;
      continue;
    }
    rec.timestamp = timeReady ? (uint32_t)time(nullptr) : 0;
    if (xQueueSend(telemetryQueue, &rec, 0) != pdTRUE) {
      statQueueDropped++;
      Serial.println("[RX] telemetry queue full, sample dropped");
    }
  }
}

// อ่านค่าเซ็นเซอร์ DHT (GPIO 1) และ LDR DO (GPIO 2) ที่ต่อตรงกับ Gateway
static void taskLocalSensor(void *) {
  pinMode(LDR_DO_PIN, INPUT);
  dht.begin();

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(LOCAL_SENSOR_INTERVAL_MS));

    float h = dht.readHumidity();
    float t = dht.readTemperature();
    // โมดูล LDR DO: LOW (0) = มีแสงสว่าง, HIGH (1) = มืด
    // เก็บค่า 1 เมื่อมีแสง และ 0 เมื่อมืด (หากต้องการค่าดิบตรงข้ามให้แก้เป็น digitalRead(LDR_DO_PIN))
    uint16_t ldrState = (digitalRead(LDR_DO_PIN) == LOW) ? 1 : 0;

    TelemetryRecord rec = {};
    rec.timestamp = timeReady ? (uint32_t)time(nullptr) : 0;
    strncpy(rec.t.node_id, "gw-local", sizeof(rec.t.node_id) - 1);
    rec.t.node_rssi = 0;
    rec.t.distance = 0.0f;
    rec.t.smoke = 0;
    rec.t.ldr = ldrState;
    rec.t.status_flags = 0;

    if (isnan(t) || isnan(h)) {
      rec.t.temperature = 0.0f;
      rec.t.humidity = 0.0f;
      rec.t.status_flags |= MS_FLAG_DHT_FAIL;
      Serial.printf("[SENSOR] DHT read failed | LDR(DO)=%u\n", ldrState);
    } else {
      rec.t.temperature = t;
      rec.t.humidity = h;
      Serial.printf("[SENSOR] T=%.1f C | H=%.1f %% | LDR(DO)=%u\n", t, h, ldrState);
    }

    if (xQueueSend(telemetryQueue, &rec, 0) != pdTRUE) {
      statQueueDropped++;
      Serial.println("[SENSOR] telemetry queue full, sample dropped");
    }
  }
}

static void taskSheets(void *) {
  static TelemetryRecord pending[UPLOAD_LIMIT];  // kept until the append succeeds
  int pendingCount = 0;
  bool sheetsReady = false;
  TickType_t last = xTaskGetTickCount();
  TickType_t lastBatch = last;

  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
    if (!timeReady) continue;
    if (!snapshotMgr.hasFrame() && netLock("sheets-ready", 2000)) {
      sheetsReady = GSheet.ready();
      netUnlock();
    }
    if ((TickType_t)(xTaskGetTickCount() - lastBatch) < pdMS_TO_TICKS(60000)) continue;
    lastBatch = xTaskGetTickCount();

    while (pendingCount < UPLOAD_LIMIT && xQueueReceive(telemetryQueue, &pending[pendingCount], 0) == pdPASS) {
      if (pending[pendingCount].timestamp == 0) pending[pendingCount].timestamp = (uint32_t)time(nullptr);
      pendingCount++;
    }
    if (pendingCount == 0) continue;

    if (!netLock("sheets-append", 30000)) continue;
    bool ok = false;
    if (sheetsReady && GSheet.ready()) {
      FirebaseJson response, valueRange;
      int rssi = getRSSI();
      for (int i = 0; i < pendingCount; i++) addTelemetryRow(valueRange, i, pending[i], rssi);
      ok = GSheet.values.append(&response, spreadsheetId, "SensorLog!A2", &valueRange);
      if (!ok) Serial.println(GSheet.errorReason());
    }
    netUnlock();

    if (ok) {
      statRowsSent += pendingCount;
      Serial.printf("[SHEETS] appended %d row(s)\n", pendingCount);
      pendingCount = 0;
    } else {
      statSheetFailures++;
      Serial.printf("[SHEETS] append failed, keeping %d row(s) for the next round\n", pendingCount);
    }
  }
}

static const uint32_t COMMAND_POLL_MS = 1800;
static uint64_t lastProcessedTimestamp = 0;
static bool commandBaselineSet = false;

static void taskBackend(void *) {
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(COMMAND_POLL_MS));

    String payload;
    bool got = false;
    if (!snapshotMgr.hasFrame() && netLock("command", 8000)) {
      got = fetchCommandJson(payload);
      netUnlock();
    }
    if (!got) continue;

    MsCommand cmd;
    int parsed = ms_parse_command(payload.c_str(), &cmd);
    if (parsed == MS_CMD_PARSE_EMPTY) {
      commandBaselineSet = true;
      continue;
    }
    if (parsed != MS_CMD_PARSE_OK) {
      Serial.printf("[CMD] unrecognised command document (%u bytes), ignored\n", (unsigned)payload.length());
      continue;
    }
    if (!commandBaselineSet) {
      lastProcessedTimestamp = cmd.timestamp;
      commandBaselineSet = true;
      Serial.printf("[CMD] boot: ignoring the command already stored (ts %llu)\n", (unsigned long long)cmd.timestamp);
      continue;
    }
    if (cmd.timestamp == lastProcessedTimestamp) continue;
    lastProcessedTimestamp = cmd.timestamp;

    if (cmd.action == MS_CMD_CAPTURE) {
      bool triggered = snapshotMgr.triggerCamera();
      Serial.printf("[CMD] capture (ts %llu): camera trigger %s\n", (unsigned long long)cmd.timestamp,
                    triggered ? "OK" : "FAILED (busy or camera unreachable)");
    } else if (cmd.action == MS_CMD_MOVE) {
      onMoveCommand(cmd.percent);
    }
  }
}

static void motorMoveTo(long target) {
  stepper.moveTo(target);
  uint32_t burstStart = millis();
  while (stepper.distanceToGo() != 0) {
    stepper.run();
    if (millis() - burstStart >= 20) {
      vTaskDelay(1);
      burstStart = millis();
    }
  }
}

static void taskMotor(void *) {
  for (;;) {
    float percent = 0.0f;
    if (xQueueReceive(motorQueue, &percent, portMAX_DELAY) != pdTRUE) continue;

    long steps = ms_percent_to_steps(percent, RAIL_WIDTH_MM, STEPS_PER_MM);
    Serial.printf("[MOTOR] %.1f %% -> %ld steps (%.1f mm)\n", percent, steps, steps / STEPS_PER_MM);
    uint32_t t0 = millis();

    stepper.enableOutputs();           // จ่ายไฟเข้ามอเตอร์ก่อนเริ่มวิ่ง
    vTaskDelay(pdMS_TO_TICKS(10));     // รอ 10 ms ให้ไดรเวอร์พร้อม

    motorMoveTo(steps);
    vTaskDelay(pdMS_TO_TICKS(300));
    bookServo.write(SERVO_PUSH_ANGLE);
    vTaskDelay(pdMS_TO_TICKS(800));
    bookServo.write(SERVO_REST_ANGLE);
    vTaskDelay(pdMS_TO_TICKS(500));
    motorMoveTo(0);

    stepper.disableOutputs();          // ตัดไฟเข้ามอเตอร์ทันทีเมื่อกลับถึงตำแหน่ง 0

    Serial.printf("[MOTOR] done in %lu ms, position %ld\n", (unsigned long)(millis() - t0), stepper.currentPosition());
  }
}

static void taskCamera(void *) {
  for (;;) {
    if (!snapshotMgr.hasFrame() || !timeReady) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    bool uploaded = false;
    Serial.printf("[SNAP] frame ready (%u bytes), starting Drive upload; heap %u psram %u\n",
                  (unsigned)snapshotMgr.frameSize(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    for (int attempt = 1; attempt <= 3 && !uploaded; attempt++) {
      uint32_t waitStart = millis();
      if (!netLock("camera", 30000)) {
        Serial.printf("[SNAP] attempt %d: net mutex not free after 30 s (sheets/backend holding it?)\n", attempt);
        continue;
      }
      Serial.printf("[SNAP] attempt %d: got net mutex after %lu ms\n", attempt, (unsigned long)(millis() - waitStart));
      uploaded = snapshotMgr.uploadToDrive();
      netUnlock();
      Serial.printf("[SNAP] Drive upload attempt %d %s (%u bytes)\n", attempt,
                    uploaded ? "OK" : "FAILED", (unsigned)snapshotMgr.frameSize());
      if (!uploaded) vTaskDelay(pdMS_TO_TICKS(2000));
    }
    snapshotMgr.releaseUploaded();
  }
}

static void taskWeb(void *) {
  for (;;) {
    gwServer.handleClient();
    ArduinoOTA.handle();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

static void logStack(const char *name, TaskHandle_t h) {
  Serial.printf("  %-8s stack free min: %u bytes\n", name, (unsigned)(uxTaskGetStackHighWaterMark(h) * sizeof(StackType_t)));
}

static void taskMonitor(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(30000));
    Serial.println("[MON] ---");
    logStack("decode", hDecode);
    logStack("sheets", hSheets);
    logStack("backend", hBackend);
    logStack("camera", hCamera);
    logStack("web", hWeb);
    logStack("monitor", hMonitor);
    logStack("motor", hMotor);
    logStack("sensor", hLocalSensor);
    Serial.printf("[MON] heap free %u (min %u) | rawQ %u telemQ %u | rx %u bad %u dup %u rawDrop %u qDrop %u | rows %u sheetFail %u\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                  (unsigned)uxQueueMessagesWaiting(rawQueue), (unsigned)uxQueueMessagesWaiting(telemetryQueue),
                  (unsigned)statRxFrames, (unsigned)statBadFrames, (unsigned)statDuplicates,
                  (unsigned)statRawDropped, (unsigned)statQueueDropped,
                  (unsigned)statRowsSent, (unsigned)statSheetFailures);
  }
}

// --------------------------------------------------------------------------
// Arduino entry points
// --------------------------------------------------------------------------
void tokenStatusCallback(TokenInfo info) {
  GSheet.printf("Token info: type = %s, status = %s\n", GSheet.getTokenType(info).c_str(), GSheet.getTokenStatus(info).c_str());
  if (info.status == token_status_error) {
    GSheet.printf("Token error: %s\n", GSheet.getTokenError(info).c_str());
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println();

  ms_seq_init(&seqTracker);
  rawQueue = xQueueCreate(RAW_QUEUE_CAPACITY, sizeof(RawFrame));
  telemetryQueue = xQueueCreate(QUEUE_CAPACITY, sizeof(TelemetryRecord));
  netMutex = xSemaphoreCreateMutex();
  if (!rawQueue || !telemetryQueue || !netMutex) {
    Serial.println("[FATAL] could not allocate queues; restarting");
    delay(1000);
    ESP.restart();
  }

  setupMotor();
  setupWifi();
  setupESPNow();
  setupOTA();

  snapCfg.deviceId = getDeviceId();
  snapshotMgr.attachRoutes(gwServer, "/upload", "/trigger-snapshot");
  gwServer.begin();

  GSheet.setTokenCallback(tokenStatusCallback);
  GSheet.setPrerefreshSeconds(10 * 60);
  GSheet.begin(CLIENT_EMAIL, PROJECT_ID, PRIVATE_KEY);

  xTaskCreatePinnedToCore(taskDecode, "decode", 4096, nullptr, 5, &hDecode, 1);
  xTaskCreatePinnedToCore(taskWeb, "web", 8192, nullptr, 4, &hWeb, 1);
  xTaskCreatePinnedToCore(taskSheets, "sheets", 16384, nullptr, 3, &hSheets, 1);
  xTaskCreatePinnedToCore(taskBackend, "backend", 12288, nullptr, 3, &hBackend, 1);
  xTaskCreatePinnedToCore(taskCamera, "camera", 12288, nullptr, 2, &hCamera, 1);
  xTaskCreatePinnedToCore(taskMonitor, "monitor", 4096, nullptr, 1, &hMonitor, 1);
  xTaskCreatePinnedToCore(taskMotor, "motor", 4096, nullptr, 2, &hMotor, 1);
  xTaskCreatePinnedToCore(taskLocalSensor, "sensor", 4096, nullptr, 3, &hLocalSensor, 1);

  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
}

void loop() {
  static unsigned long lastCheck = 0;
  if (!timeReady && time(nullptr) > 1000000000L) {
    timeReady = true;
    Serial.println("Time synchronised");
  }
  if (millis() - lastCheck > 15000) {
    lastCheck = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }
  vTaskDelay(pdMS_TO_TICKS(500));
}