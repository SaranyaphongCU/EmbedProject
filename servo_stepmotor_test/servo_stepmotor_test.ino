#include <AccelStepper.h>

// --- ตั้งค่าขา Stepper Driver ---
const int stepPin = 5;
const int dirPin  = 6;
const int enablePin = 7;

AccelStepper stepper(AccelStepper::DRIVER, stepPin, dirPin);

void setup() {
  Serial.begin(115200);

  // ตั้งค่าขา Enable (LOW = เปิดใช้งาน, HIGH = ตัดไฟ)
  stepper.setEnablePin(enablePin);
  stepper.setPinsInverted(false, false, true);

  // [สำคัญมากสำหรับ ESP32 + DRV8825] 
  // บังคับให้พัลส์กว้างอย่างน้อย 5 ไมโครวินาที (DRV8825 ต้องการขั้นต่ำ 1.9 us)
  stepper.setMinPulseWidth(5);

  stepper.setMaxSpeed(1600);      // ลองขยับหนีความถี่สั่นพ้อง 200
  stepper.setAcceleration(800);  // อัตราเร่งนุ่มนวล

  stepper.enableOutputs();
  delay(50); // รอให้ไดรเวอร์ล็อกแกนมอเตอร์นิ่งก่อนเริ่มหมุน
  
  Serial.println("=== เริ่มทดสอบ Stepper Motor ===");
}

void loop() {
  Serial.println("เดินหน้า -> 2000 steps");
  stepper.moveTo(2000);
  stepper.runToPosition();
  delay(500);

  Serial.println("ถอยหลัง -> 0 steps");
  stepper.moveTo(0);
  stepper.runToPosition();
  delay(500);
}