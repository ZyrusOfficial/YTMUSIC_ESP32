// 4-button text editor model (WiFi passwords, SSIDs, short names). Portable, tested on the PC.
// The UI shows a character wheel; UP/DOWN change the character, CONFIRM appends and moves on,
// BACK deletes; long-CONFIRM submits. Uppercase/lowercase/digits/punctuation all reachable.
#pragma once
#include <stdint.h>
#include <string.h>

namespace yt {

class TextEdit {
 public:
  static const int kMax = 64;

  void begin(const char* label, const char* initial, bool masked) {
    strCopyN(label_, sizeof(label_), label, strlen(label));
    strCopyN(text_, sizeof(text_), initial ? initial : "", initial ? strlen(initial) : 0);
    masked_ = masked;
    wheel_ = 0;
    upper_ = true;
    submitted_ = false;
    cancelled_ = false;
  }
  const char* label() const { return label_; }
  const char* text() const { return text_; }
  bool masked() const { return masked_; }
  int length() const { return (int)strlen(text_); }
  bool submitted() const { return submitted_; }

  // The character currently on the wheel (index 0 of the wheel window).
  char wheelChar() const { return charset()[wheel_]; }
  // Window of wheel characters around the cursor for rendering: returns count (<=5).
  int wheelWindow(char* out, int max) const {
    const char* cs = charset();
    int n = (int)strlen(cs);
    int k = 0;
    for (int i = -2; i <= 2 && k < max; i++) {
      int idx = (wheel_ + i + n * 2) % n;
      out[k++] = cs[idx];
    }
    return k;
  }
  int wheelIndex() const { return wheel_; }
  bool upper() const { return upper_; }

  void up() {
    int n = (int)strlen(charset());
    wheel_ = (wheel_ + 1) % n;
  }
  void down() {
    int n = (int)strlen(charset());
    wheel_ = (wheel_ + n - 1) % n;
  }
  void toggleCase() { upper_ = !upper_; }
  // Appends the wheel character. Returns false when the buffer is full.
  bool append() {
    int len = length();
    if (len + 1 >= kMax) return false;
    text_[len] = wheelChar();
    text_[len + 1] = 0;
    return true;
  }
  void backspace() {
    int len = length();
    if (len > 0) text_[len - 1] = 0;
  }
  void submit() { submitted_ = true; }
  void cancel() { cancelled_ = true; }

 private:
  char label_[24];
  char text_[kMax];
  int wheel_;
  bool upper_;
  bool masked_;
  bool submitted_;
  bool cancelled_;

  // Full printable ASCII split over the two case modes (WiFi passwords need symbols:
  // !#$%&()*+ etc. were missing, so typical passwords could not be typed).
  const char* charset() const {
    return upper_ ? " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"
                  : " abcdefghijklmnopqrstuvwxyz0123456789!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
  }
  static void strCopyN(char* dst, size_t max, const char* src, size_t n) {
    if (max == 0) return;
    size_t k = 0;
    for (; k + 1 < max && k < n && src[k]; k++) dst[k] = src[k];
    dst[k] = 0;
  }
};

}  // namespace yt
