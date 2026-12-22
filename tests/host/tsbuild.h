// Synthetic MPEG-TS builder for tests: wraps raw ADTS bytes into one PES on PID 0x100,
// split across 188-byte TS packets the way a live segment looks. Test code only.
#pragma once
#include <stdint.h>
#include <string.h>

namespace yt {
namespace testkit {

// Returns the segment length written to `out` (0 when outMax is too small).
inline size_t buildTsSegment(const uint8_t* adts, size_t adtsLen, uint8_t* out, size_t outMax) {
  const size_t pkt = 188;
  const size_t pesHdr = 14;  // 00 00 01 C0 len(2) 80 80 05 + 5 stuffing
  size_t packets = 1 + (adtsLen + pesHdr + 183) / 184;  // upper bound incl. stuffing packet
  if (packets * pkt > outMax) return 0;
  memset(out, 0xFF, packets * pkt);

  size_t srcPos = 0;
  bool first = true;
  size_t p = 0;
  while (srcPos < adtsLen || first) {
    uint8_t* pk = out + p * pkt;
    pk[0] = 0x47;
    pk[1] = (uint8_t)((first ? 0x40 : 0x00) | ((0x100 >> 8) & 0x1F));
    pk[2] = (uint8_t)(0x100 & 0xFF);
    size_t payOff = 4;
    size_t remaining = adtsLen - srcPos;
    size_t cap = pkt - payOff;
    if (first) cap -= pesHdr;

    if (remaining > cap) {
      pk[3] = 0x10;  // payload only
    } else {
      // stuff the tail with an adaptation field
      pk[3] = 0x30;
      size_t stuff = cap - remaining;  // adapt length byte + stuffing
      pk[4] = (uint8_t)(stuff - 1);
      for (size_t i = 5; i < 5 + stuff - 1; i++) pk[i] = 0xFF;
      payOff = 5 + stuff - 1;
      cap = pkt - payOff;
    }
    if (first) {
      uint8_t* pes = pk + payOff;
      pes[0] = 0x00; pes[1] = 0x00; pes[2] = 0x01; pes[3] = 0xC0;
      pes[4] = 0x00; pes[5] = 0x00;
      pes[6] = 0x80; pes[7] = 0x80; pes[8] = 0x05;
      memset(pes + 9, 0, 5);
      payOff += pesHdr;
    }
    size_t copy = adtsLen - srcPos;
    if (copy > pkt - payOff) copy = pkt - payOff;
    memcpy(out + p * pkt + payOff, adts + srcPos, copy);
    srcPos += copy;
    p++;
    first = false;
    if (srcPos >= adtsLen) break;
  }
  return p * pkt;
}

}  // namespace testkit
}  // namespace yt
