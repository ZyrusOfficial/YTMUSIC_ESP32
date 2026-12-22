// Token-based JSON parser (no heap, no recursion limits beyond a fixed stack). Portable code,
// tested on the PC: see tests/host/test_core.cpp (fixtures + fuzz: random bytes must not crash).
// Style is close to jsmn: the document is parsed into a caller-provided token array over the raw
// text; navigation helpers walk the tokens. Objects store "size" = number of direct child tokens
// (2 per key/value pair); arrays store the element count.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace yt {

enum JsonType : uint8_t { JSON_UNDEF = 0, JSON_OBJECT, JSON_ARRAY, JSON_STRING, JSON_NUM, JSON_BOOL, JSON_NULL };

struct JsonTok {
  JsonType type;
  int start;   // first byte in the text (strings: first byte of content, quotes excluded)
  int end;     // one past the last byte
  int size;    // direct child tokens (object: 2 per pair, array: elements)
  int parent;  // token index of the containing object/array, -1 at the root
};

class JsonDoc {
 public:
  static const int kMaxDepth = 24;

  JsonDoc() : text_(nullptr), len_(0), toks_(nullptr), cap_(0), n_(0) {}

  // Returns true on success. `cap` must be large enough for the document (one token per
  // value plus one per object key); when it is too small the parse fails cleanly.
  bool parse(const char* text, size_t len, JsonTok* toks, int cap) {
    text_ = text;
    len_ = len;
    toks_ = toks;
    cap_ = cap;
    n_ = 0;
    depth_ = 0;
    size_t i = 0;
    skipWs(i);
    if (!value(i)) return false;
    skipWs(i);
    return i == len_ && n_ > 0;
  }
  bool parse(const char* text, JsonTok* toks, int cap) {
    return parse(text, strlen(text), toks, cap);
  }

  int root() const { return n_ > 0 ? 0 : -1; }
  int count() const { return n_; }
  const JsonTok& tok(int t) const { return toks_[t]; }

  // First child token of an object/array, or -1.
  int child(int t) const {
    return (t >= 0 && t < n_ && (toks_[t].type == JSON_OBJECT || toks_[t].type == JSON_ARRAY) && toks_[t].size > 0)
               ? t + 1
               : -1;
  }
  // Next sibling of a direct child of the same container, or -1.
  int next(int t) const {
    if (t < 0 || t >= n_) return -1;
    int p = toks_[t].parent;
    if (p < 0) return -1;
    int end = skip(p);
    int s = skip(t);
    return (s < end) ? s : -1;
  }
  // Index of the token right after the whole subtree of t.
  int skip(int t) const {
    if (t < 0 || t >= n_) return n_;
    int s = t + 1;
    for (int i = 0; i < toks_[t].size && s < n_; i++) s = skip(s);
    return s;
  }

  // Object member by key (decoded comparison of the key token). Returns the value token or -1.
  int objGet(int obj, const char* key) const {
    if (obj < 0 || obj >= n_ || toks_[obj].type != JSON_OBJECT) return -1;
    int end = skip(obj);
    int c = child(obj);
    while (c >= 0 && c + 1 < end) {
      if (toks_[c].type == JSON_STRING && rawEq(toks_[c], key)) return c + 1;
      c = skip(c + 1);
    }
    return -1;
  }
  // Array element by index. Returns the element token or -1.
  int arrGet(int arr, int index) const {
    if (arr < 0 || arr >= n_ || toks_[arr].type != JSON_ARRAY || index < 0) return -1;
    int end = skip(arr);
    int c = child(arr);
    for (int i = 0; i < index && c >= 0 && c < end; i++) c = skip(c);
    return (c < 0 || c >= end) ? -1 : c;
  }

  // Raw text of a token (for JSON_NUM / JSON_BOOL / unescaped-inside-quotes strings use the
  // typed getters; this returns the exact source slice).
  bool raw(int t, const char** s, int* len) const {
    if (t < 0 || t >= n_) return false;
    *s = text_ + toks_[t].start;
    *len = toks_[t].end - toks_[t].start;
    return true;
  }

  // Decoded string value (handles \uXXXX incl. surrogate pairs -> UTF-8). Truncates safely.
  bool getString(int t, char* out, size_t max) const {
    if (max == 0) return false;
    out[0] = 0;
    if (t < 0 || t >= n_ || toks_[t].type != JSON_STRING) return false;
    size_t o = 0;
    int i = toks_[t].start;
    while (i < toks_[t].end) {
      char c = text_[i];
      if (c == '\\') {
        i++;
        if (i >= toks_[t].end) break;
        char e = text_[i++];
        switch (e) {
          case 'n': c = '\n'; break;
          case 't': c = '\t'; break;
          case 'r': c = '\r'; break;
          case 'b': c = '\b'; break;
          case 'f': c = '\f'; break;
          case '"': c = '"'; break;
          case '\\': c = '\\'; break;
          case '/': c = '/'; break;
          case 'u': {
            unsigned cp = 0;
            if (!hex4(i, cp)) { c = '?'; break; }
            i += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= toks_[t].end && text_[i] == '\\' && text_[i + 1] == 'u') {
              unsigned lo = 0;
              if (hex4(i + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
              }
            }
            o += utf8(cp, out, o, max);
            continue;
          }
          default: c = e; break;
        }
      } else {
        i++;
      }
      if (o + 1 < max) out[o++] = c;
    }
    out[o] = 0;
    return true;
  }

  bool getNum(int t, double* out) const {
    if (t < 0 || t >= n_ || toks_[t].type != JSON_NUM) return false;
    const char* s = text_ + toks_[t].start;
    char* endp = nullptr;
    double v = strtod_simple(s, &endp);
    if (endp == s) return false;
    *out = v;
    return true;
  }
  bool getInt(int t, long* out) const {
    double d;
    if (!getNum(t, &d)) return false;
    *out = (long)(d < 0 ? d - 0.5 : d + 0.5);
    return true;
  }
  bool getBool(int t, bool* out) const {
    if (t < 0 || t >= n_) return false;
    int len = toks_[t].end - toks_[t].start;
    if (toks_[t].type == JSON_BOOL && len == 4 && memcmp(text_ + toks_[t].start, "true", 4) == 0) {
      *out = true;
      return true;
    }
    if (toks_[t].type == JSON_BOOL && len == 5 && memcmp(text_ + toks_[t].start, "false", 5) == 0) {
      *out = false;
      return true;
    }
    return false;
  }
  bool isNull(int t) const { return t >= 0 && t < n_ && toks_[t].type == JSON_NULL; }
  bool isString(int t) const { return t >= 0 && t < n_ && toks_[t].type == JSON_STRING; }
  bool isContainer(int t) const {
    return t >= 0 && t < n_ && (toks_[t].type == JSON_OBJECT || toks_[t].type == JSON_ARRAY);
  }

 private:
  const char* text_;
  size_t len_;
  JsonTok* toks_;
  int cap_;
  int n_;
  int depth_;
  int parent_[kMaxDepth];

  void skipWs(size_t& i) const {
    while (i < len_ && (text_[i] == ' ' || text_[i] == '\t' || text_[i] == '\n' || text_[i] == '\r')) i++;
  }

  int add(JsonType type, size_t start) {
    if (n_ >= cap_) return -1;
    JsonTok& t = toks_[n_];
    t.type = type;
    t.start = (int)start;
    t.end = 0;
    t.size = 0;
    t.parent = depth_ > 0 ? parent_[depth_ - 1] : -1;
    return n_++;
  }

  bool rawEq(const JsonTok& t, const char* key) const {
    size_t klen = strlen(key);
    return (size_t)(t.end - t.start) == klen && memcmp(text_ + t.start, key, klen) == 0;
  }

  bool hex4(int i, unsigned& out) const {
    if (i + 4 > (int)len_) return false;
    out = 0;
    for (int k = 0; k < 4; k++) {
      char c = text_[i + k];
      unsigned v;
      if (c >= '0' && c <= '9') v = (unsigned)(c - '0');
      else if (c >= 'a' && c <= 'f') v = (unsigned)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v = (unsigned)(c - 'A' + 10);
      else return false;
      out = (out << 4) | v;
    }
    return true;
  }

  static size_t utf8(unsigned cp, char* out, size_t o, size_t max) {
    unsigned char buf[4];
    size_t n = 0;
    if (cp < 0x80) { buf[0] = (unsigned char)cp; n = 1; }
    else if (cp < 0x800) {
      buf[0] = (unsigned char)(0xC0 | (cp >> 6));
      buf[1] = (unsigned char)(0x80 | (cp & 0x3F));
      n = 2;
    } else if (cp < 0x10000) {
      buf[0] = (unsigned char)(0xE0 | (cp >> 12));
      buf[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
      buf[2] = (unsigned char)(0x80 | (cp & 0x3F));
      n = 3;
    } else {
      buf[0] = (unsigned char)(0xF0 | (cp >> 18));
      buf[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
      buf[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
      buf[3] = (unsigned char)(0x80 | (cp & 0x3F));
      n = 4;
    }
    size_t k = 0;
    for (; k < n && o + k + 1 < max; k++) out[o + k] = (char)buf[k];
    return k;
  }

  // Minimal strtod (avoids locale questions, works on every toolchain).
  static double strtod_simple(const char* s, char** endp) {
    const char* p = s;
    double sign = 1.0;
    if (*p == '-') { sign = -1.0; p++; }
    else if (*p == '+') p++;
    double v = 0.0;
    bool any = false;
    while (*p >= '0' && *p <= '9') { v = v * 10.0 + (*p - '0'); p++; any = true; }
    if (*p == '.') {
      p++;
      double f = 0.1;
      while (*p >= '0' && *p <= '9') { v += (*p - '0') * f; f *= 0.1; p++; any = true; }
    }
    if ((*p == 'e' || *p == 'E') && any) {
      p++;
      double esign = 1.0;
      if (*p == '-') { esign = -1.0; p++; }
      else if (*p == '+') p++;
      long e = 0;
      bool eany = false;
      while (*p >= '0' && *p <= '9') {
        if (e < 400) e = e * 10 + (*p - '0');  // bounded: doubles top out near 1e308
        if (e > 400) e = 400;
        p++;
        eany = true;
      }
      if (eany) {
        double m = 1.0;
        for (long k = 0; k < e; k++) m *= 10.0;
        if (esign < 0) v /= m;
        else v *= m;
      }
    }
    if (endp) *endp = (char*)(any ? p : s);
    return sign * v;
  }

  bool value(size_t& i) {
    if (depth_ >= kMaxDepth) return false;
    skipWs(i);
    if (i >= len_) return false;
    char c = text_[i];
    if (c == '{') return container(i, JSON_OBJECT);
    if (c == '[') return container(i, JSON_ARRAY);
    if (c == '"') {
      int t = add(JSON_STRING, 0);
      if (t < 0) return false;
      return stringBody(i, t);
    }
    int t = add(JSON_UNDEF, i);
    if (t < 0) return false;
    if (c == 't' && i + 4 <= len_ && memcmp(text_ + i, "true", 4) == 0) {
      toks_[t].type = JSON_BOOL;
      i += 4;
    } else if (c == 'f' && i + 5 <= len_ && memcmp(text_ + i, "false", 5) == 0) {
      toks_[t].type = JSON_BOOL;
      i += 5;
    } else if (c == 'n' && i + 4 <= len_ && memcmp(text_ + i, "null", 4) == 0) {
      toks_[t].type = JSON_NULL;
      i += 4;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
      toks_[t].type = JSON_NUM;
      if (c == '-') i++;
      bool digits = false;
      while (i < len_ && text_[i] >= '0' && text_[i] <= '9') { i++; digits = true; }
      if (i < len_ && text_[i] == '.') {
        i++;
        while (i < len_ && text_[i] >= '0' && text_[i] <= '9') { i++; digits = true; }
      }
      if (digits && i < len_ && (text_[i] == 'e' || text_[i] == 'E')) {
        i++;
        if (i < len_ && (text_[i] == '+' || text_[i] == '-')) i++;
        while (i < len_ && text_[i] >= '0' && text_[i] <= '9') i++;
      }
      if (!digits) return false;
    } else {
      return false;
    }
    toks_[t].end = (int)i;
    return true;
  }

  bool container(size_t& i, JsonType type) {
    int t = add(type, i);
    if (t < 0) return false;
    parent_[depth_++] = t;
    i++;  // consume { or [
    skipWs(i);
    char close = (type == JSON_OBJECT) ? '}' : ']';
    if (i < len_ && text_[i] == close) {
      i++;
      toks_[t].end = (int)i;
      toks_[t].size = 0;
      depth_--;
      return true;
    }
    int children = 0;
    while (true) {
      if (type == JSON_OBJECT) {
        skipWs(i);
        if (i >= len_ || text_[i] != '"') return false;
        int k = add(JSON_STRING, 0);
        if (k < 0) return false;
        if (!stringBody(i, k)) return false;
        skipWs(i);
        if (i >= len_ || text_[i] != ':') return false;
        i++;
      }
      if (!value(i)) return false;
      children += (type == JSON_OBJECT) ? 2 : 1;  // objects: key + value tokens
      skipWs(i);
      if (i < len_ && text_[i] == ',') {
        i++;
        continue;
      }
      if (i < len_ && text_[i] == close) {
        i++;
        break;
      }
      return false;
    }
    toks_[t].end = (int)i;
    toks_[t].size = children;  // objects: 2 tokens per pair; arrays: 1 per element
    depth_--;
    return true;
  }

  // Parses the body of a quoted string starting at text_[i] == '"'.
  bool stringBody(size_t& i, int t) {
    i++;  // opening quote
    size_t start = i;
    while (i < len_) {
      char c = text_[i];
      if (c == '"') {
        toks_[t].start = (int)start;
        toks_[t].end = (int)i;
        i++;
        return true;
      }
      if (c == '\\') {
        i++;
        if (i >= len_) return false;
        char e = text_[i];
        if (e == 'u') {
          if (i + 5 > len_) return false;
          for (int k = 1; k <= 4; k++) {
            char h = text_[i + k];
            bool ok = (h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F');
            if (!ok) return false;
          }
          i += 5;
        } else if (strchr("\"\\/bfnrt", e)) {
          i++;
        } else {
          return false;
        }
        continue;
      }
      if ((unsigned char)c < 0x20) return false;  // control chars must be escaped
      i++;
    }
    return false;
  }
};

// ---- grow-only heap arenas -------------------------------------------------
// The ESP32 loop task has an 8 KB stack and DRAM is tight, so big parse/scratch
// buffers live on the heap. The device is single-threaded and no parse runs
// inside another parse, so one shared arena per type is safe.
inline JsonTok* jsonToks(int n) {
  static JsonTok* buf = nullptr;
  static int cap = 0;
  if (n > cap) {
    delete[] buf;
    buf = new JsonTok[n];
    cap = n;
  }
  return buf;
}

inline char* scratchBuf(int n) {
  static char* buf = nullptr;
  static int cap = 0;
  if (n > cap) {
    delete[] buf;
    buf = new char[n];
    cap = n;
  }
  return buf;
}

}  // namespace yt
