// Adapted from CHIPTUNE32 (github.com/ZyrusOfficial/CHIPTUNE32) by the same author — reused with permission.
// Button handling. KeyDebouncer is portable (tested on a PC); ButtonPads only exists on the ESP32.
#pragma once
#include <stdint.h>

namespace yt {

// Feed it the raw "which keys are down" bitmask once per scan. A key counts as pressed only after the
// same mask has been seen `needed` scans in a row. update() returns the keys that just became pressed.
class KeyDebouncer {
 public:
  explicit KeyDebouncer(uint8_t needed = 3) : needed_(needed), count_(0), last_(0), stable_(0) {}
  uint64_t update(uint64_t raw) {
    if (raw == last_) {
      if (count_ < 255) ++count_;
    } else {
      last_ = raw;
      count_ = 1;
    }
    if (count_ >= needed_ && raw != stable_) {
      uint64_t pressed = raw & ~stable_;
      stable_ = raw;
      return pressed;
    }
    return 0;
  }
  uint64_t held() const { return stable_; }

 private:
  uint8_t needed_;
  uint8_t count_;
  uint64_t last_;
  uint64_t stable_;
};

}  // namespace yt

#if defined(ARDUINO)
#include <Arduino.h>

namespace yt {

// Buttons wired between a GPIO pin and GND (the pins use their internal pull-up resistors).
// Button i is bit i of the mask returned by scan().
class ButtonPads {
 public:
  ButtonPads(const uint8_t* pins, uint8_t count) : pins_(pins), count_(count) {}

  void begin() {
    for (uint8_t i = 0; i < count_; i++) pinMode(pins_[i], INPUT_PULLUP);
  }

  uint64_t scan() {
    uint64_t mask = 0;
    for (uint8_t i = 0; i < count_; i++) {
      if (digitalRead(pins_[i]) == LOW) mask |= (uint64_t)1 << i;
    }
    return mask;
  }

 private:
  const uint8_t* pins_;
  uint8_t count_;
};

}  // namespace yt
#endif
