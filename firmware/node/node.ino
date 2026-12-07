// MagicShelf sensor node (ESP32), hardened version of sensor_v1.
//
// Reads DHT22 (temperature, humidity), HC-SR04 (distance, interrupt-driven) and two
// analog sensors (smoke on GPIO34, LDR digital on GPIO23) every 10 s and sends one framed,
// CRC-protected packet to the gateway over ESP-NOW.
//
// Changes from sensor_v1:
//  - unicast to the gateway MAC (found by scanning for the gateway SSID) instead of
//    broadcast, so the link can be encrypted (ESP-NOW cannot encrypt broadcast);
//  - versioned frame with sequence number and CRC16 (protocol.h); a failed send is
//    retried up to 3 times with the same sequence number, and the gateway drops the
//    duplicate if the first attempt actually arrived;
//  - HC-SR04 echo timed by a pin-change interrupt (ultrasonic_isr.h) instead of the
//    blocking pulseIn() (up to 30 ms);
//  - a DHT22 failure is reported with status flags instead of silently skipping the cycle;
//  - smoke and LDR readings added;
//  - after 5 failed cycles the node scans again, in case the gateway changed channel;
//  - OTA update window: press BOOT (GPIO0) during the 4 s after reset.
//
// STATUS: not compiled or run on a board (written without hardware).
// Target: arduino-esp32 2.0.x (the send-callback signature differs in 3.x).
// Libraries: "DHT sensor library" (Adafruit) + "Adafruit Unified Sensor".

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <ArduinoOTA.h>
#include <DHT.h>

#include "secrets.h"  // copy secrets.h.example -> secrets.h and fill it in
#include "protocol.h"
#include "ultrasonic_isr.h"

#if ESP_ARDUINO_VERSION_MAJOR >= 3
#error "This sketch targets arduino-esp32 2.0.x."
#endif

// ---- pins ----
#define DHTPIN 4
#define DHTTYPE DHT22
#define TRIG_PIN 5
#define ECHO_PIN 17
#define SMOKE_PIN 34  // ADC1: usable while Wi-Fi is on
#define LDR_PIN 23    // LM393 LDR module DO (digital)
#define BOOT_PIN 0

// ---- timing ----
#define SAMPLE_INTERVAL_MS 10000UL
#define SCAN_RETRY_DELAY_MS 5000UL
#define SEND_ATTEMPTS 3
#define SEND_WAIT_MS 200
#define CYCLES_BEFORE_RESCAN 5
#define OTA_PROMPT_MS 4000UL
#define OTA_WINDOW_MS (5UL * 60UL * 1000UL)

DHT dht(DHTPIN, DHTTYPE);
UltrasonicIsr ultrasonic(TRIG_PIN, ECHO_PIN);

static uint8_t gatewayMac[6] = {0};
static int activeChannel = 1;
static uint16_t seqNo = 0;
static int failedCycles = 0;

static volatile bool sendDone = false;
static volatile bool sendOk = false;

// ---------------------------------------------------------------------------
// OTA window (no ESP-NOW running): join the gateway's AP and wait for an upload.
// GPIO0 low at reset would put the chip into the ROM serial bootloader, so the
// button is read for a few seconds AFTER the program has started.
// ---------------------------------------------------------------------------
static void runOtaWindow() {
  Serial.println("[OTA] BOOT pressed: joining the gateway AP for 5 minutes");
  WiFi.mode(WIFI_STA);
  WiFi.begin(AP_SSID, AP_PASSWORD);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000UL) delay(200);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[OTA] could not join the AP; resuming normal operation");
    ESP.restart();
  }
  Serial.printf("[OTA] ready at %s\n", WiFi.localIP().toString().c_str());

  ArduinoOTA.setHostname("magicshelf-node");
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onEnd([]() { Serial.println("[OTA] done, rebooting"); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[OTA] error %u (old firmware keeps running)\n", (unsigned)e); });
  ArduinoOTA.begin();

  start = millis();
  while (millis() - start < OTA_WINDOW_MS) {
    ArduinoOTA.handle();
    delay(5);
  }
  Serial.println("[OTA] window closed");
  ESP.restart();
}

static void maybeEnterOta() {
  pinMode(BOOT_PIN, INPUT_PULLUP);
  Serial.println("Press BOOT now to open the OTA update window...");
  unsigned long start = millis();
  while (millis() - start < OTA_PROMPT_MS) {
    if (digitalRead(BOOT_PIN) == LOW) runOtaWindow();  // never returns
    delay(20);
  }
}

// ---------------------------------------------------------------------------
// Link setup
// ---------------------------------------------------------------------------
static bool resolveGateway(int &outChannel, uint8_t *outMac) {
  Serial.printf("Scanning for SSID \"%s\"...\n", AP_SSID);
  int n = WiFi.scanNetworks();
  if (n <= 0) {
    WiFi.scanDelete();
    return false;
  }
  int bestRssi = -127;
  bool matched = false;
  for (int i = 0; i < n; ++i) {
    if (WiFi.SSID(i) != AP_SSID) continue;
    int rssi = WiFi.RSSI(i);
    if (!matched || rssi > bestRssi) {
      uint8_t *bssid = WiFi.BSSID(i);
      if (bssid == nullptr) continue;
      matched = true;
      bestRssi = rssi;
      outChannel = WiFi.channel(i);
      memcpy(outMac, bssid, 6);
    }
  }
  WiFi.scanDelete();
  return matched;
}

static void onDataSent(const uint8_t *mac, esp_now_send_status_t status) {
  sendOk = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}

// Finds the gateway and locks the radio to its channel.
static void findGateway() {
  unsigned attempt = 0;
  while (!resolveGateway(activeChannel, gatewayMac)) {
    Serial.printf("[Info] gateway not found (attempt %u); retrying in %lu s\n", ++attempt, SCAN_RETRY_DELAY_MS / 1000);
    delay(SCAN_RETRY_DELAY_MS);
  }
  Serial.printf("Gateway on channel %d, MAC %02X:%02X:%02X:%02X:%02X:%02X\n", activeChannel,
                gatewayMac[0], gatewayMac[1], gatewayMac[2], gatewayMac[3], gatewayMac[4], gatewayMac[5]);

  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(activeChannel, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);
}

// (Re)registers the gateway as the ESP-NOW peer. ESP-NOW must already be initialised
// and, when encryption is on, the PMK set.
static void registerPeer() {
  esp_now_del_peer(gatewayMac);  // harmless if it was not registered
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, gatewayMac, 6);
  peer.channel = activeChannel;
  peer.ifidx = WIFI_IF_STA;
#if MS_ESPNOW_ENCRYPT
  peer.encrypt = true;
  memcpy(peer.lmk, ESPNOW_LMK, 16);
#else
  peer.encrypt = false;
#endif
  if (esp_now_add_peer(&peer) != ESP_OK) {
    Serial.println("[Error] failed to add the gateway as ESP-NOW peer");
  }
}

// ---------------------------------------------------------------------------
// Sampling and sending
// ---------------------------------------------------------------------------
static uint16_t readAdcAveraged(uint8_t pin) {
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogRead(pin);
  return (uint16_t)(sum / 8);
}

static bool sendWithRetry(const uint8_t *frame, size_t len) {
  for (int attempt = 1; attempt <= SEND_ATTEMPTS; attempt++) {
    sendDone = false;
    sendOk = false;
    if (esp_now_send(gatewayMac, frame, len) == ESP_OK) {
      unsigned long start = millis();
      while (!sendDone && millis() - start < SEND_WAIT_MS) delay(2);
      if (sendDone && sendOk) return true;
    }
    Serial.printf("[Warn] send attempt %d/%d failed\n", attempt, SEND_ATTEMPTS);
    delay(50 * attempt);
  }
  return false;
}

static void sampleAndSend() {
  // Measure the distance FIRST and let it finish before the DHT22 read. The DHT library
  // disables interrupts for several ms while it clocks in its bits; an echo edge arriving in
  // that window is serviced late or merged with the other edge, which gave -1 / bogus values.
  ultrasonic.trigger();
  float distance = -1.0f;
  unsigned long waitStart = millis();
  while (!ultrasonic.poll(&distance) && millis() - waitStart < 100) delay(1);

  float humidity = dht.readHumidity();
  float temperature = dht.readTemperature();
  uint16_t smoke = readAdcAveraged(SMOKE_PIN);
  uint16_t ldr = digitalRead(LDR_PIN) ? 1 : 0;  // 1 = DO high (usually dark; set threshold with the module pot)
  Serial.printf("[US] distance %.1f cm\n", distance);

  MsTelemetry t;
  memset(&t, 0, sizeof(t));
  snprintf(t.node_id, sizeof(t.node_id), "%s", NODE_ID);
  t.node_rssi = 0;  // the gateway does not get a node-side RSSI from this sketch
  t.smoke = smoke;
  t.ldr = ldr;

  if (isnan(humidity) || isnan(temperature)) {
    t.status_flags |= MS_FLAG_DHT_FAIL;
    t.temperature = NAN;
    t.humidity = NAN;
    Serial.println("[Error] DHT22 read failed; reporting the fault in status_flags");
  } else {
    t.temperature = temperature;
    t.humidity = humidity;
  }
  if (distance < 0) {
    t.status_flags |= MS_FLAG_DIST_FAIL;
    t.distance = -1.0f;
  } else {
    t.distance = distance;
  }

  uint8_t frame[MS_FRAME_SIZE];
  size_t len = ms_encode(&t, seqNo, frame, sizeof(frame));
  Serial.printf("seq %u | T %.1f C | H %.1f %% | D %.1f cm | smoke %u | ldr %u | flags 0x%02X\n",
                (unsigned)seqNo, t.temperature, t.humidity, t.distance, (unsigned)smoke, (unsigned)ldr,
                (unsigned)t.status_flags);

  if (len != 0 && sendWithRetry(frame, len)) {
    failedCycles = 0;
  } else {
    failedCycles++;
    Serial.printf("[Error] sample not delivered (%d cycle(s) in a row)\n", failedCycles);
  }
  seqNo++;  // advance after the cycle so retries of one sample share a number
}

void setup() {
  Serial.begin(115200);
  delay(200);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  {
    uint8_t m[6];
    WiFi.macAddress(m);
    Serial.printf("Node MAC %02X:%02X:%02X:%02X:%02X:%02X\n", m[0], m[1], m[2], m[3], m[4], m[5]);
    Serial.printf("Paste into gateway/secrets.h:\n#define NODE_MAC_LIST { {0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X} }\n",
                  m[0], m[1], m[2], m[3], m[4], m[5]);
  }

  maybeEnterOta();

  pinMode(SMOKE_PIN, INPUT);
  pinMode(LDR_PIN, INPUT);
  dht.begin();
  ultrasonic.begin();
  seqNo = (uint16_t)esp_random();  // a reboot should not repeat a recent number

  findGateway();

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed; restarting");
    delay(1000);
    ESP.restart();
  }
#if MS_ESPNOW_ENCRYPT
  esp_now_set_pmk((const uint8_t *)ESPNOW_PMK);
#endif
  esp_now_register_send_cb(onDataSent);
  registerPeer();
}

void loop() {
  static unsigned long lastSample = 0;
  if (millis() - lastSample >= SAMPLE_INTERVAL_MS) {
    lastSample = millis();
    sampleAndSend();

    if (failedCycles >= CYCLES_BEFORE_RESCAN) {
      Serial.println("[Info] link looks lost; scanning for the gateway again");
      findGateway();
      registerPeer();
      failedCycles = 0;
    }
  }
  delay(10);
}
