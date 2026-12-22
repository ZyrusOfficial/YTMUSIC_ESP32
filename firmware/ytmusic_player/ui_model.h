// What the 128 x 32 screen shows and how the 4 buttons move through it. Portable code (tested on
// a PC): it only reads the Catalog, mutates nothing, and renders into a Canvas. The firmware
// feeds it events and executes the Actions it emits. Verified behaviorally in the simulator by
// OCR-ing the pixels the screen chip receives (tests/sim).
//
//   LIST (browse)              NOW PLAYING                  TEXT EDIT
//   | Chiptune Mixes        |  > Green Hill Zone           | PASS for HomeWiFi
//   |>Chillhop          Y  |  Lo-Fi / 2:14                | secre|
//   | SomaFM Radio       S  |  [#####---------] 1:02/3:45 |  >a< b c   hold OK: done
//   3/7  OK:play             vol 80  ▲▲▲▲ [BT]            22 left   hold UP: Aa
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "canvas.h"
#include "catalog.h"
#include "icons.h"
#include "marquee.h"
#include "piped.h"
#include "textedit.h"

namespace yt {

enum BtnIdx : uint8_t { BTN_UP = 0, BTN_DOWN = 1, BTN_CONFIRM = 2, BTN_BACK = 3 };

enum Screen : uint8_t {
  SCR_SPLASH = 0,
  SCR_NOW,
  SCR_MENU,
  SCR_LIST,
  SCR_TEXTEDIT,
  SCR_RESOLVING,
  SCR_SELFTEST,
  SCR_PAIR,
  SCR_MESSAGE
};

enum ActionKind : uint8_t {
  ACT_NONE = 0,
  ACT_PLAY,          // a = folder, b = item (or track index when trackList set)
  ACT_STOP,
  ACT_PAUSE_TOGGLE,
  ACT_NEXT,
  ACT_PREV,
  ACT_VOLUME,        // a = new volume 0..100
  ACT_TOGGLE_ITEM,   // a = folder, b = item (library/stations side selected by listKind)
  ACT_BT_SCAN,
  ACT_BT_CONNECT,    // a = device index in scan list
  ACT_BT_FORGET,
  ACT_WIFI_SCAN,
  ACT_WIFI_CONNECT,  // text = "ssid\npass"
  ACT_RESOLVE,       // a = folder, b = item — fetch the YouTube collection's track list
  ACT_SAVE,
  ACT_RELOAD,        // reload config from flash / helper
  ACT_SELFTEST_RUN,
  ACT_SETTING,       // a = setting id, b = value
  ACT_OPEN_URL,      // text = url (m3u / helper probing)
  ACT_SYNC,          // pull config from the pairing web page
  ACT_NEW_CODE       // regenerate the pairing code
};

struct UiAction {
  uint8_t kind;
  int a;
  int b;
  int c;  // extra payload (e.g. track index for ACT_PLAY from the track list)
  char text[128];  // fits "<ssid up to 32>\n<password up to 63>" without truncation
};

enum ListKind : uint8_t {
  LK_NONE = 0,
  LK_LIB_FOLDERS,
  LK_LIB_ITEMS,
  LK_TRACKS,
  LK_STA_FOLDERS,
  LK_STA_ITEMS,
  LK_BT,
  LK_WIFI,
  LK_SETTINGS,
  LK_RESOLVERS
};

enum BtState : uint8_t { BT_OFF = 0, BT_DOWN, BT_SCANNING, BT_CONNECTING, BT_CONNECTED };

class UiModel {
 public:
  static const int kMsgCols = 21;

  UiModel() { reset(); }

  void reset() {
    screen_ = SCR_SPLASH;
    depth_ = 0;
    listKind_ = LK_NONE;
    cursor_ = 0;
    menuCursor_ = 0;
    tracks_ = nullptr;
    trackCount_ = 0;
    trackCursor_ = 0;
    playing_ = paused_ = false;
    nowTitle_[0] = nowSource_[0] = icy_[0] = 0;
    elapsedMs_ = durationMs_ = 0;
    volume_ = 80;
    wifiUp_ = false;
    wifiRssi_ = -127;
    wifiSsid_[0] = wifiIp_[0] = 0;
    btState_ = BT_DOWN;
    btName_[0] = 0;
    btCount_ = 0;
    btScanning_ = false;
    resolving_ = false;
    resolveName_[0] = 0;
    msg1_[0] = msg2_[0] = 0;
    msgUntil_ = 0;
    msgSticky_ = false;
    actHead_ = actTail_ = 0;
    editSetting_ = -1;
    editValue_ = 0;
    shuffle_ = false;
    repeat_ = REPEAT_OFF;
    resolverIdx_ = 0;
    for (int i = 0; i < kSelftestRows; i++) selftest_[i][0] = 0;
  }

  // ---- wiring ----------------------------------------------------------------
  void setCatalog(const Catalog* cat) { cat_ = cat; }
  void setTracks(const TrackInfo* tracks, int count) {
    tracks_ = tracks;
    trackCount_ = count;
    trackCursor_ = 0;
  }
  void setVolume(int v) { volume_ = v; }
  void setShuffle(bool s) { shuffle_ = s; }
  void setRepeat(uint8_t r) { repeat_ = r; }
  void setResolverIdx(int i) { resolverIdx_ = i; }
  void setLive(bool on) { live_ = on; }
  bool live() const { return live_; }

  void showSplash(const char* line) {
    screen_ = SCR_SPLASH;
    strCopy(msg1_, line, kMsgCols);
    msg2_[0] = 0;
  }
  void showMessage(const char* l1, const char* l2, bool sticky) {
    screen_ = SCR_MESSAGE;
    strCopy(msg1_, l1, kMsgCols);
    strCopy(msg2_, l2, kMsgCols);
    msgSticky_ = sticky;
  }
  // A short error flash; automatically returns to the previous screen.
  void flash(const char* l1, const char* l2, uint32_t nowMs) {
    strCopy(msg1_, l1, kMsgCols);
    strCopy(msg2_, l2, kMsgCols);
    msgUntil_ = nowMs + 2600;
  }

  void onWifi(bool up, const char* ssid, int rssi, const char* ip) {
    wifiUp_ = up;
    wifiRssi_ = rssi;
    strCopy(wifiSsid_, ssid ? ssid : "", sizeof(wifiSsid_) - 1);
    strCopy(wifiIp_, ip ? ip : "", sizeof(wifiIp_) - 1);
  }
  void onBt(uint8_t state, const char* name) {
    btState_ = state;
    strCopy(btName_, name ? name : "", sizeof(btName_) - 1);
  }
  void onBtScanResult(int idx, const char* name, const char* mac, int rssi) {
    if (idx < 0 || idx >= kMaxBt) return;
    strCopy(btDevices_[idx].name, name, sizeof(btDevices_[idx].name) - 1);
    strCopy(btDevices_[idx].mac, mac, sizeof(btDevices_[idx].mac) - 1);
    btDevices_[idx].rssi = rssi;
    if (idx >= btCount_) btCount_ = idx + 1;
  }
  void onBtScanDone() { btScanning_ = false; }

  void onWifiScanResult(int idx, const char* ssid, int rssi) {
#ifdef SIM_BUILD
    printf("[UI] onWifiScanResult(%d, %s, %d)\n", idx, ssid ? ssid : "(null)", rssi);
#endif
    if (idx < 0 || idx >= kMaxWifi || !ssid || !ssid[0]) return;
    strCopy(wifiAp_[idx], ssid, sizeof(wifiAp_[idx]) - 1);
    wifiApRssi_[idx] = rssi;
    if (idx >= wifiApCount_) wifiApCount_ = idx + 1;
  }
  void onWifiScanClear() {
#ifdef SIM_BUILD
    printf("[UI] onWifiScanClear\n");
#endif
    wifiApCount_ = 0;
  }
  int wifiApCount() const { return wifiApCount_; }

  void onResolveStart(const char* name) {
    resolving_ = true;
    strCopy(resolveName_, name, sizeof(resolveName_) - 1);
    if (screen_ == SCR_LIST || screen_ == SCR_RESOLVING) screen_ = SCR_RESOLVING;
  }
  void onResolveDone(int count, uint32_t nowMs) {
    resolving_ = false;
    if (count > 0) {
      openTracks();
    } else {
      flash("Empty collection", "no tracks found", nowMs);
    }
  }
  void onResolveError(const char* why, uint32_t nowMs) {
    resolving_ = false;
    flash("Resolve failed", why, nowMs);
  }

  void onPlayback(bool playing, bool paused, const char* title, const char* source,
                  uint32_t elapsedMs, uint32_t durationMs, const char* icy) {
    playing_ = playing;
    paused_ = paused;
    strCopy(nowTitle_, title ? title : "", sizeof(nowTitle_) - 1);
    strCopy(nowSource_, source ? source : "", sizeof(nowSource_) - 1);
    elapsedMs_ = elapsedMs;
    durationMs_ = durationMs;
    strCopy(icy_, icy ? icy : "", sizeof(icy_) - 1);
    if (playing && screen_ == SCR_SPLASH) screen_ = SCR_NOW;
  }

  void setSelftest(int row, const char* text) {
    if (row >= 0 && row < kSelftestRows) strCopy(selftest_[row], text, kMsgCols);
  }
  const char* selftestLine(int row) const {
    return (row >= 0 && row < kSelftestRows) ? selftest_[row] : "";
  }

  // Jump straight to the now-playing screen (e.g. when a track starts from auto-resume).
  void goNow() { screen_ = SCR_NOW; }
  void goMenu() {
    screen_ = SCR_MENU;
    depth_ = 0;
    listKind_ = LK_NONE;
  }

  // ---- input -----------------------------------------------------------------
  // Buttons: UP/DOWN move · CONFIRM select/play-pause · BACK back/stop ·
  // long UP/DOWN volume · long CONFIRM submit text/toggle item · long BACK stop & menu.
  void onBtn(int btn, bool hold, uint32_t now) {
    if (msgSticky_ && screen_ == SCR_MESSAGE) {
      if (btn == BTN_CONFIRM || btn == BTN_BACK) {
        msgSticky_ = false;
        screen_ = SCR_MENU;
      }
      return;
    }
    if (msgUntil_ != 0 && now < msgUntil_ && screen_ != SCR_MESSAGE) {
      // a flash is showing; any button dismisses it and acts normally
      msgUntil_ = 0;
    }
    switch (screen_) {
      case SCR_SPLASH:
        if (btn == BTN_CONFIRM) screen_ = SCR_MENU;
        break;
      case SCR_NOW:
        btnNow(btn, hold, now);
        break;
      case SCR_MENU:
        btnMenu(btn, hold, now);
        break;
      case SCR_LIST:
        btnList(btn, hold, now);
        break;
      case SCR_TEXTEDIT:
        btnText(btn, hold, now);
        break;
      case SCR_RESOLVING:
        if (btn == BTN_BACK) {
          resolving_ = false;
          popList();
        }
        break;
      case SCR_PAIR:
        if (btn == BTN_BACK) {
          screen_ = SCR_MENU;
        } else if (btn == BTN_CONFIRM) {
          pushAction(hold ? ACT_NEW_CODE : ACT_SYNC, 0, 0);
          flash(hold ? "New pairing code" : "Syncing...", "", now);
        }
        break;
      case SCR_SELFTEST:
        if (btn == BTN_BACK) {
          screen_ = SCR_MENU;
        } else if (btn == BTN_CONFIRM && !hold) {
          pushAction(ACT_SELFTEST_RUN, 0, 0);
        }
        break;
      case SCR_MESSAGE:
        if (btn == BTN_CONFIRM || btn == BTN_BACK) {
          msgSticky_ = false;
          screen_ = SCR_MENU;
        }
        break;
    }
  }

  // Runs each loop; `now` is millis(). Drives marquee + flash expiry.
  void tick(uint32_t now) {
    if (msgUntil_ != 0 && (int32_t)(now - msgUntil_) >= 0) msgUntil_ = 0;
    if (resolving_ && screen_ == SCR_LIST) screen_ = SCR_RESOLVING;
  }

  // The firmware pulls the actions the user triggered (oldest first). Returns ACT_NONE when idle.
  UiAction takeAction() {
    UiAction a;
    if (actHead_ == actTail_) {
      memset(&a, 0, sizeof(a));
      a.kind = ACT_NONE;
      return a;
    }
    a = actq_[actTail_];
    actTail_ = (actTail_ + 1) % kActq;
    return a;
  }

  // ---- accessors for tests / rendering --------------------------------------
  uint8_t screen() const { return screen_; }
  uint8_t listKind() const { return listKind_; }
  int cursor() const { return cursor_; }
  int trackCursor() const { return trackCursor_; }
  int trackCount() const { return trackCount_; }
  int menuCursor() const { return menuCursor_; }
  bool playing() const { return playing_; }
  const char* nowTitle() const { return nowTitle_; }

  // ---- rendering -------------------------------------------------------------
  void render(Canvas& c, uint32_t now) {
    c.clear();
    switch (screen_) {
      case SCR_SPLASH: renderSplash(c); break;
      case SCR_NOW: renderNow(c, now); break;
      case SCR_MENU: renderMenu(c); break;
      case SCR_LIST: renderList(c, now); break;
      case SCR_TEXTEDIT: renderText(c); break;
      case SCR_RESOLVING: renderResolving(c, now); break;
      case SCR_SELFTEST: renderSelftest(c); break;
      case SCR_PAIR: renderPair(c); break;
      case SCR_MESSAGE: renderMessage(c); break;
    }
    if (msgUntil_ != 0 && now < msgUntil_) renderMessage(c);
    drawStatusBar(c);
  }

  static const int kMaxBt = 12;
  static const int kMaxWifi = 10;
  static const int kSelftestRows = 6;


 private:
  const Catalog* cat_ = nullptr;
  uint8_t screen_;
  uint8_t listKind_;
  int cursor_;      // row in the current list
  int menuCursor_;
  int depth_;       // browse stack depth (folders -> items -> tracks)
  bool sideLib_ = true;
  int stackFolder_[2];
  int stackCursor_[2];

  const TrackInfo* tracks_;
  int trackCount_;
  int trackCursor_;

  bool playing_, paused_;
  char nowTitle_[64], nowSource_[32], icy_[64];
  uint32_t elapsedMs_, durationMs_;
  int volume_;
  bool shuffle_;
  uint8_t repeat_;
  int resolverIdx_;

  bool wifiUp_;
  int wifiRssi_;
  char wifiSsid_[33], wifiIp_[16];
  char wifiAp_[kMaxWifi][33];
  int wifiApRssi_[kMaxWifi];
  int wifiApCount_ = 0;

  uint8_t btState_;
  char btName_[32];
  BtDevice btDevices_[kMaxBt];
  int btCount_;
  bool btScanning_;

  bool resolving_;
  char resolveName_[48];
  bool live_ = false;

  char msg1_[kMsgCols + 1], msg2_[kMsgCols + 1];
  uint32_t msgUntil_;
  bool msgSticky_;

  TextEdit edit_;
  int editSetting_;  // -1 = none; 0 volume, 1 shuffle, 2 repeat
  int editValue_;

  char selftest_[kSelftestRows][kMsgCols + 1];

  static const int kActq = 6;
  UiAction actq_[kActq];
  int actHead_, actTail_;

  Marquee marquee_;

  // millis() equivalent that works on the host too (only used for flash defaults)

  static void strCopy(char* dst, const char* src, size_t max) {
    size_t k = 0;
    for (; k < max && src[k]; k++) dst[k] = src[k];
    dst[k] = 0;
  }

  void pushAction(uint8_t kind, int a, int b, const char* text = nullptr, int c = 0) {
    int next = (actHead_ + 1) % kActq;
    if (next == actTail_) return;  // full: drop
    UiAction& act = actq_[actHead_];
    memset(&act, 0, sizeof(act));
    act.kind = kind;
    act.a = a;
    act.b = b;
    act.c = c;
    if (text) strCopy(act.text, text, sizeof(act.text) - 1);
    actHead_ = next;
  }

  // ---- navigation helpers ----------------------------------------------------
  static const int kMenuCount = 7;
  static const char* menuName(int i) {
    static const char* names[kMenuCount] = {"LIBRARY", "STATIONS", "BLUETOOTH", "WIFI", "SETTINGS", "SELFTEST", "PAIR"};
    return names[i];
  }

  void openMenu(int idx) {
    switch (idx) {
      case 0:
        listKind_ = LK_LIB_FOLDERS;
        sideLib_ = true;
        cursor_ = 0;
        screen_ = SCR_LIST;
        depth_ = 0;
        break;
      case 1:
        listKind_ = LK_STA_FOLDERS;
        sideLib_ = false;
        cursor_ = 0;
        screen_ = SCR_LIST;
        depth_ = 0;
        break;
      case 2:
        listKind_ = LK_BT;
        cursor_ = 0;
        btCount_ = 0;
        screen_ = SCR_LIST;
        break;
      case 3:
        listKind_ = LK_WIFI;
        cursor_ = 0;
        screen_ = SCR_LIST;
        break;
      case 4:
        listKind_ = LK_SETTINGS;
        cursor_ = 0;
        editSetting_ = -1;
        screen_ = SCR_LIST;
        break;
      case 5:
        screen_ = SCR_SELFTEST;
        pushAction(ACT_SELFTEST_RUN, 0, 0);
        break;
      case 6:
        screen_ = SCR_PAIR;
        break;
    }
  }

  void popList() {
    if (depth_ >= 2) {
      depth_ = 1;
      listKind_ = sideLib_ ? LK_LIB_ITEMS : LK_STA_ITEMS;
      cursor_ = stackCursor_[1];
      return;
    }
    if (depth_ == 1) {
      depth_ = 0;
      listKind_ = sideLib_ ? LK_LIB_FOLDERS : LK_STA_FOLDERS;
      cursor_ = stackFolder_[1];
      return;
    }
    screen_ = SCR_MENU;
    listKind_ = LK_NONE;
  }

  void openTracks() {
    depth_ = 2;
    screen_ = SCR_LIST;
    listKind_ = LK_TRACKS;
    cursor_ = trackCursor_;
  }

  int listCount() const {
    if (!cat_) return 0;
    switch (listKind_) {
      case LK_LIB_FOLDERS: return cat_->libCount;
      case LK_STA_FOLDERS: return cat_->staCount;
      case LK_LIB_ITEMS: return itemCount(true, stackFolder_[1]);
      case LK_STA_ITEMS: return itemCount(false, stackFolder_[1]);
      case LK_TRACKS: return trackCount_;
      case LK_BT: return btCount_ + 2;  // + SCAN + FORGET rows
      case LK_WIFI: return wifiApCount_ + 1;  // scanned APs + SCAN row
      case LK_SETTINGS: return 7;
      case LK_RESOLVERS: return Catalog::kResolvers;
      default: return 0;
    }
  }
  int itemCount(bool lib, int folder) const {
    const Folder* f = lib ? &cat_->library[folder] : &cat_->stations[folder];
    return f->count;
  }

  // ---- button handlers -------------------------------------------------------
  void btnNow(int btn, bool hold, uint32_t now) {
    (void)now;
    if (hold && (btn == BTN_UP || btn == BTN_DOWN)) {
      int v = volume_ + (btn == BTN_UP ? 5 : -5);
      if (v < 0) v = 0;
      if (v > 100) v = 100;
      volume_ = v;
      pushAction(ACT_VOLUME, v, 0);
      return;
    }
    if (hold && btn == BTN_BACK) {
      pushAction(ACT_STOP, 0, 0);
      goMenu();
      return;
    }
    switch (btn) {
      case BTN_UP: pushAction(ACT_PREV, 0, 0); break;
      case BTN_DOWN: pushAction(ACT_NEXT, 0, 0); break;
      case BTN_CONFIRM: pushAction(ACT_PAUSE_TOGGLE, 0, 0); break;
      case BTN_BACK:
        if (playing_) {
          // short BACK: open the menu without stopping (music keeps going)
          goMenu();
        } else {
          goMenu();
        }
        break;
    }
  }

  void btnMenu(int btn, bool hold, uint32_t now) {
    (void)hold;
    (void)now;
    int n = kMenuCount;
    switch (btn) {
      case BTN_UP: menuCursor_ = (menuCursor_ + n - 1) % n; break;
      case BTN_DOWN: menuCursor_ = (menuCursor_ + 1) % n; break;
      case BTN_CONFIRM: openMenu(menuCursor_); break;
      case BTN_BACK: screen_ = SCR_NOW; break;
    }
  }

  void btnList(int btn, bool hold, uint32_t now) {
    int n = listCount();
    if (n <= 0) {
      if (btn == BTN_BACK) popList();
      return;
    }
    // inline setting editing (volume): UP/DOWN change the value, CONFIRM commits, BACK cancels
    if (editSetting_ == 0 && listKind_ == LK_SETTINGS) {
      switch (btn) {
        case BTN_UP: editValue_ = editValue_ < 100 ? editValue_ + 5 : 100; break;
        case BTN_DOWN: editValue_ = editValue_ > 0 ? editValue_ - 5 : 0; break;
        case BTN_CONFIRM:
          volume_ = editValue_;
          pushAction(ACT_SETTING, 0, editValue_);
          editSetting_ = -1;
          break;
        case BTN_BACK: editSetting_ = -1; break;
      }
      return;
    }
    if (hold && (btn == BTN_CONFIRM) &&
        (listKind_ == LK_LIB_ITEMS || listKind_ == LK_STA_ITEMS)) {
      // hold CONFIRM on an item: toggle enabled
      int folder = stackFolder_[1];
      pushAction(ACT_TOGGLE_ITEM, folder, cursor_);
      return;
    }
    switch (btn) {
      case BTN_UP: cursor_ = (cursor_ + n - 1) % n; break;
      case BTN_DOWN: cursor_ = (cursor_ + 1) % n; break;
      case BTN_CONFIRM: activate(now); break;
      case BTN_BACK: popList(); break;
    }
  }

  void activate(uint32_t now) {
    switch (listKind_) {
      case LK_LIB_FOLDERS:
      case LK_STA_FOLDERS: {
        sideLib_ = (listKind_ == LK_LIB_FOLDERS);
        stackFolder_[1] = cursor_;
        stackCursor_[1] = 0;
        depth_ = 1;
        listKind_ = sideLib_ ? LK_LIB_ITEMS : LK_STA_ITEMS;
        cursor_ = 0;
        break;
      }
      case LK_LIB_ITEMS: {
        // YouTube collection: resolve its tracks first
        stackCursor_[1] = cursor_;
        const Folder& f = cat_->library[stackFolder_[1]];
        if (cursor_ < f.count && f.items[cursor_].kind == KIND_YOUTUBE) {
          onResolveStart(f.items[cursor_].name);
          pushAction(ACT_RESOLVE, stackFolder_[1], cursor_);
        } else {
          pushAction(ACT_PLAY, stackFolder_[1], cursor_, nullptr, -1);
          screen_ = SCR_NOW;
        }
        break;
      }
      case LK_STA_ITEMS: {
        stackCursor_[1] = cursor_;
        pushAction(ACT_PLAY, stackFolder_[1], cursor_, nullptr, -1);
        screen_ = SCR_NOW;
        break;
      }
      case LK_TRACKS: {
        trackCursor_ = cursor_;
        pushAction(ACT_PLAY, stackFolder_[1], stackCursor_[1], nullptr, cursor_);
        screen_ = SCR_NOW;
        break;
      }
      case LK_BT: {
        if (cursor_ < btCount_) {
          pushAction(ACT_BT_CONNECT, cursor_, 0);
          flash("Connecting...", btDevices_[cursor_].name, now);
        } else if (cursor_ == btCount_) {
          btScanning_ = true;
          btCount_ = 0;
          pushAction(ACT_BT_SCAN, 0, 0);
        } else {
          pushAction(ACT_BT_FORGET, 0, 0);
          flash("Speaker forgotten", "", now);
        }
        break;
      }
      case LK_WIFI: {
        if (cursor_ < wifiApCount_) {
#ifdef SIM_BUILD
          printf("[UI] WIFI AP row activated: %s\n", wifiAp_[cursor_]);
#endif
          strCopy(wifiSsidScanned_, wifiAp_[cursor_], sizeof(wifiSsidScanned_) - 1);
          edit_.begin("WIFI password", "", true);
          screen_ = SCR_TEXTEDIT;
        } else {
#ifdef SIM_BUILD
          printf("[UI] WIFI scan row activated (cursor=%d aps=%d)\n", cursor_, wifiApCount_);
#endif
          pushAction(ACT_WIFI_SCAN, 0, 0);
          flash("Scanning WiFi...", "", now);
        }
        break;
      }
      case LK_SETTINGS: activateSetting(); break;
      case LK_RESOLVERS: {
        pushAction(ACT_SETTING, 10 + cursor_, 0);  // 10+i = use resolver i
        resolverIdx_ = cursor_;
        flash("Resolver active", cat_->resolvers[cursor_], now);
        break;
      }
      default: break;
    }
  }

  void activateSetting() {
    switch (cursor_) {
      case 0: editSetting_ = 0; editValue_ = volume_; break;  // volume edit mode
      case 1: shuffle_ = !shuffle_; pushAction(ACT_SETTING, 1, shuffle_ ? 1 : 0); break;
      case 2: repeat_ = (repeat_ + 1) % 3; pushAction(ACT_SETTING, 2, repeat_); break;
      case 3: listKind_ = LK_RESOLVERS; cursor_ = resolverIdx_; break;
      case 4: pushAction(ACT_SETTING, 3, 0); break;  // sleep timer cycle
      case 5: pushAction(ACT_SAVE, 0, 0); break;
      case 6: pushAction(ACT_SETTING, 4, 0); break;  // factory reset request
    }
  }

  void btnText(int btn, bool hold, uint32_t now) {
    if (btn == BTN_CONFIRM && hold) {
      edit_.submit();
      finishEdit(now);
      return;
    }
    if (btn == BTN_BACK && hold) {
      screen_ = SCR_LIST;  // cancel
      return;
    }
    switch (btn) {
      case BTN_UP:
        if (hold) edit_.toggleCase();
        else edit_.up();
        break;
      case BTN_DOWN: edit_.down(); break;
      case BTN_CONFIRM:
        edit_.append();
        break;
      case BTN_BACK: edit_.backspace(); break;
    }
  }

  void finishEdit(uint32_t now) {
    if (listKind_ == LK_WIFI) {
      char combo[100];
      snprintf(combo, sizeof(combo), "%s\n%s", wifiSsidScanned_[0] ? wifiSsidScanned_ : "HomeWiFi", edit_.text());
      pushAction(ACT_WIFI_CONNECT, 0, 0, combo);
      screen_ = SCR_MENU;
      flash("Connecting WiFi...", "", now);
    } else {
      screen_ = SCR_LIST;
    }
  }

  // The SSID the user picked from the scan list (set by the firmware via setScannedSsid()).
 public:
  void setScannedSsid(const char* ssid) { strCopy(wifiSsidScanned_, ssid, sizeof(wifiSsidScanned_) - 1); }

 private:
  char wifiSsidScanned_[33] = {0};

  // ---- rendering helpers -----------------------------------------------------
  void renderSplash(Canvas& c) {
    c.textAt(0, 0, "YTMUSIC ESP32", 1);
    c.textAt(0, 8, msg1_, 1);
    c.textAt(0, 16, msg2_, 1);
    c.textAt(0, 24, "BT speaker player", 1);
  }

  void renderNow(Canvas& c, uint32_t now) {
    marquee_.setTitle(nowTitle_, now);
    int w = Canvas::textWidth(nowTitle_);
    int off = marquee_.offset(now, w, Canvas::kWidth);
    c.text(off, 0, nowTitle_);
    // source + time
    char line[64];
    if (durationMs_ > 0) {
      snprintf(line, sizeof(line), "%.16s %d:%02d/%d:%02d", nowSource_,
               (int)(elapsedMs_ / 60000), (int)((elapsedMs_ / 1000) % 60),
               (int)(durationMs_ / 60000), (int)((durationMs_ / 1000) % 60));
    } else if (live_) {
      snprintf(line, sizeof(line), "%.12s LIVE", nowSource_);
    } else {
      snprintf(line, sizeof(line), "%.12s %s", nowSource_, playing_ ? (paused_ ? "PAUSED" : "LIVE") : "STOPPED");
    }
    c.text(0, 1, line);
    // progress bar or icy text
    if (durationMs_ > 0) {
      int filled = (int)((uint64_t)elapsedMs_ * 48 / durationMs_);
      if (filled > 48) filled = 48;
      c.rect(0, 18, 50, 6);
      c.fillRect(1, 19, filled, 4, true);
      char right[24];
      snprintf(right, sizeof(right), "vol %d", volume_);
      c.text(54, 2, right);
    } else {
      char icy[32];
      strCopy(icy, icy_[0] ? icy_ : nowTitle_, kMsgCols);
      c.text(0, 2, icy);
    }
  }

  void renderMenu(Canvas& c) {
    int n = kMenuCount;
    for (int row = -1; row <= 1; row++) {
      int idx = (menuCursor_ + row + n) % n;
      int page = row + 1;
      char line[32];
      snprintf(line, sizeof(line), "%c%s", row == 0 ? '>' : ' ', menuName(idx));
      if (row == 0) {
        c.fillRect(0, page * 8, Canvas::kWidth, 8, true);
        c.textEx(0, page * 8, line, 1, true, 0, Canvas::kWidth);
      } else {
        c.text(0, page, line);
      }
    }
    char st[32];
    snprintf(st, sizeof(st), "%d/%d  OK: open", menuCursor_ + 1, n);
    c.text(0, 3, st);
  }

  void renderList(Canvas& c, uint32_t now) {
    const char* title = "LIST";
    const char* hint = "OK: open";
    switch (listKind_) {
      case LK_LIB_FOLDERS: title = "LIBRARY"; hint = "OK: open"; break;
      case LK_LIB_ITEMS: title = cat_ && stackFolder_[1] < cat_->libCount ? cat_->library[stackFolder_[1]].name : "LIBRARY"; hint = "OK:play hold:on"; break;
      case LK_TRACKS: title = resolveName_; hint = "OK: play"; break;
      case LK_STA_FOLDERS: title = "STATIONS"; hint = "OK: open"; break;
      case LK_STA_ITEMS: title = cat_ && stackFolder_[1] < cat_->staCount ? cat_->stations[stackFolder_[1]].name : "STATIONS"; hint = "OK:play hold:on"; break;
      case LK_BT: title = "BLUETOOTH"; hint = "OK: connect"; break;
      case LK_WIFI: title = "WIFI"; hint = "OK: join"; break;
      case LK_SETTINGS: title = "SETTINGS"; hint = "OK: change"; break;
      case LK_RESOLVERS: title = "RESOLVER"; hint = "OK: use"; break;
      default: break;
    }

    int n = listCount();
    for (int row = -1; row <= 1; row++) {
      int idx = cursor_ + row;
      if (n > 0) idx = (idx + n * 2) % n;
      if (n <= 0 || idx < 0 || idx >= n) continue;
      int page = row + 1;  // rows live on pages 0..2; page 3 is the status line
      char line[64];
      rowLabel(idx, row == 0, line, sizeof(line));
      if (row == 0) {
        c.fillRect(0, page * 8, Canvas::kWidth, 8, true);
        c.textEx(0, page * 8, line, 1, true, 0, Canvas::kWidth);
      } else {
        c.text(0, page, line);
      }
    }
    // status line: short title + position + hint
    char st[48];
    if (n > 0) {
      snprintf(st, sizeof(st), "%.8s %d/%d %.9s", title, cursor_ + 1, n, hint);
    } else {
      snprintf(st, sizeof(st), "%.12s (empty)", title);
    }
    c.text(0, 3, st);
    (void)now;
  }

  void rowLabel(int idx, bool selected, char* out, size_t max) {
    char mark = selected ? '>' : ' ';
    switch (listKind_) {
      case LK_LIB_FOLDERS:
      case LK_STA_FOLDERS: {
        const Folder* f = (listKind_ == LK_LIB_FOLDERS) ? &cat_->library[idx] : &cat_->stations[idx];
        snprintf(out, max, "%c[%c] %s", mark, listKind_ == LK_LIB_FOLDERS ? 'L' : 'S', f->name);
        break;
      }
      case LK_LIB_ITEMS:
      case LK_STA_ITEMS: {
        const Folder* f = (listKind_ == LK_LIB_ITEMS) ? &cat_->library[stackFolder_[1]] : &cat_->stations[stackFolder_[1]];
        const Entry& e = f->items[idx];
        char kind = e.kind == KIND_YOUTUBE ? 'Y' : e.kind == KIND_HELPER ? 'H' : e.kind == KIND_M3U ? 'M' : 'S';
        snprintf(out, max, "%c%c%c %s", mark, e.enabled ? '+' : '-', kind, e.name);
        break;
      }
      case LK_TRACKS: {
        const TrackInfo& t = tracks_[idx];
        snprintf(out, max, "%c%s", mark, t.title[0] ? t.title : t.videoId);
        break;
      }
      case LK_BT: {
        if (idx < btCount_) {
          snprintf(out, max, "%c%s %d", mark, btDevices_[idx].name, btDevices_[idx].rssi);
        } else if (idx == btCount_) {
          snprintf(out, max, "%cSCAN for speakers", mark);
        } else {
          snprintf(out, max, "%cForget speaker", mark);
        }
        break;
      }
      case LK_WIFI: {
        if (idx < wifiApCount_) {
          snprintf(out, max, "%c%s %d", mark, wifiAp_[idx], wifiApRssi_[idx]);
        } else {
          snprintf(out, max, "%cScan networks", mark);
        }
        break;
      }
      case LK_SETTINGS: {
        static const char* names[7] = {"Volume", "Shuffle", "Repeat", "Resolver", "Sleep timer", "Save config", "Factory reset"};
        const char* val = "";
        char buf[16];
        switch (idx) {
          case 0: snprintf(buf, sizeof(buf), "%d", volume_); val = buf; break;
          case 1: val = shuffle_ ? "on" : "off"; break;
          case 2: val = repeat_ == REPEAT_ALL ? "all" : repeat_ == REPEAT_ONE ? "one" : "off"; break;
          case 3: val = resolverIdx_ == 0 ? "1" : "2"; break;
          default: val = ""; break;
        }
        snprintf(out, max, "%c%s %s", mark, names[idx], val);
        break;
      }
      case LK_RESOLVERS: {
        snprintf(out, max, "%c%d %s", mark, idx + 1, cat_->resolvers[idx]);
        break;
      }
      default:
        snprintf(out, max, "%c?", mark);
        break;
    }
    (void)selected;
  }

  void renderText(Canvas& c) {
    c.text(0, 0, edit_.label());
    // entered text (masked if needed)
    char shown[32];
    if (edit_.masked()) {
      int len = edit_.length();
      if (len > kMsgCols - 1) len = kMsgCols - 1;
      for (int i = 0; i < len; i++) shown[i] = '*';
      shown[len] = 0;
    } else {
      strCopy(shown, edit_.text(), kMsgCols);
    }
    c.text(0, 1, shown);
    // the wheel: index 2 is the current character
    char wheel[6];
    int wn = edit_.wheelWindow(wheel, 5);
    char line[48];
    int p = 0;
    for (int i = 0; i < wn; i++) {
      p += snprintf(line + p, sizeof(line) - (size_t)p, "%c%c%c", i == 2 ? '[' : ' ', wheel[i], i == 2 ? ']' : ' ');
    }
    c.text(0, 2, line);
    char hint[32];
    snprintf(hint, sizeof(hint), "hold OK:done UP:%c", edit_.upper() ? 'a' : 'A');
    c.text(0, 3, hint);
  }

  void renderResolving(Canvas& c, uint32_t now) {
    char dots[4] = {' ', ' ', ' ', 0};
    int phase = (int)((now / 300) % 4);
    for (int i = 0; i < phase && i < 3; i++) dots[i] = '.';
    c.textAt(0, 0, "Loading", 1);
    c.text(7 * 6, 0, dots);
    char line[48];
    snprintf(line, sizeof(line), "%.20s", resolveName_);
    c.text(0, 1, line);
    c.text(0, 2, "fetching tracks");
  }

  void renderPair(Canvas& c) {
    const Catalog* k = cat_;
    char line[32];
    snprintf(line, sizeof(line), "PAIR: %.8s", k && k->cloudCode[0] ? k->cloudCode : "------");
    c.text(0, 0, line);
    snprintf(line, sizeof(line), "%.21s", k ? k->cloudHost : "");
    c.text(0, 1, line);
    c.text(0, 2, "OK: sync config");
    c.text(0, 3, "hold OK: new code");
  }

  void renderSelftest(Canvas& c) {
    c.text(0, 0, "SELFTEST");
    for (int i = 0; i < 3 && i < kSelftestRows; i++) {
      c.text(0, 1 + i, selftest_[i]);
    }
  }

  void renderMessage(Canvas& c) {
    // message: inverted title bar + text + hint (no pixel border: it would corrupt OCR in tests)
    c.fillRect(0, 0, Canvas::kWidth, 8, true);
    c.textEx(0, 0, msg1_, 1, true, 0, Canvas::kWidth);
    c.text(0, 1, msg2_);
    c.text(0, 2, msgSticky_ ? "OK/BACK: close" : "OK: close");
  }

  void drawStatusBar(Canvas& c) {
    // The NOW screen owns page 3 (play state + indicators). Other screens use page 3 for
    // their own status text, so nothing is drawn here for them.
    if (screen_ != SCR_NOW) return;
    char left[kMsgCols + 1];
    snprintf(left, sizeof(left), "%s", playing_ ? (paused_ ? "||" : ">") : "-");
    c.text(0, 3, left);
    drawIndicators(c);
  }

  void drawIndicators(Canvas& c) {
    // wifi bars at x=100..112, BT marker at x=118
    int bars = wifiBars();
    for (int i = 0; i < 4; i++) {
      int h = 2 + i * 2;
      bool on = i < bars;
      c.fillRect(100 + i * 3, 24 + (8 - h), 2, h, on);
    }
    if (btState_ == BT_CONNECTED) {
      c.text(114, 3, "BT");
    } else if (btState_ == BT_CONNECTING) {
      c.text(114, 3, "bt");
    }
  }
  int wifiBars() const {
    if (!wifiUp_) return 0;
    if (wifiRssi_ > -55) return 4;
    if (wifiRssi_ > -67) return 3;
    if (wifiRssi_ > -75) return 2;
    return 1;
  }
};

}  // namespace yt
