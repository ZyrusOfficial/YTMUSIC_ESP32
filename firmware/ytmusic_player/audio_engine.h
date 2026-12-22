// The playback pipeline:
//   HTTP(S) stream -> sniff (MP3 / AAC-ADTS / M4A) -> [MP4 demux -> ADTS] -> Helix decode
//   -> 44.1 kHz stereo resample -> frame-aligned PCM FIFO -> A2DP source callback (BT task).
//
// Decode runs on the loop task (pump() from loop()); the BT task only reads the FIFO. The FIFO
// is frame-aligned and pads underruns with silence (the proven webradio design — a byte FIFO that
// hands out a partial frame shifts every later sample and turns audio into noise).
//
// Uses ESP8266Audio (streams + Helix MP3/AAC decoders). The MP4 container is ours (mp4_demux.h)
// since YouTube/Piped audio arrives as `audio/mp4`.
#pragma once
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>
#include "AudioFileSource.h"
#include "AudioFileSourceBuffer.h"
#include "AudioFileSourceICYStream.h"
#include "AudioGeneratorAAC.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutput.h"
#include "config.h"
#include "mp4_demux.h"
#include "hls.h"
#include "ts_demux.h"
#include "http_fetch.h"  // LiveFeed downloads playlists/segments

namespace yt {

// ---- PCM FIFO between decoder (loop task) and A2DP (BT task) ----------------------------
class PcmFifo {
 public:
  // Frames of 4 bytes (stereo 16-bit). PSRAM boards get a big one.
  bool begin(bool psram) {
    capacity_ = psram ? (1u << 16) : (1u << 12);  // 262 KB / 16 KB
    frames_ = (uint32_t*)(psram ? heap_caps_malloc(capacity_ * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                : malloc(capacity_ * 4));
    head_ = tail_ = 0;
    carryLen_ = 0;
    return frames_ != nullptr;
  }

  size_t write(const uint8_t* data, size_t len) {
    if (!frames_) return 0;
    size_t taken = 0;
    if (carryLen_ > 0) {  // complete the held partial frame first
      while (carryLen_ < 4 && taken < len) carry_[carryLen_++] = data[taken++];
      if (carryLen_ < 4) return taken;
      uint32_t f;
      memcpy(&f, carry_, 4);
      put(&f, 1);
      carryLen_ = 0;
    }
    size_t whole = (len - taken) / 4;
    size_t free = freeFrames();
    if (whole > free) whole = free;
    put(data + taken, whole);
    taken += whole * 4;
    if (taken < len && len - taken < 4 && freeFrames() > 0) {
      while (taken < len) carry_[carryLen_++] = data[taken++];
    }
    return taken;
  }

  size_t read(uint8_t* out, size_t len) {
    if (!frames_) return 0;
    uint32_t t = tail_;
    uint32_t h = head_;  // single writer; relaxed read is fine here
    uint32_t n = h - t;
    if (n > len / 4) n = (uint32_t)(len / 4);
    uint32_t at = t & (capacity_ - 1);
    uint32_t first = n;
    if (first > capacity_ - at) first = capacity_ - at;
    memcpy(out, frames_ + at, first * 4);
    memcpy(out + first * 4, frames_, (n - first) * 4);
    tail_ = t + n;
    return n * 4;
  }

  void flush() {
    carryLen_ = 0;
    tail_ = head_;
  }
  size_t freeFrames() const { return capacity_ - (head_ - tail_); }

 private:
  uint32_t* frames_ = nullptr;
  uint32_t capacity_ = 0;
  volatile uint32_t head_ = 0;  // frames written
  volatile uint32_t tail_ = 0;  // frames read
  uint8_t carry_[4];
  size_t carryLen_ = 0;

  void put(const void* src, uint32_t n) {
    uint32_t h = head_;
    uint32_t at = h & (capacity_ - 1);
    uint32_t first = n;
    if (first > capacity_ - at) first = capacity_ - at;
    memcpy(frames_ + at, src, first * 4);
    memcpy(frames_, (const uint8_t*)src + first * 4, (n - first) * 4);
    head_ = h + n;
  }
};

// ---- decoded PCM sink: resample any rate/channel layout to 44.1 kHz stereo, apply gain ----
class SpeakerOutput : public AudioOutput {
 public:
  void attach(PcmFifo* fifo) { fifo_ = fifo; }
  void setOnPcm(void (*f)()) { onPcm_ = f; }
  void setGainQ12(int32_t q12) { gainQ12_ = q12; }
  void onUnderrun() { underruns_++; }
  uint32_t underruns() const { return underruns_; }
  void resetStats() { underruns_ = 0; }

  bool SetRate(int hz) override {
    if (hz > 0) srcRate_ = hz;
    resetConverter();
    return true;
  }
  bool SetChannels(int chan) override {
    if (chan > 0) srcChannels_ = chan;
    resetConverter();
    return true;
  }

  bool ConsumeSample(int16_t sample[2]) override {
    if (srcRate_ == 44100 && srcChannels_ == 2) {
      int16_t out[2];
      out[0] = scale(sample[0]);
      out[1] = scale(sample[1]);
      return push((const uint8_t*)out, 4) == 4;
    }
    // resample path: feed one input frame through the interpolator
    prevL_ = curL_;
    prevR_ = curR_;
    curL_ = sample[0];
    curR_ = srcChannels_ > 1 ? sample[1] : sample[0];
    const uint32_t step = ((uint32_t)srcRate_ << 16) / 44100u;
    for (; phase_ < 0x10000u; phase_ += step) {
      int32_t t = (int32_t)(phase_ >> 1);
      int16_t frame[2];
      frame[0] = scale((int16_t)(prevL_ + ((curL_ - prevL_) * t >> 15)));
      frame[1] = scale((int16_t)(prevR_ + ((curR_ - prevR_) * t >> 15)));
      if (push((const uint8_t*)frame, 4) != 4) return false;
    }
    phase_ -= 0x10000u;
    return true;
  }

 private:
  PcmFifo* fifo_ = nullptr;
  void (*onPcm_)() = nullptr;
  int srcRate_ = 44100;
  int srcChannels_ = 2;
  int32_t gainQ12_ = 4096;
  int32_t prevL_ = 0, prevR_ = 0, curL_ = 0, curR_ = 0;
  uint32_t phase_ = 0;
  uint32_t underruns_ = 0;

  int16_t scale(int16_t s) {
    if (gainQ12_ == 4096) return s;
    int32_t v = ((int32_t)s * gainQ12_) >> 12;
    if (v > 32767) v = 32767;
    if (v < -32767) v = -32767;
    return (int16_t)v;
  }
  void resetConverter() {
    prevL_ = prevR_ = curL_ = curR_ = 0;
    phase_ = 0;
  }
  size_t push(const uint8_t* data, size_t len) {
    if (onPcm_) onPcm_();
    if (!fifo_) return len;
    return fifo_->write(data, len);
  }
};

// ---- M4A -> ADTS source (uses our demuxer) -----------------------------------------------
class Mp4AdtsSource : public AudioFileSource {
 public:
  explicit Mp4AdtsSource(AudioFileSource* raw) : raw_(raw) {}
  uint32_t read(void* data, uint32_t len) override {
    uint8_t* out = (uint8_t*)data;
    uint32_t done = 0;
    while (done < len) {
      if (frameLen_ == 0 || framePos_ >= frameLen_) {
        int n = demux_.nextFrame(frame_, sizeof(frame_));
        if (n <= 0) {
          eof_ = true;
          break;
        }
        frameLen_ = (uint32_t)n;
        framePos_ = 0;
      }
      uint32_t chunk = frameLen_ - framePos_;
      if (chunk > len - done) chunk = len - done;
      memcpy(out + done, frame_ + framePos_, chunk);
      done += chunk;
      framePos_ += chunk;
    }
    return done;
  }
  bool open(const char* url) override {
    (void)url;
    return started_;
  }
  bool begin() {  // parse the init segment from the raw source
    adapter_.s = raw_;
    started_ = demux_.begin(&adapter_);
    return started_;
  }
  int sampleRate() const { return demux_.sampleRate(); }
  int channels() const { return demux_.channels(); }
  bool eof() const { return eof_; }

 private:
  struct RawAdapter : Mp4Demux::Source {
    AudioFileSource* s = nullptr;
    int read(uint8_t* buf, int max) override {
      if (!s) return 0;
      return (int)s->read(buf, (uint32_t)max);  // 0 = EOF
    }
  };
  AudioFileSource* raw_;
  RawAdapter adapter_;
  Mp4Demux demux_;
  uint8_t frame_[4096];
  uint32_t frameLen_ = 0, framePos_ = 0;
  bool started_ = false;
  bool eof_ = false;
};

// ---- head-replay source (sniffing consumed the first bytes) -------------------------------
class ReplaySource : public AudioFileSource {
 public:
  ReplaySource(AudioFileSource* raw, const uint8_t* head, uint32_t headLen) : raw_(raw) {
    headLen_ = headLen > sizeof(head_) ? sizeof(head_) : headLen;
    memcpy(head_, head, headLen_);
  }
  uint32_t read(void* data, uint32_t len) override {
    uint8_t* out = (uint8_t*)data;
    uint32_t done = 0;
    while (done < len && headPos_ < headLen_) {
      out[done++] = head_[headPos_++];
    }
    if (done < len) done += raw_->read(out + done, len - done);
    return done;
  }
  bool open(const char* url) override {
    (void)url;
    return true;
  }

 private:
  AudioFileSource* raw_;
  uint8_t head_[64];
  uint32_t headLen_ = 0, headPos_ = 0;
};

// ---- live (HLS) feed -----------------------------------------------------------------------
// Downloads a live media playlist window and turns its segments into one ADTS byte stream:
//   CMAF (.cmfa + EXT-X-MAP init): bytes are fed to Mp4Demux as one continuous fMP4 stream
//   TS  (.ts): TsDemux extracts ADTS frames from each segment
// read() blocks briefly on segment downloads (same as the HTTP sources) and returns 0 only
// when the stream really ended (ENDLIST) or failed.
// HTTP(S) stream opener with ICY metadata support.
//
// Replaces AudioFileSourceICYStream, which owns a plain (non-TLS) NetworkClient and can
// therefore NEVER open https:// URLs - Piped audio URLs and most modern radio streams are
// TLS, so playback failed with "Cannot play". This one speaks both schemes, follows
// redirects (googlevideo and radio CDNs 302 often), requests Icy-MetaData:1 and delivers
// StreamTitle through the standard AudioFileSource metadata callback.
class WebStreamSource : public AudioFileSource {
 public:
  ~WebStreamSource() override { close(); }

  bool open(const char* url) override {
    close();
    snprintf(urlBuf_, sizeof(urlBuf_), "%s", url ? url : "");
    for (int hop = 0; hop < 4; hop++) {
      UrlParts u;
      if (!urlParse(urlBuf_, u)) return false;
      WiFiClient* c;
      if (u.https()) {
        WiFiClientSecure* sec = new WiFiClientSecure();
        if (TLS_INSECURE) sec->setInsecure();
        c = sec;
      } else {
        c = new WiFiClient();
      }
      c->setTimeout(8000);
      if (!c->connect(u.host, urlDefaultPort(u))) {
        delete c;
        return false;
      }
      c_ = c;
      snprintf(pathBuf_, sizeof(pathBuf_), "%s%s%s", u.path, u.query[0] ? "?" : "", u.query);
      c_->printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: YTMUSIC-ESP32\r\n"
                 "Icy-MetaData: 1\r\nConnection: close\r\n\r\n", pathBuf_, u.host);
      // status line + headers
      char line[192];
      int status = 0;
      if (!readLine(line, sizeof(line)) || strncmp(line, "HTTP/", 5) != 0) {
        close();
        return false;
      }
      const char* sp = strchr(line, ' ');
      status = sp ? atoi(sp + 1) : 0;
      locBuf_[0] = 0;
      int metaint = 0;
      for (;;) {
        if (!readLine(line, sizeof(line))) {
          close();
          return false;
        }
        if (!line[0]) break;
        if (strncasecmp(line, "icy-metaint:", 12) == 0) metaint = atoi(line + 12);
        else if (strncasecmp(line, "Location:", 9) == 0) snprintf(locBuf_, sizeof(locBuf_), "%s", line + 9);
      }
      if (status >= 300 && status < 400 && locBuf_[0]) {
        c_->stop();
        delete c_;
        c_ = nullptr;
        // absolute or relative redirect (built into pathBuf_, then copied up - never
        // snprintf a buffer from itself)
        if (strncmp(locBuf_, "http", 4) == 0) {
          snprintf(pathBuf_, sizeof(pathBuf_), "%s", locBuf_);
        } else {
          snprintf(pathBuf_, sizeof(pathBuf_), "%s://%s:%d%s", u.https() ? "https" : "http",
                   u.host, (int)urlDefaultPort(u), locBuf_);
        }
        snprintf(urlBuf_, sizeof(urlBuf_), "%s", pathBuf_);
        continue;
      }
      if (status != 200) {
        close();
        return false;
      }
      metaInt_ = metaint;
      metaLeft_ = metaint;
      open_ = true;
      return true;
    }
    return false;
  }

  // blocking read like the lib's ICYStream: returns >0 bytes, or 0 on a dead stream
  uint32_t read(void* data, uint32_t len) override {
    uint32_t start = millis();
    for (;;) {
      uint32_t n = pump(data, len);
      if (n > 0 || !open_) return n;
      if (millis() - start > 10000) {
        open_ = false;
        return 0;
      }
      delay(2);
    }
  }
  uint32_t readNonBlock(void* data, uint32_t len) override { return pump(data, len); }

  bool seek(int32_t, int) override { return false; }
  bool close() override {
    open_ = false;
    if (c_) {
      c_->stop();
      delete c_;
      c_ = nullptr;
    }
    return true;
  }
  bool isOpen() override { return open_; }
  uint32_t getSize() override { return 0; }
  uint32_t getPos() override { return pos_; }

  // captured directly so metadata works regardless of the AudioStatus internals
  bool RegisterMetadataCB(AudioStatus::metadataCBFn fn, void* data) override {
    mdFn_ = fn;
    mdData_ = data;
    return true;
  }

 private:
  char urlBuf_[384] = {0};   // redirect-following current URL
  char pathBuf_[384] = {0};  // request path / rebuilt redirect target
  char locBuf_[256] = {0};   // Location header
  WiFiClient* c_ = nullptr;
  bool open_ = false;
  uint32_t pos_ = 0;
  int metaInt_ = 0;    // bytes of stream between ICY metadata blocks (0 = none)
  int metaLeft_ = 0;   // stream bytes still to read before the next metadata block
  AudioStatus::metadataCBFn mdFn_ = nullptr;
  void* mdData_ = nullptr;

  bool readLine(char* out, size_t max) {
    size_t n = 0;
    uint32_t start = millis();
    for (;;) {
      int ch = c_->read();
      if (ch < 0) {
        if (!c_->connected() || millis() - start > 8000) return false;
        delay(1);
        continue;
      }
      if (ch == '\n') break;
      if (ch != '\r' && n + 1 < max) out[n++] = (char)ch;
    }
    out[n] = 0;
    return true;
  }

  uint32_t pump(void* data, uint32_t len) {
    if (!c_ || !open_) return 0;
    uint8_t* dst = (uint8_t*)data;
    // ICY metadata block in the way? drain and parse it first
    if (metaInt_ && metaLeft_ == 0) {
      int mlen = c_->read();
      if (mlen < 0) return 0;
      int total = mlen * 16;
      char meta[320];
      int kept = 0;
      for (int i = 0; i < total; i++) {
        int ch = c_->read();
        if (ch < 0) break;
        if (kept + 1 < (int)sizeof(meta)) meta[kept++] = (char)ch;
      }
      meta[kept] = 0;
      fireTitle(meta);
      metaLeft_ = metaInt_;
      if (total == 0) metaLeft_ = metaInt_;  // no metadata this round
    }
    uint32_t want = len;
    if (metaInt_ && want > (uint32_t)metaLeft_) want = (uint32_t)metaLeft_;
    int n = c_->read(dst, want);
    if (n <= 0) {
      if (!c_->connected()) open_ = false;
      return 0;
    }
    if (metaInt_) metaLeft_ -= n;
    pos_ += (uint32_t)n;
    return (uint32_t)n;
  }

  void fireTitle(const char* meta) {
    if (!mdFn_) return;
    const char* p = strstr(meta, "StreamTitle='");
    if (!p) return;
    p += 13;
    const char* e = strchr(p, '\'');
    char title[96];
    size_t n = e ? (size_t)(e - p) : strlen(p);
    if (n > sizeof(title) - 1) n = sizeof(title) - 1;
    memcpy(title, p, n);
    title[n] = 0;
    mdFn_(mdData_, "StreamTitle", false, title);
  }
};

class LiveFeed : public AudioFileSource {
 public:
  struct SegSource : Mp4Demux::Source {
    LiveFeed* f = nullptr;
    explicit SegSource(LiveFeed* owner) : f(owner) {}
    int read(uint8_t* buf, int max) override { return f->streamRead(buf, max); }
  };

  ~LiveFeed() { cleanup(); }

  bool begin(const char* hlsUrl) {
    cleanup();
    snprintf(url_, sizeof(url_), "%s", hlsUrl);
    bufSize_ = psramFound() ? 262144 : 49152;
    segBuf_ = (uint8_t*)malloc(bufSize_);
    if (!segBuf_) return false;

    // first fetch: master or media playlist?
    char variant[384];
    long n = HttpFetcher::get(url_, (char*)segBuf_, bufSize_, 15000);
    if (n <= 0) return false;
    if (hlsLooksLikeMaster((const char*)segBuf_, (size_t)n)) {
      if (!HlsMaster::pickVariant((const char*)segBuf_, (size_t)n, url_, variant, sizeof(variant)))
        return false;
      n = HttpFetcher::get(variant, (char*)segBuf_, bufSize_, 15000);
      if (n <= 0) return false;
      snprintf(playlistUrl_, sizeof(playlistUrl_), "%s", variant);
    } else {
      snprintf(playlistUrl_, sizeof(playlistUrl_), "%s", url_);
    }
    if (!HlsMedia::parse((const char*)segBuf_, (size_t)n, playlistUrl_, media_)) return false;

    isCmaf_ = media_.initUrl[0] != 0;
    // join near the live edge (radio semantics: play what is on now)
    nextSeq_ = media_.mediaSequence + (media_.count > 1 ? media_.count - 1 : 0);
    if (media_.endList) nextSeq_ = media_.mediaSequence;  // finite list: play from the start

    if (isCmaf_) {
      src_.f = this;
      initSent_ = false;
      streamLen_ = streamPos_ = 0;
      if (!demux_.begin(&src_)) return false;
    } else {
      adts_ = (uint8_t*)malloc(bufSize_);
      if (!adts_) return false;
      adtsLen_ = adtsPos_ = 0;
    }
    open_ = true;
    return true;
  }

  uint32_t read(void* data, uint32_t len) override {
    uint8_t* out = (uint8_t*)data;
    uint32_t done = 0;
    while (done < len) {
      if (framePos_ >= frameLen_) {
        if (!refillFrame()) break;
      }
      uint32_t chunk = frameLen_ - framePos_;
      if (chunk > len - done) chunk = len - done;
      memcpy(out + done, frame_ + framePos_, chunk);
      done += chunk;
      framePos_ += chunk;
    }
    return done;
  }

  bool open(const char*) override { return true; }
  bool isOpen() override { return open_; }

 private:
  // produce the next ADTS frame into frame_; false when the live stream is done
  bool refillFrame() {
    if (finished_ || failed_) return false;
    if (isCmaf_) {
      int n = demux_.nextFrame(frame_, sizeof(frame_));
      if (n > 0) {
        frameLen_ = (uint32_t)n;
        framePos_ = 0;
        return true;
      }
      return false;  // 0 = needs more input that could not be fetched (done/failed)
    }
    if (adtsPos_ >= adtsLen_) {
      if (!fetchSegmentBytes()) return false;
      adtsLen_ = TsDemux::extractAdts(segBuf_, segLen_, adts_, bufSize_);
      adtsPos_ = 0;
      if (adtsLen_ == 0) return false;
    }
    // serve the ADTS stream in chunks; frames are split at fetch boundaries only
    uint32_t chunk = (uint32_t)(adtsLen_ - adtsPos_);
    if (chunk > sizeof(frame_)) chunk = sizeof(frame_);
    memcpy(frame_, adts_ + adtsPos_, chunk);
    adtsPos_ += chunk;
    frameLen_ = chunk;
    framePos_ = 0;
    return true;
  }

  // CMAF byte stream source: init segment first, then media segments in sequence
  int streamRead(uint8_t* buf, int max) {
    if (streamPos_ >= streamLen_) {
      if (!initSent_) {
        long n = HttpFetcher::get(media_.initUrl, (char*)segBuf_, bufSize_, 15000);
        if (n <= 0) {
          failed_ = true;
          return 0;
        }
        initSent_ = true;
        streamLen_ = (size_t)n;
        streamPos_ = 0;
      } else if (!fetchSegmentBytes()) {
        return 0;
      }
    }
    size_t chunk = streamLen_ - streamPos_;
    if (chunk > (size_t)max) chunk = (size_t)max;
    memcpy(buf, segBuf_ + streamPos_, chunk);
    streamPos_ += chunk;
    return (int)chunk;
  }

  // download segment nextSeq_ into segBuf_ (used raw for CMAF, extracted for TS)
  bool fetchSegmentBytes() {
    for (int attempt = 0; attempt < 4; attempt++) {
      long seqIdx = nextSeq_ - media_.mediaSequence;
      if (seqIdx >= 0 && seqIdx < media_.count) {
        segLen_ = 0;
        long n = HttpFetcher::get(media_.seg[seqIdx].url, (char*)segBuf_, bufSize_, 15000);
        if (n > 0) {
          segLen_ = (size_t)n;
          streamLen_ = segLen_;
          streamPos_ = 0;
          nextSeq_++;
          return true;
        }
      }
      // window missed us or download failed: refresh the playlist (throttled)
      if (media_.endList && nextSeq_ >= media_.mediaSequence + media_.count) {
        finished_ = true;
        return false;
      }
      if (attempt >= 2) delay(250);
      static HlsMedia* stage = new HlsMedia();  // ~9 KB, never on the loop stack
      HlsMedia& fresh = *stage;
      long n = HttpFetcher::get(playlistUrl_, (char*)segBuf_, bufSize_, 15000);
      if (n > 0 && HlsMedia::parse((const char*)segBuf_, (size_t)n, playlistUrl_, fresh)) {
        bool wasEnd = media_.endList;
        media_ = fresh;
        if (!wasEnd && media_.endList && nextSeq_ < media_.mediaSequence) nextSeq_ = media_.mediaSequence;
      }
    }
    failed_ = true;
    return false;
  }

  void cleanup() {
    if (adts_) {
      free(adts_);
      adts_ = nullptr;
    }
    if (segBuf_) {
      free(segBuf_);
      segBuf_ = nullptr;
    }
    failed_ = finished_ = false;
    frameLen_ = framePos_ = 0;
    open_ = false;
  }

  char url_[384] = {0};
  char playlistUrl_[384] = {0};
  HlsMedia media_;
  long nextSeq_ = 0;
  bool isCmaf_ = false;
  bool initSent_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool open_ = false;
  size_t bufSize_ = 0;
  uint8_t* segBuf_ = nullptr;
  size_t segLen_ = 0, streamPos_ = 0, streamLen_ = 0;
  uint8_t* adts_ = nullptr;
  size_t adtsPos_ = 0, adtsLen_ = 0;
  uint8_t frame_[2048];
  uint32_t frameLen_ = 0, framePos_ = 0;
  Mp4Demux demux_;
  SegSource src_{this};
};

// ---- the engine ---------------------------------------------------------------------------
enum AudioKind : uint8_t { AUD_NONE = 0, AUD_MP3, AUD_AAC, AUD_M4A, AUD_LIVE };

class AudioEngine {
 public:
  void begin() {
    fifo_.begin(psramFound());
    out_.attach(&fifo_);
    out_.setOnPcm(onPcmStatic);
    self_ = this;
  }

  PcmFifo& fifo() { return fifo_; }
  SpeakerOutput& output() { return out_; }

  // Starts playback of `url`. Returns false when the stream cannot be opened at all.
  bool play(const char* url, int volumePct) {
    stop();
    out_.setGainQ12(gainQ12(volumePct));
    out_.SetRate(44100);
    out_.SetChannels(2);
    out_.resetStats();
    lastPcmMs_ = millis();
    stalled_ = false;
    ended_ = false;
    icyTitle_[0] = 0;

    raw_ = new WebStreamSource();  // http + https + redirects + ICY titles
    if (!raw_->open(url)) {
      delete raw_;
      raw_ = nullptr;
      return false;
    }
    raw_->RegisterMetadataCB(onMeta, this);

    // sniff the container from the first bytes (bounded: a dead stream must not hang loop())
    uint8_t head[64];
    uint32_t headLen = 0;
    uint32_t sniffStart = millis();
    while (headLen < sizeof(head)) {
      uint32_t n = raw_->readNonBlock(head + headLen, sizeof(head) - headLen);
      if (n == 0) {
        if (!raw_->isOpen()) break;
        if (millis() - sniffStart > 4000) break;
        delay(2);
        continue;
      }
      headLen += n;
    }
    if (headLen == 0) {
      closeAll();
      return false;
    }
    if (headLen >= 7 && memcmp(head, "#EXTM3U", 7) == 0) {
      // an HLS playlist URL (radio that speaks m3u8): play it as a live stream
      closeAll();
      return playLive(url, volumePct);
    }
    kind_ = sniff(head, headLen);

    ReplaySource* replay = new ReplaySource(raw_, head, headLen);
    replay_ = replay;
    AudioFileSource* chain = replay;
    if (kind_ == AUD_M4A) {
      m4a_ = new Mp4AdtsSource(replay);
      if (!m4a_->begin()) {
        closeAll();
        return false;
      }
      chain = m4a_;
    }
    buffered_ = new AudioFileSourceBuffer(chain, (size_t)(psramFound() ? 24576 : 12288));
    gen_ = (kind_ == AUD_MP3) ? (AudioGenerator*)new AudioGeneratorMP3() : (AudioGenerator*)new AudioGeneratorAAC();
    if (!gen_->begin(buffered_, &out_)) {
      closeAll();
      return false;
    }
    playing_ = true;
    return true;
  }

  // Starts a live HLS stream (YouTube "stations": 24/7 radio-style livestreams).
  bool playLive(const char* hlsUrl, int volumePct) {
    stop();
    out_.setGainQ12(gainQ12(volumePct));
    out_.SetRate(44100);
    out_.SetChannels(2);
    out_.resetStats();
    lastPcmMs_ = millis();
    stalled_ = false;
    ended_ = false;
    icyTitle_[0] = 0;

    live_ = new LiveFeed();
    if (!live_->begin(hlsUrl)) {
      closeAll();
      return false;
    }
    gen_ = (AudioGenerator*)new AudioGeneratorAAC();
    if (!gen_->begin(live_, &out_)) {
      closeAll();
      return false;
    }
    kind_ = AUD_LIVE;
    playing_ = true;
    return true;
  }

  void stop() {
    if (gen_) {
      gen_->stop();
      delete gen_;
      gen_ = nullptr;
    }
    closeAll();
    fifo_.flush();
    playing_ = false;
    ended_ = false;
  }

  // Call from loop(): pumps the decoder. Returns false when the track finished.
  bool pump() {
    if (!playing_ || !gen_) return false;
    if (!gen_->isRunning()) {
      playing_ = false;
      ended_ = true;
      return false;
    }
    if (!gen_->loop()) {
      playing_ = false;
      ended_ = true;
      return false;
    }
    return true;
  }

  bool playing() const { return playing_; }
  bool ended() const { return ended_; }
  bool stalled(uint32_t nowMs) const {
    return playing_ && !stalled_ && (nowMs - lastPcmMs_) > STALL_TIMEOUT_MS;
  }
  void markStalled() { stalled_ = true; }
  const char* icyTitle() const { return icyTitle_; }
  AudioKind kind() const { return kind_; }

  // The A2DP pull callback (BT task): fill frames from the FIFO, silence-pad underruns.
  static int32_t provideFrames(Frame* frames, int32_t count) {
    AudioEngine* e = self_;
    for (int32_t i = 0; i < count; i++) {
      frames[i].channel1 = 0;
      frames[i].channel2 = 0;
    }
    if (e) {
      uint8_t tmp[512];
      size_t want = (size_t)count * 4;
      size_t done = 0;
      while (done < want) {
        size_t chunk = want - done > sizeof(tmp) ? sizeof(tmp) : want - done;
        size_t got = e->fifo_.read(tmp, chunk);
        if (got == 0) {
          e->out_.onUnderrun();
          break;
        }
        memcpy((uint8_t*)frames + done, tmp, got);
        done += got;
      }
    }
    return count;
  }

  static void attachSelf(AudioEngine* e) { self_ = e; }

  // Called by SpeakerOutput whenever decoded PCM is produced (stall watchdog reference).
  static void onPcmStatic() {
    if (self_) self_->lastPcmMs_ = millis();
  }

 private:
  PcmFifo fifo_;
  SpeakerOutput out_;
  AudioFileSource* raw_ = nullptr;
  ReplaySource* replay_ = nullptr;
  Mp4AdtsSource* m4a_ = nullptr;
  LiveFeed* live_ = nullptr;
  AudioFileSourceBuffer* buffered_ = nullptr;
  AudioGenerator* gen_ = nullptr;
  AudioKind kind_ = AUD_NONE;
  bool playing_ = false;
  bool ended_ = false;
  bool stalled_ = false;
  uint32_t lastPcmMs_ = 0;
  char icyTitle_[64] = {0};
  static AudioEngine* self_;

  static int32_t gainQ12(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return (pct * 4096) / 100;
  }

  void closeAll() {
    if (gen_) {
      delete gen_;
      gen_ = nullptr;
    }
    if (buffered_) {
      delete buffered_;
      buffered_ = nullptr;
    }
    if (m4a_) {
      delete m4a_;
      m4a_ = nullptr;
    }
    if (live_) {
      delete live_;
      live_ = nullptr;
    }
    if (replay_) {
      delete replay_;
      replay_ = nullptr;
    }
    if (raw_) {
      raw_->close();
      delete raw_;
      raw_ = nullptr;
    }
    kind_ = AUD_NONE;
    playing_ = false;
  }

  static AudioKind sniff(const uint8_t* h, uint32_t n) {
    if (n >= 8 && Mp4Demux::looksLikeMp4(h, (int)n)) return AUD_M4A;
    if (n >= 2 && h[0] == 0xFF && (h[1] & 0xF6) == 0xF0) return AUD_AAC;  // ADTS sync
    return AUD_MP3;  // MP3 or ID3-wrapped MP3
  }

  static void onMeta(void* cbData, const char* type, bool isUnicode, const char* str) {
    (void)isUnicode;
    AudioEngine* e = (AudioEngine*)cbData;
    if (!e || !str) return;
    if (strcmp(type, "StreamTitle") == 0) {
      snprintf(e->icyTitle_, sizeof(e->icyTitle_), "%s", str);
    }
  }
};

AudioEngine* AudioEngine::self_ = nullptr;

}  // namespace yt
