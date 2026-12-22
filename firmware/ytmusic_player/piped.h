// Resolver protocol: builds request URLs and maps responses for no-account YouTube access.
// Primary shape: Piped API (docs.piped.video) — /playlists/{id}, /channel/{id}, /streams/{id}.
// Fallback shape: Invidious API (docs.invidious.io) — /api/v1/playlists/{id}, /api/v1/videos/{id}.
// Portable code, tested on the PC against recorded response fixtures (tests/host/test_core.cpp).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "mini_json.h"
#include "urltools.h"

namespace yt {

struct TrackInfo {
  char title[64];
  char videoId[24];
  long durationSec;
};

struct AudioPick {
  char url[256];
  char title[64];
  long durationSec;
  int bitrateKbps;
  bool m4a;  // container needs our MP4 demuxer (vs raw MP3/AAC-ADTS)
};

inline void pipedCat(char* out, size_t max, const char* base, const char* path) {
  size_t n = strlen(base);
  bool slash = n > 0 && base[n - 1] == '/';
  snprintf(out, max, "%s%s%s", base, slash ? "" : "/", path);
}

inline void pipedPlaylistUrl(const char* base, const char* id, char* out, size_t max) {
  char p[128];
  snprintf(p, sizeof(p), "playlists/%s", id);
  pipedCat(out, max, base, p);
}
inline void pipedStreamUrl(const char* base, const char* videoId, char* out, size_t max) {
  char p[128];
  snprintf(p, sizeof(p), "streams/%s", videoId);
  pipedCat(out, max, base, p);
}
inline void pipedChannelUrl(const char* base, const char* id, char* out, size_t max) {
  char p[160];
  snprintf(p, sizeof(p), "channel/%s", id);
  pipedCat(out, max, base, p);
}
// Invidious style (used when the configured resolver is an Invidious instance).
inline void invPlaylistUrl(const char* base, const char* id, char* out, size_t max) {
  char p[128];
  snprintf(p, sizeof(p), "api/v1/playlists/%s", id);
  pipedCat(out, max, base, p);
}
inline void invVideoUrl(const char* base, const char* videoId, char* out, size_t max) {
  char p[128];
  snprintf(p, sizeof(p), "api/v1/videos/%s", videoId);
  pipedCat(out, max, base, p);
}
inline void invChannelUrl(const char* base, const char* id, char* out, size_t max) {
  char p[160];
  snprintf(p, sizeof(p), "api/v1/channels/%s", id);
  pipedCat(out, max, base, p);
}

// Extracts the video id from "/watch?v=ID" (Piped) or uses a bare id (Invidious).
inline bool trackIdFromUrl(const char* url, char* out, size_t max) {
  const char* q = strchr(url, '?');
  if (q && queryGet(q + 1, "v", out, max)) return true;
  if (url[0] == '/') url++;
  if (strncmp(url, "watch/", 6) == 0) url += 6;
  strCopyN(out, max, url, strlen(url));
  return out[0] != 0;
}

// Parses a playlist (Piped: relatedStreams[]/name/nextpage; Invidious: videos[]/title).
// Returns the number of tracks stored, or -1 on a parse error. `nextPage` (may be null) receives
// the Piped nextpage token ("" when there is none).
int inline pipedParseTracks(const char* json, size_t len, TrackInfo* out, int max,
                            char* nextPage = nullptr, size_t npMax = 0,
                            char* listTitle = nullptr, size_t ltMax = 0);

inline int pipedParseTracks(const char* json, size_t len, TrackInfo* out, int max,
                            char* nextPage, size_t npMax, char* listTitle, size_t ltMax) {
  if (nextPage && npMax) nextPage[0] = 0;
  if (listTitle && ltMax) listTitle[0] = 0;
  JsonTok* toks = jsonToks(2048);
  JsonDoc doc;
  if (!doc.parse(json, len, toks, 2048)) return -1;
  int root = doc.root();
  if (root < 0 || !doc.isContainer(root)) return -1;

  if (listTitle && ltMax) {
    int t = doc.objGet(root, "name");  // Piped playlist name
    if (t < 0) t = doc.objGet(root, "title");  // Invidious / channel title
    if (t >= 0) doc.getString(t, listTitle, ltMax);
  }
  if (nextPage && npMax) {
    int t = doc.objGet(root, "nextpage");
    if (t >= 0 && doc.isString(t)) doc.getString(t, nextPage, npMax);
  }

  int arr = doc.objGet(root, "relatedStreams");  // Piped
  if (arr < 0) arr = doc.objGet(root, "videos");  // Invidious playlist
  if (arr < 0) arr = doc.objGet(root, "uploads"); // Invidious channel (some shapes)
  if (arr < 0) return 0;

  int n = 0;
  for (int i = 0; i < max; i++) {
    int it = doc.arrGet(arr, i);
    if (it < 0) break;
    TrackInfo& tr = out[n];
    memset(&tr, 0, sizeof(tr));
    bool ok = false;
    int u = doc.objGet(it, "url");  // Piped: "/watch?v=ID"
    if (u >= 0 && doc.isString(u)) {
      char buf[128];
      if (doc.getString(u, buf, sizeof(buf)) && trackIdFromUrl(buf, tr.videoId, sizeof(tr.videoId))) ok = true;
    }
    if (!ok) {
      int v = doc.objGet(it, "videoId");  // Invidious
      if (v >= 0 && doc.isString(v)) ok = doc.getString(v, tr.videoId, sizeof(tr.videoId));
    }
    if (!ok) continue;
    int t = doc.objGet(it, "title");
    if (t >= 0) doc.getString(t, tr.title, sizeof(tr.title));
    long d = 0;
    int dt = doc.objGet(it, "duration");
    if (dt < 0) dt = doc.objGet(it, "lengthSeconds");
    if (dt >= 0) doc.getInt(dt, &d);
    tr.durationSec = d;
    n++;
  }
  return n;
}

// Picks the best audio stream URL from a /streams/{id} (Piped) or /api/v1/videos/{id} (Invidious)
// response. Prefers audio/mp4 (M4A) at the highest bitrate that is not videoOnly; falls back to
// any audio/* entry. Returns false when the response has no usable audio (e.g. live HLS only).
inline bool pipedParseStream(const char* json, size_t len, AudioPick& out) {
  memset(&out, 0, sizeof(out));
  JsonTok* toks = jsonToks(2048);
  JsonDoc doc;
  if (!doc.parse(json, len, toks, 2048)) return false;
  int root = doc.root();
  if (root < 0 || !doc.isContainer(root)) return false;

  int t = doc.objGet(root, "title");
  if (t >= 0) doc.getString(t, out.title, sizeof(out.title));
  long d = 0;
  int dt = doc.objGet(root, "duration");
  if (dt < 0) dt = doc.objGet(root, "lengthSeconds");
  if (dt >= 0) doc.getInt(dt, &d);
  out.durationSec = d;

  int arr = doc.objGet(root, "audioStreams");  // Piped
  if (arr < 0) arr = doc.objGet(root, "adaptiveFormats");  // Invidious
  if (arr < 0) return false;

  long bestScore = -1;
  for (int i = 0;; i++) {
    int it = doc.arrGet(arr, i);
    if (it < 0) break;
    char mime[48] = {0}, format[16] = {0}, quality[24] = {0};
    bool videoOnly = false;
    int mt = doc.objGet(it, "mimeType");  // Piped
    if (mt < 0) mt = doc.objGet(it, "type");  // Invidious: "audio/mp4; codecs=..."
    if (mt >= 0) doc.getString(mt, mime, sizeof(mime));
    int ft = doc.objGet(it, "format");
    if (ft >= 0) doc.getString(ft, format, sizeof(format));
    int qt = doc.objGet(it, "quality");
    if (qt >= 0) doc.getString(qt, quality, sizeof(quality));
    int vt = doc.objGet(it, "videoOnly");
    if (vt >= 0) doc.getBool(vt, &videoOnly);
    if (videoOnly) continue;
    bool isAudio = startsWithNoCase(mime, "audio") || strstr(format, "M4A") != nullptr ||
                   strstr(format, "MP3") != nullptr || strstr(quality, "kbps") != nullptr;
    if (!isAudio) continue;
    bool isMp4 = startsWithNoCase(mime, "audio/mp4") || strcmp(format, "M4A") == 0 ||
                 strstr(mime, "mp4a") != nullptr;

    long bitrate = 0;
    int bt = doc.objGet(it, "bitrate");
    if (bt >= 0) {
      doc.getInt(bt, &bitrate);
      if (bitrate >= 1000) bitrate /= 1000;  // both Piped and Invidious report bits/s
    } else {
      int qt2 = doc.objGet(it, "quality");  // e.g. "128 kbps"
      if (qt2 >= 0) {
        char q2[24] = {0};
        if (doc.getString(qt2, q2, sizeof(q2))) {
          long v = 0;
          for (const char* s = q2; *s >= '0' && *s <= '9'; s++) v = v * 10 + (*s - '0');
          bitrate = v;
        }
      }
    }
    int urlTok = doc.objGet(it, "url");
    if (urlTok < 0) continue;

    // Score: mp4 preferred (2000 bonus) + bitrate in kbps.
    long score = (isMp4 ? 2000 : 0) + bitrate;
    if (score > bestScore) {
      bestScore = score;
      if (!doc.getString(urlTok, out.url, sizeof(out.url))) continue;
      out.bitrateKbps = (int)bitrate;
      out.m4a = isMp4;
    }
  }
  return out.url[0] != 0;
}

// True when a /streams response only offers HLS (live stream) — the caller shows a clear error.
// Extract the HLS manifest URL of a live stream: {"livestream":true,"hlsUrl":"https://..."}.
inline bool pipedParseLive(const char* json, size_t len, char* out, size_t max) {
  JsonTok* toks = jsonToks(256);
  JsonDoc doc;
  if (!doc.parse(json, len, toks, 256)) return false;
  int root = doc.root();
  int h = doc.objGet(root, "hlsUrl");
  if (h < 0) h = doc.objGet(root, "hls");
  return h >= 0 && doc.getString(h, out, max) && out[0] != 0;
}

inline bool pipedIsLiveOnly(const char* json, size_t len) {
  JsonTok* toks = jsonToks(256);
  JsonDoc doc;
  if (!doc.parse(json, len, toks, 256)) return false;
  int root = doc.root();
  if (root < 0) return false;
  int hls = doc.objGet(root, "hls");
  if (hls < 0 || !doc.isString(hls)) return false;
  char buf[8];
  return doc.getString(hls, buf, sizeof(buf)) && buf[0] != 0;
}

}  // namespace yt
