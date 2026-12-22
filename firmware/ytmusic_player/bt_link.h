// Bluetooth speaker link: the ESP32 acts as an A2DP audio source (music sender) and streams
// decoded PCM to the speaker. Wraps pschatzmann/ESP32-A2DP: discovery-based scanning for the UI,
// explicit connect_to() for the picked speaker, auto-reconnect to the remembered one, and AVRCP
// passthrough (the speaker's own play/pause/next buttons).
//
// Coexistence notes (PLAN.md §3): WiFi runs in WIFI_PS_MIN_MODEM (net_wifi.h) while this is
// active. All public methods except dataCallback()/state accessors run on the loop task; A2DP
// events arrive on the BT task and are only written into atomics/small buffers here.
#pragma once
#include <Arduino.h>
#include <string.h>
#include "BluetoothA2DPSource.h"
// BT GAP header: ESP-IDF renamed esp_bt_gap_api.h -> esp_gap_bt_api.h in IDF 5
// (Arduino ESP32 core 3.x). Accept either so both cores compile.
#if defined(__has_include)
#  if __has_include(<esp_gap_bt_api.h>)
#    include <esp_gap_bt_api.h>
#  elif __has_include(<esp_bt_gap_api.h>)
#    include <esp_bt_gap_api.h>
#  else
#    error "No BT GAP header found (esp_gap_bt_api.h / esp_bt_gap_api.h) - install the ESP32 board package"
#  endif
#else
#  include "esp_bt_gap_api.h"
#endif
#include "config.h"
#include "catalog.h"  // BtDevice

namespace yt {

class BtLink {
 public:
  typedef int32_t (*FrameCb)(Frame* frames, int32_t count);

  void begin(FrameCb frames, void (*onState)(int), void (*onAvrc)(int)) {
    framesCb_ = frames;
    onState_ = onState;
    onAvrc_ = onAvrc;
    self_ = this;
    src_.set_local_name(BT_LOCAL_NAME);
    src_.set_auto_reconnect(true);
    src_.set_data_callback_in_frames(trampoline);
    src_.set_ssid_callback(onDiscovered);
    src_.set_avrc_passthru_command_callback(onPassthru);
    src_.set_on_connection_state_changed(onConnection);
    src_.set_volume(volumeToA2dp(80));
    src_.start();  // no name list: we manage connections with connectTo()
    started_ = true;
  }

  bool started() const { return started_; }
  bool connected() { return started_ && src_.is_connected(); }

  // ---- scanning (device discovery for the UI) ----
  void scanStart() {
    scanCount_ = 0;
    scanning_ = true;
    scanStartMs_ = millis();
    // cancel_discovery() sets the lib's is_end flag so its GAP handler does NOT restart
    // inquiry forever when we always return false from the ssid callback (source: the
    // "Device discovery failed, continue to discover..." branch in BluetoothA2DPSource.cpp)
    src_.cancel_discovery();
    esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0);
  }
  // Ends the scan window: stop the radio inquiry so it cannot interfere with connect.
  void scanStop() {
    scanning_ = false;
    src_.cancel_discovery();
  }
  bool scanning() const { return scanning_ && (millis() - scanStartMs_) < BT_SCAN_MS; }
  int scanCount() const { return scanCount_; }
  const BtDevice& scanResult(int i) const { return scan_[i]; }

  bool connectTo(int idx) {
    if (idx < 0 || idx >= scanCount_) return false;
    return connectMac(scan_[idx].mac, scan_[idx].name);
  }
  bool connectMac(const char* mac, const char* name = nullptr) {
    esp_bd_addr_t bda;
    if (!parseMac(mac, bda)) return false;
    if (name && name[0]) snprintf(pendingName_, sizeof(pendingName_), "%s", name);
    scanning_ = false;
    // never connect while an inquiry is still running - it is flaky and the lib's
    // reconnect logic expects discovery to be stopped before esp_a2d_connect
    src_.cancel_discovery();
    return src_.connect_to(bda);
  }

  void setVolume(int pct) { src_.set_volume(volumeToA2dp(pct)); }

  const char* connectedName() const { return connectedName_; }

 private:
  static BtLink* self_;
  BluetoothA2DPSource src_;
  FrameCb framesCb_ = nullptr;
  void (*onState_)(int) = nullptr;
  void (*onAvrc_)(int) = nullptr;
  bool started_ = false;
  bool scanning_ = false;
  uint32_t scanStartMs_ = 0;
  BtDevice scan_[12];
  int scanCount_ = 0;
  char connectedName_[32] = {0};
  char pendingName_[32] = {0};  // display name of the device we last tried to connect

  static uint8_t volumeToA2dp(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return (uint8_t)((pct * 127) / 100);
  }

  static int32_t trampoline(Frame* frames, int32_t count) {
    if (self_ && self_->framesCb_) return self_->framesCb_(frames, count);
    for (int32_t i = 0; i < count; i++) {
      frames[i].channel1 = 0;
      frames[i].channel2 = 0;
    }
    return count;
  }

  static bool onDiscovered(const char* name, esp_bd_addr_t address, int rssi) {
    if (self_) self_->record(name, address, rssi);
    return false;  // never auto-connect to a random sighting; the user picks
  }

  void record(const char* name, esp_bd_addr_t address, int rssi) {
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
             address[0], address[1], address[2], address[3], address[4], address[5]);
    for (int i = 0; i < scanCount_; i++) {
      if (strcmp(scan_[i].mac, mac) == 0) {
        scan_[i].rssi = rssi;
        return;
      }
    }
    if (scanCount_ >= (int)(sizeof(scan_) / sizeof(scan_[0]))) return;
    BtDevice& d = scan_[scanCount_++];
    snprintf(d.name, sizeof(d.name), "%s", name && name[0] ? name : "(no name)");
    snprintf(d.mac, sizeof(d.mac), "%s", mac);
    d.rssi = rssi;
  }

  // current ESP32-A2DP passes the peer/user data as void*; older releases used esp_bd_addr_t.
  // The argument is unused, so the void* form compiles against the latest library API.
  // Passes the esp_a2d_connection_state_t value straight through (0=DISCONNECTED,
  // 1=CONNECTING, 2=CONNECTED; 3=DISCONNECTING is ignored) so the loop's mapping to
  // BtState cannot drift out of sync again. This was inverted once already.
  static void onConnection(esp_a2d_connection_state_t state, void* bda) {
    (void)bda;
    if (!self_) return;
    if (state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
      snprintf(self_->connectedName_, sizeof(self_->connectedName_), "%s",
               self_->pendingName_[0] ? self_->pendingName_ : "speaker");
      if (self_->onState_) self_->onState_(2);
    } else if (state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
      self_->connectedName_[0] = 0;
      if (self_->onState_) self_->onState_(0);
    } else if (state == ESP_A2D_CONNECTION_STATE_CONNECTING) {
      if (self_->onState_) self_->onState_(1);
    }
  }

  static void onPassthru(uint8_t key, bool isPressed) {
    if (!self_ || !isPressed || !self_->onAvrc_) return;
    // AVRCP passthrough ids: 0x44 play, 0x46 pause, 0x45 stop, 0x4B next, 0x4C prev
    int cmd = -1;
    switch (key) {
      case 0x44: cmd = 1; break;  // play
      case 0x46: cmd = 2; break;  // pause
      case 0x45: cmd = 0; break;  // stop
      case 0x4B: cmd = 3; break;  // next
      case 0x4C: cmd = 4; break;  // prev
      default: return;
    }
    self_->onAvrc_(cmd);
  }

  static bool parseMac(const char* mac, esp_bd_addr_t out) {
    unsigned v[6];
    if (sscanf(mac, "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)v[i];
    return true;
  }
};

BtLink* BtLink::self_ = nullptr;

}  // namespace yt
