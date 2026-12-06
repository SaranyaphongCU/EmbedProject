#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <AccelStepper.h>
#include <ESP32Servo.h>
#include "base64.h"

// ================= 1. ตั้งค่า Wi-Fi, กล้อง และ Backend =================
const char* ssid = "YOUR_WIFI_SSID";
const char* password = "YOUR_WIFI_PASSWORD";

// IP ของ ESP32-CAM ที่ตั้งไว้ในโค้ดตัวแรก
String camUrl = "http://192.168.1.184/capture"; 

// URL ของ Google Apps Script Web App
String scriptUrl = "https://script.google.com/macros/s/YOUR_WEB_APP_URL/exec";

// ================= 2. ตั้งค่าขา GPIO (ESP32 DevKit ทั่วไป) =================
#define TRIG_PIN 13
#define ECHO_PIN 12

#define DIR_PIN 14
#define STEP_PIN 27
AccelStepper stepper(AccelStepper::DRIVER, STEP_PIN, DIR_PIN);

#define SERVO_PIN 26
Servo bookServo;

// ================= 3. ตั้งค่าระยะทางและ State =================
const long MAX_STEPS = 1000; // จำนวน Step สูงสุดของราง (ปรับตามความยาวจริง)

enum SystemState {
  WAIT_OBJECT,    // รอตรวจจับวัตถุ (< 40 cm)
  POLL_COMMAND,   // ยิงถาม Backend ทุก 5 วินาที
  EXECUTE_ACTION  // ขยับ Stepper + ดัน Servo
};

SystemState currentState = WAIT_OBJECT;
unsigned long lastPollTime = 0;
const unsigned long POLL_INTERVAL = 5000; // 5 วินาที

void setup() {
  Serial.begin(115200);

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  stepper.setMaxSpeed(800);
  stepper.setAcceleration(400);
  stepper.setCurrentPosition(0);

  bookServo.attach(SERVO_PIN);
  bookServo.write(0);

  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nGateway Connected!");
}

float getDistanceCM() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  long duration = pulseIn(ECHO_PIN, HIGH, 30000);
  if (duration == 0) return 999.0;
  return (duration * 0.0343) / 2.0;
}

// ฟังก์ชันดึงภาพจาก ESP32-CAM ผ่าน Wi-Fi แล้วส่งต่อไปยัง Backend
bool fetchFromCamAndSendToBackend() {
  HTTPClient httpCam;
  Serial.println("Requesting image from ESP32-CAM...");
  httpCam.begin(camUrl);
  int camCode = httpCam.GET();

  if (camCode != 200) {
    Serial.printf("Failed to fetch from CAM, HTTP code: %d\n", camCode);
    httpCam.end();
    return false;
  }

  // อ่านข้อมูลภาพ JPEG จาก Stream มาเก็บใน Buffer
  int len = httpCam.getSize();
  if (len <= 0) {
    httpCam.end();
    return false;
  }

  uint8_t* imgBuffer = (uint8_t*)malloc(len);
  if (!imgBuffer) {
    Serial.println("Out of memory! Try lowering camera resolution.");
    httpCam.end();
    return false;
  }

  WiFiClient* stream = httpCam.getStreamPtr();
  int bytesRead = 0;
  while (httpCam.connected() && bytesRead < len) {
    size_t available = stream->available();
    if (available) {
      int readNow = stream->readBytes(imgBuffer + bytesRead, available);
      bytesRead += readNow;
    }
    delay(1);
  }
  httpCam.end();

  // แปลงเป็น Base64 และคืนหน่วยความจำ Buffer ทันที
  String imageBase64 = base64::encode(imgBuffer, bytesRead);
  free(imgBuffer);

  // ส่งต่อไปยัง Google Apps Script Backend
  HTTPClient httpBackend;
  httpBackend.begin(scriptUrl);
  httpBackend.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpBackend.addHeader("Content-Type", "application/json");

  String payload = "{\"action\":\"upload_image\",\"image\":\"" + imageBase64 + "\"}";
  Serial.println("Forwarding image to Backend...");
  int backendCode = httpBackend.POST(payload);
  Serial.printf("Backend HTTP Code: %d\n", backendCode);
  
  httpBackend.end();
  return (backendCode == 200);
}

// ฟังก์ชันเช็กคำสั่งจาก Backend และสั่งมอเตอร์ทำงาน
void checkAndExecuteCommand() {
  HTTPClient http;
  String pollUrl = scriptUrl + "?action=poll_command";
  
  http.begin(pollUrl);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  
  int httpCode = http.GET();
  if (httpCode == 200) {
    String response = http.getString();
    StaticJsonDocument<512> doc;
    DeserializationError error = deserializeJson(doc, response);

    if (!error && (doc["has_command"] | false)) {
      currentState = EXECUTE_ACTION;
      int targetX = doc["x"] | 0; // พิกัด x สเกล 0 - 1000
      String title = doc["title"] | "Unknown";
      Serial.println("Executing order for: " + title + " at X=" + String(targetX));

      // 1. แปลงค่า X (0-1000) เป็นจำนวน Step และเคลื่อนที่ไป
      long targetSteps = map(targetX, 0, 1000, 0, MAX_STEPS);
      stepper.moveTo(targetSteps);
      while (stepper.distanceToGo() != 0) {
        stepper.run();
      }
      delay(500);

      // 2. สั่ง Servo ดันหนังสือออก แล้วดึงกลับ
      bookServo.write(90);
      delay(1000);
      bookServo.write(0);
      delay(500);

      // 3. วิ่งกลับจุด Home (0)
      stepper.moveTo(0);
      while (stepper.distanceToGo() != 0) {
        stepper.run();
      }

      Serial.println("Action Complete! Returning to WAIT_OBJECT.");
      currentState = WAIT_OBJECT;
    }
  }
  http.end();
}

void loop() {
  switch (currentState) {
    case WAIT_OBJECT: {
      float distance = getDistanceCM();
      if (distance > 0 && distance < 40.0) {
        Serial.printf("Object detected at %.2f cm!\n", distance);
        delay(1000); // รอให้วัตถุนิ่งก่อนสั่งกล้องถ่าย
        
        if (fetchFromCamAndSendToBackend()) {
          Serial.println("Image forwarded! Switching to POLL_COMMAND state.");
          lastPollTime = millis();
          currentState = POLL_COMMAND;
        } else {
          Serial.println("Transfer failed, retrying in 2s...");
          delay(2000);
        }
      }
      delay(200);
      break;
    }

    case POLL_COMMAND: {
      if (millis() - lastPollTime >= POLL_INTERVAL) {
        lastPollTime = millis();
        Serial.println("Polling backend for book selection...");
        checkAndExecuteCommand();
      }
      break;
    }

    case EXECUTE_ACTION: {
      break;
    }
  }
}