// Software model of the hardware the sketch talks to: clock, button pins, LittleFS directory,
// HTTP server (file-backed + fault injection), Bluetooth link, A2DP PCM sink, SSD1306 GDDRAM,
// serial port. Test code only. (Architecture adapted from CHIPTUNE32's simulator.)
#pragma once
#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

struct OledModel {
  bool present = true;
  uint8_t addr = 0x3C;
  bool on = true;
  int contrast = 0x8F;
  int badCommands = 0;
  uint8_t gddram[512] = {0};
  int colStart = 0, colEnd = 127, pageStart = 0, pageEnd = 3, curCol = 0, curPage = 0;
  bool inData = false;

  void command(uint8_t cmd) {
    if (cmd == 0x21) { /* set col window: 2 more bytes handled by caller */ }
  }
  void applyCommand(const uint8_t* d, size_t n) {
    size_t i = 0;
    while (i < n) {
      uint8_t c = d[i++];
      switch (c) {
        case 0x21:
          if (i + 2 <= n) {
            colStart = d[i];
            colEnd = d[i + 1];
            curCol = colStart;
            i += 2;
          }
          break;
        case 0x22:
          if (i + 2 <= n) {
            pageStart = d[i];
            pageEnd = d[i + 1];
            curPage = pageStart;
            i += 2;
          }
          break;
        case 0x81:
          if (i < n) contrast = d[i++];
          break;
        case 0xAF: on = true; break;
        case 0xAE: on = false; break;
        default: break;  // init sequence etc: accepted silently
      }
    }
  }
  void applyData(const uint8_t* d, size_t n) {
    for (size_t k = 0; k < n; k++) {
      if (curPage >= 0 && curPage < 4 && curCol >= 0 && curCol < 128) {
        gddram[curPage * 128 + curCol] = d[k];
      }
      curCol++;
      if (curCol > colEnd) {
        curCol = colStart;
        curPage++;
        if (curPage > pageEnd) curPage = pageStart;
      }
    }
  }
};

struct BtSim {
  bool started = false;
  bool connected = false;
  bool discovering = false;
  int discoverCountdown = 0;
  std::vector<std::vector<std::string>> devices;  // name, mac, rssi
  std::string connectedName;
  int volume = 0;
  uint32_t framesPulled = 0;
  uint32_t nonZeroFrames = 0;
  int16_t lastSample = 0;
  std::string requestLog;  // connect_to attempts
};

struct NetSim {
  std::string serverDir;
  bool wifiUp = false;
  uint32_t timeoutMs = 0;  // last Stream::setTimeout seen by WiFiClient (guard: >= 1000)
  std::string ssid, ip = "192.168.1.77";
  std::vector<std::pair<std::string, int>> aps;  // ssid, rssi
  int scanCountdown = -1;                        // -1 idle
  std::set<std::string> faults;                  // "offline", "http500", "slow"
  std::map<std::string, int> hits;               // path -> hit count
  std::string lastRequest;
};

struct SimState {
  uint64_t timeUs = 0;
  std::set<int> pressedPins;
  std::string serialIn, serialOut;
  size_t serialInPos = 0;  // read cursor for Serial.read()
  std::string flashDir = "/tmp/ytmusic_sim_flash";
  OledModel oled;
  BtSim bt;
  NetSim net;
  int restarts = 0;
  bool littleFsFormatted = false;

  // helpers used by the fake hardware classes
  std::string fetchBody(const std::string& path, int* status) {
    *status = 404;
    if (net.faults.count("offline")) return "";
    if (net.faults.count("http500")) {
      *status = 500;
      return "";
    }
    net.hits[path]++;
    net.lastRequest = path;
    std::string name = path;
    for (char& c : name)
      if (!isalnum((unsigned char)c)) c = '_';
    std::string file = net.serverDir + "/" + name + ".body";
    FILE* f = fopen(file.c_str(), "rb");
    if (!f) return "";
    std::string out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    *status = 200;
    return out;
  }
};

inline SimState& sim() {
  static SimState s;
  return s;
}
