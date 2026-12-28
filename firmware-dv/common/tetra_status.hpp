// Status of the Tetra DV baseband (M4) for its user interface (M0), sent as a pointer in a FIFODataMessage.
// The M0 also writes the few fields marked "M0 ->": the shared struct is the channel back to the M4, so no new
// message type (which would change the firmware) is needed.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

#define TETRA_DV_MAGIC 0x54445637U   // "TDV7"

struct tetra_dv_status_t {
    uint32_t magic;
    uint32_t seq;
    int32_t afc_hz;
    uint8_t locked;            // demodulator sees the training sequences
    uint8_t phase_err_deg;     // mean |phase error| of the decisions
    uint8_t time_valid;        // TN/FN/MN known from a BSCH
    uint8_t tn, fn, mn;
    uint16_t mcc, mnc;
    uint8_t colour_code;
    uint8_t playing;           // a call is being played
    uint8_t usage_marker;      // of the call being played (0 = none)
    uint8_t call_tn;           // its timeslot
    uint32_t bursts, bsch, traffic_slots, bad_frames, good_frames;
    uint16_t audio_level;      // peak of the last 200 ms
    uint8_t markers_active[8]; // usage markers with traffic in the last second (0 = empty)
    uint32_t call_gssi;        // group (SSI) of the call being played, 0 = not known yet
    uint32_t active_gssi[8];   // group of each markers_active entry, 0 = not known
    uint32_t sig_good, sig_bad, sig_dropped;   // signalling blocks: CRC good / bad, not decoded (voice thread busy)

    // ACELP LSP codebooks (8704 bytes, int16): the M0 copies them from the firmware's room to these three
    // tables (1536, 3072 and 4096 bytes), then sets lsp_loaded
    int16_t* lsp_cb[3];
    volatile uint8_t lsp_loaded;   // M0 -> M4: 0 not yet, 1 loaded, 2 not in the firmware (no voice)
    volatile uint32_t filter_gssi[8]; // M0 -> M4: follow only calls of these groups (all 0 = any clear call)
    volatile uint32_t retune_seq;  // M0 -> M4: incremented after a frequency change (cell search): resynchronise
    volatile float chan_power;     // mean power of the 48 kHz channel, ~3 ms time constant (linear, for the search)

    uint32_t call_party;       // who talks in the call being played (D-TX-GRANTED / D-SETUP), 0 = unknown
    uint32_t active_party[8];  // the same for each markers_active entry
    uint8_t active_flags[8];   // bit 0: encrypted or a data call (not played), bit 1: being played, bit 3: private,
                               // bit 4: encrypted (end-to-end or air interface)
    int16_t power_db10;        // channel power, 0.1 dB (relative: full scale of the I/Q path = 0 dB)
    uint8_t quality;           // 0..100 from the demodulator's phase error
    uint32_t main_hz;          // the cell's main carrier (SYSINFO) seen since the last retune, 0 = not yet
    uint32_t nb_seq;           // incremented by each D-NWRK-BROADCAST
    uint8_t nb_count;          // neighbour cells in the last one (the network rotates them)
    uint32_t nb_hz[7];         // their main carrier frequencies
    uint16_t nb_la[7];         // their location areas

    // trunking: the last channel allocation of a group call (D-SETUP / D-CONNECT with "SSI + usage marker")
    uint32_t alloc_seq;        // incremented by each one
    uint32_t alloc_hz;         // its carrier (0 = not computable: no SYSINFO yet)
    uint32_t alloc_gssi;
    uint8_t alloc_um, alloc_ts, alloc_enc;   // usage marker, timeslots (bit 3 = TN1); 0 clear, 1 encrypted or data, 2 not said
    // M0 -> M4, read at the next retune: keep the cell (scrambling code) instead of waiting for a BSCH, and the
    // call being followed (its usage marker is the only one played; its group is known before any D-SETUP there)
    volatile uint8_t retune_keep_cell;
    volatile uint8_t follow_um;
    volatile uint32_t follow_gssi;

    // cell search by spectrum: while fft_mode, the M4 skips the demodulation and averages 256-point FFTs of the
    // 3.072 MHz input (12 kHz bins; bin 128 = the tuner's LO, which is the target frequency - 768 kHz)
    volatile uint8_t fft_mode;     // M0 -> M4
    uint32_t fft_seq;              // incremented by each spectrum published
    uint32_t fft_retune;           // the retune_seq it was measured at
    float fft_bins[256];

    // private (individual) calls: D-SETUP with communication type "point to point"
    volatile uint8_t priv_mode;    // M0 -> M4: 0 never played, 1 when a party is a member of the chosen groups (any
                                   //            without a filter), 2 always
    volatile uint32_t members[32]; // M0 -> M4: individual SSIs seen talking in the chosen groups
    uint8_t call_priv;             // the call being played is private: call_a calls call_b
    uint32_t call_a, call_b;
    uint32_t priv_seen;            // private call setups seen (D-SETUP, repeated ones too)
    uint32_t priv_last_a, priv_last_b;   // the last one: caller, called
    uint8_t priv_last_data;        // it is a data call (no speech)
    uint8_t alloc_priv;            // the last allocation is a private call: alloc_a calls alloc_gssi
    uint32_t alloc_a;
    volatile uint32_t follow_a;    // M0 -> M4, with follow_um: the call followed is private, follow_a calls follow_gssi

    // cell details (SYSINFO) and the MAC-RESOURCE PDUs with an air-encrypted or clear TM-SDU
    uint16_t cell_la, cell_services;   // BS service details: bit 1 = air interface encryption
    uint8_t cell_rxlev_min, cell_txpwr_max, cell_cck;
    uint32_t res_enc, res_clear;
    // short data and status messages in clear: a ring of 4 (sds_w counts them; entry sds_w % 4 is the next one)
    struct Sds { uint32_t from, to; uint16_t nbits; uint8_t type; uint8_t data[48]; };
    uint32_t sds_w;
    Sds sds[4];
    uint8_t nb_id[7];          // the neighbours' cell identifiers (with nb_hz / nb_la)
    // more SYSINFO / BSCH: system code, hyperframe or cipher key id (cell_cck says which), the optional field
    // (flag 3: extended services, security information in bits 17..10 of the value), subscriber class
    uint8_t cell_syscode, cell_opt_flag;
    uint16_t cell_hyper_cck, cell_subclass;
    uint32_t cell_opt_val;
    // channel map of this carrier: each timeslot's AACH (0xFF unknown, 0 free, 1 assigned control, 2 common control,
    // >= 4 traffic of that usage marker) with its group / talker / private flag
    uint8_t slot_state[4];
    uint32_t slot_gssi[4], slot_party[4];
    uint8_t slot_priv[4];
    uint16_t resel;            // D-NWRK-BROADCAST cell re-select parameters (4 x 4 bits, 2 dB steps)
    static constexpr int FILTERS = 48;
    volatile uint32_t filter_more[FILTERS - 8];   // M0 -> M4: groups 9..48 of the filter (with filter_gssi)

    // air interface encryption with keys the user put in /TETRA/claves.txt (M0 -> M4; keys_seq changes when they do):
    // a network's (MCC, MNC) static or common cipher key and its cipher (1..3 = TEA1..3). Nothing finds a key
    struct Key { uint16_t mcc, mnc; uint8_t alg; uint8_t ck[10]; };
    static constexpr int KEYS = 8;
    volatile Key keys[KEYS];
    volatile uint32_t keys_seq;
    volatile uint32_t rx_hz;       // M0 -> M4: the frequency received (the carrier number in the key)
    uint8_t key_state;             // M4 -> M0: 0 no key for this cell, 1 decrypting, 2 the key looks wrong
    uint32_t decrypted;            // signalling PDUs decrypted
    uint32_t dec_slots;            // speech timeslots decrypted
    int16_t* gain_cb;              // the ACELP gain codebook (256 bytes), with lsp_cb too
    uint8_t* tea_tab;              // the ciphers' tables (tetra_tea_tables.h, 1536 bytes): the M0 copies them with lsp_cb

    // the call's carrier and the control one at once (tetra_dual.hpp), M0 -> M4, read at the next retune (with
    // retune_keep_cell). dual 0: one carrier, the tuned one. 1: the call on the tuned carrier, the control one at
    // dual_off Hz from it. 2: the control one tuned, the call at dual_off. While it is on, alloc_* are the
    // allocations the control carrier announces (group calls)
    volatile uint8_t dual;
    volatile uint8_t dual_ts;      // the call's timeslots, as alloc_ts
    volatile int32_t dual_off;
    volatile uint32_t dual_ctrl_hz;    // the control carrier's frequency (rx_hz: the call's)
    uint32_t ctrl_blocks;          // sample blocks received on the control carrier
    uint32_t net_time, net_zone;   // the last network time broadcast (tetra_nettime.hpp), when the network sends it
};
