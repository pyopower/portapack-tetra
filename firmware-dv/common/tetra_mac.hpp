// TETRA downlink signalling for the PortaPack M4 (no heap): SCH/F, SCH/HD and STCH blocks (EN 300 392-2 8.3.1)
// -> MAC-RESOURCE headers (21.4.3.1) -> address (SSI / usage marker) and channel allocation (21.5.2).
// A MAC-RESOURCE whose address is "SSI + usage marker" (type 110) binds the downlink usage marker of a traffic
// channel to that SSI (the GSSI of a group call, 23.5.5): with it the voice path can play only chosen groups.
// The address and the channel allocation flag stay clear in encrypted PDUs (EN 300 392-7 6.7.1.2); with the user's key
// (TEA1/2/3, set_key) the rest is decrypted as M17Forge does (core/tetra/tetra_dl.c), the address read back from the ESI.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include "tetra_voice.hpp"
#include "tetra_tea.h"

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
  bool air_dec;          // air interface encrypted (enc_mode), decrypted with the user's key: read as if clear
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

  // one signalling block of descrambled type-5 soft bits: 432 (SCH/F) or 216 (SCH/HD, STCH). Returns true when the CRC
  // matched. second_half_stolen tells (for an STCH) whether the next half slot is also signalling.
  // half: 1 for the second half slot (its key stream starts at bit 216)
  bool block(const uint8_t* t5, unsigned n, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t half = 0)
  {
    const bool full = n == 432U;
    m_second_stolen = false;
    const unsigned nbits = full ? 288U : 144U;            // type-2: info + CRC 16 + tail 4
    tetra_decode23(t5, n, full ? 103U : 101U, m_t1, m_surv);
    if (!tetra_crc16_ok(m_t1, nbits - 4U)) { m_crc_bad++; return false; }
    m_crc_good++;
    m_tn = tn; m_fn = fn; m_mn = mn;
    note_time(mn);
    m_ks_base = half ? 216U : 0U;
    parse(nbits - 20U);
    return true;
  }

  bool second_half_stolen() const { return m_second_stolen; }   // after an STCH block

  // The user's key for this cell (nullptr: none), the cell's colour code and the frequency received (0: unknown, the
  // main carrier's number then). A new key is judged again from the start
  void set_key(const tetra_key_t* k, unsigned cc, uint32_t rx_hz)
  {
    if (k && k != m_judged) { m_judged = k; m_key_bad = m_key_sure = 0; m_key_wrong = false; m_ks_slot = 0; }
    if (cc != m_cc || rx_hz != m_rx_hz) m_ks_slot = 0;
    m_key = k; m_cc = (uint8_t)cc; m_rx_hz = rx_hz;
  }
  void forget_key() { m_key = m_judged = nullptr; }                  // the keys changed: judged again by the next set_key
  // another carrier: nothing half received goes on there. Another cell: its hyperframe comes with its SYSINFO (the old
  // one's made wrong key streams, and a right key was judged wrong). What is known of the key stays: a look at a
  // neighbour gave a wrong one a new chance each time
  void retuned(bool new_cell)
  {
    m_frag_on = false;
    if (new_cell) { m_hyper_ok = false; m_last_mn = 0; m_ks_slot = 0; }
  }
  bool key_wrong() const { return m_key_wrong; }
  bool key_good() const { return m_key_sure >= KEY_SURE && !m_key_wrong; }
  uint32_t decrypted() const { return m_decrypted; }
  bool hyper_known() const { return m_hyper_ok; }
  // a traffic timeslot's key stream (432 bits, MSB first), for its speech; nullptr: no key, or the time not known
  const uint8_t* slot_keystream(uint8_t tn, uint8_t fn, uint8_t mn)
  {
    if (!key_good()) return nullptr;
    note_time(mn);
    return keystream(tn, fn, mn) ? m_ks : nullptr;
  }
  // the bits of one MAC block already decoded (host tests: no channel coding)
  void parse_decoded(const uint8_t* bits, unsigned nbits, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t half = 0)
  {
    for (unsigned i = 0; i < nbits && i < sizeof(m_t1); i++) m_t1[i] = bits[i];
    m_tn = tn; m_fn = fn; m_mn = mn;
    note_time(mn);
    m_ks_base = half ? 216U : 0U;
    m_second_stolen = false;
    parse(nbits);
  }
  uint32_t crc_good() const { return m_crc_good; }
  void forgive() { m_crc_bad--; }                         // the last bad block was of a burst not seen (TetraTraffic::guess)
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
    return hz_of(m_band, carrier, m_offset);
  }
  // a neighbour's main carrier frequency (its own band / offset if sent, else the serving cell's), 0 = unknown
  uint32_t neighbour_hz(unsigned i) const
  {
    const TetraNeighbour& c = m_nb[i];
    return c.band ? hz_of(c.band, c.carrier, c.offset) : carrier_hz(c.carrier);
  }
  uint16_t reselect_params() const { return m_resel; }
  uint32_t net_time() const { return m_time; }
  uint32_t net_zone() const { return m_zone; }

private:
  // band, carrier number and offset (SYSINFO) as a frequency, 0 = not a band
  static __attribute__((noinline)) uint32_t hz_of(unsigned band, unsigned carrier, unsigned off)
  {
    static const int16_t OFFSET_HZ[4] = {0, 6250, -6250, 12500};
    if (band < 1U || band > 9U) return 0;
    return band * 100000000U + carrier * 25000U + (uint32_t)(int32_t)OFFSET_HZ[off & 3U];
  }

  // the hyperframe goes on when the multiframe number wraps (60 -> 1); SYSINFO sets it again
  void note_time(uint8_t mn)
  {
    if (!mn) return;
    if (m_last_mn && mn < m_last_mn) m_hn++;
    m_last_mn = mn;
  }

  // the timeslot's key stream (EN 300 392-7 6.3): the key changed by TB5 for the carrier received, the location area
  // and the colour code; the timeslot's time as its initial value. Made once a timeslot
  bool keystream(uint8_t tn, uint8_t fn, uint8_t mn)
  {
#if TETRA_DV_NO_TEA
    (void)tn; (void)fn; (void)mn;
    return false;                                         // an external app: no room for the ciphers
#endif
    if (!m_key || m_key->alg == TETRA_TEA_NONE || !m_hyper_ok || !m_sysinfo || !tn || !fn || !mn) return false;
    const uint32_t slot = (uint32_t)tn | (uint32_t)fn << 3 | (uint32_t)mn << 8 | (uint32_t)m_hn << 14;
    if (slot == m_ks_slot) return true;
    unsigned cn = m_main_cn;
    if (m_rx_hz && m_band) {
      const int32_t d = (int32_t)(m_rx_hz - carrier_hz(0));
      if (d < 0) return false;
      cn = (unsigned)((d + 12500) / 25000);
    }
    uint8_t eck[TETRA_KEY_BYTES];
    tetra_tb5(m_key->ck, cn, m_la, m_cc, eck);
    if (!tetra_tea(m_key->alg, eck, tetra_tea_iv(tn, fn, mn, m_hn), m_ks, TETRA_KS_BYTES)) return false;
    m_ks_slot = slot;
    return true;
  }

  // bits from .. to of the block, with the key stream from the block's start on (each TM-SDU starts it again, 6.4.2.2)
  void decrypt(unsigned from, unsigned to)
  {
    for (unsigned i = from, k = m_ks_base; i < to && k < 432U; i++, k++) m_t1[i] ^= (uint8_t)((m_ks[k >> 3] >> (7U - (k & 7U))) & 1U);
  }

  // A decrypted TM-SDU with an MLE protocol discriminator there isn't (18.5.21), or a CMCE PDU type there isn't
  // (14.7.1), was decrypted with the wrong key or time: a run of them says the key is wrong. And until enough in a row
  // make sense nothing decrypted is acted on: a wrong key's channel allocation takes the receiver to a carrier there isn't
  void judge(unsigned q, unsigned end)
  {
    if (q + 4U > end) return;
    const unsigned llc = val(q, 4);
    if (llc > 7U) return;
    q += 4U + ((llc & 3U) == 0U ? 2U : (llc & 3U) == 1U ? 1U : 0U);
    if (q + 3U > end) return;
    const unsigned pd = val(q, 3);
    const bool cmce = pd == 2U && q + 8U <= end;
    if (pd == 0U || pd == 3U || pd == 7U || (cmce && val(q + 3, 5) - 17U < 14U)) {
      m_key_bad = (uint8_t)(m_key_bad + 4U > 16U ? 16U : m_key_bad + 4U);
      if (m_key_sure < KEY_SURE) m_key_sure = 0;
    } else {
      if (m_key_bad) m_key_bad--;
      if (m_key_sure < KEY_SURE) m_key_sure = (uint8_t)(m_key_sure + (cmce ? 4U : 1U));
    }
    if (m_key_bad >= KEY_BAD) { m_key_wrong = true; m_key_sure = 0; }
    else if (!m_key_bad) m_key_wrong = false;
  }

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
        const bool fill = val(p + 2, 1) != 0U;
        // encrypted: what follows the channel allocation flag, but the fill bits (EN 300 392-7 6.7.1.2)
        if (enc != 0U && q < end && keystream(m_tn, m_fn, m_mn)) {   // with a key judged wrong too: it may come right
          decrypt(q + 1U, strip_fill(q + 1U, end, fill));
          r.air_dec = true;
        }
        r.has_alloc = val(q++, 1) != 0U;
        bool sdu_ok = enc == 0U || r.air_dec;                 // TM-SDU readable here: clear, or decrypted
        if (r.has_alloc) {
          if (enc != 0U && !r.air_dec) r.alloc_unread = true;   // ciphertext from here on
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
        if (r.air_dec) {
          judge(q, strip_fill(q, end, fill));
          if (!key_good()) {                                // as without the key
            r.air_dec = false; sdu_ok = false;
            if (r.has_alloc) r.alloc_unread = true;
          } else {
            m_decrypted++;
#if !TETRA_DV_NO_TEA
            if (at == 1U || at == 5U || at == 6U) r.ssi = tetra_ssi(m_key->esi, r.ssi);   // the address was the ESI
#endif
          }
        }
        if (li == 63U) {                                     // first fragment: the TM-SDU goes on in MAC-FRAG / MAC-END
          m_frag_on = sdu_ok;
          m_frag_len = 0;
          m_frag_tn = m_tn;
          if (sdu_ok) { m_frag_res = r; frag_append(q, strip_fill(q, end, fill)); }
        } else if (sdu_ok) {
          read_sdu(r, q, strip_fill(q, end, fill));
        }
        m_res++;
        if (enc) m_res_enc++; else m_res_clear++;
        if (m_sink) m_sink(m_ctx, r);
        if (li >= 62U) return;
        p = end;
      } else if (type == 1U) {                              // MAC-FRAG (rest of the block) or MAC-END
        const bool fill = val(p + 3, 1) != 0U;
        // a fragment of an encrypted TM-SDU: decrypted with its own timeslot's key stream
        const bool ours = m_frag_on && m_frag_tn == m_tn, enc = ours && m_frag_res.enc_mode != 0U;
        if (enc && !keystream(m_tn, m_fn, m_mn)) { m_frag_on = false; return; }
        if (val(p + 2, 1) == 0U) {                          // MAC-FRAG: the rest of the block
          if (ours) {
            const unsigned stop = strip_fill(p + 4U, nbits, fill);
            if (enc) decrypt(p + 4U, stop);
            frag_append(p + 4U, stop);
          }
          return;
        }
        const unsigned li = val(p + 5, 6);                  // MAC-END
        if (li == 0U || li > 58U) return;
        const unsigned end = p + li * 8U < nbits ? p + li * 8U : nbits;
        unsigned q = p + 11U;
        if (val(q++, 1)) q += 8U;                           // basic slot granting
        if (enc && q < end) decrypt(q + 1U, strip_fill(q + 1U, end, fill));   // as MAC-RESOURCE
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
          const unsigned carrier = val(p + 4, 12), band = val(p + 16, 4), off = val(p + 20, 2);
          if (const uint32_t hz = hz_of(band, carrier, off)) {
            m_main_hz = hz;
            m_band = (uint8_t)band; m_offset = (uint8_t)off; m_main_cn = (uint16_t)carrier;
          }
          m_txpwr_max = (uint8_t)val(p + 28, 3);
          m_rxlev_min = (uint8_t)val(p + 31, 4);
          m_cck = val(p + 43, 1) != 0U;
          m_hyper_cck = (uint16_t)val(p + 44, 16);          // hyperframe number, or the cipher key identifier
          if (!m_cck && m_mn) { m_hn = m_hyper_cck; m_last_mn = m_mn; m_hyper_ok = true; }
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
      if (q < end && val(q++, 1)) {                         // TETRA network time (tetra_nettime.hpp)
        if (q + 48U <= end) { m_time = val(q, 24); m_zone = val(q + 24U, 24); }
        q += 48U;
      }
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

  const uint8_t* m_bits = m_t1;   // decrypt() writes m_t1 itself
  uint8_t m_frag[1024] DV_ZERO;
  unsigned m_frag_len DV_ZERO;
  bool m_frag_on DV_ZERO;
  uint8_t m_frag_tn DV_ZERO;
  TetraResource m_frag_res DV_ZERO;
  TetraNeighbour m_nb[7] DV_ZERO;
  uint8_t m_nb_count DV_ZERO;
  uint16_t m_resel DV_ZERO;
  uint32_t m_time DV_ZERO, m_zone DV_ZERO;
  uint8_t m_band DV_ZERO, m_offset DV_ZERO;
  uint32_t m_nwrk DV_ZERO;

  uint8_t m_t1[288] DV_ZERO;
  uint16_t m_surv[288] DV_ZERO;
  Sink m_sink DV_ZERO;
  void* m_ctx DV_ZERO;
  uint32_t m_crc_good DV_ZERO, m_crc_bad DV_ZERO, m_res DV_ZERO, m_main_hz DV_ZERO, m_sysinfo DV_ZERO;
  uint32_t m_res_enc DV_ZERO, m_res_clear DV_ZERO;
  uint16_t m_la DV_ZERO, m_services DV_ZERO;
  uint8_t m_rxlev_min DV_ZERO, m_txpwr_max DV_ZERO;
  bool m_cck DV_ZERO;
  uint16_t m_hyper_cck DV_ZERO, m_subclass DV_ZERO;
  uint8_t m_opt_flag DV_ZERO;
  uint32_t m_opt_val DV_ZERO;
  SdsFn m_sds DV_ZERO;
  void* m_sds_ctx DV_ZERO;
  uint8_t m_tn DV_ZERO, m_fn DV_ZERO, m_mn DV_ZERO;
  bool m_second_stolen DV_ZERO;
  // air interface encryption
  static constexpr uint8_t KEY_BAD = 12, KEY_SURE = 20;    // sure: 5 CMCE PDUs in a row, or 20 of any (at random, once in 1000)
  const tetra_key_t* m_key DV_ZERO;
  const tetra_key_t* m_judged DV_ZERO;                     // the key the verdict is of
  uint8_t m_key_sure DV_ZERO;
  uint8_t m_cc DV_ZERO, m_last_mn DV_ZERO, m_key_bad DV_ZERO;
  uint32_t m_rx_hz DV_ZERO, m_ks_slot DV_ZERO, m_decrypted DV_ZERO;
  uint16_t m_hn DV_ZERO, m_main_cn DV_ZERO;
  unsigned m_ks_base DV_ZERO;
  bool m_hyper_ok DV_ZERO, m_key_wrong DV_ZERO;
  uint8_t m_ks[TETRA_KS_BYTES] DV_ZERO;
};

}  // namespace dv
