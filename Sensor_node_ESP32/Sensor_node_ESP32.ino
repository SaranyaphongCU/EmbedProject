#include <DHT.h>

// ตั้งค่าขา Serial2 สำหรับคุยกับ Gateway
#define RXD2 16
#define TXD2 17

// ตั้งค่าขา Sensor
#define TRIG_PIN 13
#define ECHO_PIN 12
#define DHT_PIN  4
#define DHT_TYPE DHT22 // หรือ DHT11

DHT dht(DHT_PIN, DHT_TYPE);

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

void setup() {
  Serial.begin(115200); // สำหรับดู Debug บนคอม
  Serial2.begin(115200, SERIAL_8N1, RXD2, TXD2); // เปิด Serial2 ส่งไปหา Gateway
  
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  dht.begin();
}

void loop() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  float d = getDistanceCM();

  if (isnan(t)) t = 0.0;
  if (isnan(h)) h = 0.0;

  // สร้างข้อความ JSON 1 บรรทัด ปิดท้ายด้วย \n (println)
  String jsonString = "{\"node\":\"node-01\",\"t\":" + String(t, 1) + 
                      ",\"h\":" + String(h, 1) + 
                      ",\"d\":" + String(d, 1) + "}";

  // ส่งออกทางสาย TX2 ไปหา Gateway
  Serial2.println(jsonString);
  Serial.println("Sent via UART: " + jsonString);

  delay(1000); // ส่งทุก 1 วินาที
}