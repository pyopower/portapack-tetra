// TETRA speech channel decoder (EN 300 395-2 clause 5), compact replacement of the ETSI reference decoder for the
// PortaPack M4: one TCH/S slot (432 bits, descrambled) -> two 137-bit ACELP frames and their bad frame flags.
//   deinterleaving (24 x 18 block; with frame stealing, (216, 101) on the second half) -> class 0 as received ->
//   classes 1 and 2 (+ CRC + 4 tail bits): full Viterbi of the 16-state rate 1/3 mother code (G 0x1F, 0x1B, 0x15),
//   punctured to 2/3 and 8/18 (8/17 when stolen) -> CRC check -> reordering into the speech frame bit order.
// Tables from the ETSI reference arrays.tab. A Viterbi of its own, with soft bits, so its results can differ from the ETSI decoder only
// on frames with channel errors (the ETSI decoder uses a 30-bit decision window).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include "tetra_voice.hpp"   // tetra_cost

namespace dv {
namespace tetra_speech_tables {
// Tables of the TETRA speech channel code (EN 300 395-2), generated from the ETSI reference arrays.tab.
// Speech frame bit positions (1-based) of classes 0, 1, 2:
static const uint8_t TAB0[51] = {35, 36, 37, 38, 39, 40, 41, 42, 43, 47, 48, 56, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 74, 75, 83, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 101, 102, 110, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 128, 129, 137};
static const uint8_t TAB1[56] = {58, 85, 112, 54, 81, 108, 135, 50, 77, 104, 131, 45, 72, 99, 126, 55, 82, 109, 136, 5, 13, 34, 8, 16, 17, 22, 23, 24, 25, 26, 6, 14, 7, 15, 60, 87, 114, 46, 73, 100, 127, 44, 71, 98, 125, 33, 49, 76, 103, 130, 59, 86, 113, 57, 84, 111};
static const uint8_t TAB2[30] = {18, 19, 20, 21, 31, 32, 53, 80, 107, 134, 1, 2, 3, 4, 9, 10, 11, 12, 27, 28, 29, 30, 52, 79, 106, 133, 51, 78, 105, 132};
// CRC bit k = parity of the class 2 bits in mask k (bit i = class 2 bit i+1); full slot: 60 bits
static const uint64_t CRC_MASK[8] = {0x00B79CACC1B5D191ULL, 0x016F3959836BA322ULL, 0x02DE72B306D74644ULL, 0x050B79CACC1B5D19ULL, 0x0A16F3959836BA32ULL, 0x042DE72B306D7464ULL, 0x085BCE5660DAE8C8ULL, 0x0F928B9BBF6CB08FULL};
// frame stealing: 30 class 2 bits, 4 CRC bits
static const uint32_t FS_CRC_MASK[4] = {0x07AC8F59U, 0x08F591EBU, 0x11EB23D6U, 0x23D647ACU};
}  // namespace tetra_speech_tables

// in: 432 descrambled bits of the slot, soft (tetra_demod.hpp) or plain 0 / 1. stolen: first half slot stolen for signalling (only frame 2 decoded).
// out: 274 bits (frame 1 then frame 2). bfi[2]: 1 = bad frame (CRC failure, or stolen).
inline void tetra_speech_decode(const uint8_t* in, bool stolen, uint8_t* out, uint8_t* bfi)
{
  using namespace tetra_speech_tables;
  uint8_t c[432];
  const uint8_t* s;                                    // coded bits of the frame(s) to decode
  if (!stolen) {
    for (int col = 0; col < 18; col++)
      for (int l = 0; l < 24; l++) c[l * 18 + col] = in[col * 24 + l];
    s = c;
  } else {
    for (int i = 0; i < 216; i++) c[i] = in[216 + (101 * (i + 1)) % 216];
    s = c;
  }
  const int n0 = stolen ? 51 : 102, n1 = stolen ? 56 : 112, n2 = stolen ? 30 : 60, ncrc = stolen ? 4 : 8;
  const int steps = n1 + n2 + ncrc + 4;
  uint8_t dec[184];

  // Viterbi: state = (u_k-1 .. u_k-4), u_k-1 as bit 3; register (u_k .. u_k-4), u_k as bit 4
  // coded bits of each register value: bit j = parity of reg & G[j], G = {0x1F, 0x1B, 0x15}
  static const uint8_t branch[32] = {0, 7, 3, 4, 5, 2, 6, 1, 3, 4, 0, 7, 6, 1, 5, 2, 7, 0, 4, 3, 2, 5, 1, 6, 4, 3, 7, 0, 1, 6, 2, 5};
  static uint16_t surv[184];
  uint16_t metric[16], next[16];
  for (int st = 0; st < 16; st++) metric[st] = st ? 0x3FFF : 0;
  int pos = n0;
  for (int k = 0; k < steps; k++) {
    uint8_t have;                                       // which coded bits were sent (bit j = c(j+1))
    uint16_t cost[8] = {};                              // by the code's three bits
    if (k < n1) {                                       // class 1: c1, c2 on even positions of the period
      const int p = k & 7;
      have = (p & 1) == 0 ? 3U : 1U;
    } else {                                            // class 2: c1, c2, c3 at positions 0 and 4 (0 if stolen)
      const int p = (k - n1) & 7;
      have = (p == 0 || (!stolen && p == 4)) ? 7U : 3U;
    }
    for (int j = 0; j < 3; j++) if ((have >> j) & 1U) {
      const uint8_t b = s[pos++];
      for (unsigned v = 0; v < 8U; v++) cost[v] = (uint16_t)(cost[v] + tetra_cost(b, (v >> j) & 1U));
    }
    uint16_t sv = 0;
    for (int ns = 0; ns < 16; ns++) {
      const unsigned ps = (ns << 1) & 0xEU, reg = ((ns & 8U) << 1) | ps;
      const uint16_t m0 = metric[ps] + cost[branch[reg]], m1 = metric[ps | 1U] + cost[branch[reg | 1U]];
      if (m1 < m0) { next[ns] = m1; sv |= (uint16_t)(1U << ns); } else next[ns] = m0;
    }
    surv[k] = sv;
    for (int st = 0; st < 16; st++) metric[st] = next[st];
  }
  unsigned st = 0;                                      // tail bits: ends in state 0
  for (int k = steps - 1; k >= 0; k--) {
    dec[k] = (uint8_t)((st >> 3) & 1U);
    st = ((st << 1) & 0xEU) | ((surv[k] >> st) & 1U);
  }

  // CRC over class 2
  bool bad = false;
  const uint8_t* c2 = dec + n1;
  for (int j = 0; j < ncrc; j++) {
    unsigned par = 0;
    for (int i = 0; i < n2; i++)
      if (stolen ? ((FS_CRC_MASK[j] >> i) & 1U) : ((CRC_MASK[j] >> i) & 1U)) par ^= c2[i];
    if (par != c2[n2 + j]) bad = true;
  }

  // reorder into speech frames
  if (!stolen) {
    for (int i = 0; i < 51; i++) { out[TAB0[i] - 1] = s[2 * i] & 1U; out[137 + TAB0[i] - 1] = s[2 * i + 1] & 1U; }
    for (int i = 0; i < 56; i++) { out[TAB1[i] - 1] = dec[2 * i]; out[137 + TAB1[i] - 1] = dec[2 * i + 1]; }
    for (int i = 0; i < 30; i++) { out[TAB2[i] - 1] = c2[2 * i]; out[137 + TAB2[i] - 1] = c2[2 * i + 1]; }
    bfi[0] = bfi[1] = bad;
  } else {
    uint8_t* o = out + 137;
    for (int i = 0; i < 51; i++) o[TAB0[i] - 1] = s[i] & 1U;
    for (int i = 0; i < 56; i++) o[TAB1[i] - 1] = dec[i];
    for (int i = 0; i < 30; i++) o[TAB2[i] - 1] = c2[i];
    for (int i = 0; i < 137; i++) out[i] = 0;
    bfi[0] = 1; bfi[1] = bad;
  }
}

}  // namespace dv
