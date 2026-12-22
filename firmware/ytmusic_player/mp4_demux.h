// MP4 (fragmented or progressive) audio demuxer: extracts raw AAC frames and wraps each in an
// ADTS header so the Helix AAC decoder can play YouTube/Piped `audio/mp4` streams (and plain
// .m4a URLs) directly. This is the piece that turns YouTube's container into decodable audio.
//
// Handles the two shapes YouTube audio actually ships:
//   * fragmented MP4 (fMP4): ftyp + moov(init, with mp4a/esds) + repeated [moof(trun sizes)+mdat]
//     — the shape Piped proxies and YouTube DASH serves;
//   * progressive MP4 (faststart): ftyp + moov(stbl: stsz/stsc/stco) + mdat.
// Opus/WebM is out of scope (see PLAN.md).
//
// Portable code, tested on the PC against synthetic fixtures built byte-by-byte in Python
// (tests/host/make_fixtures.py + tests/host/test_core.cpp): frame counts, ADTS header fields and
// payload bytes are asserted exactly.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace yt {

// FourCC constants (YT4('f','t','y','p') style literals are implementation-defined; this is explicit).
#define YT4(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

class Mp4Demux {
 public:
  // Pull source of raw bytes (HTTP stream wrapper on the device, memory buffer in tests).
  struct Source {
    virtual ~Source() {}
    // Reads up to `max` bytes; returns the byte count, 0 on EOF, -1 on error.
    virtual int read(uint8_t* buf, int max) = 0;
  };

  static const int kMaxSamplesPerMoof = 512;
  static const int kMoovMax = 49152;   // init/moov budget (progressive sample tables live here)
  static const int kMoofMax = 16384;

  Mp4Demux() { reset(); }
  void reset() {
    src_ = nullptr;
    mode_ = MODE_NONE;
    pos_ = 0;
    rate_ = 44100;
    channels_ = 2;
    profile_ = 1;  // AAC-LC
    rateIdx_ = 4;  // 44100
    frameNo_ = 0;
    sampleCount_ = 0;
    samplePos_ = 0;
    mdatLeft_ = 0;
    haveMdat_ = false;
    trexDefaultSize_ = 0;
    memset(&prog_, 0, sizeof(prog_));
  }

  // Parses the init part (up to and including moov). Returns false on malformed input.
  bool begin(Source* src) {
    reset();
    src_ = src;
    // Walk top-level boxes until moov is parsed.
    for (int guard = 0; guard < 64 && mode_ == MODE_NONE; guard++) {
      uint8_t hdr[8];
      if (!readExact(hdr, 8)) return false;
      uint64_t size = be32(hdr);
      uint32_t type = be32(hdr + 4);
      uint64_t hlen = 8;
      if (size == 1) {
        uint8_t big[8];
        if (!readExact(big, 8)) return false;
        size = be64(big);
        hlen = 16;
      }
      if (type == YT4('f','t','y','p')) {
        if (!skipBytes(size - hlen)) return false;
      } else if (type == YT4('m','o','o','v')) {
        if (size < hlen || size - hlen > kMoovMax) return false;
        if (!readExact(moov_, (int)(size - hlen))) return false;
        mode_ = MODE_FMP4;  // parseMoov may downgrade to progressive
        if (!parseMoov((int)(size - hlen))) return false;
      } else if (type == YT4('f','r','e','e') || type == YT4('s','k','i','p') || type == YT4('w','i','d','e') || type == YT4('s','t','y','p') || type == YT4('s','i','d','x')) {
        if (!skipBytes(size - hlen)) return false;
      } else if (type == YT4('m','d','a','t') || type == YT4('m','o','o','f')) {
        return false;  // no init segment before media — unsupported layout
      } else {
        if (size < hlen) return false;
        if (!skipBytes(size - hlen)) return false;
      }
      if (size == 0) return false;  // box to EOF before moov
    }
    return mode_ != MODE_NONE;
  }

  int sampleRate() const { return rate_; }
  int channels() const { return channels_; }
  int profile() const { return profile_; }
  bool fragmented() const { return mode_ == MODE_FMP4; }
  uint32_t framesRead() const { return frameNo_; }

  // Produces the next ADTS frame into `out`. Returns its length (>0), 0 at end of stream,
  // -1 on malformed data, -2 when `out` is too small for the frame.
  int nextFrame(uint8_t* out, int max) {
    if (!src_) return -1;
    if (mode_ == MODE_FMP4) return nextFrameFmp4(out, max);
    if (mode_ == MODE_PROG) return nextFrameProg(out, max);
    return -1;
  }

  static bool looksLikeMp4(const uint8_t* head, int n) {
    return n >= 8 && (memcmp(head + 4, "ftyp", 4) == 0 || memcmp(head + 4, "styp", 4) == 0 ||
                      memcmp(head + 4, "moov", 4) == 0);
  }

 private:
  enum Mode : uint8_t { MODE_NONE = 0, MODE_FMP4, MODE_PROG };
  Source* src_;
  Mode mode_;
  uint64_t pos_;        // bytes consumed from the source
  int rate_, channels_, profile_, rateIdx_;
  uint32_t frameNo_;

  uint8_t moov_[kMoovMax];  // init segment workspace (also holds progressive tables)

  // fMP4 state: sample sizes from the current moof's trun(s).
  uint32_t sizes_[kMaxSamplesPerMoof];
  int sampleCount_, samplePos_;
  uint64_t mdatLeft_;  // remaining bytes of the current mdat payload
  bool haveMdat_;
  uint32_t trexDefaultSize_;  // default sample size from mvex/trex (fMP4)

  // progressive state
  struct ProgTables {
    uint32_t uniformSize;    // stsz sample_size when table is uniform, else 0
    const uint8_t* sizeTab;  // stsz entries (in moov_) when not uniform
    uint32_t sampleTotal;    // total samples (stsz sample_count)
    uint32_t samplesRead;
    const uint8_t* chunkOff;  // stco 32-bit entries or co64 64-bit
    bool co64;
    uint32_t chunkCount;
    const uint8_t* stsc;      // first_chunk(4) samples_per_chunk(4) per entry
    uint32_t stscCount;
    uint64_t filePos;         // current read position in the file (bytes from ftyp)
    uint32_t chunkIdx;        // next chunk to walk
    uint32_t chunkSamplesLeft;
  } prog_;

  static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
  }
  static uint64_t be64(const uint8_t* p) {
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
  }

  bool readExact(uint8_t* buf, int n) {
    int got = 0;
    while (got < n) {
      int r = src_->read(buf + got, n - got);
      if (r <= 0) return false;
      got += r;
    }
    pos_ += (uint64_t)n;
    return true;
  }
  bool skipBytes(uint64_t n) {
    uint8_t sink[256];
    while (n > 0) {
      int chunk = (int)(n > sizeof(sink) ? sizeof(sink) : n);
      if (!readExact(sink, chunk)) return false;
      n -= (uint64_t)chunk;
    }
    return true;
  }

  // ---- moov parsing -----------------------------------------------------------
  // Scans a box region [buf, buf+len) for `type` at nesting depth 1 inside container `inType`.
  // Simplest robust approach: a generic recursive walk with a visitor.
  typedef bool (*BoxVisitor)(void* ctx, uint32_t type, const uint8_t* body, int bodyLen);

  static bool walkBoxes(const uint8_t* buf, int len, BoxVisitor vis, void* ctx, int depth) {
    int i = 0;
    while (i + 8 <= len && depth < 8) {
      uint32_t size = be32(buf + i);
      uint32_t type = be32(buf + i + 4);
      int hlen = 8;
      uint64_t bsize = size;
      if (size == 1) {
        if (i + 16 > len) return false;
        bsize = be64(buf + i + 8);
        hlen = 16;
      }
      if (size == 0) bsize = (uint64_t)(len - i);
      if (bsize < (uint64_t)hlen || i + (int)bsize > len) return false;
      const uint8_t* body = buf + i + hlen;
      int bodyLen = (int)bsize - hlen;
      if (!vis(ctx, type, body, bodyLen)) return false;
      i += (int)bsize;
    }
    return true;
  }

  struct MoovCtx {
    Mp4Demux* self;
    bool gotFormat;
    bool progTables;
  };

  static bool moovVisitor(void* p, uint32_t type, const uint8_t* body, int len);

  bool parseMoov(int len) {
    MoovCtx ctx;
    ctx.self = this;
    ctx.gotFormat = false;
    ctx.progTables = false;
    if (!walkBoxes(moov_, len, moovVisitor, &ctx, 0)) return false;
    if (!ctx.gotFormat) return false;
    // A real progressive file has sample tables with samples; an fMP4 init segment carries
    // empty stsz/stsc/stco stubs — those must stay in fragment mode.
    if (ctx.progTables && prog_.sampleTotal > 0 && prog_.chunkCount > 0) {
      mode_ = MODE_PROG;
      prog_.filePos = pos_;  // sequential position right after moov (start of whatever follows)
      prog_.chunkIdx = 0;
      prog_.chunkSamplesLeft = 0;
      prog_.samplesRead = 0;
    }
    return true;
  }

  static int findRateIndex(int rate) {
    static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                  22050, 16000, 12000, 11025, 8000, 7350};
    for (int i = 0; i < 13; i++)
      if (rates[i] == rate) return i;
    return 4;  // default 44100
  }

  void applyAsc(const uint8_t* asc, int n) {
    if (n < 2) return;
    unsigned aot = (asc[0] >> 3) & 0x1F;
    unsigned idx = (unsigned)(((asc[0] & 0x07) << 1) | (asc[1] >> 7));
    unsigned ch = (unsigned)((asc[1] >> 3) & 0x0F);
    if (aot >= 1 && aot <= 4) profile_ = (int)(aot - 1);
    if (idx <= 12) {
      rateIdx_ = (int)idx;
      static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                    22050, 16000, 12000, 11025, 8000, 7350};
      rate_ = rates[idx];
    }
    if (ch >= 1 && ch <= 7) channels_ = (int)ch;
  }

  // Walks esds descriptors to find DecoderSpecificInfo (tag 0x05) = AudioSpecificConfig.
  static bool esdsFindAsc(const uint8_t* p, int len, const uint8_t** asc, int* ascLen) {
    int i = 0;
    while (i < len) {
      uint8_t tag = p[i++];
      // variable-length size (up to 4 x 7 bits)
      uint32_t sz = 0;
      bool ok = false;
      for (int k = 0; k < 4 && i < len; k++) {
        uint8_t b = p[i++];
        sz = (sz << 7) | (b & 0x7F);
        if (!(b & 0x80)) { ok = true; break; }
      }
      if (!ok || i + (int)sz > len) return false;
      if (tag == 0x03) {  // ES descriptor: 3 bytes ids then embedded descriptors
        if (sz < 3) return false;
        return esdsFindAsc(p + i + 3, (int)sz - 3, asc, ascLen);
      }
      if (tag == 0x04) {  // DecoderConfig: 13 bytes then embedded descriptors
        if (sz < 13) return false;
        return esdsFindAsc(p + i + 13, (int)sz - 13, asc, ascLen);
      }
      if (tag == 0x05) {
        *asc = p + i;
        *ascLen = (int)sz;
        return true;
      }
      i += (int)sz;
    }
    return false;
  }

  // Visitor levels: we search for trak/mdia/minf/stbl/stsd/mp4a/esds and the sample tables.
  struct BoxPath {
    uint32_t types[6];
    int depth;
  };

  // ---- frame production -------------------------------------------------------
  void writeAdtsHeader(uint8_t* h, int payloadLen) {
    int frameLen = 7 + payloadLen;
    h[0] = 0xFF;
    h[1] = 0xF1;  // MPEG-4, layer 0, protection absent
    h[2] = (uint8_t)(((profile_ & 3) << 6) | ((rateIdx_ & 0x0F) << 2) | ((channels_ >> 2) & 0x01));
    h[3] = (uint8_t)(((channels_ & 3) << 6) | ((frameLen >> 11) & 0x03));
    h[4] = (uint8_t)((frameLen >> 3) & 0xFF);
    h[5] = (uint8_t)(((frameLen & 7) << 5) | 0x1F);
    h[6] = 0xFC;  // fullness 0x7FF, 1 raw data block
  }

  int emitFrame(const uint8_t* payload, int len, uint8_t* out, int max) {
    if (7 + len > max) return -2;
    writeAdtsHeader(out, len);
    memcpy(out + 7, payload, (size_t)len);
    frameNo_++;
    return 7 + len;
  }

  int nextFrameFmp4(uint8_t* out, int max) {
    // Consume current mdat payload first.
    while (true) {
      if (haveMdat_ && samplePos_ < sampleCount_) {
        uint32_t sz = sizes_[samplePos_++];
        mdatLeft_ = mdatLeft_ > sz ? mdatLeft_ - sz : 0;
        if (sz == 0 || sz > 32768) return -1;
        if (7 + (int)sz > max) return -2;
        writeAdtsHeader(out, (int)sz);
        if (!readExact(out + 7, (int)sz)) return -1;
        pos_ += 0;  // readExact already counted
        frameNo_++;
        return 7 + (int)sz;
      }
      // Done with this fragment: look for the next moof (skip styp/free/sidx).
      haveMdat_ = false;
      uint8_t hdr[8];
      if (!readExact(hdr, 8)) return 0;  // clean EOF after last fragment
      uint64_t size = be32(hdr);
      uint32_t type = be32(hdr + 4);
      uint64_t hlen = 8;
      if (size == 1) {
        uint8_t big[8];
        if (!readExact(big, 8)) return -1;
        size = be64(big);
        hlen = 16;
      }
      if (type == YT4('m','o','o','f')) {
        if (size < hlen || size - hlen > kMoofMax) return -1;
        static uint8_t moof[kMoofMax];
        if (!readExact(moof, (int)(size - hlen))) return -1;
        samplePos_ = sampleCount_ = 0;  // fresh sample table for this fragment
        if (!parseMoof(moof, (int)(size - hlen))) return -1;
      } else if (type == YT4('m','d','a','t')) {
        if (sampleCount_ == 0) return -1;  // mdat without sample table
        haveMdat_ = true;
        mdatLeft_ = size - hlen;
      } else if (type == YT4('s','t','y','p') || type == YT4('f','r','e','e') || type == YT4('s','k','i','p') || type == YT4('s','i','d','x') || type == YT4('w','i','d','e')) {
        if (size < hlen) return -1;
        if (!skipBytes(size - hlen)) return -1;
      } else if (size == 0) {
        return -1;
      } else {
        if (size < hlen) return -1;
        if (!skipBytes(size - hlen)) return -1;
      }
    }
  }

  struct MoofCtx {
    Mp4Demux* self;
    uint32_t defaultSize;
  };
  static bool moofVisitor(void* p, uint32_t type, const uint8_t* body, int len);
  bool parseMoof(const uint8_t* buf, int len) {
    MoofCtx ctx;
    ctx.self = this;
    ctx.defaultSize = 0;
    sampleCount_ = 0;
    if (!walkBoxes(buf, len, moofVisitor, &ctx, 0)) return false;
    samplePos_ = 0;
    return sampleCount_ > 0;
  }

  int nextFrameProg(uint8_t* out, int max) {
    // Progressive: walk (chunk, sample) mapping; samples are contiguous inside chunks.
    while (prog_.chunkSamplesLeft == 0) {
      if (prog_.chunkIdx >= prog_.chunkCount) return 0;  // all samples consumed
      // start next chunk
      uint64_t off = prog_.co64 ? be64(prog_.chunkOff + 8 * prog_.chunkIdx)
                                : be32(prog_.chunkOff + 4 * prog_.chunkIdx);
      // stsc: how many samples in this chunk (last run whose first_chunk <= this chunk)
      uint32_t samples = 0;
      for (uint32_t s = 0; s < prog_.stscCount; s++) {
        uint32_t first = be32(prog_.stsc + 8 * s);
        uint32_t count = be32(prog_.stsc + 8 * s + 4);
        if (first > prog_.chunkIdx + 1) break;
        samples = count;
      }
      if (samples == 0) return -1;
      // reposition: discard forward if needed (chunks are ordered in practice)
      if (off < prog_.filePos) return -1;
      if (!skipBytes(off - prog_.filePos)) return -1;
      prog_.filePos = off;
      prog_.chunkSamplesLeft = samples;
      prog_.chunkIdx++;
    }
    uint32_t sz;
    if (prog_.uniformSize) {
      sz = prog_.uniformSize;
    } else {
      uint32_t idx = prog_.samplesRead;
      if (idx >= prog_.sampleTotal) return 0;
      sz = be32(prog_.sizeTab + 4 * idx);
    }
    if (sz == 0 || sz > 32768) return -1;
    if (7 + (int)sz > max) return -2;
    writeAdtsHeader(out, (int)sz);
    if (!readExact(out + 7, (int)sz)) return -1;
    prog_.filePos += sz;
    prog_.chunkSamplesLeft--;
    prog_.samplesRead++;
    frameNo_++;
    return 7 + (int)sz;
  }
};

// ---- box visitors (out of line, they need the private types) -----------------

inline bool Mp4Demux::moovVisitor(void* p, uint32_t type, const uint8_t* body, int len) {
  MoovCtx* ctx = (MoovCtx*)p;
  Mp4Demux* self = ctx->self;
  if (type == YT4('t','r','a','k') || type == YT4('m','d','i','a') || type == YT4('m','i','n','f') || type == YT4('s','t','b','l') || type == YT4('m','v','e','x') ||
      type == YT4('e','d','t','s') || type == YT4('u','d','t','a')) {
    return walkBoxes(body, len, moovVisitor, ctx, 1);
  }
  if (type == YT4('t','r','e','x')) {
    // track defaults for fMP4: [track_id][default_sample_desc][default_duration][default_size][flags]
    if (len >= 20) self->trexDefaultSize_ = be32(body + 16);
    return true;
  }
  if (type == YT4('s','t','s','d')) {
    // fullbox version/flags(4) + entry_count(4) then sample entries
    if (len < 8) return true;
    const uint8_t* p2 = body + 8;
    int rest = len - 8;
    while (rest >= 8) {
      uint32_t esize = be32(p2);
      uint32_t etype = be32(p2 + 4);
      if (esize < 8 || (int)esize > rest) return true;
      if (etype == YT4('m','p','4','a') || etype == YT4('e','n','c','a')) {
        // AudioSampleEntry: 8 box + 6 reserved + 2 dref + 8 version/rev/vendor + 2 channels +
        // 2 samplesize + 2 predefined + 2 reserved + 4 samplerate (16.16)  => min 36 bytes
        if (esize >= 36) {
          int ch = (int)((be32(p2 + 22) >> 8) & 0xFFFF);  // 16-bit field at offset 24
          if (ch <= 0) ch = (int)(be32(p2 + 24) >> 16);
          if (ch > 0 && ch <= 7) self->channels_ = ch;
          uint32_t rate = be32(p2 + 32) >> 16;
          if (rate > 0) {
            self->rate_ = (int)rate;
            self->rateIdx_ = findRateIndex(self->rate_);
          }
        }
        ctx->gotFormat = true;
        // look for esds inside the sample entry
        const uint8_t* eb = p2 + 8;
        int elen = (int)esize - 8;
        int i = 0;
        while (i + 8 <= elen) {
          uint32_t bsz = be32(eb + i);
          uint32_t bty = be32(eb + i + 4);
          if (bsz < 8 || i + (int)bsz > elen) break;
          if (bty == YT4('e','s','d','s')) {
            const uint8_t* asc = nullptr;
            int ascLen = 0;
            if (esdsFindAsc(eb + i + 8, (int)bsz - 8, &asc, &ascLen)) self->applyAsc(asc, ascLen);
          }
          i += (int)bsz;
        }
      }
      p2 += esize;
      rest -= (int)esize;
    }
    return true;
  }
  if (type == YT4('s','t','s','z')) {
    // fullbox(4) sample_size(4) sample_count(4) [entries]
    if (len < 12) return true;
    self->prog_.uniformSize = be32(body + 4);
    self->prog_.sampleTotal = be32(body + 8);
    self->prog_.sizeTab = self->prog_.uniformSize ? nullptr : body + 12;
    ctx->progTables = true;
    return true;
  }
  if (type == YT4('s','t','c','o')) {
    if (len < 8) return true;
    self->prog_.chunkCount = be32(body + 4);
    self->prog_.chunkOff = body + 8;
    self->prog_.co64 = false;
    return true;
  }
  if (type == YT4('c','o','6','4')) {
    if (len < 8) return true;
    self->prog_.chunkCount = be32(body + 4);
    self->prog_.chunkOff = body + 8;
    self->prog_.co64 = true;
    return true;
  }
  if (type == YT4('s','t','s','c')) {
    if (len < 8) return true;
    self->prog_.stscCount = be32(body + 4);
    self->prog_.stsc = body + 8;
    return true;
  }
  return true;
}

inline bool Mp4Demux::moofVisitor(void* p, uint32_t type, const uint8_t* body, int len) {
  MoofCtx* ctx = (MoofCtx*)p;
  Mp4Demux* self = ctx->self;
  if (type == YT4('t','r','a','f')) return walkBoxes(body, len, moofVisitor, ctx, 1);
  if (type == YT4('t','f','h','d')) {
    // fullbox(4) track_id(4) [default_sample_duration(4)] [default_sample_size(4)] ...
    if (len < 8) return true;
    uint32_t flags = ((uint32_t)body[1] << 16) | ((uint32_t)body[2] << 8) | body[3];
    int i = 8;
    if (flags & 0x000001) i += 4;  // base_data_offset (32-bit version here; version 1 not used by YT audio)
    if (flags & 0x000002) i += 4;  // sample_description_index
    if (flags & 0x000008) i += 4;  // default_sample_duration
    if (flags & 0x000010) {
      if (i + 4 <= len) ctx->defaultSize = be32(body + i);
      i += 4;
    }
    return true;
  }
  if (type == YT4('t','r','u','n')) {
    // fullbox: version(1)+flags(3) sample_count(4) [data_offset(4)] [first_sample_flags(4)]
    if (len < 8) return true;
    uint32_t flags = ((uint32_t)body[1] << 16) | ((uint32_t)body[2] << 8) | body[3];
    uint32_t count = be32(body + 4);
    int i = 8;
    if (flags & 0x000001) i += 4;  // data_offset — sequential mdat walk does not need it
    if (flags & 0x000004) i += 4;  // first_sample_flags
    bool hasDur = (flags & 0x000100) != 0;
    bool hasSize = (flags & 0x000200) != 0;
    bool hasFlags = (flags & 0x000400) != 0;
    bool hasCts = (flags & 0x000800) != 0;
    for (uint32_t s = 0; s < count; s++) {
      if (hasDur) i += 4;
      uint32_t size = ctx->defaultSize;
      if (hasSize) {
        if (i + 4 > len) return false;
        size = be32(body + i);
        i += 4;
      }
      if (hasFlags) i += 4;
      if (hasCts) i += 4;
      if (self->sampleCount_ >= kMaxSamplesPerMoof) return false;
      self->sizes_[self->sampleCount_++] = size;
    }
    return true;
  }
  return true;
}

}  // namespace yt
