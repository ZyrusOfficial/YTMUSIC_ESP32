// The catalog: everything the user sets — library folders (YouTube collections), station folders
// (live streams), WiFi, Bluetooth speaker and settings. This is `config.json` schema 1, shared by
// the firmware, the Python helper and the tests (round-trip checked across languages).
// Portable code, tested on the PC: tests/host/test_core.cpp.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "mini_json.h"
#include "urltools.h"

namespace yt {

enum EntryKind : uint8_t { KIND_STREAM = 0, KIND_YOUTUBE = 1, KIND_HELPER = 2, KIND_M3U = 3 };
enum RepeatMode : uint8_t { REPEAT_OFF = 0, REPEAT_ALL = 1, REPEAT_ONE = 2 };

inline const char* kindName(uint8_t k) {
  switch (k) {
    case KIND_YOUTUBE: return "youtube";
    case KIND_HELPER: return "helper";
    case KIND_M3U: return "m3u";
    default: return "stream";
  }
}
inline uint8_t kindFromName(const char* s) {
  if (strcmp(s, "youtube") == 0) return KIND_YOUTUBE;
  if (strcmp(s, "helper") == 0) return KIND_HELPER;
  if (strcmp(s, "m3u") == 0) return KIND_M3U;
  return KIND_STREAM;
}

// One Bluetooth speaker found during inquiry.
struct BtDevice {
  char name[33] = {0};
  char mac[18] = {0};
  int rssi = -999;
};

struct Entry {
  char name[48];
  char url[192];
  uint8_t kind;
  bool enabled;
};

struct Folder {
  char name[32];
  uint8_t count;
  Entry items[16];
};

struct Catalog {
  static const int kFolders = 6;    // folders per side
  static const int kItems = 16;     // items per folder
  static const int kResolvers = 2;  // fallback chain

  // settings
  uint8_t volume;            // 0..100
  bool shuffle;
  uint8_t repeat;            // RepeatMode
  char resolvers[kResolvers][72];  // Piped/Invidious API base URLs
  // wifi
  char wifiSsid[33];
  char wifiPass[65];
  // bluetooth
  bool btAuto;
  char btMac[18];
  char btName[32];
  // content
  Folder library[kFolders];
  int libCount;
  Folder stations[kFolders];
  int staCount;
  // cloud pairing (optional): the same config is edited on a web page and fetched from
  // https://cloudHost/api/<cloudCode>; the code separates users, nothing else is private.
  char cloudHost[65];
  char cloudCode[9];
  bool cloudSync;
  uint32_t cloudRev;

  void clear() {
    memset(this, 0, sizeof(*this));
    volume = 80;
    btAuto = true;
    strcpy(resolvers[0], "https://pipedapi.kavin.rocks");
    strcpy(resolvers[1], "https://pipedapi.leptons.xyz");
    strcpy(btName, "YTMUSIC-ESP32");
  }

  int totalItems(const Folder* folders, int n) const {
    int t = 0;
    for (int i = 0; i < n; i++) t += folders[i].count;
    return t;
  }
  Entry* findEntry(const Folder* folders, int n, int folderIdx, int itemIdx) {
    if (folderIdx < 0 || folderIdx >= n) return nullptr;
    Folder& f = const_cast<Folder&>(folders[folderIdx]);
    if (itemIdx < 0 || itemIdx >= f.count) return nullptr;
    return &f.items[itemIdx];
  }
  int enabledCount(const Folder& f) const {
    int n = 0;
    for (int i = 0; i < f.count; i++)
      if (f.items[i].enabled) n++;
    return n;
  }
  // Next enabled item starting at `from` (dir = +1/-1), wrapping; -1 when none enabled.
  int nextEnabled(const Folder& f, int from, int dir) const {
    if (f.count == 0) return -1;
    int i = from;
    for (int k = 0; k < f.count; k++) {
      i = (i + dir + f.count) % f.count;
      if (f.items[i].enabled) return i;
    }
    return -1;
  }

  // ---- JSON -------------------------------------------------------------------
  bool parse(const char* json, size_t len) {
    clear();
    JsonTok* toks = jsonToks(1024);
    JsonDoc doc;
    if (!doc.parse(json, len, toks, 1024)) return false;
    int root = doc.root();
    if (root < 0 || !doc.isContainer(root)) return false;

    int t = doc.objGet(root, "settings");
    if (t >= 0) {
      long v;
      if (doc.getInt(doc.objGet(t, "volume"), &v) && v >= 0 && v <= 100) volume = (uint8_t)v;
      bool b;
      if (doc.getBool(doc.objGet(t, "shuffle"), &b)) shuffle = b;
      char r[16];
      if (doc.getString(doc.objGet(t, "repeat"), r, sizeof(r))) {
        if (strcmp(r, "all") == 0) repeat = REPEAT_ALL;
        else if (strcmp(r, "one") == 0) repeat = REPEAT_ONE;
        else repeat = REPEAT_OFF;
      }
      int rs = doc.objGet(t, "resolvers");
      for (int i = 0; i < kResolvers && rs >= 0; i++) {
        int e = doc.arrGet(rs, i);
        if (e >= 0) doc.getString(e, resolvers[i], sizeof(resolvers[i]));
      }
    }
    t = doc.objGet(root, "wifi");
    if (t >= 0) {
      doc.getString(doc.objGet(t, "ssid"), wifiSsid, sizeof(wifiSsid));
      doc.getString(doc.objGet(t, "pass"), wifiPass, sizeof(wifiPass));
    }
    t = doc.objGet(root, "bt");
    if (t >= 0) {
      bool b;
      if (doc.getBool(doc.objGet(t, "auto"), &b)) btAuto = b;
      doc.getString(doc.objGet(t, "mac"), btMac, sizeof(btMac));
      doc.getString(doc.objGet(t, "name"), btName, sizeof(btName));
      if (btName[0] == 0) strcpy(btName, "YTMUSIC-ESP32");
    }
    t = doc.objGet(root, "cloud");
    if (t >= 0) {
      doc.getString(doc.objGet(t, "host"), cloudHost, sizeof(cloudHost));
      doc.getString(doc.objGet(t, "code"), cloudCode, sizeof(cloudCode));
      bool b;
      if (doc.getBool(doc.objGet(t, "sync"), &b)) cloudSync = b;
      long v;
      if (doc.getInt(doc.objGet(t, "rev"), &v) && v >= 0) cloudRev = (uint32_t)v;
    }
    if (!parseSide(doc, doc.objGet(root, "library"), library, libCount)) return false;
    if (!parseSide(doc, doc.objGet(root, "stations"), stations, staCount)) return false;
    return true;
  }

  size_t serialize(char* out, size_t max) const {
    size_t o = 0;
    o += add(out, max, o, "{\"schema\":1,\"settings\":{\"volume\":%u,\"shuffle\":%s,\"repeat\":\"%s\",\"resolvers\":[",
             (unsigned)volume, shuffle ? "true" : "false",
             repeat == REPEAT_ALL ? "all" : repeat == REPEAT_ONE ? "one" : "off");
    for (int i = 0; i < kResolvers; i++) {
      o += add(out, max, o, "%s\"", i ? "," : "");
      o += addEscaped(out, max, o, resolvers[i]);
      o += add(out, max, o, "\"");
    }
    o += add(out, max, o, "]},\"wifi\":{\"ssid\":\"");
    o += addEscaped(out, max, o, wifiSsid);
    o += add(out, max, o, "\",\"pass\":\"");
    o += addEscaped(out, max, o, wifiPass);
    o += add(out, max, o, "\"},\"bt\":{\"auto\":%s,\"mac\":\"%s\",\"name\":\"", btAuto ? "true" : "false", btMac);
    o += addEscaped(out, max, o, btName);
    o += add(out, max, o, "\"},");
    o = serializeSide(out, max, o, "library", library, libCount);
    o += add(out, max, o, ",");
    o = serializeSide(out, max, o, "stations", stations, staCount);
    o += add(out, max, o, ",\"cloud\":{\"host\":\"");
    o += addEscaped(out, max, o, cloudHost);
    o += add(out, max, o, "\",\"code\":\"");
    o += addEscaped(out, max, o, cloudCode);
    o += add(out, max, o, "\",\"sync\":%s,\"rev\":%u}", cloudSync ? "true" : "false",
             (unsigned)cloudRev);
    o += add(out, max, o, "}");
    return o < max ? o : max - 1;
  }

  static void setStr(char* dst, size_t max, const char* src) { strCopyN(dst, max, src, strlen(src)); }

 private:
  bool parseSide(JsonDoc& doc, int arr, Folder* folders, int& count) {
    count = 0;
    if (arr < 0) return true;
    for (int f = 0; f < kFolders; f++) {
      int ftok = doc.arrGet(arr, f);
      if (ftok < 0) break;
      if (!doc.getString(doc.objGet(ftok, "name"), folders[f].name, sizeof(folders[f].name))) return false;
      int items = doc.objGet(ftok, "items");
      folders[f].count = 0;
      for (int i = 0; i < kItems; i++) {
        int it = doc.arrGet(items, i);
        if (it < 0) break;
        Entry& e = folders[f].items[i];
        memset(&e, 0, sizeof(e));
        if (!doc.getString(doc.objGet(it, "name"), e.name, sizeof(e.name))) return false;
        if (!doc.getString(doc.objGet(it, "url"), e.url, sizeof(e.url))) return false;
        char k[16];
        if (doc.getString(doc.objGet(it, "kind"), k, sizeof(k))) e.kind = kindFromName(k);
        bool b = true;
        if (doc.getBool(doc.objGet(it, "enabled"), &b)) e.enabled = b;
        e.enabled = b;
        folders[f].count++;
      }
      count++;
    }
    return true;
  }

  size_t serializeSide(char* out, size_t max, size_t o, const char* key, const Folder* folders, int count) const {
    o += add(out, max, o, "\"%s\":[", key);
    for (int f = 0; f < count; f++) {
      o += add(out, max, o, "%s{\"name\":\"", f ? "," : "");
      o += addEscaped(out, max, o, folders[f].name);
      o += add(out, max, o, "\",\"items\":[");
      for (int i = 0; i < folders[f].count; i++) {
        const Entry& e = folders[f].items[i];
        o += add(out, max, o, "%s{\"name\":\"", i ? "," : "");
        o += addEscaped(out, max, o, e.name);
        o += add(out, max, o, "\",\"kind\":\"%s\",\"url\":\"", kindName(e.kind));
        o += addEscaped(out, max, o, e.url);
        o += add(out, max, o, "\",\"enabled\":%s}", e.enabled ? "true" : "false");
      }
      o += add(out, max, o, "]}");
    }
    o += add(out, max, o, "]");
    return o;
  }

  static size_t add(char* out, size_t max, size_t o, const char* fmt, ...) {
    if (o >= max) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + o, max - o, fmt, ap);
    va_end(ap);
    return n > 0 ? (size_t)n : 0;
  }
  static size_t addEscaped(char* out, size_t max, size_t o, const char* s) {
    size_t n = 0;
    for (; *s && o + 7 < max; s++) {
      unsigned char c = (unsigned char)*s;
      if (c == '"' || c == '\\') {
        out[o++] = '\\';
        out[o++] = (char)c;
        n += 2;
      } else if (c < 0x20) {
        o += (size_t)snprintf(out + o, max - o, "\\u%04x", c);
        n += 6;
      } else {
        out[o++] = (char)c;
        n++;
      }
    }
    out[o] = 0;
    return n;
  }
};

}  // namespace yt
