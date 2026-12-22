// M3U / PLS playlist parsing (portable, tested on the PC). Non-HLS only: an .m3u8 that holds
// media segments (HLS) is rejected — we only support "list of tracks" playlists.
#pragma once
#include <stddef.h>
#include <string.h>
#include "urltools.h"

namespace yt {

struct M3uItem {
  char name[64];  // from #EXTINF, else the URL's last path part
  char url[192];
};

class M3uParser {
 public:
  M3uParser() : items_(new M3uItem[32]), count_(0), hls_(false) { pendingName_[0] = 0; }
  ~M3uParser() { delete[] items_; }
  M3uParser(const M3uParser&) = delete;
  M3uParser& operator=(const M3uParser&) = delete;

  // Parses #EXTINF / plain-URL lines (also handles [playlist] PLS). Returns the number of items
  // stored (stops at `max`). Detects HLS (segment lists) and reports it via isHls().
  int parse(const char* text) {
    count_ = 0;
    hls_ = false;
    pendingName_[0] = 0;
    const char* p = text;
    char line[256];
    while (*p && count_ < 32) {
      size_t n = 0;
      while (*p && *p != '\n' && n + 1 < sizeof(line)) line[n++] = *p++;
      if (*p == '\n') p++;
      while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' ')) n--;
      line[n] = 0;
      if (n == 0) continue;
      if (strncmp(line, "#EXTINF", 7) == 0) {
        const char* comma = strchr(line, ',');
        if (comma) strCopyN(pendingName_, sizeof(pendingName_), comma + 1, strlen(comma + 1));
        continue;
      }
      if (line[0] == '#') {
        if (strncmp(line, "#EXT-X-", 7) == 0) hls_ = true;  // media playlist marker
        continue;
      }
      if (strncmp(line, "File", 4) == 0 && strchr(line, '=')) {
        // PLS: File1=http://...
        const char* eq = strchr(line, '=');
        addLine(eq + 1);
        continue;
      }
      if (strncmp(line, "Title", 5) == 0 && strchr(line, '=')) {
        const char* eq = strchr(line, '=');
        if (count_ > 0) {
          // PLS writes FileN= then TitleN= — the title names the item just added
          strCopyN(items_[count_ - 1].name, sizeof(items_[count_ - 1].name), eq + 1, strlen(eq + 1));
        } else {
          strCopyN(pendingName_, sizeof(pendingName_), eq + 1, strlen(eq + 1));
        }
        continue;
      }
      if (strncmp(line, "Length", 6) == 0 || strncmp(line, "[playlist]", 10) == 0) continue;
      addLine(line);
    }
    return count_;
  }

  int count() const { return count_; }
  bool isHls() const { return hls_; }
  const M3uItem& item(int i) const { return items_[i]; }

 private:
  M3uItem* items_;
  int count_;
  bool hls_;
  char pendingName_[64];

  void addLine(const char* url) {
    if (count_ >= 32) return;
    if (startsWithNoCase(url, "http://") == false && startsWithNoCase(url, "https://") == false) return;
    M3uItem& it = items_[count_];
    strCopyN(it.url, sizeof(it.url), url, strlen(url));
    if (pendingName_[0]) {
      strCopyN(it.name, sizeof(it.name), pendingName_, strlen(pendingName_));
      pendingName_[0] = 0;
    } else {
      const char* last = strrchr(it.url, '/');
      last = (last && last[1]) ? last + 1 : it.url;
      strCopyN(it.name, sizeof(it.name), last, strlen(last));
    }
    count_++;
  }
};

}  // namespace yt
