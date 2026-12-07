// HC-SR04 reader driven by a pin-change interrupt instead of blocking pulseIn().
//
// trigger() sends the 10 us pulse and returns at once. The ECHO pin interrupt
// records the rising and falling edge times; poll() turns them into a distance
// when the measurement is complete, or reports a timeout. Nothing in the main
// loop waits for the sensor, so the DHT22 read and the ADC reads can run while
// the echo is in flight.
//
// The pure helpers at the top have no Arduino dependency and are unit-tested
// on a PC (firmware/tests/protocol_test.cpp).
#ifndef MS_ULTRASONIC_ISR_H
#define MS_ULTRASONIC_ISR_H

#include <stdint.h>

#define MS_ECHO_TIMEOUT_US 30000UL  // ~5 m; HC-SR04 gives no echo beyond its range
#define MS_ECHO_MIN_US 116UL        // ~2 cm, the sensor's minimum range

// Echo pulse width (us) -> centimetres, or -1 when the width is not plausible.
static inline float ms_echo_us_to_cm(uint32_t width_us) {
  if (width_us < MS_ECHO_MIN_US || width_us >= MS_ECHO_TIMEOUT_US) return -1.0f;
  return (width_us * 0.0343f) / 2.0f;
}

#ifdef ARDUINO
#include <Arduino.h>
#include "esp_timer.h"
#include "driver/gpio.h"

class UltrasonicIsr;
void IRAM_ATTR msEchoIsr(void *arg);

class UltrasonicIsr {
 public:
  UltrasonicIsr(uint8_t trigPin, uint8_t echoPin) : trig_(trigPin), echo_(echoPin) {}

  void begin() {
    pinMode(trig_, OUTPUT);
    digitalWrite(trig_, LOW);
    pinMode(echo_, INPUT);
    attachInterruptArg(echo_, msEchoIsr, this, CHANGE);
  }

  // Starts one measurement. Returns false if the previous one is still running.
  bool trigger() {
    if (state_ == kWaiting) return false;
    riseUs_ = 0;
    fallUs_ = 0;
    state_ = kWaiting;
    startedUs_ = esp_timer_get_time();
    digitalWrite(trig_, LOW);
    delayMicroseconds(2);
    digitalWrite(trig_, HIGH);
    delayMicroseconds(10);  // the datasheet pulse; too short to be worth a timer
    digitalWrite(trig_, LOW);
    return true;
  }

  // true when the measurement has finished; *cm is -1 on timeout or bad echo.
  bool poll(float *cm) {
    if (state_ != kWaiting) return false;
    if (state_ == kWaiting && fallUs_ != 0 && riseUs_ != 0) {
      *cm = ms_echo_us_to_cm((uint32_t)(fallUs_ - riseUs_));
      state_ = kIdle;
      return true;
    }
    if ((uint64_t)(esp_timer_get_time() - startedUs_) > MS_ECHO_TIMEOUT_US + 5000UL) {
      *cm = -1.0f;
      state_ = kIdle;
      return true;
    }
    return false;
  }

 private:
  enum State : uint8_t { kIdle = 0, kWaiting = 1 };

  // The ISR is a plain function defined below, not an inline member: an IRAM_ATTR
  // member defined in a header ends up in a COMDAT section and the Xtensa linker
  // rejects it ("l32r: literal placed after use").
  friend void IRAM_ATTR msEchoIsr(void *arg);

  uint8_t trig_;
  uint8_t echo_;
  volatile State state_ = kIdle;
  volatile int64_t riseUs_ = 0;
  volatile int64_t fallUs_ = 0;
  int64_t startedUs_ = 0;
};

// Pin-change interrupt: records when the echo line rises and falls. Not inline, so it
// lands in plain IRAM; this header must therefore be included from one file only (node.ino).
void IRAM_ATTR msEchoIsr(void *arg) {
  UltrasonicIsr *self = static_cast<UltrasonicIsr *>(arg);
  int64_t now = esp_timer_get_time();
  if (gpio_get_level((gpio_num_t)self->echo_)) {
    if (self->state_ == UltrasonicIsr::kWaiting) self->riseUs_ = now;
  } else if (self->riseUs_ != 0 && self->fallUs_ == 0) {
    self->fallUs_ = now;
  }
}
#endif  // ARDUINO

#endif  // MS_ULTRASONIC_ISR_H
