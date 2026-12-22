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

// Reed-Muller (30,14) by majority logic (tetra-kit reedMuller3014Decode): for each information bit, the received
// bit and four parity checks over bits 14..29 (bit k of the mask = bit 14 + k). Returns the 14 bits, MSB first.
inline uint16_t tetra_rm3014_decode(const uint8_t* b)
{
  static const uint16_t M[14][4] = {
    {0x0474, 0x01B3, 0x031E, 0x06D9}, {0x0519, 0x0273, 0x00DE, 0x07B4}, {0x0692, 0x0355, 0x01F8, 0x043F},
    {0x39C0, 0x3C07, 0x3EAA, 0x3B6D}, {0x5C19, 0x5EB4, 0x5B73, 0x59DE}, {0x6B40, 0x6C2A, 0x6E87, 0x69ED},
    {0x7434, 0x7699, 0x71F3, 0x735E}, {0xF952, 0xFC95, 0xFE38, 0xFBFF}, {0x9906, 0x9CC1, 0x9E6C, 0x9BAB},
    {0xA885, 0xAA28, 0xAD42, 0xAFEF}, {0xB043, 0xB584, 0xB729, 0xB2EE}, {0xC922, 0xCE48, 0xCCE5, 0xCB8F},
    {0xD690, 0xD43D, 0xD357, 0xD1FA}, {0xE04A, 0xE720, 0xE58D, 0xE2E7}};
  uint16_t p = 0;
  for (int k = 0; k < 16; k++) p |= (uint16_t)((b[14 + k] & 1U) << k);
  uint16_t out = 0;
  for (int i = 0; i < 14; i++) {
    int votes = b[i] & 1;
    for (int j = 0; j < 4; j++) votes += fast_popcount32(p & M[i][j]) & 1;
    out = (uint16_t)((out << 1) | (votes >= 3 ? 1U : 0U));
  }
  return out;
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

// (K, a) block deinterleaver, 8.2.4: out[i-1] = in[(a * i) % K]
inline void tetra_deinterleave(const uint8_t* in, uint8_t* out, unsigned K, unsigned a)
{
  for (unsigned i = 1; i <= K; i++) out[i - 1] = in[(a * i) % K];
}

// Rate 2/3 depuncturing of the 1/4 mother code (8.2.3.1.3), erasures = 2; out holds 4 * len * 2 / 3 values
inline void tetra_depuncture23(const uint8_t* in, uint8_t* out, unsigned len)
{
  static const uint8_t P[] = {0, 1, 2, 5};
  const unsigned nout = 4U * len * 2U / 3U;
  for (unsigned i = 0; i < nout; i++) out[i] = 2;
  for (unsigned j = 1; j <= len; j++) out[8U * ((j - 1U) / 3U) + P[j - 3U * ((j - 1U) / 3U)] - 1U] = in[j - 1];
}

// Viterbi decoder of the 16-state rate 1/4 mother code (8.2.3.1.1), hard decisions with erasures (value 2).
// Generators G1 = 1+D+D^4, G2 = 1+D^2+D^3+D^4, G3 = 1+D+D^2+D^4, G4 = 1+D+D^3+D^4. surv: nbits survivor words
// (one buffer per thread: the BSCH runs in the baseband thread, the signalling blocks in the voice thread).
__attribute__((optimize("O2"))) inline void tetra_viterbi1614(const uint8_t* sym, unsigned nbits, uint8_t* out, uint16_t* surv)
{
  // coded nibble for register value (u_k .. u_k-4), u_k as bit 4: bit j = parity of reg & G[j], with
  // G = {0x19, 0x17, 0x1D, 0x1B} (taps on u_k .. u_k-4); a constant table, safe to share between threads
  static const uint8_t branch[32] = {0, 15, 10, 5, 6, 9, 12, 3, 13, 2, 7, 8, 11, 4, 1, 14, 15, 0, 5, 10, 9, 6, 3, 12, 2, 13, 8, 7, 4, 11, 14, 1};
  static const uint8_t POP4[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
  uint16_t metric[16], next[16];
  for (int s = 0; s < 16; s++) metric[s] = s ? 0x3FFF : 0;
  for (unsigned k = 0; k < nbits; k++) {
    const uint8_t* r = sym + 4U * k;
    uint8_t rx = 0, valid = 0;                           // received nibble and its non-erased positions
    for (int j = 0; j < 4; j++) if (r[j] <= 1) { rx |= (uint8_t)(r[j] << j); valid |= (uint8_t)(1U << j); }
    uint16_t sv = 0;
    for (int ns = 0; ns < 16; ns++) {
      const unsigned u = (ns >> 3) & 1U;
      const unsigned ps0 = ((ns << 1) & 0xEU), ps1 = ps0 | 1U;
      const uint16_t m0 = metric[ps0] + POP4[(branch[(u << 4) | ps0] ^ rx) & valid];
      const uint16_t m1 = metric[ps1] + POP4[(branch[(u << 4) | ps1] ^ rx) & valid];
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

  // Feed one demodulated bit. Returns true when a traffic slot is ready: traffic() then holds the 432 descrambled
  // bits (0/1, block 1 then block 2), stolen() tells whether the first half slot was stolen for signalling and
  // usage_marker() which call it belongs to.
  bool push(uint8_t bit)
  {
    m_hist[m_w & (HIST - 1U)] = bit & 1U;
    m_w++;
    m_sr = (m_sr << 1) | (bit & 1U);
    m_since++;

    // training sequence at the end of the shift register: normal (n / p, 22 bits, 244..265) or sync (y, 214..251)
    const uint32_t t22 = (uint32_t)(m_sr & 0x3FFFFFU);
    const uint64_t t38 = m_sr & 0x3FFFFFFFFFULL;
    const unsigned en = fast_popcount32(t22 ^ N_TRAIN), ep = fast_popcount32(t22 ^ P_TRAIN);
    const unsigned ey = fast_popcount64(t38 ^ Y_TRAIN);
    // in sync: accept the expected position with a few errors; otherwise only near-perfect matches
    const unsigned tol = 3U;
    uint8_t type = BURST_NONE;
    uint32_t start = 0;
    // at the expected position a few errors are accepted; anywhere else only a near-perfect match, which also
    // re-synchronises at once (a dropped sample block shifts the cadence)
    const bool at_y = m_synced && m_since == m_expect_y, at_n = m_synced && m_since == m_expect_n;
    if (ey <= (at_y ? 5U : 2U)) { type = BURST_SB; start = m_w - 252U; }
    else if (en <= (at_n ? tol : 1U)) { type = BURST_NDB; start = m_w - 266U; }
    else if (ep <= (at_n ? tol : 1U)) { type = BURST_NDB_SF; start = m_w - 266U; }
    // a re-synchronisation (dropped sample block, a few bits) keeps the slot count: the slots in between were
    // counted by the missed-burst steps below, and the BSCH is checked again every 64 sync bursts

    if (type != BURST_NONE) {
      m_synced = true;
      m_missed = 0;
      // next burst: training at the same offset 510 bits later
      const uint32_t base = (type == BURST_SB) ? 252U : 266U;
      m_since = 0;
      m_expect_n = 510U - base + 266U;
      m_expect_y = 510U - base + 252U;
      m_bursts++;
      advance_time();
      m_pending = start; m_pending_type = type; m_have_pending = true;
      m_pending_fn = m_time_valid ? m_fn : 0;
      m_pending_tn = m_time_valid ? m_tn : 0;
      m_pending_mn = m_time_valid ? m_mn : 0;
    } else if (m_synced && m_since > m_expect_n + 2U && m_since > m_expect_y + 2U) {
      // expected burst not seen: keep the cadence for a few slots (fades), then search freely
      m_since -= 510U;
      advance_time();
      if (++m_missed > 2U) { m_synced = false; m_time_valid = false; }
    }

    // a burst is complete 510 bits after its start
    if (m_have_pending && m_w - m_pending >= 510U) {
      m_have_pending = false;
      const bool r = process(m_pending, m_pending_type);
      return r;
    }
    return false;
  }

  // new frequency: forget the burst cadence, the time and the cell (its scrambling code comes from the next BSCH)
  void reset(bool keep_cell = false)
  {
    m_synced = false; m_time_valid = false; m_have_pending = false;
    m_missed = 0; m_sb_count = 0; m_bsch_req = false;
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
  void set_signalling(SigFn f, void* ctx) { m_sig = f; m_sig_ctx = ctx; }

private:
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
    uint8_t b[120], c[320], d[80];
    tetra_deinterleave(a, b, 120, 11);
    tetra_depuncture23(b, c, 120);
    tetra_viterbi1614(c, 80, d, surv);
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
    if (!m_cell) set_cell(r.mcc, r.mnc, r.cc);
    m_mcc = r.mcc; m_mnc = r.mnc; m_cc = r.cc; m_sys = (uint8_t)r.sys;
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
    m_aach = tetra_rm3014_decode(bbk);
    const unsigned header = m_aach >> 12, field1 = (m_aach >> 6) & 0x3FU;
    // what each timeslot carries (AACH): 2 common control, 0 unallocated, 1 assigned control, >= 4 traffic (marker)
    if (m_time_valid && m_pending_fn != 18U && m_pending_tn >= 1U && m_pending_tn <= 4U) {   // frame 18: control only
      m_slot[m_pending_tn - 1U] = (uint8_t)(header == 0U ? 2U : field1);
      m_slot_at[m_pending_tn - 1U] = m_bursts;
    }
    // blocks 1 (14..229) and 2 (282..497): one 432-bit scrambled block, or two of 216 when split (training p)
    if (type == BURST_NDB) {
      for (unsigned i = 0; i < 216; i++) m_tch[i] = bit_at(start + 14U + i) ^ m_seq[i];
      for (unsigned i = 0; i < 216; i++) m_tch[216 + i] = bit_at(start + 282U + i) ^ m_seq[216 + i];
    } else {
      for (unsigned i = 0; i < 216; i++) m_tch[i] = bit_at(start + 14U + i) ^ m_seq[i];
      for (unsigned i = 0; i < 216; i++) m_tch[216 + i] = bit_at(start + 282U + i) ^ m_seq[i];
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
    // traffic slot: a stolen first half is an STCH, and the second one too when the first says so
    if (type == BURST_NDB_SF && m_sig && m_sig(m_sig_ctx, m_tch, 216, tn, fn, mn, 0)) {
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

  uint8_t m_hist[HIST] = {};
  uint8_t m_tch[432] = {};
  uint64_t m_sr = 0;
  uint32_t m_w = 0, m_since = 0, m_expect_n = 0, m_expect_y = 0, m_missed = 0, m_pending = 0;
  uint32_t m_code = 0, m_bursts = 0, m_traffic = 0;
  uint16_t m_aach = 0;
  uint8_t m_pending_type = 0, m_marker = 0;
  bool m_synced = false, m_have_pending = false, m_stolen = false, m_cell = false, m_time_valid = false;
  uint8_t m_sys = 0;
  uint8_t m_slot[4] = {};
  uint32_t m_slot_at[4] = {};
  uint32_t m_bsch = 0, m_pending_fn = 0, m_pending_tn = 0, m_pending_mn = 0;
  bool m_defer_bsch = false, m_bsch_req = false;
  uint8_t m_bsch_req_bits[120] = {};
  uint32_t m_bsch_req_slot = 0, m_time_fixes = 0;
  uint8_t m_traffic_tn = 0, m_traffic_fn = 0, m_traffic_mn = 0;
  uint32_t m_sb_count = 0;
  uint8_t m_seq[432] = {}, m_seq3[120] = {};
  uint16_t m_surv[80] = {};
  bool m_seq3_ready = false;
  SigFn m_sig = nullptr;
  void* m_sig_ctx = nullptr;
  unsigned m_tn = 1, m_fn = 1, m_mn = 1, m_mcc = 0, m_mnc = 0, m_cc = 0;
};

}  // namespace dv
