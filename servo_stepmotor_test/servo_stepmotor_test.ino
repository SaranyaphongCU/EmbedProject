#include <AccelStepper.h>
#include <ESP32Servo.h> 
// --- ตั้งค่าขา Stepper Driver ---
const int servoPin  = 4;
const int stepPin = 5;
const int dirPin  = 6;
const int enablePin = 7;
Servo myServo;
AccelStepper stepper(AccelStepper::DRIVER, stepPin, dirPin);

void setup() {
  Serial.begin(115200);
  ESP32PWM::allocateTimer(0);
  myServo.setPeriodHertz(50);
  myServo.attach(servoPin, 500, 2500);
  myServo.write(140);
  // ตั้งค่าขา Enable (LOW = เปิดใช้งาน, HIGH = ตัดไฟ)
  stepper.setEnablePin(enablePin);
  stepper.setPinsInverted(true, false, true);

  // [สำคัญมากสำหรับ ESP32 + DRV8825] 
  // บังคับให้พัลส์กว้างอย่างน้อย 5 ไมโครวินาที (DRV8825 ต้องการขั้นต่ำ 1.9 us)
  stepper.setMinPulseWidth(5);

  stepper.setMaxSpeed(800);      // ลองขยับหนีความถี่สั่นพ้อง 200
  stepper.setAcceleration(300);  // อัตราเร่งนุ่มนวล

  stepper.enableOutputs();
  delay(50); // รอให้ไดรเวอร์ล็อกแกนมอเตอร์นิ่งก่อนเริ่มหมุน
  
  Serial.println("=== เริ่มทดสอบ Stepper Motor ===");
  delay(5000);
}

void loop() {
  stepper.moveTo(400);
  stepper.runToPosition();
  delay(4000);
  
  myServo.write(20);
  delay(5000);
  myServo.write(140);
  delay(5000);

  stepper.moveTo(0);
  stepper.runToPosition();
  delay(2000);

  stepper.moveTo(300);
  stepper.runToPosition();
  delay(4000);*
  myServo.write(20);
  delay(1000);
  myServo.write(140);
  delay(1000);

  stepper.moveTo(0);
  stepper.runToPosition();
  delay(20000);



}