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

// ---- the engine ---------------------------------------------------------------------------
enum AudioKind : uint8_t { AUD_NONE = 0, AUD_MP3, AUD_AAC, AUD_M4A };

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

    raw_ = new AudioFileSourceICYStream();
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
  AudioFileSourceICYStream* raw_ = nullptr;
  ReplaySource* replay_ = nullptr;
  Mp4AdtsSource* m4a_ = nullptr;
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
