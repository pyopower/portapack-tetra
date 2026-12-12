// TETRA direct mode (DMO) receiver, layer 2 and the parts of layer 3 a listener needs, for the PortaPack M4 (no
// heap), also built on the host. Input: the bursts of dv::TetraBurstDemod. Output: call events (who talks to
// whom, group or individual, encrypted, direct / through a repeater or a gateway), short data, and the traffic
// slots (432 descrambled bits, for the speech channel decoder of EN 300 395-2 and the ACELP decoder).
//   EN 300 396-2 (bursts, coding), EN 300 396-3 (DMAC-SYNC / DATA / FRAG / END, DM-SETUP ... DM-SDS-DATA),
//   EN 300 396-4 (repeater), EN 300 396-5 (gateway).
// Air interface encryption (DM-2-C) is not undone: such calls are reported as encrypted, without addresses.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tetra_voice.hpp"          // scrambling, deinterleaving, depuncturing, Viterbi, CRC
#include "tetra_burst_demod.hpp"    // TetraBurst

#include <cstdint>
#include <cstring>

#ifndef TETRA_DMO_TRACE
#define TETRA_DMO_TRACE(...) do { } while (0)
#endif

namespace dv {

struct TetraDmoEvent {
  enum : uint8_t {
    CALL_SETUP = 1,     // DM-SETUP (or DM-SETUP-PRES) of a new call
    CALL_LATE = 2,      // a call already going on (DM-OCCUPIED, or DM-RESERVED: channel reserved)
    TALKER = 3,         // another party talks in the same call (changeover), or DM-INFO names the talker
    TX_CEASED = 4,      // DM-TX-CEASED: the talker let go, channel reserved for the call
    CALL_END = 5,       // DM-RELEASE, end of the reservation, or the channel lost
    SDS = 6,            // short data: sds_type 0..3 (data 1..4, bits / nbits), 4 status (status)
    ENCRYPTED = 7,      // air interface encrypted signalling (DM-2-C): nothing readable
  };
  enum : uint8_t { COMM_DIRECT = 0, COMM_REPEATER = 1, COMM_GATEWAY = 2, COMM_REP_GATEWAY = 3 };
  uint8_t type;
  uint8_t comm;          // how the transaction is relayed
  uint16_t relay;        // repeater or gateway address (10 bits)
  uint32_t dst, src;     // called party, calling / talking party (SSI, 24 bits; 0 = unknown)
  uint32_t mni;          // MCC (10 bits) << 14 | MNC (14 bits) of the source, 0 = not sent
  bool group;            // group call
  bool encrypted;        // end-to-end or air interface encryption flagged
  uint8_t priority;      // 0..3
  uint8_t cause;         // CALL_END / TX_CEASED cause
  uint8_t sds_type;      // SDS
  uint16_t status;       // SDS status (sds_type 4)
  const uint8_t* bits;   // SDS user data, one bit per byte
  uint16_t nbits;
  uint8_t tn, fn;        // slot and frame where it was received (master link numbering)
};

class TetraDmo {
public:
  typedef void (*EventFn)(void* ctx, const TetraDmoEvent& e);
  void set_events(EventFn f, void* ctx) { m_ev = f; m_ev_ctx = ctx; }

  // once before use (the object is all zero at start: .bss)
  void init()
  {
    std::memset(m_seq0, 0, sizeof(m_seq0));
    tetra_descramble(m_seq0, 432, 3U);              // colour code 0: SCH/S, SCH/H of the sync bursts
    reset();
  }

  // forget everything (new frequency)
  void reset()
  {
    m_tn = 1; m_fn = 1;
    m_time_valid = false; m_have_dcc = false; m_in_call = false; m_traffic = false;
    m_frag_active = false; m_rep_frames = 0xFFFF; m_chan_quiet = 0;
  }

  // One burst. Returns true when a traffic slot is ready: traffic() then holds its 432 descrambled bits (block 1
  // then block 2) and stolen() tells whether the first half slot was signalling (STCH).
  bool push(const TetraBurst& b)
  {
    m_bursts++;
    slot_time(b);
    if (b.type == TetraBurst::DSB) { dsb(b); return false; }
    if (!m_time_valid) return false;
    // a fragment missed on the master link and not made up by the repeater's copy in the same frame
    if (m_frag_miss_fn && m_frag_miss_fn != m_fn) { m_frag_miss_fn = 0; frag_abort(); }
    // DM normal bursts come in slot 1 only; through a repeater also in the slave link's slot 1 (master slot 4)
    const bool repeated = m_rep_frames < REP_HOLD;
    if (!(m_tn == 1U || (m_tn == 4U && repeated))) return false;
    return dnb(b, repeated);
  }

  const uint8_t* traffic() const { return m_tch; }
  bool stolen() const { return m_stolen; }
  bool in_call() const { return m_in_call; }
  bool traffic_on() const { return m_traffic; }
  uint32_t talker() const { return m_talker; }
  uint32_t call_dst() const { return m_call_dst; }
  bool call_group() const { return m_call_group; }
  bool call_encrypted() const { return m_call_enc; }
  uint8_t comm() const { return m_comm; }
  uint16_t relay() const { return m_relay; }
  uint32_t mni() const { return m_mni; }
  unsigned tn() const { return m_tn; }
  unsigned fn() const { return m_fn; }
  bool time_valid() const { return m_time_valid; }
  uint32_t crc_good() const { return m_crc_good; }
  uint32_t crc_bad() const { return m_crc_bad; }
  uint32_t traffic_slots() const { return m_traffic_slots; }
  // SCH/S decoded: of direct mode (DMAC-SYNC, DPRES-SYNC) / of a network's synchronisation burst (BSCH)
  uint32_t sync_dmo() const { return m_sync_dmo; }
  uint32_t sync_tmo() const { return m_sync_tmo; }

private:
  static constexpr float SLOT_SAMPLES = 255.0f * TetraBurstDemod::SPS;   // 680 at 48 kHz
  static constexpr uint16_t REP_HOLD = 40U * 4U;   // slots a repeater link stays assumed after its last sync PDU
  enum : uint8_t { DM_SDS_OCCUPIED = 1, DM_SETUP = 8, DM_SETUP_PRES = 9, DM_CONNECT = 10, DM_CONNECT_ACK = 12,
                   DM_OCCUPIED = 13, DM_RELEASE = 14, DM_TX_CEASED = 15, DM_INFO = 21, DM_SDS_UDATA = 22,
                   DM_SDS_DATA = 23, DM_RESERVED = 0 };
  enum : uint8_t { CAUSE_LOST = 0xFE };

  // ---- time: slot and frame of each burst, in the master link's numbering ----
  void slot_time(const TetraBurst& b)
  {
    if (m_time_valid) {
      // slots since the reference burst (the sample index wraps: unsigned difference)
      const float d = (float)(b.slot_sample - m_ref_sample) + (b.slot_frac - m_ref_frac);
      const int32_t slots = (int32_t)fast_floor(d / SLOT_SAMPLES + 0.5f);
      const uint32_t idx = (uint32_t)(((int32_t)m_ref_idx + slots) % 72 + 72) % 72;
      const uint32_t prev = m_tn - 1U + 4U * (m_fn - 1U);
      const uint32_t passed = (idx + 72U - prev) % 72U;
      m_tn = idx % 4U + 1U; m_fn = idx / 4U + 1U;
      if (m_rep_frames < 0xFFFF) m_rep_frames = (uint16_t)(m_rep_frames + passed > 0xFFF0 ? 0xFFF0 : m_rep_frames + passed);
      // the channel quiet for 4 s (no burst in between): the call is gone
      if (slots > 288 || slots < -288) { lost(); }
      // keep the reference recent (the float difference stays exact)
      m_ref_sample = b.slot_sample; m_ref_frac = b.slot_frac; m_ref_idx = idx;
    }
  }
  void set_time(const TetraBurst& b, unsigned slot, unsigned frame, bool slave)
  {
    if (frame < 1U || frame > 18U) return;
    uint32_t idx = (frame - 1U) * 4U + slot;
    if (slave) idx = (idx + 3U) % 72U;               // type 1 repeater: the slave link lags 3 slots
    m_ref_sample = b.slot_sample; m_ref_frac = b.slot_frac; m_ref_idx = idx;
    m_tn = idx % 4U + 1U; m_fn = idx / 4U + 1U;
    m_time_valid = true;
  }

  // ---- channel coding ----
  // n type-5 bits (120 SCH/S, 216 SCH/H / STCH, 432 SCH/F), already descrambled -> type-1 bits in m_t1; CRC check
  bool decode(const uint8_t* t5, unsigned n)
  {
    const unsigned a = n == 120U ? 11U : n == 216U ? 101U : 103U;
    const unsigned nbits = n * 2U / 3U;              // type-2: info + 16 CRC + 4 tail
    tetra_deinterleave(t5, m_t4, n, a);
    tetra_depuncture23(m_t4, m_t3, n);
    tetra_viterbi1614(m_t3, nbits, m_t1, m_surv);
    if (!tetra_crc16_ok(m_t1, nbits - 4U)) { m_crc_bad++; return false; }
    m_crc_good++;
    return true;
  }
  static uint8_t bit_of(const TetraBurst& b, unsigned pos) { return (uint8_t)((b.dibits[pos >> 1] >> (1U - (pos & 1U))) & 1U); }
  void take(const TetraBurst& b, unsigned pos, unsigned n, const uint8_t* seq, uint8_t* out)
  {
    for (unsigned i = 0; i < n; i++) out[i] = bit_of(b, pos + i) ^ seq[i];
  }
  void set_dcc(uint32_t ckey, uint32_t src)
  {
    const uint32_t dcc = ((ckey & 0x3FU) << 24) | (src & 0xFFFFFFU);   // EN 300 396-3 8.2.4
    if (m_have_dcc && dcc == m_dcc) return;
    m_dcc = dcc; m_have_dcc = true;
    std::memset(m_seq, 0, sizeof(m_seq));
    tetra_descramble(m_seq, 432, (dcc << 2) | 3U);
  }

  // ---- bit reading over m_pdu ----
  unsigned val(unsigned& p, unsigned n) const
  {
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++) v = (v << 1) | (p + i < m_pdu_len ? m_pdu[p + i] : 0U);
    p += n;
    return v;
  }
  // end of a PDU without its fill bits (a 1 then 0s)
  unsigned strip_fill(unsigned start, unsigned end) const
  {
    while (end > start && m_pdu[end - 1] == 0U) end--;
    return end > start ? end - 1U : start;
  }

  struct Hdr { uint8_t comm, aie, dst_type, src_type, msg; uint32_t dst, src, mni; uint16_t relay; bool master; };
  // addresses, MNI and message type (common part of DMAC-SYNC SCH/H and DMAC-DATA)
  bool addresses(unsigned& p, Hdr& h, uint32_t default_src) const
  {
    h.dst_type = (uint8_t)val(p, 2);
    h.dst = h.dst_type != 2U ? val(p, 24) : 0U;
    h.src_type = (uint8_t)val(p, 2);
    h.src = h.src_type != 2U ? val(p, 24) : default_src;
    h.mni = 0;
    // MNI: always for direct and repeater operation; through a gateway only with a true address
    if (h.comm <= TetraDmoEvent::COMM_REPEATER || h.dst_type == 0U || h.src_type == 0U) h.mni = val(p, 24);
    h.msg = (uint8_t)val(p, 5);
    return p <= m_pdu_len;
  }

  // ---- sync burst: DMAC-SYNC (SCH/S 60 bits + SCH/H 124 bits) ----
  void dsb(const TetraBurst& b)
  {
    uint8_t t5[216];
    take(b, 34U + 94U, 120U, m_seq0, t5);
    if (!decode(t5, 120U)) return;
    std::memcpy(m_pdu, m_t1, 60);
    // system code 0xxx: a TMO synchronisation burst (EN 300 396-3 9.3.29)
    if (!m_pdu[0]) { m_sync_tmo++; return; }
    m_sync_dmo++;
    take(b, 34U + 252U, 216U, m_seq0, t5);
    if (!decode(t5, 216U)) return;
    std::memcpy(m_pdu + 60, m_t1, 124);
    m_pdu_len = 184;
    m_chan_quiet = 0;
    unsigned p = 4;
    const unsigned type = val(p, 2);
    Hdr h;
    h.comm = (uint8_t)val(p, 2);
    const unsigned link = val(p, 1);
    p += 1;                                          // gateway generated message
    p += 2;                                          // A/B channel usage
    const unsigned slot = val(p, 2), frame = val(p, 5);
    if (type == 1U) {                                // DPRES-SYNC: a repeater's or gateway's presence signal
      presence(b);
      return;
    }
    if (type != 0U) return;
    const bool links = h.comm == TetraDmoEvent::COMM_REPEATER || h.comm == TetraDmoEvent::COMM_REP_GATEWAY;
    h.master = !links || link;
    set_time(b, slot, frame, !h.master);
    if (links) m_rep_frames = 0;
    h.aie = (uint8_t)val(p, 2);
    p = 60;                                          // the rest of SCH/S
    h.relay = (uint16_t)val(p, 10);
    const bool fill = val(p, 1) != 0U;
    const bool frag = val(p, 1) != 0U;
    if (frag) p += 4;                                // number of fragments
    p += 2;                                          // frame countdown
    m_comm = h.comm;
    m_relay = h.comm != TetraDmoEvent::COMM_DIRECT ? h.relay : 0U;
    if (h.aie == 1U) { encrypted_signalling(); return; }
    if (!addresses(p, h, 0U)) return;
    unsigned end = fill ? strip_fill(p, 184U) : 184U;
    if (end < p) return;
    const unsigned msg_start = p - 5U;
    if (frag) {
      // the first part of a long message (SDS): the rest follows in DMAC-FRAG / DMAC-END on SCH/F
      if (m_frag_active && m_frag_hdr.src == h.src && m_frag_hdr.dst == h.dst && m_frag_hdr.msg == h.msg) return;
      frag_start(h, msg_start, end);
      return;
    }
    layer3(h, msg_start, end, true);
  }

  void presence(const TetraBurst& b)
  {
    unsigned p = 6;
    const unsigned comm = val(p, 2);
    if (comm == TetraDmoEvent::COMM_DIRECT) return;
    const bool gw = comm >= TetraDmoEvent::COMM_GATEWAY;
    const bool rep_function = gw ? m_pdu[10] != 0U : true;
    p = 14 + 6;
    const bool master = val(p, 1) != 0U || !(comm == 1U || comm == 3U || (comm == 2U && rep_function));
    p += 2 + 2;
    const unsigned slot = val(p, 2), frame = val(p, 5);
    set_time(b, slot, frame, !master);
    if (comm == 1U || comm == 3U || (comm == 2U && rep_function)) m_rep_frames = 0;
  }

  // ---- normal burst ----
  bool dnb(const TetraBurst& b, bool repeated)
  {
    if (b.type == TetraBurst::DNB_N) {
      // a whole slot: traffic during a call, else SCH/F (signalling, or a fragment of a long message)
      if (m_traffic && !m_frag_active) {
        if (!m_have_dcc) return false;
        // through a repeater each traffic slot comes twice: the master link's (slot 1), then the repeater's
        // (master slot 4 of the same frame); the second only if the first was missed
        if (repeated && m_tn == 4U && m_last_traffic_fn == m_fn) return false;
        take(b, 34U + 14U, 216U, m_seq, m_tch);
        take(b, 34U + 252U, 216U, m_seq + 216, m_tch + 216);
        m_stolen = false;
        m_last_traffic_fn = (uint8_t)m_fn;
        m_traffic_slots++;
        return true;
      }
      const uint8_t* seq = m_frag_active ? m_frag_seq : m_seq;
      if (!m_have_dcc && !m_frag_active) return false;
      // a fragment of a long message: through a repeater it comes twice in the same frame (master slot 1, then
      // the repeater's copy in slot 4); one of them is enough, a frame without either loses the message
      const bool frag_copy = m_frag_active && repeated && m_tn == 4U && m_frag_fn == m_fn;
      if (frag_copy) return false;
      uint8_t t5[432];
      take(b, 34U + 14U, 216U, seq, t5);
      take(b, 34U + 252U, 216U, seq + 216, t5 + 216);
      if (!decode(t5, 432U)) {
        TETRA_DMO_TRACE("SCH/F bad fn %u tn %u frag %d\n", m_fn, m_tn, (int)m_frag_active);
        if (m_frag_active) { if (repeated && m_tn == 1U) m_frag_miss_fn = (uint8_t)m_fn; else frag_abort(); }
        return false;
      }
      std::memcpy(m_pdu, m_t1, 268);
      m_pdu_len = 268;
      if (m_frag_active) m_frag_fn = (uint8_t)m_fn;
      m_frag_miss_fn = 0;
      mac_block(true);
      return false;
    }
    // training p: the first half slot is STCH; the second too if the first says so, else speech
    if (!m_have_dcc) return false;
    uint8_t t5[216];
    take(b, 34U + 14U, 216U, m_seq, t5);
    bool half2_stolen = false;
    if (decode(t5, 216U)) {
      std::memcpy(m_pdu, m_t1, 124);
      m_pdu_len = 124;
      half2_stolen = mac_block(false);
    } else half2_stolen = !m_traffic;
    if (half2_stolen || !m_traffic) {
      take(b, 34U + 252U, 216U, m_seq, t5);
      if (decode(t5, 216U)) { std::memcpy(m_pdu, m_t1, 124); m_pdu_len = 124; mac_block(false); }
      return false;
    }
    if (repeated && m_tn == 4U && m_last_traffic_fn == m_fn) return false;
    std::memset(m_tch, 0, 216);
    take(b, 34U + 252U, 216U, m_seq + 216, m_tch + 216);
    m_stolen = true;
    m_last_traffic_fn = (uint8_t)m_fn;
    m_traffic_slots++;
    return true;
  }

  // DMAC-DATA / FRAG / END / U-SIGNAL in m_pdu (SCH/F 268 bits or STCH 124). Returns whether the second half
  // slot is stolen too (STCH).
  bool mac_block(bool sch_f)
  {
    unsigned p = 0;
    const unsigned type = val(p, 2);
    if (type == 0U) {                                // DMAC-DATA
      const bool fill = val(p, 1) != 0U;
      const bool half2 = val(p, 1) != 0U;
      const bool frag = val(p, 1) != 0U;
      if (sch_f) frag_abort();
      if (val(p, 1)) return !sch_f && half2;         // null PDU
      p += 2;                                        // frame countdown
      Hdr h;
      h.aie = (uint8_t)val(p, 2);
      h.comm = m_comm; h.relay = m_relay; h.master = true;
      if (h.aie == 1U) { encrypted_signalling(); return !sch_f && half2; }
      if (!addresses(p, h, m_master_ssi)) return !sch_f && half2;
      const unsigned end = fill ? strip_fill(p, m_pdu_len) : m_pdu_len;
      if (end < p) return !sch_f && half2;
      const unsigned msg_start = p - 5U;
      if (frag && !sch_f && half2) {                 // DMAC-DATA + DMAC-END in one stolen slot
        frag_start(h, msg_start, end);
        std::memcpy(m_frag_seq, m_seq, sizeof(m_frag_seq));
        return true;
      }
      layer3(h, msg_start, end, true);
      return !sch_f && half2;
    }
    if (type == 1U) {                                // DMAC-FRAG (0) / DMAC-END (1)
      if (!sch_f && !m_frag_active) return false;
      const bool end_pdu = val(p, 1) != 0U;
      const bool fill = val(p, 1) != 0U;
      const unsigned end = fill ? strip_fill(4U, m_pdu_len) : m_pdu_len;
      if (!m_frag_active) return false;
      if (m_frag_len + (end - 4U) > FRAG_MAX) { frag_abort(); return false; }
      std::memcpy(m_frag + m_frag_len, m_pdu + 4, end - 4U);
      TETRA_DMO_TRACE("frag %s fn %u tn %u +%u\n", end_pdu ? "end" : "add", m_fn, m_tn, end - 4U);
      m_frag_len = (uint16_t)(m_frag_len + (end - 4U));
      if (end_pdu) {
        m_frag_active = false;
        std::memcpy(m_pdu, m_frag, m_frag_len);
        m_pdu_len = m_frag_len;
        layer3(m_frag_hdr, 0U, m_frag_len, true);
      }
      return false;
    }
    if (type == 3U) return !sch_f && val(p, 1) != 0U;   // DMAC-U-SIGNAL
    return false;
  }

  void frag_start(const Hdr& h, unsigned start, unsigned end)
  {
    if (end - start > FRAG_MAX) return;
    m_frag_active = true;
    m_frag_hdr = h;
    std::memcpy(m_frag, m_pdu + start, end - start);
    m_frag_len = (uint16_t)(end - start);
    m_frag_fn = 0; m_frag_miss_fn = 0;
    TETRA_DMO_TRACE("frag start fn %u tn %u len %u src %u\n", m_fn, m_tn, m_frag_len, h.src);
    // the fragments are scrambled with the colour code of this message's source
    const uint32_t ckey = h.comm != TetraDmoEvent::COMM_DIRECT ? h.relay : h.mni;
    const uint32_t dcc = ((ckey & 0x3FU) << 24) | (h.src & 0xFFFFFFU);
    std::memset(m_frag_seq, 0, sizeof(m_frag_seq));
    tetra_descramble(m_frag_seq, 432, (dcc << 2) | 3U);
  }
  void frag_abort() { if (m_frag_active) TETRA_DMO_TRACE("frag abort fn %u tn %u len %u\n", m_fn, m_tn, m_frag_len); m_frag_active = false; m_frag_miss_fn = 0; }

  // ---- layer 3 (DMCC), the message at m_pdu[start] (its 5-bit type) ----
  void layer3(const Hdr& h, unsigned start, unsigned end, bool)
  {
    unsigned p = start + 5U;
    const unsigned saved_len = m_pdu_len;
    m_pdu_len = end;
    switch (h.msg) {
    case DM_SETUP: case DM_CONNECT_ACK: case DM_OCCUPIED: circuit(h, p); break;
    case DM_SETUP_PRES:
      set_dcc(h.comm != TetraDmoEvent::COMM_DIRECT ? h.relay : h.mni, h.src);
      if (!m_in_call || m_call_dst != h.dst) {
        m_in_call = true; m_call_dst = h.dst; m_call_group = false; m_talker = h.src; m_call_enc = false;
        emit(TetraDmoEvent::CALL_SETUP, h);
      }
      m_traffic = true;
      break;
    case DM_RELEASE: {
      const uint8_t cause = h.aie == 0U ? (uint8_t)val(p, 4) : 0U;
      end_call(h, cause);
      break;
    }
    case DM_TX_CEASED: {
      p += 7;
      if (val(p, 1)) p += 9; else p += 1;
      p += 1;
      if (val(p, 1)) p += 12;
      m_prio = (uint8_t)val(p, 2);
      const uint8_t cause = h.aie == 0U ? (uint8_t)val(p, 4) : 0U;
      if (m_in_call && m_traffic) { TetraDmoEvent e = event(TetraDmoEvent::TX_CEASED, h); e.cause = cause; send(e); m_talker = 0; }
      m_traffic = false;
      break;
    }
    case DM_RESERVED: {
      p += 1;
      const unsigned remaining = val(p, 6);
      m_traffic = false;
      // no reservation left, in a frame where it is announced (6, 12, 18): the call is over
      if (remaining == 0U && (m_fn == 6U || m_fn == 12U || m_fn == 18U)) { if (m_in_call) end_call(h, 0); break; }
      if (!m_in_call) {
        m_in_call = true; m_call_dst = h.dst; m_talker = 0;
        emit(TetraDmoEvent::CALL_LATE, h);
      }
      break;
    }
    case DM_INFO: {
      if (h.aie != 0U || val(p, 3) != 0U) break;
      p += 24;                                       // MNI part of the TSI
      const uint32_t ssi = val(p, 24);
      if (p > m_pdu_len || !m_in_call || ssi == m_talker) break;
      m_talker = ssi;
      Hdr h2 = h; h2.src = ssi;
      emit(TetraDmoEvent::TALKER, h2);
      break;
    }
    case DM_SDS_UDATA: case DM_SDS_DATA: sds(h, p); break;
    default: break;
    }
    m_pdu_len = saved_len;
  }

  // DM-SETUP, DM-CONNECT-ACK, DM-OCCUPIED (EN 300 396-3 tables 31-36)
  void circuit(const Hdr& h, unsigned p)
  {
    p += 11;
    p += 4;                                          // circuit mode type
    p += 4;
    const uint8_t prio = (uint8_t)val(p, 2);
    bool e2e = false, group = false;
    if (h.aie == 0U) { e2e = val(p, 1) != 0U; group = val(p, 1) != 0U; }
    if (p > m_pdu_len) return;
    const bool new_call = !m_in_call || m_call_dst != h.dst;
    const bool new_tx = (h.msg == DM_SETUP && (h.src != m_master_ssi || !m_traffic)) || (h.msg == DM_CONNECT_ACK && !m_traffic);
    m_prio = prio;
    set_dcc(h.comm != TetraDmoEvent::COMM_DIRECT ? h.relay : h.mni, h.src);
    m_master_ssi = h.src;
    m_mni = h.mni;
    if (new_call) {
      m_in_call = true; m_call_dst = h.dst; m_call_group = group; m_call_enc = e2e || h.aie != 0U; m_talker = h.src;
      emit(h.msg == DM_OCCUPIED ? TetraDmoEvent::CALL_LATE : TetraDmoEvent::CALL_SETUP, h);
    } else if (new_tx || h.src != m_talker) {
      m_talker = h.src; m_call_enc = e2e || h.aie != 0U;
      emit(TetraDmoEvent::TALKER, h);
    }
    m_traffic = true;
  }

  void sds(const Hdr& h, unsigned p)
  {
    static const uint8_t udd_len[5] = {16, 32, 64, 0, 16};
    p += 4 + 1 + 2;                                  // time remaining, short data flag, reserved
    const bool fcs = val(p, 1) != 0U;
    if (h.aie != 0U) { encrypted_signalling(); return; }
    TetraDmoEvent e = event(TetraDmoEvent::SDS, h);
    e.group = false; e.encrypted = false;
    if (val(p, 1)) { if (val(p, 4) == 1U) { p += 24; e.src = val(p, 24); } }   // source address extension
    const unsigned sdti = val(p, 4);
    if (sdti > 4U) return;
    const unsigned n = sdti == 3U ? val(p, 11) : udd_len[sdti];
    if (p + n > m_pdu_len || n > FRAG_MAX) return;
    (void)fcs;
    e.sds_type = (uint8_t)sdti;
    if (sdti == 4U) { unsigned q = p; e.status = (uint16_t)val(q, 16); }
    else { e.bits = m_pdu + p; e.nbits = (uint16_t)n; }
    // the same message again (repeated by a repeater, or sent twice): once only
    uint32_t sum = e.src * 31U + e.dst * 7U + n;
    for (unsigned i = 0; i < n; i++) sum = sum * 3U + m_pdu[p + i];
    if (sum == m_last_sds && m_bursts - m_last_sds_at < 300U) return;
    m_last_sds = sum; m_last_sds_at = m_bursts;
    send(e);
  }

  void end_call(const Hdr& h, uint8_t cause)
  {
    if (m_in_call) { TetraDmoEvent e = event(TetraDmoEvent::CALL_END, h); e.cause = cause; send(e); }
    m_in_call = false; m_traffic = false; m_talker = 0;
  }
  void lost()
  {
    if (m_in_call) { Hdr h{}; h.comm = m_comm; h.relay = m_relay; TetraDmoEvent e = event(TetraDmoEvent::CALL_END, h); e.cause = CAUSE_LOST; send(e); }
    m_in_call = false; m_traffic = false; m_talker = 0; m_have_dcc = false; m_time_valid = false; m_frag_active = false;
    m_rep_frames = 0xFFFF;
  }
  void encrypted_signalling()
  {
    Hdr h{}; h.comm = m_comm; h.relay = m_relay;
    TetraDmoEvent e = event(TetraDmoEvent::ENCRYPTED, h); e.encrypted = true; send(e);
  }

  TetraDmoEvent event(uint8_t type, const Hdr& h) const
  {
    TetraDmoEvent e{};
    e.type = type; e.comm = h.comm; e.relay = h.comm != TetraDmoEvent::COMM_DIRECT ? h.relay : 0U;
    e.dst = h.dst; e.src = h.src; e.mni = h.mni;
    e.group = m_call_group; e.encrypted = m_call_enc; e.priority = m_prio;
    e.tn = (uint8_t)m_tn; e.fn = (uint8_t)m_fn;
    return e;
  }
  void emit(uint8_t type, const Hdr& h) { send(event(type, h)); }
  void send(const TetraDmoEvent& e) { if (m_ev) m_ev(m_ev_ctx, e); }

  static constexpr unsigned FRAG_MAX = 1200U;       // bits of a fragmented message (a 140-character text fits)

  uint8_t m_seq0[432] = {}, m_seq[432] = {}, m_frag_seq[432] = {};
  uint8_t m_t4[432] = {}, m_t3[1152] = {}, m_t1[288] = {};
  uint16_t m_surv[288] = {};
  uint8_t m_pdu[FRAG_MAX] = {}, m_frag[FRAG_MAX] = {};
  unsigned m_pdu_len = 0;
  uint16_t m_frag_len = 0;
  Hdr m_frag_hdr{};
  uint8_t m_tch[432] = {};
  bool m_stolen = false, m_time_valid = false, m_have_dcc = false, m_in_call = false, m_traffic = false;
  bool m_frag_active = false, m_call_group = false, m_call_enc = false;
  uint32_t m_dcc = 0, m_master_ssi = 0, m_call_dst = 0, m_talker = 0, m_mni = 0;
  uint32_t m_ref_sample = 0, m_ref_idx = 0;
  float m_ref_frac = 0.0f;
  unsigned m_tn = 0, m_fn = 0;
  uint16_t m_rep_frames = 0, m_relay = 0, m_chan_quiet = 0;
  uint8_t m_comm = 0, m_prio = 0, m_last_traffic_fn = 0, m_frag_fn = 0, m_frag_miss_fn = 0;
  uint32_t m_crc_good = 0, m_crc_bad = 0, m_traffic_slots = 0, m_bursts = 0, m_last_sds = 0, m_last_sds_at = 0;
  uint32_t m_sync_dmo = 0, m_sync_tmo = 0;
  EventFn m_ev = nullptr;
  void* m_ev_ctx = nullptr;
};

}  // namespace dv
