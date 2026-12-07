#include <DHT.h>

// ================= 1. ตั้งค่าขา Serial2 และ Sensor 4 ตัว =================
#define RXD2 16
#define TXD2 17

#define SMOKE_PIN 34   // Analog (ADC1)
#define LDR_PIN   35   // Analog (ADC1) สำหรับ LDR 3-pin (ต่อขา AO)
#define TRIG_PIN  13   // Ultrasonic Trig
#define ECHO_PIN  12   // Ultrasonic Echo
#define DHT_PIN   4    // DHT22 / DHT11
#define DHT_TYPE  DHT22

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
  Serial.begin(115200);
  Serial2.begin(115200, SERIAL_8N1, RXD2, TXD2);

  pinMode(SMOKE_PIN, INPUT);
  pinMode(LDR_PIN, INPUT);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  dht.begin();
}

void loop() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  float d = getDistanceCM();
  int smoke = analogRead(SMOKE_PIN); // ค่าควัน (0 - 4095)
  int ldr   = analogRead(LDR_PIN);   // ค่าแสง (0 - 4095)

  if (isnan(t)) t = 0.0;
  if (isnan(h)) h = 0.0;

  // แพ็กข้อมูลเซ็นเซอร์ทั้ง 4 ตัวเป็น JSON 1 บรรทัด ส่งผ่านสาย UART
  String jsonString = "{\"node\":\"node-01\",\"t\":" + String(t, 1) +
                      ",\"h\":" + String(h, 1) +
                      ",\"d\":" + String(d, 1) +
                      ",\"smoke\":" + String(smoke) +
                      ",\"ldr\":" + String(ldr) + "}";

  Serial2.println(jsonString);
  Serial.println("Sent to Gateway: " + jsonString);

  delay(1000); // อ่านและส่งข้อมูลทุกๆ 1 วินาที
}