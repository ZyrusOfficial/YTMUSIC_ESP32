// LittleFS persistence for config.json (the Catalog). The file is human-editable and is also
// produced/consumed by tools/ytmusic_helper — schema 1, see PLAN.md.
#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include "catalog.h"

namespace yt {

class StorageFs {
 public:
  bool begin() { return LittleFS.begin(true); }  // format on first boot

  bool load(Catalog& cat) {
    File f = LittleFS.open("/config.json", "r");
    if (!f) return false;
    size_t n = f.size();
    if (n == 0 || n > 32768) {
      f.close();
      return false;
    }
    char* buf = (char*)malloc(n + 1);
    if (!buf) {
      f.close();
      return false;
    }
    size_t got = f.read((uint8_t*)buf, n);
    f.close();
    buf[got] = 0;
    bool ok = cat.parse(buf, got);
    free(buf);
    return ok;
  }

  bool save(const Catalog& cat) {
    char* buf = (char*)malloc(8192);
    if (!buf) return false;
    size_t n = cat.serialize(buf, 8192);
    File f = LittleFS.open("/config.json", "w");
    if (!f) {
      free(buf);
      return false;
    }
    size_t wrote = f.write((const uint8_t*)buf, n);
    f.close();
    free(buf);
    return wrote == n;
  }

  bool exists() { return LittleFS.exists("/config.json"); }
};

}  // namespace yt
