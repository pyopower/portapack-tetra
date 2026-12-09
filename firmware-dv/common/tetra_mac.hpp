// TETRA downlink signalling for the PortaPack M4 (no heap): SCH/F, SCH/HD and STCH blocks (EN 300 392-2 8.3.1)
// -> MAC-RESOURCE headers (21.4.3.1) -> address (SSI / usage marker) and channel allocation (21.5.2).
// A MAC-RESOURCE whose address is "SSI + usage marker" (type 110) binds the downlink usage marker of a traffic
// channel to that SSI (the GSSI of a group call, 23.5.5): with it the voice path can play only chosen groups.
// The address and the channel allocation flag stay clear in encrypted PDUs (EN 300 392-7 6.7.1.2).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include "tetra_voice.hpp"

namespace dv {

struct TetraResource {
  uint32_t ssi;          // SSI / USSI / SMI (24 bits), 0 for an event label alone
  uint16_t carrier;      // allocated carrier number (valid with has_alloc and !alloc_unread)
  uint8_t addr_type;     // 1 SSI, 2 event label, 3 USSI, 4 SMI, 5 SSI+event label, 6 SSI+usage marker, 7 SMI+event label
  uint8_t usage_marker;  // with addr_type 6
  uint8_t enc_mode;      // 0 = clear
  uint8_t timeslots;     // allocated timeslots, bit 3 = TN1 .. bit 0 = TN4
  uint8_t up_down;       // 1 downlink, 2 uplink, 3 both, 0 augmented
  uint8_t alloc_type;    // 0 replace, 1 additional, 2 quit, 3 replace + CSS
  bool has_alloc, alloc_unread;
  uint8_t tn, fn, mn;    // where the block was received (0 = time unknown)
  // CMCE PDU in the TM-SDU (clear, not fragmented, LLC basic link): 0xFF = none / not read
  uint8_t cmce;          // 7 D-SETUP, 11 D-TX-GRANTED, 2 D-CONNECT, 9 D-TX-CEASED, 6 D-RELEASE, ...
  uint16_t call_id;      // D-SETUP, D-TX-GRANTED, D-CONNECT, D-TX-CEASED, D-RELEASE
  uint32_t party;        // D-SETUP calling party / D-TX-GRANTED transmitting party SSI (0 = absent)
  uint8_t basic_service; // D-SETUP basic service information (bit 4 = end-to-end encryption)
};

// a neighbour cell from D-NWRK-BROADCAST (EN 300 392-2 18.4.1.4.1, 18.5.17)
struct TetraNeighbour {
  uint16_t carrier;      // main carrier number
  uint16_t la;           // location area (0 = not sent)
  uint8_t cell_id;
  uint8_t band, offset;  // main carrier number extension (band 0 = not sent: the serving cell's)
};

enum : uint8_t { CMCE_NONE = 0xFF, CMCE_D_CONNECT = 2, CMCE_D_RELEASE = 6, CMCE_D_SETUP = 7, CMCE_D_TX_CEASED = 9,
                 CMCE_D_TX_GRANTED = 11 };

class TetraMac {
public:
  // decoded MAC-RESOURCE headers are handed to this function
  typedef void (*Sink)(void* ctx, const TetraResource& r);
  void set_sink(Sink s, void* ctx) { m_sink = s; m_ctx = ctx; }

  // one signalling block of descrambled type-5 bits: 432 (SCH/F) or 216 (SCH/HD, STCH). Returns true when the CRC
  // matched. second_half_stolen tells (for an STCH) whether the next half slot is also signalling.
  bool block(const uint8_t* t5, unsigned n, uint8_t tn, uint8_t fn, uint8_t mn)
  {
    uint8_t* t4 = m_t4;
    uint8_t* t3 = m_t3;
    const bool full = n == 432U;
    tetra_deinterleave(t5, t4, n, full ? 103U : 101U);
    tetra_depuncture23(t4, t3, n);
    const unsigned nbits = full ? 288U : 144U;            // type-2: info + CRC 16 + tail 4
    tetra_viterbi1614(t3, nbits, m_t1, m_surv);
    if (!tetra_crc16_ok(m_t1, nbits - 4U)) { m_crc_bad++; return false; }
    m_crc_good++;
    m_tn = tn; m_fn = fn; m_mn = mn;
    m_second_stolen = false;
    parse(nbits - 20U);
    return true;
  }

  bool second_half_stolen() const { return m_second_stolen; }   // after an STCH block
  uint32_t crc_good() const { return m_crc_good; }
  uint32_t crc_bad() const { return m_crc_bad; }
  uint32_t resources() const { return m_res; }
  uint32_t main_carrier_hz() const { return m_main_hz; }   // from SYSINFO, 0 = not seen
  // SYSINFO details: location area, BS service details (12 bits, bit 1 = air interface encryption), minimum RX
  // level for access (-125 + 5n dBm), the hyperframe / cipher key flag (1 = a cipher key is broadcast)
  uint16_t la() const { return m_la; }
  uint16_t bs_services() const { return m_services; }
  uint8_t rxlev_min() const { return m_rxlev_min; }
  uint8_t ms_txpwr_max() const { return m_txpwr_max; }
  bool cck_broadcast() const { return m_cck; }
  uint16_t hyper_or_cck() const { return m_hyper_cck; }
  uint8_t opt_flag() const { return m_opt_flag; }
  uint32_t opt_value() const { return m_opt_val; }
  uint16_t subscriber_class() const { return m_subclass; }
  // MAC-RESOURCE PDUs with an encrypted (air interface) or clear TM-SDU
  uint32_t res_encrypted() const { return m_res_enc; }
  uint32_t res_clear() const { return m_res_clear; }
  // short data (D-SDS-DATA, CMCE 15) and status (D-STATUS, 8) in clear: from, to, type (0..3 data-1..4, 4 status),
  // the user data bits (0/1 per byte) and their number
  typedef void (*SdsFn)(void* ctx, uint32_t from, uint32_t to, uint8_t type, const uint8_t* bits, unsigned n);
  void set_sds_sink(SdsFn f, void* ctx) { m_sds = f; m_sds_ctx = ctx; }
  uint32_t sysinfo_count() const { return m_sysinfo; }
  void forget_cell() { m_main_hz = 0; m_nb_count = 0; }
  // neighbour cells (last D-NWRK-BROADCAST)
  unsigned neighbours() const { return m_nb_count; }
  const TetraNeighbour& neighbour(unsigned i) const { return m_nb[i]; }
  uint32_t nwrk_count() const { return m_nwrk; }
  // a carrier number of this cell as a frequency (band / offset of its SYSINFO), 0 = unknown
  uint32_t carrier_hz(unsigned carrier) const
  {
    static const int32_t OFFSET_HZ[4] = {0, 6250, -6250, 12500};
    if (m_band < 1U || m_band > 9U) return 0;
    return m_band * 100000000U + carrier * 25000U + (uint32_t)OFFSET_HZ[m_offset & 3U];
  }
  // a neighbour's main carrier frequency (its own band / offset if sent, else the serving cell's), 0 = unknown
  uint32_t neighbour_hz(unsigned i) const
  {
    static const int32_t OFFSET_HZ[4] = {0, 6250, -6250, 12500};
    const TetraNeighbour& c = m_nb[i];
    const unsigned band = c.band ? c.band : m_band, off = c.band ? c.offset : m_offset;
    if (band < 1U || band > 9U) return 0;
    return band * 100000000U + c.carrier * 25000U + (uint32_t)OFFSET_HZ[off & 3U];
  }
  uint16_t reselect_params() const { return m_resel; }

private:
  unsigned val(unsigned pos, unsigned n) const
  {
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++) v = (v << 1) | m_bits[pos + i];
    return v;
  }

  // end of a TM-SDU without its fill bits (a 1 then 0s up to the end), when the PDU says it has them
  unsigned strip_fill(unsigned start, unsigned end, bool fill) const
  {
    if (!fill) return end;
    while (end > start && m_bits[end - 1] == 0U) end--;
    return end > start ? end - 1U : start;
  }

  void frag_append(unsigned from, unsigned to)
  {
    for (unsigned i = from; i < to; i++) {
      if (m_frag_len >= sizeof(m_frag)) { m_frag_on = false; return; }
      m_frag[m_frag_len++] = m_bits[i];
    }
  }

  // the PDUs of one MAC block (23.4.3.3: association of several PDUs; nothing follows a Null PDU)
  void parse(unsigned nbits)
  {
    unsigned p = 0;
    while (p + 16U <= nbits) {
      const unsigned type = val(p, 2);
      if (type == 0U) {                                     // MAC-RESOURCE
        const unsigned enc = val(p + 4, 2), li = val(p + 7, 6), at = val(p + 13, 3);
        if (at == 0U) return;                               // Null PDU
        unsigned end;
        if (li == 62U) { end = nbits; m_second_stolen = true; }   // second half slot stolen
        else if (li == 63U) end = nbits;                    // start of fragmentation: rest of the block
        else if (li == 0U || li > 58U) return;              // reserved
        else end = p + li * 8U < nbits ? p + li * 8U : nbits;
        TetraResource r = {};
        r.cmce = CMCE_NONE;
        r.addr_type = (uint8_t)at; r.enc_mode = (uint8_t)enc;
        r.tn = m_tn; r.fn = m_fn; r.mn = m_mn;
        unsigned q = p + 16U;
        if (at != 2U) { r.ssi = val(q, 24); q += 24U; }
        if (at == 2U || at == 5U || at == 7U) q += 10U;     // event label
        if (at == 6U) { r.usage_marker = (uint8_t)val(q, 6); q += 6U; }
        if (q + 3U > end) return;
        if (val(q++, 1)) q += 4U;                           // power control
        if (val(q++, 1)) q += 8U;                           // basic slot granting
        r.has_alloc = val(q++, 1) != 0U;
        bool sdu_ok = enc == 0U;                              // TM-SDU readable here: clear
        if (r.has_alloc) {
          if (enc != 0U) r.alloc_unread = true;             // ciphertext from here on
          else if (q + 22U <= end) {
            r.alloc_type = (uint8_t)val(q, 2); r.timeslots = (uint8_t)val(q + 2, 4);
            r.up_down = (uint8_t)val(q + 6, 2); r.carrier = (uint16_t)val(q + 10, 12);
            // rest of the element (21.5.2), to find the TM-SDU
            q += 22U;
            if (q < end && val(q, 1)) q += 10U;             // extended carrier numbering
            q += 1U;
            if (q + 2U <= end && val(q, 2) == 0U) q += 2U;  // monitoring pattern 00: frame 18 monitoring pattern
            q += 2U;
            if (r.up_down == 0U) sdu_ok = false;            // augmented allocation: not followed
          } else { r.alloc_unread = true; sdu_ok = false; }
        }
        if (li == 63U) {                                     // first fragment: the TM-SDU goes on in MAC-FRAG / MAC-END
          m_frag_on = sdu_ok;
          m_frag_len = 0;
          m_frag_tn = m_tn;
          if (sdu_ok) { m_frag_res = r; frag_append(q, strip_fill(q, end, val(p + 2, 1) != 0U)); }
        } else if (sdu_ok) {
          read_sdu(r, q, strip_fill(q, end, val(p + 2, 1) != 0U));
        }
        m_res++;
        if (enc) m_res_enc++; else m_res_clear++;
        if (m_sink) m_sink(m_ctx, r);
        if (li >= 62U) return;
        p = end;
      } else if (type == 1U) {                              // MAC-FRAG (rest of the block) or MAC-END
        const bool fill = val(p + 3, 1) != 0U;
        if (val(p + 2, 1) == 0U) {                          // MAC-FRAG: the rest of the block
          if (m_frag_on && m_frag_tn == m_tn) frag_append(p + 4U, strip_fill(p + 4U, nbits, fill));
          return;
        }
        const unsigned li = val(p + 5, 6);                  // MAC-END
        if (li == 0U || li > 58U) return;
        const unsigned end = p + li * 8U < nbits ? p + li * 8U : nbits;
        unsigned q = p + 11U;
        if (val(q++, 1)) q += 8U;                           // basic slot granting
        if (val(q++, 1)) m_frag_on = false;                 // channel allocation here: not followed
        if (m_frag_on && m_frag_tn == m_tn && q <= end) {
          frag_append(q, strip_fill(q, end, fill));
          if (m_frag_on) {
            TetraResource r = m_frag_res;
            const uint8_t* keep = m_bits;
            m_bits = m_frag;
            read_sdu(r, 0, m_frag_len);
            m_bits = keep;
            m_res++;
            if (m_sink && r.cmce != CMCE_NONE) m_sink(m_ctx, r);
          }
        }
        m_frag_on = false;
        p = end;
      } else {
        // broadcast: SYSINFO (21.4.4.1) in a half-slot block (BNCH) gives the cell's main carrier
        if (type == 2U && nbits == 124U && val(p + 2, 2) == 0U) {
          static const int32_t OFFSET_HZ[4] = {0, 6250, -6250, 12500};
          const unsigned carrier = val(p + 4, 12), band = val(p + 16, 4), off = val(p + 20, 2);
          if (band >= 1U && band <= 9U) {
            m_main_hz = band * 100000000U + carrier * 25000U + (uint32_t)OFFSET_HZ[off];
            m_band = (uint8_t)band; m_offset = (uint8_t)off;
          }
          m_txpwr_max = (uint8_t)val(p + 28, 3);
          m_rxlev_min = (uint8_t)val(p + 31, 4);
          m_cck = val(p + 43, 1) != 0U;
          m_hyper_cck = (uint16_t)val(p + 44, 16);          // hyperframe number, or the cipher key identifier
          m_opt_flag = (uint8_t)val(p + 60, 2);
          // flag 3: extended services broadcast, in sections (2 bits): section 0 has the security information
          if (m_opt_flag == 3U && val(p + 62, 2) == 0U) m_opt_val = val(p + 62, 20) | 0x100000U;   // bit 20: seen
          m_subclass = (uint16_t)val(p + 96, 16);
          m_la = (uint16_t)val(p + 82, 14);                 // MLE part (D-MLE-SYSINFO): LA, subscriber class,
          m_services = (uint16_t)val(p + 112, 12);          // BS service details
          m_sysinfo++;
        }
        return;                                             // ACCESS-DEFINE / MAC-D-BLCK
      }
    }
  }

  // LLC (basic link) -> MLE -> CMCE (EN 300 392-2 21.2, 18.5, 14.7)
  void read_sdu(TetraResource& r, unsigned q, unsigned end)
  {
    if (q + 4U > end) return;
    const unsigned llc = val(q, 4); q += 4U;
    if (llc == 0U || llc == 4U) q += 2U;                   // BL-ADATA: N(R), N(S)
    else if (llc == 1U || llc == 5U) q += 1U;              // BL-DATA: N(S)
    else if (llc != 2U && llc != 6U) return;               // BL-UDATA has no header; others not followed
    if (llc >= 4U) { if (end < q + 32U) return; end -= 32U; }   // FCS at the end
    if (q + 6U > end) return;
    const unsigned pd = val(q, 3);                         // MLE protocol discriminator: 2 CMCE, 5 MLE
    if (pd == 5U) { if (val(q + 3, 3) == 2U) read_nwrk_broadcast(q + 6U, end); return; }
    if (q + 8U > end || pd != 2U) return;
    q += 3U;
    const unsigned type = val(q, 5); q += 5U;
    r.cmce = (uint8_t)type;
    auto party = [&](unsigned p) -> unsigned {             // P-bit + party type identifier + address
      if (p + 1U > end || !val(p, 1)) return p + 1U;
      p++;
      if (p + 2U > end) return end;
      const unsigned t = val(p, 2); p += 2U;
      if (t == 0U) p += 8U;                                // SNA
      else if (p + 24U <= end) { r.party = val(p, 24); p += (t == 2U) ? 48U : 24U; }
      return p;
    };
    if (type == CMCE_D_SETUP) {
      if (q + 40U > end) return;
      r.call_id = (uint16_t)val(q, 14);
      r.basic_service = (uint8_t)val(q + 20, 8);
      q += 14U + 4U + 1U + 1U + 8U + 2U + 1U + 4U;          // ... call priority
      if (!val(q++, 1)) return;                            // O-bit
      if (q < end && val(q, 1)) q += 7U; else q += 1U;     // notification indicator
      if (q < end && val(q, 1)) q += 25U; else q += 1U;    // temporary address
      party(q);
    } else if (type == CMCE_D_TX_GRANTED) {
      if (q + 20U > end) return;
      r.call_id = (uint16_t)val(q, 14);
      q += 14U + 2U + 1U + 1U + 1U;
      if (!val(q++, 1)) return;
      if (q < end && val(q, 1)) q += 7U; else q += 1U;     // notification indicator
      party(q);
    } else if (type == CMCE_D_CONNECT || type == CMCE_D_TX_CEASED || type == CMCE_D_RELEASE || type == 3U) {   // 3: D-CONNECT-ACK
      if (q + 14U <= end) r.call_id = (uint16_t)val(q, 14);
    } else if ((type == 15U || type == 8U) && m_sds) {
      // D-SDS-DATA (14.7.1.10) / D-STATUS (14.7.1.11): calling party, then the data or the pre-coded status
      if (q + 2U > end) return;
      const unsigned t = val(q, 2); q += 2U;
      uint32_t from = 0;
      if (t == 0U) q += 8U;
      else { if (q + 24U > end) return; from = val(q, 24); q += (t == 2U) ? 48U : 24U; }
      if (type == 8U) {
        if (q + 16U <= end) m_sds(m_sds_ctx, from, r.ssi, 4U, m_bits + q, 16U);
        return;
      }
      if (q + 2U > end) return;
      const unsigned sdti = val(q, 2); q += 2U;
      static const uint16_t LEN[3] = {16, 32, 64};
      unsigned n;
      if (sdti < 3U) n = LEN[sdti];
      else { if (q + 11U > end) return; n = val(q, 11); q += 11U; }
      if (q + n > end) n = end > q ? end - q : 0U;          // cut (not all fragments): what there is
      m_sds(m_sds_ctx, from, r.ssi, (uint8_t)sdti, m_bits + q, n);
    }
  }

  // D-NWRK-BROADCAST: cell re-select parameters, cell load, [network time], [neighbour cells]
  void read_nwrk_broadcast(unsigned q, unsigned end)
  {
    if (q + 19U > end) return;
    const unsigned resel = val(q, 16);
    q += 18U;
    unsigned n = 0;
    TetraNeighbour nb[7];
    if (val(q++, 1)) {                                     // O-bit
      if (q < end && val(q, 1)) q += 49U; else q += 1U;    // TETRA network time
      if (q + 4U <= end && val(q, 1)) {
        n = val(q + 1, 3); q += 4U;
        static const uint8_t W[10] = {10, 10, 14, 14, 3, 4, 16, 12, 5, 6};
        for (unsigned i = 0; i < n; i++) {
          if (q + 23U > end) return;
          TetraNeighbour& c = nb[i];
          c = TetraNeighbour{};
          c.cell_id = (uint8_t)val(q, 5);
          c.carrier = (uint16_t)val(q + 10, 12);
          q += 22U;
          if (val(q++, 1)) {                               // O-bit: type-2 elements
            for (unsigned k = 0; k < 10; k++) {
              if (q >= end) return;
              if (!val(q++, 1)) continue;
              if (q + W[k] > end) return;
              if (k == 0) { c.band = (uint8_t)val(q, 4); c.offset = (uint8_t)val(q + 4, 2); }
              if (k == 3) c.la = (uint16_t)val(q, 14);
              q += W[k];
            }
          }
        }
      }
    }
    m_resel = resel;
    m_nb_count = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) m_nb[i] = nb[i];
    m_nwrk++;
  }

  const uint8_t* m_bits = m_t1;
  uint8_t m_frag[1024] = {};
  unsigned m_frag_len = 0;
  bool m_frag_on = false;
  uint8_t m_frag_tn = 0;
  TetraResource m_frag_res = {};
  TetraNeighbour m_nb[7] = {};
  uint8_t m_nb_count = 0;
  uint16_t m_resel = 0;
  uint8_t m_band = 0, m_offset = 0;
  uint32_t m_nwrk = 0;

  uint8_t m_t1[288] = {}, m_t4[432] = {}, m_t3[1152] = {};
  uint16_t m_surv[288] = {};
  Sink m_sink = nullptr;
  void* m_ctx = nullptr;
  uint32_t m_crc_good = 0, m_crc_bad = 0, m_res = 0, m_main_hz = 0, m_sysinfo = 0;
  uint32_t m_res_enc = 0, m_res_clear = 0;
  uint16_t m_la = 0, m_services = 0;
  uint8_t m_rxlev_min = 0, m_txpwr_max = 0;
  bool m_cck = false;
  uint16_t m_hyper_cck = 0, m_subclass = 0;
  uint8_t m_opt_flag = 0;
  uint32_t m_opt_val = 0;
  SdsFn m_sds = nullptr;
  void* m_sds_ctx = nullptr;
  uint8_t m_tn = 0, m_fn = 0, m_mn = 0;
  bool m_second_stolen = false;
};

}  // namespace dv
