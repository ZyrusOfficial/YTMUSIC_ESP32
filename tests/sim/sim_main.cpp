// Simulator: compiles and runs the REAL firmware sketch against fake hardware (tests/sim/include).
// Scenarios drive buttons, the file-backed HTTP server, and Bluetooth events, then verify the
// SSD1306 image (OCR), the config file, PCM actually reaching the A2DP pull callback, and that
// the real MP4 demuxer was exercised. Build & run with tests/verify.py or run_sim.py.
#include <Arduino.h>
#include "FakeAudio.h"

// SimBtHooks static storage (declared in FakeAudio.h)
int32_t (*SimBtHooks::dataCb)(Frame*, int32_t) = nullptr;
bool (*SimBtHooks::ssidCb)(const char*, esp_bd_addr_t, int) = nullptr;
void (*SimBtHooks::avrcCb)(uint8_t, bool) = nullptr;
void (*SimBtHooks::stateCb)(esp_a2d_connection_state_t, void*) = nullptr;

// ---- bring in the real firmware ----
#include "../../firmware/ytmusic_player/ytmusic_player.ino"

#include <string>
#include "ocr.h"
#include "tsbuild.h"
using yt::testkit::ocrLineRaw;

static int g_fail = 0;
static int g_checks = 0;
#define CHECK(cond)                                                              \
  do {                                                                           \
    ++g_checks;                                                                  \
    if (!(cond)) {                                                               \
      ++g_fail;                                                                  \
      printf("CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
    }                                                                            \
  } while (0)
#define CHECK_STR(hay, needle)                                                   \
  do {                                                                           \
    ++g_checks;                                                                  \
    if (!strstr((hay), (needle))) {                                              \
      ++g_fail;                                                                  \
      printf("CHECK_STR FAILED %s:%d: [%s] missing [%s]\n", __FILE__, __LINE__,  \
             (hay), (needle));                                                   \
    }                                                                            \
  } while (0)

// ------------------------- driving helpers -------------------------
static void runMs(uint32_t ms) {
  uint32_t end = millis() + ms;
  while (millis() < end) {
    sim().timeUs += 5000;  // 5 ms per loop iteration
    loop();
    // the BT task pulls frames continuously when connected
    if (sim().bt.connected && SimBtHooks::dataCb) {
      Frame frames[128];
      int32_t got = SimBtHooks::dataCb(frames, 128);
      if (got > 0) {
        sim().bt.framesPulled += (uint32_t)got;
        sim().bt.lastSample = frames[got - 1].channel1;
        for (int i = 0; i < got; i++)
          if (frames[i].channel1 != 0) sim().bt.nonZeroFrames++;
      }
    }
  }
}
static void tap(int b) {
  sim().pressedPins.insert(BUTTON_PINS[b]);
  runMs(120);
  sim().pressedPins.clear();
  runMs(120);
}
static void holdBtn(int b) {
  sim().pressedPins.insert(BUTTON_PINS[b]);
  runMs(750);
  sim().pressedPins.clear();
  runMs(120);
}

static const char* screenName(int sc) {
  static const char* n[] = {"SPLASH", "NOW", "MENU", "LIST", "TEXTEDIT", "RESOLVING", "SELFTEST",
                            "PAIR", "MESSAGE"};
  return sc >= 0 && sc < 9 ? n[sc] : "?";
}
static void trace(const char* tag) {
  printf("[SIM] %s: screen=%s listKind=%d menuCursor=%d cursor=%d aps=%d\n", tag,
         screenName(ui.screen()), (int)ui.listKind(), ui.menuCursor(), ui.cursor(), ui.wifiApCount());
}

static void menuTo(int row) {
  for (int i = 0; i < 6 && ui.menuCursor() != row; i++) tap(BTN_UP);
  if (ui.menuCursor() != row) {
    for (int i = 0; i < 6 && ui.menuCursor() != row; i++) tap(BTN_DOWN);
  }
}

static std::string ocr(int page, bool invert = false) {
  char line[128];
  ocrLineRaw(sim().oled.gddram, page, line, sizeof(line), invert);
  return line;
}

static void dumpScreen(const char* tag) {
  printf("[SIM] --- screen dump: %s (screen=%s listKind=%d cursor=%d)\n", tag,
         screenName(ui.screen()), (int)ui.listKind(), ui.cursor());
  for (int p = 0; p < 4; p++) {
    printf("[SIM]   p%d norm[%s] inv[%s]\n", p, ocr(p, false).c_str(), ocr(p, true).c_str());
  }
}

static void simBtDiscoverNow() {
  for (size_t i = 0; i < sim().bt.devices.size(); i++) {
    auto& d = sim().bt.devices[i];
    esp_bd_addr_t addr = {0};
    unsigned b[6];
    if (sscanf(d[1].c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &b[0], &b[1], &b[2], &b[3], &b[4],
               &b[5]) == 6) {
      for (int k = 0; k < 6; k++) addr[k] = (uint8_t)b[k];
    }
    int rssi = d.size() > 2 ? atoi(d[2].c_str()) : -60;
    if (SimBtHooks::ssidCb) SimBtHooks::ssidCb(d[0].c_str(), addr, rssi);
  }
  sim().bt.discovering = false;
  if (SimBtHooks::stateCb && false) {}
}

static std::string readFileStr(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return "";
  std::string out;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  fclose(f);
  return out;
}
static void writeFileStr(const std::string& path, const std::string& data) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return;
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static std::string sanitizePath(const std::string& path) {
  std::string name = path;
  for (char& c : name)
    if (!isalnum((unsigned char)c)) c = '_';
  return sim().net.serverDir + "/" + name + ".body";
}

static std::string fixturesDir = "tests/host/fixtures";

static std::string ocrInvert(int page) {
  char line[128];
  ocrLineRaw(sim().oled.gddram, page, line, sizeof(line), true);
  return line;
}

// ------------------------- scenarios -------------------------
static void scenario_boot() {
  printf("[SIM] scenario: boot & menu\n");
  // stage the network fixtures
  sim().net.serverDir = "/tmp/ytmusic_sim_server";
  system(("rm -rf " + sim().net.serverDir + " && mkdir -p " + sim().net.serverDir).c_str());
  sim().net.aps = {{"Home", -50}, {"Neighbor", -80}};

  // a Piped playlist response with 3 tracks
  const char* playlistJson =
      "{\"name\":\"Mix list\",\"nextpage\":null,\"relatedStreams\":["
      "{\"url\":\"/watch?v=AAAAAAAAAAA\",\"title\":\"Track One\",\"uploader\":\"Artist A\","
      "\"duration\":120},"
      "{\"url\":\"/watch?v=BBBBBBBBBBB\",\"title\":\"Track Two\",\"uploader\":\"Artist B\","
      "\"duration\":210},"
      "{\"url\":\"/watch?v=CCCCCCCCCCC\",\"title\":\"Track Three\",\"uploader\":\"Artist C\","
      "\"duration\":180}]}";
  writeFileStr(sanitizePath("/playlists/PLdemo"), playlistJson);

  // stream responses: first track = progressive m4a (exercises the real demuxer),
  // second = MP3 stream, third = MP3 stream
  std::string m4a = readFileStr(fixturesDir + "/prog_aac.m4a");
  CHECK(m4a.size() > 100);
  std::string streamJson1 =
      "{\"title\":\"Track One\",\"relatedStreams\":[],\"audioStreams\":["
      "{\"url\":\"https://cdn.example/m1.m4a\",\"mimeType\":\"audio/mp4\",\"bitrate\":128000,"
      "\"videoOnly\":false,\"codec\":\"mp4a.40.2\"},"
      "{\"url\":\"https://cdn.example/v1.m4a\",\"mimeType\":\"audio/mp4\",\"bitrate\":256000,"
      "\"videoOnly\":true,\"codec\":\"av01\"}]}";
  const char* streamJson2 =
      "{\"title\":\"Track Two\",\"audioStreams\":["
      "{\"url\":\"https://cdn.example/s2.mp3\",\"mimeType\":\"audio/mpeg\",\"bitrate\":128000,"
      "\"videoOnly\":false}]}";
  const char* streamJson3 =
      "{\"title\":\"Track Three\",\"audioStreams\":["
      "{\"url\":\"https://cdn.example/s3.mp3\",\"mimeType\":\"audio/mpeg\",\"bitrate\":128000,"
      "\"videoOnly\":false}]}";
  writeFileStr(sanitizePath("/streams/AAAAAAAAAAA"), streamJson1);
  writeFileStr(sanitizePath("/streams/BBBBBBBBBBB"), streamJson2);
  writeFileStr(sanitizePath("/streams/CCCCCCCCCCC"), streamJson3);
  // bodies: large MP3s stay "playing" ~2 s of simulated time; the m4a is the small fixture
  writeFileStr(sanitizePath("/m1.m4a"), m4a);
  writeFileStr(sanitizePath("/s2.mp3"), std::string(256 * 1024, 'M'));
  writeFileStr(sanitizePath("/s3.mp3"), std::string(256 * 1024, 'M'));
  writeFileStr(sanitizePath("/groove.mp3"), std::string(1024 * 1024, 'G'));
  writeFileStr(sanitizePath("/jazz.mp3"), std::string(1024 * 1024, 'J'));
  writeFileStr(sanitizePath("/healthcheck"), "OK");

  // BT speakers seen during inquiry
  sim().bt.devices = {{"JBL Go", "aa:bb:cc:11:22:33", "-70"}, {"Sony", "11:22:33:44:55:66", "-85"}};

  // clean flash with a starter config (station + library links + cloud pairing)
  system(("rm -rf " + sim().flashDir + " && mkdir -p " + sim().flashDir).c_str());
  const char* cfg =
      "{\"schema\":1,"
      "\"settings\":{\"volume\":80,\"shuffle\":false,\"repeat\":\"off\","
      "\"resolvers\":[\"https://pipedapi.kavin.rocks\",\"https://pipedapi.leptons.xyz\"]},"
      "\"wifi\":{\"ssid\":\"Home\",\"pass\":\"secret\"},"
      "\"bt\":{\"auto\":true,\"mac\":\"\",\"name\":\"\"},"
      "\"library\":[{\"name\":\"My Mix\",\"items\":["
      "{\"name\":\"Mix list\",\"kind\":\"youtube\",\"url\":\"https://youtube.com/playlist?list=PLdemo\","
      "\"enabled\":true}]}],"
      "\"stations\":[{\"name\":\"Radio\",\"items\":["
      "{\"name\":\"Groove Salad\",\"kind\":\"stream\",\"url\":\"https://ice.example/groove.mp3\","
      "\"enabled\":true},"
      "{\"name\":\"Jazz\",\"kind\":\"stream\",\"url\":\"https://ice.example/jazz.mp3\","
      "\"enabled\":true}]}],"
      "\"cloud\":{\"host\":\"https://cloud.test\",\"code\":\"AB12CD\",\"sync\":true,\"rev\":0}}";
  writeFileStr(sim().flashDir + "/config.json", cfg);

  // the cloud (web page) copy of the config: adds one station, rev 5, empty wifi (device keeps its own)
  const char* cloudCfg =
      "{\"schema\":1,"
      "\"settings\":{\"volume\":80,\"shuffle\":false,\"repeat\":\"off\","
      "\"resolvers\":[\"https://pipedapi.kavin.rocks\",\"https://pipedapi.leptons.xyz\"]},"
      "\"wifi\":{\"ssid\":\"\",\"pass\":\"\"},"
      "\"bt\":{\"auto\":true,\"mac\":\"\",\"name\":\"\"},"
      "\"library\":[{\"name\":\"My Mix\",\"items\":["
      "{\"name\":\"Mix list\",\"kind\":\"youtube\",\"url\":\"https://youtube.com/playlist?list=PLdemo\","
      "\"enabled\":true}]}],"
      "\"stations\":[{\"name\":\"Radio\",\"items\":["
      "{\"name\":\"Groove Salad\",\"kind\":\"stream\",\"url\":\"https://ice.example/groove.mp3\","
      "\"enabled\":true},"
      "{\"name\":\"Jazz\",\"kind\":\"stream\",\"url\":\"https://ice.example/jazz.mp3\","
      "\"enabled\":true},"
      "{\"name\":\"Cloud Station\",\"kind\":\"stream\",\"url\":\"https://ice.example/cloud.mp3\","
      "\"enabled\":true}]}],"
      "\"cloud\":{\"host\":\"\",\"code\":\"\",\"sync\":false,\"rev\":5}}";
  writeFileStr(sanitizePath("/api/AB12CD"), cloudCfg);

  setup();
  runMs(3200);  // let the boot "ready" flash expire so the plain menu is visible

  // boot lands on the MENU
  CHECK(ui.screen() == SCR_MENU);
  std::string l0 = ocr(0), l1 = ocrInvert(1), l2 = ocr(2), l3 = ocr(3);
  printf("[SIM] menu rows: [%s] [%s] [%s] [%s]\n", l0.c_str(), l1.c_str(), l2.c_str(), l3.c_str());
  CHECK_STR(l0.c_str(), "PAIR");       // wraps above row 0
  CHECK_STR(l1.c_str(), "LIBRARY");    // cursor row
  CHECK_STR(l2.c_str(), "STATIONS");
  CHECK_STR(l3.c_str(), "1/7");
  CHECK(sim().oled.on);
  CHECK(sim().oled.contrast == OLED_CONTRAST);
  // config was parsed, then auto-synced from the cloud copy (adds "Cloud Station", rev 5)
  CHECK(catalog.library[0].count == 1);
  CHECK(catalog.stations[0].count == 3);
  CHECK(catalog.cloudRev == 5);
  CHECK_STR(catalog.wifiSsid, "Home");       // device wifi preserved (cloud copy had none)
  CHECK_STR(catalog.cloudCode, "AB12CD");
  CHECK(sim().net.hits.count("/api/AB12CD") == 1);
}

static void scenario_browse_and_toggle() {
  printf("[SIM] scenario: browse & toggle station\n");
  // menu row 1 = STATIONS
  menuTo(1);
  tap(BTN_CONFIRM);  // -> station folders
  CHECK(ui.listKind() == LK_STA_FOLDERS);
  tap(BTN_CONFIRM);  // open "Radio"
  CHECK(ui.listKind() == LK_STA_ITEMS);
  dumpScreen("sta items");
  std::string l1i = ocrInvert(1), l2 = ocr(2);
  printf("[SIM] station rows: [%s] [%s]\n", l1i.c_str(), l2.c_str());
  CHECK_STR(l1i.c_str(), "Groove Salad");
  CHECK_STR(l2.c_str(), "Jazz");
  // hold CONFIRM on row 0 toggles it off
  holdBtn(BTN_CONFIRM);
  CHECK(catalog.stations[0].items[0].enabled == false);
  std::string cfg = readFileStr(sim().flashDir + "/config.json");
  CHECK_STR(cfg.c_str(), "\"enabled\":false");
  holdBtn(BTN_CONFIRM);  // re-enable
  CHECK(catalog.stations[0].items[0].enabled == true);
  tap(BTN_BACK);  // back to folders
  CHECK(ui.listKind() == LK_STA_FOLDERS);
  tap(BTN_BACK);  // back to menu
  CHECK(ui.screen() == SCR_MENU);
}

static void scenario_play_station() {
  printf("[SIM] scenario: play station -> PCM to A2DP\n");
  menuTo(1);  // STATIONS
  tap(BTN_CONFIRM);  // station folders
  tap(BTN_CONFIRM);  // open "Radio"
  tap(BTN_CONFIRM);  // play "Groove Salad"
  CHECK(ui.screen() == SCR_NOW);
  runMs(200);
  uint32_t before = sim().bt.nonZeroFrames;
  runMs(600);
  CHECK(sim().bt.nonZeroFrames > before);  // real samples flowed through FIFO to the BT pull
  std::string l0 = ocr(0);
  printf("[SIM] now-playing title: [%s]\n", l0.c_str());
  CHECK_STR(l0.c_str(), "Groove Salad");
  // station streams got fetched
  CHECK(sim().net.hits.count("/groove.mp3") == 1);
  // volume via hold UP
  holdBtn(BTN_UP);
  CHECK(catalog.volume == 85);
  holdBtn(BTN_BACK);  // hold BACK = menu
  trace("after station");
}

static void scenario_library_play_m4a() {
  printf("[SIM] scenario: library resolve -> real MP4 demux -> PCM\n");
  ui.goMenu();
  menuTo(0);  // LIBRARY
  tap(BTN_CONFIRM);  // -> library folders
  trace("library folders");
  CHECK(ui.listKind() == LK_LIB_FOLDERS);
  tap(BTN_CONFIRM);  // open "My Mix"
  CHECK(ui.listKind() == LK_LIB_ITEMS);
  tap(BTN_CONFIRM);  // resolve "Mix list" (blocking fetch of /playlists/PLdemo)
  trace("resolved");
  dumpScreen("tracks");
  CHECK(ui.listKind() == LK_TRACKS);
  CHECK(ui.trackCount() == 3);
  std::string l1 = ocrInvert(1), l2 = ocr(2);
  printf("[SIM] tracks: [%s] [%s]\n", l1.c_str(), l2.c_str());
  CHECK_STR(l1.c_str(), "Track One");
  CHECK_STR(l2.c_str(), "Track Two");
  CHECK(sim().net.hits.count("/playlists/PLdemo") == 1);

  tap(BTN_CONFIRM);  // play track 0 = progressive m4a
  CHECK(ui.screen() == SCR_NOW);
  runMs(200);
  // the m4a stream was pulled and the REAL demuxer fed the decoder with real samples
  CHECK(sim().net.hits.count("/m1.m4a") == 1);
  CHECK(sim().bt.nonZeroFrames > 0);

  // short bodies end -> auto-next walks the track list (repeat off -> end of list)
  runMs(6000);
  CHECK(sim().net.hits.count("/streams/BBBBBBBBBBB") == 1);
  CHECK(sim().net.hits.count("/s2.mp3") == 1);
  CHECK(sim().net.hits.count("/streams/CCCCCCCCCCC") == 1);
  CHECK(sim().net.hits.count("/s3.mp3") == 1);
  std::string l0 = ocr(0);
  printf("[SIM] now screen: [%s]\n", l0.c_str());
  CHECK_STR(l0.c_str(), "Track");
  holdBtn(BTN_BACK);
  trace("after library");
}

static void scenario_bt_flow() {
  printf("[SIM] scenario: BT scan & connect\n");
  menuTo(2);  // BLUETOOTH
  tap(BTN_CONFIRM);
  CHECK(ui.listKind() == LK_BT);
  tap(BTN_CONFIRM);  // "Scan devices"
  runMs(100);
  simBtDiscoverNow();
  runMs(13000);  // 12 s discovery deadline -> results published
  trace("bt scan done");
  std::string l1 = ocrInvert(1), l2 = ocr(2);
  printf("[SIM] bt rows: [%s] [%s]\n", l1.c_str(), l2.c_str());
  CHECK_STR(l1.c_str(), "JBL Go");
  CHECK_STR(l2.c_str(), "Sony");
  tap(BTN_CONFIRM);  // connect JBL Go (row 0 after scan rows)
  runMs(100);
  CHECK(sim().bt.connected);
  CHECK_STR(catalog.btMac, "aa:bb:cc:11:22:33");
  std::string cfg = readFileStr(sim().flashDir + "/config.json");
  CHECK_STR(cfg.c_str(), "aa:bb:cc:11:22:33");
  tap(BTN_BACK);  // back to menu
  trace("after bt");
}

static void scenario_wifi_flow() {
  printf("[SIM] scenario: WiFi scan & join\n");
  menuTo(3);  // WIFI
  tap(BTN_CONFIRM);
  trace("wifi list");
  CHECK(ui.listKind() == LK_WIFI);
  tap(BTN_CONFIRM);  // "Scan networks"
  runMs(2500);  // scan completes -> rows appear
  trace("wifi scanned");
  std::string l1 = ocrInvert(1);
  printf("[SIM] wifi rows: [%s]\n", l1.c_str());
  CHECK_STR(l1.c_str(), "Home");
  tap(BTN_CONFIRM);  // pick "Home" -> password editor
  CHECK(ui.screen() == SCR_TEXTEDIT);
  // type "AB": UP moves to 'A', CONFIRM inserts; repeat for 'B'; hold CONFIRM saves
  tap(BTN_UP);
  tap(BTN_CONFIRM);
  tap(BTN_UP);
  tap(BTN_CONFIRM);
  holdBtn(BTN_CONFIRM);
  runMs(200);
  CHECK(sim().net.wifiUp);
  CHECK_STR(catalog.wifiSsid, "Home");
  CHECK_STR(catalog.wifiPass, "AB");
  tap(BTN_BACK);  // leave WIFI list -> menu
  trace("after wifi");
}

static void scenario_cloud_pair() {
  printf("[SIM] scenario: pairing screen & cloud sync\n");
  ui.goMenu();
  menuTo(6);  // PAIR
  tap(BTN_CONFIRM);
  CHECK(ui.screen() == SCR_PAIR);
  std::string l0 = ocr(0), l1 = ocr(1);
  printf("[SIM] pair screen: [%s] [%s]\n", l0.c_str(), l1.c_str());
  CHECK_STR(l0.c_str(), "PAIR: AB12CD");
  CHECK_STR(l1.c_str(), "cloud.test");

  // the user edits the web page (rev bumps to 6, station removed); tap OK = sync now
  const char* cloudCfg2 =
      "{\"schema\":1,"
      "\"settings\":{\"volume\":80,\"shuffle\":false,\"repeat\":\"off\","
      "\"resolvers\":[\"https://pipedapi.kavin.rocks\",\"https://pipedapi.leptons.xyz\"]},"
      "\"wifi\":{\"ssid\":\"\",\"pass\":\"\"},"
      "\"bt\":{\"auto\":true,\"mac\":\"\",\"name\":\"\"},"
      "\"library\":[{\"name\":\"My Mix\",\"items\":["
      "{\"name\":\"Mix list\",\"kind\":\"youtube\",\"url\":\"https://youtube.com/playlist?list=PLdemo\","
      "\"enabled\":true}]}],"
      "\"stations\":[{\"name\":\"Radio\",\"items\":["
      "{\"name\":\"Groove Salad\",\"kind\":\"stream\",\"url\":\"https://ice.example/groove.mp3\","
      "\"enabled\":true}]}],"
      "\"cloud\":{\"host\":\"\",\"code\":\"\",\"sync\":false,\"rev\":6}}";
  writeFileStr(sanitizePath("/api/AB12CD"), cloudCfg2);
  tap(BTN_CONFIRM);  // sync now
  runMs(300);
  CHECK(catalog.cloudRev == 6);
  CHECK(catalog.stations[0].count == 1);
  CHECK_STR(catalog.wifiSsid, "Home");
  CHECK_STR(catalog.cloudCode, "AB12CD");  // identity preserved
  CHECK_STR(ocrInvert(0).c_str(), "Config synced");
  // regression guard: HttpFetcher must set a sane Stream::setTimeout (the old code passed
  // SECONDS (15) as milliseconds and every network fetch died on core 3.x)
  CHECK(sim().net.timeoutMs >= 1000);

  // hold OK = new pairing code
  holdBtn(BTN_CONFIRM);
  runMs(100);
  CHECK(strlen(catalog.cloudCode) == 6);
  CHECK(strcmp(catalog.cloudCode, "AB12CD") != 0);
  tap(BTN_BACK);
  trace("after pair");
}

static void scenario_live_station() {
  printf("[SIM] scenario: YouTube live station (HLS) plays like radio\n");

  // ---- stage the HLS world: Piped says "livestream" with a master manifest ----
  const char* liveJson =
      "{\"title\":\"Deep Focus\",\"livestream\":true,"
      "\"hlsUrl\":\"https://hls.test/master.m3u8\",\"audioStreams\":[]}";
  writeFileStr(sanitizePath("/streams/LIVE1234567"), liveJson);

  const char* master =
      "#EXTM3U\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS=\"mp4a.40.2\"\n"
      "audio/index.m3u8\n";
  writeFileStr(sanitizePath("/master.m3u8"), master);

  const char* media =
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:7\n"
      "#EXTINF:4.0,\n"
      "seg1.ts\n"
      "#EXTINF:4.0,\n"
      "seg2.ts\n"
      "#EXTINF:4.0,\n"
      "seg3.ts\n"
      "#EXT-X-ENDLIST\n";
  writeFileStr(sanitizePath("/audio/index.m3u8"), media);

  // three TS segments with 1200 ADTS frames each (~29 KB) so the station plays
  // for a couple of simulated seconds like a real 24/7 stream
  static uint8_t frames[1200 * 24];
  for (int i = 0; i < 1200; i++) {
    uint8_t* f = frames + i * 24;
    for (int j = 0; j < 24; j++) f[j] = (uint8_t)(0x40 + j);
    f[0] = 0xFF; f[1] = 0xF1; f[2] = 0x50; f[3] = 0x80;
    f[4] = 3; f[5] = 0x1F; f[6] = 0xFC;
  }
  static uint8_t tsBuf[32768];
  for (int seg = 1; seg <= 3; seg++) {
    size_t n = yt::testkit::buildTsSegment(frames, sizeof(frames), tsBuf, sizeof(tsBuf));
    CHECK(n > 25000);
    char path[64];
    snprintf(path, sizeof(path), "/audio/seg%d.ts", seg);
    writeFileStr(sanitizePath(path), std::string((char*)tsBuf, n));
  }

  // the web page now lists the live stream as a station -> sync it onto the device
  const char* cloudCfg3 =
      "{\"schema\":1,"
      "\"settings\":{\"volume\":80,\"shuffle\":false,\"repeat\":\"off\","
      "\"resolvers\":[\"https://pipedapi.kavin.rocks\",\"https://pipedapi.leptons.xyz\"]},"
      "\"wifi\":{\"ssid\":\"\",\"pass\":\"\"},"
      "\"bt\":{\"auto\":true,\"mac\":\"\",\"name\":\"\"},"
      "\"library\":[{\"name\":\"My Mix\",\"items\":["
      "{\"name\":\"Mix list\",\"kind\":\"youtube\",\"url\":\"https://youtube.com/playlist?list=PLdemo\","
      "\"enabled\":true}]}],"
      "\"stations\":[{\"name\":\"Radio\",\"items\":["
      "{\"name\":\"Groove Salad\",\"kind\":\"stream\",\"url\":\"https://ice.example/groove.mp3\","
      "\"enabled\":true},"
      "{\"name\":\"Deep Focus\",\"kind\":\"youtube\",\"url\":\"https://youtube.com/watch?v=LIVE1234567\","
      "\"enabled\":true}]}],"
      "\"cloud\":{\"host\":\"\",\"code\":\"\",\"sync\":false,\"rev\":7}}";
  // after the new-code flow the device pairs under its own generated code
  writeFileStr(sanitizePath("/api/" + std::string(catalog.cloudCode)), cloudCfg3);

  ui.goMenu();
  menuTo(6);  // PAIR
  tap(BTN_CONFIRM);
  tap(BTN_CONFIRM);  // sync now
  runMs(300);
  CHECK(catalog.cloudRev == 7);
  CHECK(catalog.stations[0].count == 2);

  // STATIONS -> Radio -> Deep Focus
  ui.goMenu();
  menuTo(1);  // STATIONS
  tap(BTN_CONFIRM);  // folder list
  tap(BTN_CONFIRM);  // open "Radio"
  CHECK(ui.listKind() == LK_STA_ITEMS);
  tap(BTN_DOWN);  // cursor -> Deep Focus
  CHECK_STR(ocrInvert(1).c_str(), "Deep Focus");
  tap(BTN_CONFIRM);  // play the live stream
  trace("live station");
  dumpScreen("live now");
  CHECK(ui.screen() == SCR_NOW);
  CHECK(ui.live());
  CHECK(engine.kind() == AUD_LIVE);
  CHECK_STR(ocr(0).c_str(), "Deep Focus");

  // HLS was resolved and segments are flowing -> audible frames on the speaker
  size_t framesBefore = sim().bt.nonZeroFrames;
  CHECK(sim().net.hits.count("/streams/LIVE1234567") == 1);
  CHECK(sim().net.hits.count("/master.m3u8") == 1);
  CHECK(sim().net.hits.count("/audio/index.m3u8") == 1);
  CHECK(sim().net.hits.count("/audio/seg1.ts") == 1);
  runMs(300);
  CHECK(sim().bt.nonZeroFrames > framesBefore);
  CHECK(ui.live());
  CHECK_STR(ocr(0).c_str(), "Deep Focus");  // still the live station, no wrap yet
  runMs(600);
  CHECK(sim().net.hits.count("/audio/seg2.ts") == 1);
  holdBtn(BTN_BACK);
  trace("after live station");
}

static void scenario_selftest() {
  printf("[SIM] scenario: self-test screen\n");
  // menu row 5 = SELFTEST (opens + runs itself)
  ui.goMenu();
  menuTo(5);
  trace("settings");
  tap(BTN_CONFIRM);
  runMs(300);
  CHECK(ui.screen() == SCR_SELFTEST);
  runMs(300);
  dumpScreen("selftest");
  std::string l1 = ocr(1);
  CHECK_STR(l1.c_str(), "OLED ok");
  tap(BTN_BACK);
  trace("after selftest");
}

static void scenario_resolve_failure() {
  printf("[SIM] scenario: resolver failure message\n");
  sim().net.faults.insert("offline");
  ui.goMenu();
  menuTo(0);  // LIBRARY
  trace("resolve fail");
  tap(BTN_CONFIRM);
  tap(BTN_CONFIRM);  // open My Mix
  tap(BTN_CONFIRM);  // resolve -> fails
  runMs(200);
  dumpScreen("fail msg");
  std::string l0 = ocrInvert(0), l1 = ocr(1);
  CHECK_STR(l0.c_str(), "Resolve failed");
  CHECK_STR(l1.c_str(), "no network?");
  sim().net.faults.clear();
}


static void scenario_serial_console() {
  printf("[SIM] scenario: USB-serial console\n");
  sim().serialIn.clear();
  sim().serialInPos = 0;

  // configure WiFi by typing - including an ssid with a space and a symbol password
  sim().serialIn += "wifi Home WiFi | s3cr3t!\n";
  runMs(200);
  CHECK(sim().net.wifiUp);
  CHECK_STR(catalog.wifiSsid, "Home WiFi");
  CHECK_STR(catalog.wifiPass, "s3cr3t!");
  CHECK(sim().serialOut.find("[WIFI] connected") != std::string::npos);
  std::string cfg = readFileStr(sim().flashDir + "/config.json");
  CHECK(cfg.find("s3cr3t!") != std::string::npos);  // persisted

  // open network (no password)
  sim().serialIn += "wifi OpenCafe\n";
  runMs(200);
  CHECK(sim().net.wifiUp);
  CHECK_STR(catalog.wifiSsid, "OpenCafe");
  CHECK_STR(catalog.wifiPass, "");

  // volume over serial
  sim().serialIn += "vol 40\n";
  runMs(100);
  CHECK(catalog.volume == 40);

  // BT scan + connect over serial
  sim().serialIn += "bt.scan\n";
  runMs(100);
  simBtDiscoverNow();
  runMs(13000);
  CHECK(sim().serialOut.find("JBL Go") != std::string::npos);
  sim().serialIn += "bt 0\n";
  runMs(200);
  CHECK(sim().bt.connected);
  CHECK_STR(catalog.btMac, "aa:bb:cc:11:22:33");
  CHECK(sim().serialOut.find("[BT] connecting to JBL Go") != std::string::npos);

  // status / help / config / unknown
  sim().serialIn += "status\nhelp\nconfig\npair\n";
  runMs(100);
  CHECK(sim().serialOut.find("[STATUS] wifi: up") != std::string::npos);
  CHECK(sim().serialOut.find("serial console. Commands") != std::string::npos);
  CHECK(sim().serialOut.find("\"schema\"") != std::string::npos);
  CHECK(sim().serialOut.find("[PAIR] code") != std::string::npos);
  sim().serialIn += "frobnicate\n";
  runMs(100);
  CHECK(sim().serialOut.find("unknown command") != std::string::npos);

  // play/stop over serial against the staged station server
  writeFileStr(sanitizePath("/console.mp3"), std::string(6000, 'x'));
  sim().serialIn += "play http://radio.test/console.mp3\n";
  runMs(400);
  CHECK(sim().net.hits.count("/console.mp3") == 1);
  sim().serialIn += "stop\n";
  runMs(100);
  CHECK(!engine.playing());
  trace("after serial console");
}

int main(int argc, char** argv) {
  if (argc > 1) fixturesDir = argv[1];
  printf("[SIM] YTMUSIC ESP32 simulator starting\n");
  scenario_boot();
  scenario_browse_and_toggle();
  scenario_bt_flow();
  scenario_play_station();
  scenario_library_play_m4a();
  scenario_wifi_flow();
  scenario_cloud_pair();
  scenario_live_station();
  scenario_selftest();
  scenario_resolve_failure();
  scenario_serial_console();

  printf("\nSIM RESULT: %d checks, %d failures\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
