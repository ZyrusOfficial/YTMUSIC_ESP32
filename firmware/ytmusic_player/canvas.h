// Adapted from CHIPTUNE32 (github.com/ZyrusOfficial/CHIPTUNE32) by the same author — reused with permission.
// A 128 x 32 black and white picture, stored the way the SSD1306 screen wants it:
// 4 "pages" of 8 pixel rows; byte (page * 128 + x) holds the 8 pixels of that column, bit 0 on top.
// Portable code, tested on a PC.
#pragma once
#include <stdint.h>
#include <string.h>
#include "font5x7.h"

namespace yt {

class Canvas {
 public:
  static const int kWidth = 128;
  static const int kHeight = 32;
  static const int kPages = 4;
  static const int kCharW = 6;  // 5 pixel glyph + 1 pixel gap
  static const int kCols = 21;  // whole characters per line

  Canvas() { clear(); }
  void clear() { memset(buf_, 0, sizeof(buf_)); }
  const uint8_t* data() const { return buf_; }
  uint8_t* data() { return buf_; }

  void pixel(int x, int y, bool on) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return;
    uint8_t& b = buf_[(y >> 3) * kWidth + x];
    if (on) b |= (uint8_t)(1u << (y & 7));
    else b &= (uint8_t)~(1u << (y & 7));
  }
  bool get(int x, int y) const {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return false;
    return (buf_[(y >> 3) * kWidth + x] >> (y & 7)) & 1;
  }
  void fillRect(int x, int y, int w, int h, bool on) {
    for (int j = 0; j < h; j++)
      for (int i = 0; i < w; i++) pixel(x + i, y + j, on);
  }
  void rect(int x, int y, int w, int h) {  // 1 pixel outline
    for (int i = 0; i < w; i++) {
      pixel(x + i, y, true);
      pixel(x + i, y + h - 1, true);
    }
    for (int j = 0; j < h; j++) {
      pixel(x, y + j, true);
      pixel(x + w - 1, y + j, true);
    }
  }

  // Draws text on one 8 pixel row (page 0-3). x may be negative or past the edge: the picture is clipped.
  void text(int x, int page, const char* s) {
    if (page < 0 || page >= kPages) return;
    for (; *s; ++s, x += kCharW) {
      if (x + 5 <= 0 || x >= kWidth) continue;
      const uint8_t* g = glyph5x7(*s);
      for (int c = 0; c < 5; c++) {
        int xx = x + c;
        if (xx >= 0 && xx < kWidth) buf_[page * kWidth + xx] = g[c];
      }
      if (x + 5 >= 0 && x + 5 < kWidth) buf_[page * kWidth + x + 5] = 0;  // gap column
    }
  }
  // Text at any position and size (scale 1 = 6 x 8 pixels per character). Inverted text is black on a white block.
  // Only pixels inside the window clipL <= x < clipR are touched.
  void textEx(int x, int y, const char* s, int scale, bool inverted, int clipL, int clipR) {
    if (clipL < 0) clipL = 0;
    if (clipR > kWidth) clipR = kWidth;
    for (; *s; ++s, x += kCharW * scale) {
      if (x + kCharW * scale <= clipL) continue;
      if (x >= clipR) break;
      const uint8_t* g = glyph5x7(*s);
      for (int c = 0; c < 6; c++) {  // 5 glyph columns and one gap column
        uint8_t col = c < 5 ? g[c] : 0;
        for (int r = 0; r < 8; r++) {
          bool on = (col >> r) & 1;
          if (inverted) on = !on;
          for (int sx = 0; sx < scale; sx++) {
            int px = x + c * scale + sx;
            if (px < clipL || px >= clipR) continue;
            for (int sy = 0; sy < scale; sy++) pixel(px, y + r * scale + sy, on);
          }
        }
      }
    }
  }
  void textAt(int x, int y, const char* s, int scale = 1) { textEx(x, y, s, scale, false, 0, kWidth); }

  // Draws a small picture (rows of bits, see icons.h). With `erase` the lit bits are drawn black (for white backgrounds).
  void bitmap(int x, int y, const uint8_t* rows, int w, int h, int scale = 1, bool erase = false) {
    for (int j = 0; j < h; j++)
      for (int i = 0; i < w; i++)
        if ((rows[j] >> (w - 1 - i)) & 1)
          for (int sx = 0; sx < scale; sx++)
            for (int sy = 0; sy < scale; sy++) pixel(x + i * scale + sx, y + j * scale + sy, !erase);
  }

  void clearPage(int page) {
    if (page >= 0 && page < kPages) memset(buf_ + page * kWidth, 0, kWidth);
  }
  static int textWidth(const char* s) { return (int)strlen(s) * kCharW; }

 private:
  uint8_t buf_[kWidth * kPages];
};

}  // namespace yt
