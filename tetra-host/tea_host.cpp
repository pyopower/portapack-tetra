// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of air interface decryption in TetraMac (firmware-dv/common/tetra_mac.hpp): a cell's SYSINFO, then a
// MAC-RESOURCE with a D-SETUP encrypted as the network does (EN 300 392-7: TB5 key, the timeslot's key stream, the
// address as its ESI). With the right key it reads as the clear one; with another cipher it is soon judged wrong; with
// none it stays unread. The speech key stream positions are checked against M17Forge's.
// g++ -O1 -std=c++17 -I../firmware-dv/common tea_host.cpp ../firmware-dv/common/tetra_tea.c -o tea_host
#include "../firmware-dv/common/tetra_mac.hpp"
#include <cstdio>
#include <cstring>

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } } while (0)

static const uint8_t KEY[10] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0x55, 0xAA};
static const unsigned MCC = 901, MNC = 1, CC = 7, LA = 1234, HN = 0x1A2B;
static const unsigned BAND = 3, CARRIER = 2021, OFFSET = 1;   // 300 MHz band, carrier 2021, +6.25 kHz: 350.531250 MHz
static const uint32_t RX_HZ = 300000000U + CARRIER * 25000U + 6250U;
static const uint32_t GSSI = 9001, PARTY = 1234567, ISSI_SSI = 7654321;

struct Bits {
  uint8_t b[288] = {};
  unsigned n = 0;
  void put(uint32_t v, unsigned w) { for (unsigned i = 0; i < w; i++) b[n++] = (uint8_t)((v >> (w - 1U - i)) & 1U); }
};

// SYSINFO in a BNCH (124 bits): main carrier, band, offset, hyperframe, location area
static Bits sysinfo()
{
  Bits s;
  s.put(2, 2); s.put(0, 2);                 // broadcast, SYSINFO
  s.put(CARRIER, 12); s.put(BAND, 4); s.put(OFFSET, 2);
  s.put(0, 3); s.put(0, 2); s.put(0, 3); s.put(0, 4);   // duplex spacing, reverse, common SCCH, MS TX power ... (to bit 28)
  s.n = 28; s.put(0, 3); s.put(0, 4);       // MS TX power max, RX level min (28..34)
  s.n = 43; s.put(0, 1); s.put(HN, 16);     // hyperframe (not a CCK id)
  s.n = 82; s.put(LA, 14);
  s.n = 124;
  return s;
}

// MAC-RESOURCE, "SSI + usage marker", no power control / slot granting / channel allocation, with a D-SETUP to GSSI
// in a BL-UDATA. Returns the bits and where the encrypted part starts (after the channel allocation flag)
static Bits setup(unsigned enc, uint32_t addr, unsigned* enc_from)
{
  Bits s;
  s.put(0, 2); s.put(0, 1); s.put(0, 1); s.put(enc, 2); s.put(0, 1);
  s.put(0, 6);                              // length, set below
  s.put(6, 3); s.put(addr, 24); s.put(20, 6);   // SSI + usage marker 20
  s.put(0, 1); s.put(0, 1);                 // no power control, no slot granting
  *enc_from = s.n + 1U;
  s.put(0, 1);                              // no channel allocation
  s.put(2, 4);                              // LLC BL-UDATA
  s.put(2, 3); s.put(7, 5);                 // MLE PD CMCE, D-SETUP
  s.put(77, 14); s.put(0, 4); s.put(0, 1); s.put(1, 1);   // call id, timeout, hook, simplex
  s.put(0x00, 8);                           // basic service: speech, clear, group (point to multipoint: bits 3..2 = 01)
  s.b[*enc_from + 12 + 20 + 4] = 0; s.b[*enc_from + 12 + 20 + 5] = 1;
  s.put(0, 2); s.put(0, 1); s.put(0, 4);    // transmission grant, permission, priority
  s.put(1, 1);                              // O-bit
  s.put(0, 1); s.put(0, 1);                 // no notification, no temporary address
  s.put(1, 1); s.put(1, 2); s.put(PARTY, 24);   // calling party: SSI
  while (s.n % 8U) s.put(0, 1);
  const unsigned li = s.n / 8U;
  for (unsigned i = 0; i < 6; i++) s.b[7 + i] = (uint8_t)((li >> (5U - i)) & 1U);
  return s;
}

static dv::TetraResource last;
static int got = 0;
static void sink(void*, const dv::TetraResource& r) { last = r; got++; }

static void feed_sysinfo(dv::TetraMac& m, uint8_t mn)
{
  Bits s = sysinfo();
  m.parse_decoded(s.b, 124, 1, 1, mn);
}

// one encrypted D-SETUP in timeslot tn of frame fn, multiframe mn
static void feed_setup(dv::TetraMac& m, tetra_tea_t alg, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t half = 0)
{
  unsigned from;
  uint8_t esik[8];
  tetra_esi_key(KEY, esik);
  Bits s = setup(1, tetra_esi(esik, GSSI), &from);
  uint8_t eck[10], ks[54];
  tetra_tb5(KEY, CARRIER, LA, CC, eck);
  tetra_tea(alg, eck, tetra_tea_iv(tn, fn, mn, HN), ks, 54);
  for (unsigned i = from, k = half ? 216U : 0U; i < s.n; i++, k++) s.b[i] ^= (uint8_t)((ks[k >> 3] >> (7U - (k & 7U))) & 1U);
  m.parse_decoded(s.b, s.n, tn, fn, mn, half);
}

int main()
{
  const tetra_tea_t algs[3] = {TETRA_TEA1, TETRA_TEA2, TETRA_TEA3};
  for (int a = 0; a < 3; a++) {
    dv::TetraMac m;
    m.set_sink(sink, nullptr);
    tetra_key_t key;
    tetra_key_set(&key, algs[a], KEY);
    m.set_key(&key, CC, RX_HZ);
    // before SYSINFO (no hyperframe): not decrypted
    got = 0;
    feed_setup(m, algs[a], 2, 3, 10);
    CHECK(got == 1 && !last.air_dec && last.cmce == dv::CMCE_NONE, "TEA%d: decrypted without the hyperframe", a + 1);
    feed_sysinfo(m, 10);
    // right key: as clear, in both halves, across the multiframe wrap (60 -> 1: the hyperframe goes on)
    int ok = 0;
    for (int i = 0; i < 20; i++) {
      feed_setup(m, algs[a], (uint8_t)(1 + i % 4), (uint8_t)(1 + i % 17), (uint8_t)(10 + i), (uint8_t)(i & 1));
      ok += last.air_dec && last.cmce == dv::CMCE_D_SETUP && last.ssi == GSSI && last.call_id == 77 && last.party == PARTY;
    }
    // the first 4 only judge it: the key is believed from the fifth CMCE PDU in a row on
    CHECK(ok == 16 && m.key_good() && m.decrypted() == 16, "TEA%d: %d of 20 read, key wrong %d", a + 1, ok, m.key_wrong());
    m.retuned(true); m.set_key(nullptr, 0, 0); m.set_key(&key, CC, RX_HZ);
    CHECK(m.key_good(), "TEA%d: a neighbour looked at, the key no longer believed", a + 1);
    feed_sysinfo(m, 40);
    // the traffic key stream is the network's, frame for frame
    {
      uint8_t eck[10], ks[54];
      tetra_tb5(KEY, CARRIER, LA, CC, eck);
      tetra_tea(algs[a], eck, tetra_tea_iv(3, 5, 40, HN), ks, 54);
      const uint8_t* got_ks = m.slot_keystream(3, 5, 40);
      CHECK(got_ks && !std::memcmp(got_ks, ks, 54), "TEA%d: traffic key stream", a + 1);
    }
    // wrong cipher: judged wrong, then not read (and no speech key stream)
    dv::TetraMac w;
    w.set_sink(sink, nullptr);
    tetra_key_t other;
    tetra_key_set(&other, algs[(a + 1) % 3], KEY);
    w.set_key(&other, CC, RX_HZ);
    feed_sysinfo(w, 10);
    int read = 0;
    // judged over a few dozen: only some wrong decryptions can be told (as M17Forge's)
    for (int i = 0; i < 120; i++) { feed_setup(w, algs[a], (uint8_t)(1 + i % 4), (uint8_t)(1 + i % 17), (uint8_t)(1 + (i / 4) % 60)); read += last.air_dec; }
    w.retuned(true);                                      // and a look at a neighbour gives it no new chance
    CHECK(w.key_wrong() && !read && !w.slot_keystream(1, 2, 11), "TEA%d, wrong cipher: %d of 120 read, wrong %d", a + 1, read, w.key_wrong());
    // no key: unread
    dv::TetraMac n;
    n.set_sink(sink, nullptr);
    feed_sysinfo(n, 10);
    feed_setup(n, algs[a], 1, 2, 11);
    CHECK(!last.air_dec && last.cmce == dv::CMCE_NONE && last.enc_mode == 1, "TEA%d: read without a key", a + 1);
  }
  // the hyperframe after the multiframe wraps: a slot of multiframe 2 after one of 59 is in the next hyperframe
  {
    dv::TetraMac m;
    tetra_key_t key;
    tetra_key_set(&key, TETRA_TEA2, KEY);
    m.set_key(&key, CC, RX_HZ);
    feed_sysinfo(m, 59);
    for (int i = 0; i < 5; i++) feed_setup(m, TETRA_TEA2, 1, (uint8_t)(1 + i), 59);
    uint8_t eck[10], ks[54];
    tetra_tb5(KEY, CARRIER, LA, CC, eck);
    tetra_tea(TETRA_TEA2, eck, tetra_tea_iv(1, 1, 2, HN + 1), ks, 54);
    const uint8_t* k = m.slot_keystream(1, 1, 2);
    CHECK(k && !std::memcmp(k, ks, 54), "the hyperframe after the wrap");
  }
  std::printf(fails ? "%d FAILED\n" : "tea_host: all passed\n", fails);
  return fails != 0;
}
