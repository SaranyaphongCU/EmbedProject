#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <AccelStepper.h>
#include <ESP32Servo.h>
#include "base64.h"
#include <Firebase_ESP_Client.h>
#include "addons/RTDBHelper.h"

// ================= 1. ตั้งค่า Wi-Fi, กล้อง, Backend และ Firebase =================
const char* ssid = "Get";
const char* password = "0814679243";

String camUrl    = "http://192.168.1.120/capture"; // IP ของ ESP32-CAM
String scriptUrl = "https://script.google.com/macros/s/AKfycbwUTfLWiSOpoexiBEPcy8OBG8EnYU28h0krA70qm-HYLkpANWjU6Jvtf9e0a_V4QRzO/exec";

// ใส่ URL ของ Firebase Realtime Database (ตัด https:// และ / ท้ายสุดออก)
#define DATABASE_URL "embed-project-75756-default-rtdb.asia-southeast1.firebasedatabase.app"

FirebaseData stream;
FirebaseAuth auth;
FirebaseConfig config;
unsigned long lastProcessedTimestamp = 0;

// ================= 2. ตั้งค่าขา UART และ มอเตอร์ =================
#define RXD2 18
#define TXD2 17

#define DIR_PIN  4
#define STEP_PIN 5
AccelStepper stepper(AccelStepper::DRIVER, STEP_PIN, DIR_PIN);

#define SERVO_PIN 6
Servo bookServo;

// ค่าคงที่ของรางสไลด์และ Servo
const float OUTER_WIDTH_MM   = 300.0; // ความกว้างกรอบนอกชั้นหนังสือ 30 cm (300 mm)
const float STEPS_PER_MM     = 80.0;  // (200 steps * 16 microsteps) / (20 teeth * 2mm pitch) = 80 steps/mm
const long  MAX_RAIL_STEPS   = (long)(OUTER_WIDTH_MM * STEPS_PER_MM); // 24,000 steps

const int SERVO_REST_ANGLE   = 140;   // มุมพักของ Servo (เตรียมพร้อม)
const int SERVO_PUSH_ANGLE   = 20;    // มุมดันหนังสือออก

// ตัวแปรเก็บค่าล่าสุดจาก Sensor Node
String currentNode = "node-01";
float currentT = 0.0;
float currentH = 0.0;
float currentD = 999.0;
int currentSmoke = 0;
int currentLdr = 0;
bool hasNewSensorData = false;

// Flag สำหรับทำงานใน loop() เพื่อไม่ให้บล็อกการเชื่อมต่อ Stream ของ Firebase
volatile bool triggerCaptureFlag = false;
volatile bool triggerMoveFlag = false;
volatile float targetPercent = 0.0;

unsigned long lastSensorUploadTime = 0;
const unsigned long SENSOR_LOG_INTERVAL = 10000; // ส่ง Log เซ็นเซอร์ทุก 10 วินาที

String getGatewayId() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char buf[20];
  snprintf(buf, sizeof(buf), "gw-%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(buf);
}

// ================= 3. Firebase Stream Callback (รับคำสั่ง Real-time) =================
void streamCallback(FirebaseStream data) {
  Serial.println("Firebase Stream received update!");

  if (data.dataType() == "json") {
    FirebaseJson &json = data.jsonObject();
    FirebaseJsonData result;

    // ตรวจสอบ timestamp เพื่อป้องกันการทำงานซ้ำคำสั่งเก่าตอนบอร์ดรีบูต
    unsigned long currentTs = 0;
    if (json.get(result, "timestamp")) {
      currentTs = result.to<uint64_t>();
    }
    if (currentTs == 0 || currentTs == lastProcessedTimestamp) return;
    lastProcessedTimestamp = currentTs;

    // ตรวจสอบคำสั่ง (capture หรือ move)
    if (json.get(result, "action")) {
      String action = result.to<String>();

      if (action == "capture") {
        triggerCaptureFlag = true;
        Serial.println("Firebase triggered CAPTURE -> Queued camera capture.");
      } 
      else if (action == "move") {
        if (json.get(result, "percent")) {
          targetPercent = result.to<float>();
          triggerMoveFlag = true;
          Serial.printf("Firebase triggered MOVE -> Target: %.2f%%\n", targetPercent);
        }
      }
    }
  }
}

void streamTimeoutCallback(bool timeout) {
  if (timeout) {
    Serial.println("Firebase stream timeout, reconnecting...");
  }
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(115200, SERIAL_8N1, RXD2, TXD2);

  stepper.setMaxSpeed(3200);
  stepper.setAcceleration(2000);
  stepper.setCurrentPosition(0);

  bookServo.attach(SERVO_PIN);
  bookServo.write(SERVO_REST_ANGLE); // ตั้งไว้ที่มุมพัก (140 องศา)

  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nGateway Connected! IP: " + WiFi.localIP().toString());

  // ตั้งค่าเชื่อมต่อ Firebase (โหมด Test Mode)
  config.database_url = DATABASE_URL;
  config.signer.test_mode = true;

  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);

  // เปิด Stream ดักฟัง Path "/command" แบบ Real-time
  if (!Firebase.RTDB.beginStream(&stream, "/command")) {
    Serial.printf("Stream begin error: %s\n", stream.errorReason().c_str());
  }
  Firebase.RTDB.setStreamCallback(&stream, streamCallback, streamTimeoutCallback);
}

// อ่านข้อมูลเซ็นเซอร์จากสาย UART (Sensor Node)
void readSerialFromNode() {
  if (Serial2.available()) {
    String incoming = Serial2.readStringUntil('\n');
    incoming.trim();
    if (incoming.length() > 0) {
      StaticJsonDocument<256> doc;
      if (!deserializeJson(doc, incoming)) {
        currentNode  = doc["node"]  | "node-01";
        currentT     = doc["t"]     | 0.0;
        currentH     = doc["h"]     | 0.0;
        currentD     = doc["d"]     | 999.0;
        currentSmoke = doc["smoke"] | 0;
        currentLdr   = doc["ldr"]   | 0;
        hasNewSensorData = true;
      }
    }
  }
}

// ส่งค่าเซ็นเซอร์ขึ้น Google Sheets (SensorLog)
void sendSensorLogToBackend() {
  HTTPClient http;
  http.begin(scriptUrl);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.addHeader("Content-Type", "application/json");

  StaticJsonDocument<384> doc;
  doc["gw"]        = getGatewayId();
  doc["node"]      = currentNode;
  doc["gw_rssi"]   = WiFi.RSSI();
  doc["node_rssi"] = 0;
  doc["t"]         = currentT;
  doc["h"]         = currentH;
  doc["d"]         = currentD;
  doc["smoke"]     = currentSmoke;
  doc["ldr"]       = currentLdr;

  String payload;
  serializeJson(doc, payload);
  http.POST(payload);
  http.end();
}

// ดึงภาพจาก ESP32-CAM แล้ว POST ส่งกลับไปให้ Backend วิเคราะห์
void fetchFromCamAndSendToBackend() {
  Serial.println("Fetching image from ESP32-CAM...");
  HTTPClient httpCam;
  httpCam.begin(camUrl);
  int camCode = httpCam.GET();

  if (camCode != 200) {
    Serial.printf("Failed to fetch from CAM, HTTP Code: %d\n", camCode);
    httpCam.end();
    return;
  }

  int len = httpCam.getSize();
  uint8_t* imgBuffer = (uint8_t*)malloc(len);
  if (!imgBuffer || len <= 0) {
    Serial.println("Memory allocation failed or empty image!");
    if (imgBuffer) free(imgBuffer);
    httpCam.end();
    return;
  }

  WiFiClient* streamPtr = httpCam.getStreamPtr();
  int bytesRead = 0;
  while (httpCam.connected() && bytesRead < len) {
    size_t available = streamPtr->available();
    if (available) {
      bytesRead += streamPtr->readBytes(imgBuffer + bytesRead, available);
    }
    delay(1);
  }
  httpCam.end();

  String imageBase64 = base64::encode(imgBuffer, bytesRead);
  free(imgBuffer);

  Serial.println("Uploading image to Google Apps Script...");
  HTTPClient httpBackend;
  httpBackend.begin(scriptUrl);
  httpBackend.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpBackend.addHeader("Content-Type", "application/json");

  String payload = "{\"action\":\"upload_image\",\"image\":\"" + imageBase64 + "\"}";
  int backendCode = httpBackend.POST(payload);
  Serial.printf("Upload complete! Backend HTTP Code: %d\n", backendCode);
  httpBackend.end();
}

void executeMotorMove(float percent) {
  // 1. จำกัดขอบเขตค่าเปอร์เซ็นต์ให้อยู่ในช่วง 0.0 - 100.0
  percent = constrain(percent, 0.0, 100.0);

  // 2. คำนวณระยะทาง (mm) และแปลงเป็นจำนวน Step จากฝั่งซ้ายไปขวา
  float targetDistanceMM = (percent / 100.0) * OUTER_WIDTH_MM;
  long targetSteps = lround(targetDistanceMM * STEPS_PER_MM);

  Serial.printf("Target: %.1f%% -> %.1f mm (%ld steps)\n", percent, targetDistanceMM, targetSteps);

  // 3. สั่ง Stepper Motor วิ่งไปยังตำแหน่งหนังสือ
  stepper.moveTo(targetSteps);
  while (stepper.distanceToGo() != 0) {
    stepper.run();
  }
  delay(300); // หน่วงให้รางหยุดนิ่งสนิท

  // 4. สั่ง Servo ดันหนังสือที่มุม 20 องศา แล้วหมุนกลับไปที่ 140 องศาทันที
  bookServo.write(SERVO_PUSH_ANGLE); // หมุนไป 20 องศา
  delay(800);                        // รอให้ก้านดันสุดระยะ
  bookServo.write(SERVO_REST_ANGLE); // หมุนกลับ 140 องศา
  delay(500);                        // รอให้ก้านหดกลับพ้นตัวหนังสือก่อนเลื่อนราง

  // 5. สั่ง Stepper Motor วิ่งกลับตำแหน่งเดิม (จุดซ้ายสุด = 0)
  stepper.moveTo(0);
  while (stepper.distanceToGo() != 0) {
    stepper.run();
  }
  
  Serial.println("Book pushed & returned to home position (0).");
}

void loop() {
  // 1. อ่านข้อมูลจาก Sensor Node ผ่านสาย UART
  readSerialFromNode();

  // 2. ส่ง Log เซ็นเซอร์ขึ้น Backend ทุก 10 วินาที
  if (hasNewSensorData && (millis() - lastSensorUploadTime >= SENSOR_LOG_INTERVAL)) {
    lastSensorUploadTime = millis();
    hasNewSensorData = false;
    sendSensorLogToBackend();
  }

  // 3. ทำงานตามคำสั่งถ่ายภาพจาก Firebase
  if (triggerCaptureFlag) {
    triggerCaptureFlag = false;
    fetchFromCamAndSendToBackend();
  }

  // 4. ทำงานตามคำสั่งเลื่อนมอเตอร์จาก Firebase
  if (triggerMoveFlag) {
    triggerMoveFlag = false;
    executeMotorMove(targetPercent);
    while (Serial2.available()) Serial2.read(); // เคลียร์ Buffer UART ที่ค้างระหว่างมอเตอร์หมุน
  }
}