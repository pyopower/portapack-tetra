// TETRA pi/4-DQPSK demodulator for the PortaPack M4 (no heap, no libm), also built on the host to validate it
// against real HackRF captures with tetra-kit's decoder.
//   48 kHz complex I/Q -> NCO (decision-directed AFC, hops of 4500 Hz until training sequences show up) ->
//   root-raised-cosine 0.35 matched filter -> Gardner timing recovery with cubic interpolation (2 samples/symbol) ->
//   differential detection -> dibits (EN 300 392-2: +pi/4 = 00, +3pi/4 = 01, -3pi/4 = 11, -pi/4 = 10).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fm_demod.hpp"   // FirN, fast_sin/cos/atan2, fast_floor

#include <complex>
#include <cstdint>

#ifndef DV_ZERO
#define DV_ZERO = {}   // members that start at 0: empty in the firmware, whose objects are in memory already cleared
#endif

namespace dv {

// A dibit from TetraDemod: its two bits (the first one in bit 1) and how sure each is, 0 to 7: the first one's in bits
// 2..4, the second one's in bits 5..7. A soft bit, as the bursts and the decoders take them: the bit, and that above it
// (<< 1). A plain 0 / 1 is a soft bit too, all of them as sure as each other
inline uint8_t tetra_soft_bit(uint8_t dibit, unsigned second)
{
  return second ? (uint8_t)((dibit & 1U) | (dibit >> 5) << 1) : (uint8_t)(((dibit >> 1) & 1U) | ((dibit >> 1) & 0x0EU));
}

struct Cf { float r, i; };
__attribute__((always_inline)) inline Cf cmul(Cf a, Cf b) { return {a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r}; }
__attribute__((always_inline)) inline Cf cscale(Cf a, float k) { return {a.r * k, a.i * k}; }
__attribute__((always_inline)) inline float cnorm(Cf a) { return a.r * a.r + a.i * a.i; }

class TetraDemod {
public:
  static constexpr float SYMBOL_RATE = 18000.0f;
  static constexpr float SPS = FS_IQ / SYMBOL_RATE;   // 2.667 input samples per symbol

  void init()
  {
    // RRC 0.35 sampled at 48 kHz (fractional samples per symbol), +-5 symbols, sum 1: the first half and the centre
    static const float H[(N_MF + 1) / 2] = {
      3.434752580e-03f, 1.193400705e-03f, -4.345615860e-03f, -1.854280825e-03f, 4.978641402e-03f,
      4.278872802e-04f, -9.513682686e-03f, 1.064786687e-03f, 2.442342974e-02f, 9.605011903e-03f,
      -5.051961169e-02f, -6.001342461e-02f, 7.732125372e-02f, 2.990429997e-01f, 4.095086455e-01f
    };
    for (int i = 0; i < N_MF; i++) m_h[i] = H[i < N_MF / 2 ? i : N_MF - 1 - i];
    reset();
  }

  void reset()
  {
    m_rot = Cf{1.0f, 0.0f}; m_n = 0; m_hop = 0; m_win_sym = 0; m_win_tr = 0; m_bad = 0; m_locked = false;   // m_freq kept: the receiver's error is the same on every channel
    m_next = 4.0f; m_step = 0.5f * SPS; m_half = 0; m_pow = 1e-6f; m_peak = 1e-6f;
  }

  // another frequency: its level and lock are judged afresh (a weaker carrier than the last one was taken for none, the
  // AFC and the hops stopped until the old peak had decayed, a minute or more). The AFC starts from the offset of the
  // last locked carrier, trusted for three windows before hopping, and the symbol clock from its nominal rate: noise
  // takes both far away, and a good carrier needed seconds to bring the clock back
  void retune()
  {
    if (m_good_freq != 0.0f) { m_freq = m_good_freq; m_tol = 3U; }
    m_step = 0.5f * SPS; m_hop = 0;
    m_inpow = m_peak = 1e-6f; m_present = false;
    m_win_sym = 0; m_win_tr = 0; m_bad = 0; m_locked = false;
  }

  // in: n complex samples at 48 kHz; out: one dibit per symbol, soft (tetra_soft_bit) (up to n / 2.6 + 2). Returns the count.
  // Plain float arithmetic (Cf with forced inlining): at -Os, std::complex operators become function calls.
  __attribute__((optimize("O2"))) unsigned run(const std::complex<float>* in_c, unsigned n, uint8_t* out)
  {
    const float* in = reinterpret_cast<const float*>(in_c);
    unsigned o = 0;
    // NCO as a rotating phasor: the step is fixed within a call (the AFC moves slowly); renormalised once a call
    const float w = -2.0f * PI_F * m_freq / FS_IQ;
    const Cf step{fast_cos(w), fast_sin(w)};
    m_rot = cscale(m_rot, 1.5f - 0.5f * cnorm(m_rot));
    for (unsigned i = 0; i < n; i++) {
      const Cf xin = cmul(Cf{in[2 * i], in[2 * i + 1]}, m_rot);
      m_rot = cmul(m_rot, step);
      const Cf y = mf_run(xin);

      if (m_n < FAST) m_n++;
      m_pow += (cnorm(y) - m_pow) * 0.0005f;
      // carrier presence (secondary carriers may stop in unused slots), from the power before the matched filter
      // (independent of the tuning error): against a slowly decaying peak
      m_inpow += (cnorm(xin) - m_inpow) * 0.0005f;
      m_peak = m_inpow > m_peak ? m_inpow : m_peak * 0.999999f;
      m_present = m_inpow > 0.1f * m_peak;

      m_hist[m_count & 7U] = y;
      m_count++;

      // interpolate every half symbol once the 4 neighbours of m_next are in the history
      while (m_next + 2.0f <= (float)(m_count - 1U)) {
        const float fi = fast_floor(m_next);
        const unsigned i0 = (unsigned)fi;
        const float x = m_next - fi;
        const Cf p0 = m_hist[(i0 - 1U) & 7U], p1 = m_hist[i0 & 7U], p2 = m_hist[(i0 + 1U) & 7U], p3 = m_hist[(i0 + 2U) & 7U];
        // cubic (Catmull-Rom) interpolation, per component
        const float sr = p1.r + 0.5f * x * (p2.r - p0.r + x * (2.0f * p0.r - 5.0f * p1.r + 4.0f * p2.r - p3.r + x * (3.0f * (p1.r - p2.r) + p3.r - p0.r)));
        const float si = p1.i + 0.5f * x * (p2.i - p0.i + x * (2.0f * p0.i - 5.0f * p1.i + 4.0f * p2.i - p3.i + x * (3.0f * (p1.i - p2.i) + p3.i - p0.i)));
        const Cf s{sr, si};
        m_next += m_step;
        if (m_half) {             // mid point between two symbols
          m_mid = s;
          m_half = 0;
          continue;
        }
        m_half = 1;
        // Gardner timing error Re{(s - prev) * conj(mid)}, normalised by the power
        float e = -((s.r - m_sym.r) * m_mid.r + (s.i - m_sym.i) * m_mid.i) / (m_pow + 1e-12f);
        e = e > 1.0f ? 1.0f : (e < -1.0f ? -1.0f : e);   // bounded: never step outside the 8-sample history
        m_next += GARDNER_P * e;
        m_step += GARDNER_I * e;
        // both clocks are within some 50 ppm: 0.1 % is plenty
        if (m_step < 0.4995f * SPS) m_step = 0.4995f * SPS;
        if (m_step > 0.5005f * SPS) m_step = 0.5005f * SPS;

        // differential detection d = s * conj(prev)
        const float dr = s.r * m_sym.r + s.i * m_sym.i, di = s.i * m_sym.r - s.r * m_sym.i;
        m_sym = s;
        uint8_t dibit;
        float ref;
        if (dr >= 0.0f) { if (di >= 0.0f) { dibit = 0; ref = 0.25f * PI_F; } else { dibit = 2; ref = -0.25f * PI_F; } }
        else { if (di >= 0.0f) { dibit = 1; ref = 0.75f * PI_F; } else { dibit = 3; ref = -0.75f * PI_F; } }
        // each bit is the sign of one component: as sure as that one is far from 0, against the level around
        const float k = SOFT / (m_pow + 1e-12f);
        const int si1 = (int)(fabsf_(di) * k), si0 = (int)(fabsf_(dr) * k);
        out[o++] = (uint8_t)(dibit | (si1 > 7 ? 7 : si1) << 2 | (si0 > 7 ? 7 : si0) << 5);
        check_training(dibit);
        // AFC (decision directed): residual rotation per symbol. Pull-in +-2250 Hz around each multiple of
        // 4500 Hz (a quarter turn per symbol looks like no error); check_training() hops between them.
        const float r = fast_atan2(di, dr) - ref;
        m_phase_err += (fabsf_(r) - m_phase_err) * 0.002f;
        if (m_present) {
          m_freq += r * (SYMBOL_RATE / (2.0f * PI_F)) * (m_n < FAST ? 0.002f : 0.0005f);
        }
      }
      // keep the time base small so the float m_next stays exact (multiple of 8: history alignment)
      if (m_count >= 65536U + 64U) { m_count -= 65536U; m_next -= 65536.0f; }
    }
    return o;
  }

  float offset_hz() const { return m_freq; }
  // training sequences seen (normal / sync bursts) since the last frequency hop
  uint32_t trainings() const { return m_trainings_total; }
  bool locked() const { return m_locked; }
  // mean |phase error| of the decisions, degrees (0 = perfect, ~22.5 = noise)
  float phase_error_deg() const { return m_phase_err * 57.29578f; }
  // manual tuning: fixed frequency correction, no hopping (the decision-directed loop still tracks)
  void hold(bool on, float hz) { m_hold = on; m_freq = hz; }

  // Lock check. The decision-directed AFC is ambiguous by a quarter turn per symbol (4500 Hz), and the coarse
  // estimate is biased by adjacent channels, so lock is judged by the downlink training sequences (one per
  // 255-symbol burst). Without any for 150 ms, hop the frequency by -+4500 Hz around the coarse value.
  void check_training(uint8_t dibit)
  {
    m_sr = (m_sr << 2) | dibit;
    const uint32_t t22 = (uint32_t)(m_sr & 0x3FFFFFU);
    const uint64_t t38 = m_sr & 0x3FFFFFFFFFULL;
    if (fast_popcount32(t22 ^ N_TRAIN) <= 2 || fast_popcount32(t22 ^ P_TRAIN) <= 2 ||
        fast_popcount64(t38 ^ Y_TRAIN) <= 3) {
      m_win_tr++;
      m_trainings_total++;
    }
    if (!m_present) { m_win_sym = 0; m_win_tr = 0; return; }   // no carrier: nothing to judge
    if (++m_win_sym < 2700U) return;                          // windows of 150 ms (~10 bursts)
    // locked: >= 4 training sequences in the window (random matches: ~0.3 per window)
    const bool good = m_win_tr >= 4U;
    m_win_sym = 0; m_win_tr = 0;
    if (good) { m_locked = true; m_bad = 0; m_good_freq = m_freq; return; }
    if (m_hold || ++m_bad < (m_locked ? 4U : m_tol)) return;              // once locked, ride through fades of ~0.5 s
    m_bad = 0; m_locked = false; m_tol = 1U;
    static const float HOP[] = {4500.0f, -9000.0f, 13500.0f, -18000.0f, 9000.0f};   // 0, +4.5, -4.5, +9, -9 kHz
    m_freq += HOP[m_hop];
    m_hop = (m_hop + 1U) % 5U;
  }

private:
  static constexpr int N_MF = 29;
  static constexpr uint32_t N_TRAIN = 0x343A74U;            // normal training sequence 1 (22 bits)
  static constexpr uint32_t P_TRAIN = 0x1E90DEU;            // normal training sequence 2
  static constexpr uint64_t Y_TRAIN = 0x30673A7067ULL;      // synchronisation training sequence (38 bits)
  static constexpr uint32_t FAST = 9600U;          // 200 ms of fast coarse AFC
  static constexpr float SOFT = 9.0f;              // a clean symbol's components are 0.71 of the level: 6
  static constexpr float GARDNER_P = 0.02f;
  static constexpr float GARDNER_I = 0.0002f;
  // matched filter: symmetric taps, delay line stored twice so the window is contiguous (no wrap per tap)
  float m_h[N_MF] DV_ZERO;
  Cf m_z[2 * N_MF] DV_ZERO;
  int m_zp = 0;
  __attribute__((always_inline)) Cf mf_run(const Cf x)
  {
    m_zp = (m_zp == 0) ? N_MF - 1 : m_zp - 1;
    m_z[m_zp] = x;
    m_z[m_zp + N_MF] = x;
    const Cf* z = m_z + m_zp;                            // z[0] newest .. z[N_MF-1] oldest
    float re = 0.0f, im = 0.0f;
    for (int k = 0; k < N_MF / 2; k++) {
      re += m_h[k] * (z[k].r + z[N_MF - 1 - k].r);
      im += m_h[k] * (z[k].i + z[N_MF - 1 - k].i);
    }
    re += m_h[N_MF / 2] * z[N_MF / 2].r;
    im += m_h[N_MF / 2] * z[N_MF / 2].i;
    return {re, im};
  }
  Cf m_rot{1.0f, 0.0f};
  Cf m_hist[8] DV_ZERO;
  Cf m_sym{1.0f, 0.0f}, m_mid{0.0f, 0.0f};
  float m_good_freq DV_ZERO;                                // the AFC's offset on the last locked carrier (0: none yet)
  float m_freq DV_ZERO, m_next = 4.0f, m_step = 0.5f * SPS, m_pow = 1e-6f, m_inpow = 1e-6f, m_peak = 1e-6f;
  bool m_present DV_ZERO;
  float m_phase_err = 0.4f;
  unsigned m_count = 8U, m_half DV_ZERO;
  uint32_t m_n DV_ZERO;
  uint64_t m_sr DV_ZERO;
  uint32_t m_trainings_total DV_ZERO, m_win_sym DV_ZERO, m_win_tr DV_ZERO, m_bad DV_ZERO, m_hop DV_ZERO, m_tol = 1U;
  bool m_locked DV_ZERO, m_hold DV_ZERO;
};

}  // namespace dv
