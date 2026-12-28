// Host bench of the direct mode receiver (dv::TetraBurstDemod, dv::TetraDmo, speech channel decoder) on a signal of
// libtetra's generator with noise (Es/N0, dB) and fading (Rayleigh, Hz) added: CRCs and speech timeslots like the clean one's.
//   ../ref/libtetra/build-tools/tetra_dmo_gen -m direct -n 60 -r 48000 direct.cs16
// SPDX-License-Identifier: GPL-3.0-or-later
// g++ -O2 -std=gnu++17 -I../firmware-dv/common dmo_bench.cpp -o dmo_bench   Usage: dmo_bench in.cs16 dB[:Hz] ...
#include "tetra_burst_demod.hpp"
#include "tetra_dmo.hpp"
#include "tetra_speech.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>
using namespace dv;
typedef std::complex<float> C;
struct R { unsigned crc = 0, bad = 0, sp = 0, right = 0, wrong = 0, bursts = 0, ev[8] = {}; std::map<long, std::string> f; };
static TetraDmo* dmo; static R* cur;
static void burst(void*, const TetraBurst& b) {
  if (!dmo->push(b)) return;
  uint8_t o[274], e[2]; tetra_speech_decode(dmo->traffic(), dmo->stolen(), o, e); if (e[1]) return;
  std::string k; for (int j = 0; j < 56; j++) k += (char)('0' + o[137 + tetra_speech_tables::TAB1[j] - 1]); for (int j = 0; j < 30; j++) k += (char)('0' + o[137 + tetra_speech_tables::TAB2[j] - 1]);
  cur->sp++; cur->f[lround(b.slot_sample / 680.0)] = k;
}
static void event(void*, const TetraDmoEvent& e) { cur->ev[e.type & 7]++; }
static R run(const std::vector<C>& x) {
  R r; cur = &r; dmo = new TetraDmo(); auto* d = new TetraBurstDemod(); d->init(); d->set_sink(burst, nullptr); dmo->init(); dmo->set_events(event, nullptr);
  for (size_t i = 0; i + 480 <= x.size(); i += 480) d->run(&x[i], 480);
  r.crc = dmo->crc_good(); r.bad = dmo->crc_bad(); r.bursts = d->bursts(); delete d; delete dmo; return r;
}
int main(int c, char** v) {
  std::vector<C> x; { FILE* f = fopen(v[1], "rb"); int16_t b[2]; while (fread(b, 2, 2, f) == 2) x.push_back({b[0] / 32768.f, b[1] / 32768.f}); fclose(f); }
  double p = 0; size_t np = 0; for (auto& s : x) if (std::norm(s) > 1e-3) { p += std::norm(s); np++; } p /= np;     // of the bursts
  const R ref = run(x); printf("limpia: %.0f s, rafagas %u, CRC %u, voz %u, eventos", x.size() / 48000., ref.bursts, ref.crc, ref.sp); for (int e = 1; e < 8; e++) printf(" %u", ref.ev[e]); printf("\n");
  for (int k = 2; k < c; k++) { const double db = atof(v[k]); const char* q = strchr(v[k], ':'); const double fd = q ? atof(q + 1) : 0; R s; const int N = 4;
    for (int seed = 1; seed <= N; seed++) { std::mt19937 g(seed); std::normal_distribution<float> no(0, sqrt(p * 48. / 18. / pow(10, db / 10) / 2)); std::uniform_real_distribution<double> u(0, 2 * M_PI); double a[16], ph[16]; for (int i = 0; i < 16; i++) { a[i] = cos(u(g)) * fd * 2 * M_PI / 48000; ph[i] = u(g); }
      std::vector<C> y(x); C h = 1; for (size_t i = 0; i < y.size(); i++) { if (fd && i % 16 == 0) { h = 0; for (int j = 0; j < 16; j++) h += std::polar(.25f, (float)remainder(ph[j] + a[j] * i, 2 * M_PI)); } y[i] = y[i] * h + C(no(g), no(g)); }
      R r = run(y); s.crc += r.crc; s.bad += r.bad; s.bursts += r.bursts; for (int e = 0; e < 8; e++) s.ev[e] += r.ev[e];
      for (auto& t : r.f) { bool ok = false; for (long z = t.first - 1; z <= t.first + 1; z++) { auto it = ref.f.find(z); ok |= it != ref.f.end() && it->second == t.second; } ok ? s.right++ : s.wrong++; } }
    printf("%-7s rafagas %3.0f%% CRC %3.0f%% (malos %4u) voz %3.0f%% (distintas %u) eventos", v[k], 100. * s.bursts / N / ref.bursts, 100. * s.crc / N / ref.crc, s.bad, 100. * s.right / N / (ref.sp ? ref.sp : 1), s.wrong); for (int e = 1; e < 8; e++) printf(" %.1f", s.ev[e] / (double)N); printf("\n"); }
}
