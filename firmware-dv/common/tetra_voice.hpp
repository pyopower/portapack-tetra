// TETRA downlink traffic extraction for the PortaPack M4 (no heap): bits from dv::TetraDemod -> burst framing
// (training sequences, 510-bit slot cadence) -> AACH (descrambling + Reed-Muller (30,14)) -> for traffic slots,
// the 432 descrambled bits of TCH/S, ready for the speech channel decoder (EN 300 395-2) and the ACELP decoder.
// Same burst layout, scrambling and AACH rules as tetra-kit (decoder/mac), EN 300 392-2 clauses 8, 9 and 21.4.7.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include "fm_demod.hpp"   // fast_popcount32/64
#include <cstring>

// optional profiling hook (cycle counter), defined by the firmware before including this header
#ifndef TETRA_CYC
#define TETRA_CYC() 0U
#endif

// Members that start at 0. In the firmware the objects are in memory already cleared (proc_tetra_dv.cpp, operator new):
// it defines this empty, as each one's own code took 1 KB of the M4's image
#ifndef DV_ZERO
#define DV_ZERO = {}
#endif

namespace dv {

// EN 300 392-2 8.2.5: scrambling sequence from the 30-bit cell code (MCC, MNC, colour code), x^32 + ... + 1
inline uint32_t tetra_scrambling_code(unsigned mcc, unsigned mnc, unsigned colour_code)
{
  const uint32_t c = (colour_code & 0x3FU) | ((mnc & 0x3FFFU) << 6) | ((uint32_t)(mcc & 0x3FFU) << 20);
  return (c << 2) | 3U;
}
inline void tetra_descramble(uint8_t* bits, unsigned n, uint32_t code)
{
  static const uint8_t poly[14] = {32, 26, 23, 22, 16, 12, 11, 10, 8, 7, 5, 4, 2, 1};
  uint32_t lfsr = code;
  for (unsigned i = 0; i < n; i++) {
    uint32_t bit = 0;
    for (int j = 0; j < 14; j++) bit ^= lfsr >> (32 - poly[j]);
    bit &= 1U;
    lfsr = (lfsr >> 1) | (bit << 31);
    bits[i] ^= (uint8_t)bit;
  }
}

// Shortened Reed-Muller (30,14), systematic, minimum distance 8 (EN 300 392-2 8.2.3.2): the only codeword within 3 bits
// of the received ones, its 14 information bits MSB first; TETRA_RM_BAD when there is none (7 % of random words have
// one). Bit k of a parity word = received bit 14 + k. (The majority logic used before took one single error in five wrong)
enum : uint16_t { TETRA_RM_BAD = 0xFFFF };
inline uint16_t tetra_rm3014_decode(const uint8_t* b)
{
  static const uint16_t G[14] = {0x06D9, 0x07B4, 0x043F, 0x3C07, 0x5C19, 0x6C2A, 0x7434,
                                 0xFBFF, 0x9CC1, 0xAD42, 0xB584, 0xCE48, 0xD690, 0xE720};
  uint32_t s = 0, info = 0;
  for (int k = 0; k < 16; k++) s |= (uint32_t)(b[14 + k] & 1U) << k;
  for (int i = 0; i < 14; i++) { info = info << 1 | (b[i] & 1U); if (b[i] & 1U) s ^= G[i]; }
  if (fast_popcount32(s) <= 3U) return (uint16_t)info;     // the information bits right
  for (int i = 0; i < 14; i++) {                           // one, two or three of them wrong
    const uint32_t si = s ^ G[i], fi = info ^ (0x2000U >> i);
    if (fast_popcount32(si) <= 2U) return (uint16_t)fi;
    for (int j = i + 1; j < 14; j++) {
      const uint32_t sj = si ^ G[j], fj = fi ^ (0x2000U >> j);
      if (fast_popcount32(sj) <= 1U) return (uint16_t)fj;
      for (int k = j + 1; k < 14; k++) if (sj == G[k]) return (uint16_t)(fj ^ (0x2000U >> k));
    }
  }
  return TETRA_RM_BAD;
}

// CRC-16-CCITT over n bits followed by their 16 CRC bits (EN 300 392-2 8.2.3.3): true when they match
inline bool tetra_crc16_ok(const uint8_t* b, unsigned n_with_crc)
{
  uint16_t crc = 0xFFFF;
  for (unsigned i = 0; i < n_with_crc; i++) {
    crc ^= (uint16_t)((b[i] & 1U) << 15);
    crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
  }
  return crc == 0x1D0FU;
}

// What a soft bit (tetra_demod.hpp) costs where the code has a v
__attribute__((always_inline)) inline unsigned tetra_cost(uint8_t soft, unsigned v) { return (soft & 1U) == v ? 0U : 1U + (soft >> 1); }

// A coded block of n soft bits, descrambled: deinterleaved (8.2.4: the i-th is (a i) mod n), the rate 2/3 puncturing of
// the 16-state rate 1/4 mother code undone (8.2.3.1.3: of each two steps, the first sent two of its four bits and the
// second one) and decoded (Viterbi), in one pass, to 2 n / 3 bits. surv: as many words (one buffer per thread: the BSCH
// runs in the baseband thread, the signalling blocks in the voice thread)
__attribute__((optimize("O2"), noinline)) inline void tetra_decode23(const uint8_t* in, unsigned n, unsigned a, uint8_t* out, uint16_t* surv)
{
  // the mother code's bits for a register (u_k .. u_k-4), u_k as bit 4 (8.2.3.1.1: G1 = 1+D+D^4, G2 = 1+D^2+D^3+D^4,
  // G3 = 1+D+D^2+D^4, G4 = 1+D+D^3+D^4 as bits 0..3); only the first two are ever sent
  static const uint8_t branch[32] = {0, 3, 2, 1, 2, 1, 0, 3, 1, 2, 3, 0, 3, 0, 1, 2, 3, 0, 1, 2, 1, 2, 3, 0, 2, 1, 0, 3, 0, 3, 2, 1};
  uint16_t metric[16], next[16];
  const unsigned nbits = n * 2U / 3U;
  unsigned at = 0;
  for (int s = 0; s < 16; s++) metric[s] = s ? 0x3FFF : 0;
  for (unsigned k = 0; k < nbits; k++) {
    unsigned cost[4];                                      // by the code's two bits
    at += a; while (at >= n) at -= n;
    cost[0] = cost[2] = tetra_cost(in[at], 0); cost[1] = cost[3] = tetra_cost(in[at], 1);
    if (!(k & 1U)) {
      at += a; while (at >= n) at -= n;
      const unsigned c0 = tetra_cost(in[at], 0), c1 = tetra_cost(in[at], 1);
      cost[0] += c0; cost[1] += c0; cost[2] += c1; cost[3] += c1;
    }
    uint16_t sv = 0;
    for (unsigned ns = 0; ns < 16U; ns++) {
      const unsigned ps = (ns << 1) & 0xEU, reg = ((ns & 8U) << 1) | ps;
      const uint16_t m0 = (uint16_t)(metric[ps] + cost[branch[reg]]), m1 = (uint16_t)(metric[ps | 1U] + cost[branch[reg | 1U]]);
      if (m1 < m0) { next[ns] = m1; sv |= (uint16_t)(1U << ns); } else next[ns] = m0;
    }
    surv[k] = sv;
    for (int s = 0; s < 16; s++) metric[s] = next[s];
  }
  unsigned st = 0;                                       // trellis ends in state 0 (tail bits)
  for (int k = (int)nbits - 1; k >= 0; k--) {
    out[k] = (uint8_t)((st >> 3) & 1U);
    st = ((st << 1) & 0xEU) | ((surv[k] >> st) & 1U);
  }
}

class TetraTraffic {
public:
  enum : uint8_t { BURST_NONE = 0, BURST_NDB = 1, BURST_NDB_SF = 2, BURST_SB = 3 };

  void set_cell(unsigned mcc, unsigned mnc, unsigned colour_code)
  {
    m_code = tetra_scrambling_code(mcc, mnc, colour_code);
    // the scrambling sequence restarts on every block: computed once, then each block is a plain XOR
    std::memset(m_seq, 0, sizeof(m_seq));
    tetra_descramble(m_seq, 432, m_code);
    if (!m_seq3_ready) { std::memset(m_seq3, 0, sizeof(m_seq3)); tetra_descramble(m_seq3, 120, 3U); m_seq3_ready = true; }
    m_cell = true;
  }

  // Feed one demodulated bit (soft or not: tetra_demod.hpp). Returns true when a traffic slot is ready: traffic() then holds the 432 descrambled
  // soft bits (block 1 then block 2), stolen() tells whether the first half slot was stolen for signalling and
  // usage_marker() which call it belongs to.
  bool push(uint8_t bit)
  {
    m_hist[m_w & (HIST - 1U)] = bit;
    m_w++;
    m_sr = (m_sr << 1) | (bit & 1U);
    m_since++;

    // training sequence at the end of the shift register: normal (n / p, 22 bits, 244..265) or sync (y, 214..251)
    const uint32_t t22 = (uint32_t)(m_sr & 0x3FFFFFU);
    const uint64_t t38 = m_sr & 0x3FFFFFFFFFULL;
    const unsigned en = fast_popcount32(t22 ^ N_TRAIN), ep = fast_popcount32(t22 ^ P_TRAIN);
    const unsigned ey = fast_popcount64(t38 ^ Y_TRAIN);
    uint8_t type = BURST_NONE;
    uint32_t start = 0;
    // at the expected position a few errors are accepted; anywhere else only a near-perfect match, and for the 22-bit
    // ones only when not in sync or after a missed burst (a dropped sample block shifts the cadence): speech looks like
    // them some 20 times a minute, and each one lost a slot and put the time one slot ahead
    const bool search = !m_synced || (m_missed > 0U && m_patience == PATIENCE) || (m_since + 4U >= m_expect_n && m_since <= m_expect_n + 2U);
    const bool at_y = m_synced && m_since == m_expect_y, at_n = m_synced && m_since == m_expect_n;
    if (at_n) { m_at_en = (uint8_t)en; m_at_ep = (uint8_t)ep; }
    const unsigned far = m_missed ? 0U : 1U;             // a second of noise has many a near match
    if (ey <= (at_y ? 5U : 2U)) { type = BURST_SB; start = m_w - 252U; }
    else if (at_n ? en <= 3U : search && en <= far) { type = BURST_NDB; start = m_w - 266U; }
    else if (at_n ? ep <= 3U : search && ep <= far) { type = BURST_NDB_SF; start = m_w - 266U; }
    // a re-synchronisation (dropped sample block, a few bits) keeps the slot count: the slots in between were
    // counted by the missed-burst steps below, and the BSCH is checked again every 64 sync bursts

    if (type != BURST_NONE) {
      if (type == BURST_SB ? !at_y : !at_n) m_sb_count = 0;   // off the cadence: the time checked at the next BSCH
      // after bursts not seen, the time counted on holds when this one falls on the count (the next one, or the last one
      // counted, seen late: not counted again); off it, long after, samples were lost and the time is given up
      const int32_t d = (int32_t)(m_since - (type == BURST_SB ? m_expect_y : m_expect_n)), off = d < -255 ? d + 510 : d;
      const bool near = off <= 16 && off >= -16, same = m_missed && near && d != off;
      if (m_missed > GUESSES && !near) m_time_valid = false;
      m_synced = true; m_guess = false;
      m_missed = 0;
      // next burst: training at the same offset 510 bits later
      const uint32_t base = (type == BURST_SB) ? 252U : 266U;
      m_since = 0;
      m_expect_n = 510U - base + 266U;
      m_expect_y = 510U - base + 252U;
      m_bursts++;
      if (!same) advance_time();
      set_pending(start, type);
    } else if (m_synced && m_since > m_expect_n + 2U && m_since > m_expect_y + 2U) {
      // expected burst not seen (fades): the cadence and the time go on for a second. The first few are read anyway, as a
      // full or split one by which training sequence came closer: errors there leave the rest to the codes, and the CRCs
      // judge it. A timeslot of the call is then a bad one, not a hole
      const uint32_t at = m_w - 266U - (m_since - m_expect_n);
      m_since -= 510U;
      m_bursts++;
      advance_time();
      // 4 to 6 errors where it was due, and nothing better beside it: not one more missed, but no proof of the cadence
      // either (a wrong one that found them there each time was never corrected): the search goes on
      const bool full = m_at_en <= m_at_ep, near = (full ? m_at_en : m_at_ep) <= 6U, steady = m_patience != PATIENCE;
      m_at_en = m_at_ep = 22U;
      if (!near || steady || !m_missed) m_missed++;
      if (m_missed > m_patience) { m_synced = false; m_time_valid = false; }
      else if (near || (m_missed <= GUESSES && m_time_valid && !steady)) {
        m_guess = !near || steady;
        set_pending(at, full ? BURST_NDB : BURST_NDB_SF);
      }
    }

    // a burst's last block ends 498 bits after its start
    if (m_have_pending && m_w - m_pending >= 498U) {
      m_have_pending = false;
      const bool r = process(m_pending, m_pending_type);
      return r;
    }
    return false;
  }

  void set_pending(uint32_t start, uint8_t type)
  {
    m_pending = start; m_pending_type = type; m_have_pending = true;
    m_pending_fn = m_time_valid ? m_fn : 0;
    m_pending_tn = m_time_valid ? m_tn : 0;
    m_pending_mn = m_time_valid ? m_mn : 0;
  }
  // the burst being read was not seen, only due there: its bad CRCs say nothing of the reception
  bool guess() const { return m_guess; }
  // the time known, and bursts coming
  bool hearing() const { return m_time_valid && m_missed <= GUESSES; }

  // n bits of the stream not demodulated (the receiver was on another carrier): the cadence and the time go on
  void skip(uint32_t n)
  {
    m_w += n; m_since += n; m_sr = 0; m_have_pending = false;
    if (m_synced && m_since > m_expect_n + 2U && m_since > m_expect_y + 2U) { m_since -= 510U; m_bursts++; advance_time(); }
  }
  // where the stream is: bits since the start of a slot (0..509), and that slot's number 1..4; 0 = not known
  uint32_t position(uint32_t& tn) const
  {
    if (!m_synced || !m_time_valid) { tn = 0; return 0; }
    uint32_t p = 776U - m_expect_n + m_since;            // from the start of the last burst seen
    tn = m_tn;
    if (p >= 510U) { p -= 510U; tn = (tn & 3U) + 1U; }
    return p;
  }
  // to another carrier of the same cell, whose slots go together: the cadence and the time kept, checked at its next BSCH
  // steady: it is heard in one timeslot only (the control carrier's TN1, tetra_dual.hpp): through 2 s without a burst
  // the cadence is kept, and looked for nowhere else
  void same_cell(bool steady = false)
  {
    m_have_pending = false; m_missed = 0; m_sb_count = 0; m_bsch_req = false;
    m_patience = steady ? 36U : PATIENCE;
    forget_markers();
  }
  // the usage markers and what each timeslot carries are of one carrier
  void forget_markers()
  {
    std::memset(m_conf, 0, sizeof(m_conf)); std::memset(m_cand, 0, sizeof(m_cand)); std::memset(m_slot, 0, sizeof(m_slot));
  }

  // new frequency: forget the burst cadence, the time and the cell (its scrambling code comes from the next BSCH)
  void reset(bool keep_cell = false)
  {
    m_synced = false; m_time_valid = false; m_have_pending = false;
    m_missed = 0; m_sb_count = 0; m_bsch_req = false;
    forget_markers();
    if (!keep_cell) { m_cell = false; m_mcc = m_mnc = m_cc = 0; }   // another carrier of the same cell: same code
  }

  const uint8_t* traffic() const { return m_tch; }
  bool stolen() const { return m_stolen; }
  uint8_t usage_marker() const { return m_marker; }
  uint8_t traffic_tn() const { return m_traffic_tn; }   // 0 = unknown (no BSCH yet)
  uint8_t traffic_fn() const { return m_traffic_fn; }   // its frame and multiframe (0 = unknown), for its key stream
  uint8_t traffic_mn() const { return m_traffic_mn; }
  uint32_t bursts() const { return m_bursts; }
  uint32_t traffic_slots() const { return m_traffic; }
  uint32_t bsch_count() const { return m_bsch; }
  uint32_t prof_sb = 0, prof_nb = 0, prof_sb_slow = 0, prof_nb_slow = 0;   // slow: > 0.3 ms   // max cycles processing a sync / normal burst (with TETRA_CYC)
  bool time_valid() const { return m_time_valid; }
  uint32_t missed() const { return m_missed; }         // bursts in a row not seen where expected
  unsigned tn() const { return m_tn; }
  unsigned fn() const { return m_fn; }
  unsigned mn() const { return m_mn; }
  unsigned mcc() const { return m_mcc; }
  unsigned mnc() const { return m_mnc; }
  unsigned colour_code() const { return m_cc; }

  // last AACH seen (for the user interface): header (2 bits), field 1, field 2 (6 bits each)
  uint16_t last_aach() const { return m_aach; }

  // signalling blocks (descrambled type-5 bits, 432 for SCH/F, 216 for SCH/HD / STCH) go to this function; for an
  // STCH it returns whether the second half slot is stolen too (dv::TetraMac::second_half_stolen)
  // half: 1 for a second half slot (where its key stream starts, for encrypted signalling)
  typedef bool (*SigFn)(void* ctx, const uint8_t* t5, unsigned n, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t half);
  // the group of each of the 64 usage markers, 0 = not announced (marker_ok)
  void set_known(const uint32_t* groups) { m_known = groups; }
  void set_signalling(SigFn f, void* ctx) { m_sig = f; m_sig_ctx = ctx; }
  // inside that function: the block is the first half of a stolen traffic slot, and the second half follows it (t5 + 216)
  bool in_stch() const { return m_in_stch; }

private:
  static constexpr uint8_t PATIENCE = 72U;  // bursts missed in a row before the cadence is given up (1 s)
  static constexpr uint8_t GUESSES = 4U;    // the first ones of these read all the same
  uint8_t m_patience = PATIENCE;
  static constexpr uint32_t HIST = 1024U;   // power of two, > 510 + 266
  static constexpr uint32_t N_TRAIN = 0x343A74U, P_TRAIN = 0x1E90DEU;
  static constexpr uint64_t Y_TRAIN = 0x30673A7067ULL;

  uint8_t bit_at(uint32_t abs) const { return m_hist[abs & (HIST - 1U)]; }

  // one slot later: TN 1..4, FN 1..18, MN 1..60
  void advance_time()
  {
    if (!m_time_valid) return;
    if (++m_tn > 4U) { m_tn = 1; if (++m_fn > 18U) { m_fn = 1; if (++m_mn > 60U) m_mn = 1; } }
  }

  // BSCH (synchronisation burst, block 1): system time and the cell's scrambling code
 public:
  // BSCH decoding of the 120 descrambled bits of block 1: false on a bad CRC. Thread safe (own survivors).
  struct BschInfo { unsigned tn, fn, mn, mcc, mnc, cc, sys; };
  static __attribute__((optimize("O2"))) bool decode_bsch(const uint8_t* a, uint16_t* surv, BschInfo& r)
  {
    uint8_t d[80];
    tetra_decode23(a, 120, 11, d, surv);
    if (!tetra_crc16_ok(d, 76)) return false;
    auto val = [&](unsigned pos, unsigned n) { unsigned v = 0; for (unsigned i = 0; i < n; i++) v = (v << 1) | d[pos + i]; return v; };
    r.tn = val(10, 2) + 1U; r.fn = val(12, 5); r.mn = val(17, 6);
    r.mcc = val(31, 10); r.mnc = val(41, 14); r.cc = val(4, 6); r.sys = val(0, 4);
    return r.fn >= 1U && r.fn <= 18U && r.mn >= 1U && r.mn <= 60U;
  }
  static uint32_t slot_index(unsigned tn, unsigned fn, unsigned mn) { return ((mn - 1U) * 18U + (fn - 1U)) * 4U + (tn - 1U); }

 private:
  void bsch_bits(uint32_t start, uint8_t* a)
  {
    if (!m_seq3_ready) { std::memset(m_seq3, 0, sizeof(m_seq3)); tetra_descramble(m_seq3, 120, 3U); m_seq3_ready = true; }
    for (unsigned i = 0; i < 120; i++) a[i] = bit_at(start + 94U + i) ^ m_seq3[i];
  }

  // while the time is unknown: decoded at once (one late sample block, only when synchronising)
  void process_bsch(uint32_t start)
  {
    uint8_t a[120];
    bsch_bits(start, a);
    BschInfo r;
    if (!decode_bsch(a, m_surv, r)) return;
    m_tn = r.tn; m_fn = r.fn; m_mn = r.mn;
    m_time_valid = true;
    m_bsch++;
    note_cell(r);
    m_mcc = r.mcc; m_mnc = r.mnc; m_cc = r.cc; m_sys = (uint8_t)r.sys;
  }
  // the scrambling code of the cell heard: on the move another cell may come in on the same frequency
  void note_cell(const BschInfo& r)
  {
    if (m_cell && r.cc == m_cc && r.mnc == m_mnc && r.mcc == m_mcc) return;
    set_cell(r.mcc, r.mnc, r.cc);
    m_mcc = r.mcc; m_mnc = r.mnc; m_cc = r.cc;
  }

 public:
  // the periodic check of a known time: the Viterbi decoding would make the baseband thread miss a DMA buffer,
  // so with set_defer_bsch(true) the bits are handed out (take_bsch) and the result comes back (apply_bsch)
  void set_defer_bsch(bool d) { m_defer_bsch = d; }
  bool take_bsch(uint8_t* a120, uint32_t& slot)
  {
    if (!m_bsch_req) return false;
    m_bsch_req = false;
    std::memcpy(a120, m_bsch_req_bits, 120);
    slot = m_bsch_req_slot;
    return true;
  }
  // the BSCH of the sync burst at slot "expected" says it was at "decoded": shift the time by the difference
  void apply_bsch(uint32_t expected, const BschInfo& r)
  {
    m_bsch++;
    note_cell(r);
    if (!m_time_valid) return;
    const uint32_t N = 60U * 18U * 4U;
    const uint32_t delta = (slot_index(r.tn, r.fn, r.mn) + N - expected) % N;
    if (!delta) return;
    uint32_t s = (slot_index(m_tn, m_fn, m_mn) + delta) % N;
    m_tn = s % 4U + 1U; s /= 4U;
    m_fn = s % 18U + 1U; s /= 18U;
    m_mn = s + 1U;
    m_time_fixes++;
  }
  uint32_t time_fixes() const { return m_time_fixes; }
  uint8_t system_code() const { return m_sys; }
  // timeslot tn (1..4) as its last AACH said (0xFF: not seen for 2 s)
  uint8_t slot_state(unsigned tn) const {
    if (tn < 1U || tn > 4U || !m_time_valid || m_bursts - m_slot_at[tn - 1U] > 140U) return 0xFFU;
    return m_slot[tn - 1U];
  }

 private:
  bool process(uint32_t start, uint8_t type)
  {
    if (type == BURST_SB) {
      // the BSCH costs a Viterbi decoding: only while the time is unknown, then once every 64 sync bursts
      if (!m_time_valid) process_bsch(start);
      else if ((m_sb_count++ & 63U) == 0U) {
        if (!m_defer_bsch) process_bsch(start);
        else if (!m_bsch_req) {
          bsch_bits(start, m_bsch_req_bits);
          m_bsch_req_slot = slot_index(m_pending_tn, m_pending_fn, m_pending_mn);
          m_bsch_req = true;
        }
      }
      return false;
    }
    if (!m_cell) return false;
    // AACH: broadcast block, bits 230..243 and 266..281
    uint8_t bbk[30];
    for (unsigned i = 0; i < 14; i++) bbk[i] = bit_at(start + 230U + i) ^ m_seq[i];
    for (unsigned i = 0; i < 16; i++) bbk[14 + i] = bit_at(start + 266U + i) ^ m_seq[14 + i];
    const uint16_t aach = tetra_rm3014_decode(bbk);
    const bool good = aach != TETRA_RM_BAD;
    unsigned header = 0, field1 = 0;                        // not readable: as signalling, which has its own CRC
    const bool timed = m_time_valid && m_pending_tn >= 1U && m_pending_tn <= 4U;
    if (good) {
      m_aach = aach;
      header = aach >> 12; field1 = (aach >> 6) & 0x3FU;
      // what each timeslot carries (AACH): 2 common control, 0 unallocated, 1 assigned control, >= 4 traffic (marker)
      if (timed && m_pending_fn != 18U && !m_guess) {                   // frame 18: control only
        m_slot[m_pending_tn - 1U] = (uint8_t)(header == 0U ? 2U : field1);
        m_slot_at[m_pending_tn - 1U] = m_bursts;
      }
    } else if (timed && m_slot[m_pending_tn - 1U] >= 4U && m_bursts - m_slot_at[m_pending_tn - 1U] <= 16U) {
      header = 1U; field1 = m_slot[m_pending_tn - 1U];      // or as that timeslot was in the last 4 frames
    }
    // blocks 1 (14..229) and 2 (282..497): one 432-bit scrambled block, or two of 216 when split (training p)
    const uint8_t* seq2 = type == BURST_NDB ? m_seq + 216 : m_seq;
    for (unsigned i = 0; i < 216; i++) {
      m_tch[i] = bit_at(start + 14U + i) ^ m_seq[i];
      m_tch[216 + i] = bit_at(start + 282U + i) ^ seq2[i];
    }
    const uint8_t tn = (uint8_t)m_pending_tn, fn = (uint8_t)m_pending_fn, mn = (uint8_t)(m_time_valid ? m_mn : 0U);
    // frame 18 (23.3.1.3) and common / assigned control, unallocated: signalling only
    if (m_pending_fn == 18U || header == 0U || field1 < 4U) {
      if (m_sig) {
        if (type == BURST_NDB) m_sig(m_sig_ctx, m_tch, 432, tn, fn, mn, 0);
        else { m_sig(m_sig_ctx, m_tch, 216, tn, fn, mn, 0); m_sig(m_sig_ctx, m_tch + 216, 216, tn, fn, mn, 1); }
      }
      return false;
    }
    if (!marker_ok((uint8_t)field1, good && timed)) return false;
    // traffic slot: a stolen first half is an STCH, and the second one too when the first says so
    m_in_stch = type == BURST_NDB_SF;
    const bool both = m_in_stch && m_sig && m_sig(m_sig_ctx, m_tch, 216, tn, fn, mn, 0);
    m_in_stch = false;
    if (both) {
      m_sig(m_sig_ctx, m_tch + 216, 216, tn, fn, mn, 1);
      return false;
    }
    m_stolen = (type == BURST_NDB_SF);
    m_marker = (uint8_t)field1;
    m_traffic_tn = (uint8_t)m_pending_tn;
    m_traffic_fn = fn; m_traffic_mn = mn;
    m_traffic++;
    return true;
  }

  // A usage marker is taken for traffic when signalling announced it, or at its second time in the same timeslot within
  // 3 frames: one AACH alone, from noise or from another cell, is no call. Then it goes on for 1.5 s without being seen
  bool marker_ok(uint8_t m, bool sure)
  {
    unsigned old = 0;
    for (unsigned i = 0; i < 4; i++) {
      if (m_conf[i] == m && m_bursts - m_conf_at[i] < 107U) { m_conf_at[i] = m_bursts; return true; }
      if (m_bursts - m_conf_at[i] > m_bursts - m_conf_at[old]) old = i;
    }
    if (!sure) return false;
    const unsigned t = m_pending_tn - 1U;
    if (!(m_known && m_known[m]) && !(m_cand[t] == m && m_bursts - m_cand_at[t] <= 12U)) {
      m_cand[t] = m; m_cand_at[t] = m_bursts;
      return false;
    }
    m_conf[old] = m; m_conf_at[old] = m_bursts;
    return true;
  }
  const uint32_t* m_known DV_ZERO;
  uint8_t m_cand[4] DV_ZERO, m_conf[4] DV_ZERO;
  uint32_t m_cand_at[4] DV_ZERO, m_conf_at[4] DV_ZERO;

  uint8_t m_hist[HIST] DV_ZERO;
  uint8_t m_tch[432] DV_ZERO;
  uint64_t m_sr DV_ZERO;
  uint32_t m_w DV_ZERO, m_since DV_ZERO, m_expect_n DV_ZERO, m_expect_y DV_ZERO, m_missed DV_ZERO, m_pending DV_ZERO;
  uint32_t m_code DV_ZERO, m_bursts DV_ZERO, m_traffic DV_ZERO;
  uint16_t m_aach DV_ZERO;
  uint8_t m_pending_type DV_ZERO, m_marker DV_ZERO;
  uint8_t m_at_en DV_ZERO, m_at_ep DV_ZERO;                // errors in the training sequences where the last was due
  bool m_guess DV_ZERO;
  bool m_synced DV_ZERO, m_have_pending DV_ZERO, m_stolen DV_ZERO, m_cell DV_ZERO, m_time_valid DV_ZERO, m_in_stch DV_ZERO;
  uint8_t m_sys DV_ZERO;
  uint8_t m_slot[4] DV_ZERO;
  uint32_t m_slot_at[4] DV_ZERO;
  uint32_t m_bsch DV_ZERO, m_pending_fn DV_ZERO, m_pending_tn DV_ZERO, m_pending_mn DV_ZERO;
  bool m_defer_bsch DV_ZERO, m_bsch_req DV_ZERO;
  uint8_t m_bsch_req_bits[120] DV_ZERO;
  uint32_t m_bsch_req_slot DV_ZERO, m_time_fixes DV_ZERO;
  uint8_t m_traffic_tn DV_ZERO, m_traffic_fn DV_ZERO, m_traffic_mn DV_ZERO;
  uint32_t m_sb_count DV_ZERO;
  uint8_t m_seq[432] DV_ZERO, m_seq3[120] DV_ZERO;
  uint16_t m_surv[80] DV_ZERO;
  bool m_seq3_ready DV_ZERO;
  SigFn m_sig DV_ZERO;
  void* m_sig_ctx DV_ZERO;
  unsigned m_tn = 1, m_fn = 1, m_mn = 1, m_mcc DV_ZERO, m_mnc DV_ZERO, m_cc DV_ZERO;
};

}  // namespace dv
