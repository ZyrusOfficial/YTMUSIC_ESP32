# YTMUSIC ESP32

Turns a classic ESP32 into a **YouTube Music player + internet radio that streams to a Bluetooth
speaker**, controlled entirely from a tiny OLED screen and 4 buttons — no phone needed after setup.

```
YouTube collections ──(Piped API)──┐
Live radio stations ───────────────┼──> ESP32 ──decode──> A2DP ──> your Bluetooth speaker
Local helper (optional) ───────────┘        0.91" OLED + 4 buttons = the whole UI
```

- **No YouTube account.** You paste a few playlist/collection links into the config; the firmware
  resolves them through a Piped-compatible API.
- **UI does everything:** browse, play, pause, next/prev, volume, shuffle/repeat, enable/disable
  items, scan & pair the Bluetooth speaker, join WiFi, self-test — all on-device.
- **Classic ESP32 only** (WROOM-class), exactly the hardware of
  [CHIPTUNE32](https://github.com/ZyrusOfficial/CHIPTUNE32) (same author): 0.91" SSD1306 128×32
  I2C OLED + 4 buttons to GND.

## Hardware & wiring

| Part | Pins |
|---|---|
| SSD1306 128×32 OLED (I2C) | SDA → GPIO 21, SCL → GPIO 22, addr 0x3C (0x3D also tried) |
| Button UP | GPIO 13 → GND (internal pull-up) |
| Button DOWN | GPIO 14 → GND |
| Button CONFIRM (OK) | GPIO 18 → GND |
| Button BACK | GPIO 19 → GND |

Pins and tunables live in [`firmware/ytmusic_player/config.h`](firmware/ytmusic_player/config.h)
(the wiring source of truth). Recommended board settings: **240 MHz, huge_app partition scheme**
(the decode stack is large), PSRAM optional (used for a bigger audio buffer when present).

## Building

Open `firmware/ytmusic_player/ytmusic_player.ino` in the Arduino IDE (or PlatformIO) with:

1. [ESP8266Audio](https://github.com/earlephilhower/ESP8266Audio) (MP3/AAC decoding)
2. [ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP) (Bluetooth source)

Works with the ESP32 Arduino core **2.x and 3.x** (board package "esp32" by Espressif).
With core 3.x, use the latest releases of both libraries (older ones predate the ESP-IDF 5
header renames). Board settings: **ESP32 Dev Module**, 240 MHz, **Huge APP** partition scheme.

Optional: copy `secrets.example.h` → `secrets.h` to pre-provision WiFi on first boot (you can also
just join WiFi from the device UI).

## Using it

**Menu:** `LIBRARY · STATIONS · BLUETOOTH · WIFI · SETTINGS · SELFTEST · PAIR`

| Screen | Buttons |
|---|---|
| Now playing | UP/DOWN = prev/next · OK = pause/resume · BACK = stop · hold UP/DOWN = volume · hold BACK = menu |
| Lists | UP/DOWN = move · OK = open/play · BACK = back · hold OK = enable/disable item |
| Text entry (WiFi password) | UP/DOWN = change letter · OK = insert · hold OK = save · hold UP/DOWN = A↔a |
| Bluetooth | OK on "Scan devices", pick a speaker, OK = connect & pair (saved automatically) |

### Serial console (easiest: configure WiFi/BT by typing)

Open the Arduino **Serial Monitor at 115200** and type `help`. The device echoes live
events (`[WIFI]`, `[BT]`, `[AUDIO]`) so the monitor doubles as a debug log.

| Command | What it does |
|---|---|
| `status` | wifi / bt / player / free RAM / pair code in one block |
| `wifi.scan` · `wifi <ssid> \| <password>` | list networks; set credentials, join and save (omit `\| pass` for open) |
| `bt.scan` · `bt <n>` or `bt <mac>` · `bt.forget` | list speakers; connect & pair; unpair |
| `play <url>` · `stop` · `pause` · `next` · `prev` · `vol 0-100` | playback control |
| `resolver 0\|1` · `sync` · `pair` · `test` · `config` · `reboot` | resolver choice, cloud sync, pair code, self-test, dump config, restart |

Streams that stall for 15 s are skipped automatically. Items you disable never play and are
skipped by auto-next. Shuffle/repeat and volume are in SETTINGS and persist across reboots.

## Config & the pairing website (easiest way to add your music)

**The easy path — a website, no cables:**

1. Deploy [`cloudflare/`](cloudflare/) to Cloudflare Pages (free, ~5 min — step-by-step in its
   README): one static dashboard + a tiny API that stores each device's list under a pairing code.
2. On the device, open the **PAIR** screen — it shows a static code like `AB12CD` and your site.
3. Open `https://<your-site>/?code=AB12CD` on your phone/PC and **put whatever you want there**:
   YouTube playlist/collection links, YouTube live / 24-7 stream links (radio-style stations),
   direct radio stream URLs, settings, even your own audio files
   (they upload to Cloudflare R2 and the device streams them).
4. Press **Save to device**. The device syncs on next boot, or instantly via **PAIR → OK**.

The site host ships preconfigured in the firmware (`CLOUD_HOST`, the official deployment
`https://ytmusic-esp32.pages.dev`) — pairing works with zero manual configuration.

The code is the only separation between users — the lists aren't private by design. The synced
document is the same `config.json` schema the device stores locally (so it keeps working offline,
and the device keeps its own WiFi/BT pairing if the page leaves those blank).

Everything the device knows lives in one JSON file on its flash (LittleFS, `/config.json`),
schema 1 — the exact schema is in [`PLAN.md` §4](PLAN.md). Two ways to edit it besides the site:

- **On-device:** SETTINGS screen (volume, shuffle, repeat, save/reload, factory reset) and
  hold-OK toggles per item.
- **From a computer (easier for links):** [`tools/ytmusic_helper`](tools/ytmusic_helper/):

```bash
python3 tools/ytmusic_helper/ythelp.py resolve "https://youtube.com/playlist?list=..."   # preview tracks
python3 tools/ytmusic_helper/ythelp.py check --config config.json                        # validate schema
python3 tools/ytmusic_helper/ythelp.py serve --config config.json --library ./music      # serve config+audio
```

A `helper`-kind item can point at your PC (`http://<pc-ip>:8000/stream/<name>`) so local m4a/mp3
files play through the same pipeline — useful for music YouTube doesn't have.

**Supported item kinds:** `stream` (direct MP3/AAC/M4A URL), `youtube` (playlist/video/channel/mix
link), `m3u` (playlist file), `helper` (local server). Resolvers (Piped instances) are set in
`settings.resolvers`; if one is down the device tries the next.

## Verification (runs real tests, not just lint)

```bash
python3 tests/verify.py          # everything, with ASan/UBSan
python3 tests/verify.py --quick  # faster, no sanitizers
```

| Tier | What it proves |
|---|---|
| `tests/host/test_core.cpp` (423 checks) | portable core logic: JSON parser (incl. fuzz), URL/YouTube link parsing, m3u/PLS, config round-trip, Piped response parsing, **MP4 demuxer against byte-exact synthetic fMP4/progressive fixtures**, UI/OCR flows |
| `tests/build_check/` | **build checks**: the firmware's ESP32-A2DP / ESP8266Audio usage compiled against the **real current library headers** (fetched fresh from GitHub), a hard 2 KB stack-frame limit (the loop task has 8 KB), and a DRAM `.bss` budget (guards the "segment does not fit" link error) |
| `tests/sim/` (109 checks) | the **real firmware sketch** compiled against fake hardware: boot, menu, browse, enable/disable → config persisted, BT scan/pair, WiFi scan/join with password typing, station playback with **PCM actually pulled through the A2DP callback**, library resolve → **real MP4 demux** → decode → auto-advance to next tracks, YouTube **live stations** (HLS: master → media playlist → TS/CMAF segments → ADTS, played continuously like radio), self-test, error messages, **USB-serial console** (typed wifi/bt/playback commands) — all verified by OCR-ing the pixels the OLED chip receives |
| `tools/ytmusic_helper/test_helper.py` (6 checks) | helper: link parsing, audio-pick rules (m4a preferred, video-only skipped), config schema validation, resolve against a local mock Piped, local stream server |
| `cloudflare/test_functions.mjs` (9 checks) | the real Cloudflare Pages Functions: per-code config store with rev counting, validation, audio upload/serve — against mock KV/R2 |

The simulator (`tests/sim/run_sim.py`) is the integration harness: it runs `setup()/loop()`
unmodified with a software model of the buttons, SSD1306, WiFi, HTTP server and Bluetooth stack,
so whole-user-journey behavior is tested in CI-like fashion on any PC.

## Design notes & limits

- **Audio path:** HTTP(S) fetch → sniff (M4A→ADTS via own demuxer / AAC-ADTS / MP3) →
  ESP8266Audio Helix decode → linear resample to 44.1 kHz stereo → frame FIFO (PSRAM when
  available) → A2DP source callback (silence-padded on underrun). WiFi power-save MIN_MODEM +
  240 MHz keeps the radio happy while streaming (pattern proven by
  [esp32-webradio-bluetooth-streamer](https://github.com/c5e3/esp32-webradio-bluetooth-streamer)).
- **Live streams** (HLS-only radio, live YouTube) are out of scope for v1 — the UI says so.
- **Pause is a soft mute**: the stream keeps flowing quietly (radio-friendly); resume is instant.
- **youtube.com URLs are never fetched directly** (signature-cipher/PO-token walls); resolution
  always goes through a Piped-compatible API or the local helper. That's why no YouTube account
  is needed.
- TLS uses `setInsecure()` (no cert pinning) — fine for audio, noted honestly.

## Credits

UI, display, input and testing architecture adapted from
[CHIPTUNE32](https://github.com/ZyrusOfficial/CHIPTUNE32) (same author, fully tested on this
hardware). Decoding by [ESP8266Audio](https://github.com/earlephilhower/ESP8266Audio), Bluetooth
by [ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP), coexistence pattern from
[esp32-webradio-bluetooth-streamer](https://github.com/c5e3/esp32-webradio-bluetooth-streamer).
See [`PLAN.md`](PLAN.md) for the full research-backed plan this implements.
