// SPDX-License-Identifier: GPL-3.0-or-later
// The firmware's room for ETSI's speech codebooks (EN 300 395-2). They are ETSI's and come with no image of this
// project: each user puts them in from ETSI's own archive, with the web flasher (webflasher/) or
// tools/tetra_tables.py. The same block as M17Forge's: a header (magic, version, length, CRC-32) and
// cb1 256x3, cb2 512x3, cb3 512x4, gain 64x2 (int16, little endian). Empty: CRC and body erased (0xFF).
#pragma once
#include <cstddef>
#include <cstdint>

namespace tetra_tables {
constexpr uint32_t MAGIC = 0x54545443U, VERSION = 1U, LSP = 4352U, GAIN = 128U, BODY = 2U * (LSP + GAIN);
struct room_t {
    uint32_t magic, version, len, crc;
    uint8_t body[BODY];
};
struct erased_t : room_t {
    constexpr erased_t() : room_t{MAGIC, VERSION, BODY, 0xFFFFFFFFU, {}} {
        for (size_t i = 0; i < BODY; i++) body[i] = 0xFF;
    }
};
__attribute__((used, aligned(4))) static constexpr erased_t room{};

// the tables, or nullptr when nobody has put them in (or they are damaged); checked once
inline const int16_t* get() {
    static int8_t state = 0;   // 1 there, -1 not
    const room_t* r = &room;
    __asm__("" : "+r"(r));     // the compiler knows nothing about its contents from here on
    if (!state) {
        uint32_t c = 0xFFFFFFFFU;
        for (size_t i = 0; i < BODY; i++) {
            c ^= r->body[i];
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
        }
        state = r->magic == MAGIC && r->len == BODY && r->crc == ~c ? 1 : -1;
    }
    return state > 0 ? reinterpret_cast<const int16_t*>(r->body) : nullptr;
}
}  // namespace tetra_tables
