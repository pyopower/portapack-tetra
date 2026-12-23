// Two carriers of one TETRA cell at once from the same 3.072 MS/s: the call's, and the control one for its timeslot
// (TN1, where the calls are announced). A cell's carriers have their slots together, so one receiver goes from one to
// the other slot by slot (32 samples at 48 kHz = 12 symbols exactly: a paused demodulator goes on in phase).
//   XlatDecim8   a channel anywhere in the band: complex (translated) 24-tap FIR, decimation by 8, to 384 kHz
//   tetra_dual_plan   which of the two carriers the next block is for
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include "fm_demod.hpp"
#include "tetra_voice.hpp"

namespace dv {

#if defined(__ARM_FEATURE_DSP)
__attribute__((always_inline)) inline uint32_t dx_sxtb16(uint32_t v) { uint32_t r; __asm__("sxtb16 %0, %1" : "=r"(r) : "r"(v)); return r; }
__attribute__((always_inline)) inline uint32_t dx_sxtb16_8(uint32_t v) { uint32_t r; __asm__("sxtb16 %0, %1, ror #8" : "=r"(r) : "r"(v)); return r; }
__attribute__((always_inline)) inline uint32_t dx_sxtb16_16(uint32_t v) { uint32_t r; __asm__("sxtb16 %0, %1, ror #16" : "=r"(r) : "r"(v)); return r; }
__attribute__((always_inline)) inline uint32_t dx_sxtb16_24(uint32_t v) { uint32_t r; __asm__("sxtb16 %0, %1, ror #24" : "=r"(r) : "r"(v)); return r; }
__attribute__((always_inline)) inline uint32_t dx_sadd16(uint32_t a, uint32_t b) { uint32_t r; __asm__("sadd16 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b) : "cc"); return r; }
__attribute__((always_inline)) inline uint32_t dx_ssub16(uint32_t a, uint32_t b) { uint32_t r; __asm__("ssub16 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b) : "cc"); return r; }
__attribute__((always_inline)) inline int32_t dx_smlad(uint32_t a, uint32_t b, int32_t c) { int32_t r; __asm__("smlad %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(c)); return r; }
#else
inline uint32_t dx_pk(int a, int b) { return (uint32_t)(uint16_t)(int16_t)a | (uint32_t)(uint16_t)(int16_t)b << 16; }
inline int dx_b(uint32_t v, unsigned i) { return (int8_t)(v >> (8U * (i & 3U))); }
inline int dx_h(uint32_t v, unsigned i) { return (int16_t)(v >> (16U * i)); }
inline uint32_t dx_sxtb16(uint32_t v) { return dx_pk(dx_b(v, 0), dx_b(v, 2)); }
inline uint32_t dx_sxtb16_8(uint32_t v) { return dx_pk(dx_b(v, 1), dx_b(v, 3)); }
inline uint32_t dx_sxtb16_16(uint32_t v) { return dx_pk(dx_b(v, 2), dx_b(v, 0)); }
inline uint32_t dx_sxtb16_24(uint32_t v) { return dx_pk(dx_b(v, 3), dx_b(v, 1)); }
inline uint32_t dx_sadd16(uint32_t a, uint32_t b) { return dx_pk(dx_h(a, 0) + dx_h(b, 0), dx_h(a, 1) + dx_h(b, 1)); }
inline uint32_t dx_ssub16(uint32_t a, uint32_t b) { return dx_pk(dx_h(a, 0) - dx_h(b, 0), dx_h(a, 1) - dx_h(b, 1)); }
inline int32_t dx_smlad(uint32_t a, uint32_t b, int32_t c) { return c + dx_h(a, 0) * dx_h(b, 0) + dx_h(a, 1) * dx_h(b, 1); }
#endif

class XlatDecim8 {
public:
  // taps: the 24 symmetric ones of the real filter; hz: the channel's centre in the input (fs samples a second)
  void configure(const int16_t* taps, float hz, float fs)
  {
    const float w = 2.0f * PI_F * hz / fs;
    for (int k = 0; k < 12; k++) {
      const float a = w * (11.5f - (float)k);
      m_t[k & ~1][k & 1] = (int16_t)(taps[k] * fast_cos(a));
      m_t[(k & ~1) + 1][k & 1] = (int16_t)(taps[k] * fast_sin(a));
    }
    const float r = -8.0f * w;
    m_sr = fast_cos(r); m_si = fast_sin(r);
    m_r = 1.0f; m_i = 0.0f;
  }
  // n input samples (I, Q int8 pairs, a multiple of 8) -> n / 8 output ones (I, Q int16 pairs)
  __attribute__((optimize("O2"))) void run(const int8_t* in, unsigned n, int16_t* out)
  {
    int8_t edge[2 * 32];
    std::memcpy(edge, m_z, 32);
    std::memcpy(edge + 32, in, 32);
    std::memcpy(m_z, in + 2 * n - 32, 32);
    float r = m_r, i = m_i;
    const float g = 1.5f - 0.5f * (r * r + i * i);         // the phasor kept at length 1
    r *= g; i *= g;
    for (unsigned m = 0; m < n; m += 8) {
      const int8_t* p = m < 16U ? edge + 2 * m : in + 2 * (m - 16U);   // 24 samples, the oldest first
      const int8_t* q = p + 44;
      int32_t re = 0, im = 0, ds = 0;
      const uint32_t* t = reinterpret_cast<const uint32_t*>(m_t);
      for (unsigned k = 0; k < 6; k++, p += 4, q -= 4, t += 2) {
        const uint32_t a = *reinterpret_cast<const uint32_t*>(p), b = *reinterpret_cast<const uint32_t*>(q);
        const uint32_t ar = dx_sxtb16(a), ai = dx_sxtb16_8(a), br = dx_sxtb16_16(b), bi = dx_sxtb16_24(b);
        const uint32_t c = t[0], s = t[1];
        re = dx_smlad(dx_sadd16(ar, br), c, re);
        ds = dx_smlad(dx_ssub16(ai, bi), s, ds);
        im = dx_smlad(dx_sadd16(ai, bi), c, im);
        im = dx_smlad(dx_ssub16(ar, br), s, im);
      }
      const float x = (float)(re - ds) * GAIN, y = (float)im * GAIN;
      out[m / 4] = (int16_t)(x * r - y * i);
      out[m / 4 + 1] = (int16_t)(x * i + y * r);
      const float nr = r * m_sr - i * m_si;
      i = r * m_si + i * m_sr;
      r = nr;
    }
    m_r = r; m_i = i;
  }

private:
  static constexpr float GAIN = 1.0f / 256.0f;             // 128 * the taps' sum (30000) * 1.42 fits 16 bits
  alignas(4) int16_t m_t[12][2] = {};                      // pairs of cosines, then of sines
  alignas(4) int8_t m_z[32] = {};                          // the last 16 samples of the block before
  float m_r = 1.0f, m_i = 0.0f, m_sr = 1.0f, m_si = 0.0f;
};

// before each block: the control carrier's cadence, lost or no longer where its bursts are (samples lost), taken again
// from the call's while that one is seeing its own
inline void tetra_dual_keep(TetraTraffic& control, const TetraTraffic& call)
{
  if ((!control.time_valid() || control.missed() > 1U) && call.time_valid() && !call.missed()) { control = call; control.same_cell(true); }
}

enum : unsigned { DUAL_VOICE = 1, DUAL_CONTROL = 2 };
// What the next block (24 bits) is for, from the control carrier's position (tn 0: not known) and the call's
// timeslots (bit 3 = TN1). Each side starts 48 bits before its slot (the filters fill); a call in TN1 has it whole
inline unsigned tetra_dual_plan(uint32_t tn, uint32_t pos, unsigned call_ts)
{
  if (tn == 0U || (call_ts & 8U)) return DUAL_VOICE;
  if (tn == 1U) return (pos < 504U ? DUAL_CONTROL : 0U) | (pos >= 462U ? DUAL_VOICE : 0U);
  if (tn == 4U) return (pos < 504U ? DUAL_VOICE : 0U) | (pos >= 462U ? DUAL_CONTROL : 0U);
  return DUAL_VOICE;
}

}  // namespace dv
