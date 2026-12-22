# YTMUSIC_ESP32 — Plan

Repurpose the CHIPTUNE32 hardware (classic ESP32 + 0.91" SSD1306 OLED + 4 buttons) into a
**YouTube / Internet-radio player that streams to a Bluetooth speaker**, with the whole library
and station set controllable from the on-screen UI.

This document is the plan of record: research findings, architecture, data model, UI map,
module layout, verification strategy (what runs in CI-style sandbox vs. what runs on hardware),
milestones, and risks.

---

## 1. Goal

- Play **your YouTube library** (playlists, folders/collections — no account needed, links-based)
  and **your chosen live stations** (internet radio), audio going out to a **Bluetooth speaker**.
- Everything is **toggled and set from the UI** on the LED screen: browse folders, play, enable/disable
  items, scan & pair the BT speaker, join WiFi, volume, shuffle/repeat, resolver selection.
- Two ways to feed the library:
  1. **Link-based (preferred, no account):** paste a few YouTube playlist/collection links into a
     config file (`config.json`) — the device resolves them at runtime through a no-account API
     (Piped-compatible; Invidious-compatible as fallback).
  2. **Companion helper (optional, most reliable, supports private/"saved" playlists):** a small
     Python tool on your PC resolves any YouTube link with `yt-dlp` (optionally with your cookies),
     serves plain HTTP audio streams to the device, validates station URLs and generates the config.
- Live stations are plain HTTP(S) MP3/AAC (Icecast/Shoutcast) URLs — these play natively.

## 2. Hardware (wiring reference — from the tested CHIPTUNE32 build)

Classic ESP32 dev board (BT Classic capable: WROOM-32 works; **WROVER with PSRAM strongly
recommended** — see risks). Same wiring as CHIPTUNE32 minus the buzzers:

| Part                | Pin(s)             | Notes                                            |
|---------------------|--------------------|--------------------------------------------------|
| OLED SSD1306 128x32 | SDA GPIO21, SCL GPIO22, addr 0x3C (fallback 0x3D) | I2C 400 kHz, 3.3 V         |
| Button UP           | GPIO13 → GND       | internal pull-up                                 |
| Button DOWN         | GPIO14 → GND       | internal pull-up                                 |
| Button CONFIRM      | GPIO18 → GND       | internal pull-up                                 |
| Button BACK         | GPIO19 → GND       | internal pull-up                                 |
| Buzzers (unused)    | GPIO25/26/27/32    | kept free; audio now goes to the BT speaker      |
| Bluetooth speaker   | wireless (A2DP)    | any A2DP sink (JBL, Sony, Anker, …)              |
| Power               | 5 V stable supply  | BT TX peaks ~130 mA, WiFi ~500 mA — no weak USB ports |

## 3. Research findings (what the code is built on)

1. **WiFi + BT Classic on one ESP32 works, with care.** The radio is time-shared (TDM). The proven
   recipe from [c5e3/esp32-webradio-bluetooth-streamer](https://github.com/c5e3/esp32-webradio-bluetooth-streamer)
   (WiFi webradio → decode → A2DP speaker, exactly our data path):
   `esp_wifi_set_ps(WIFI_PS_MIN_MODEM)` while BT is active, `huge_app` partition (BT-Classic + WiFi
   + decoders exceed the default app slot), 240 MHz, and buffers in PSRAM. Underruns are padded with
   silence and faded in — never restarted at full volume. Frame-aligned PCM FIFO between decoder
   (loop task) and A2DP (BT task) — a byte FIFO that misaligns frames turns audio into noise.
2. **A2DP source API** — [pschatzmann/ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP):
   `BluetoothA2DPSource` with `set_data_callback(_in_frames)`, `set_ssid_callback(name, addr, rssi)`
   (also usable as a discovery sink for the scan list), `connect_to(addr)`, `set_auto_reconnect`,
   last-connection memory in NVS, `set_volume` (0..127, AVRCP absolute volume), AVRCP passthru
   callback (play/pause from the speaker's own buttons).
3. **Streaming decode** — [earlephilhower/ESP8266Audio](https://github.com/earlephilhower/ESP8266Audio):
   `AudioFileSourceICYStream` (ICY radio + titles), `AudioFileSourceBuffer` (jitter buffer),
   `AudioGeneratorMP3` and `AudioGeneratorAAC` (Helix decoders; AAC = ADTS). Chosen over
   arduino-audio-tools because its API is flat, easy to simulate on the host (see §7), and it is in
   the Arduino Library Manager (easier install for the user). Rate/channel conversion to the
   44.1 kHz stereo A2DP needs is done by our own linear resampler (the proven project does the same).
4. **YouTube without an account** — [Piped API](https://docs.piped.video/docs/api-documentation/)
   (`{api}/playlists/{id}` → track list; `{api}/streams/{id}` → `audioStreams[].url` proxied audio;
   `nextpage` pagination; live streams expose `hls`). Public instances:
   `pipedapi.kavin.rocks`, `pipedapi.leptons.xyz`, `api.piped.yt`, … (keep the base URL configurable;
   the helper can refresh the list). [Invidious](https://docs.invidious.io/api/) `/api/v1/videos/{id}`
   → `adaptiveFormats` is supported as a fallback response shape.
   YouTube serves audio as **AAC in (fragmented) MP4** (`audio/mp4`, itag 140) or Opus/WebM —
   never MP3. Opus is out of scope; **MP4→ADTS demuxing on the device** unlocks `audio/mp4`
   everywhere (Piped streams, helper streams, direct `.m4a` URLs) without transcoding.
   Private/"saved" playlists require account cookies — that is the helper's job (`cookies.txt`).
5. **UI/hardware reference** — [ZyrusOfficial/CHIPTUNE32](https://github.com/ZyrusOfficial/CHIPTUNE32):
   SSD1306 driver without libraries, 5x7 font canvas, 4-button debouncer, and — most importantly —
   its **verification architecture**: portable logic tested on the PC, the real sketch run against
   simulated hardware (fake flash, fake web server, fake OLED chip with GDDRAM model, scripted
   buttons), plus compile-checks against Arduino stubs. We reuse all of it (adapted, credited).

## 4. Architecture

```
                ┌────────────────────────────── classic ESP32 ──────────────────────────────┐
   WiFi ───────►│ net_wifi ── http_fetch ──► piped.h (resolve playlist / stream URL)        │
                │        └──► audio stream ──► sniff ──► MP3 / AAC-ADTS / MP4-demux ──► ADTS│
                │                                     └─► Helix decode ──► resample 44.1k  │
                │                                          └─► PCM FIFO ──► A2DP (SBC) ──┐  │
   BT speaker ◄─│ bt_link (BluetoothA2DPSource: scan/connect/reconnect/AVRCP) ◄───────────┘  │
                │                                                                           │
   OLED+keys ──►│ keypad ──► ui_model (portable state machine) ──► canvas ──► ssd1306       │
                │ storage_fs (LittleFS: config.json = catalog + wifi + bt + settings)       │
                └───────────────────────────────────────────────────────────────────────────┘
   Optional PC: tools/ytmusic_helper  — yt-dlp resolution, proxied streams, config generator,
                station checker, cookie support for private playlists.
```

**Playback flows**

- *Station (stream kind)*: play URL → sniff content (MP3 / AAC ADTS / M4A) → decode → speaker.
  ICY `StreamTitle` updates the screen. Stall watchdog (>15 s dry) auto-advances to the next
  enabled station in the folder.
- *Library (youtube kind)*: open collection → `GET {resolver}/playlists/{id}` → track list on
  screen → pick/next/prev → `GET {resolver}/streams/{videoId}` → pick best `audio/mp4` URL →
  play like a station (MP4 demux path). End-of-track auto-advances. If the resolver fails, the UI
  offers the next resolver instance; the helper URL style (`kind:"helper"`) is a plain stream.
- *M3U kind*: fetch `.m3u/.m3u8` (non-HLS) list → treat entries like a folder of streams.

**Config (`config.json`, schema 1)** — shared by firmware, helper and tests:

```json
{
  "schema": 1,
  "settings": {"volume": 80, "shuffle": false, "repeat": "off",
               "resolvers": ["https://pipedapi.kavin.rocks", "https://pipedapi.leptons.xyz"]},
  "wifi": {"ssid": "HomeWiFi", "pass": "secret"},
  "bt": {"auto": true, "mac": "aa:bb:cc:dd:ee:ff", "name": "JBL Go 3"},
  "library": [
    {"name": "Lo-Fi", "items": [
        {"name": "Chillhop", "kind": "youtube", "url": "https://www.youtube.com/playlist?list=PL...", "enabled": true}
    ]}
  ],
  "stations": [
    {"name": "SomaFM", "items": [
        {"name": "Groove Salad", "kind": "stream", "url": "https://ice1.somafm.com/groovesalad-128-mp3", "enabled": true},
        {"name": "My Mix (PC)", "kind": "helper", "url": "http://192.168.1.5:8642/stream/mymix", "enabled": true}
    ]}
  ]
}
```

`kind`: `youtube` (playlist/video/channel URL resolved at runtime), `stream` (direct audio URL),
`helper` (plain stream served by the companion), `m3u` (URL of an .m3u list).
Everything is toggleable (`enabled`) and editable from the UI (toggle, rename-free; full editing via
helper or by editing the JSON that the device can also **export/import over its mini web page**…
v1: edit JSON on the LittleFS file, or generate with the helper; UI toggles + WiFi/BT/settings cover
on-device "set" needs).

## 5. UI map (128x32 OLED, 4 buttons)

Buttons: `UP/DOWN` move · `CONFIRM` select/play-pause · `BACK` back/stop ·
long-`UP/DOWN` volume · long-`CONFIRM` submit text · long-`BACK` stop & to menu.

```
SPLASH ──► NOW PLAYING ◄───────────────────────────────┐
              │ BACK/menu                              │ auto-next
              ▼                                        │
   MAIN MENU: LIBRARY / STATIONS / BLUETOOTH / WIFI / SETTINGS / SELFTEST
      │              │            │           │        │
      ▼              ▼            ▼           ▼        ▼
   folder list   folder list   BT status   WiFi     volume/shuffle/
      ▼              ▼         SCAN list   scan     repeat/resolvers/
   collection    station list   CONNECT    pick      sleep/dim/reset
      ▼              ▼         forget      passcode
   track list     (play)                  editor
   (resolve)
```

- List screens show 3 rows (selected row inverted) + status bar (position, WiFi bars, BT dot, play state).
- Long titles marquee-scroll (same feel as CHIPTUNE32).
- `SELFTEST` runs on-device verification: OLED, buttons (live echo), BT chip + scan, WiFi, RAM/PSRAM,
  stream fetch test, resolver ping — this is the on-hardware half of the verification story (§7).

## 6. Repository layout

```
PLAN.md  README.md  docs/WIRING.md
firmware/ytmusic_player/          Arduino sketch (flat folder, Arduino-IDE friendly)
  ytmusic_player.ino              glue: setup/loop, action dispatch, resolve flows
  config.h  secrets.example.h     pins (CHIPTUNE32 wiring) + tunables
  mini_json.h                     jsmn-style JSON tokenizer + navigation      [portable]
  urltools.h                      URL parse/join, percent codec, query get    [portable]
  m3u.h                           .m3u/.pls parser                            [portable]
  catalog.h                       config.json model, parse + serialize        [portable]
  piped.h                         resolver URL builders + response mapping    [portable]
  mp4_demux.h                     (fragmented) MP4 → ADTS AAC frames          [portable]
  marquee.h  textedit.h           scrolling, 4-button text entry              [portable]
  ui_model.h                      screens, navigation, actions, rendering     [portable]
  canvas.h  font5x7.h  icons.h    framebuffer + font + icons  (adapted CHIPTUNE32)
  ssd1306.h  wire_bus.h           display driver        (adapted CHIPTUNE32)
  keypad.h                        debounce + button pads (adapted CHIPTUNE32)
  net_wifi.h  http_fetch.h        WiFi mgmt (PS mode), HTTP(S) GET            [ESP32]
  storage_fs.h                    LittleFS config persistence                 [ESP32]
  bt_link.h                       ESP32-A2DP source wrapper                   [ESP32]
  audio_engine.h                  stream→decode→resample→FIFO→A2DP            [ESP32]
tools/ytmusic_helper/             Python companion (yt-dlp, streams, config)
  ythelp.py resolver.py serve.py  CLI: resolve | serve | check | config
  tests/                          pytest + mock Piped/radio servers
tests/
  host/test_core.cpp              unit tests for every portable module
  host/fixtures/                  JSON + MP4 fixtures (built by make_fixtures.py)
  sim/                            runs the REAL sketch on fake hardware (buttons, OLED GDDRAM,
                                  fake WiFi/BT/network + faults) with scripted scenarios
  stubs/                          Arduino API stubs for compile-checking the sketch
  check_firmware.py               independent Python cross-checks (schema, fixtures)
  verify.py  run_all_tests.sh     one-command verification of everything
```

## 7. Verification strategy ("not just static")

Every tier below **runs and asserts behavior**; `python3 tests/verify.py` runs them all and
exits non-zero on any failure. Sanitizers (ASan/UBSan) are on for host builds.

1. **Unit tests (host, C++):** JSON tokenizer (incl. unicode escapes + fuzz: random bytes must not
   crash), URL tools, m3u, catalog parse⇄serialize round-trip (incl. UTF-8), Piped/Invidious
   response mapping from recorded fixture shapes, marquee math, text editor, UI state machine,
   MP4 demuxer (synthetic fragmented + progressive MP4 fixtures built by Python, byte-exact ADTS
   output assertions).
2. **Behavioral simulation (host, C++):** the real `ytmusic_player.ino` + headers compiled against
   a hardware model (clock, buttons, LittleFS dir, fake HTTP server with fault injection, fake
   A2DP link with scripted scan/connect, OLED model down to GDDRAM). Scenarios press real buttons
   and **OCR the pixels the screen chip received** to assert what the user sees: browse folders,
   toggle items, BT scan/connect flow, WiFi join + password editor, play station/library track,
   auto-next, stall recovery, error messages, self-test. This catches logic errors, not just syntax.
3. **Helper integration tests (host, Python):** real localhost HTTP sockets; a mock Piped API and a
   mock radio stream; resolve/serve/check flows; generated `config.json` validated against the
   schema the firmware parses.
4. **Cross-language round-trip:** config.json emitted by the Python helper is parsed by the C++
   catalog test and must match field-for-field — schema drift is caught mechanically.
5. **Sketch compile-check:** the sketch + all headers compile `-fsyntax-only` against Arduino stubs
   under gnu++11/17/20/23 (like CHIPTUNE32), plus ASCII/BOM hygiene.
6. **On-device (hardware, documented checklist + SELFTEST screen):** OLED, buttons, BT pair to the
   real speaker, WiFi join, station playback, YouTube collection playback, auto-next, stall
   recovery, power/brownout behavior. Serial log `[SELFTEST]` lines give pass/fail per subsystem.

## 8. Milestones (manageable order)

- **M1 Core models** — portable modules + unit tests green (json/url/m3u/catalog/piped/marquee/textedit).
- **M2 MP4 demux** — demuxer + fixtures + byte-exact tests green.
- **M3 UI model** — screens/nav/actions/render + unit tests green (incl. OCR assertions).
- **M4 Firmware glue** — Arduino layers (wifi/http/storage/bt_link/audio_engine) + `.ino` +
  compile-check green.
- **M5 Simulator** — hardware model + scenarios of the real sketch green.
- **M6 Helper** — Python tool + mock-server tests green; round-trip green.
- **M7 Docs & polish** — README, WIRING.md, on-device checklist, final `verify.py` green, push.

## 9. Risks & mitigations

| Risk | Mitigation |
|------|------------|
| WiFi+BT coexistence dropouts (single antenna) | `WIFI_PS_MIN_MODEM`, frame FIFO with silence pad + fade-in, generous stream buffer, PSRAM buffers, `huge_app` partition, 240 MHz. WROVER recommended in README. |
| RAM on WROOM (no PSRAM) | Auto-shrink FIFO/buffer at boot (`psramFound()`), document reduced headroom. |
| Piped/Invidious instances die or throttle (YouTube blocking) | Configurable multi-instance list with automatic failover; helper as the reliable path; stations play without any resolver. |
| YouTube stream URLs are proxied m4a | On-device MP4→ADTS demux (tested); Opus/WebM explicitly unsupported (documented; pick `audio/mp4`). |
| Private/"saved" playlists need login | Helper supports `cookies.txt` (yt-dlp); on-device path uses only public/unlisted links (user-chosen approach). |
| YT live streams are HLS | v1: not supported on-device (clear error); live *radio* stations fully supported; YT live via helper later (M8+, out of scope now). |
| Library sizes / JSON too big for RAM | Fixed-size catalog caps (8 folders × 16 items per side), streaming tokenizer over one fetched buffer, `nextpage` paging for >100-track playlists. |
| Instance response shape drift | Mapping isolated in `piped.h` with fixtures for both Piped and Invidious shapes; helper has the same mapping in Python (cross-checked). |

## 10. Out of scope (v1)

- On-device HLS (YouTube live video streams), Opus/WebM audio, gapless playback.
- On-device editing of library links (config.json via LittleFS/helper; UI toggles + WiFi/BT/settings
  are on-device). On-device link entry could reuse the text editor later.
- Multi-room / sync, playlists reordering on-device, OLED rotation setting (add later: config flag).

## 11. Credits

- [CHIPTUNE32](https://github.com/ZyrusOfficial/CHIPTUNE32) by the user — hardware reference,
  SSD1306/canvas/font/keypad code (adapted here), and the host-simulation verification pattern.
- [ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP) (Phil Schatzmann, LGPL) — A2DP source.
- [ESP8266Audio](https://github.com/earlephilhower/ESP8266Audio) (LGPL) — streams + Helix decoders.
- [esp32-webradio-bluetooth-streamer](https://github.com/c5e3/esp32-webradio-bluetooth-streamer) —
  proven coexistence recipe and PCM FIFO design.
- [Piped](https://docs.piped.video) / [Invidious](https://docs.invidious.io) — no-account YouTube APIs.
- [yt-dlp](https://github.com/yt-dlp/yt-dlp) — helper-side resolution (incl. cookies).
