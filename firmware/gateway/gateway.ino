/**
 * MagicShelf gateway (ESP32-S3), hardened and multitasking version.
 *
 * Derived from the gateway_v1 sketch, which is based on the "append values to
 * spreadsheet" example of ESP-Google-Sheet-Client by K. Suwatchai (Mobizt),
 * Copyright (c) 2023 mobizt, https://github.com/mobizt/ESP-Google-Sheet-Client
 * (MIT). The ESP-NOW and Wi-Fi code follows Espressif's arduino-esp32 examples.
 *
 * STATUS: written without access to the hardware. It has NOT been compiled or run
 * on a board. Host-side checks cover protocol.h only (firmware/tests).
 *
 * Target: arduino-esp32 2.0.x, ESP32-S3 with PSRAM, partition scheme with two app
 * slots (e.g. "Default 4MB with spiffs") so OTA works.
 *
 * What runs where (FreeRTOS):
 *   ESP-NOW callback   copies the raw frame into rawQueue (no parsing, never blocks)
 *   taskDecode         CRC/version check, drops retries, stamps NTP time -> telemetryQueue
 *   taskSheets         every 60 s appends up to 50 rows to Google Sheets; rows stay
 *                      queued until the append succeeds (store-and-forward)
 *   taskBackend        every 1.8 s reads command.json from Firebase RTDB (capture / move)
 *   taskCamera         uploads a received snapshot to Drive (3 attempts)
 *   taskWeb            WebServer on :8080 (/upload, /trigger-snapshot) and ArduinoOTA
 *   taskMonitor        every 30 s logs stack high-water marks, heap and counters
 * netMutex serialises everything that opens a TLS connection: two concurrent TLS
 * sessions do not fit in the ESP32's heap.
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

#define QUEUE_CAPACITY 500
#define RAW_QUEUE_CAPACITY 32
#define UPLOAD_LIMIT 50
#define GATEWAY_ID_PREFIX "gw-"
#define WIFI_CONNECT_TIMEOUT_MS 20000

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
// Stepper pins, DRV8825 settings and speeds come from the verified motor test on main
// (stepper_motor.ino). The servo was on GPIO6 in the reference sketch, but GPIO6 is the stepper
// DIR pin there, so the servo moved to GPIO4. Rail geometry (GT2 20T, 300 mm) from the reference.
#define MOTOR_STEP_PIN 5
#define MOTOR_DIR_PIN 6
#define MOTOR_EN_PIN 7   // DRV8825 ENABLE, active LOW
#define SERVO_PIN 4
static const float RAIL_WIDTH_MM = 300.0f;   // usable travel
// Microstepping set on the DRV8825 M0/M1/M2 pins: 1 = full step (all LOW), 2, 4, 8, 16, 32. Change only this
// number when the jumpers change; the steps per mm, the speed and the acceleration all follow from it.
#define MOTOR_MICROSTEP 1
static const float STEPS_PER_MM = 200.0f * MOTOR_MICROSTEP / (20.0f * 2.0f);  // 200 steps/rev, GT2 20T = 40 mm/rev
// Speed and acceleration are kept in mm/s so the carriage moves the same whatever the microstepping.
// 20 mm/s and 10 mm/s^2 equal the 1600 steps/s and 800 steps/s^2 of the motor test at 1/16 (80 steps/mm).
static const float MOTOR_MAX_SPEED_MM_S = 20.0f;
static const float MOTOR_ACCEL_MM_S2 = 10.0f;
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

static TaskHandle_t hDecode, hSheets, hBackend, hCamera, hWeb, hMonitor, hMotor;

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

  // Do not block boot when the uplink is down: the SoftAP, ESP-NOW and the queue
  // must still start, and the uplink keeps reconnecting in the background.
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
  // Runs in the Wi-Fi task, not in an ISR: use the plain queue call, never block.
  statRxFrames++;
  if (data == nullptr || len <= 0 || len > (int)MS_FRAME_SIZE) {
    statBadFrames++;
    return;
  }
  // The stack delivers frames from any sender, so the allow-list is enforced here.
  // This is a filter, not authentication (MAC addresses can be spoofed); the
  // encryption key and the CRC are what protect the data.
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
  // Only nodes on the allow-list are accepted; with encryption on, each needs the LMK.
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
// A value whose sensor failed (flag set) is null in the raw JSON and an empty cell in
// K-M; it is never written as 0.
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
// GET <db>/command.json from Firebase Realtime Database. Returns true with the body on HTTP 200.
static bool fetchCommandJson(String &payload) {
  if (strlen(FIREBASE_COMMAND_URL) == 0 || WiFi.status() != WL_CONNECTED || !timeReady) return false;

  WiFiClientSecure client;
  msUseVerifiedTls(client);

  HTTPClient https;
  https.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);  // a GET may follow redirects safely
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
  stepper.setPinsInverted(false, false, true);  // enable pin active LOW
  stepper.setMinPulseWidth(5);                  // DRV8825 needs >= 1.9 us; 5 us as in the motor test
  stepper.setMaxSpeed(MOTOR_MAX_SPEED);
  stepper.setAcceleration(MOTOR_ACCEL);
  stepper.setCurrentPosition(0);                // the carriage must be at the home end at power-up
  stepper.enableOutputs();
  bookServo.attach(SERVO_PIN);
  bookServo.write(SERVO_REST_ANGLE);
  motorQueue = xQueueCreate(1, sizeof(float));
}

// Called from the command task: hands the move to the motor task and returns at once.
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
      statDuplicates++;  // the node retried after a failed callback; already stored
      continue;
    }
    rec.timestamp = timeReady ? (uint32_t)time(nullptr) : 0;
    if (xQueueSend(telemetryQueue, &rec, 0) != pdTRUE) {
      statQueueDropped++;
      Serial.println("[RX] telemetry queue full, sample dropped");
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
    // ESP-Google-Sheet-Client does its authentication inside ready(), which must be
    // called repeatedly (v1 called it on every loop pass), so poll it every second
    // and only send a batch once a minute.
    vTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
    if (!timeReady) continue;
    // A captured frame waiting for Drive gets the lock first: these polls (priority 3) would otherwise
    // keep retaking it and starve the camera task (priority 2).
    if (!snapshotMgr.hasFrame() && netLock("sheets-ready", 2000)) {
      sheetsReady = GSheet.ready();
      netUnlock();
    }
    if ((TickType_t)(xTaskGetTickCount() - lastBatch) < pdMS_TO_TICKS(60000)) continue;
    lastBatch = xTaskGetTickCount();

    // Top up the pending batch from the queue; rows stay in `pending` on failure.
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
      ok = GSheet.values.append(&response, spreadsheetId, "RawSensors!A2", &valueRange);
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

// Command poll (Firebase RTDB). A command is acted on once: its timestamp is remembered the
// moment it is read, and the command already stored at boot is only recorded, never run.
static const uint32_t COMMAND_POLL_MS = 1800;
static uint64_t lastProcessedTimestamp = 0;
static bool commandBaselineSet = false;

static void taskBackend(void *) {
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(COMMAND_POLL_MS));

    // A frame waiting for Drive gets the net lock first (see taskCamera).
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
      commandBaselineSet = true;  // nothing stored yet; the next command is a new one
      continue;
    }
    if (parsed != MS_CMD_PARSE_OK) {
      Serial.printf("[CMD] unrecognised command document (%u bytes), ignored\n", (unsigned)payload.length());
      continue;
    }
    if (!commandBaselineSet) {
      lastProcessedTimestamp = cmd.timestamp;  // stale command left over from before boot
      commandBaselineSet = true;
      Serial.printf("[CMD] boot: ignoring the command already stored (ts %llu)\n", (unsigned long long)cmd.timestamp);
      continue;
    }
    if (cmd.timestamp == lastProcessedTimestamp) continue;
    lastProcessedTimestamp = cmd.timestamp;  // before acting, so a slow action is never repeated

    if (cmd.action == MS_CMD_CAPTURE) {
      bool triggered = snapshotMgr.triggerCamera();
      Serial.printf("[CMD] capture (ts %llu): camera trigger %s\n", (unsigned long long)cmd.timestamp,
                    triggered ? "OK" : "FAILED (busy or camera unreachable)");
    } else if (cmd.action == MS_CMD_MOVE) {
      onMoveCommand(cmd.percent);
    }
  }
}

// AccelStepper needs run() called far more often than once per millisecond, so a move is a
// busy loop. It gives the CPU back for one tick every 20 ms so lower-priority tasks still run.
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

// Move to the book, push it out with the servo, return to the start (the reference sequence).
static void taskMotor(void *) {
  for (;;) {
    float percent = 0.0f;
    if (xQueueReceive(motorQueue, &percent, portMAX_DELAY) != pdTRUE) continue;

    long steps = ms_percent_to_steps(percent, RAIL_WIDTH_MM, STEPS_PER_MM);
    Serial.printf("[MOTOR] %.1f %% -> %ld steps (%.1f mm)\n", percent, steps, steps / STEPS_PER_MM);
    uint32_t t0 = millis();

    motorMoveTo(steps);
    vTaskDelay(pdMS_TO_TICKS(300));
    bookServo.write(SERVO_PUSH_ANGLE);
    vTaskDelay(pdMS_TO_TICKS(800));
    bookServo.write(SERVO_REST_ANGLE);
    vTaskDelay(pdMS_TO_TICKS(500));
    motorMoveTo(0);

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

  // Tasks that talk to the internet wait for time (TLS certificate checks need it).
  // Core 1 runs the application; the Wi-Fi stack lives on core 0.
  xTaskCreatePinnedToCore(taskDecode, "decode", 4096, nullptr, 5, &hDecode, 1);
  xTaskCreatePinnedToCore(taskWeb, "web", 8192, nullptr, 4, &hWeb, 1);
  xTaskCreatePinnedToCore(taskSheets, "sheets", 16384, nullptr, 3, &hSheets, 1);
  xTaskCreatePinnedToCore(taskBackend, "backend", 12288, nullptr, 3, &hBackend, 1);
  xTaskCreatePinnedToCore(taskCamera, "camera", 12288, nullptr, 2, &hCamera, 1);
  xTaskCreatePinnedToCore(taskMonitor, "monitor", 4096, nullptr, 1, &hMonitor, 1);
  xTaskCreatePinnedToCore(taskMotor, "motor", 4096, nullptr, 2, &hMotor, 1);

  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
}

void loop() {
  // Application work happens in the tasks above. loop() only watches for NTP so the
  // tasks that need a valid clock can start, and gives the uplink a nudge if it dropped.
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
