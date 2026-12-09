// DSP helpers shared by the TETRA receiver (FIR filters, fast sin/cos/atan2/floor, popcount), plus the embedded
// FM demodulator they come from (fixed-size buffers, no heap): 48 kHz complex I/Q -> 24 kHz q15 deviation.
//   front filter (+-20 kHz) -> NCO AFC -> channel filter (12.5 kHz) -> discriminator ->
//   10 kHz low-pass -> symbol timing (energy after RRC per 48 kHz phase) -> cubic interpolation.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cmath>
#include <complex>
#include <cstdint>

namespace dv {

constexpr float HZ_PER_UNIT = 1944.0f / 1362.0f;   // MMDVM: 1 q15 unit of deviation
constexpr float FS_IQ = 48000.0f;
constexpr float PI_F = 3.14159265358979f;

// Small math without libm (on the M4 each libm function drags in several KB).
// popcount without libgcc's call (the Cortex-M4 has no instruction for it)
inline unsigned fast_popcount32(uint32_t v)
{
  v = v - ((v >> 1) & 0x55555555U);
  v = (v & 0x33333333U) + ((v >> 2) & 0x33333333U);
  return (((v + (v >> 4)) & 0x0F0F0F0FU) * 0x01010101U) >> 24;
}
inline unsigned fast_popcount64(uint64_t v) { return fast_popcount32((uint32_t)v) + fast_popcount32((uint32_t)(v >> 32)); }
inline float fabsf_(float x) { return x < 0.0f ? -x : x; }
inline float fast_floor(float x) { const int i = (int)x; return (x < (float)i) ? (float)(i - 1) : (float)i; }
// sin on [-pi, pi] (wrapped otherwise): odd polynomial, max error ~2e-6
inline float fast_sin(float x)
{
  x -= 2.0f * PI_F * fast_floor((x + PI_F) / (2.0f * PI_F));
  if (x > 0.5f * PI_F) x = PI_F - x;
  else if (x < -0.5f * PI_F) x = -PI_F - x;
  const float x2 = x * x;
  return x * (1.0f + x2 * (-1.6666667e-1f + x2 * (8.3333310e-3f + x2 * (-1.9840874e-4f + x2 * 2.7525562e-6f))));
}
inline float fast_cos(float x) { return fast_sin(x + 0.5f * PI_F); }
// atan2: octant reduction + odd polynomial for atan on [0, 1], max error ~1e-5 rad
inline float fast_atan2(float y, float x)
{
  const float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y;
  if (ax == 0.0f && ay == 0.0f) return 0.0f;
  const bool swap = ay > ax;
  const float t = swap ? ax / ay : ay / ax;
  const float t2 = t * t;
  float a = t * (0.99997726f + t2 * (-0.33262347f + t2 * (0.19354346f + t2 * (-0.11643287f + t2 * (0.05265332f + t2 * -0.01172120f)))));
  if (swap) a = 0.5f * PI_F - a;
  if (x < 0.0f) a = PI_F - a;
  return y < 0.0f ? -a : a;
}

template <typename T, int N> struct FirN {
  float h[N];
  T z[N];
  int p = 0;
  T run(T x)
  {
    z[p] = x;
    T acc = T(0);
    int k = p;
    for (int i = 0; i < N; i++) {
      acc += z[k] * h[i];
      k = (k == 0) ? N - 1 : k - 1;
    }
    p = (p + 1) % N;
    return acc;
  }
};

template <int N> void design_lowpass(float (&h)[N], float cutoff, float fs)
{
  const float fc = cutoff / fs;
  float sum = 0.0f;
  for (int i = 0; i < N; i++) {
    const float m = i - (N - 1) / 2.0f;
    const float s = (m == 0.0f) ? 2.0f * fc : fast_sin(2.0f * PI_F * fc * m) / (PI_F * m);
    h[i] = s * (0.54f - 0.46f * fast_cos(2.0f * PI_F * i / (N - 1)));
    sum += h[i];
  }
  for (int i = 0; i < N; i++) h[i] /= sum;
}

template <int N> void design_rrc(float (&h)[N], float a, int sps)
{
  const int span = (N - 1) / 2;
  float sum = 0.0f;
  for (int i = 0; i < N; i++) {
    const float t = (float)(i - span) / sps;
    float v;
    if (fabsf_(t) < 1e-6f) v = 1.0f - a + 4.0f * a / PI_F;
    else if (fabsf_(fabsf_(4.0f * a * t) - 1.0f) < 1e-4f)
      v = a / std::sqrt(2.0f) * ((1.0f + 2.0f / PI_F) * fast_sin(PI_F / (4.0f * a)) + (1.0f - 2.0f / PI_F) * fast_cos(PI_F / (4.0f * a)));
    else v = (fast_sin(PI_F * t * (1.0f - a)) + 4.0f * a * t * fast_cos(PI_F * t * (1.0f + a))) / (PI_F * t * (1.0f - (4.0f * a * t) * (4.0f * a * t)));
    h[i] = v;
    sum += v;
  }
  for (int i = 0; i < N; i++) h[i] /= sum;
}

class FmDemod {
public:
  // symbol_rate: 4800 (D-Star, DMR, YSF, P25) or 2400 (NXDN48)
  void init(unsigned symbol_rate)
  {
    design_lowpass(m_front.h, 20000.0f, FS_IQ);
    design_lowpass(m_chan.h, 6250.0f, FS_IQ);
    design_lowpass(m_dec.h, 10000.0f, FS_IQ);
    m_sps = (unsigned)(FS_IQ / symbol_rate + 0.5f);
    design_rrc(m_mf.h, 0.2f, (int)m_sps);
    reset();
  }
  // call when a carrier appears (squelch opens): fast AFC and timing acquisition again
  void reset()
  {
    m_n = 0;
    m_since = 0;
    for (auto& e : m_energy) e = 0.0f;
  }
  // in: n complex samples at 48 kHz; out: up to n/2 + 1 samples at 24 kHz. Returns the count.
  unsigned run(const std::complex<float>* in, unsigned n, int16_t* out)
  {
    unsigned o = 0;
    for (unsigned i = 0; i < n; i++) {
      m_nco -= 2.0f * PI_F * m_dc / FS_IQ;
      if (m_nco < -PI_F) m_nco += 2.0f * PI_F;
      if (m_nco > PI_F) m_nco -= 2.0f * PI_F;
      const std::complex<float> x = m_front.run(in[i]) * std::complex<float>(fast_cos(m_nco), fast_sin(m_nco));
      const std::complex<float> y = m_chan.run(x);
      const std::complex<float> dp = y * std::conj(m_prev);
      const float hz = fast_atan2(dp.imag(), dp.real()) * FS_IQ / (2.0f * PI_F);
      m_prev = y;
      m_dc += (m_n < FAST ? ALPHA_FAST : ALPHA_SLOW) * hz;
      if (m_n < FAST) m_n++;
      const float v = m_dec.run(hz);

      m_hist[m_count & 7U] = v;
      const unsigned ph = m_count % m_sps;
      const float b = m_mf.run(v);
      m_energy[ph] += (b * b - m_energy[ph]) * (m_n < FAST ? 0.01f : 0.001f);
      if (++m_since >= (m_n < FAST ? 2400U : 24000U) && ph == 0U) {
        m_since = 0;
        unsigned best = 0;
        for (unsigned k = 1; k < m_sps; k++) if (m_energy[k] > m_energy[best]) best = k;
        const float em = m_energy[(best + m_sps - 1U) % m_sps], e0 = m_energy[best], ep = m_energy[(best + 1U) % m_sps];
        const float den = em - 2.0f * e0 + ep;
        const float centre = (float)best + ((den < 0.0f) ? 0.5f * (em - ep) / den : 0.0f);
        float target = -centre - 2.0f * fast_floor(-centre / 2.0f);
        if (target < 0.0f) target += 2.0f;
        float d = target - m_mu;
        d -= 2.0f * fast_floor(d / 2.0f + 0.5f);
        if (m_n >= FAST && fabsf_(d) < 0.4f) d = d > 0.1f ? 0.1f : (d < -0.1f ? -0.1f : d);
        m_mu += d;
      }
      if (m_count & 1U) {
        if (m_mu >= 3.0f) m_mu -= 2.0f;
        if (m_mu < -1.0f) m_mu += 2.0f;
        const float t = (float)m_count - 3.0f - m_mu;
        const float fi = fast_floor(t);
        const unsigned i0 = (unsigned)fi;
        const float xx = t - fi;
        const float p0 = m_hist[(i0 - 1U) & 7U], p1 = m_hist[i0 & 7U], p2 = m_hist[(i0 + 1U) & 7U], p3 = m_hist[(i0 + 2U) & 7U];
        const float val = p1 + 0.5f * xx * (p2 - p0 + xx * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + xx * (3.0f * (p1 - p2) + p3 - p0)));
        float q = val / HZ_PER_UNIT;
        q = q > 32767.0f ? 32767.0f : (q < -32768.0f ? -32768.0f : q);
        out[o++] = (int16_t)q;
      }
      m_count++;
    }
    return o;
  }
  float offset_hz() const { return m_dc; }

private:
  static constexpr uint32_t FAST = 12000U;            // 250 ms
  static constexpr float ALPHA_FAST = 1.0f / (0.02f * FS_IQ);
  static constexpr float ALPHA_SLOW = 1.0f / (0.5f * FS_IQ);
  static constexpr unsigned MAX_SPS = 20U;
  FirN<std::complex<float>, 33> m_front;
  FirN<std::complex<float>, 63> m_chan;
  FirN<float, 31> m_dec;
  FirN<float, 2 * 4 * MAX_SPS + 1> m_mf;             // RRC, 4 symbols each side
  std::complex<float> m_prev{1.0f, 0.0f};
  float m_dc = 0.0f, m_nco = 0.0f, m_mu = 0.0f;
  float m_energy[MAX_SPS] = {};
  float m_hist[8] = {};
  unsigned m_sps = 10U, m_count = 8U, m_since = 0U;
  uint32_t m_n = 0;
};

}  // namespace dv
