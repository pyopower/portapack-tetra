// TETRA burst demodulator for direct mode (DMO, EN 300 396-2) on the PortaPack M4 (no heap, no libm), also built
// on the host. DMO carriers are bursty: each transmitter keys up for one slot at a time with its own frequency and
// timing, so the continuous loops of dv::TetraDemod never settle. Here every burst is demodulated on its own:
//   48 kHz complex I/Q -> NCO (the receiver's own offset, learnt from good bursts) -> RRC 0.35 matched filter ->
//   ring buffer -> per window: timing phase and carrier offset estimated together (|sum d^4| over 8 sampling
//   phases, d = differential symbol: d^4 = -1 for every pi/4-DQPSK symbol) -> differential decisions ->
//   training sequence (sync y, normal n / p) under the 4 quarter-turn rotations that a carrier offset of
//   k * 4500 Hz causes -> the burst again on its own span (timing and offset refined) -> the slot's 255 dibits.
// Search: overlapping windows of 1.46 slots until a sync burst turns up. Then the slot grid is known
// (255 symbols per slot; other DM-MSs of the channel follow the master's timing): one window per slot around
// its expected position, skipped when it holds no power, until the channel has been quiet for 4 s.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fm_demod.hpp"   // fast_sin/cos/atan2, fast_floor, fast_popcount, FS_IQ, PI_F
#include "tetra_demod.hpp"   // tetra_soft_bit

#include <complex>
#include <cstdint>
#include <cstring>

namespace dv {

struct TetraBurst {
  enum : uint8_t { DSB = 0, DNB_N = 1, DNB_P = 2 };   // sync burst (y), normal burst with n (SCH/F, TCH) or p (STCH)
  uint8_t type;
  uint8_t train_err;      // bit errors in the training sequence
  uint32_t slot_sample;   // start of the slot: input sample index (since the start, wraps after 24.8 h)
  float slot_frac;        // and the fraction of a sample after it
  float cfo_hz;           // carrier offset of this burst, after the NCO
  float phase_err_deg;    // mean |phase error| of the decisions over the burst
  float power;            // mean power of the burst (matched filter output)
  uint8_t dibits[255];    // the slot, soft (tetra_soft_bit): 17 symbols of guard / ramp, then the burst (EN 300 396-2 9.4.5)
};

class TetraBurstDemod {
public:
  static constexpr float SYMBOL_RATE = 18000.0f;
  static constexpr float SPS = FS_IQ / SYMBOL_RATE;   // 2.667
  static constexpr unsigned RING = 2048U;              // matched filter output kept (power of two, > a search window)

  void init()
  {
    const int span = (N_MF - 1) / 2;
    const float a = 0.35f;
    float sum = 0.0f;
    for (int i = 0; i < N_MF; i++) {
      const float t = (float)(i - span) / SPS;
      float v;
      if (fabsf_(t) < 1e-6f) v = 1.0f - a + 4.0f * a / PI_F;
      else if (fabsf_(fabsf_(4.0f * a * t) - 1.0f) < 1e-4f)
        v = a * 0.70710678f * ((1.0f + 2.0f / PI_F) * fast_sin(PI_F / (4.0f * a)) + (1.0f - 2.0f / PI_F) * fast_cos(PI_F / (4.0f * a)));
      else v = (fast_sin(PI_F * t * (1.0f - a)) + 4.0f * a * t * fast_cos(PI_F * t * (1.0f + a))) / (PI_F * t * (1.0f - (4.0f * a * t) * (4.0f * a * t)));
      m_h[i] = v;
      sum += v;
    }
    for (int i = 0; i < N_MF; i++) m_h[i] /= sum;
    reset();
  }

  // new frequency: search again, keep the receiver's offset
  void reset()
  {
    m_track = false; m_floor = 1e-9f; m_floor_init = 0U; m_env = 0.0f; m_rot = Cf2{1.0f, 0.0f};
    m_due = m_w + ACQ_LEN; m_nosync = 0;
  }

  // the receiver's own frequency error, if known (e.g. from TMO): the NCO starts there
  void set_offset(float hz) { m_freq = hz; }
  float offset_hz() const { return m_freq; }
  bool tracking() const { return m_track; }
  uint32_t bursts() const { return m_bursts; }
  uint32_t windows() const { return m_windows; }
  float noise_floor() const { return m_floor; }

  typedef void (*Sink)(void* ctx, const TetraBurst& b);
  void set_sink(Sink s, void* ctx) { m_sink = s; m_ctx = ctx; }

  // in: n complex samples at 48 kHz. Calls the sink for each burst found (from this thread).
  __attribute__((optimize("O2"))) void run(const std::complex<float>* in_c, unsigned n)
  {
    const float* in = reinterpret_cast<const float*>(in_c);
    const float w = -2.0f * PI_F * m_freq / FS_IQ;
    const Cf2 step{fast_cos(w), fast_sin(w)};
    m_rot = cscale2(m_rot, 1.5f - 0.5f * cnorm2(m_rot));
    for (unsigned i = 0; i < n; i++) {
      const Cf2 x = cmul2(Cf2{in[2 * i], in[2 * i + 1]}, m_rot);
      m_rot = cmul2(m_rot, step);
      const Cf2 y = mf_run(x);
      m_ring[m_w & (RING - 1U)] = y;
      // noise floor: a power envelope over ENV samples, following the quietest stretches (fast down, slow up)
      const float p = cnorm2(y);
      m_env += p - m_envd[m_w & (ENV - 1U)];
      m_envd[m_w & (ENV - 1U)] = p;
      m_w++;
      const float e = m_env * (1.0f / ENV);
      if (m_floor_init < 4096U) { if (++m_floor_init == ENV || e < m_floor) m_floor = e; }
      else if (e < m_floor) m_floor += (e - m_floor) * 0.01f;
      else m_floor *= 1.000005f;                  // doubles in ~3 s of continuous signal
      if ((int32_t)(m_w - m_due) >= 0) {
        if (m_track) track_slot(); else acquire();
      }
    }
  }

private:
  struct Cf2 { float r, i; };
  static __attribute__((always_inline)) Cf2 cmul2(Cf2 a, Cf2 b) { return {a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r}; }
  static __attribute__((always_inline)) Cf2 cscale2(Cf2 a, float k) { return {a.r * k, a.i * k}; }
  static __attribute__((always_inline)) float cnorm2(Cf2 a) { return a.r * a.r + a.i * a.i; }

  static constexpr int N_MF = 29;
  static constexpr unsigned MF_DELAY = 14U;      // matched filter delay, samples
  static constexpr unsigned ENV = 16U;           // power envelope, samples (power of two)
  static constexpr float GATE = 4.0f;            // a window holds a burst: 6 dB above the floor
  static constexpr unsigned SLOT_SYM = 255U;
  static constexpr unsigned BURST_FIRST = 17U, BURST_LAST = 251U;   // slot symbols of the burst
  static constexpr unsigned TRAIN_END = 17U + 125U;   // last symbol of y (burst bits 214..251) and n / p (230..251)
  // search window: 2.35 slots every 1.33 slots: every burst (235 symbols) lies whole in one of them. Longer windows
  // further apart cost less per second than short ones close together (the search ran the M4 flat out)
  static constexpr unsigned ACQ_SYM = 600U;
  static constexpr unsigned ACQ_STEP_SYM = 340U;
  static constexpr uint32_t ACQ_LEN = (uint32_t)(ACQ_SYM * 2.6666667f) + 4U;
  static constexpr uint32_t ACQ_STEP = (uint32_t)(ACQ_STEP_SYM * 2.6666667f);
  static constexpr unsigned MARGIN = 6U;         // tracking: symbols searched either side of the expected slot
  static constexpr unsigned PHASES = 8U;
  static constexpr unsigned MAX_IDLE = 288U;     // empty slots before searching again (4 s)
  static constexpr uint32_t N_TRAIN = 0x343A74U, P_TRAIN = 0x1E90DEU;
  static constexpr uint64_t Y_TRAIN = 0x30673A7067ULL;

  // matched filter output at m_base + t (t in samples, small: the float stays exact)
  Cf2 interp(float t) const
  {
    const float fi = fast_floor(t);
    const uint32_t i0 = m_base + (uint32_t)(int32_t)fi;
    const float x = t - fi;
    const Cf2 p0 = m_ring[(i0 - 1U) & (RING - 1U)], p1 = m_ring[i0 & (RING - 1U)];
    const Cf2 p2 = m_ring[(i0 + 1U) & (RING - 1U)], p3 = m_ring[(i0 + 2U) & (RING - 1U)];
    const float sr = p1.r + 0.5f * x * (p2.r - p0.r + x * (2.0f * p0.r - 5.0f * p1.r + 4.0f * p2.r - p3.r + x * (3.0f * (p1.r - p2.r) + p3.r - p0.r)));
    const float si = p1.i + 0.5f * x * (p2.i - p0.i + x * (2.0f * p0.i - 5.0f * p1.i + 4.0f * p2.i - p3.i + x * (3.0f * (p1.i - p2.i) + p3.i - p0.i)));
    return {sr, si};
  }

  float mean_power(float t0, unsigned nsym) const
  {
    float acc = 0.0f;
    for (unsigned k = 0; k < nsym; k++) acc += cnorm2(m_ring[(m_base + (uint32_t)(int32_t)(t0 + (float)k * SPS)) & (RING - 1U)]);
    return acc / (float)nsym;
  }

  // sum of d^4 / |d|^2 over nsym symbols sampled from t0. sparse: one symbol pair in four (half the work: for the
  // search, where the window is long)
  Cf2 metric(float t0, unsigned nsym, bool sparse = false) const
  {
    Cf2 acc{0.0f, 0.0f}, prev = interp(t0);
    for (unsigned k = 1; k < nsym; k++) {
      if (sparse && (k & 3U) != 1U) {                // pairs (4j, 4j + 1) only
        k = (k | 3U) + 1U;
        if (k + 1U >= nsym) break;
        prev = interp(t0 + (float)k * SPS);
        k++;
      }
      const Cf2 s = interp(t0 + (float)k * SPS);
      const Cf2 d = cmul2(s, Cf2{prev.r, -prev.i});
      prev = s;
      const Cf2 d2 = cmul2(d, d);
      const Cf2 d4 = cmul2(d2, d2);
      const float m = cnorm2(d);
      if (m > 1e-24f) { const float k2 = 1.0f / m; acc.r += d4.r * k2; acc.i += d4.i * k2; }
    }
    return acc;
  }

  // timing phase (samples, within [t0, t0 + SPS)) and carrier offset per symbol over nsym symbols from t0
  void estimate(float t0, unsigned nsym, float& t_best, float& dphi, bool sparse = false) const
  {
    float mags[PHASES]; float best = -1.0f; unsigned bi = 0;
    for (unsigned p = 0; p < PHASES; p++) {
      mags[p] = cnorm2(metric(t0 + (float)p * SPS / PHASES, nsym, sparse));
      if (mags[p] > best) { best = mags[p]; bi = p; }
    }
    const float a = mags[(bi + PHASES - 1U) % PHASES], b = mags[bi], c = mags[(bi + 1U) % PHASES];
    float frac = 0.0f;
    const float den = a - 2.0f * b + c;
    if (den < 0.0f) { frac = 0.5f * (a - c) / den; if (frac > 0.5f) frac = 0.5f; if (frac < -0.5f) frac = -0.5f; }
    t_best = t0 + ((float)bi + frac) * SPS / PHASES;
    const Cf2 m = metric(t_best, nsym, sparse);
    dphi = 0.25f * fast_atan2(-m.i, -m.r);         // +-pi/4 per symbol: +-2250 Hz
  }

  // differential decisions of nsym symbols from t0 (symbol 0 needs the one before it); returns sum |phase error|.
  // soft: with how sure each bit is (tetra_soft_bit), against the level of the whole
  float decide(float t0, unsigned nsym, float dphi, uint8_t* out, bool soft = false) const
  {
    const float ks = soft ? 9.0f / (mean_power(t0, nsym) + 1e-24f) : 0.0f;   // as TetraDemod's
    const Cf2 derot{fast_cos(-dphi), fast_sin(-dphi)};
    Cf2 prev = interp(t0 - SPS);
    float perr = 0.0f;
    for (unsigned k = 0; k < nsym; k++) {
      const Cf2 s = interp(t0 + (float)k * SPS);
      const Cf2 d = cmul2(cmul2(s, Cf2{prev.r, -prev.i}), derot);
      prev = s;
      uint8_t v; float ref;
      if (d.r >= 0.0f) { if (d.i >= 0.0f) { v = 0; ref = 0.25f * PI_F; } else { v = 2; ref = -0.25f * PI_F; } }
      else { if (d.i >= 0.0f) { v = 1; ref = 0.75f * PI_F; } else { v = 3; ref = -0.75f * PI_F; } }
      if (soft) {
        const int s1 = (int)(fabsf_(d.i) * ks), s0 = (int)(fabsf_(d.r) * ks);
        v = (uint8_t)(v | (s1 > 7 ? 7 : s1) << 2 | (s0 > 7 ? 7 : s0) << 5);
      }
      out[k] = v;
      perr += fabsf_(fast_atan2(d.i, d.r) - ref);
    }
    return perr;
  }

  static uint8_t rot(uint8_t d, unsigned r) { static const uint8_t R[4] = {1, 3, 0, 2}; d &= 3U; while (r--) d = R[d]; return d; }
  // a soft one: an odd number of quarter turns, and what was the first bit's limit is the second one's
  static uint8_t rot_soft(uint8_t d, unsigned r)
  {
    const unsigned s1 = (d >> 2) & 7U, s0 = d >> 5;
    return (uint8_t)(rot(d, r) | (r & 1U ? s0 << 2 | s1 << 5 : s1 << 2 | s0 << 5));
  }

  // best training sequence ending at a symbol in [k_lo, k_hi] of dib: its end, type, errors and rotation
  struct Train { int k; uint8_t type, err, rot; };
  static Train find_train(const uint8_t* dib, unsigned n, unsigned k_lo, unsigned k_hi, unsigned max_y = 5U, unsigned max_np = 2U,
                          int only_rot = -1)
  {
    Train t{-1, 0, 99, 0};
    unsigned best = 99U * 38U;                       // errors scaled to 22 * 38
    for (unsigned r = 0; r < 4; r++) {
      if (only_rot >= 0 && r != (unsigned)only_rot) continue;
      uint64_t sr = 0;
      for (unsigned k = 0; k < n && k <= k_hi; k++) {
        sr = (sr << 2) | rot(dib[k], r);
        if (k < k_lo || k < 18U) continue;
        const unsigned ey = fast_popcount64((sr & 0x3FFFFFFFFFULL) ^ Y_TRAIN);
        const unsigned en = fast_popcount32((uint32_t)(sr & 0x3FFFFFU) ^ N_TRAIN);
        const unsigned ep = fast_popcount32((uint32_t)(sr & 0x3FFFFFU) ^ P_TRAIN);
        if (ey <= max_y && ey * 22U < best) { best = ey * 22U; t = Train{(int)k, TetraBurst::DSB, (uint8_t)ey, (uint8_t)r}; }
        if (en <= max_np && en * 38U < best) { best = en * 38U; t = Train{(int)k, TetraBurst::DNB_N, (uint8_t)en, (uint8_t)r}; }
        if (ep <= max_np && ep * 38U < best) { best = ep * 38U; t = Train{(int)k, TetraBurst::DNB_P, (uint8_t)ep, (uint8_t)r}; }
      }
    }
    return t;
  }

  // the burst whose slot starts at t_slot (samples from m_base): refined on its own span and handed out.
  // false if its training sequence is not where expected
  // weak: found with more errors than usual, on the very symbol and with the last burst's rotation
  bool emit(float t_slot, uint8_t want_type, bool weak = false)
  {
    const float t_burst = t_slot + (float)BURST_FIRST * SPS;
    const unsigned nb = BURST_LAST - BURST_FIRST + 1U;
    float tb, dphi;
    estimate(t_burst - 0.5f * SPS, nb, tb, dphi);   // phase within half a symbol either side
    TetraBurst& o = m_out;
    const float perr = decide(tb, nb, dphi, o.dibits + BURST_FIRST, true);
    // training at its place (one symbol either side, the refined timing may have moved by one)
    const Train tr = find_train(o.dibits + BURST_FIRST, nb, TRAIN_END - BURST_FIRST - 1U, TRAIN_END - BURST_FIRST + 1U, weak ? 8U : 5U, weak ? 4U : 2U,
                                weak ? (int)m_last_rot : -1);
    if (tr.k < 0 || tr.type != want_type) return false;
    const int shift = tr.k - (int)(TRAIN_END - BURST_FIRST);
    const float t_slot2 = tb - (float)BURST_FIRST * SPS + (float)shift * SPS;
    if (shift != 0) decide(t_slot2 + (float)BURST_FIRST * SPS, nb, dphi, o.dibits + BURST_FIRST, true);
    for (unsigned k = BURST_FIRST; k <= BURST_LAST; k++) o.dibits[k] = rot_soft(o.dibits[k], tr.rot);
    m_last_rot = tr.rot;
    std::memset(o.dibits, 0, BURST_FIRST);
    std::memset(o.dibits + BURST_LAST + 1U, 0, SLOT_SYM - BURST_LAST - 1U);
    o.type = tr.type;
    o.train_err = tr.err;
    const float ts = t_slot2 - (float)MF_DELAY;   // in input samples
    const float fl = fast_floor(ts);
    o.slot_sample = m_base + (uint32_t)(int32_t)fl;
    o.slot_frac = ts - fl;
    // the decisions needed tr.rot quarter turns forwards: the carrier turned that much less per symbol
    float tot = dphi - (float)tr.rot * 0.5f * PI_F;
    if (tot <= -PI_F) tot += 2.0f * PI_F;
    float hz = tot * SYMBOL_RATE / (2.0f * PI_F);
    o.cfo_hz = hz;
    o.phase_err_deg = perr / (float)nb * 57.29578f;
    o.power = mean_power(t_slot2 + (float)BURST_FIRST * SPS, nb);
    m_last_slot = t_slot2;                          // for the grid
    m_bursts++;
    // the receiver's offset: slowly towards the bursts' (each transmitter has its own error), clean ones only
    // (the first sync burst found moves the NCO all the way: a large offset costs the matched filter's edges)
    // (a large offset also blurs the decisions: then the phase error is no reason to wait)
    const float ahz = hz < 0.0f ? -hz : hz;
    if (!m_track && tr.type == TetraBurst::DSB) m_freq += hz;
    else if (tr.err <= 2U && (o.phase_err_deg < 15.0f || ahz > 1500.0f)) m_freq += hz * (ahz > 1500.0f ? 0.3f : 0.05f);
    if (m_sink) m_sink(m_ctx, o);
    return true;
  }

  // search: a window of 1.5 slots ending now
  void acquire()
  {
    m_due = m_w + ACQ_STEP;
    m_base = m_w - ACQ_LEN;
    m_windows++;
    if (mean_power(2.0f, ACQ_SYM - 2U) < m_floor * GATE) return;
    float t0, dphi;
    estimate(2.0f, ACQ_SYM - 2U, t0, dphi, true);
    static uint8_t dib[ACQ_SYM];
    const unsigned n = ACQ_SYM - 4U;
    decide(t0, n, dphi, dib);
    // the whole burst must be in the window: training end between TRAIN_END and n - (SLOT_SYM - TRAIN_END)
    // only a sync burst starts tracking: its 38-bit sequence rarely shows up by chance, and the normal bursts
    // cannot be descrambled before a sync burst gave the colour code anyway
    const Train tr = find_train(dib, n, TRAIN_END, n - (BURST_LAST + 1U - TRAIN_END));
    if (tr.k < 0 || tr.type != TetraBurst::DSB || tr.err > 4U) { no_sync(); return; }
    const float t_slot = t0 + (float)(tr.k - (int)TRAIN_END) * SPS;
    if (!emit(t_slot, tr.type)) { no_sync(); return; }
    m_nosync = 0;
    // locked on the slot grid: next slot
    m_track = true;
    m_idle = 0;
    m_grid_base = m_base;
    m_grid = m_last_slot + (float)SLOT_SYM * SPS;
    schedule();
  }

  // power but no sync burst for 1.5 s: maybe beyond the matched filter's reach (more than ~6 kHz off): try the
  // NCO 4.5 and 9 kHz either side of where it was
  void no_sync()
  {
    if (++m_nosync < (210U * 112U) / ACQ_STEP_SYM) return;   // 1.3 s of windows
    m_nosync = 0;
    static const float HOP[] = {4500.0f, -9000.0f, 13500.0f, -18000.0f, 9000.0f};   // 0, +4.5, -4.5, +9, -9 kHz
    m_freq += HOP[m_hop];
    m_hop = (m_hop + 1U) % 5U;
  }

  // the window of the next expected slot is complete at grid + (255 + MARGIN) symbols
  void schedule()
  {
    // keep the grid's float small: rebase it on the ring index
    const uint32_t whole = (uint32_t)(int32_t)fast_floor(m_grid);
    m_grid_base += whole;
    m_grid -= (float)whole;
    m_due = m_grid_base + (uint32_t)(m_grid + (float)(SLOT_SYM + MARGIN) * SPS) + 4U;
  }

  void track_slot()
  {
    m_base = m_grid_base;
    m_windows++;
    const float t_exp = m_grid;                     // expected slot start, samples from m_base
    bool got = false;
    if (mean_power(t_exp + (float)BURST_FIRST * SPS, BURST_LAST - BURST_FIRST) >= m_floor * GATE) {
      // window: the burst +- MARGIN symbols
      const unsigned n = BURST_LAST - BURST_FIRST + 1U + 2U * MARGIN;
      const float tw = t_exp + (float)(BURST_FIRST - MARGIN) * SPS;
      float t0, dphi;
      estimate(tw - 0.5f * SPS, n, t0, dphi);
      static uint8_t dib[BURST_LAST - BURST_FIRST + 1U + 2U * MARGIN];
      decide(t0, n, dphi, dib);
      const unsigned k_exp = TRAIN_END - BURST_FIRST + MARGIN;
      // at the expected place first; further off only a near-perfect match (a 22-bit sequence turns up by
      // chance in the data of a burst now and then)
      Train tr = find_train(dib, n, k_exp - 1U, k_exp + 1U);
      if (tr.k < 0) tr = find_train(dib, n, k_exp - MARGIN, k_exp + MARGIN, 3U, 0U);
      // nothing: a weak one, on the very symbol and with the last one's rotation
      const bool weak = tr.k < 0;
      if (weak) tr = find_train(dib, n, k_exp, k_exp, 8U, 4U, (int)m_last_rot);
      if (tr.k >= 0) {
        const float t_slot = t0 - (float)(BURST_FIRST - MARGIN) * SPS + (float)(tr.k - (int)k_exp) * SPS;
        got = emit(t_slot, tr.type, weak);
      }
    }
    if (got) {
      m_idle = 0;
      // the grid follows the bursts slowly (other DM-MSs may be a little off the master's timing)
      m_grid += 0.25f * (m_last_slot - t_exp);
    } else if (++m_idle >= MAX_IDLE) {
      m_track = false;
      m_due = m_w + ACQ_STEP;
      return;
    }
    m_grid += (float)SLOT_SYM * SPS;
    schedule();
  }

  Cf2 mf_run(const Cf2 x)
  {
    m_zp = (m_zp == 0) ? N_MF - 1 : m_zp - 1;
    m_z[m_zp] = x;
    m_z[m_zp + N_MF] = x;
    const Cf2* z = m_z + m_zp;
    float re = 0.0f, im = 0.0f;
    for (int k = 0; k < N_MF / 2; k++) {
      re += m_h[k] * (z[k].r + z[N_MF - 1 - k].r);
      im += m_h[k] * (z[k].i + z[N_MF - 1 - k].i);
    }
    re += m_h[N_MF / 2] * z[N_MF / 2].r;
    im += m_h[N_MF / 2] * z[N_MF / 2].i;
    return {re, im};
  }

  float m_h[N_MF] = {};
  Cf2 m_z[2 * N_MF] = {};
  int m_zp = 0;
  Cf2 m_ring[RING] = {};
  float m_envd[ENV] = {};
  // all zero at start (.bss, not copied from the image): init() sets the rest
  float m_env = 0.0f, m_floor = 0.0f, m_freq = 0.0f, m_grid = 0.0f, m_last_slot = 0.0f;
  Cf2 m_rot{0.0f, 0.0f};
  uint32_t m_base = 0, m_w = 0, m_due = 0, m_grid_base = 0, m_floor_init = 0, m_bursts = 0, m_windows = 0;
  uint16_t m_idle = 0, m_nosync = 0;
  uint8_t m_hop = 0, m_last_rot = 0;
  bool m_track = false;
  TetraBurst m_out = {};
  Sink m_sink = nullptr;
  void* m_ctx = nullptr;
};

}  // namespace dv
