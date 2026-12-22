// Fake WiFi / WiFiClient / WiFiClientSecure backed by the NetSim file server (sim_state.h).
#pragma once
#include <stdio.h>
#include <string.h>
#include <string>
#include "sim_state.h"

#define WL_CONNECTED 3
#define WL_DISCONNECTED 6
#define WIFI_STA 1

struct IPAddress {
  std::string s = "192.168.1.77";
  std::string toString() const { return s; }
};

class WiFiClass {
 public:
  void mode(int) {}
  void persistent(bool) {}
  void setAutoReconnect(bool) {}
  void begin(const char* ssid, const char* pass) {
    sim().net.ssid = ssid ? ssid : "";
    // a known SSID with any password connects unless "offline" is injected
    sim().net.wifiUp = (ssid && ssid[0]) && !sim().net.faults.count("offline") &&
                      (pass ? strstr(pass, "wrongpass") == nullptr : true);
  }
  int status() { return sim().net.wifiUp ? WL_CONNECTED : WL_DISCONNECTED; }
  int32_t RSSI() { return -55; }
  int32_t RSSI(int) { return -55; }
  std::string SSID() { return sim().net.ssid; }
  std::string SSID(int i) {
    if (i >= 0 && i < (int)sim().net.aps.size()) return sim().net.aps[i].first;
    return "";
  }
  IPAddress localIP() { IPAddress a; return a; }
  void disconnect() { sim().net.wifiUp = false; }
  int scanNetworks(bool) {
    scanDeadline_ = sim().timeUs + 2000000;  // 2 s
    sim().net.scanCountdown = 2;
    return -1;
  }
  int scanComplete() {
    if (sim().net.scanCountdown < 0) return -2;
    if (sim().timeUs < scanDeadline_) return -1;
    return (int)sim().net.aps.size();
  }
  void scanDelete() { sim().net.scanCountdown = -1; }

 private:
  uint64_t scanDeadline_ = 0;
};
static WiFiClass WiFi;

// HTTP client fake: serves files from sim().net.serverDir keyed by a sanitized request path.
class WiFiClient {
 public:
  virtual ~WiFiClient() {}
  void setTimeout(uint32_t t) { sim().net.timeoutMs = t; }  // regression guard for the 15ms bug
  void stop() { connected_ = false; }
  bool connect(const char* host, int port) {
    connected_ = !sim().net.faults.count("offline");
    (void)host;
    (void)port;
    return connected_;
  }
  size_t printf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    request_ += buf;
    // parse "GET <path> HTTP/1.0"
    std::string path;
    const char* g = strstr(buf, "GET ");
    if (g) {
      const char* p = g + 4;
      const char* e = strchr(p, ' ');
      if (e) path.assign(p, e);
    }
    // strip query
    size_t q = path.find('?');
    if (q != std::string::npos) path = path.substr(0, q);
    int status = 0;
    std::string body = sim().fetchBody(path, &status);
    char head[128];
    snprintf(head, sizeof(head), "HTTP/1.0 %d OK\r\nContent-Length: %zu\r\n\r\n", status, body.size());
    response_ = head + body;
    pos_ = 0;
    return strlen(buf);
  }
  int available() { return (int)(response_.size() - pos_); }
  bool connected() { return connected_ && pos_ < response_.size(); }
  int read() {
    if (pos_ >= response_.size()) return -1;
    return (unsigned char)response_[pos_++];
  }
  int read(uint8_t* d, size_t n) {
    size_t got = 0;
    while (got < n && pos_ < response_.size()) d[got++] = (uint8_t)response_[pos_++];
    return (int)got;
  }

 protected:
  std::string request_, response_;
  size_t pos_ = 0;
  bool connected_ = false;
};

class WiFiClientSecure : public WiFiClient {
 public:
  void setInsecure() {}
};
