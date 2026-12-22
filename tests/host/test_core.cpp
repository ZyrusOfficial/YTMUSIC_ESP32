// Host test suite for every portable module of the firmware. Behavior-level assertions:
// JSON parsing (incl. fuzzing), URL/YouTube link recognition, M3U, catalog round-trip,
// Piped/Invidious response mapping, the MP4 demuxer against byte-built fixtures, the text
// editor, and full UI flows verified by OCR-ing the rendered framebuffer.
//
// usage: test_core <fixtures_dir>      (fixtures built by make_fixtures.py)
#include <stdio.h>
#include <vector>
#include <stdlib.h>
#include <string.h>

#include "catalog.h"
#include "marquee.h"
#include "mini_json.h"
#include "mp4_demux.h"
#include "m3u.h"
#include "piped.h"
#include "textedit.h"
#include "serial_console.h"
#include "ui_model.h"
#include "urltools.h"
#include "ocr.h"
#include "hls.h"
#include "ts_demux.h"
#include "tsbuild.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    ++g_checks;                                                        \
    if (!(cond)) {                                                     \
      ++g_fail;                                                        \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
    }                                                                  \
  } while (0)
#define CHECK_STR(got, want)                                                    \
  do {                                                                          \
    ++g_checks;                                                                 \
    if (strcmp((got), (want)) != 0) {                                           \
      ++g_fail;                                                                 \
      printf("FAIL %s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), (want)); \
    }                                                                           \
  } while (0)

using namespace yt;
using namespace yt::testkit;

// ---------------------------------------------------------------- JSON
static void test_json() {
  JsonTok toks[64];
  JsonDoc d;
  const char* doc = "{\"a\": 1, \"b\": [true, null, \"x\\ny\", -2.5e2], \"c\": {\"d\": \"\\u0041\\u00e9\\ud83d\\ude00\"}}";
  CHECK(d.parse(doc, toks, 64));
  int root = d.root();
  CHECK(d.isContainer(root));
  int a = d.objGet(root, "a");
  long v = 0;
  CHECK(d.getInt(a, &v) && v == 1);
  int b = d.objGet(root, "b");
  CHECK(d.isContainer(b) && d.tok(b).size == 4);
  bool bv = false;
  CHECK(d.getBool(d.arrGet(b, 0), &bv) && bv);
  CHECK(d.isNull(d.arrGet(b, 1)));
  char s[32];
  CHECK(d.getString(d.arrGet(b, 2), s, sizeof(s)));
  CHECK_STR(s, "x\ny");
  double dv = 0;
  CHECK(d.getNum(d.arrGet(b, 3), &dv) && dv == -250.0);
  CHECK(d.getString(d.objGet(d.objGet(root, "c"), "d"), s, sizeof(s)));
  CHECK_STR(s, "A\xc3\xa9\xf0\x9f\x98\x80");  // A, é, 😀 (surrogate pair)

  // errors: truncated, trailing garbage, bad escape, control char
  CHECK(!d.parse("{\"a\":", toks, 64));
  CHECK(!d.parse("{} x", toks, 64));
  CHECK(!d.parse("{\"a\": \"\\q\"}", toks, 64));
  CHECK(d.parse("[\"\"]", toks, 2));
  CHECK(!d.parse("[\"\"]", toks, 1));  // token cap too small fails cleanly
  CHECK(!d.parse("[1,2,3,4,5,6,7,8,9]", toks, 4));

  // fuzz: random bytes and random truncations of a valid doc must never crash (ASan catches more)
  srand(12345);
  char buf[256];
  for (int iter = 0; iter < 3000; iter++) {
    int n = rand() % (int)sizeof(buf);
    for (int i = 0; i < n; i++) buf[i] = (char)(rand() & 0xFF);
    JsonTok t2[96];
    JsonDoc d2;
    d2.parse(buf, (size_t)n, t2, 96);
  }
  const char* valid = "{\"k\":[1,{\"z\":\"q\"},\"tail\"]}";
  for (int cut = 0; valid[cut]; cut++) {
    JsonTok t2[32];
    JsonDoc d2;
    d2.parse(valid, (size_t)cut, t2, 32);  // any result is fine; must not crash
  }
}

// ---------------------------------------------------------------- URL
static void test_url() {
  UrlParts u;
  CHECK(urlParse("https://www.youtube.com/Playlist?list=PLabc123&x=1", u));
  CHECK_STR(u.scheme, "https");
  CHECK_STR(u.host, "www.youtube.com");
  CHECK_STR(u.path, "/Playlist");
  CHECK(u.port == 0 && urlDefaultPort(u) == 443);
  char id[32];
  CHECK(queryGet(u.query, "list", id, sizeof(id)));
  CHECK_STR(id, "PLabc123");

  CHECK(urlParse("http://ice1.somafm.com:8000/groove", u));
  CHECK(u.port == 8000 && !u.https());
  CHECK_STR(u.path, "/groove");

  CHECK(urlParse("https://youtu.be/dQw4w9WgXcQ?t=1", u));
  YtLink y;
  CHECK(ytParseLink("https://youtu.be/dQw4w9WgXcQ", y) && y.kind == YT_VIDEO);
  CHECK_STR(y.id, "dQw4w9WgXcQ");
  CHECK(ytParseLink("https://www.youtube.com/playlist?list=PLxyz", y) && y.kind == YT_PLAYLIST);
  CHECK_STR(y.id, "PLxyz");
  CHECK(ytParseLink("https://music.youtube.com/watch?v=abc123XYZ_-&list=PLq", y) && y.kind == YT_PLAYLIST);
  CHECK(ytParseLink("https://www.youtube.com/watch?v=abc123XYZ_-", y) && y.kind == YT_VIDEO);
  CHECK_STR(y.id, "abc123XYZ_-");
  CHECK(ytParseLink("https://www.youtube.com/shorts/xyz789abcde", y) && y.kind == YT_VIDEO);
  CHECK(ytParseLink("https://www.youtube.com/channel/UCuAXFkgsw1L7xaCfnd5JJOw", y) && y.kind == YT_CHANNEL);
  CHECK(ytParseLink("https://www.youtube.com/@somehandle", y) && y.kind == YT_CHANNEL);
  CHECK_STR(y.id, "@somehandle");
  CHECK(ytParseLink("https://example.com/watch?v=1", y) == false);

  char enc[64];
  percentEncode("a b/c%d", enc, sizeof(enc));
  CHECK_STR(enc, "a%20b/c%25d");
}

// ---------------------------------------------------------------- M3U
static void test_m3u() {
  M3uParser p;
  M3uItem items[32];
  const char* text =
      "#EXTM3U\n#EXTINF:-1,Great Station\nhttps://ice.example.com/a.mp3\n"
      "#EXTINF:123,Second\nhttps://ice.example.com/b.aac\n";
  CHECK(p.parse(text) == 2);
  CHECK(!p.isHls());
  CHECK_STR(p.item(0).name, "Great Station");
  CHECK_STR(p.item(1).url, "https://ice.example.com/b.aac");

  const char* pls = "[playlist]\nFile1=http://x/y.mp3\nTitle1=Hello\nFile2=http://x/z.mp3\n";
  CHECK(p.parse(pls) == 2);
  CHECK_STR(p.item(0).name, "Hello");
  CHECK_STR(p.item(1).name, "z.mp3");

  const char* hls = "#EXTM3U\n#EXT-X-TARGETDURATION:10\nhttps://x/seg1.ts\n";
  CHECK(p.parse(hls) == 1);
  CHECK(p.isHls());
  (void)items;
}

// ---------------------------------------------------------------- catalog
static const char* kConfigJson =
    "{\"schema\":1,\"settings\":{\"volume\":55,\"shuffle\":true,\"repeat\":\"all\","
    "\"resolvers\":[\"https://pipedapi.kavin.rocks\",\"https://api.piped.yt\"]},"
    "\"wifi\":{\"ssid\":\"Caf\\u00e9 WiFi\",\"pass\":\"p@ss\"},"
    "\"bt\":{\"auto\":false,\"mac\":\"aa:bb:cc:dd:ee:ff\",\"name\":\"JBL Go 3\"},"
    "\"library\":[{\"name\":\"Lo-Fi \xe2\x99\xaa\",\"items\":["
    "{\"name\":\"Chillhop\",\"kind\":\"youtube\",\"url\":\"https://www.youtube.com/playlist?list=PLx\",\"enabled\":true},"
    "{\"name\":\"Old Mix\",\"kind\":\"stream\",\"url\":\"http://a/b.mp3\",\"enabled\":false}]}],"
    "\"stations\":[{\"name\":\"Radio\",\"items\":["
    "{\"name\":\"Groove\",\"kind\":\"stream\",\"url\":\"https://ice/a\",\"enabled\":true},"
    "{\"name\":\"PC Mix\",\"kind\":\"helper\",\"url\":\"http://1.2.3.4:8642/stream/m\",\"enabled\":true},"
    "{\"name\":\"Pack\",\"kind\":\"m3u\",\"url\":\"http://1.2.3.4/list.m3u\",\"enabled\":true}]}]}";

static void test_catalog() {
  Catalog cat;
  CHECK(cat.parse(kConfigJson, strlen(kConfigJson)));
  CHECK(cat.volume == 55 && cat.shuffle && cat.repeat == REPEAT_ALL);
  CHECK_STR(cat.wifiSsid, "Café WiFi");
  CHECK_STR(cat.btMac, "aa:bb:cc:dd:ee:ff");
  CHECK(!cat.btAuto);
  CHECK(cat.libCount == 1 && cat.staCount == 1);
  CHECK_STR(cat.library[0].name, "Lo-Fi ♪");
  CHECK(cat.library[0].count == 2);
  CHECK(cat.library[0].items[0].kind == KIND_YOUTUBE && cat.library[0].items[0].enabled);
  CHECK(!cat.library[0].items[1].enabled);
  CHECK(cat.stations[0].items[1].kind == KIND_HELPER);
  CHECK(cat.stations[0].items[2].kind == KIND_M3U);

  // round-trip: serialize -> parse -> identical fields
  char buf[4096];
  size_t n = cat.serialize(buf, sizeof(buf));
  CHECK(n > 100 && n < sizeof(buf));
  Catalog cat2;
  CHECK(cat2.parse(buf, n));
  CHECK(cat2.volume == cat.volume && cat2.shuffle == cat.shuffle && cat2.repeat == cat.repeat);
  CHECK_STR(cat2.wifiSsid, cat.wifiSsid);
  CHECK_STR(cat2.library[0].name, cat.library[0].name);
  CHECK(cat2.library[0].count == 2);
  CHECK_STR(cat2.library[0].items[1].url, cat.library[0].items[1].url);
  CHECK(cat2.library[0].items[1].enabled == false);
  CHECK(cat2.staCount == 1 && cat2.stations[0].count == 3);
  CHECK_STR(cat2.resolvers[1], "https://api.piped.yt");

  // cloud pairing fields round-trip
  strcpy(cat2.cloudHost, "https://ytmusic.pages.dev");
  strcpy(cat2.cloudCode, "AB12CD");
  cat2.cloudSync = true;
  cat2.cloudRev = 42;
  n = cat2.serialize(buf, sizeof(buf));
  Catalog c4;
  CHECK(c4.parse(buf, n));
  CHECK_STR(c4.cloudHost, "https://ytmusic.pages.dev");
  CHECK_STR(c4.cloudCode, "AB12CD");
  CHECK(c4.cloudSync == true && c4.cloudRev == 42);

  // defaults + garbage
  Catalog c3;
  CHECK(!c3.parse("{bad", 4));
  c3.clear();
  CHECK(c3.volume == 80 && c3.repeat == REPEAT_OFF);
  CHECK(c3.libCount == 0 && c3.staCount == 0);
  CHECK(c3.cloudCode[0] == 0 && c3.cloudRev == 0);  // a doc without "cloud" leaves it empty

  // nextEnabled wraps and skips disabled
  const Folder& f = cat.library[0];
  CHECK(cat.nextEnabled(f, 0, +1) == 0);   // item 1 disabled -> wraps to 0
  CHECK(cat.nextEnabled(f, 1, +1) == 0);
  CHECK(cat.nextEnabled(f, 0, -1) == 0);
}

// ---------------------------------------------------------------- hls / ts (live stations)
static void test_hls() {
  using namespace yt;
  using namespace yt::testkit;
  char out[512];

  // urlResolve
  urlResolve("https://hls.test/audio/media.m3u8", "seg1.ts", out, sizeof(out));
  CHECK_STR(out, "https://hls.test/audio/seg1.ts");
  urlResolve("https://hls.test/audio/media.m3u8", "/root/seg.ts", out, sizeof(out));
  CHECK_STR(out, "https://hls.test/root/seg.ts");
  urlResolve("https://hls.test/a/b.m3u8", "https://other/x.ts", out, sizeof(out));
  CHECK_STR(out, "https://other/x.ts");
  urlResolve("https://hls.test/a/b.m3u8", "//cdn.test/x.ts", out, sizeof(out));
  CHECK_STR(out, "https://cdn.test/x.ts");

  // master: audio-only variant beats mixed, EXT-X-MEDIA wins outright
  const char* master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",URI=\"audio/rendition.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=200000,CODECS=\"avc1.4d401f,mp4a.40.2\"\n"
      "av/video.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS=\"mp4a.40.2\"\n"
      "aud/only.m3u8\n";
  CHECK(HlsMaster::pickVariant(master, strlen(master), "https://hls.test/master.m3u8", out, sizeof(out)));
  CHECK_STR(out, "https://hls.test/audio/rendition.m3u8");  // EXT-X-MEDIA first

  const char* master2 =
      "#EXTM3U\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=200000,CODECS=\"avc1.4d401f,mp4a.40.2\"\n"
      "av/video.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS=\"mp4a.40.2\"\n"
      "aud/only.m3u8\n";
  CHECK(HlsMaster::pickVariant(master2, strlen(master2), "https://hls.test/master.m3u8", out, sizeof(out)));
  CHECK_STR(out, "https://hls.test/aud/only.m3u8");  // audio-only preferred

  // media playlist: map, sequence, segments, endlist
  const char* media =
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-MEDIA-SEQUENCE:42\n"
      "#EXT-X-MAP:URI=\"init.mp4\"\n"
      "#EXTINF:2.0,\n"
      "seg42.cmfa\n"
      "#EXTINF:2.0,\n"
      "seg43.cmfa\n"
      "#EXT-X-ENDLIST\n";
  HlsMedia m;
  CHECK(HlsMedia::parse(media, strlen(media), "https://hls.test/audio/media.m3u8", m));
  CHECK(m.count == 2);
  CHECK(m.mediaSequence == 42);
  CHECK(m.endList);
  CHECK(m.targetDuration == 2.0f);
  CHECK_STR(m.initUrl, "https://hls.test/audio/init.mp4");
  CHECK_STR(m.seg[0].url, "https://hls.test/audio/seg42.cmfa");
  CHECK_STR(m.seg[1].url, "https://hls.test/audio/seg43.cmfa");

  // TS: three ADTS frames split across packets come out byte-exact
  uint8_t frames[72];  // 3 ADTS frames of 24 bytes
  for (int i = 0; i < 3; i++) {
    uint8_t* f = frames + i * 24;
    f[0] = 0xFF; f[1] = 0xF1; f[2] = 0x50; f[3] = 0x80;
    f[4] = 3; f[5] = 0x1F; f[6] = 0xFC;  // frame length 24
    f[7] = (uint8_t)(0xA0 + i);
    for (int k = 8; k < 24; k++) f[k] = (uint8_t)(i * 32 + k);
  }
  uint8_t seg[512], outb[512];
  size_t segLen = buildTsSegment(frames, sizeof(frames), seg, sizeof(seg));
  CHECK(segLen > 0 && segLen % 188 == 0);
  size_t n = TsDemux::extractAdts(seg, segLen, outb, sizeof(outb));
  CHECK(n == sizeof(frames));
  CHECK(memcmp(outb, frames, sizeof(frames)) == 0);

  // garbage in -> 0 out (no crash)
  CHECK(TsDemux::extractAdts((const uint8_t*)"not a ts segment!", 17, outb, sizeof(outb)) == 0);
}

// ---------------------------------------------------------------- piped
static const char* kPipedPlaylist =
    "{\"name\":\"My Mix\",\"uploader\":\"me\",\"nextpage\":\"TOKEN123\",\"videos\":100,"
    "\"relatedStreams\":["
    "{\"url\":\"/watch?v=AAAAAAAAAAA\",\"title\":\"Track One\",\"duration\":212,\"views\":5},"
    "{\"url\":\"/watch?v=BBBBBBBBBBB\",\"title\":\"Track Two\",\"duration\":185},"
    "{\"url\":\"/watch?v=CCCCCCCCCCC\",\"title\":\"Live now\",\"duration\":-1}]}";
static const char* kPipedStreams =
    "{\"title\":\"Track One\",\"duration\":212,\"hls\":null,"
    "\"audioStreams\":["
    "{\"url\":\"https://proxy/139\",\"mimeType\":\"audio/mp4\",\"format\":\"M4A\",\"quality\":\"48 kbps\",\"bitrate\":48000,\"videoOnly\":false},"
    "{\"url\":\"https://proxy/140hi\",\"mimeType\":\"audio/mp4\",\"format\":\"M4A\",\"quality\":\"128 kbps\",\"bitrate\":128000,\"videoOnly\":false},"
    "{\"url\":\"https://proxy/video\",\"mimeType\":\"video/mp4\",\"format\":\"M4A\",\"quality\":\"720p\",\"bitrate\":900000,\"videoOnly\":true},"
    "{\"url\":\"https://proxy/opus\",\"mimeType\":\"audio/webm\",\"format\":\"WEBMA\",\"quality\":\"160 kbps\",\"bitrate\":160000,\"videoOnly\":false}]}";
static const char* kInvVideos =
    "{\"title\":\"Alt Shape\",\"lengthSeconds\":99,"
    "\"adaptiveFormats\":["
    "{\"type\":\"audio/webm; codecs=\\\"opus\\\"\",\"bitrate\":\"160000\",\"url\":\"https://inv/op\"},"
    "{\"type\":\"audio/mp4; codecs=\\\"mp4a.40.2\\\"\",\"bitrate\":\"129481\",\"url\":\"https://inv/aac\"}]}";

static void test_piped() {
  TrackInfo tracks[8];
  char next[32], title[32];
  int n = pipedParseTracks(kPipedPlaylist, strlen(kPipedPlaylist), tracks, 8, next, sizeof(next), title, sizeof(title));
  CHECK(n == 3);
  CHECK_STR(title, "My Mix");
  CHECK_STR(next, "TOKEN123");
  CHECK_STR(tracks[0].videoId, "AAAAAAAAAAA");
  CHECK_STR(tracks[1].title, "Track Two");
  CHECK(tracks[2].durationSec == -1);

  AudioPick pick;
  CHECK(pipedParseStream(kPipedStreams, strlen(kPipedStreams), pick));
  CHECK_STR(pick.url, "https://proxy/140hi");  // higher-bitrate m4a wins
  CHECK_STR(pick.title, "Track One");
  CHECK(pick.m4a && pick.bitrateKbps == 128);
  CHECK(!pipedIsLiveOnly(kPipedStreams, strlen(kPipedStreams)));

  // Invidious shape
  TrackInfo t2[4];
  int n2 = pipedParseTracks(kInvVideos, strlen(kInvVideos), t2, 4);
  CHECK(n2 == 0);  // /videos responses are track lists only via videos[] with videoId
  const char* kInvPlaylist =
      "{\"title\":\"Alt List\",\"videos\":[{\"videoId\":\"zzz111222333\",\"title\":\"T1\",\"lengthSeconds\":60}]}";
  n2 = pipedParseTracks(kInvPlaylist, strlen(kInvPlaylist), t2, 4);
  CHECK(n2 == 1 && t2[0].durationSec == 60);
  CHECK_STR(t2[0].videoId, "zzz111222333");
  AudioPick p2;
  CHECK(pipedParseStream(kInvVideos, strlen(kInvVideos), p2));
  CHECK_STR(p2.url, "https://inv/aac");
  CHECK(p2.m4a);

  const char* kLive = "{\"title\":\"Live\",\"hls\":\"https://x/master.m3u8\",\"audioStreams\":[]}";
  CHECK(pipedIsLiveOnly(kLive, strlen(kLive)));
  AudioPick p3;
  CHECK(!pipedParseStream(kLive, strlen(kLive), p3));

  char url[160];
  pipedPlaylistUrl("https://api.example.com/", "PLx", url, sizeof(url));
  CHECK_STR(url, "https://api.example.com/playlists/PLx");
  invVideoUrl("https://inv.example.com", "abc", url, sizeof(url));
  CHECK_STR(url, "https://inv.example.com/api/v1/videos/abc");
}

// ---------------------------------------------------------------- mp4 demux
struct MemSource : Mp4Demux::Source {
  const uint8_t* data;
  size_t len, pos;
  MemSource(const uint8_t* d, size_t n) : data(d), len(n), pos(0) {}
  int read(uint8_t* buf, int max) override {
    if (pos >= len) return 0;
    size_t n = len - pos;
    if (n > (size_t)max) n = (size_t)max;
    memcpy(buf, data + pos, n);
    pos += n;
    return (int)n;
  }
};

static std::vector<uint8_t> loadFile(const char* path) {
  std::vector<uint8_t> out;
  FILE* f = fopen(path, "rb");
  if (!f) return out;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize((size_t)n);
  if (n > 0 && fread(out.data(), 1, (size_t)n, f) != (size_t)n) out.clear();
  fclose(f);
  return out;
}

struct AdtsInfo {
  int profile, rateIdx, channels, frameLen;
};
static AdtsInfo adtsInfo(const uint8_t* h) {
  AdtsInfo i;
  i.profile = (h[2] >> 6) & 3;
  i.rateIdx = (h[2] >> 2) & 0x0F;
  i.channels = ((h[2] & 1) << 2) | ((h[3] >> 6) & 3);
  i.frameLen = ((h[3] & 3) << 11) | (h[4] << 3) | ((h[5] >> 5) & 7);
  return i;
}

static void test_mp4(const char* dir) {
  char path[512];
  snprintf(path, sizeof(path), "%s/fmp4_aac.m4a", dir);
  std::vector<uint8_t> fmp4 = loadFile(path);
  CHECK(!fmp4.empty());
  if (fmp4.empty()) return;

  MemSource src(fmp4.data(), fmp4.size());
  Mp4Demux demux;
  CHECK(demux.begin(&src));
  CHECK(demux.fragmented());
  CHECK(demux.sampleRate() == 44100 && demux.channels() == 2 && demux.profile() == 1);

  const char* want[5] = {"FRAME-00!!", "FRAME-01!!!!", "FRAME-02", "FRAME-03!", "FRAME-04!!!"};
  int wantLen[5] = {10, 12, 8, 9, 11};
  uint8_t frame[4096];
  for (int i = 0; i < 5; i++) {
    int got = demux.nextFrame(frame, sizeof(frame));
    CHECK(got == 7 + wantLen[i]);
    if (got != 7 + wantLen[i]) break;
    CHECK(frame[0] == 0xFF && (frame[1] & 0xF0) == 0xF0);
    AdtsInfo ai = adtsInfo(frame);
    CHECK(ai.profile == 1 && ai.rateIdx == 4 && ai.channels == 2);
    CHECK(ai.frameLen == got);
    CHECK(memcmp(frame + 7, want[i], (size_t)wantLen[i]) == 0);
  }
  CHECK(demux.nextFrame(frame, sizeof(frame)) == 0);  // clean EOF
  CHECK(demux.framesRead() == 5);

  snprintf(path, sizeof(path), "%s/prog_aac.m4a", dir);
  std::vector<uint8_t> prog = loadFile(path);
  CHECK(!prog.empty());
  MemSource src2(prog.data(), prog.size());
  Mp4Demux d2;
  CHECK(d2.begin(&src2));
  CHECK(!d2.fragmented());
  const char* want2[4] = {"PROG-00", "PROG-01!", "PROG-02!!!", "PROG3"};
  int len2[4] = {7, 8, 10, 5};
  for (int i = 0; i < 4; i++) {
    int got = d2.nextFrame(frame, sizeof(frame));
    CHECK(got == 7 + len2[i]);
    if (got != 7 + len2[i]) break;
    CHECK(memcmp(frame + 7, want2[i], (size_t)len2[i]) == 0);
    AdtsInfo ai = adtsInfo(frame);
    CHECK(ai.frameLen == got && ai.channels == 2);
  }
  CHECK(d2.nextFrame(frame, sizeof(frame)) == 0);

  // error paths: garbage input, tiny out buffer
  snprintf(path, sizeof(path), "%s/bad.m4a", dir);
  std::vector<uint8_t> bad = loadFile(path);
  MemSource src3(bad.data(), bad.size());
  Mp4Demux d3;
  CHECK(!d3.begin(&src3));
  MemSource src4(fmp4.data(), fmp4.size());
  Mp4Demux d4;
  CHECK(d4.begin(&src4));
  CHECK(d4.nextFrame(frame, 8) == -2);  // too small for the first frame (17 bytes)

  // partial reads: a source that returns 1 byte at a time must still work
  struct TinySource : Mp4Demux::Source {
    MemSource* inner;
    explicit TinySource(MemSource* i) : inner(i) {}
    int read(uint8_t* b, int m) override { return inner->read(b, m > 1 ? 1 : m); }
  };
  MemSource base(fmp4.data(), fmp4.size());
  TinySource tiny(&base);
  Mp4Demux d5;
  CHECK(d5.begin(&tiny));
  int got = d5.nextFrame(frame, sizeof(frame));
  CHECK(got == 17 && memcmp(frame + 7, "FRAME-00!!", 10) == 0);
  for (int i = 1; i < 5; i++) CHECK(d5.nextFrame(frame, sizeof(frame)) > 0);
  CHECK(d5.nextFrame(frame, sizeof(frame)) == 0);
}

// ---------------------------------------------------------------- marquee + textedit
static void test_small_models() {
  Marquee m;
  m.setSpeed(30, 100);
  m.setTitle("short", 0);
  CHECK(m.offset(500, 5 * 6, 128) == 0);
  m.setTitle("a very long title that scrolls", 0);
  int w = 30 * 6;
  CHECK(m.offset(50, w, 128) == 0);          // still in hold time
  int o1 = m.offset(1100, w, 128);           // hold passed -> scrolling
  CHECK(o1 < 0);
  CHECK(m.offset(2100, w, 128) <= o1);       // keeps moving left (or wrapped)

  // precise formula check: 1 px scrolled after ~33ms; a full cycle wraps back to 0
  CHECK(m.offset(134, w, 128) == -1);
  CHECK(m.offset(100 + 10268, w, 128) == 0);  // 308 px scrolled == one full cycle

  TextEdit e;
  e.begin("PASS", "", true);
  CHECK(e.length() == 0 && e.masked());
  e.up();  // ' ' -> 'A'
  CHECK(e.wheelChar() == 'A');
  CHECK(e.append());
  e.down();  // 'A' -> ' '
  e.down();  // ' ' -> '~' (wrap to last charset char)
  CHECK(e.append());
  CHECK_STR(e.text(), "A~");
  e.backspace();
  CHECK_STR(e.text(), "A");
  e.toggleCase();
  e.up();  // '~' -> ' '
  e.up();  // ' ' -> 'a'
  CHECK(e.wheelChar() == 'a');
  char win[6];
  int n = e.wheelWindow(win, 5);
  CHECK(n == 5 && win[2] == 'a');
  for (int i = 0; i < 80; i++) {
    e.up();
    e.append();
  }
  CHECK(e.length() < TextEdit::kMax);  // truncates safely at the cap
  e.submit();
  CHECK(e.submitted());
}

// ---------------------------------------------------------------- UI flows (OCR-verified)
static void fillCatalog(Catalog& cat) {
  cat.clear();
  strcpy(cat.library[0].name, "Lo-Fi");
  cat.library[0].count = 2;
  strcpy(cat.library[0].items[0].name, "Chillhop");
  strcpy(cat.library[0].items[0].url, "https://www.youtube.com/playlist?list=PLx");
  cat.library[0].items[0].kind = KIND_YOUTUBE;
  cat.library[0].items[0].enabled = true;
  strcpy(cat.library[0].items[1].name, "Old Mix");
  strcpy(cat.library[0].items[1].url, "http://a/b.mp3");
  cat.library[0].items[1].kind = KIND_STREAM;
  cat.library[0].items[1].enabled = false;
  cat.libCount = 1;
  strcpy(cat.stations[0].name, "Radio");
  cat.stations[0].count = 2;
  strcpy(cat.stations[0].items[0].name, "Groove");
  strcpy(cat.stations[0].items[0].url, "https://ice/a");
  cat.stations[0].items[0].enabled = true;
  strcpy(cat.stations[0].items[1].name, "Jazz");
  strcpy(cat.stations[0].items[1].url, "https://ice/b");
  cat.stations[0].items[1].enabled = true;
  cat.staCount = 1;
}

static void press(UiModel& ui, Canvas& c, int btn, bool hold, uint32_t& now) {
  now += 100;
  ui.onBtn(btn, hold, now);
  ui.tick(now);
  ui.render(c, now);
}

static void test_ui() {
  Catalog cat;
  fillCatalog(cat);
  UiModel ui;
  ui.setCatalog(&cat);
  Canvas c;

  // splash
  ui.showSplash("booting");
  ui.render(c, 0);
  char line[64];
  ocrLine(c, 0, line, sizeof(line));
  CHECK(contains(line, "YTMUSIC ESP32"));
  ocrLine(c, 1, line, sizeof(line));
  CHECK_STR(line, "booting");

  // menu
  uint32_t now = 1000;
  ui.goMenu();
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "LIBRARY"));  // selected row
  press(ui, c, BTN_DOWN, false, now);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "STATIONS"));

  // stations -> folder -> items; hold CONFIRM toggles the item
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_STA_FOLDERS);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "Radio"));
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_STA_ITEMS);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "Groove"));
  ocrLine(c, 2, line, sizeof(line));
  CHECK(contains(line, "Jazz"));
  press(ui, c, BTN_CONFIRM, true, now);  // hold = toggle enabled
  UiAction act = ui.takeAction();
  CHECK(act.kind == ACT_TOGGLE_ITEM && act.a == 0 && act.b == 0);
  CHECK(ui.takeAction().kind == ACT_NONE);

  // play a station
  press(ui, c, BTN_CONFIRM, false, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_PLAY && act.a == 0 && act.b == 0);
  CHECK(ui.screen() == SCR_NOW);
  ui.onPlayback(true, false, "Groove Salad", "Radio", 30000, 0, "Artist - Song");
  ui.render(c, now);
  ocrLine(c, 0, line, sizeof(line));
  CHECK(contains(line, "Groove Salad"));
  ocrLine(c, 1, line, sizeof(line));
  CHECK(contains(line, "Radio"));
  CHECK(contains(line, "LIVE"));

  // volume via long UP
  press(ui, c, BTN_UP, true, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_VOLUME && act.a == 85);

  // prev/next/pause on the now screen
  press(ui, c, BTN_DOWN, false, now);
  CHECK(ui.takeAction().kind == ACT_NEXT);
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.takeAction().kind == ACT_PAUSE_TOGGLE);

  // back to menu while playing, then library -> resolve -> tracks
  press(ui, c, BTN_BACK, false, now);
  CHECK(ui.screen() == SCR_MENU);
  press(ui, c, BTN_UP, false, now);  // wrap to SELFTEST? no: menu order UP from STATIONS -> LIBRARY
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_LIB_FOLDERS);
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_LIB_ITEMS);
  press(ui, c, BTN_CONFIRM, false, now);  // select the YouTube collection
  act = ui.takeAction();
  CHECK(act.kind == ACT_RESOLVE && act.a == 0 && act.b == 0);
  CHECK(ui.screen() == SCR_RESOLVING);
  ui.render(c, now);
  ocrLine(c, 0, line, sizeof(line));
  CHECK(contains(line, "Loading"));

  TrackInfo tracks[3];
  memset(tracks, 0, sizeof(tracks));
  strcpy(tracks[0].title, "First Song");
  strcpy(tracks[0].videoId, "AAAAAAAAAAA");
  strcpy(tracks[1].title, "Second Song");
  strcpy(tracks[1].videoId, "BBBBBBBBBBB");
  strcpy(tracks[2].title, "Third Song");
  strcpy(tracks[2].videoId, "CCCCCCCCCCC");
  ui.setTracks(tracks, 3);
  ui.onResolveDone(3, now);
  CHECK(ui.screen() == SCR_LIST && ui.listKind() == LK_TRACKS);
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "First Song"));

  press(ui, c, BTN_DOWN, false, now);  // to Second Song
  press(ui, c, BTN_CONFIRM, false, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_PLAY && act.c == 1);
  CHECK(ui.screen() == SCR_NOW);

  // BT flow: menu -> BLUETOOTH -> SCAN -> device -> CONNECT
  ui.goMenu();
  now += 100;
  for (int i = 0; i < 2; i++) press(ui, c, BTN_DOWN, false, now);  // to BLUETOOTH
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_BT);
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "SCAN"));  // only rows: SCAN, Forget (no devices yet)
  press(ui, c, BTN_CONFIRM, false, now);  // start scan
  act = ui.takeAction();
  CHECK(act.kind == ACT_BT_SCAN);
  ui.onBtScanResult(0, "JBL Go 3", "aa:bb:cc:dd:ee:ff", -42);
  ui.onBtScanResult(1, "Sony SRS", "11:22:33:44:55:66", -70);
  ui.onBtScanDone();
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "JBL Go 3"));
  press(ui, c, BTN_DOWN, false, now);  // to Sony SRS
  press(ui, c, BTN_CONFIRM, false, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_BT_CONNECT && act.a == 1);
  ui.onBt(BT_CONNECTED, "Sony SRS");
  ui.goNow();
  ui.onPlayback(true, false, "Second Song", "Lo-Fi", 5000, 200000, "");
  ui.render(c, now);
  ocrLine(c, 3, line, sizeof(line));
  CHECK(contains(line, "BT"));  // BT indicator visible on the now screen

  // WiFi flow: menu (cursor stays at BLUETOOTH=2) -> WIFI -> scan -> pick AP -> password -> submit
  ui.goMenu();
  press(ui, c, BTN_DOWN, false, now);  // WIFI (menu 2 -> 3)
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_WIFI);
  press(ui, c, BTN_CONFIRM, false, now);  // the only row = scan
  act = ui.takeAction();
  CHECK(act.kind == ACT_WIFI_SCAN);
  ui.onWifiScanResult(0, "Home", -50);
  ui.onWifiScanResult(1, "Neighbor", -80);
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line), true);
  CHECK(contains(line, "Home"));
  press(ui, c, BTN_CONFIRM, false, now);  // pick "Home"
  CHECK(ui.screen() == SCR_TEXTEDIT);
  // type "ab": charset " ABC..." -> 'a' is 27 down? uppercase first: use uppercase A then B then submit
  press(ui, c, BTN_UP, false, now);  // 'A'
  press(ui, c, BTN_CONFIRM, false, now);
  press(ui, c, BTN_UP, false, now);  // 'B'
  press(ui, c, BTN_CONFIRM, false, now);
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line));
  CHECK(contains(line, "**"));  // masked entry shows two stars
  press(ui, c, BTN_CONFIRM, true, now);  // hold CONFIRM = submit
  act = ui.takeAction();
  CHECK(act.kind == ACT_WIFI_CONNECT);
  CHECK_STR(act.text, "Home\nAB");

  // settings: volume edit + shuffle toggle + repeat cycle
  ui.goMenu();
  press(ui, c, BTN_DOWN, false, now);  // SETTINGS (menu 3 -> 4)
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.listKind() == LK_SETTINGS);
  press(ui, c, BTN_CONFIRM, false, now);  // volume row -> edit mode
  press(ui, c, BTN_UP, false, now);
  press(ui, c, BTN_UP, false, now);
  press(ui, c, BTN_CONFIRM, false, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_SETTING && act.a == 0 && act.b == 95);  // 80 +5 (now screen) +5 +5
  press(ui, c, BTN_DOWN, false, now);  // shuffle row
  press(ui, c, BTN_CONFIRM, false, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_SETTING && act.a == 1 && act.b == 1);
  press(ui, c, BTN_DOWN, false, now);  // repeat row
  press(ui, c, BTN_CONFIRM, false, now);
  act = ui.takeAction();
  CHECK(act.kind == ACT_SETTING && act.a == 2 && act.b == REPEAT_ALL);

  // error flash shows on screen and clears
  ui.flash("Resolve failed", "no network", now);
  ui.render(c, now);
  ocrLine(c, 0, line, sizeof(line), true);  // title bar is inverted
  CHECK(contains(line, "Resolve failed"));
  now += 3000;
  ui.tick(now);
  ui.render(c, now);
  ocrLine(c, 0, line, sizeof(line));
  CHECK(!contains(line, "Resolve failed"));

  // selftest screen
  ui.goMenu();
  press(ui, c, BTN_DOWN, false, now);  // SELFTEST (menu 4 -> 5)
  press(ui, c, BTN_CONFIRM, false, now);
  CHECK(ui.screen() == SCR_SELFTEST);
  act = ui.takeAction();
  CHECK(act.kind == ACT_SELFTEST_RUN);
  ui.setSelftest(0, "OLED ok");
  ui.setSelftest(1, "BT chip ok");
  ui.render(c, now);
  ocrLine(c, 1, line, sizeof(line));
  CHECK_STR(line, "OLED ok");
  ocrLine(c, 2, line, sizeof(line));
  CHECK_STR(line, "BT chip ok");
}

// Regression tests for input-path bugs found on real hardware: the text editor must be
// able to type ANY printable ASCII (WiFi passwords need symbols), and UiAction.text must
// hold "<ssid 32>\n<password 63>" without truncation (was 80 -> silently cut passwords).
static void test_input_safety() {
  // 1. charset completeness across both case modes
  yt::TextEdit ed;
  ed.begin("pw", "", true);
  bool have[128] = {false};
  for (int mode = 0; mode < 2; mode++) {
    char first = ed.wheelChar();
    for (int guard = 0; guard < 200; guard++) {
      have[(unsigned char)ed.wheelChar()] = true;
      ed.up();
      if (ed.wheelChar() == first) break;  // one full cycle
    }
    ed.toggleCase();
  }
  for (int c = 32; c < 127; c++) CHECK(have[c]);  // every printable ASCII reachable

  // 2. editor buffer holds a 63-char password + NUL
  ed.begin("pw", "", true);
  for (int i = 0; i < 63; i++) CHECK(ed.append());
  CHECK(ed.length() == 63);
  CHECK(!ed.append());  // full at kMax-1

  // 3. UiAction.text fits the worst-case WiFi combo
  yt::UiAction a;
  CHECK(sizeof(a.text) >= 96);  // 32 + 1 + 63
}


// Serial console parser: tokenizing, rest-of-line capture (wifi "ssid | pass"), CRLF,
// backspace editing, control-byte filtering and long-line safety.
struct Cap {
  int argc = 0;
  char cmd[16] = {0};
  char rest[128] = {0};
  char args[4][32] = {{0}};
  int calls = 0;
};
static void capHandler(void* ctx, int argc, char** argv, const char* rest) {
  Cap* c = (Cap*)ctx;
  c->calls++;
  c->argc = argc;
  snprintf(c->cmd, sizeof(c->cmd), "%s", argv[0]);
  snprintf(c->rest, sizeof(c->rest), "%s", rest);
  for (int i = 1; i < argc && i < 4; i++) snprintf(c->args[i - 1], sizeof(c->args[0]), "%s", argv[i]);
}
static void feedAll(yt::SerialConsole& c, const char* s) {
  for (const char* p = s; *p; p++) c.feed(*p);
}
static void test_serial_console_parser() {
  yt::SerialConsole con;
  Cap cap;
  con.begin(capHandler, &cap);

  // wifi with spaces + pipe separator survives intact as rest-of-line
  feedAll(con, "wifi Home WiFi | s3cr3t!\r\n");
  CHECK(cap.calls == 1);
  CHECK_STR(cap.cmd, "wifi");
  CHECK_STR(cap.rest, "Home WiFi | s3cr3t!");

  // CRLF dispatches exactly once
  feedAll(con, "status\r\n");
  CHECK(cap.calls == 2);
  CHECK_STR(cap.cmd, "status");
  CHECK_STR(cap.rest, "");

  // simple tokens
  feedAll(con, "vol 40\n");
  CHECK(cap.argc == 2);
  CHECK_STR(cap.args[0], "40");

  // backspace/DEL editing: "abc" DEL DEL "Z" -> "aZ"
  feedAll(con, "abc\177\177Z\n");
  CHECK_STR(cap.cmd, "aZ");

  // empty lines are ignored
  feedAll(con, "\r\n\n\r");
  CHECK(cap.calls == 4);

  // control bytes dropped; long lines truncate safely (ASan-clean)
  feedAll(con, "play \x01\x02http://x/y");
  for (int i = 0; i < 300; i++) con.feed('z');
  con.feed('\n');
  CHECK_STR(cap.cmd, "play");
  CHECK(cap.rest[0] == 'h');

  // whitespace-only line -> no dispatch
  feedAll(con, "   \t  \n");
  CHECK(cap.calls == 5);
}
int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const char* dir = argc > 1 ? argv[1] : "tests/host/fixtures";
  printf("[run] test_json\n");
  test_json();
  printf("[run] test_url\n");
  test_url();
  printf("[run] test_m3u\n");
  test_m3u();
  printf("[run] test_hls\n");
  test_hls();
  printf("[run] test_catalog\n");
  test_catalog();
  printf("[run] test_piped\n");
  test_piped();
  printf("[run] test_mp4\n");
  test_mp4(dir);
  printf("[run] test_small_models\n");
  test_small_models();
  printf("[run] test_ui\n");
  test_ui();
  printf("[run] test_input_safety\n");
  test_input_safety();
  printf("[run] test_serial_console_parser\n");
  test_serial_console_parser();
  printf("%d checks, %d failures\n", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
