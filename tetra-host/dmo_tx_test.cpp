// Host check of the DMO transmitter planned for the HackRF: dv::TetraDmoTx (layer 2, channel coding) ->
// dv::TetraDmoMod (8-bit I/Q at 2.304 MS/s, fs/4 above the LO) -> back down by fs/4, low-pass, 48 kHz int16 I/Q.
// The file then goes to the receivers: libtetra's (tetra_demod + dmo_oracle dibit) and ours (dmo_host).
//   dmo_tx_test out.cs16 [texto] [src dst mcc mnc]
// Also checks the block coder against the receiver's decoder (CRC, Viterbi) on random blocks.
// Build: g++ -O2 -std=gnu++17 -I../firmware-dv/common dmo_tx_test.cpp -lm -o dmo_tx_test
// SPDX-License-Identifier: GPL-3.0-or-later
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "tetra_dmo_tx.hpp"
#include "tetra_dmo_mod.hpp"

static std::vector<std::vector<uint8_t>> g_slots;   // empty = silent slot
static size_t g_next = 0;

static void on_slot(void*, unsigned n, const uint8_t* s)
{
  if (g_slots.size() <= n) g_slots.resize(n + 1);
  if (s) g_slots[n].assign(s, s + dv::TetraDmoTx::SLOT_BYTES); else g_slots[n].clear();
}
static const uint8_t* next_slot(void*)
{
  if (g_next >= g_slots.size()) { g_next++; return nullptr; }
  const auto& s = g_slots[g_next++];
  return s.empty() ? nullptr : s.data();
}

// the block coder against the receiver's decoder
static int self_test()
{
  int bad = 0;
  uint16_t surv[288];
  for (unsigned K : {120U, 216U, 432U}) {
    const unsigned a = K == 120U ? 11U : K == 216U ? 101U : 103U, n_info = K * 2U / 3U - 20U;
    for (int t = 0; t < 50; t++) {
      uint8_t info[268], t5[432], t4[432], t3[2000], t1[288];
      for (unsigned i = 0; i < n_info; i++) info[i] = (uint8_t)(rand() & 1);
      const uint32_t code = (uint32_t)rand() | 3U;
      static dv::TetraDmoTx enc; enc.encode_block(info, n_info, K, code, t5);
      uint8_t seq[432] = {};
      dv::tetra_descramble(seq, K, code);
      for (unsigned i = 0; i < K; i++) t5[i] ^= seq[i];
      dv::tetra_deinterleave(t5, t4, K, a);
      dv::tetra_depuncture23(t4, t3, K);
      dv::tetra_viterbi1614(t3, n_info + 20U, t1, surv);
      if (!dv::tetra_crc16_ok(t1, n_info + 16U) || memcmp(t1, info, n_info)) bad++;
    }
  }
  printf("coder self test: %s\n", bad ? "FALLA" : "ok");
  return bad;
}

int main(int argc, char** argv)
{
  if (argc < 2) { fprintf(stderr, "uso: %s out.cs16 [texto] [src dst mcc mnc]\n", argv[0]); return 1; }
  if (self_test()) return 1;
  const char* text = argc > 2 ? argv[2] : "Hola desde el HackRF: prueba de SDS en modo directo TETRA.";
  dv::TetraDmoTx::Params p;
  p.src = argc > 3 ? (uint32_t)atoi(argv[3]) : 1001;
  p.dst = argc > 4 ? (uint32_t)atoi(argv[4]) : 9;
  const uint32_t mcc = argc > 5 ? (uint32_t)atoi(argv[5]) : 901, mnc = argc > 6 ? (uint32_t)atoi(argv[6]) : 9999;
  p.mni = (mcc << 14) | mnc;
  static dv::TetraDmoTx tx;
  // two frames of nothing, the text, a status 12 frames later
  unsigned n = tx.send_text(p, text, on_slot, nullptr);
  if (!n) { fprintf(stderr, "texto demasiado largo\n"); return 1; }
  printf("texto: %u slots\n", n);
  std::vector<std::vector<uint8_t>> all(8);
  all.insert(all.end(), g_slots.begin(), g_slots.end());
  g_slots.clear();
  all.resize(all.size() + 48);
  n = tx.send_status(p, 0x8005, on_slot, nullptr);
  printf("estado: %u slots\n", n);
  all.insert(all.end(), g_slots.begin(), g_slots.end());
  all.resize(all.size() + 72);
  g_slots = all;

  // modulate, then down by fs/4 and decimate by 48 with a windowed sinc (cut-off 14 kHz)
  dv::TetraDmoMod mod;
  mod.set_source(next_slot, nullptr);
  const unsigned total = (unsigned)g_slots.size() * 255U * 128U;
  std::vector<int8_t> iq(2U * total);
  mod.run(iq.data(), total);
  const int NT = 48 * 12 + 1;
  std::vector<float> h(NT);
  for (int i = 0; i < NT; i++) {
    const double t = i - (NT - 1) / 2.0, x = 2.0 * 14000.0 / 2304000.0 * t;
    h[i] = (float)((t == 0 ? 1.0 : sin(M_PI * x) / (M_PI * x)) * (0.42 - 0.5 * cos(2 * M_PI * i / (NT - 1)) + 0.08 * cos(4 * M_PI * i / (NT - 1))));
  }
  { double sum = 0; for (float v : h) sum += v; for (float& v : h) v = (float)(v / sum); }
  FILE* f = fopen(argv[1], "wb");
  if (!f) { perror(argv[1]); return 1; }
  double peak = 0;
  std::vector<int16_t> out;
  for (unsigned o = 0; o + NT < total; o += 48) {
    double re = 0, im = 0;
    for (int k = 0; k < NT; k++) {
      const unsigned j = o + (unsigned)k;
      double r = iq[2 * j], q = iq[2 * j + 1], yr, yi;
      switch (j & 3U) { case 0: yr = r; yi = q; break; case 1: yr = q; yi = -r; break; case 2: yr = -r; yi = -q; break; default: yr = -q; yi = r; break; }
      re += h[k] * yr; im += h[k] * yi;
    }
    out.push_back((int16_t)lrint(re * 80.0)); out.push_back((int16_t)lrint(im * 80.0));
    peak = fmax(peak, fabs(re * 80.0));
  }
  fwrite(out.data(), 2, out.size(), f);
  fclose(f);
  printf("%s: %.1f s a 48 kHz, pico %.0f\n", argv[1], out.size() / 2 / 48000.0, peak);
  return 0;
}
