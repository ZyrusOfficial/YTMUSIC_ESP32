// Reads text back out of a rendered Canvas by matching glyph bitmaps — used by tests to assert
// what the user actually sees on the screen (behavioral verification, not just calls made).
#pragma once
#include <stdio.h>
#include <string.h>
#include "canvas.h"

namespace yt {
namespace testkit {

// Recognizes one 8-pixel text row from a raw 128x4-page buffer (Canvas or simulated GDDRAM).
inline void ocrLineRaw(const uint8_t* data, int page, char* out, size_t max, bool invert = false) {
  size_t o = 0;
  const uint8_t* row = data + page * 128;
  for (int x = 0; x + 5 <= 128 && o + 1 < max; x += 6) {
    uint8_t cols[5];
    for (int i = 0; i < 5; i++) {
      uint8_t v = row[x + i];
      cols[i] = invert ? (uint8_t)~v : v;
    }
    bool empty = true;
    for (int i = 0; i < 5; i++)
      if (cols[i]) empty = false;
    if (empty) {
      out[o++] = ' ';
      continue;
    }
    char best = '?';
    for (char ch = 32; ch < 127; ch++) {
      const uint8_t* g = glyph5x7(ch);
      bool match = true;
      for (int i = 0; i < 5; i++)
        if (g[i] != cols[i]) {
          match = false;
          break;
        }
      if (match) {
        best = ch;
        break;
      }
    }
    out[o++] = best;
  }
  out[o] = 0;
  // trim trailing spaces
  while (o > 0 && out[o - 1] == ' ') out[--o] = 0;
}

// Recognizes one 8-pixel text row (page 0..3) of a Canvas.
inline void ocrLine(const Canvas& c, int page, char* out, size_t max, bool invert = false) {
  ocrLineRaw(c.data(), page, out, max, invert);
}

// True when `needle` appears in `hay` (plain substring).
inline bool contains(const char* hay, const char* needle) { return strstr(hay, needle) != nullptr; }

}  // namespace testkit
}  // namespace yt
