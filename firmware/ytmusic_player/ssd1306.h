// Adapted from CHIPTUNE32 (github.com/ZyrusOfficial/CHIPTUNE32) by the same author — reused with permission.
// Driver for the common 0.91 inch 128 x 32 OLED screen (SSD1306 chip, I2C), written without any extra library.
// Portable logic over a tiny bus interface, so it is tested on a PC. The ESP32 version of the bus is in wire_bus.h.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "canvas.h"

namespace yt {

class I2cBus {
 public:
  virtual ~I2cBus() {}
  // One I2C transaction: address, one control byte (0x00 = commands follow, 0x40 = picture data follows), then bytes.
  virtual bool write(uint8_t addr, uint8_t control, const uint8_t* data, size_t len) = 0;
};

class Ssd1306 {
 public:
  Ssd1306(I2cBus* bus, uint8_t addr, bool flip, uint8_t contrast)
      : bus_(bus), addr_(addr), flip_(flip), contrast_(contrast), ready_(false), haveLast_(false) {
    memset(last_, 0, sizeof(last_));
  }

  // Sends the start-up commands. Returns false when nothing answers at this address.
  bool begin() {
    const uint8_t init[] = {
        0xAE,                         // display off
        0xD5, 0x80,                   // clock divider
        0xA8, 0x1F,                   // 32 rows
        0xD3, 0x00,                   // no vertical offset
        0x40,                         // start at line 0
        0x8D, 0x14,                   // charge pump on
        0x20, 0x00,                   // horizontal addressing
        (uint8_t)(flip_ ? 0xA0 : 0xA1),  // column direction
        (uint8_t)(flip_ ? 0xC0 : 0xC8),  // row direction
        0xDA, 0x02,                   // pin layout of a 128 x 32 panel
        0x81, contrast_,              // brightness
        0xD9, 0xF1,                   // pre-charge
        0xDB, 0x40,                   // voltage level
        0xA4,                         // show what is in memory
        0xA6,                         // normal (not inverted)
        0x2E,                         // scrolling off
        0xAF};                        // display on
    ready_ = command(init, sizeof(init));
    haveLast_ = false;
    return ready_;
  }

  bool ready() const { return ready_; }
  void invalidate() { haveLast_ = false; }  // the next flush sends the picture even if unchanged

  // Sends the part of the picture that changed since the last call (whole 8-pixel pages, from the first changed page to the
  // last one). Returns true when something was sent.
  bool flush(const uint8_t* fb) {
    if (!ready_) return false;
    int first = 0, last = Canvas::kPages - 1;
    if (haveLast_) {
      first = -1;
      for (int p = 0; p < Canvas::kPages; p++) {
        if (memcmp(fb + p * Canvas::kWidth, last_ + p * Canvas::kWidth, Canvas::kWidth) != 0) {
          if (first < 0) first = p;
          last = p;
        }
      }
      if (first < 0) return false;  // nothing changed
    }
    const uint8_t window[] = {0x21, 0, 127, 0x22, (uint8_t)first, (uint8_t)last};  // all columns, pages first..last
    if (!command(window, sizeof(window))) {
      ready_ = false;  // the screen went away: stop talking to it
      return false;
    }
    const uint8_t* from = fb + first * Canvas::kWidth;
    size_t total = (size_t)(last - first + 1) * Canvas::kWidth;
    for (size_t i = 0; i < total; i += kChunk) {
      if (!bus_->write(addr_, 0x40, from + i, kChunk)) {
        ready_ = false;  // the screen went away: stop talking to it
        return false;
      }
    }
    memcpy(last_ + first * Canvas::kWidth, from, total);
    haveLast_ = true;
    return true;
  }

  bool setContrast(uint8_t level) {
    const uint8_t cmd[] = {0x81, level};
    if (!ready_ || !command(cmd, sizeof(cmd))) return false;
    return true;
  }
  // false = display off (the picture stays in memory), true = on
  bool setPower(bool on) {
    const uint8_t cmd[] = {(uint8_t)(on ? 0xAF : 0xAE)};
    if (!ready_ || !command(cmd, sizeof(cmd))) return false;
    return true;
  }

 private:
  static const size_t kChunk = 16;  // bytes per I2C transaction (small enough for any Wire buffer)

  bool command(const uint8_t* cmds, size_t n) {
    for (size_t i = 0; i < n; i += kChunk) {
      size_t len = n - i < kChunk ? n - i : kChunk;
      if (!bus_->write(addr_, 0x00, cmds + i, len)) return false;
    }
    return true;
  }

  I2cBus* bus_;
  uint8_t addr_;
  bool flip_;
  uint8_t contrast_;
  bool ready_;
  bool haveLast_;
  uint8_t last_[Canvas::kWidth * Canvas::kPages];
};

}  // namespace yt
