// MPEG-TS -> ADTS. Live YouTube HLS audio arrives as .ts segments: 188-byte packets, the
// audio carried as PES payloads containing raw AAC-ADTS frames (frames span packets).
// We find the audio PID, concatenate its payloads into `out`, then compact complete ADTS
// frames in place. Host-tested with synthetic segments (tests/host/tsbuild.h).
#pragma once
#include <stdint.h>
#include <string.h>

namespace yt {

struct TsDemux {
  static const size_t kMaxPackets = 4096;  // safety bound (segments are ~tens of KB)

  // Copy every ADTS frame found in one TS segment to `out`. Returns bytes written (0 when the
  // segment carried no usable audio). outMax must be >= len, which always suffices.
  static size_t extractAdts(const uint8_t* ts, size_t len, uint8_t* out, size_t outMax) {
    if (len < 188 || ts[0] != 0x47) return 0;
    size_t packets = len / 188;
    if (packets > kMaxPackets) packets = kMaxPackets;

    // pass 1: find the PID whose PES stream id is audio (0xC0..0xDF)
    int audioPid = -1;
    for (size_t i = 0; i < packets && audioPid < 0; i++) {
      const uint8_t* p = ts + i * 188;
      if (p[0] != 0x47 || (p[1] & 0x40) == 0) continue;
      int afc = (p[3] >> 4) & 0x3;
      if ((afc & 0x1) == 0) continue;
      size_t off = 4;
      if (afc & 0x2) off += 1 + (size_t)p[4];
      if (off + 4 >= 188) continue;
      if (p[off] == 0x00 && p[off + 1] == 0x00 && p[off + 2] == 0x01) {
        uint8_t sid = p[off + 3];
        if (sid >= 0xC0 && sid <= 0xDF) audioPid = ((p[1] & 0x1F) << 8) | p[2];
      }
    }
    if (audioPid < 0) return 0;

    // pass 2: concatenate that PID's payloads into `out` (PES headers skipped)
    size_t n = 0;
    for (size_t i = 0; i < packets; i++) {
      const uint8_t* p = ts + i * 188;
      if (p[0] != 0x47) break;
      int pid = ((p[1] & 0x1F) << 8) | p[2];
      if (pid != audioPid) continue;
      int afc = (p[3] >> 4) & 0x3;
      if ((afc & 0x1) == 0) continue;
      size_t off = 4;
      if (afc & 0x2) off += 1 + (size_t)p[4];
      if (off >= 188) continue;
      const uint8_t* pay = p + off;
      size_t payLen = 188 - off;
      bool pesHead = (p[1] & 0x40) != 0 && payLen >= 9 && pay[0] == 0x00 && pay[1] == 0x00 &&
                     pay[2] == 0x01;
      if (pesHead) {
        size_t hdr = 9 + (size_t)pay[8];
        if (hdr >= payLen) continue;
        pay += hdr;
        payLen -= hdr;
      }
      if (n + payLen > outMax) payLen = outMax - n;
      memcpy(out + n, pay, payLen);
      n += payLen;
      if (n >= outMax) break;
    }

    // pass 3: compact complete ADTS frames in place (write pointer trails the read pointer)
    size_t rd = 0, wr = 0;
    while (rd + 7 <= n) {
      if (!(out[rd] == 0xFF && (out[rd + 1] & 0xF6) == 0xF0)) {
        rd++;  // resync
        continue;
      }
      size_t flen = ((size_t)(out[rd + 3] & 0x03) << 11) | ((size_t)out[rd + 4] << 3) |
                    ((size_t)(out[rd + 5] >> 5) & 0x7);
      if (flen < 7 || rd + flen > n) break;  // incomplete tail frame: drop
      if (wr != rd) memmove(out + wr, out + rd, flen);
      wr += flen;
      rd += flen;
    }
    return wr;
  }
};

}  // namespace yt
