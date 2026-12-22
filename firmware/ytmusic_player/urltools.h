// URL parsing helpers (portable, tested on the PC): split a URL into parts, percent codec,
// query-string access, and recognition of YouTube link shapes (playlist / video / channel).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace yt {

struct UrlParts {
  char scheme[8];    // "http", "https", or "" when the URL has no scheme
  char host[96];     // hostname only (lowercased)
  int port;          // 0 = default for scheme
  char path[192];    // starts with '/' ("" becomes "/")
  char query[192];   // without '?'
  bool https() const { return strcmp(scheme, "https") == 0; }
};

inline void strCopyN(char* dst, size_t max, const char* src, size_t n) {
  if (max == 0) return;
  size_t k = 0;
  for (; k + 1 < max && k < n && src[k]; k++) dst[k] = src[k];
  dst[k] = 0;
}

inline bool urlParse(const char* url, UrlParts& out) {
  out.scheme[0] = 0;
  out.host[0] = 0;
  out.port = 0;
  out.path[0] = 0;
  out.query[0] = 0;
  const char* p = url;
  const char* colon = strstr(p, "://");
  const char* at = strchr(p, '@');  // ignore credentials if present
  if (colon && (!at || colon < at)) {
    strCopyN(out.scheme, sizeof(out.scheme), p, (size_t)(colon - p));
    for (char* s = out.scheme; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
    p = colon + 3;
    if (strcmp(out.scheme, "http") != 0 && strcmp(out.scheme, "https") != 0) return false;
  } else {
    strcpy(out.scheme, "http");
  }
  const char* slash = strchr(p, '/');
  const char* qm = strchr(p, '?');
  const char* hostEnd = p + strlen(p);
  if (slash && slash < hostEnd) hostEnd = slash;
  if (qm && qm < hostEnd) hostEnd = qm;
  const char* hostStart = p;
  if (at && at < hostEnd) hostStart = at + 1;
  const char* hcolon = nullptr;
  for (const char* s = hostStart; s < hostEnd; s++) if (*s == ':') hcolon = s;
  const char* hEnd = hcolon ? hcolon : hostEnd;
  if (hEnd <= hostStart) return false;
  strCopyN(out.host, sizeof(out.host), hostStart, (size_t)(hEnd - hostStart));
  for (char* s = out.host; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
  if (hcolon) {
    long v = 0;
    for (const char* s = hcolon + 1; s < hostEnd && *s >= '0' && *s <= '9'; s++) v = v * 10 + (*s - '0');
    out.port = (int)v;
  }
  if (slash) {
    const char* pathEnd = slash + strlen(slash);
    if (qm && qm > slash) pathEnd = qm;
    strCopyN(out.path, sizeof(out.path), slash, (size_t)(pathEnd - slash));
    if (qm) strCopyN(out.query, sizeof(out.query), qm + 1, strlen(qm + 1));
  } else {
    strcpy(out.path, "/");
    if (qm) strCopyN(out.query, sizeof(out.query), qm + 1, strlen(qm + 1));
  }
  return out.host[0] != 0;
}

inline int urlDefaultPort(const UrlParts& p) { return p.port ? p.port : (p.https() ? 443 : 80); }

// Resolve a possibly-relative URL against a base (HLS playlists use relative segment paths).
inline void urlResolve(const char* base, const char* rel, char* out, size_t max) {
  out[0] = 0;
  if (!rel || !rel[0]) return;
  if (strncmp(rel, "http://", 7) == 0 || strncmp(rel, "https://", 8) == 0) {
    strCopyN(out, max, rel, strlen(rel));
    return;
  }
  UrlParts bp;
  if (!urlParse(base, bp)) {
    strCopyN(out, max, rel, strlen(rel));
    return;
  }
  if (rel[0] == '/' && rel[1] == '/') {  // scheme-relative
    snprintf(out, max, "%s:%s", bp.https() ? "https" : "http", rel);
    return;
  }
  if (rel[0] == '/') {  // host-relative
    if (bp.port && bp.port != urlDefaultPort(bp))
      snprintf(out, max, "%s://%s:%u%s", bp.https() ? "https" : "http", bp.host, bp.port, rel);
    else
      snprintf(out, max, "%s://%s%s", bp.https() ? "https" : "http", bp.host, rel);
    return;
  }
  // path-relative: base directory + rel
  const char* slash = strrchr(bp.path, '/');
  size_t dirLen = slash ? (size_t)(slash - bp.path) + 1 : 0;
  while (rel[0] == '.' && rel[1] == '/') rel += 2;
  if (bp.port && bp.port != urlDefaultPort(bp))
    snprintf(out, max, "%s://%s:%u%.*s%s", bp.https() ? "https" : "http", bp.host, bp.port,
             (int)dirLen, bp.path, rel);
  else
    snprintf(out, max, "%s://%s%.*s%s", bp.https() ? "https" : "http", bp.host, (int)dirLen,
             bp.path, rel);
}

// Case-insensitive prefix match.
inline bool startsWithNoCase(const char* s, const char* prefix) {
  for (; *prefix; s++, prefix++) {
    char a = *s, b = *prefix;
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

// Value of a query parameter ("list=PLxx" -> "PLxx"). Returns false when absent.
inline bool queryGet(const char* query, const char* key, char* out, size_t max) {
  size_t klen = strlen(key);
  const char* p = query;
  while (*p) {
    const char* end = strchr(p, '&');
    size_t elen = end ? (size_t)(end - p) : strlen(p);
    if (elen > klen && memcmp(p, key, klen) == 0 && p[klen] == '=') {
      const char* v = p + klen + 1;
      size_t vlen = elen - klen - 1;
      size_t o = 0;
      for (size_t i = 0; i < vlen && o + 1 < max; i++) {
        char c = v[i];
        if (c == '%' && i + 2 < vlen) {
          auto hex = [](char h) -> int {
            if (h >= '0' && h <= '9') return h - '0';
            if (h >= 'a' && h <= 'f') return h - 'a' + 10;
            if (h >= 'A' && h <= 'F') return h - 'A' + 10;
            return -1;
          };
          int hi = hex(v[i + 1]), lo = hex(v[i + 2]);
          if (hi >= 0 && lo >= 0) { c = (char)(hi * 16 + lo); i += 2; }
        } else if (c == '+') {
          c = ' ';
        }
        out[o++] = c;
      }
      out[o] = 0;
      return true;
    }
    if (!end) break;
    p = end + 1;
  }
  return false;
}

inline size_t percentEncode(const char* in, char* out, size_t max) {
  static const char* hex = "0123456789ABCDEF";
  size_t o = 0;
  for (; *in && o + 4 < max; in++) {
    unsigned char c = (unsigned char)*in;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~' || c == '/' || c == ':' || c == '?' ||
        c == '=' || c == '&' || c == '.' || c == ',' || c == '@' || c == '+') {
      out[o++] = (char)c;
    } else {
      out[o++] = '%';
      out[o++] = hex[c >> 4];
      out[o++] = hex[c & 15];
    }
  }
  out[o] = 0;
  return o;
}

// ---- YouTube link recognition ----------------------------------------------------------
enum YtLinkKind : uint8_t { YT_NONE = 0, YT_PLAYLIST, YT_VIDEO, YT_CHANNEL, YT_MIX };

struct YtLink {
  YtLinkKind kind;
  char id[64];  // playlist id / video id / channel id (or "RD..." mix id)
};

inline bool ytParseLink(const char* url, YtLink& out) {
  out.kind = YT_NONE;
  out.id[0] = 0;
  UrlParts u;
  if (!urlParse(url, u)) return false;
  bool ytHost = strcmp(u.host, "youtube.com") == 0 || strcmp(u.host, "www.youtube.com") == 0 ||
                strcmp(u.host, "m.youtube.com") == 0 || strcmp(u.host, "music.youtube.com") == 0 ||
                strcmp(u.host, "youtu.be") == 0;
  if (!ytHost) return false;
  char v[64], list[64];
  bool hasV = queryGet(u.query, "v", v, sizeof(v));
  bool hasList = queryGet(u.query, "list", list, sizeof(list));
  if (hasList) {
    out.kind = (strncmp(list, "RD", 2) == 0 && !hasV) ? YT_MIX : YT_PLAYLIST;
    strCopyN(out.id, sizeof(out.id), list, strlen(list));
    return true;
  }
  if (strcmp(u.host, "youtu.be") == 0 && u.path[1]) {
    out.kind = YT_VIDEO;
    strCopyN(out.id, sizeof(out.id), u.path + 1, strlen(u.path + 1));
    char* slash = strchr(out.id, '/');
    if (slash) *slash = 0;
    return true;
  }
  if (startsWithNoCase(u.path, "/watch") && hasV) {
    out.kind = YT_VIDEO;
    strCopyN(out.id, sizeof(out.id), v, strlen(v));
    return true;
  }
  const char* shapes[] = {"/shorts/", "/live/", "/embed/", "/v/"};
  for (const char* sh : shapes) {
    size_t n = strlen(sh);
    if (strncmp(u.path, sh, n) == 0 && u.path[n]) {
      out.kind = YT_VIDEO;
      strCopyN(out.id, sizeof(out.id), u.path + n, strlen(u.path + n));
      char* slash = strchr(out.id, '/');
      if (slash) *slash = 0;
      return true;
    }
  }
  if (startsWithNoCase(u.path, "/channel/") && u.path[9]) {
    out.kind = YT_CHANNEL;
    strCopyN(out.id, sizeof(out.id), u.path + 9, strlen(u.path + 9));
    char* slash = strchr(out.id, '/');
    if (slash) *slash = 0;
    return true;
  }
  if ((u.path[0] == '/' && (u.path[1] == '@' || strncmp(u.path, "/c/", 3) == 0 || strncmp(u.path, "/user/", 6) == 0))) {
    // Custom URL / handle: Piped accepts /@handle in its /channel endpoint path form; keep the path.
    out.kind = YT_CHANNEL;
    strCopyN(out.id, sizeof(out.id), u.path + 1, strlen(u.path + 1));
    char* slash = strchr(out.id, '/');
    if (slash) *slash = 0;
    return true;
  }
  return false;
}

}  // namespace yt
