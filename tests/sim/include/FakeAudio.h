// Fake ESP8266Audio + ESP32-A2DP for the simulator. The generator "decodes" by turning input
// bytes into a ramp of PCM samples at 44.1 kHz stereo — enough to exercise the real pipeline
// (sniff, MP4 demux, resampler, FIFO, A2DP pull) with deterministic output.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "sim_state.h"

// ---------------- esp_bt types + gap ----------------
typedef uint8_t esp_bd_addr_t[6];
typedef enum {
  ESP_A2D_CONNECTION_STATE_DISCONNECTED = 0,
  ESP_A2D_CONNECTION_STATE_CONNECTING = 1,
  ESP_A2D_CONNECTION_STATE_CONNECTED = 2,
  ESP_A2D_CONNECTION_STATE_DISCONNECTING = 3
} esp_a2d_connection_state_t;
#define ESP_BT_INQ_MODE_GENERAL_INQUIRY 0
inline int esp_bt_gap_start_discovery(int, int, int) {
  sim().bt.discovering = true;
  sim().bt.discoverCountdown = 2;
  return 0;
}

struct Frame {
  int16_t channel1;
  int16_t channel2;
};

// The real stack is effectively a singleton; the fake stores callbacks globally so the
// simulator can fire events into whichever instance the sketch owns.
struct SimBtHooks {
  static int32_t (*dataCb)(Frame*, int32_t);
  static bool (*ssidCb)(const char*, esp_bd_addr_t, int);
  static void (*avrcCb)(uint8_t, bool);
  static void (*stateCb)(esp_a2d_connection_state_t, void*);
};

class A2DPVolumeControl {};

class BluetoothA2DPSource {
 public:
  typedef int32_t (*data_cb)(Frame*, int32_t);
  void set_local_name(const char* n) { name_ = n; }
  void set_auto_reconnect(bool, int = 3) {}
  void set_data_callback_in_frames(data_cb cb) { SimBtHooks::dataCb = cb; }
  void set_ssid_callback(bool (*cb)(const char*, esp_bd_addr_t, int)) { SimBtHooks::ssidCb = cb; }
  void set_avrc_passthru_command_callback(void (*cb)(uint8_t, bool)) { SimBtHooks::avrcCb = cb; }
  void set_on_connection_state_changed(void (*cb)(esp_a2d_connection_state_t, void*), void* user_data = nullptr) {
    (void)user_data;
    SimBtHooks::stateCb = cb;
  }
  void set_volume_control(A2DPVolumeControl*) {}
  void set_volume(uint8_t v) { sim().bt.volume = v; }
  void cancel_discovery() {}  // real lib: sets is_end + esp_bt_gap_cancel_discovery
  void start(const char* = nullptr) {
    sim().bt.started = true;
    started_ = true;
  }
  bool is_connected() { return sim().bt.connected; }
  bool connect_to(esp_bd_addr_t peer) {
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", peer[0], peer[1], peer[2], peer[3], peer[4], peer[5]);
    sim().bt.requestLog += std::string("connect:") + mac + "\n";
    // succeed when the device was discovered, or accept any well-formed address in tests
    bool known = sim().bt.devices.empty();
    for (auto& d : sim().bt.devices)
      if (d.size() > 1 && d[1] == mac) known = true;
    if (!known) return false;
    sim().bt.connected = true;
    for (auto& d : sim().bt.devices)
      if (d.size() > 0 && d[1] == mac) sim().bt.connectedName = d[0];
    if (SimBtHooks::stateCb) SimBtHooks::stateCb(ESP_A2D_CONNECTION_STATE_CONNECTED, peer);
    return true;
  }

 private:
  std::string name_;
  bool started_ = false;
};
static BluetoothA2DPSource g_a2dpForSim;

// static hook storage (defined in sim_main.cpp)


// ---------------- ESP8266Audio ----------------
class AudioStatus {
 public:
  typedef void (*metadataCBFn)(void*, const char*, bool, const char*);
  typedef void (*statusCBFn)(void*, int, const char*);
  bool RegisterMetadataCB(metadataCBFn f, void* d) {
    mdFn = f;
    mdData = d;
    return true;
  }
  metadataCBFn mdFn = nullptr;
  void* mdData = nullptr;
};

class AudioFileSource {
 public:
  virtual ~AudioFileSource() {}
  virtual bool open(const char*) { return true; }
  virtual uint32_t read(void* data, uint32_t len) {
    (void)data;
    (void)len;
    return 0;
  }
  virtual uint32_t readNonBlock(void* data, uint32_t len) { return read(data, len); }
  virtual bool seek(int32_t, int) { return false; }
  virtual bool close() {
    isOpen_ = false;
    return true;
  }
  virtual bool isOpen() { return isOpen_; }
  virtual uint32_t getSize() { return 0; }
  virtual uint32_t getPos() { return 0; }
  virtual bool loop() { return true; }
  virtual bool RegisterMetadataCB(AudioStatus::metadataCBFn fn, void* data) {
    cb_.RegisterMetadataCB(fn, data);
    return true;
  }
  AudioStatus cb_;
  bool isOpen_ = true;
};

class AudioOutput {
 public:
  virtual ~AudioOutput() {}
  virtual bool SetRate(int hz) {
    hertz = hz;
    return true;
  }
  virtual bool SetChannels(int chan) {
    channels = chan;
    return true;
  }
  virtual bool SetGain(float f) {
    gain = f;
    return true;
  }
  virtual bool begin() { return true; }
  virtual bool ConsumeSample(int16_t sample[2]) {
    (void)sample;
    return true;
  }
  virtual bool stop() { return true; }
  virtual void flush() {}
  virtual bool loop() { return true; }
  int hertz = 44100;
  int channels = 2;
  float gain = 1.0f;
};

class AudioFileSourceICYStream : public AudioFileSource {
 public:
  AudioFileSourceICYStream() {}
  explicit AudioFileSourceICYStream(const char* url) { open(url); }
  bool open(const char* url) override {
    std::string u = url ? url : "";
    std::string path;
    size_t scheme = u.find("://");
    size_t start = scheme != std::string::npos ? u.find('/', scheme + 3) : 0;
    path = start != std::string::npos ? u.substr(start) : "/";
    size_t q = path.find('?');
    if (q != std::string::npos) path = path.substr(0, q);
    int status = 0;
    body_ = sim().fetchBody(path, &status);
    pos_ = 0;
    isOpen_ = status == 200 && !body_.empty();
    return isOpen_;
  }
  uint32_t read(void* data, uint32_t len) override {
    if (pos_ >= body_.size()) {
      isOpen_ = false;
      return 0;
    }
    uint32_t n = (uint32_t)(body_.size() - pos_);
    if (n > len) n = len;
    if (n > 512) n = 512;  // streams trickle in
    memcpy(data, body_.data() + pos_, n);
    pos_ += n;
    return n;
  }

 private:
  std::string body_;
  size_t pos_ = 0;
};

class AudioFileSourceBuffer : public AudioFileSource {
 public:
  AudioFileSourceBuffer(AudioFileSource* in, uint32_t) : in_(in) {}
  AudioFileSourceBuffer(AudioFileSource* in, void*, uint32_t) : in_(in) {}
  uint32_t read(void* data, uint32_t len) override { return in_ ? in_->read(data, len) : 0; }
  bool isOpen() override { return in_ && in_->isOpen(); }

 private:
  AudioFileSource* in_;
};

class AudioGenerator {
 public:
  virtual ~AudioGenerator() {}
  virtual bool begin(AudioFileSource* source, AudioOutput* output) {
    src_ = source;
    out_ = output;
    running_ = true;
    if (out_) {
      out_->SetRate(44100);
      out_->SetChannels(2);
    }
    return true;
  }
  virtual bool loop() {
    if (!running_ || !src_) return false;
    uint8_t buf[256];
    uint32_t n = src_->read(buf, sizeof(buf));
    if (n == 0) {
      running_ = false;
      return false;
    }
    // "decode": every 8 input bytes become one stereo sample pair on a ramp
    uint32_t samples = n / 8;
    if (samples == 0) samples = 1;
    for (uint32_t i = 0; i < samples && out_; i++) {
      int16_t s[2];
      ramp_ = (int16_t)(ramp_ + 16);
      s[0] = ramp_;
      s[1] = ramp_;
      out_->ConsumeSample(s);
    }
    return true;
  }
  virtual bool stop() {
    running_ = false;
    return true;
  }
  virtual bool isRunning() { return running_; }

 protected:
  AudioFileSource* src_ = nullptr;
  AudioOutput* out_ = nullptr;
  bool running_ = false;
  int16_t ramp_ = 0;
};

class AudioGeneratorMP3 : public AudioGenerator {};
class AudioGeneratorAAC : public AudioGenerator {};
