// Host check of the firmware TETRA demodulator: 48 kHz complex float I/Q (tools/capture_to_48k.py) ->
// dv::TetraDemod -> one byte per bit, the format tetra-kit's decoder replays with -i.
// Usage: tetra_iq in_48k.cf32 out.bits
#include "../firmware-dv/common/tetra_demod.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>
int main(int argc, char** argv)
{
  if (argc < 3) { fprintf(stderr, "uso: %s in_48k.cf32 out.bits\n", argv[0]); return 1; }
  FILE* f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
  FILE* g = fopen(argv[2], "wb"); if (!g) { perror(argv[2]); return 1; }
  static dv::TetraDemod d; d.init();
  if (getenv("HOLD")) d.hold(true, atof(getenv("HOLD")));
  std::complex<float> buf[480]; uint8_t sym[400], bits[800];
  size_t n, total = 0, nsym = 0;
  while ((n = fread(buf, sizeof(buf[0]), 480, f)) > 0) {
    const unsigned k = d.run(buf, (unsigned)n, sym);
    for (unsigned i = 0; i < k; i++) { bits[2 * i] = (sym[i] >> 1) & 1; bits[2 * i + 1] = sym[i] & 1; }
    fwrite(bits, 1, 2 * k, g);
    total += n; nsym += k;
    static unsigned lastT = 0; if (total % 24000 < 480) { fprintf(stderr, "t=%5.1fs AFC %+6.0f Hz entr %u err %.1f\n", total / 48000.0, d.offset_hz(), d.trainings() - lastT, d.phase_error_deg()); lastT = d.trainings(); }
  }
  fclose(f); fclose(g);
  printf("%.1f s, %zu símbolos, AFC final %+.0f Hz, secuencias de entrenamiento %u (%.1f/s)\n", total / 48000.0, nsym, d.offset_hz(), d.trainings(), d.trainings() / (total / 48000.0));
}
