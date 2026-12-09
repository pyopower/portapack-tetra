// Host check of the TETRA voice chain planned for the M4: bits (1 byte per bit, tetra-kit PHY format) ->
// dv::TetraTraffic -> ETSI speech channel decoder (tetra-kit codec/, EN 300 395-2) -> mbelib-neo ACELP ->
// one 8 kHz s16 file per call (usage marker, new call after 1 s without traffic).
// Usage: tetra_voice_host in.bits MCC MNC CC out_prefix
#include "../firmware-dv/common/tetra_voice.hpp"
#include <mbelib-neo/mbelib.h>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
extern "C" {
typedef short Word16;
Word16 Channel_Decoding(short first_pass, Word16 Frame_Stealing, Word16 Input_Frame[], Word16 Output_Frame[]);
Word16 Desinterleaving_Signalling(Word16 Input_Frame[], Word16 Output_frame[]);
Word16 Desinterleaving_Speech(Word16 Input_Frame[], Word16 Output_frame[]);
}
struct Call { FILE* f = nullptr; uint64_t last = 0; mbe_tetra_decoder* dec = nullptr; int slots = 0, bfi = 0; std::string name; };
int main(int argc, char** argv)
{
  if (argc < 6) { fprintf(stderr, "uso: %s in.bits MCC MNC CC prefijo\n", argv[0]); return 1; }
  FILE* in = fopen(argv[1], "rb"); if (!in) { perror(argv[1]); return 1; }
  static dv::TetraTraffic t;
  if (atoi(argv[2])) t.set_cell(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));   // 0 0 0: from the BSCH
  std::map<int, Call> calls; int ncalls = 0, first_pass = 1;
  static uint8_t buf[65536]; size_t n; uint64_t pos = 0;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
    for (size_t i = 0; i < n; i++, pos++) {
      if (!t.push(buf[i])) continue;
      Call& c = calls[t.usage_marker()];
      if (!c.f || pos - c.last > 36000) {                 // new call
        if (c.f) { fclose(c.f); printf("%s: %d ráfagas, %d tramas malas\n", c.name.c_str(), c.slots, c.bfi); }
        char name[512]; snprintf(name, sizeof(name), "%s_%03d_%02u.raw", argv[5], ++ncalls, t.usage_marker());
        c.f = fopen(name, "wb"); c.name = name; c.slots = c.bfi = 0;
        if (!c.dec) c.dec = mbe_tetraDecoderAlloc(); else mbe_tetraDecoderReset(c.dec);
      }
      c.last = pos; c.slots++;
      Word16 inter[432], coded[432], out[286];
      for (int k = 0; k < 432; k++) inter[k] = t.traffic()[k] ? -127 : 127;
      const Word16 fs = t.stolen() ? 1 : 0;
      if (fs) { Desinterleaving_Signalling(inter + 216, coded + 216); for (int k = 0; k < 216; k++) coded[k] = inter[k]; }
      else Desinterleaving_Speech(inter, coded);
      Word16 bfi2 = Channel_Decoding(first_pass, fs, coded, out); first_pass = 0;
      Word16 bfi1 = fs ? 1 : bfi2;
      uint8_t b[137]; int16_t pcm[240];
      for (int f = 0; f < 2; f++) {
        for (int k = 0; k < 137; k++) b[k] = (uint8_t)(out[137 * f + k] & 1);
        mbe_tetraDecodeFrame(c.dec, b, f == 0 ? bfi1 : bfi2, pcm);
        fwrite(pcm, 2, 240, c.f);
      }
      c.bfi += bfi1 + bfi2;
    }
  }
  for (auto& kv : calls) if (kv.second.f) { fclose(kv.second.f); printf("%s: %d ráfagas, %d tramas malas\n", kv.second.name.c_str(), kv.second.slots, kv.second.bfi); }
  printf("ráfagas %u, BSCH válidos %u (célula %u/%u CC %u), de tráfico %u, llamadas %d\n", t.bursts(), t.bsch_count(), t.mcc(), t.mnc(), t.colour_code(), t.traffic_slots(), ncalls);
}
