// Real-library API check: compiles the firmware's usage of ESP32-A2DP and
// ESP8266Audio against the ACTUAL library headers (fetched fresh from GitHub by
// run_build_check.py), so drift between our calls and the current library APIs
// fails here instead of on the user's Arduino build.
#include <Arduino.h>
#include "bt_link.h"
#include "audio_engine.h"

// Force the exact API surface the sketch uses to be type-checked.
static int32_t frames(Frame*, int32_t) { return 0; }  // Frame is the ESP32-A2DP type
static void onState(int) {}
static void onAvrc(int) {}

void checkApi() {
  yt::BtLink bt;
  bt.begin(frames, onState, onAvrc);
  bt.scanStart();
  (void)bt.scanning();
  (void)bt.scanCount();
  (void)bt.connectTo(0);
  bt.connectMac("aa:bb:cc:11:22:33");
  (void)bt.connected();
  bt.setVolume(80);

  yt::AudioEngine engine;
  engine.begin();
  engine.play("https://example/x.mp3", 80);
  engine.playLive("https://example/master.m3u8", 80);
  engine.pump();
  (void)engine.ended();
  (void)engine.stalled(millis());
  (void)engine.kind();
  engine.stop();
}

int main() {
  checkApi();
  return 0;
}
