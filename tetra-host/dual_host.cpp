// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of two carriers at once (firmware-dv/common/tetra_dual.hpp): a recording's bits (1 byte per bit) modulated
// on two carriers of one band (3.072 MS/s, 8-bit I/Q, noise), received as the M4 does: the call's carrier and, in TN1,
// the control one. Prints what each side reads against a receiver that never leaves the carrier.
// g++ -O2 -std=c++17 dual_host.cpp ../firmware-dv/common/tetra_tea.c -o dual_host
// Usage: dual_host in.bits offset_hz (control - call) call_tn seconds [clock_ppm] [slots the control is late: 0] [ms of a fade every 4 s]
#include "../firmware-dv/common/tetra_demod.hpp"
#include "../firmware-dv/common/tetra_mac.hpp"
#include "../firmware-dv/common/tetra_speech.hpp"
#include "../firmware-dv/common/tetra_dual.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
using namespace dv;
static const int16_t T0[24] = {55, 122, 244, 424, 666, 965, 1308, 1669, 2019, 2321, 2544, 2663, 2663, 2544, 2321, 2019, 1669, 1308, 965, 666, 424, 244, 122, 55};
static const int16_t T1[32] = {2, -18, -60, -124, -198, -259, -267, -177, 53, 448, 1003, 1677, 2398, 3068, 3585, 3868, 3868, 3585, 3068, 2398, 1677, 1003, 448, 53, -177, -267, -259, -198, -124, -60, -18, 2};
struct Dec1 {
  int16_t z[2 * (24 + 256)] = {};
  void run(const int16_t* in, std::complex<float>* o) {
    std::memmove(z, z + 512, 96); std::memcpy(z + 48, in, 1024);
    for (int m = 0; m < 32; m++) { float r = 0, i = 0; for (int k = 0; k < 32; k++) { r += z[2 * (8 * m + k)] * (float)T1[k]; i += z[2 * (8 * m + k) + 1] * (float)T1[k]; } o[m] = {r / 32768.f, i / 32768.f}; }
  }
};
struct Mod {                              // pi/4-DQPSK, RRC 0.35, at 384 kHz
  const std::vector<uint8_t>& b; std::vector<float> ph; float last = 0; size_t n = 0; double ppm;
  Mod(const std::vector<uint8_t>& bits, double p) : b(bits), ppm(p) { float a = 0; for (size_t i = 0; i + 1 < b.size(); i += 2) { static const float D[4] = {.785398f, 2.356194f, -.785398f, -2.356194f}; a = remainderf(a + D[b[i] * 2 + b[i + 1]], 6.2831853f); ph.push_back(a); } }
  static float rrc(float t) { const float A = .35f, PI = 3.14159265f; if (fabsf(t) < 1e-4f) return 1 - A + 4 * A / PI; if (fabsf(fabsf(4 * A * t) - 1) < 1e-4f) t += 2e-4f; return (sinf(PI * t * (1 - A)) + 4 * A * t * cosf(PI * t * (1 + A))) / (PI * t * (1 - 16 * A * A * t * t)); }
  std::complex<float> next() {
    static std::vector<float> tab; if (tab.empty()) for (int i = 0; i <= 14 * 1024; i++) tab.push_back(rrc((i - 7 * 1024) / 1024.f));
    const double t = n++ * (1 + ppm * 1e-6) * 18000.0 / 384000.0; const long c = (long)t; std::complex<float> y = 0;
    for (long s = c - 6; s <= c + 7; s++) if (s >= 0 && s < (long)ph.size()) { const int k = (int)((t - s + 7) * 1024); if (k >= 0 && k <= 14 * 1024) y += std::polar(tab[k], ph[s]); }
    return y;
  }
};
struct Rx { XlatDecim8 x; Dec1 d; TetraDemod dem; TetraTraffic tr; TetraMac mac; unsigned good = 0, bad = 0, tn1 = 0, setups = 0, blocks = 0, voice_tn = 0; bool all = false;
  static bool sig(void* c, const uint8_t* t, unsigned n, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t h) { Rx* r = (Rx*)c; if (r->all || tn == 1) if (r->mac.block(t, n, tn, fn, mn, h) && tn == 1) r->tn1++; return false; }
  static void res(void* c, const TetraResource& r) { if (r.cmce == CMCE_D_SETUP) ((Rx*)c)->setups++; }
  void init(float hz) { x.configure(T0, hz, 3072000.f); dem.init(); tr.set_signalling(sig, this); mac.set_sink(res, this); }
  void run(const int8_t* iq) { int16_t a[512]; std::complex<float> c[32]; uint8_t s[40]; x.run(iq, 2048, a); d.run(a, c); const unsigned n = dem.run(c, 32, s); blocks++;
    for (unsigned i = 0; i < 2 * n; i++) if (tr.push((s[i / 2] >> (1 - (i & 1))) & 1)) { if (voice_tn && tr.traffic_tn() != voice_tn) continue; uint8_t o[274], e[2]; tetra_speech_decode(tr.traffic(), tr.stolen(), o, e); good += !e[1]; bad += e[1]; } } };
int main(int argc, char** argv)
{
  if (argc < 5) return 1;
  std::vector<uint8_t> bits; { FILE* f = fopen(argv[1], "rb"); uint8_t b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) bits.insert(bits.end(), b, b + n); fclose(f); }
  const float off = atof(argv[2]); const unsigned call_tn = atoi(argv[3]); const double secs = atof(argv[4]), ppm = argc > 5 ? atof(argv[5]) : 0;
  std::vector<uint8_t> late(bits); if (argc > 6) late.insert(late.begin(), 510 * atoi(argv[6]) , 0);
  Mod mv(bits, ppm), mc(late, ppm); std::mt19937 rng(1); std::normal_distribution<float> no(0, 3.f);
  static Rx rv, rc, a, b;                 // references (always on), and the two of the shared receiver
  const float hi = 768000.f, vhz = off > 132000.f ? hi - off : hi, chz = off > 132000.f ? hi : hi + off;   // the higher carrier at the tuned place
  for (Rx* r : {&rv, &rc, &a, &b}) r->init(r == &rv || r == &a ? vhz : chz);
  rv.voice_tn = a.voice_tn = call_tn; rv.all = rc.all = a.all = b.all = true;
  std::complex<float> v0 = 0, c0 = 0; std::complex<double> pv = 1, pc = 1; const double fe = 2300;    // + the tuner's error
  const std::complex<double> sv = std::polar(1.0, 2 * M_PI * (vhz + fe) / 3072000), sc = std::polar(1.0, 2 * M_PI * (chz + fe) / 3072000);
  static int8_t iq[4096]; bool dual = false; unsigned nb = 0, both = 0; unsigned sg0 = 0, sb0 = 0, v1 = 0, v2 = 0, c1 = 0, c2 = 0;
  const unsigned blocks = (unsigned)(secs * 1500), fade = argc > 7 ? atoi(argv[7]) * 3 / 2 : 0;
  for (unsigned k = 0; k < blocks; k++) {
    const float amp = k > 6000 && k % 6000 < fade ? 0.f : 18.f;
    for (int j = 0; j < 256; j++) { const auto v = mv.next(), c = mc.next(); for (int u = 0; u < 8; u++) { const float g = (u + 1) / 8.f; const auto s = (v0 + (v - v0) * g) * amp * std::complex<float>(pv) + (c0 + (c - c0) * g) * amp * std::complex<float>(pc); pv *= sv; pc *= sc; const int i = 2 * (8 * j + u); iq[i] = (int8_t)std::max(-127.f, std::min(127.f, roundf(s.real() + no(rng)))); iq[i + 1] = (int8_t)std::max(-127.f, std::min(127.f, roundf(s.imag() + no(rng)))); } v0 = v; c0 = c; }
    pv /= std::abs(pv); pc /= std::abs(pc);
    rv.run(iq); rc.run(iq);
    if (!dual) { b.run(iq); if (k >= 4500 && b.tr.time_valid()) {   // 3 s on the control carrier, then the call's: its cadence and time
        dual = true; a.dem = b.dem; a.dem.retune(); a.tr = b.tr; a.tr.set_signalling(Rx::sig, &a); a.tr.same_cell(); if (!getenv("OLD")) b.tr.same_cell(true); sg0 = b.mac.crc_good(); sb0 = b.mac.crc_bad(); b.tn1 = 0; b.setups = 0; rc.tn1 = 0; rc.setups = 0; v1 = rv.good; v2 = rv.bad; c1 = a.good; c2 = a.bad; b.blocks = 0; } continue; }
#if !NO_RECOVER
    tetra_dual_keep(b.tr, a.tr); b.tr.set_signalling(Rx::sig, &b);
#endif
    uint32_t tn, pos = b.tr.position(tn); if (!tn) nb++;
    const unsigned p = tetra_dual_plan(tn, pos, call_tn == 1 ? 8U : 0U); both += p == 3;
    if (p & DUAL_VOICE) a.run(iq); else a.tr.skip(24);
    if (p & DUAL_CONTROL) b.run(iq); else b.tr.skip(24);
  }
  (void)c1; (void)c2;
  printf("control %+.0f kHz, voz TN%u, %+.0f ppm: voz TN%u buenas %u malas %u (referencia %u/%u) | control TN1 leídos %u (referencia %u), malas %u, D-SETUP %u (ref %u) | bloques: voz %u control %u ambos %u de %u, sin hora %u\n",
         off / 1e3, call_tn, ppm, call_tn, a.good, a.bad, rv.good - v1, rv.bad - v2, b.tn1, rc.tn1, b.mac.crc_bad() - sb0, b.setups, rc.setups, a.blocks, b.blocks, both, blocks - 4500, nb);
  return 0;
}
