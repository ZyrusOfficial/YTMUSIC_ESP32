// WiFi management: connect, scan, RSSI, and the power-save mode Bluetooth needs while both
// radios share the antenna (esp_wifi_set_ps(WIFI_PS_MIN_MODEM) — see PLAN.md research notes).
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include "config.h"

namespace yt {

class NetWifi {
 public:
  void begin() {
    WiFi.mode(WIFI_STA);
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
  }

  bool join(const char* ssid, const char* pass, uint32_t timeoutMs = WIFI_TIMEOUT_MS) {
    if (ssid == nullptr || ssid[0] == 0) return false;
    WiFi.disconnect();
    WiFi.begin(ssid, (pass && pass[0]) ? pass : nullptr);  // open APs reject an empty-string passphrase
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
      delay(50);
    }
    if (WiFi.status() == WL_CONNECTED) {
      applyPowerSave();
      return true;
    }
    return false;
  }

  void applyPowerSave() {
    // Required while Bluetooth is active (the proven webradio recipe).
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  }

  bool connected() const { return WiFi.status() == WL_CONNECTED; }
  int rssi() const { return connected() ? (int)WiFi.RSSI() : -127; }
  const char* ip() {
    snprintf(ipBuf_, sizeof(ipBuf_), "%s", connected() ? WiFi.localIP().toString().c_str() : "");
    return ipBuf_;
  }
  const char* ssid() {
    snprintf(ssidBuf_, sizeof(ssidBuf_), "%s", connected() ? WiFi.SSID().c_str() : "");
    return ssidBuf_;
  }

  // Starts an async scan; call scanCount()/scanResult() after ~2-4 s.
  void scanStart() { WiFi.scanNetworks(true); }
  int scanCount() { return WiFi.scanComplete(); }  // -1 running, -2 not started
  bool scanResult(int i, char* ssid, size_t max, int* rssiOut) {
    if (scanCount() <= 0 || i >= scanCount()) return false;
    snprintf(ssid, max, "%s", WiFi.SSID(i).c_str());
    if (rssiOut) *rssiOut = (int)WiFi.RSSI(i);
    return true;
  }
  void scanClear() { WiFi.scanDelete(); }

 private:
  char ipBuf_[16] = {0};
  char ssidBuf_[33] = {0};
};

}  // namespace yt
