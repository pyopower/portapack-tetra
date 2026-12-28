// Host check of the TETRA DMO receive chain planned for the M4: 48 kHz int16 I/Q -> dv::TetraBurstDemod ->
// dv::TetraDmo (calls, short data, traffic) -> ETSI speech channel decoder -> mbelib-neo ACELP -> 8 kHz s16.
// The same bursts also go, placed on a bit stream, to libtetra's DMO receiver (ref/libtetra), whose events are
// printed beside ours (prefix "lt") for comparison.
//   dmo_host in.cs16 [speech.raw]
// Build: make dmo (see the Makefile). By hand, from tetra-host:
//   g++ -O2 -std=gnu++17 -I../ref/libtetra/include -I../ref/libtetra/build/generated -I../ref/mbe-inst/include \
//       dmo_host.cpp ../firmware-dv/third_party/etsi_tetra_cdec/{sub_cd,tetra_op}.c \
//       ../ref/libtetra/build/libtetra.a ../ref/mbe-inst/lib/libmbe-neo.a -lm -o dmo_host
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../firmware-dv/common/tetra_burst_demod.hpp"
#include <cstdio>
#include <cstdlib>
#define TETRA_DMO_TRACE(...) do { if (getenv("TRACE")) printf(__VA_ARGS__); } while (0)
#include "../firmware-dv/common/tetra_dmo.hpp"
extern "C" {
#include <tetra/tetra_dmo.h>
}
#include <mbelib-neo/mbelib.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" {
typedef short Word16;
Word16 Channel_Decoding(short first_pass, Word16 Frame_Stealing, Word16 Input_Frame[], Word16 Output_Frame[]);
Word16 Desinterleaving_Signalling(Word16 Input_Frame[], Word16 Output_frame[]);
Word16 Desinterleaving_Speech(Word16 Input_Frame[], Word16 Output_frame[]);
}

static const char* EVN[] = {"?", "SETUP", "LATE-ENTRY", "TALKER", "TX-CEASED", "END", "SDS", "ENCRYPTED"};
static const char* COMM[] = {"direct", "repeater", "gateway", "rep+gw"};
static unsigned g_ev[8], g_lt_calls, g_lt_sds, g_lt_traffic;
static bool g_quiet;

static void our_event(void*, const dv::TetraDmoEvent& e)
{
  g_ev[e.type]++;
  if (g_quiet) return;
  printf("[%02u/%u] %-10s dst %u src %u %s%s %s", e.fn, e.tn, EVN[e.type], e.dst, e.src, e.group ? "group" : "indiv",
         e.encrypted ? " enc" : "", COMM[e.comm & 3]);
  if (e.relay) printf(" relay %u", e.relay);
  if (e.type == dv::TetraDmoEvent::TX_CEASED || e.type == dv::TetraDmoEvent::CALL_END) printf(" cause %u", e.cause);
  if (e.type == dv::TetraDmoEvent::SDS) {
    printf(" type %u", e.sds_type);
    if (e.sds_type == 3 && e.nbits >= 16) {      // text: protocol 0x82 (SDS-TL), then the text coding scheme
      unsigned pid = 0; for (int i = 0; i < 8; i++) pid = pid << 1 | e.bits[i];
      printf(" pid 0x%02x \"", pid);
      // SDS-TL TRANSFER: 4 type + 1 + 1 + 2 + 8 message ref, then 1 + 7 text coding: text from bit 32
      for (unsigned i = 32; i + 8 <= e.nbits; i += 8) { unsigned c = 0; for (int k = 0; k < 8; k++) c = c << 1 | e.bits[i + k]; putchar(c >= 32 && c < 127 ? (int)c : '.'); }
      printf("\"");
    }
  }
  printf("\n");
}

static void lt_event(void*, const struct tetra_event* ev)
{
  if (ev->type == TETRA_EV_TRAFFIC) { g_lt_traffic++; return; }
  if (ev->type == TETRA_EV_CALL) g_lt_calls++;
  if (ev->type == TETRA_EV_SDS) g_lt_sds++;
  if (g_quiet) return;
  if (ev->type == TETRA_EV_CALL) printf("   lt [%02u/%u] CALL %d dst %u src %u%s\n", ev->time.fn, ev->time.tn, (int)ev->u.call.what, ev->u.call.dst_ssi, ev->u.call.src_ssi, ev->u.call.group ? " group" : "");
  if (ev->type == TETRA_EV_SDS) printf("   lt [%02u/%u] SDS from %u to %u\n", ev->time.fn, ev->time.tn, ev->u.sds.src_ssi, ev->u.sds.dst_ssi);
}

static struct tetra_dmo_rx g_lt;
static long long g_out;
static unsigned g_lcg = 12345;
static void lt_push_fill(long long upto)
{
  uint8_t fill[256];
  while (g_out < upto) {
    const unsigned n = (unsigned)std::min<long long>(256, upto - g_out);
    for (unsigned i = 0; i < n; i++) { g_lcg = g_lcg * 1103515245u + 12345u; fill[i] = (g_lcg >> 16) & 3U; }
    tetra_dmo_push_dibits(&g_lt, fill, n); g_out += n;
  }
}

static dv::TetraDmo g_dmo;
static FILE* g_pcm;
static mbe_tetra_decoder* g_dec;
static unsigned g_frames, g_bad, g_first = 1;

static void burst(void*, const dv::TetraBurst& b)
{
  // libtetra: the slot on its bit stream
  const long long idx = llround(((double)b.slot_sample + b.slot_frac) / (double)dv::TetraBurstDemod::SPS);
  lt_push_fill(idx);
  const long long skip = g_out - idx;
  if (skip >= 0 && skip < 255) { tetra_dmo_push_dibits(&g_lt, b.dibits + skip, 255 - skip); g_out = idx + 255; }
  // ours
  if (!g_dmo.push(b)) return;
  Word16 inter[432], coded[432], out[286];
  for (int k = 0; k < 432; k++) inter[k] = g_dmo.traffic()[k] & 1U ? -127 : 127;
  const Word16 fs = g_dmo.stolen() ? 1 : 0;
  if (fs) { Desinterleaving_Signalling(inter + 216, coded + 216); for (int k = 0; k < 216; k++) coded[k] = inter[k]; }
  else Desinterleaving_Speech(inter, coded);
  const Word16 bfi2 = Channel_Decoding(g_first, fs, coded, out); g_first = 0;
  const Word16 bfi1 = fs ? 1 : bfi2;
  uint8_t bits[137]; int16_t pcm[240];
  for (int f = 0; f < 2; f++) {
    for (int k = 0; k < 137; k++) bits[k] = (uint8_t)(out[137 * f + k] & 1);
    mbe_tetraDecodeFrame(g_dec, bits, f == 0 ? bfi1 : bfi2, pcm);
    if (g_pcm) fwrite(pcm, 2, 240, g_pcm);
  }
  g_frames += fs ? 1 : 2;
  g_bad += (fs ? 0 : bfi1) + bfi2;
}

int main(int argc, char** argv)
{
  if (argc < 2) { fprintf(stderr, "uso: %s in.cs16 [voz.raw]\n", argv[0]); return 1; }
  FILE* f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
  if (argc > 2) g_pcm = fopen(argv[2], "wb");
  g_quiet = getenv("Q") != nullptr;
  struct tetra_rx_config cfg; memset(&cfg, 0, sizeof(cfg)); cfg.cb = lt_event; cfg.promiscuous = true;
  tetra_dmo_init(&g_lt, &cfg);
  g_dec = mbe_tetraDecoderAlloc();
  g_dmo.init();
  g_dmo.set_events(our_event, nullptr);
  static dv::TetraBurstDemod d; d.init(); d.set_sink(burst, nullptr);
  int16_t raw[960]; std::complex<float> buf[480]; size_t n, total = 0;
  while ((n = fread(raw, 4, 480, f)) > 0) {
    for (size_t i = 0; i < n; i++) buf[i] = {raw[2 * i] / 32768.0f, raw[2 * i + 1] / 32768.0f};
    d.run(buf, (unsigned)n);
    total += n;
  }
  lt_push_fill((long long)(total / dv::TetraBurstDemod::SPS));
  if (g_pcm) fclose(g_pcm);
  printf("nuestro: ráfagas %u, CRC %u buenos %u malos, tráfico %u (tramas %u, malas %u), eventos SETUP %u LATE %u TALKER %u CEASED %u END %u SDS %u ENC %u\n",
         d.bursts(), g_dmo.crc_good(), g_dmo.crc_bad(), g_dmo.traffic_slots(), g_frames, g_bad, g_ev[1], g_ev[2], g_ev[3], g_ev[4], g_ev[5], g_ev[6], g_ev[7]);
  printf("libtetra: CRC %u, tráfico %u, llamadas %u, SDS %u\n", tetra_dmo_crc_ok(&g_lt), g_lt_traffic, g_lt_calls, g_lt_sds);
}
