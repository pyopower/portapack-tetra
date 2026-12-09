// Compare dv::tetra_speech_decode with the ETSI reference channel decoder on every traffic slot of a recording.
#include "../firmware-dv/common/tetra_voice.hpp"
#include "../firmware-dv/common/tetra_speech.hpp"
#include <cstdio>
extern "C" {
typedef short Word16;
Word16 Channel_Decoding(short first_pass, Word16 Frame_Stealing, Word16 Input_Frame[], Word16 Output_Frame[]);
Word16 Desinterleaving_Signalling(Word16 Input_Frame[], Word16 Output_frame[]);
Word16 Desinterleaving_Speech(Word16 Input_Frame[], Word16 Output_frame[]);
}
int main(int, char** argv)
{
  FILE* in = fopen(argv[1], "rb");
  static dv::TetraTraffic t;
  static uint8_t buf[65536]; size_t n; int first = 1;
  long slots = 0, frames = 0, bfi_same = 0, etsi_good = 0, mine_good = 0, good_same_bits = 0, both_good = 0;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
    for (size_t i = 0; i < n; i++) {
      if (!t.push(buf[i])) continue;
      slots++;
      Word16 inter[432], coded[432], o[286];
      for (int k = 0; k < 432; k++) inter[k] = t.traffic()[k] ? -127 : 127;
      const Word16 fs = t.stolen();
      if (fs) { Desinterleaving_Signalling(inter + 216, coded + 216); for (int k = 0; k < 216; k++) coded[k] = inter[k]; }
      else Desinterleaving_Speech(inter, coded);
      const Word16 b2 = Channel_Decoding(first, fs, coded, o); first = 0;
      const Word16 b1 = fs ? 1 : b2;
      uint8_t mo[274], mb[2];
      dv::tetra_speech_decode(t.traffic(), fs, mo, mb);
      for (int f = 0; f < 2; f++) {
        const int eb = f ? b2 : b1;
        frames++;
        bfi_same += (eb == mb[f]);
        etsi_good += !eb; mine_good += !mb[f];
        if (!eb && !mb[f]) {
          both_good++;
          bool same = true;
          for (int k = 0; k < 137; k++) if ((o[137 * f + k] & 1) != mo[137 * f + k]) same = false;
          good_same_bits += same;
        }
      }
    }
  printf("ráfagas %ld, tramas %ld\n", slots, frames);
  printf("tramas buenas: ETSI %ld, propio %ld; mismo indicador %ld (%.2f%%)\n", etsi_good, mine_good, bfi_same, 100.0 * bfi_same / frames);
  printf("buenas en ambos: %ld, bits idénticos %ld (%.2f%%)\n", both_good, good_same_bits, 100.0 * good_same_bits / both_good);
}
