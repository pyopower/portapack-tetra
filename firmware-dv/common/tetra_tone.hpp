// The speech for the PortaPack's small speaker, 30 ms at a time at 8 kHz (after the ACELP decoder): three biquads (what
// the speaker cannot give taken out, its weak low end raised, its shrill top lowered), then each talker brought to
// the same level, and peaks held below full scale by the frame's gain (known before it is applied) instead of clipped.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

extern "C" { extern float tetra_tone_eq[15]; }   // b0 b1 b2 a1 a2 of each; in RAM, to be tried by ear over USB

#ifndef DV_ZERO
#define DV_ZERO = {}   // members that start at 0: empty in the firmware, whose objects are in memory already cleared
#endif

namespace dv {

class SpeechTone {
public:
  void talker() { m_n = 0; }                       // someone else, or the same again: the level judged afresh
  void run(int16_t* pcm)
  {
    float e = 0.0f, pk = 1.0f;
    for (int i = 0; i < N; i++) {
      float x = pcm[i];
      for (int k = 0; k < 3; k++) {
        const float* c = tetra_tone_eq + 5 * k;
        const float y = c[0] * x + m_z[k][0];
        m_z[k][0] = c[1] * x - c[3] * y + m_z[k][1];
        m_z[k][1] = c[2] * x - c[4] * y;
        x = y;
      }
      m_x[i] = x;
      e += x * x;
      const float a = x < 0.0f ? -x : x;
      if (a > pk) pk = a;
    }
    e *= 1.0f / N;
    // the talker's level (mean power) from the frames with speech: quickly at first and upwards, slowly down
    if (e > GATE && e > 0.03f * m_lvl * (m_n ? 1.0f : 0.0f)) {
      if (m_n < 255) m_n++;
      const float r = 1.0f / (float)(m_n < 25 ? m_n : 25);
      m_lvl += (e - m_lvl) * (e > m_lvl && r < 0.15f ? 0.15f : r);
      // gain = sqrt(target / level), one Newton step a frame from the last one
      float g2 = TARGET / m_lvl;
      g2 = g2 > MAX2 ? MAX2 : g2 < MIN2 ? MIN2 : g2;
      for (int k = 0; k < (m_n < 4 ? 5 : 1); k++) m_agc = 0.5f * (m_agc + g2 / m_agc);
    }
    const float top = 30000.0f / pk, g = m_agc < top ? m_agc : top;
    float h = m_g < top ? m_g : top;               // from the last frame's gain to this one's
    const float d = (g - h) * (1.0f / N);
    for (int i = 0; i < N; i++) { h += d; pcm[i] = (int16_t)(m_x[i] * h); }
    m_g = g;
  }

private:
  static constexpr int N = 240;
  static constexpr float GATE = 40.0f * 40.0f, TARGET = 5200.0f * 5200.0f;   // -58 and -16 dB of full scale
  static constexpr float MAX2 = 64.0f, MIN2 = 0.09f;                         // +18 .. -10 dB
  float m_z[3][2] DV_ZERO, m_x[N] DV_ZERO;
  float m_lvl DV_ZERO, m_agc = 2.0f, m_g = 2.0f;
  int m_n DV_ZERO;
};

}  // namespace dv
