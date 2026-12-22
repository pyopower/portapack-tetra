// Host check of the TETRA downlink signalling path planned for the M4: bits (1 byte per bit, tetra-kit PHY format)
// -> dv::TetraTraffic -> dv::TetraMac -> MAC-RESOURCE headers. Prints every resource with an SSI and, at the end,
// the usage marker -> SSI bindings (address type 6) and the voice slots seen per usage marker.
// Usage: tetra_sig_host in.bits [all]
#include "../firmware-dv/common/tetra_mac.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
static dv::TetraMac mac;
static bool print_all = false;
#include <set>
#include <tuple>
static std::set<std::tuple<unsigned, unsigned, unsigned>> all_nb;
static bool sig(void*, const uint8_t* t5, unsigned n, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t half)
{
  const uint32_t before = mac.nwrk_count();
  mac.block(t5, n, tn, fn, mn, half);
  if (mac.nwrk_count() != before)
    for (unsigned i = 0; i < mac.neighbours(); i++) all_nb.insert({mac.neighbour(i).cell_id, mac.neighbour(i).carrier, mac.neighbour(i).la});
  return mac.second_half_stolen();
}
static void res(void*, const dv::TetraResource& r)
{
  if (!print_all && r.addr_type != 6 && r.cmce != dv::CMCE_D_SETUP && r.cmce != dv::CMCE_D_TX_GRANTED) return;
  printf("%2u/%2u/%2u RES at=%u ssi=%8u", r.tn, r.fn, r.mn, r.addr_type, r.ssi);
  if (r.addr_type == 6) printf(" um=%2u", r.usage_marker);
  if (r.enc_mode) printf(" enc=%u", r.enc_mode);
  if (r.has_alloc) {
    if (r.alloc_unread) printf(" alloc=?");
    else printf(" alloc type=%u ts=0x%X ud=%u carrier=%u", r.alloc_type, r.timeslots, r.up_down, r.carrier);
  }
  if (r.cmce != dv::CMCE_NONE) printf(" cmce=%u cid=%u", r.cmce, r.call_id);
  if (r.party) printf(" party=%u", r.party);
  if (r.cmce == dv::CMCE_D_SETUP) printf(" bsi=0x%02X", r.basic_service);
  printf("\n");
}
int main(int argc, char** argv)
{
  if (argc < 2) { fprintf(stderr, "uso: %s in.bits [all]\n", argv[0]); return 1; }
  print_all = argc > 2 && !strcmp(argv[2], "all");
  FILE* in = fopen(argv[1], "rb"); if (!in) { perror(argv[1]); return 1; }
  static dv::TetraTraffic t;
  t.set_signalling(sig, nullptr);
  mac.set_sink(res, nullptr);
  static uint8_t buf[65536]; size_t n;
  static unsigned slots_um[64];
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
    for (size_t i = 0; i < n; i++) if (t.push(buf[i])) slots_um[t.usage_marker()]++;
  printf("ráfagas %u, BSCH %u, célula %u/%u CC %u, tráfico %u, señalización CRC buenas %u malas %u, MAC-RESOURCE %u, SYSINFO %u (portadora principal %u Hz)\n",
         t.bursts(), t.bsch_count(), t.mcc(), t.mnc(), t.colour_code(), t.traffic_slots(), mac.crc_good(), mac.crc_bad(), mac.resources(), mac.sysinfo_count(), mac.main_carrier_hz());
  printf("D-NWRK-BROADCAST %u, vecinas %u (reselección 0x%04X):", mac.nwrk_count(), mac.neighbours(), mac.reselect_params());
  for (unsigned i = 0; i < mac.neighbours(); i++) printf(" [célula %u portadora %u LA %u]", mac.neighbour(i).cell_id, mac.neighbour(i).carrier, mac.neighbour(i).la);
  printf("\n");
  printf("vecinas distintas:");
  for (auto& t : all_nb) printf(" %u/%u/%u", std::get<0>(t), std::get<1>(t), std::get<2>(t));
  printf("\n");
  for (int u = 4; u < 64; u++) if (slots_um[u]) printf("  um %2d: %u ráfagas de tráfico\n", u, slots_um[u]);
}
