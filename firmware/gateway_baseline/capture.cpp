#pragma once
// BASELINE copy of gateway_v1 capture code; secrets come from secrets.h.
#include "secrets.h"

#include <Arduino.h>
#include <WebServer.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include <vector>
#include <mbedtls/pk.h>
#include <mbedtls/md.h>
#include <mbedtls/base64.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>

static const char* GAS_WEBAPP_URL = BACKEND_URL;
static const char* GAS_API_SECRET_STR = GAS_API_SECRET;

class GatewaySnapshot {
public:
  struct Config {
    const char* clientEmail;
    const char* privateKeyPem;
    const char* deviceId;
    const char* cameraIp;
    uint16_t cameraPort = 8080;
    const char* driveFolderId = "";
    size_t maxJpegBytes = 4UL * 1024UL * 1024UL;

    Config() = default;

    Config(const char* email,
           const char* keyPem,
           const char* devId,
           const char* camIp = "192.168.4.2",
           uint16_t camPort = 8080,
           const char* folderId = "",
           size_t maxBytes = 4UL * 1024UL * 1024UL)
      : clientEmail(email),
        privateKeyPem(keyPem),
        deviceId(devId),
        cameraIp(camIp),
        cameraPort(camPort),
        driveFolderId(folderId),
        maxJpegBytes(maxBytes) {}
  };

  explicit GatewaySnapshot(const Config& cfg)
    : cfg_(cfg) {}

  ~GatewaySnapshot() {
    release();
  }

  GatewaySnapshot(const GatewaySnapshot&) = delete;
  GatewaySnapshot& operator=(const GatewaySnapshot&) = delete;

  void attachRoutes(WebServer& server,
                    const char* uploadPath = "/upload",
                    const char* triggerPath = "/trigger-snapshot") {
    const char* headerKeys[] = { "Content-Length" };
    server.collectHeaders(headerKeys, 1);

    server.on(uploadPath, HTTP_POST, [this, &server]() {
      this->handleUpload(server);
    });

    server.on(triggerPath, HTTP_ANY, [this, &server]() {
      this->handleTriggerRequest(server);
    });
  }

  bool triggerCamera() {
    if (ready_) {
      return false;
    }
    String url = String("http://") + cfg_.cameraIp + ":" + String(cfg_.cameraPort) + "/snapshot";
    HTTPClient http;
    http.setTimeout(5000);
    if (!http.begin(url)) {
      return false;
    }
    int code = http.GET();
    http.end();
    return (code == 200 || code == 202);
  }

  bool hasFrame() const {
    return ready_ && (buf_ != nullptr) && (len_ > 0);
  }

  size_t frameSize() const {
    return len_;
  }

  uint32_t capturedAt() const {
    return capturedAt_;
  }

  bool uploadToDrive() {
  if (!hasFrame() || !buf_ || len_ == 0) {
    return false;
  }

  // 1. Base64-encode the JPEG buffer
  size_t b64Len = 0;
  mbedtls_base64_encode(NULL, 0, &b64Len, buf_, len_);

  uint8_t* b64Buf = (uint8_t*)malloc(b64Len);
  if (!b64Buf) {
    Serial.println("[GDRIVE] Base64 malloc failed");
    return false;
  }

  if (mbedtls_base64_encode(b64Buf, b64Len, &b64Len, buf_, len_) != 0) {
    Serial.println("[GDRIVE] Base64 encode failed");
    free(b64Buf);
    return false;
  }

  // 2. Build filename and query URL
  char fileName[64];
  snprintf(fileName, sizeof(fileName), "%s_snap_%lu.jpg",
           (cfg_.deviceId && cfg_.deviceId[0]) ? cfg_.deviceId : "gw",
           static_cast<unsigned long>(capturedAt_));

  String url = String(GAS_WEBAPP_URL) + "?token=" + GAS_API_SECRET_STR + "&filename=" + fileName;

  // 3. POST to Google Apps Script proxy
  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  http.setTimeout(15000);

  if (!http.begin(client, url)) {
    Serial.println("[GDRIVE] HTTP begin failed");
    free(b64Buf);
    return false;
  }

  http.addHeader("Content-Type", "text/plain");
  int httpCode = http.POST(b64Buf, b64Len);
  free(b64Buf);

  String respBody = http.getString();
  http.end();

  Serial.printf("[GDRIVE] File=%s | Status=%d | Body=%s\n",
                fileName, httpCode, respBody.c_str());

  return (httpCode == 200 && respBody.indexOf("\"status\":\"ok\"") >= 0) || (httpCode == 302);
}

  void release() {
    if (buf_ != nullptr) {
      free(buf_);
      buf_ = nullptr;
    }
    len_ = 0;
    capturedAt_ = 0;
    ready_ = false;
  }

private:
  Config cfg_;
  uint8_t* buf_ = nullptr;
  size_t len_ = 0;
  uint32_t capturedAt_ = 0;
  volatile bool ready_ = false;

  String cachedToken_;
  unsigned long tokenExpiryMs_ = 0;

  static bool isValidJpeg(const uint8_t* data, size_t len) {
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
  void handleTriggerRequest(WebServer& server) {
    if (ready_) {
      server.send(409, "application/json", "{\"status\":\"pending_upload\"}");
      return;
    }
    if (triggerCamera()) {
      server.send(202, "application/json", "{\"status\":\"triggered\"}");
    } else {
      server.send(502, "application/json", "{\"status\":\"camera_unreachable\"}");
    }
  }

  void handleUpload(WebServer& server) {
    size_t contentLen = static_cast<size_t>(server.header("Content-Length").toInt());
    String b64Body = server.arg("plain");

    // Fallback: if WebServer didn't populate "plain", read full body from client
    if (b64Body.length() == 0 && contentLen > 0) {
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
      server.send(400, "text/plain", "Invalid base64 payload length");
      return;
    }

    // Query required decoded byte size first
    size_t decodedMaxLen = 0;
    const auto* srcPtr = reinterpret_cast<const unsigned char*>(b64Body.c_str());
    int preRet = mbedtls_base64_decode(nullptr, 0, &decodedMaxLen, srcPtr, b64Len);
    if (preRet != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL || decodedMaxLen == 0 || decodedMaxLen > cfg_.maxJpegBytes) {
      server.send(400, "text/plain", "Invalid base64 size");
      return;
    }

    release();

    uint8_t* psramBuf = static_cast<uint8_t*>(ps_malloc(decodedMaxLen));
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

    buf_ = psramBuf;
    len_ = actualLen;
    capturedAt_ = static_cast<uint32_t>(time(nullptr));
    ready_ = true;

    server.send(200, "text/plain", "OK");
  }

  static String base64UrlEncode(const uint8_t* data, size_t len) {
    size_t needed = 0;
    mbedtls_base64_encode(nullptr, 0, &needed, data, len);
    if (needed == 0) return "";

    std::vector<unsigned char> b64Buf(needed + 1, 0);
    size_t outLen = 0;
    if (mbedtls_base64_encode(b64Buf.data(), b64Buf.size(), &outLen, data, len) != 0) {
      return "";
    }

    String out;
    out.reserve(outLen);
    for (size_t i = 0; i < outLen; ++i) {
      char c = static_cast<char>(b64Buf[i]);
      if (c == '+') out += '-';
      else if (c == '/') out += '_';
      else if (c == '=') break;
      else out += c;
    }
    return out;
  }

  String getAccessToken() {
    if (cachedToken_.length() > 0 && millis() < tokenExpiryMs_) {
      return cachedToken_;
    }

    time_t now = time(nullptr);
    if (now < 1000000000L) {
      Serial.printf("[GDRIVE] NTP not synced yet (epoch=%ld)\n", static_cast<long>(now));
      return "";
    }
    if (!cfg_.clientEmail || !cfg_.privateKeyPem) {
      Serial.println("[GDRIVE] Missing clientEmail or privateKeyPem");
      return "";
    }

    String headerJson = "{\"alg\":\"RS256\",\"typ\":\"JWT\"}";
    String claimJson = String("{\"iss\":\"") + cfg_.clientEmail + "\",\"scope\":\"https://www.googleapis.com/auth/drive.file\"" + ",\"aud\":\"https://oauth2.googleapis.com/token\"" + ",\"iat\":" + String(static_cast<long>(now)) + ",\"exp\":" + String(static_cast<long>(now) + 3600) + "}";

    String jwtUnsigned =
      base64UrlEncode(reinterpret_cast<const uint8_t*>(headerJson.c_str()), headerJson.length()) + "." + base64UrlEncode(reinterpret_cast<const uint8_t*>(claimJson.c_str()), claimJson.length());

    mbedtls_pk_context pk;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_pk_init(&pk);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    const char* pers = "esp32_jwt_signer";
    int ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                                    reinterpret_cast<const unsigned char*>(pers), strlen(pers));
    if (ret != 0) {
      Serial.printf("[GDRIVE] drbg_seed failed: -0x%04X\n", static_cast<unsigned>(-ret));
      mbedtls_ctr_drbg_free(&ctr_drbg);
      mbedtls_entropy_free(&entropy);
      mbedtls_pk_free(&pk);
      return "";
    }

    ret = mbedtls_pk_parse_key(&pk,
                               reinterpret_cast<const unsigned char*>(cfg_.privateKeyPem),
                               strlen(cfg_.privateKeyPem) + 1,
                               nullptr, 0);
    if (ret != 0) {
      Serial.printf("[GDRIVE] pk_parse_key failed: -0x%04X\n", static_cast<unsigned>(-ret));
      mbedtls_ctr_drbg_free(&ctr_drbg);
      mbedtls_entropy_free(&entropy);
      mbedtls_pk_free(&pk);
      return "";
    }

    uint8_t hash[32];
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
               reinterpret_cast<const unsigned char*>(jwtUnsigned.c_str()),
               jwtUnsigned.length(), hash);

    uint8_t sig[MBEDTLS_MPI_MAX_SIZE];
    size_t sigLen = 0;
    ret = mbedtls_pk_sign(&pk, MBEDTLS_MD_SHA256, hash, sizeof(hash),
                          sig, &sigLen, mbedtls_ctr_drbg_random, &ctr_drbg);

    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    mbedtls_pk_free(&pk);

    if (ret != 0 || sigLen == 0) {
      Serial.printf("[GDRIVE] pk_sign failed: -0x%04X (sigLen=%u)\n",
                    static_cast<unsigned>(-ret), static_cast<unsigned>(sigLen));
      return "";
    }

    String jwt = jwtUnsigned + "." + base64UrlEncode(sig, sigLen);

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient https;
    if (!https.begin(client, "https://oauth2.googleapis.com/token")) {
      Serial.println("[GDRIVE] oauth https.begin failed");
      return "";
    }

    https.addHeader("Content-Type", "application/x-www-form-urlencoded");
    String body = "grant_type=urn:ietf:params:oauth:grant-type:jwt-bearer&assertion=" + jwt;
    int code = https.POST(body);
    String resp = https.getString();
    https.end();

    if (code != 200) {
      Serial.printf("[GDRIVE] Token HTTP %d: %s\n", code, resp.c_str());
      return "";
    }

    int idx = resp.indexOf("\"access_token\"");
    if (idx < 0) {
      Serial.printf("[GDRIVE] No access_token in response: %s\n", resp.c_str());
      return "";
    }
    int colon = resp.indexOf(':', idx);
    int q1 = resp.indexOf('"', colon);
    int q2 = resp.indexOf('"', q1 + 1);
    if (q1 < 0 || q2 <= q1) return "";

    cachedToken_ = resp.substring(q1 + 1, q2);
    tokenExpiryMs_ = millis() + (50UL * 60UL * 1000UL);
    Serial.println("[GDRIVE] OAuth2 token acquired");
    return cachedToken_;
  }
};