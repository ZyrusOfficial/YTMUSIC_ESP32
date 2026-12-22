// HLS (HTTP Live Streaming) — just enough to play live YouTube "stations" 24/7.
// Pure parsing (host-tested in tests/host/test_core.cpp); the download loop lives in
// audio_engine.h (LiveFeed). Handles both segment flavors YouTube serves:
//   - TS  (.ts segments, AAC-ADTS inside -> ts_demux.h)
//   - CMAF (.cmfa segments + EXT-X-MAP init, fMP4 -> mp4_demux.h)
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "urltools.h"

namespace yt {

// Master playlist -> the audio variant to play.
// Preference: (1) EXT-X-MEDIA TYPE=AUDIO URI, (2) audio-only STREAM-INF (has mp4a, no video
// codecs), (3) lowest-bandwidth STREAM-INF mentioning mp4a, (4) lowest-bandwidth STREAM-INF.
struct HlsMaster {
  static bool pickVariant(const char* text, size_t len, const char* baseUrl, char* out, size_t max);
};

struct HlsSegment {
  char url[384];
  float durationSec;
};

// Media playlist -> what to download next.
struct HlsMedia {
  float targetDuration = 0;
  long mediaSequence = 0;
  bool endList = false;
  char initUrl[384] = {0};   // EXT-X-MAP (CMAF); empty when segments are TS
  int count = 0;
  HlsSegment seg[24];

  static bool parse(const char* text, size_t len, const char* baseUrl, HlsMedia& out);
};

// ---- implementation ------------------------------------------------------------------------

inline void hlsAttr(const char* line, const char* key, char* out, size_t max) {
  out[0] = 0;
  const char* p = strstr(line, key);
  if (!p) return;
  p += strlen(key);
  if (*p == '"') {
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < max) out[i++] = *p++;
    out[i] = 0;
  } else {
    size_t i = 0;
    while (*p && *p != ',' && *p != ' ' && i + 1 < max) out[i++] = *p++;
    out[i] = 0;
  }
}

inline bool hlsLooksLikeMaster(const char* text, size_t len) {
  return len > 12 && memcmp(text, "#EXTM3U", 7) == 0 && strstr(text, "#EXT-X-STREAM-INF") != nullptr;
}

inline bool HlsMaster::pickVariant(const char* text, size_t len, const char* baseUrl, char* out,
                                   size_t max) {
  out[0] = 0;
  if (len < 8 || memcmp(text, "#EXTM3U", 7) != 0) return false;

  // pass 1: an EXT-X-MEDIA audio rendition wins outright
  char line[640];
  size_t pos = 0;
  while (pos < len) {
    size_t nl = 0;
    while (pos + nl < len && text[pos + nl] != '\n') nl++;
    size_t copy = nl < sizeof(line) - 1 ? nl : sizeof(line) - 1;
    memcpy(line, text + pos, copy);
    line[copy] = 0;
    pos += nl + 1;
    if (strncmp(line, "#EXT-X-MEDIA:", 13) == 0 && strstr(line, "TYPE=AUDIO")) {
      char uri[384];
      hlsAttr(line, "URI=", uri, sizeof(uri));
      if (uri[0]) {
        urlResolve(baseUrl, uri, out, max);
        return out[0] != 0;
      }
    }
  }

  // pass 2: score STREAM-INF variants
  long bestScore = 0x7fffffff;
  char best[384] = {0};
  const char* q = text;
  while (q && *q) {
    const char* eol = strchr(q, '\n');
    size_t nl = eol ? (size_t)(eol - q) : strlen(q);
    size_t copy = nl < sizeof(line) - 1 ? nl : sizeof(line) - 1;
    memcpy(line, q, copy);
    line[copy] = 0;
    q = eol ? eol + 1 : nullptr;
    if (strncmp(line, "#EXT-X-STREAM-INF:", 18) != 0) continue;
    // the URI is the next non-comment line
    char uri[384] = {0};
    while (q && *q) {
      const char* e2 = strchr(q, '\n');
      size_t n2 = e2 ? (size_t)(e2 - q) : strlen(q);
      size_t c2 = n2 < sizeof(uri) - 1 ? n2 : sizeof(uri) - 1;
      memcpy(uri, q, c2);
      uri[c2] = 0;
      q = e2 ? e2 + 1 : nullptr;
      if (uri[0] != '#') break;
      uri[0] = 0;
    }
    if (!uri[0]) break;
    long bw = 0;
    const char* b = strstr(line, "BANDWIDTH=");
    if (b) bw = strtol(b + 10, nullptr, 10);
    const char* codecs = strstr(line, "CODECS=");
    bool hasAudio = codecs && strstr(codecs, "mp4a") != nullptr;
    bool hasVideo = codecs && (strstr(codecs, "avc1") || strstr(codecs, "vp09") ||
                               strstr(codecs, "av01") || strstr(codecs, "hvc1"));
    long score = bw / 1000;  // prefer low bandwidth
    if (hasAudio && !hasVideo) score -= 100000;  // audio-only is ideal
    else if (!hasVideo) score -= 50000;
    else if (hasAudio) score -= 10000;
    if (score < bestScore) {
      bestScore = score;
      snprintf(best, sizeof(best), "%s", uri);
    }
  }
  if (!best[0]) return false;
  urlResolve(baseUrl, best, out, max);
  return out[0] != 0;
}

inline bool HlsMedia::parse(const char* text, size_t len, const char* baseUrl, HlsMedia& out) {
  out.count = 0;
  out.endList = false;
  out.initUrl[0] = 0;
  if (len < 8 || memcmp(text, "#EXTM3U", 7) != 0) return false;

  char line[640];
  float pendingDur = 0;
  bool havePending = false;
  size_t pos = 0;
  while (pos < len && out.count < (int)(sizeof(out.seg) / sizeof(out.seg[0]))) {
    size_t nl = 0;
    while (pos + nl < len && text[pos + nl] != '\n') nl++;
    size_t copy = nl < sizeof(line) - 1 ? nl : sizeof(line) - 1;
    memcpy(line, text + pos, copy);
    line[copy] = 0;
    pos += nl + 1;
    // trim trailing CR
    size_t l = strlen(line);
    while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;

    if (l == 0) continue;
    if (strncmp(line, "#EXT-X-TARGETDURATION:", 22) == 0) {
      out.targetDuration = (float)atof(line + 22);
    } else if (strncmp(line, "#EXT-X-MEDIA-SEQUENCE:", 22) == 0) {
      out.mediaSequence = strtol(line + 22, nullptr, 10);
    } else if (strcmp(line, "#EXT-X-ENDLIST") == 0) {
      out.endList = true;
    } else if (strncmp(line, "#EXT-X-MAP:", 11) == 0) {
      char uri[384];
      hlsAttr(line, "URI=", uri, sizeof(uri));
      if (uri[0]) urlResolve(baseUrl, uri, out.initUrl, sizeof(out.initUrl));
    } else if (strncmp(line, "#EXTINF:", 8) == 0) {
      pendingDur = (float)atof(line + 8);
      havePending = true;
    } else if (line[0] != '#') {
      HlsSegment& s = out.seg[out.count];
      urlResolve(baseUrl, line, s.url, sizeof(s.url));
      if (!s.url[0]) return false;
      s.durationSec = havePending ? pendingDur : out.targetDuration;
      pendingDur = 0;
      havePending = false;
      out.count++;
    }
  }
  return out.count > 0;
}

}  // namespace yt
