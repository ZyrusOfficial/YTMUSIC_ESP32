// Fake Arduino core for the simulator (see sim_state.h). Time advances via millis()/delay().
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "sim_state.h"

#define INPUT_PULLUP 2
#define LOW 0
#define HIGH 1
#define PROGMEM

inline uint64_t micros() { return sim().timeUs; }
inline uint32_t millis() { return (uint32_t)(sim().timeUs / 1000); }
inline void delay(uint32_t ms) { sim().timeUs += (uint64_t)ms * 1000; }
inline void delayMicroseconds(uint32_t us) { sim().timeUs += us; }
inline void pinMode(uint8_t, int) {}
inline int digitalRead(uint8_t pin) { return sim().pressedPins.count(pin) ? LOW : HIGH; }
inline void yield() {}
inline uint32_t esp_random() {
  static uint32_t x = 12345;
  x = x * 1664525u + 1013904223u;
  return x;
}
inline size_t esp_get_free_heap_size() { return 180000; }
inline bool psramFound() { return true; }

struct EspClass {
  void restart() { sim().restarts++; }
};
static EspClass ESP;

struct SerialClass {
  void begin(unsigned long) {}
  int available() { return (int)(sim().serialIn.size() - sim().serialInPos); }
  int read() {
    if (sim().serialInPos >= sim().serialIn.size()) return -1;
    return (unsigned char)sim().serialIn[sim().serialInPos++];
  }
  void println(const char* s) { sim().serialOut += s; sim().serialOut += "\n"; }
  void println(const std::string& s) { sim().serialOut += s + "\n"; }
  void print(const char* s) { sim().serialOut += s; }
  void printf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    sim().serialOut += buf;
  }
};
static SerialClass Serial;

class Print {
 public:
  virtual ~Print() {}
  virtual size_t write(uint8_t) { return 1; }
  size_t print(const char*) { return 0; }
  size_t println(const char*) { return 0; }
};
class Printable {};
