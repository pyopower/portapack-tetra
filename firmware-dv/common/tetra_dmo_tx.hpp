// TETRA direct mode (DMO) transmitter, layer 2 and channel coding: a short data message (SDS: text or status) as
// the slots a DM-MS sends on its own (EN 300 396-2 / -3), for a lab with real terminals:
//   DMAC-SYNC (SCH/S + SCH/H, DM-SDS UDATA) in synchronisation bursts, slots 1 and 3 of two frames; a long
//   message's rest in DMAC-FRAG / DMAC-END (SCH/F) in normal bursts, slot 1 of the next frames (never frame 18).
//   Channel coding (EN 300 392-2 8.2): CRC-16, the 16-state rate 1/4 mother code punctured to 2/3, (K, a) block
//   interleaving, scrambling (sync blocks: colour code 0; normal bursts: the DM colour code of MNI and source).
// The inverse of the receiver (tetra_dmo.hpp), checked against it and libtetra on the host (tetra-host/dmo_tx_test).
// Output: each slot as 255 dibits packed 4 to a byte (64 bytes, 2 bits MSB first) or empty.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include "tetra_voice.hpp"

namespace dv {

class TetraDmoTx {
public:
  static constexpr unsigned SLOT_BYTES = 64U;     // 255 dibits, packed
  static constexpr unsigned MAX_TEXT = 140U;

  struct Params {
    uint32_t src = 0;        // own ISSI (24 bits)
    uint32_t dst = 0;        // called group (GSSI) or individual (ISSI)
    uint32_t mni = 0;        // MCC (10 bits) << 14 | MNC (14 bits)
    uint8_t msg_ref = 1;     // SDS-TL message reference
  };

  // Slot sink: n-th slot of the transmission (0, 1, ...), its 64 bytes or nullptr for an empty slot.
  typedef void (*SlotFn)(void* ctx, unsigned n, const uint8_t* slot);

  // A text (ISO 8859-1) as SDS-TL text messaging (protocol 0x82): returns the number of slots, 0 if too long
  unsigned send_text(const Params& p, const char* text, SlotFn fn, void* ctx)
  {
    unsigned len = (unsigned)std::strlen(text);
    if (len > MAX_TEXT) return 0;
    unsigned n = sds_head(0);
    put(n, 0, 1);                                   // no additional addressing
    put(n, 3, 4);                                   // SDTI 3: length indicator + user defined data 4
    put(n, 8 + 4 + 2 + 1 + 1 + 8 + 1 + 7 + 8 * len, 11);
    put(n, 0x82, 8);                                // text messaging, SDS-TL
    put(n, 0, 4);                                   // SDS-TRANSFER
    put(n, 0, 2);                                   // no delivery report
    put(n, 0, 1);                                   // service selection
    put(n, 0, 1);                                   // no storage
    put(n, p.msg_ref, 8);
    put(n, 0, 1);                                   // no time stamp
    put(n, 1, 7);                                   // ISO 8859-1
    for (unsigned i = 0; i < len; i++) put(n, (uint8_t)text[i], 8);
    return send_sds(p, n, fn, ctx);
  }

  // A pre-coded status (16 bits)
  unsigned send_status(const Params& p, uint16_t status, SlotFn fn, void* ctx)
  {
    unsigned n = sds_head(0);
    put(n, 0, 1);
    put(n, 4, 4);                                   // SDTI 4: status
    put(n, status, 16);
    return send_sds(p, n, fn, ctx);
  }

  // ---- channel coding (public for the tests) ----
  // n info bits -> K type-5 bits (K = 120, 216 or 432; (info + 16 CRC + 4 tail) * 3 / 2 = K), scrambled with code
  // (work buffers are members: the M0's stack is small)
  void encode_block(const uint8_t* info, unsigned n_info, unsigned K, uint32_t code, uint8_t* out)
  {
    const unsigned a = K == 120U ? 11U : K == 216U ? 101U : 103U;
    uint8_t* t2 = m_t2;
    const unsigned n2 = n_info + 20U;
    std::memcpy(t2, info, n_info);
    uint16_t crc = 0xFFFF;
    for (unsigned i = 0; i < n_info; i++) {
      crc ^= (uint16_t)((info[i] & 1U) << 15);
      crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
    }
    crc = (uint16_t)~crc;
    for (unsigned i = 0; i < 16; i++) t2[n_info + i] = (uint8_t)((crc >> (15 - i)) & 1U);
    for (unsigned i = 0; i < 4; i++) t2[n_info + 16 + i] = 0;
    // mother code: the same branch table as the Viterbi decoder (register u_k .. u_k-4, u_k as bit 4)
    static const uint8_t branch[32] = {0, 15, 10, 5, 6, 9, 12, 3, 13, 2, 7, 8, 11, 4, 1, 14, 15, 0, 5, 10, 9, 6, 3, 12, 2, 13, 8, 7, 4, 11, 14, 1};
    static const uint8_t P[4] = {0, 1, 2, 5};
    uint8_t* t3 = m_t3;
    unsigned st = 0, j = 1;
    for (unsigned k = 0; k < n2; k++) {
      const unsigned u = t2[k] & 1U;
      const uint8_t nib = branch[(u << 4) | st];
      st = (u << 3) | (st >> 1);
      // the punctured positions of this input bit's 4 outputs (index 4k .. 4k + 3 of the mother code)
      for (unsigned b = 0; b < 4; b++) {
        const unsigned m = 4U * k + b;
        if (j > K) break;
        const unsigned want = 8U * ((j - 1U) / 3U) + P[j - 3U * ((j - 1U) / 3U)] - 1U;
        if (m == want) { t3[j - 1U] = (uint8_t)((nib >> b) & 1U); j++; }
      }
    }
    for (unsigned i = 1; i <= K; i++) out[(a * i) % K] = t3[i - 1U];
    uint8_t* seq = m_t3;                            // t3 is spent
    std::memset(seq, 0, K);
    tetra_descramble(seq, K, code);
    for (unsigned i = 0; i < K; i++) out[i] ^= seq[i];
  }

  // DM colour code scrambling (EN 300 396-3 8.2.4): direct mode, the MNI's 6 low bits and the source
  static uint32_t dcc_code(uint32_t mni, uint32_t src) { return ((((mni & 0x3FU) << 24) | (src & 0xFFFFFFU)) << 2) | 3U; }

private:
  uint8_t m_l3[1280] = {};      // layer 3 message (one bit per byte)
  uint8_t m_t2[288] = {}, m_t3[432] = {}, m_pdu[268] = {}, m_t5[432] = {}, m_b[470] = {}, m_slot[SLOT_BYTES] = {};

  void put(unsigned& n, uint32_t v, unsigned bits)
  {
    for (unsigned i = 0; i < bits; i++) if (n < sizeof(m_l3)) m_l3[n++] = (uint8_t)((v >> (bits - 1U - i)) & 1U);
  }
  // DM-SDS UDATA message dependent elements before the SDS: time remaining, stand-alone, priority, no FCS
  unsigned sds_head(unsigned n)
  {
    put(n, 0, 4); put(n, 0, 1); put(n, 0, 2); put(n, 0, 1);
    return n;
  }

  // ---- bursts ----
  static void put_bits(uint8_t* d, unsigned& p, uint32_t v, unsigned bits)
  {
    for (unsigned i = 0; i < bits; i++) d[p++] = (uint8_t)((v >> (bits - 1U - i)) & 1U);
  }
  // phase adjustment bits at pos: cancel the phase turn of burst symbols n1..n2 (1-based), EN 300 396-2 9.4.3.2
  static void phase_adjust(uint8_t* b, unsigned pos, unsigned n1, unsigned n2)
  {
    static const int dphi[4] = {1, 3, -1, -3};
    static const uint8_t sym[8][2] = {{0, 0}, {0, 0}, {0, 0}, {0, 1}, {0, 0}, {1, 1}, {0, 0}, {1, 0}};
    int sum = 0;
    for (unsigned n = n1; n <= n2; n++) sum += dphi[(b[2 * n - 2] << 1) | b[2 * n - 1]];
    const unsigned need = (unsigned)((-sum) & 7);
    b[pos] = sym[need][0]; b[pos + 1] = sym[need][1];
  }
  // 470-bit burst after 34 guard bits -> 64 packed bytes
  static void pack_slot(const uint8_t* burst, uint8_t* slot)
  {
    std::memset(slot, 0, SLOT_BYTES);
    for (unsigned i = 0; i < 470U; i++) if (burst[i]) slot[(34U + i) >> 3] |= (uint8_t)(0x80U >> ((34U + i) & 7U));
  }
  void dsb(const uint8_t* sb, const uint8_t* bkn2, uint8_t* slot)
  {
    static const uint8_t P3[12] = {0, 0, 0, 1, 0, 1, 0, 0, 0, 1, 1, 1};
    uint8_t* b = m_b;
    std::memcpy(b, P3, 12);
    for (unsigned i = 0; i < 80; i++) b[14 + i] = (i < 8 || i >= 72) ? 1 : 0;   // frequency correction field
    std::memcpy(b + 94, sb, 120);
    const uint64_t y = 0x30673A7067ULL;
    for (unsigned i = 0; i < 38; i++) b[214 + i] = (uint8_t)((y >> (37 - i)) & 1U);
    std::memcpy(b + 252, bkn2, 216);
    b[468] = 0; b[469] = 0;
    phase_adjust(b, 12, 8, 126);
    pack_slot(b, slot);
  }
  void dnb(const uint8_t* bkn1, const uint8_t* bkn2, uint8_t* slot)
  {
    static const uint8_t P1[12] = {0, 0, 1, 1, 0, 0, 1, 0, 0, 0, 1, 1};
    uint8_t* b = m_b;
    std::memcpy(b, P1, 12);
    std::memcpy(b + 14, bkn1, 216);
    const uint32_t n = 0x343A74U;                                         // training sequence n (normal)
    for (unsigned i = 0; i < 22; i++) b[230 + i] = (uint8_t)((n >> (21 - i)) & 1U);
    std::memcpy(b + 252, bkn2, 216);
    b[468] = 0; b[469] = 0;
    phase_adjust(b, 12, 8, 126);
    pack_slot(b, slot);
  }

  // DMAC-SYNC with the message from bit `from` of m_l3: SCH/S + SCH/H in a DSB. Returns the l3 bits it carried.
  unsigned sync_slot(const Params& p, unsigned tn, unsigned fn, unsigned countdown, bool frag, unsigned nfrag,
                     unsigned l3_bits, uint8_t* slot)
  {
    uint8_t* pdu = m_pdu;
    unsigned q = 0;
    std::memset(pdu, 0, 184);
    put_bits(pdu, q, 0xD, 4);                         // system code: direct mode (EN 300 396-3 9.3.29)
    put_bits(pdu, q, 0, 2);                           // DMAC-SYNC
    put_bits(pdu, q, 0, 2);                           // direct MS-MS
    put_bits(pdu, q, 0, 1); put_bits(pdu, q, 0, 1);   // master/slave link, gateway generated
    put_bits(pdu, q, 0, 2);                           // A/B channel usage
    put_bits(pdu, q, tn - 1U, 2);
    put_bits(pdu, q, fn, 5);
    put_bits(pdu, q, 0, 2);                           // no air interface encryption
    q = 60;                                           // the rest of SCH/S: reserved
    put_bits(pdu, q, 0, 10);                          // repeater address
    const unsigned fillpos = q;
    put_bits(pdu, q, 0, 1);
    put_bits(pdu, q, frag ? 1U : 0U, 1);
    if (frag) put_bits(pdu, q, nfrag, 4);
    put_bits(pdu, q, countdown, 2);
    put_bits(pdu, q, 0, 2); put_bits(pdu, q, p.dst, 24);
    put_bits(pdu, q, 0, 2); put_bits(pdu, q, p.src, 24);
    put_bits(pdu, q, p.mni, 24);
    put_bits(pdu, q, 22, 5);                          // DM-SDS UDATA
    unsigned n = 184U - q;
    if (n > l3_bits) n = l3_bits;
    std::memcpy(pdu + q, m_l3, n);
    q += n;
    if (q < 184U) { pdu[fillpos] = 1; pdu[q] = 1; }   // fill: a 1 then 0s
    uint8_t* sb = m_t5;
    uint8_t* bkn2 = m_t5 + 120;
    encode_block(pdu, 60, 120, 3U, sb);
    encode_block(pdu + 60, 124, 216, 3U, bkn2);
    dsb(sb, bkn2, slot);
    return n;
  }
  // DMAC-FRAG / DMAC-END in SCH/F: up to 264 message bits from `from`
  unsigned frag_slot(const Params& p, unsigned from, unsigned l3_bits, uint8_t* slot)
  {
    uint8_t* pdu = m_pdu;
    std::memset(pdu, 0, 268);
    unsigned n = l3_bits - from;
    if (n > 264U) n = 264U;
    const bool end = from + n >= l3_bits;
    pdu[0] = 0; pdu[1] = 1;                           // DMAC-FRAG / END
    pdu[2] = end ? 1 : 0;
    std::memcpy(pdu + 4, m_l3 + from, n);
    if (4U + n < 268U) { pdu[3] = 1; pdu[4 + n] = 1; }
    uint8_t* t5 = m_t5;
    encode_block(pdu, 268, 432, dcc_code(p.mni, p.src), t5);
    dnb(t5, t5 + 216, slot);
    return n;
  }

  // The whole transmission: one frame of silence (the transmitter settles), the DMAC-SYNC in slots 1 and 3 of two
  // frames, the fragments in slot 1 of the next frames (frame 18 skipped), two silent slots
  unsigned send_sds(const Params& p, unsigned l3_bits, SlotFn fn, void* ctx)
  {
    uint8_t* slot = m_slot;
    unsigned k = 0, tn = 1, fr = 1;
    auto idle = [&]() { fn(ctx, k++, nullptr); if (++tn > 4U) { tn = 1; if (++fr > 18U) fr = 1; } };
    auto emit = [&]() { fn(ctx, k++, slot); if (++tn > 4U) { tn = 1; if (++fr > 18U) fr = 1; } };
    for (unsigned i = 0; i < 4; i++) idle();
    // capacity of the DMAC-SYNC without / with fragmentation
    const unsigned head = 184U - (60U + 10U + 1U + 1U + 2U + 26U + 26U + 24U + 5U);
    const bool frag = l3_bits > head;
    const unsigned head_f = head - 4U;
    const unsigned nfrag = frag ? (l3_bits - head_f + 263U) / 264U : 0U;
    if (nfrag > 15U) return 0;
    unsigned used = 0;
    for (unsigned f = 0; f < 2; f++) {
      used = sync_slot(p, tn, fr, 1U - f, frag, nfrag, l3_bits, slot); emit();
      idle();
      sync_slot(p, tn, fr, 1U - f, frag, nfrag, l3_bits, slot); emit();
      idle();
    }
    for (unsigned from = used; frag && from < l3_bits;) {
      if (fr == 18U) for (unsigned i = 0; i < 4; i++) idle();
      from += frag_slot(p, from, l3_bits, slot); emit();
      idle(); idle(); idle();
    }
    idle(); idle();
    return k;
  }
};

}  // namespace dv
