// Adapted from CHIPTUNE32 (github.com/ZyrusOfficial/CHIPTUNE32) by the same author — reused with permission.
// ESP32 side of the screen connection: I2C through the Arduino Wire library.
#pragma once
#if defined(ARDUINO)
#include <Arduino.h>
#include <Wire.h>
#include "ssd1306.h"

class WireBus : public yt::I2cBus {
 public:
  bool begin(uint8_t sda, uint8_t scl) {
    Wire.begin((int)sda, (int)scl);
    Wire.setClock(400000);
    return true;
  }
  bool write(uint8_t addr, uint8_t control, const uint8_t* data, size_t len) override {
    Wire.beginTransmission(addr);
    Wire.write(control);
    Wire.write(data, len);
    return Wire.endTransmission() == 0;
  }
};
#endif
