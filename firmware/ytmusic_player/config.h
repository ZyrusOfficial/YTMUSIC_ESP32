// Settings for the YouTube/BT-speaker player. Pins match the tested CHIPTUNE32 hardware
// (classic ESP32 dev board, GPIO numbers): 0.91" SSD1306 OLED on I2C, 4 buttons to GND.
#pragma once
#include <stdint.h>
#if defined(__has_include) && __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

// ---- screen: 0.91 inch 128 x 32 OLED (SSD1306), I2C ----
static const bool USE_DISPLAY = true;
static const uint8_t OLED_SDA = 21;
static const uint8_t OLED_SCL = 22;
static const uint8_t OLED_ADDRESSES[2] = {0x3C, 0x3D};  // tried in this order
static const bool OLED_FLIP = false;
static const uint8_t OLED_CONTRAST = 0x8F;
static const uint8_t OLED_DIM_CONTRAST = 0x10;
static const uint32_t SCREEN_DIM_MS = 30000;
static const uint32_t SCREEN_OFF_MS = 120000;
static const uint16_t MARQUEE_PX_PER_SEC = 30;
static const uint16_t MARQUEE_HOLD_MS = 1200;

// ---- four buttons between the GPIO and GND (internal pull-ups) ----
static const uint8_t BUTTON_PINS[4] = {13, 14, 18, 19};  // UP, DOWN, CONFIRM, BACK

// ---- network ----
static const uint32_t WIFI_TIMEOUT_MS = 20000;
static const bool TLS_INSECURE = true;   // Piped instances have varied certs; keep it simple
static const uint32_t RESOLVE_TIMEOUT_MS = 12000;
static const uint32_t HTTP_TIMEOUT_MS = 15000;

// ---- bluetooth ----
static const char* BT_LOCAL_NAME = "YTMUSIC-ESP32";

// ---- cloud pairing (optional): your own Cloudflare Pages deployment of cloudflare/.
// The PAIR screen shows a per-device code; the web page edits the device's config at
// https://CLOUD_HOST/api/<code>. Leave "" to disable. Can also be set in config.json (cloud.host).
// The official deployment; compiled in so pairing needs zero manual configuration.
static const char* CLOUD_HOST = "https://ytmusic-esp32.pages.dev";  // what the speaker sees
static const uint32_t BT_SCAN_MS = 12000;

// ---- playback ----
static const uint32_t STALL_TIMEOUT_MS = 15000;   // no decoded audio for this long -> next item
static const int VOLUME_DEFAULT = 80;             // 0..100 (mapped to A2DP 0..127)

// ---- limits (match catalog.h) ----
static const int MAX_TRACKS = 100;
