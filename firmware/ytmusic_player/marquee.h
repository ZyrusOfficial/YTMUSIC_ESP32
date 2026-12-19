// Marquee (scrolling long titles) math. Portable, tested on the PC.
#pragma once
#include <stdint.h>
#include <string.h>
#include "canvas.h"

namespace yt {

class Marquee {
 public:
  Marquee() : pxPerSec_(30), holdMs_(1200), startMs_(0), same_(false) { title_[0] = 0; }
  void setSpeed(uint16_t pxPerSec, uint16_t holdMs) {
    pxPerSec_ = pxPerSec;
    holdMs_ = holdMs;
  }
  // Feed the current title; resets the animation when the title changes.
  void setTitle(const char* title, uint32_t nowMs) {
    if (strncmp(title_, title, sizeof(title_) - 1) != 0) {
      strCopyN(title_, sizeof(title_), title, strlen(title));
      startMs_ = nowMs;
      same_ = false;
    } else {
      same_ = true;
    }
  }
  // Pixel offset for rendering at `nowMs`; 0 while the hold time runs, then scrolls left
  // (negative offset) and wraps after the text plus one screen of blank.
  int offset(uint32_t nowMs, int textPx, int viewPx) const {
    if (textPx <= viewPx) return 0;
    uint32_t elapsed = nowMs - startMs_;
    if (elapsed < holdMs_) return 0;
    uint32_t scrolled = (uint32_t)(((uint64_t)(elapsed - holdMs_) * pxPerSec_) / 1000);
    int cycle = textPx + viewPx;  // text scrolls fully out, then back in
    int off = (int)(scrolled % (uint32_t)cycle);
    return -off;
  }
  const char* title() const { return title_; }

 private:
  char title_[64];
  uint16_t pxPerSec_;
  uint16_t holdMs_;
  uint32_t startMs_;
  bool same_;
};

}  // namespace yt
