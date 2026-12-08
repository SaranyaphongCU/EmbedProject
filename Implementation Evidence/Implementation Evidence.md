E1 (RTOS multitasking — 2 คะแนน): ใช้ FreeRTOS แบ่งการทำงานออกเป็นหลาย task พร้อมลำดับความสำคัญที่เหมาะสมและสื่อสารผ่านคิว/ซิงโครไนเซชันบน gateway
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L111
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L401
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L451
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L655

E2 (Interrupt-driven I/O — 2 คะแนน): จัดการสัญญาณอัลตราโซนิกผ่าน ISR แบบไม่ใช้ busy polling และส่งต่อข้อมูลไปประมวลผลต่อ
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/node/ultrasonic_isr.h#L41

E3 (Low power — 0 คะแนน): ไม่ได้เลือกทำในหัวข้อนี้

E4 (Reliable communication — 2 คะแนน): มีระบบ ACK/retry ระหว่าง node และ gateway รวมถึงเก็บข้อมูลสำรองและส่งต่อเมื่อการเชื่อมต่อขัดข้อง
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/node/node.ino#L186
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/node/node.ino#L286
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L398
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L422
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L632

E5 (Security — 2 คะแนน): เชื่อมต่อ cloud แบบเข้ารหัส/ยืนยันตัวตน แต่ยังอยู่ในระดับบางส่วนหรือมีจุดที่ต้องปรับปรุงเพิ่มเติม
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L352

E6 (OTA update — 2 คะแนน): รองรับการอัปเดตเฟิร์มแวร์ผ่านระบบ Over-the-Air บน gateway และสาธิตการทำงานได้
- https://github.com/SaranyaphongCU/EmbedProject/blob/webapp-peem/firmware/gateway/gateway.ino#L259

E7 (On-device AI — 0 คะแนน): ไม่ได้รันโมเดล AI บนบอร์ด MCU โดยตรง

E8 (Low-level driver or protocol — 0 คะแนน): ไม่ได้เลือกทำไดรเวอร์ระดับ register/bus หรือโปรโตคอล multi-hop/mesh แยกต่างหาก