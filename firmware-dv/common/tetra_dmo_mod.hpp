// TETRA pi/4-DQPSK modulator for the DMO transmitter (M4 image PTDT, and the host tests): slots of 255 dibits
// (packed 4 to a byte, as TetraDmoTx makes them) -> 8-bit I/Q at 2.304 MS/s (128 samples a symbol), root raised
// cosine 0.35 over 8 symbols. The signal sits fs/4 (576 kHz) above the tuner's LO: its leakage and image stay out
// of the channel (a multiplication by j^n, no NCO). An empty slot is silence; a burst ramps up in the last symbols
// of its guard and down after its tail.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include "tetra_rrc128.hpp"

namespace dv {

class TetraDmoMod {
public:
  static constexpr unsigned SPS = 128U;
  static constexpr unsigned SLOT_SYM = 255U;
  static constexpr uint32_t FS = 2304000U;
  static constexpr int32_t OFFSET_HZ = (int32_t)FS / 4;

  // the next slot: 64 bytes, or nullptr for silence
  typedef const uint8_t* (*SlotFn)(void* ctx);
  void set_source(SlotFn fn, void* ctx) { m_src = fn; m_ctx = ctx; }
  void set_level(float l) { m_level = l; }

  // n samples (I, Q interleaved)
  __attribute__((optimize("O2"))) void run(int8_t* iq, unsigned n)
  {
    for (unsigned i = 0; i < n; i++) {
      if (m_n == 0U) next_symbol();
      float re = 0.0f, im = 0.0f;
      if (m_active) {
        const float* h = TETRA_RRC128 + m_n;
        for (unsigned m = 0; m < 8U; m++) {
          const Cf s = m_sym[(m_head - m) & 7U];
          const float k = h[m * SPS];
          re += k * s.r; im += k * s.i;
        }
      }
      // up by fs/4: x j^c
      float yr, yi;
      switch (m_c) {
        case 0: yr = re; yi = im; break;
        case 1: yr = -im; yi = re; break;
        case 2: yr = -re; yi = -im; break;
        default: yr = im; yi = -re; break;
      }
      m_c = (m_c + 1U) & 3U;
      iq[2 * i] = sat(yr * m_level);
      iq[2 * i + 1] = sat(yi * m_level);
      if (++m_n == SPS) m_n = 0;
    }
  }

private:
  struct Cf { float r, i; };
  static int8_t sat(float v) { return (int8_t)(v > 127.0f ? 127 : v < -127.0f ? -127 : (int)(v < 0.0f ? v - 0.5f : v + 0.5f)); }

  // per symbol of a slot: 0 before the ramp, the ramp in the guard's last 4 symbols, 1 over the burst
  // (symbols 17..251), down over the last 3
  static float envelope(unsigned k)
  {
    static const float UP[4] = {0.15f, 0.5f, 0.85f, 1.0f};
    static const float DOWN[3] = {0.85f, 0.5f, 0.15f};
    if (k < 13U) return 0.0f;
    if (k < 17U) return UP[k - 13U];
    if (k < 252U) return 1.0f;
    return DOWN[k - 252U];
  }

  void next_symbol()
  {
    if (m_k == 0U) {
      m_slot = m_src ? m_src(m_ctx) : nullptr;
      m_phase = 0;
    }
    float a = 0.0f;
    if (m_slot) {
      const unsigned d = (m_slot[m_k >> 2] >> (6U - 2U * (m_k & 3U))) & 3U;
      static const int8_t DPHI[4] = {1, 3, -1, -3};    // in pi/4: 00 +1, 01 +3, 10 -1, 11 -3
      m_phase = (uint8_t)((m_phase + DPHI[d]) & 7);
      a = envelope(m_k);
    }
    static const float C[8] = {1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f, 0.0f, 0.70710678f};
    m_head = (m_head + 1U) & 7U;
    m_sym[m_head] = Cf{a * C[m_phase], a * C[(m_phase + 6U) & 7U]};   // sin(x) = cos(x - pi/2)
    // filter busy while any of the last 8 symbols has power
    if (a > 0.0f) m_quiet = 0; else if (m_quiet < 8U) m_quiet++;
    m_active = m_quiet < 8U;
    if (++m_k == SLOT_SYM) m_k = 0;
  }

  SlotFn m_src = nullptr;
  void* m_ctx = nullptr;
  const uint8_t* m_slot = nullptr;
  Cf m_sym[8] = {};
  unsigned m_head = 0, m_n = 0, m_k = 0, m_c = 0, m_quiet = 8;
  uint8_t m_phase = 0;
  bool m_active = false;
  float m_level = 90.0f;
};

}  // namespace dv
