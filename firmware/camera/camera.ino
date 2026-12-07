// MagicShelf camera (AI-Thinker ESP32-CAM), hardened version of camera_v1.
//
// Joins the gateway's access point, waits for the gateway to call /snapshot, takes a
// picture, converts it to JPEG, base64-encodes it and POSTs it to the gateway's /upload.
//
// Changes from camera_v1: Wi-Fi password and shared token moved to secrets.h; /snapshot
// and the upload carry/require the X-MS-Token header; Wi-Fi connect has a timeout and
// reconnects; a failed camera init no longer leaves the board unreachable (OTA still
// works); ArduinoOTA with a password. The unused Espressif CameraWebServer files
// (app_httpd.cpp, camera_index.h) are left out because startCameraServer() was already
// commented out.
//
// STATUS: not compiled or run on a board (written without hardware).
// Target: arduino-esp32 2.0.x. For OTA use a partition scheme with two app slots; the
// "Huge APP" scheme has none.

#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include <mbedtls/base64.h>
#include <vector>

#define CAMERA_MODEL_AI_THINKER
#include "camera_class.h"
#include "secrets.h"   // copy secrets.h.example -> secrets.h and fill it in
#include "protocol.h"  // for ms_token_ok()

static const char *GATEWAY_HOST = "192.168.4.1";  // gateway SoftAP IP
static const uint16_t GATEWAY_PORT = 8080;
static const uint16_t CAM_HTTP_PORT = 8080;
static const int JPEG_QUALITY = 40;  // fmt2jpg quality, higher = better (see camera_class.h)
static const unsigned long WIFI_TIMEOUT_MS = 30000;

Camera cam;
WebServer camServer(CAM_HTTP_PORT);

volatile bool snapshotRequested = false;
bool captureInProgress = false;
bool cameraOk = false;

static bool connectWifi(unsigned long timeoutMs) {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.begin(AP_SSID, AP_PASSWORD);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
    delay(200);
  }
  return WiFi.status() == WL_CONNECTED;
}

bool pushJpegToGateway(const char *host, uint16_t port, const JpegFrame &frame) {
  if (!frame.ok || !frame.data || frame.len == 0) return false;
  if (!connectWifi(8000)) return false;

  size_t b64Needed = 0;
  mbedtls_base64_encode(nullptr, 0, &b64Needed, frame.data, frame.len);
  if (b64Needed == 0) return false;

  std::vector<unsigned char> b64Buf(b64Needed + 1, 0);
  size_t b64Len = 0;
  if (mbedtls_base64_encode(b64Buf.data(), b64Buf.size(), &b64Len, frame.data, frame.len) != 0) {
    return false;
  }

  WiFiClient client;
  client.setTimeout(10000);
  if (!client.connect(host, port)) {
    Serial.println("[NET] Failed to connect to gateway");
    return false;
  }

  client.print("POST /upload HTTP/1.1\r\n");
  client.print("Host: ");
  client.print(host);
  client.print("\r\nX-MS-Token: ");
  client.print(DEVICE_TOKEN);
  client.print("\r\nContent-Type: text/plain\r\nContent-Length: ");
  client.print(b64Len);
  client.print("\r\nConnection: close\r\n\r\n");

  size_t sent = 0;
  while (sent < b64Len) {
    size_t chunk = (b64Len - sent < 1460) ? (b64Len - sent) : 1460;
    size_t written = client.write(b64Buf.data() + sent, chunk);
    if (written == 0) {
      Serial.println("[NET] Base64 write stall");
      client.stop();
      return false;
    }
    sent += written;
  }

  client.flush();

  unsigned long waitStart = millis();
  while (!client.available() && (millis() - waitStart) < 5000) {
    delay(10);
  }
  String statusLine = client.readStringUntil('\n');
  client.stop();

  Serial.printf("[NET] Gateway response: %s (b64 %u bytes)\n", statusLine.c_str(), static_cast<unsigned>(b64Len));
  // "HTTP/1.1 200 OK": check the status code field, not any "200" in the line.
  return statusLine.startsWith("HTTP/1.1 200") || statusLine.startsWith("HTTP/1.0 200");
}

void executeOnDemandSnapshot() {
  if (captureInProgress) return;
  captureInProgress = true;

  int64_t t0 = esp_timer_get_time();
  JpegFrame frame = cam.captureSnapshot(JPEG_QUALITY);
  int64_t t1 = esp_timer_get_time();

  if (!frame.ok || !frame.data || frame.len == 0) {
    Serial.printf("[CAM] Capture failed after %lld ms\n", (t1 - t0) / 1000);
    frame.release();
    captureInProgress = false;
    return;
  }

  Serial.printf("[CAM] Captured in %lld ms (%u bytes)\n", (t1 - t0) / 1000, static_cast<unsigned>(frame.len));

  bool ok = pushJpegToGateway(GATEWAY_HOST, GATEWAY_PORT, frame);
  Serial.printf("[CAM] Upload %s\n", ok ? "OK" : "FAILED");

  frame.release();
  captureInProgress = false;
}

static bool authorized() {
  return ms_token_ok(camServer.header("X-MS-Token").c_str(), DEVICE_TOKEN) != 0;
}

void handleTrigger() {
  if (!authorized()) {
    camServer.send(401, "application/json", "{\"status\":\"unauthorized\"}");
    return;
  }
  if (!cameraOk) {
    camServer.send(503, "application/json", "{\"status\":\"camera_unavailable\"}");
    return;
  }
  if (captureInProgress || snapshotRequested) {
    camServer.send(409, "application/json", "{\"status\":\"busy\"}");
    return;
  }
  snapshotRequested = true;
  camServer.send(202, "application/json", "{\"status\":\"triggered\"}");
}

void handleStatus() {
  if (!authorized()) {
    camServer.send(401, "application/json", "{\"status\":\"unauthorized\"}");
    return;
  }
  String json = String("{\"busy\":") + (captureInProgress ? "true" : "false") +
                ",\"camera\":" + (cameraOk ? "true" : "false") +
                ",\"ip\":\"" + WiFi.localIP().toString() +
                "\",\"rssi\":" + String(WiFi.RSSI()) + "}";
  camServer.send(200, "application/json", json);
}

void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);
  Serial.println();

  cameraOk = cam.begin();
  if (cameraOk) {
    Serial.println("\nCamera initialized");
  } else {
    // Stay on the network so the board can still be reached and re-flashed over OTA.
    Serial.println("\nCamera initialization failed; running without camera");
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  if (!connectWifi(WIFI_TIMEOUT_MS)) {
    Serial.println("[NET] Gateway Wi-Fi not found; restarting");
    delay(500);
    ESP.restart();
  }
  Serial.print("[NET] Camera IP: ");
  Serial.println(WiFi.localIP());

  ArduinoOTA.setHostname("magicshelf-camera");
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() { Serial.println("[OTA] start"); });
  ArduinoOTA.onEnd([]() { Serial.println("[OTA] done, rebooting"); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[OTA] error %u (old firmware keeps running)\n", (unsigned)e); });
  ArduinoOTA.begin();

  const char *headerKeys[] = {"X-MS-Token"};
  camServer.collectHeaders(headerKeys, 1);
  camServer.on("/snapshot", HTTP_ANY, handleTrigger);
  camServer.on("/status", HTTP_GET, handleStatus);
  camServer.begin();

  if (cameraOk) {
    // Warm-up frame: the first capture after init is slow and often poor.
    int64_t t0 = esp_timer_get_time();
    JpegFrame frame = cam.captureSnapshot(JPEG_QUALITY);
    int64_t t1 = esp_timer_get_time();
    frame.release();
    Serial.printf("frame latency %lld ms\n", (t1 - t0) / 1000);
  }
}

void loop() {
  ArduinoOTA.handle();
  camServer.handleClient();

  if (snapshotRequested) {
    snapshotRequested = false;
    executeOnDemandSnapshot();
  }

  delay(5);
}
