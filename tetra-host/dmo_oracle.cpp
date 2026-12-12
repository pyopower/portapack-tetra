// Host check of a demodulator on TETRA DMO signals, with libtetra's DMO receiver (ref/libtetra) as the judge:
//   dmo_oracle iq in.cs16      48 kHz int16 I/Q -> dv::TetraDemod -> libtetra DMO
//   dmo_oracle burst in.cs16   48 kHz int16 I/Q -> dv::TetraBurstDemod -> slots placed on the stream -> libtetra
//   dmo_oracle dibit in.dibit  dibits from another demodulator (libtetra tetra_demod -o dibit) -> libtetra DMO
// Prints the blocks passing their CRC, traffic slots and call events. Env: DMO=1 selects the demodulator's DMO
// mode (when it has one), NOISE=<Es/N0 dB> adds white noise, CFO=<Hz> shifts the signal.
// Build (libtetra 34944fd in ref/libtetra, cmake -DTETRA_BUILD_TESTS=OFF -DTETRA_BUILD_TOOLS=ON, build dir build/):
//   g++ -O2 -std=gnu++17 -I../ref/libtetra/include -I../ref/libtetra/build/generated dmo_oracle.cpp \
//       ../ref/libtetra/build/libtetra.a -lm -o dmo_oracle
// Test signals: ref/libtetra/build-tools/tetra_dmo_gen -m direct|rep1a|rep1b|gate|repgate -n 72 -r 48000
//   [-s speech.ser] [-b truth.bits] out.cs16 (TRUTH=truth.bits prints the bit error rate of each burst type)
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../firmware-dv/common/tetra_demod.hpp"
#include "../firmware-dv/common/tetra_burst_demod.hpp"
#include "../firmware-dv/common/tetra_voice.hpp"
extern "C" {
#include <tetra/tetra_dmo.h>
}
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <algorithm>
#include <vector>

static unsigned g_traffic, g_calls, g_sds, g_bad_frames;
static void cb(void*, const struct tetra_event* ev)
{
  switch (ev->type) {
  case TETRA_EV_TRAFFIC: g_traffic++; break;
  case TETRA_EV_CALL: g_calls++; if (getenv("V")) printf("[%02u/%u] CALL type %d dst %u src %u\n", ev->time.fn, ev->time.tn, (int)ev->u.call.what, ev->u.call.dst_ssi, ev->u.call.src_ssi); break;
  case TETRA_EV_SDS: g_sds++; break;
  default: break;
  }
}

static struct tetra_dmo_rx* g_rx;
static unsigned long long g_pos_arr[510];
unsigned long long* g_pos = g_pos_arr;
static long long g_out = 0;                 // symbols pushed so far
static unsigned g_bursts[3], g_lcg = 12345;
static FILE* g_dump;
static void push(const uint8_t* d, unsigned n) { tetra_dmo_push_dibits(g_rx, d, n); if (g_dump) fwrite(d, 1, n, g_dump); }
static void burst_sink(void*, const dv::TetraBurst& b)
{
  g_bursts[b.type]++;
  static std::vector<uint8_t> truth; static bool tload = false;
  static unsigned long long berr[3], bn[3]; unsigned long long* pos_err = g_pos;
  if (!tload) { tload = true; if (const char* t = getenv("TRUTH")) { FILE* tf = fopen(t, "rb"); int ch; while ((ch = fgetc(tf)) != EOF) truth.push_back((uint8_t)ch); fclose(tf); } }
  if (!truth.empty()) {
    const double sym = ((double)b.slot_sample + b.slot_frac) / (double)dv::TetraBurstDemod::SPS;
    const long long slot = llround(sym / 255.0);
    if ((slot + 1) * 510 <= (long long)truth.size()) {
      unsigned e = 0;
      for (int bit = 34; bit < 504; bit++) { const int v = (b.dibits[bit / 2] >> (1 - bit % 2)) & 1; if (v != truth[slot * 510 + bit]) { e++; pos_err[bit]++; } }
      berr[b.type] += e; bn[b.type] += 470;
      if (getenv("VT")) printf("slot %lld type %d off %.2f bit errors %u\n", slot, b.type, sym - slot * 255.0, e);
    }
    static unsigned cnt; if (++cnt % 500 == 0 || getenv("VT")) { for (int t = 0; t < 3; t++) if (bn[t]) printf("BER tipo %d: %.4f\n", t, (double)berr[t] / bn[t]); }
  }
  if (b.type == dv::TetraBurst::DSB) {      // our own check of SCH/S (same coding as the BSCH)
    static uint8_t seq[120]; static bool init = false;
    if (!init) { dv::tetra_descramble(seq, 120, 3U); init = true; }
    uint8_t a[120], bb[120], c[320], d[80]; static uint16_t surv[80];
    for (int i = 0; i < 120; i++) { const int bit = 34 + 94 + i; a[i] = ((b.dibits[bit / 2] >> (1 - bit % 2)) & 1) ^ seq[i]; }
    dv::tetra_deinterleave(a, bb, 120, 11); dv::tetra_depuncture23(bb, c, 120); dv::tetra_viterbi1614(c, 80, d, surv);
    static unsigned ok, tot; tot++; if (dv::tetra_crc16_ok(d, 76)) ok++;
    if (getenv("VS")) printf("SCH/S %u/%u err %u perr %.1f cfo %+.0f\n", ok, tot, b.train_err, b.phase_err_deg, b.cfo_hz);
  }
  const long long idx = llround(((double)b.slot_sample + b.slot_frac) / (double)dv::TetraBurstDemod::SPS);
  if (getenv("VB")) printf("burst %d err %u slot %lld cfo %+.0f perr %.1f\n", b.type, b.train_err, idx, b.cfo_hz, b.phase_err_deg);
  uint8_t fill[256];
  while (g_out < idx) {                     // the gap: noise-like dibits
    const unsigned n = (unsigned)std::min<long long>(256, idx - g_out);
    for (unsigned i = 0; i < n; i++) { g_lcg = g_lcg * 1103515245u + 12345u; fill[i] = (g_lcg >> 16) & 3U; }
    push(fill, n); g_out += n;
  }
  const long long skip = g_out - idx;       // overlap with the previous slot (timing jitter)
  if (skip >= 0 && skip < 255) { push(b.dibits + skip, 255 - skip); g_out = idx + 255; }
}

int main(int argc, char** argv)
{
  if (argc < 3) { fprintf(stderr, "uso: %s iq|dibit fichero\n", argv[0]); return 1; }
  FILE* f = fopen(argv[2], "rb"); if (!f) { perror(argv[2]); return 1; }
  static struct tetra_dmo_rx rx;
  struct tetra_rx_config cfg; memset(&cfg, 0, sizeof(cfg));
  cfg.cb = cb; cfg.promiscuous = true;
  tetra_dmo_init(&rx, &cfg);
  g_rx = &rx;
  if (getenv("DUMP")) g_dump = fopen(getenv("DUMP"), "wb");
  const bool burst = !strcmp(argv[1], "burst");
  static dv::TetraBurstDemod bd; bd.init(); bd.set_sink(burst_sink, nullptr);
  size_t nsym = 0;
  if (!strcmp(argv[1], "dibit")) {
    static uint8_t buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) { tetra_dmo_push_dibits(&rx, buf, n); nsym += n; }
  } else {
    static dv::TetraDemod d; d.init();
    const char* noise = getenv("NOISE"); const char* cfo = getenv("CFO");
    std::mt19937 rng(1); std::normal_distribution<float> g(0.0f, 1.0f);
    // the generator's peak is half of full scale; Es/N0 against the mean power of the bursts, measured on the go
    float sigma = 0.0f, ph = 0.0f; const float w = cfo ? 2.0f * (float)M_PI * (float)atof(cfo) / 48000.0f : 0.0f;
    double pw = 0.0; size_t pn = 0;
    int16_t raw[960]; std::complex<float> buf[480]; uint8_t sym[400];
    size_t n;
    while ((n = fread(raw, 4, 480, f)) > 0) {
      for (size_t i = 0; i < n; i++) {
        std::complex<float> x(raw[2 * i] / 32768.0f, raw[2 * i + 1] / 32768.0f);
        const float p = std::norm(x);
        if (p > 1e-4f) { pw += p; pn++; }
        if (w != 0.0f) { x *= std::complex<float>(cosf(ph), sinf(ph)); ph += w; if (ph > (float)M_PI) ph -= 2.0f * (float)M_PI; }
        if (noise && pn > 1000) {
          // noise power per sample = Es / (Es/N0) * (fs / symbol rate)... per complex sample at 48 kHz:
          // N0 = Es / snr, Es = P * (48000 / 18000), noise variance per sample = N0 * 48000 / 48000 (white, full band)
          const float snr = powf(10.0f, (float)atof(noise) / 10.0f);
          sigma = sqrtf((float)(pw / pn) * (48000.0f / 18000.0f) / snr / 2.0f);
          x += std::complex<float>(sigma * g(rng), sigma * g(rng));
        }
        buf[i] = x;
      }
      if (burst) { bd.run(buf, (unsigned)n); nsym += n * 18000 / 48000; continue; }
      const unsigned k = d.run(buf, (unsigned)n, sym);
      tetra_dmo_push_dibits(&rx, sym, k);
      nsym += k;
    }
  }
  if (getenv("POS")) { extern unsigned long long* g_pos; for (int i = 34; i < 504; i += 10) { unsigned long long t = 0; for (int j = 0; j < 10; j++) t += g_pos[i + j]; printf("%d:%llu ", i, t); } printf("\n"); }
  if (burst) {                              // the rest of the recording: the receiver's timers run on
    const long long end = (long long)nsym; uint8_t fill[256];
    while (g_out < end) { const unsigned k = (unsigned)std::min<long long>(256, end - g_out); for (unsigned i = 0; i < k; i++) { g_lcg = g_lcg * 1103515245u + 12345u; fill[i] = (g_lcg >> 16) & 3U; } push(fill, k); g_out += k; }
  }
  if (burst) printf("ráfagas DSB %u DNB-n %u DNB-p %u, ventanas %u, desvío %+.0f Hz\n", g_bursts[0], g_bursts[1], g_bursts[2], bd.windows(), bd.offset_hz());
  printf("%.1f s: CRC ok %u, tráfico %u, llamadas %u, SDS %u\n", nsym / 18000.0, tetra_dmo_crc_ok(&rx), g_traffic, g_calls, g_sds);
}
