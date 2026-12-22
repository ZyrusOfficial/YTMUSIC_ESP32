// YTMUSIC_ESP32 — YouTube library + internet radio -> Bluetooth speaker player.
//
// Classic ESP32 + SSD1306 128x32 OLED + 4 buttons (CHIPTUNE32 hardware). See PLAN.md for the
// architecture and README.md for wiring/usage. Portable logic lives in the ui_model/catalog/
// piped/mp4_demux headers and is host-tested (tests/); this file is the glue: hardware bring-up,
// action dispatch, resolver flows, playback context (auto-next, shuffle/repeat) and self-test.
//
// Library: YouTube collections are resolved without an account through a Piped-compatible API
// (catalog settings.resolvers); stations are direct MP3/AAC streams. Audio goes out over
// Bluetooth (A2DP source) to the paired speaker.
#include <Arduino.h>
#include <Wire.h>

#include "config.h"
#include "canvas.h"
#include "font5x7.h"
#include "icons.h"
#include "ssd1306.h"
#include "wire_bus.h"
#include "keypad.h"
#include "mini_json.h"
#include "urltools.h"
#include "m3u.h"
#include "catalog.h"
#include "piped.h"
#include "mp4_demux.h"
#include "marquee.h"
#include "textedit.h"
#include "ui_model.h"
#include "net_wifi.h"
#include "http_fetch.h"
#include "storage_fs.h"
#include "config_sync.h"
#include "bt_link.h"
#include "serial_console.h"
#include "audio_engine.h"

using namespace yt;

// ---------------------------------------------------------------- hardware objects
static WireBus bus;
static Ssd1306* oled = nullptr;
static Canvas canvas;
static KeyDebouncer debouncer(3);
static ButtonPads pads(BUTTON_PINS, 4);

// ---------------------------------------------------------------- app state
// The catalog holds 2 x 6 folders x 16 items (~47 KB); it lives on the heap so
// the DRAM .bss segment stays small. Constructed in setup() - NEVER in a static
// initializer: on ESP32 core 3.x those run before the allocator is ready and an
// allocation there turns into abort() (boot loop before any Serial output).
static Catalog* catalogPtr = nullptr;
#define catalog (*catalogPtr)
static UiModel ui;
static NetWifi net;
static StorageFs storage;
static BtLink bt;
static AudioEngine engine;

static TrackInfo* tracks = nullptr;  // 10 KB on the heap, allocated in setup(); used as tracks[i]
static int trackCount = 0;

// what is playing / what auto-next advances through
struct PlayCtx {
  bool active = false;
  bool isTrackList = false;   // library collection (tracks[])
  bool isM3u = false;
  int side = 0;               // 0 = library, 1 = stations
  int folder = 0;
  int item = 0;
  int track = -1;             // index into tracks[] when isTrackList
  M3uItem* m3uItems;   // 32 entries, on the heap
  int m3uCount = 0;
  int m3uPos = 0;
  PlayCtx() : m3uItems(new M3uItem[32]) {}
  ~PlayCtx() { delete[] m3uItems; }
  PlayCtx(const PlayCtx&) = delete;
  PlayCtx& operator=(const PlayCtx&) = delete;
  void reset() {
    active = isTrackList = isM3u = false;
    side = folder = m3uCount = m3uPos = 0;
    item = 0;
    track = -1;
  }
};
static PlayCtx* playCtxPtr = nullptr;  // heap too (8 KB), constructed in setup()
#define playCtx (*playCtxPtr)

static bool paused = false;
static uint32_t lastButtonMs = 0;
static uint32_t lastRenderMs = 0;
static bool wifiScanning = false;
static uint32_t wifiScanStartMs = 0;
static bool btScanning = false;
static char bootMsg[32] = "starting";
static uint32_t sleepUntilMs = 0;

// BT-task events: the A2DP callbacks run on the BT task; they only set these flags.
static volatile int btStateEvent = -1;
static volatile int avrcEvent = -1;

// USB-serial console: type 'help' in the Arduino Serial Monitor (115200) to configure
// WiFi/BT and control playback without the 4-button keyboard.
static yt::SerialConsole console;

static void handleAction(const UiAction& a);
static void runSelftest();
static void ensurePairCode();
static bool doCloudSync(uint32_t now);

static void onBtState(int st) { btStateEvent = st; }
static void onBtAvrc(int cmd) { avrcEvent = cmd; }

// button hold tracking
static uint32_t pressStartMs[4] = {0, 0, 0, 0};
static bool pressActive[4] = {false, false, false, false};
static bool holdFired[4] = {false, false, false, false};

// ---------------------------------------------------------------- helpers
static void renderNow() {
  uint32_t now = millis();
  ui.setVolume(catalog.volume);
  ui.setShuffle(catalog.shuffle);
  ui.setRepeat(catalog.repeat);
  ui.render(canvas, now);
  if (oled) oled->flush(canvas.data());
}

static const char* itemName(const PlayCtx& c) {
  const Folder& f = c.side == 0 ? catalog.library[c.folder] : catalog.stations[c.folder];
  if (c.item < 0 || c.item >= f.count) return "";
  return f.items[c.item].name;
}

static void publishPlayback() {
  ui.setLive(engine.kind() == AUD_LIVE);
  if (playCtx.isTrackList && playCtx.track >= 0 && playCtx.track < trackCount) {
    ui.onPlayback(engine.playing() || paused, paused, tracks[playCtx.track].title, itemName(playCtx),
                  0, (uint32_t)tracks[playCtx.track].durationSec * 1000, engine.icyTitle());
  } else if (playCtx.isM3u && playCtx.m3uPos < playCtx.m3uCount) {
    ui.onPlayback(engine.playing() || paused, paused, playCtx.m3uItems[playCtx.m3uPos].name,
                  itemName(playCtx), 0, 0, engine.icyTitle());
  } else {
    ui.onPlayback(engine.playing() || paused, paused, itemName(playCtx), itemName(playCtx),
                  0, 0, engine.icyTitle());
  }
}

static void startUrl(const char* url) {
  paused = false;
  if (!engine.play(url, catalog.volume)) {
    ui.flash("Cannot play", "stream failed", millis());
    Serial.println("[AUDIO] FAILED to open stream");
  } else {
    Serial.printf("[AUDIO] playing %s\n", url);
  }
  publishPlayback();
}

// Resolves the audio URL of a YouTube video id through the resolver chain, then plays it.
static bool resolveAndPlayVideo(const char* videoId, const char* title) {
  char* json = scratchBuf(16384);  // shared heap scratch (loop task stack is 8 KB)
  for (int r = 0; r < Catalog::kResolvers; r++) {
    const char* base = catalog.resolvers[r][0] ? catalog.resolvers[r] : catalog.resolvers[0];
    char url[256];
    YtLink dummy;
    (void)dummy;
    pipedStreamUrl(base, videoId, url, sizeof(url));
    long n = HttpFetcher::get(url, json, 16384, RESOLVE_TIMEOUT_MS);
    if (n <= 0) continue;
    AudioPick pick;
    if (!pipedParseStream(json, (size_t)n, pick)) {
      char hls[384];
      if (pipedParseLive(json, (size_t)n, hls, sizeof(hls))) {
        // YouTube "station": a 24/7 livestream — play its HLS manifest like radio
        paused = false;
        if (!engine.playLive(hls, catalog.volume)) {
          ui.flash("Live stream", "cannot open HLS", millis());
          return false;
        }
        publishPlayback();
        if (title && title[0]) ui.onPlayback(true, false, title, itemName(playCtx), 0, 0, "");
        return true;
      }
      continue;
    }
    startUrl(pick.url);
    if (title && title[0]) ui.onPlayback(true, false, title, itemName(playCtx), 0, 0, "");
    return true;
  }
  ui.flash("Resolve failed", "check resolver", millis());
  return false;
}

static void playCurrent() {
  if (playCtx.isTrackList) {
    if (playCtx.track < 0 || playCtx.track >= trackCount) return;
    resolveAndPlayVideo(tracks[playCtx.track].videoId, tracks[playCtx.track].title);
    return;
  }
  if (playCtx.isM3u) {
    if (playCtx.m3uPos < playCtx.m3uCount) startUrl(playCtx.m3uItems[playCtx.m3uPos].url);
    return;
  }
  const Folder& f = playCtx.side == 0 ? catalog.library[playCtx.folder] : catalog.stations[playCtx.folder];
  if (playCtx.item < 0 || playCtx.item >= f.count) return;
  const Entry& e = f.items[playCtx.item];
  switch (e.kind) {
    case KIND_STREAM:
    case KIND_HELPER:
      startUrl(e.url);
      break;
    case KIND_YOUTUBE: {
      YtLink link;
      if (ytParseLink(e.url, link) && link.kind == YT_VIDEO) {
        resolveAndPlayVideo(link.id, e.name);
      } else {
        ui.flash("Open collection", "to pick a track", millis());
      }
      break;
    }
    case KIND_M3U: {
      char* body = scratchBuf(4096);
      long n = HttpFetcher::get(e.url, body, 4096);
      M3uParser p;
      int got = (n > 0) ? p.parse(body) : 0;
      playCtx.m3uCount = got > 32 ? 32 : got;
      for (int i = 0; i < playCtx.m3uCount; i++) playCtx.m3uItems[i] = p.item(i);
      if (playCtx.m3uCount == 0) {
        ui.flash("Empty playlist", e.name, millis());
        return;
      }
      playCtx.isM3u = true;
      playCtx.m3uPos = 0;
      startUrl(playCtx.m3uItems[0].url);
      break;
    }
  }
}

// Next/previous enabled entry, honoring shuffle/repeat.
static void advance(int dir) {
  if (playCtx.isTrackList) {
    int n = trackCount;
    if (n == 0) return;
    int t = playCtx.track;
    if (catalog.shuffle && dir > 0 && n > 1) {
      t = (int)(esp_random() % (uint32_t)n);
    } else {
      t += dir;
    }
    if (t >= n) {
      if (catalog.repeat == REPEAT_ALL) t = 0;
      else {
        engine.stop();
        ui.flash("End of list", itemName(playCtx), millis());
        return;
      }
    }
    if (t < 0) t = catalog.repeat == REPEAT_ALL ? n - 1 : 0;
    playCtx.track = t;
    playCurrent();
    return;
  }
  if (playCtx.isM3u) {
    int p = playCtx.m3uPos + dir;
    if (p >= playCtx.m3uCount) p = catalog.repeat == REPEAT_ALL ? 0 : playCtx.m3uCount - 1;
    if (p < 0) p = 0;
    playCtx.m3uPos = p;
    playCurrent();
    return;
  }
  const Folder& f = playCtx.side == 0 ? catalog.library[playCtx.folder] : catalog.stations[playCtx.folder];
  int next = catalog.nextEnabled(f, playCtx.item, dir > 0 ? +1 : -1);
  if (next < 0) {
    ui.flash("Nothing enabled", "hold OK to enable", millis());
    return;
  }
  playCtx.item = next;
  playCurrent();
}

// ---------------------------------------------------------------- actions from the UI
static void handleAction(const UiAction& a) {
  switch (a.kind) {
    case ACT_PLAY: {
      if (a.c >= 0 && (ui.listKind() == LK_TRACKS || playCtx.isTrackList)) {
        playCtx.isTrackList = true;
        playCtx.isM3u = false;
        playCtx.side = 0;
        playCtx.folder = a.a;
        playCtx.item = a.b;
        playCtx.track = a.c;
        playCurrent();
      } else {
        playCtx.reset();
        playCtx.side = ui.listKind() == LK_STA_ITEMS ? 1 : 0;
        playCtx.folder = a.a;
        playCtx.item = a.b;
        playCurrent();
      }
      break;
    }
    case ACT_STOP:
      engine.stop();
      paused = false;
      publishPlayback();
      break;
    case ACT_PAUSE_TOGGLE: {
      // soft-mute pause: the stream keeps flowing but the speaker gets silence
      paused = !paused;
      engine.output().setGainQ12(paused ? 0 : (catalog.volume * 4096) / 100);
      bt.setVolume(paused ? 0 : catalog.volume);
      publishPlayback();
      break;
    }
    case ACT_NEXT: advance(+1); break;
    case ACT_PREV: advance(-1); break;
    case ACT_VOLUME:
    case ACT_SETTING:
      if (a.kind == ACT_VOLUME || a.a == 0) {
        catalog.volume = (uint8_t)(a.kind == ACT_VOLUME ? a.a : a.b);
        engine.output().setGainQ12((catalog.volume * 4096) / 100);
        bt.setVolume(catalog.volume);
      } else if (a.a == 1) {
        catalog.shuffle = a.b != 0;
      } else if (a.a == 2) {
        catalog.repeat = (uint8_t)a.b;
      } else if (a.a == 3) {
        // sleep timer: minutes; 0 = off (cycle 0/15/30/60)
        static int sleepIdx = 0;
        static const int sleepMins[4] = {0, 15, 30, 60};
        sleepIdx = (sleepIdx + 1) & 3;
        sleepUntilMs = sleepMins[sleepIdx] ? millis() + (uint32_t)sleepMins[sleepIdx] * 60000 : 0;
        char msg[22];
        snprintf(msg, sizeof(msg), sleepMins[sleepIdx] ? "sleep %d min" : "sleep off", sleepMins[sleepIdx]);
        ui.flash(msg, "", millis());
      } else if (a.a == 4) {
        storage.save(catalog);  // persist before reset
        LittleFS.format();
        ESP.restart();
      } else if (a.a >= 10 && a.a < 12) {
        // resolver selection: rotate the list so the chosen one is first
        int idx = a.a - 10;
        if (idx == 1) {
          char tmp[72];
          strcpy(tmp, catalog.resolvers[0]);
          strcpy(catalog.resolvers[0], catalog.resolvers[1]);
          strcpy(catalog.resolvers[1], tmp);
        }
      }
      storage.save(catalog);
      break;
    case ACT_TOGGLE_ITEM: {
      Folder& g = (ui.listKind() == LK_STA_ITEMS) ? catalog.stations[a.a] : catalog.library[a.a];
      if (a.a >= 0 && a.a < Catalog::kFolders && a.b >= 0 && a.b < g.count) {
        g.items[a.b].enabled = !g.items[a.b].enabled;
        storage.save(catalog);
        ui.flash(g.items[a.b].enabled ? "Enabled" : "Disabled", g.items[a.b].name, millis());
      }
      break;
    }
    case ACT_BT_SCAN:
      bt.scanStart();
      btScanning = true;
      break;
    case ACT_BT_CONNECT: {
      if (bt.connectTo(a.a)) {
        const BtDevice& d = bt.scanResult(a.a);
        strcpy(catalog.btMac, d.mac);
        strcpy(catalog.btName, d.name);
        catalog.btAuto = true;
        storage.save(catalog);
        ui.onBt(BT_CONNECTING, d.name);  // real state arrives via the A2DP callback
      } else {
        ui.flash("BT connect failed", bt.scanResult(a.a).name, millis());
        ui.onBt(BT_DOWN, "");
      }
      break;
    }
    case ACT_BT_FORGET:
      catalog.btMac[0] = 0;
      catalog.btAuto = false;
      storage.save(catalog);
      ui.onBt(1, "");
      break;
    case ACT_WIFI_SCAN:
      net.scanStart();
      wifiScanning = true;
      wifiScanStartMs = millis();
      ui.onWifiScanClear();
      break;
    case ACT_WIFI_CONNECT: {
      char ssid[33] = {0}, pass[65] = {0};
      const char* nl = strchr(a.text, '\n');
      if (nl) {
        size_t sl = (size_t)(nl - a.text);
        if (sl > 32) sl = 32;
        memcpy(ssid, a.text, sl);
        snprintf(pass, sizeof(pass), "%s", nl + 1);
      }
      if (net.join(ssid, pass)) {
        strcpy(catalog.wifiSsid, ssid);
        strcpy(catalog.wifiPass, pass);
        storage.save(catalog);
        ui.onWifi(true, net.ssid(), net.rssi(), net.ip());
        ui.flash("WiFi connected", net.ssid(), millis());
      } else {
        ui.flash("WiFi failed", "check password", millis());
      }
      break;
    }
    case ACT_RESOLVE: {
      // fetch the collection's track list (blocking fetch; the screen already shows Loading)
      const Folder& f = catalog.library[a.a];
      if (a.b < 0 || a.b >= f.count) break;
      const Entry& e = f.items[a.b];
      char* json = scratchBuf(32768);
      trackCount = 0;
      bool ok = false;
      for (int r = 0; r < Catalog::kResolvers && !ok; r++) {
        const char* base = catalog.resolvers[r][0] ? catalog.resolvers[r] : catalog.resolvers[0];
        YtLink link;
        if (!ytParseLink(e.url, link)) break;
        char url[256];
        if (link.kind == YT_PLAYLIST || link.kind == YT_MIX) pipedPlaylistUrl(base, link.id, url, sizeof(url));
        else if (link.kind == YT_CHANNEL) pipedChannelUrl(base, link.id, url, sizeof(url));
        else pipedStreamUrl(base, link.id, url, sizeof(url));
        long n = HttpFetcher::get(url, json, 32768, RESOLVE_TIMEOUT_MS);
        if (n <= 0) continue;
        char listTitle[64];
        int got = pipedParseTracks(json, (size_t)n, tracks, MAX_TRACKS, nullptr, 0, listTitle, sizeof(listTitle));
        if (got < 0) continue;
        trackCount = got;
        ok = true;
        ui.setTracks(tracks, trackCount);
        if (listTitle[0]) {
          // keep the folder name as source; title shown in resolving screen
        }
      }
      if (ok) {
        ui.onResolveDone(trackCount, millis());
      } else {
        ui.onResolveError("no network?", millis());
      }
      break;
    }
    case ACT_SAVE:
      storage.save(catalog);
      ui.flash("Config saved", "", millis());
      break;
    case ACT_RELOAD:
      storage.load(catalog);
      ui.flash("Config reloaded", "", millis());
      break;
    case ACT_SELFTEST_RUN:
      runSelftest();
      break;
    case ACT_SYNC:
      doCloudSync(millis());
      break;
    case ACT_NEW_CODE:
      catalog.cloudCode[0] = 0;
      ensurePairCode();
      ui.flash("New pair code", catalog.cloudCode, millis());
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------- cloud pairing
static void ensurePairCode() {
  if (catalog.cloudCode[0]) return;
  static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";  // no 0/O/1/I
  for (int i = 0; i < 6; i++) {
    catalog.cloudCode[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
  }
  catalog.cloudCode[6] = 0;
  storage.save(catalog);
  Serial.printf("[PAIR] code: %s\n", catalog.cloudCode);
}

// Pull the shared config from the pairing web page and apply it.
static bool doCloudSync(uint32_t now) {
  if (!catalog.cloudHost[0] || !catalog.cloudCode[0]) {
    ui.flash("No pair code", "see config.h", now);
    return false;
  }
  char* body = (char*)malloc(16384);
  if (!body) return false;
  long n = ConfigSync::fetch(catalog, body, 16384);
  int rev = -1;
  if (n > 0) rev = ConfigSync::apply(catalog, body, (size_t)n);
  free(body);
  if (rev < 0) {
    ui.flash("Sync failed", "check website", now);
    return false;
  }
  storage.save(catalog);
  char msg[24];
  snprintf(msg, sizeof(msg), "config rev %u", (unsigned)rev);
  ui.flash("Config synced", msg, now);
  Serial.printf("[PAIR] synced rev %u\n", (unsigned)rev);
  return true;
}

// ---------------------------------------------------------------- self-test
static void runSelftest() {
  char line[48];
  snprintf(line, sizeof(line), "OLED %s", oled && oled->ready() ? "ok" : "FAIL");
  ui.setSelftest(0, line);
  snprintf(line, sizeof(line), "BT %s", bt.started() ? "chip ok" : "chip FAIL");
  ui.setSelftest(1, line);
  snprintf(line, sizeof(line), "WiFi %s", net.connected() ? net.ssid() : "down");
  ui.setSelftest(2, line);
  snprintf(line, sizeof(line), "RAM free %uKB", (unsigned)(esp_get_free_heap_size() / 1024));
  ui.setSelftest(3, line);
  snprintf(line, sizeof(line), "PSRAM %s", psramFound() ? "yes" : "no");
  ui.setSelftest(4, line);
  // resolver ping: a tiny known endpoint on the resolver chain
  bool resolverOk = false;
  char probe[256], body[256];
  snprintf(probe, sizeof(probe), "%s/healthcheck", catalog.resolvers[0]);
  if (HttpFetcher::get(probe, body, sizeof(body), 5000) >= 0) resolverOk = true;
  snprintf(line, sizeof(line), "Resolver %s", resolverOk ? "ok" : "FAIL");
  ui.setSelftest(5, line);
  for (int i = 0; i < 6; i++) Serial.printf("[SELFTEST] %s\n", ui.selftestLine(i));
}


// ---------------------------------------------------------------- USB-serial console
static void serialPrintHelp() {
  Serial.println("YTMUSIC-ESP32 serial console. Commands:");
  Serial.println("  help                    this list");
  Serial.println("  status                  wifi / bt / player / ram summary");
  Serial.println("  wifi.scan               list nearby networks");
  Serial.println("  wifi <ssid> | <pass>    set credentials, join and save (omit '| pass' for open)");
  Serial.println("  bt.scan                 list nearby speakers");
  Serial.println("  bt <n|mac>              connect to scanned speaker n (or a mac address)");
  Serial.println("  bt.forget               unpair the speaker");
  Serial.println("  play <url>              play a stream/playlist url directly");
  Serial.println("  stop | pause | next | prev");
  Serial.println("  vol <0-100>             set volume");
  Serial.println("  resolver <0|1>          choose the youtube resolver");
  Serial.println("  sync | pair | test | config | reboot");
}

static void serialPrintStatus() {
  Serial.print("[STATUS] wifi: ");
  if (net.connected()) {
    Serial.printf("up  %s  ip %s  rssi %d\n", net.ssid(), net.ip(), net.rssi());
  } else if (catalog.wifiSsid[0]) {
    Serial.printf("down  (configured: \"%s\")\n", catalog.wifiSsid);
  } else {
    Serial.println("not configured - use: wifi <ssid> | <password>");
  }
  Serial.print("[STATUS] bt: ");
  if (bt.connected()) {
    Serial.printf("connected  %s  %s\n", bt.connectedName(), catalog.btMac);
  } else if (catalog.btMac[0]) {
    Serial.printf("down  (paired: %s %s)\n", catalog.btName, catalog.btMac);
  } else {
    Serial.println("not paired - use: bt.scan then bt <n>");
  }
  Serial.printf("[STATUS] player: %s  vol %d  item %s\n",
                engine.playing() ? (paused ? "paused" : "playing") : "stopped",
                catalog.volume, playCtx.active ? itemName(playCtx) : "-");
  Serial.printf("[STATUS] ram %uKB  pair %s  rev %u  resolver %s\n",
                (unsigned)(esp_get_free_heap_size() / 1024), catalog.cloudCode,
                (unsigned)catalog.cloudRev, catalog.resolvers[0]);
}

// "wifi <ssid> | <password>" (or "wifi <ssid>" for an open network)
static void serialWifiCmd(const char* rest) {
  if (!rest[0]) {
    Serial.println("usage: wifi <ssid> | <password>");
    return;
  }
  char ssid[33] = {0}, pass[65] = {0};
  const char* bar = strchr(rest, '|');
  size_t sl = bar ? (size_t)(bar - rest) : strlen(rest);
  while (sl > 0 && rest[sl - 1] == ' ') sl--;
  if (sl > 32) sl = 32;
  memcpy(ssid, rest, sl);
  if (bar) {
    const char* p = bar + 1;
    while (*p == ' ') p++;
    snprintf(pass, sizeof(pass), "%s", p);
    size_t pl = strlen(pass);
    while (pl > 0 && pass[pl - 1] == ' ') pass[--pl] = 0;
  }
  Serial.printf("[WIFI] joining \"%s\"...\n", ssid);
  if (net.join(ssid, pass)) {
    strcpy(catalog.wifiSsid, ssid);
    strcpy(catalog.wifiPass, pass);
    storage.save(catalog);
    ui.onWifi(true, net.ssid(), net.rssi(), net.ip());
    Serial.printf("[WIFI] connected %s  ip %s  rssi %d\n", net.ssid(), net.ip(), net.rssi());
  } else {
    Serial.println("[WIFI] join FAILED (check password / range)");
  }
}

static void serialBtCmd(const char* arg) {
  if (strchr(arg, ':')) {
    // explicit mac
    if (bt.connectMac(arg, "speaker")) {
      snprintf(catalog.btMac, sizeof(catalog.btMac), "%s", arg);
      snprintf(catalog.btName, sizeof(catalog.btName), "%s", "speaker");
      catalog.btAuto = true;
      storage.save(catalog);
      Serial.printf("[BT] connecting to %s...\n", arg);
    } else {
      Serial.println("[BT] connect FAILED (bad mac?)");
    }
    return;
  }
  int idx = atoi(arg);
  if (arg[0] == 0 || idx < 0 || idx >= bt.scanCount()) {
    Serial.printf("usage: bt <n>   (0..%d from the last bt.scan) or bt <mac>\n",
                  bt.scanCount() > 0 ? bt.scanCount() - 1 : 0);
    return;
  }
  const BtDevice& d = bt.scanResult(idx);
  if (bt.connectTo(idx)) {
    strcpy(catalog.btMac, d.mac);
    strcpy(catalog.btName, d.name);
    catalog.btAuto = true;
    storage.save(catalog);
    ui.onBt(BT_CONNECTING, d.name);
    Serial.printf("[BT] connecting to %s (%s)...\n", d.name, d.mac);
  } else {
    Serial.println("[BT] connect FAILED");
  }
}

static void handleSerialCmd(void* ctx, int argc, char** argv, const char* rest) {
  (void)ctx;
  const char* cmd = argv[0];
  if (strcmp(cmd, "help") == 0) {
    serialPrintHelp();
  } else if (strcmp(cmd, "status") == 0) {
    serialPrintStatus();
  } else if (strcmp(cmd, "wifi.scan") == 0) {
    net.scanStart();
    wifiScanning = true;
    wifiScanStartMs = millis();
    ui.onWifiScanClear();
    Serial.println("[WIFI] scanning...");
  } else if (strcmp(cmd, "wifi") == 0) {
    serialWifiCmd(rest);
  } else if (strcmp(cmd, "bt.scan") == 0) {
    bt.scanStart();
    btScanning = true;
    Serial.println("[BT] scanning ~12s...");
  } else if (strcmp(cmd, "bt") == 0) {
    serialBtCmd(argc > 1 ? argv[1] : "");
  } else if (strcmp(cmd, "bt.forget") == 0) {
    catalog.btMac[0] = 0;
    catalog.btAuto = false;
    storage.save(catalog);
    ui.onBt(BT_DOWN, "");
    Serial.println("[BT] speaker forgotten");
  } else if (strcmp(cmd, "play") == 0) {
    if (!rest[0]) {
      Serial.println("usage: play <url>");
      return;
    }
    playCtx.reset();
    startUrl(rest);
  } else if (strcmp(cmd, "stop") == 0) {
    UiAction a;
    memset(&a, 0, sizeof(a));
    a.kind = ACT_STOP;
    handleAction(a);
    Serial.println("[AUDIO] stopped");
  } else if (strcmp(cmd, "pause") == 0) {
    UiAction a;
    memset(&a, 0, sizeof(a));
    a.kind = ACT_PAUSE_TOGGLE;
    handleAction(a);
    Serial.printf("[AUDIO] %s\n", paused ? "paused" : "resumed");
  } else if (strcmp(cmd, "next") == 0) {
    UiAction a;
    memset(&a, 0, sizeof(a));
    a.kind = ACT_NEXT;
    handleAction(a);
  } else if (strcmp(cmd, "prev") == 0) {
    UiAction a;
    memset(&a, 0, sizeof(a));
    a.kind = ACT_PREV;
    handleAction(a);
  } else if (strcmp(cmd, "vol") == 0) {
    int v = argc > 1 ? atoi(argv[1]) : -1;
    if (v < 0 || v > 100) {
      Serial.println("usage: vol <0-100>");
      return;
    }
    UiAction a;
    memset(&a, 0, sizeof(a));
    a.kind = ACT_VOLUME;
    a.a = v;
    handleAction(a);
    Serial.printf("[AUDIO] volume %d\n", v);
  } else if (strcmp(cmd, "resolver") == 0) {
    int n = argc > 1 ? atoi(argv[1]) : -1;
    if (n < 0 || n >= Catalog::kResolvers) {
      Serial.println("usage: resolver <0|1>");
      return;
    }
    UiAction a;
    memset(&a, 0, sizeof(a));
    a.kind = ACT_SETTING;
    a.a = 10 + n;
    handleAction(a);
    Serial.printf("[STATUS] resolver now %s\n", catalog.resolvers[0]);
  } else if (strcmp(cmd, "sync") == 0) {
    doCloudSync(millis());
  } else if (strcmp(cmd, "pair") == 0) {
    ensurePairCode();
    Serial.printf("[PAIR] code %s  site %s  open %s/?code=%s\n",
                  catalog.cloudCode, catalog.cloudHost, catalog.cloudHost, catalog.cloudCode);
  } else if (strcmp(cmd, "test") == 0) {
    runSelftest();
  } else if (strcmp(cmd, "config") == 0) {
    char* buf = scratchBuf(8192);
    catalog.serialize(buf, 8192);
    Serial.println(buf);
  } else if (strcmp(cmd, "reboot") == 0) {
    Serial.println("[BOOT] rebooting...");
    delay(100);
    ESP.restart();
  } else {
    Serial.printf("unknown command \"%s\" - type help\n", cmd);
  }
}

// ---------------------------------------------------------------- setup / loop
static void bootStep(const char* msg) {
  snprintf(bootMsg, sizeof(bootMsg), "%s", msg);
  ui.showSplash(bootMsg);
  ui.render(canvas, millis());
  if (oled) oled->flush(canvas.data());
  Serial.printf("[BOOT] %s\n", msg);
}

void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.println("\n[BOOT] YTMUSIC ESP32 starting");
  console.begin(handleSerialCmd, nullptr);
  Serial.println("[BOOT] serial console ready - type help");

  // big tables on the heap - constructed here, not in static initializers
  catalogPtr = new Catalog();
  tracks = new TrackInfo[MAX_TRACKS];
  playCtxPtr = new PlayCtx();
  Serial.println("[BOOT] memory ready");

  bool haveDisplay = false;
  if (USE_DISPLAY) {
    Wire.begin(OLED_SDA, OLED_SCL);
    Wire.setClock(400000);
    bus.begin(OLED_SDA, OLED_SCL);
    for (int i = 0; i < 2 && !haveDisplay; i++) {
      oled = new Ssd1306(&bus, OLED_ADDRESSES[i], OLED_FLIP, OLED_CONTRAST);
      haveDisplay = oled->begin();
    }
    if (!haveDisplay) {
      delete oled;
      oled = nullptr;
    }
  }
  pads.begin();
  ui.setCatalog(&catalog);
  ui.reset();

  bootStep("loading config");
  if (!storage.begin()) Serial.println("[BOOT] LittleFS failed");
  if (!storage.load(catalog)) {
    // first boot: try compile-time secrets
    catalog.clear();
#if defined(WIFI_SSID) && defined(WIFI_PASSWORD)
    snprintf(catalog.wifiSsid, sizeof(catalog.wifiSsid), "%s", WIFI_SSID);
    snprintf(catalog.wifiPass, sizeof(catalog.wifiPass), "%s", WIFI_PASSWORD);
#endif
    storage.save(catalog);
  }
  ui.setVolume(catalog.volume);
  if (!catalog.cloudHost[0]) {
    snprintf(catalog.cloudHost, sizeof(catalog.cloudHost), "%s", CLOUD_HOST);
  }
  ensurePairCode();

  bootStep("wifi join");
  net.begin();
  bool wifiOk = catalog.wifiSsid[0] && net.join(catalog.wifiSsid, catalog.wifiPass);
  ui.onWifi(wifiOk, net.ssid(), net.rssi(), net.ip());
  if (wifiOk && catalog.cloudSync) {
    bootStep("cloud sync");
    doCloudSync(millis());
  }

  bootStep("bluetooth");
  engine.begin();
  bt.begin(AudioEngine::provideFrames, onBtState, onBtAvrc);
  bt.setVolume(catalog.volume);
  if (catalog.btMac[0] && catalog.btAuto) bt.connectMac(catalog.btMac, catalog.btName);

  bootStep("ready");
  delay(300);
  ui.goMenu();
  renderNow();
  if (!catalog.wifiSsid[0]) ui.flash("WiFi not set", "open WiFi menu", millis());
}

void loop() {
  uint32_t now = millis();

  // ---- USB-serial console ----
  while (Serial.available() > 0) console.feed((char)Serial.read());

  // ---- buttons (press edge starts hold timer; release fires tap or hold) ----
  uint64_t mask = debouncer.update(pads.scan());
  uint64_t held = debouncer.held();
  for (int i = 0; i < 4; i++) {
    bool down = (held & (1ull << i)) != 0;
    if (down && !pressActive[i]) {
      pressActive[i] = true;
      pressStartMs[i] = now;
      holdFired[i] = false;
    } else if (down && pressActive[i] && !holdFired[i] && now - pressStartMs[i] > 550) {
      holdFired[i] = true;
      lastButtonMs = now;
      ui.onBtn(i, true, now);
    } else if (!down && pressActive[i]) {
      pressActive[i] = false;
      if (!holdFired[i]) {
        lastButtonMs = now;
        ui.onBtn(i, false, now);
      }
    }
    if (mask & (1ull << i)) { /* debounced edge already handled via held */ }
  }

  // ---- BT task events (flags set by A2DP callbacks) ----
  if (btStateEvent >= 0) {
    int st = btStateEvent;
    btStateEvent = -1;
    // raw esp_a2d_connection_state_t: 0=DISCONNECTED 1=CONNECTING 2=CONNECTED
    ui.onBt(st == 2 ? BT_CONNECTED : st == 1 ? BT_CONNECTING : BT_DOWN, bt.connectedName());
    Serial.printf("[BT] %s%s%s\n", st == 2 ? "speaker connected: " : st == 1 ? "connecting..." : "disconnected",
                  st == 2 ? bt.connectedName() : "", st == 0 ? "" : "");
    if (st == 2) ui.flash("Speaker connected", bt.connectedName(), now);
  }
  if (avrcEvent >= 0) {
    int cmd = avrcEvent;
    avrcEvent = -1;
    UiAction av;
    memset(&av, 0, sizeof(av));
    av.kind = cmd == 0 ? ACT_STOP : cmd == 1 || cmd == 2 ? ACT_PAUSE_TOGGLE
              : cmd == 3 ? ACT_NEXT : ACT_PREV;
    handleAction(av);
  }

  // ---- UI actions ----
  for (;;) {
    UiAction a = ui.takeAction();
    if (a.kind == ACT_NONE) break;
    handleAction(a);
  }

  // ---- playback pump ----
  if (engine.playing()) {
    engine.pump();
    if (engine.ended()) {
      // stream finished: advance unless repeat-one
      if (catalog.repeat == REPEAT_ONE && playCtx.isTrackList) {
        playCurrent();
      } else {
        advance(+1);
      }
    } else if (engine.stalled(now)) {
      engine.markStalled();
      Serial.println("[AUDIO] stall -> next");
      advance(+1);
    }
    publishPlayback();
  }

  // ---- async scans ----
  if (wifiScanning) {
    int n = net.scanCount();
    if (n < 0 && (now - wifiScanStartMs) > 15000) {
      // scanComplete() stays -1/-2 forever on failure; never leave the user at "Scanning..."
      wifiScanning = false;
      ui.flash("WiFi scan failed", "try again", now);
    } else if (n >= 0) {
      wifiScanning = false;
      Serial.printf("[WIFI] %d networks:\n", n);
      for (int i = 0; i < n && i < 10; i++) {
        char ssid[33];
        int rssi;
        if (net.scanResult(i, ssid, sizeof(ssid), &rssi)) {
          ui.onWifiScanResult(i, ssid, rssi);
          Serial.printf("[WIFI]   %s  rssi %d\n", ssid, rssi);
        }
      }
      net.scanClear();
      Serial.println("[WIFI] use: wifi <ssid> | <password>");
    }
  }
  if (btScanning && !bt.scanning()) {
    btScanning = false;
    bt.scanStop();  // kill the radio inquiry (and the lib's auto-restart loop) at the deadline
    Serial.printf("[BT] %d speakers:\n", bt.scanCount());
    for (int i = 0; i < bt.scanCount() && i < 12; i++) {
      const BtDevice& d = bt.scanResult(i);
      ui.onBtScanResult(i, d.name, d.mac, d.rssi);
      Serial.printf("[BT]   %2d: %s  %s  rssi %d\n", i, d.name, d.mac, d.rssi);
    }
    ui.onBtScanDone();
    Serial.println("[BT] use: bt <n>   (or bt <mac>)");
  }

  // ---- sleep timer ----
  if (sleepUntilMs && (int32_t)(now - sleepUntilMs) >= 0) {
    sleepUntilMs = 0;
    engine.stop();
    ui.flash("Sleep timer", "good night", now);
  }

  // ---- display: dim/off with inactivity; always render (marquee animates) ----
  if (now - lastRenderMs >= 33) {
    lastRenderMs = now;
    ui.tick(now);
    renderNow();
  }
  if (oled) {
    static int lastLevel = -1;
    int level = 0;
    if ((now - lastButtonMs) > SCREEN_OFF_MS && !engine.playing()) level = 2;
    else if ((now - lastButtonMs) > SCREEN_DIM_MS && !engine.playing()) level = 1;
    if (level != lastLevel) {
      lastLevel = level;
      oled->setContrast(level == 1 ? OLED_DIM_CONTRAST : OLED_CONTRAST);
      oled->setPower(level != 2);
    }
  }
}
