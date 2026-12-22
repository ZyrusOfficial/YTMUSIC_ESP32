// Line-oriented serial console: configure WiFi/BT and control playback by typing into the
// Arduino Serial Monitor (115200). Portable parser - the sketch binds it to Serial and
// executes the commands; the parser itself is host-tested.
//
// A line is dispatched on CR/LF with the first whitespace-separated token as the command
// and the untouched rest of the line as `rest` (so `wifi My Net | pass` keeps spaces and
// the `|` separator survives intact).
#pragma once
#include <stdio.h>
#include <string.h>

namespace yt {

class SerialConsole {
 public:
  static const int kMaxArgs = 8;
  static const int kLineMax = 160;
  typedef void (*Handler)(void* ctx, int argc, char** argv, const char* rest);

  void begin(Handler h, void* ctx) {
    handler_ = h;
    ctx_ = ctx;
    lineLen_ = 0;
  }

  // Feed bytes as they arrive; the handler runs when a full line has arrived.
  void feed(char ch) {
    if (ch == '\r' || ch == '\n') {
      if (lineLen_ == 0) return;  // empty line / CRLF pair
      line_[lineLen_] = 0;
      lineLen_ = 0;
      dispatch(line_);
      return;
    }
    if ((ch == 8 || ch == 127) && lineLen_ > 0) {  // backspace / DEL
      lineLen_--;
      return;
    }
    if ((unsigned char)ch < 32) return;  // drop other control bytes
    if (lineLen_ + 1 < kLineMax) line_[lineLen_++] = ch;
  }

  // Splits `line` in place on whitespace into <= maxArgs tokens; returns argc.
  static int split(char* line, char** argv, int maxArgs) {
    int argc = 0;
    char* p = line;
    for (;;) {
      while (*p == ' ' || *p == '\t') {
        *p = 0;
        p++;
      }
      if (!*p) break;
      if (argc < maxArgs) argv[argc++] = p;
      while (*p && *p != ' ' && *p != '\t') p++;
    }
    return argc;
  }

 private:
  char line_[kLineMax];
  int lineLen_ = 0;
  Handler handler_ = nullptr;
  void* ctx_ = nullptr;

  void dispatch(char* line) {
    // capture the raw rest-of-line BEFORE split() mangles the separators
    char rest[kLineMax];
    char* r = line;
    while (*r && *r != ' ' && *r != '\t') r++;
    snprintf(rest, sizeof(rest), "%s", r);
    r = rest;
    while (*r == ' ' || *r == '\t') r++;
    size_t n = strlen(r);
    while (n > 0 && (r[n - 1] == ' ' || r[n - 1] == '\t')) r[--n] = 0;  // trim tail

    char* argv[kMaxArgs];
    int argc = split(line, argv, kMaxArgs);
    if (argc == 0) return;
    if (handler_) handler_(ctx_, argc, argv, r);
  }
};

}  // namespace yt
