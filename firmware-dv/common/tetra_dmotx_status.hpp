// Status of the TETRA DMO transmitter baseband (M4, image PTDT) for its user interface (M0), sent as a pointer in a
// FIFODataMessage ten times a second. The M0 writes the slots to send into the M4's queue (slots, empty[]) and then
// bumps start_seq; the M4 sends them in order (an empty slot is silence) and sets done_seq = start_seq.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

#define TETRA_DMOTX_MAGIC 0x54445831U   // "TDX1"

struct tetra_dmotx_status_t {
    uint32_t magic;
    uint32_t seq;
    uint8_t* slots;                // the queue: capacity slots of 64 bytes (255 dibits packed)
    uint8_t* empty;                // capacity flags: 1 = a silent slot
    uint16_t capacity;
    volatile uint16_t n_slots;     // M0 -> M4: slots in this transmission
    volatile uint32_t start_seq;   // M0 -> M4: incremented to send them
    volatile uint8_t level;        // M0 -> M4: 8-bit I/Q peak level (0 = 90)
    uint32_t done_seq;             // the transmission sent
    uint16_t sent;                 // slots sent of the current one
    uint8_t busy;                  // sending
};
