#pragma once
// Camera snapshot relay for the gateway: receives a base64 JPEG from the ESP32-CAM
// on /upload, keeps it in PSRAM, and uploads it to Google Drive through the Apps
// Script web app. Requires secrets.h (BACKEND_URL, GAS_API_SECRET, DEVICE_TOKEN).
//
// Changes from gateway_v1: secrets moved to secrets.h; endpoints require the
// X-MS-Token header; TLS certificates are verified (certificate bundle instead of
// setInsecure); the unused service-account JWT code was removed; the frame buffer
// is guarded by a mutex because /upload (web task) and the Drive upload (camera
// task) now run in different FreeRTOS tasks.

#include <Arduino.h>
#include <WebServer.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include <mbedtls/base64.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "secrets.h"
#include "protocol.h"

#if ESP_ARDUINO_VERSION_MAJOR >= 3
#error "This sketch targets arduino-esp32 2.0.x (setCACertBundle and the ESP-NOW callback signature differ in 3.x)."
#endif

// Root-CA bundle that arduino-esp32 2.0.x links into libmbedtls (CONFIG_MBEDTLS_CERTIFICATE_BUNDLE,
// full bundle, about 64 KB of flash). The symbol name was found by linking against core 2.0.17;
// the "_binary_data_cert_x509_crt_bundle_bin_start" name from the README is for PlatformIO only.
extern const uint8_t rootca_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");

// Verifies the server certificate chain. The certificate time check needs NTP, which
// gateway.ino waits for before any task makes an HTTPS call.
static inline void msUseVerifiedTls(WiFiClientSecure &client) {
  client.setCACertBundle(rootca_crt_bundle_start);
}

// Upload-path trace: every line carries uptime, free internal heap and free PSRAM, so a stall
// shows which step it stopped at and whether memory ran out. Set MS_UPL_DEBUG 0 to silence.
#ifndef MS_UPL_DEBUG
#define MS_UPL_DEBUG 1
#endif
#if MS_UPL_DEBUG
#define UPL_LOG(fmt, ...) \
  Serial.printf("[UPL %lu ms | heap %u psram %u] " fmt "\n", (unsigned long)millis(), \
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(), ##__VA_ARGS__)
#else
#define UPL_LOG(fmt, ...) ((void)0)
#endif

class GatewaySnapshot {
 public:
  struct Config {
    const char *deviceId;
    const char *cameraIp;
    uint16_t cameraPort;
    const char *driveFolderId;
    size_t maxJpegBytes;
  };

  explicit GatewaySnapshot(const Config &cfg) : cfg_(cfg) {
    frameMutex_ = xSemaphoreCreateMutex();
  }

  ~GatewaySnapshot() {
    release();
  }

  GatewaySnapshot(const GatewaySnapshot &) = delete;
  GatewaySnapshot &operator=(const GatewaySnapshot &) = delete;

  void attachRoutes(WebServer &server,
                    const char *uploadPath = "/upload",
                    const char *triggerPath = "/trigger-snapshot") {
    const char *headerKeys[] = {"Content-Length", "X-MS-Token"};
    server.collectHeaders(headerKeys, 2);

    server.on(uploadPath, HTTP_POST, [this, &server]() { this->handleUpload(server); });
    server.on(triggerPath, HTTP_ANY, [this, &server]() { this->handleTriggerRequest(server); });
  }

  bool triggerCamera() {
    if (ready_ || uploading_) {
      return false;
    }
    String url = String("http://") + cfg_.cameraIp + ":" + String(cfg_.cameraPort) + "/snapshot";
    HTTPClient http;
    http.setTimeout(5000);
    if (!http.begin(url)) {
      return false;
    }
    http.addHeader("X-MS-Token", DEVICE_TOKEN);
    UPL_LOG("trigger: GET camera %s:%u/snapshot", cfg_.cameraIp, (unsigned)cfg_.cameraPort);
    int code = http.GET();
    http.end();
    UPL_LOG("trigger: camera answered %d (%s)", code, code > 0 ? "ok" : HTTPClient::errorToString(code).c_str());
    return (code == 200 || code == 202);
  }

  bool hasFrame() const {
    return ready_ && !uploading_ && (buf_ != nullptr) && (len_ > 0);
  }

  size_t frameSize() const {
    return len_;
  }

  uint32_t capturedAt() const {
    return capturedAt_;
  }

  // Uploads the held frame. The frame stays in memory so the caller may retry;
  // call release() when done (or after the last attempt).
  bool uploadToDrive() {
    if (xSemaphoreTake(frameMutex_, pdMS_TO_TICKS(2000)) != pdTRUE) return false;
    if (!hasFrame()) {
      xSemaphoreGive(frameMutex_);
      return false;
    }
    uploading_ = true;

    // 1. Base64-encode the JPEG into PSRAM.
    UPL_LOG("drive: start, jpeg %u bytes", (unsigned)len_);
    size_t b64Len = 0;
    mbedtls_base64_encode(NULL, 0, &b64Len, buf_, len_);
    uint8_t *b64Buf = (uint8_t *)ps_malloc(b64Len);
    if (!b64Buf) b64Buf = (uint8_t *)malloc(b64Len);
    bool encoded = b64Buf && mbedtls_base64_encode(b64Buf, b64Len, &b64Len, buf_, len_) == 0;
    uint32_t stamp = capturedAt_;
    encodedGen_ = gen_;
    uploading_ = false;
    xSemaphoreGive(frameMutex_);

    UPL_LOG("drive: base64 %s, %u bytes (malloc %s)", encoded ? "ok" : "FAILED", (unsigned)b64Len,
            b64Buf ? "ok" : "NULL");
    if (!encoded) {
      Serial.println("[GDRIVE] Base64 malloc/encode failed");
      free(b64Buf);
      return false;
    }

    // 2. แยก Host และ Path จาก BACKEND_URL เพื่อส่ง HTTP POST แบบแบ่งก้อน 4 KB (ป้องกัน Error -3)
    char fileName[64];
    snprintf(fileName, sizeof(fileName), "%s_snap_%lu.jpg",
             (cfg_.deviceId && cfg_.deviceId[0]) ? cfg_.deviceId : "gw",
             static_cast<unsigned long>(stamp));

    String fullUrl = String(BACKEND_URL) + "?token=" + GAS_API_SECRET + "&filename=" + fileName;
    String host = "script.google.com";
    String path = fullUrl;
    int schemeIdx = fullUrl.indexOf("://");
    if (schemeIdx >= 0) {
      int pathIdx = fullUrl.indexOf('/', schemeIdx + 3);
      if (pathIdx > 0) {
        host = fullUrl.substring(schemeIdx + 3, pathIdx);
        path = fullUrl.substring(pathIdx);
      }
    }

    WiFiClientSecure client;
    msUseVerifiedTls(client);
    client.setHandshakeTimeout(30);
    client.setTimeout(30000);

    UPL_LOG("drive: POST start (chunked TLS send %u bytes to %s)", (unsigned)b64Len, host.c_str());
    uint32_t postStart = millis();

    if (!client.connect(host.c_str(), 443)) {
      Serial.println("[GDRIVE] TLS connect failed");
      free(b64Buf);
      return false;
    }

    // ส่ง HTTP Headers
    client.print("POST " + path + " HTTP/1.1\r\n");
    client.print("Host: " + host + "\r\n");
    client.print("Content-Type: text/plain\r\n");
    client.print("Content-Length: " + String(b64Len) + "\r\n");
    client.print("Connection: close\r\n\r\n");

    // ส่งข้อมูล Base64 ทีละ 4,096 bytes เพื่อไม่ให้ TLS/TCP Buffer ล้น
    size_t sent = 0;
    const size_t chunkSize = 4096;
    bool writeOk = true;
    while (sent < b64Len) {
      size_t toSend = (b64Len - sent > chunkSize) ? chunkSize : (b64Len - sent);
      size_t written = client.write(b64Buf + sent, toSend);
      if (written == 0) {
        writeOk = false;
        break;
      }
      sent += written;
      delay(1);
    }
    free(b64Buf);

    if (!writeOk || sent != b64Len) {
      UPL_LOG("drive: chunked write failed at %u / %u bytes", (unsigned)sent, (unsigned)b64Len);
      client.stop();
      return false;
    }

    // อ่าน Status Line และ Headers ตอบกลับจาก Google Apps Script
    int httpCode = 0;
    String location = "";
    String respBody = "";
    uint32_t waitStart = millis();
    while (client.connected() && !client.available() && (millis() - waitStart < 30000)) {
      delay(10);
    }

    if (client.available()) {
      String statusLine = client.readStringUntil('\n');
      int sp1 = statusLine.indexOf(' ');
      if (sp1 > 0) httpCode = statusLine.substring(sp1 + 1, sp1 + 4).toInt();

      while (client.connected() || client.available()) {
        String line = client.readStringUntil('\n');
        line.trim();
        if (line.length() == 0) break;  // จบส่วน Header
        if (line.startsWith("Location:") || line.startsWith("location:")) {
          location = line.substring(9);
          location.trim();
        }
      }
      while (client.available()) {
        respBody += (char)client.read();
      }
    }
    client.stop();

    UPL_LOG("drive: POST returned %d after %lu ms, redirect %s", httpCode,
            (unsigned long)(millis() - postStart), location.length() ? "yes" : "no");

    // ตาม Redirect 302 ของ Apps Script ด้วย GET เพื่ออ่านผลลัพธ์ JSON
    if (httpCode >= 301 && httpCode <= 308 && location.length() > 0) {
      WiFiClientSecure client2;
      msUseVerifiedTls(client2);
      client2.setHandshakeTimeout(30);
      HTTPClient http2;
      http2.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
      http2.setTimeout(30000);
      if (http2.begin(client2, location)) {
        uint32_t getStart = millis();
        int code2 = http2.GET();
        String body2 = http2.getString();
        http2.end();
        UPL_LOG("drive: result GET returned %d after %lu ms, body %u bytes", code2,
                (unsigned long)(millis() - getStart), (unsigned)body2.length());
        Serial.printf("[GDRIVE] File=%s | Status=%d | Body=%.200s\n", fileName, code2, body2.c_str());
        if (code2 == 200) return body2.indexOf("\"status\":\"ok\"") >= 0;
      }
      Serial.println("[GDRIVE] WARNING: result unreadable after redirect; treating the accepted POST as success");
      return true;
    }

    Serial.printf("[GDRIVE] File=%s | Status=%d | Body=%.200s\n", fileName, httpCode, respBody.c_str());
    if (httpCode == 200 && respBody.indexOf("\"status\":\"ok\"") >= 0) return true;
    if (httpCode == 302) return true;
    return false;
  }

  // Frees the frame that the last uploadToDrive() call encoded, unless a newer
  // frame arrived while the upload was running (that one is kept for the next round).
  void releaseUploaded() {
    if (frameMutex_ && xSemaphoreTake(frameMutex_, pdMS_TO_TICKS(2000)) != pdTRUE) return;
    if (gen_ == encodedGen_) {
      if (buf_ != nullptr) free(buf_);
      buf_ = nullptr;
      len_ = 0;
      capturedAt_ = 0;
      ready_ = false;
    }
    if (frameMutex_) xSemaphoreGive(frameMutex_);
  }

  void release() {
    if (frameMutex_ && xSemaphoreTake(frameMutex_, pdMS_TO_TICKS(2000)) != pdTRUE) return;
    if (buf_ != nullptr) {
      free(buf_);
      buf_ = nullptr;
    }
    len_ = 0;
    capturedAt_ = 0;
    ready_ = false;
    if (frameMutex_) xSemaphoreGive(frameMutex_);
  }

 private:
  Config cfg_;
  uint8_t *buf_ = nullptr;
  size_t len_ = 0;
  uint32_t capturedAt_ = 0;
  volatile bool ready_ = false;
  volatile bool uploading_ = false;
  uint32_t gen_ = 0;         // bumped for every stored frame
  uint32_t encodedGen_ = 0;  // generation of the frame the last upload encoded
  SemaphoreHandle_t frameMutex_ = nullptr;

  static bool isValidJpeg(const uint8_t *data, size_t len) {
    if (!data || len < 4) return false;
    if (!(data[0] == 0xFF && data[1] == 0xD8)) return false;

    // Check last 16 bytes for FF D9 (handles occasional trailing padding)
    size_t searchStart = (len > 16) ? (len - 16) : 2;
    for (size_t i = len - 1; i > searchStart; --i) {
      if (data[i - 1] == 0xFF && data[i] == 0xD9) {
        return true;
      }
    }
    return false;
  }

  static bool authorized(WebServer &server) {
    String token = server.header("X-MS-Token");
    return ms_token_ok(token.c_str(), DEVICE_TOKEN) != 0;
  }

  void handleTriggerRequest(WebServer &server) {
    if (!authorized(server)) {
      server.send(401, "application/json", "{\"status\":\"unauthorized\"}");
      return;
    }
    if (ready_ || uploading_) {
      server.send(409, "application/json", "{\"status\":\"pending_upload\"}");
      return;
    }
    if (triggerCamera()) {
      server.send(202, "application/json", "{\"status\":\"triggered\"}");
    } else {
      server.send(502, "application/json", "{\"status\":\"camera_unreachable\"}");
    }
  }

  void handleUpload(WebServer &server) {
    UPL_LOG("rx: /upload request from %s", server.client().remoteIP().toString().c_str());
    // The token is checked before the body is looked at.
    if (!authorized(server)) {
      UPL_LOG("rx: REJECT 401 bad/missing token");
      server.send(401, "text/plain", "unauthorized");
      return;
    }
    if (uploading_) {
      UPL_LOG("rx: REJECT 409 previous frame still uploading (ready=%d)", (int)ready_);
      server.send(409, "text/plain", "busy");
      return;
    }

    size_t contentLen = static_cast<size_t>(server.header("Content-Length").toInt());
    UPL_LOG("rx: token ok, Content-Length %u (max %u)", (unsigned)contentLen, (unsigned)(cfg_.maxJpegBytes * 2));
    if (contentLen > cfg_.maxJpegBytes * 2) {
      UPL_LOG("rx: REJECT 413 payload too large");
      server.send(413, "text/plain", "Payload too large");
      return;
    }
    uint32_t bodyStart = millis();
    String b64Body = server.arg("plain");
    UPL_LOG("rx: body via arg(plain) %u of %u bytes (%lu ms)", (unsigned)b64Body.length(), (unsigned)contentLen,
            (unsigned long)(millis() - bodyStart));

    // Fallback: if WebServer didn't populate "plain", read full body from client
    if (b64Body.length() == 0 && contentLen > 0) {
      UPL_LOG("rx: arg(plain) empty, reading %u bytes straight from the socket", (unsigned)contentLen);
      WiFiClient client = server.client();
      b64Body.reserve(contentLen);
      size_t readSoFar = 0;
      unsigned long startMs = millis();
      while (readSoFar < contentLen && (millis() - startMs) < 10000) {
        if (client.available()) {
          char c = static_cast<char>(client.read());
          b64Body += c;
          readSoFar++;
          startMs = millis();
        } else if (!client.connected()) {
          break;
        } else {
          delay(1);
        }
      }
    }

    size_t b64Len = b64Body.length();
    if (b64Len == 0 || b64Len > (cfg_.maxJpegBytes * 2)) {
      UPL_LOG("rx: REJECT 400 bad payload length %u (expected %u)", (unsigned)b64Len, (unsigned)contentLen);
      server.send(400, "text/plain", "Invalid base64 payload length");
      return;
    }

    // Query required decoded byte size first
    size_t decodedMaxLen = 0;
    const auto *srcPtr = reinterpret_cast<const unsigned char *>(b64Body.c_str());
    int preRet = mbedtls_base64_decode(nullptr, 0, &decodedMaxLen, srcPtr, b64Len);
    if (preRet != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL || decodedMaxLen == 0 || decodedMaxLen > cfg_.maxJpegBytes) {
      UPL_LOG("rx: REJECT 400 base64 size check (ret=%d, decoded %u, max %u)", preRet, (unsigned)decodedMaxLen,
              (unsigned)cfg_.maxJpegBytes);
      server.send(400, "text/plain", "Invalid base64 size");
      return;
    }

    uint8_t *psramBuf = static_cast<uint8_t *>(ps_malloc(decodedMaxLen));
    UPL_LOG("rx: ps_malloc(%u) %s", (unsigned)decodedMaxLen, psramBuf ? "ok" : "FAILED (PSRAM off or full?)");
    if (!psramBuf) {
      server.send(507, "text/plain", "PSRAM allocation failed");
      return;
    }

    size_t actualLen = 0;
    int decRet = mbedtls_base64_decode(psramBuf, decodedMaxLen, &actualLen, srcPtr, b64Len);
    // Free b64Body early to reclaim heap before JPEG check & upload
    b64Body = "";

    if (decRet != 0 || actualLen == 0 || !isValidJpeg(psramBuf, actualLen)) {
      free(psramBuf);
      Serial.printf("[CAM-RX] Base64 decode/JPEG check failed (ret=%d, len=%u)\n",
                    decRet, static_cast<unsigned>(actualLen));
      server.send(422, "text/plain", "Invalid JPEG after base64 decode");
      return;
    }

    // Swap the new frame in under the lock; a newer frame replaces an unsent one.
    if (xSemaphoreTake(frameMutex_, pdMS_TO_TICKS(2000)) != pdTRUE) {
      free(psramBuf);
      server.send(503, "text/plain", "busy");
      return;
    }
    if (buf_ != nullptr) free(buf_);
    buf_ = psramBuf;
    len_ = actualLen;
    capturedAt_ = static_cast<uint32_t>(time(nullptr));
    gen_++;
    ready_ = true;
    xSemaphoreGive(frameMutex_);

    UPL_LOG("rx: frame stored, %u bytes JPEG, gen %u -> camera task will upload it", (unsigned)actualLen,
            (unsigned)gen_);
    server.send(200, "text/plain", "OK");
    UPL_LOG("rx: replied 200 to camera");
  }
};
