// Status of the TETRA DMO baseband (M4, image PTDM) for its user interface (M0), sent as a pointer in a
// FIFODataMessage five times a second. Fields marked "M0 ->" are the channel back to the M4.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

#define TETRA_DMO_MAGIC 0x54444D31U   // "TDM1"

struct tetra_dmo_status_t {
    uint32_t magic;
    uint32_t seq;
    // ACELP LSP codebooks: the M0 copies them in (as for the network mode), then sets lsp_loaded
    int16_t* lsp_cb[3];
    int16_t* gain_cb;
    volatile uint8_t lsp_loaded;   // M0 -> M4: 0 not yet, 1 loaded, 2 not in the firmware (no voice)
    volatile uint32_t retune_seq;  // M0 -> M4: incremented after a frequency change: start over
    volatile uint8_t enc_play;     // M0 -> M4: reserved (encrypted calls are never played)

    // receiver
    int32_t afc_hz;                // NCO offset (the receiver's error, learnt from the bursts)
    uint8_t tracking;              // on a slot grid (a sync burst was found)
    uint8_t quality;               // 0..100 from the last bursts' phase error
    int16_t power_db10;            // channel power, 0.1 dB (full scale of the I/Q path = 0 dB)
    uint32_t bursts, crc_good, crc_bad, traffic_slots, good_frames, bad_frames;
    uint32_t cpu_max_us;           // longest burst demodulator run since the last report (diagnostics)
    uint32_t fifo_lost;            // samples dropped because the DMO thread fell behind

    // the call (TetraDmo)
    uint8_t in_call;               // a call on the channel (set up, or in reservation)
    uint8_t traffic;               // someone is talking (traffic slots)
    uint8_t playing;               // its speech is being played
    uint8_t group, encrypted;      // group call; end-to-end or air interface encryption flagged
    uint8_t comm;                  // 0 direct, 1 repeater, 2 gateway, 3 repeater + gateway
    uint16_t relay;                // repeater / gateway address
    uint32_t dst, talker, mni;     // called party, who talks (0 = nobody now), MNI of the master
    uint16_t audio_level;          // peak of the last 200 ms
    uint8_t tn, fn;

    // the last events (a ring of 8; ev_w counts them)
    struct Event { uint8_t type, comm, group, encrypted; uint32_t dst, src; };
    uint32_t ev_w;
    Event ev[8];
    // short data in clear: a ring of 4 (same layout as the network mode's)
    struct Sds { uint32_t from, to; uint16_t nbits; uint8_t type; uint8_t data[48]; };
    uint32_t sds_w;
    Sds sds[4];

    // scan: synchronisation bursts decoded since start (direct mode / a network's: that carrier is no DMO channel)
    uint32_t sync_dmo, sync_tmo;
    // spectrum for the scan: while fft_mode the M4 skips the demodulation and averages 64 256-point FFTs of the
    // 3.072 MHz input (12 kHz bins; bin 128 = the tuner's LO = the target frequency - 768 kHz), then reports at once
    volatile uint8_t fft_mode;     // M0 -> M4
    uint32_t fft_seq;              // incremented by each spectrum published
    uint32_t fft_retune;           // the retune_seq it was measured at
    float fft_bins[256];
};
