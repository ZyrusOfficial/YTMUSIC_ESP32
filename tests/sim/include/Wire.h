// Fake Wire (I2C) driving the SSD1306 model in sim_state.h.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "sim_state.h"

class TwoWire {
 public:
  void begin(int, int) {}
  void setClock(uint32_t) {}
  void beginTransmission(int addr) {
    addr_ = addr;
    buf_.clear();
  }
  size_t write(uint8_t b) {
    buf_.push_back(b);
    return 1;
  }
  size_t write(const uint8_t* d, size_t n) {
    buf_.insert(buf_.end(), d, d + n);
    return n;
  }
  uint8_t endTransmission() {
    if (buf_.empty()) return 0;
    if (!sim().oled.present || (uint8_t)sim().oled.addr != (uint8_t)addr_) return 2;
    uint8_t control = buf_[0];
    const uint8_t* payload = buf_.size() > 1 ? &buf_[1] : nullptr;
    size_t n = buf_.size() - 1;
    if (payload && n) {
      if (control == 0x00) sim().oled.applyCommand(payload, n);
      else if (control == 0x40) sim().oled.applyData(payload, n);
    }
    return 0;
  }

 private:
  int addr_ = 0;
  std::vector<uint8_t> buf_;
};
static TwoWire Wire;
