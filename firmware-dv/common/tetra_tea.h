// SPDX-License-Identifier: GPL-3.0-or-later
// TETRA air interface encryption, with a key the user has: the key streams of TEA1, TEA2 and TEA3 (ETSI TS 104 053-1)
// and what a static cipher key (SCK) is mixed with before (EN 300 392-7 TB5 in a network, EN 300 396-6 TB6 in direct
// mode). Nothing here finds a key. From M17Forge (core/tetra/tetra_tea.h), the same code.
#ifndef TETRA_TEA_H
#define TETRA_TEA_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TETRA_KEY_BYTES	10u
#define TETRA_KS_BYTES	54u		// a timeslot's most: 432 bits
#define TETRA_ESI_BYTES	8u

typedef enum {
	TETRA_TEA_NONE,
	TETRA_TEA1,
	TETRA_TEA2,
	TETRA_TEA3,
} tetra_tea_t;

// A key the user put in: the cell's SCK (class 2) or CCK (class 3), with the cipher. alg NONE: none
typedef struct {
	tetra_tea_t alg;
	uint8_t ck[TETRA_KEY_BYTES];
	uint8_t esi[TETRA_ESI_BYTES];	// tetra_esi_key's, from ck
} tetra_key_t;

// n bytes of key stream, its first bit the most significant. False: not one of the three
bool tetra_tea(tetra_tea_t alg, const uint8_t eck[TETRA_KEY_BYTES], uint32_t iv, uint8_t *ks, unsigned n);
// The initial value of a network's downlink timeslot: timeslot 1 to 4, frame 1 to 18, multiframe 1 to 60, hyperframe
uint32_t tetra_tea_iv(unsigned tn, unsigned fn, unsigned mn, uint32_t hn);
// The key for a cell: its main carrier's number or the assigned one's (12 bits), location area (14), color code (6)
void tetra_tb5(const uint8_t ck[TETRA_KEY_BYTES], unsigned carrier, unsigned la, unsigned cc, uint8_t eck[TETRA_KEY_BYTES]);
// The key for a direct mode call: the channel's carrier number, the address in its synchronization
void tetra_tb6(const uint8_t sck[TETRA_KEY_BYTES], unsigned carrier, uint32_t ssi, uint8_t eck[TETRA_KEY_BYTES]);
// TA61 (EN 300 392-7 4.2.6): an encrypted PDU carries its short identity encrypted, with the SCK or CCK. The key for it,
// once for a cipher key; then one way and back
void tetra_esi_key(const uint8_t ck[TETRA_KEY_BYTES], uint8_t c[TETRA_ESI_BYTES]);
uint32_t tetra_esi(const uint8_t c[TETRA_ESI_BYTES], uint32_t ssi);
uint32_t tetra_ssi(const uint8_t c[TETRA_ESI_BYTES], uint32_t esi);
// k from a cipher and a key, NULL ck: none
void tetra_key_set(tetra_key_t *k, tetra_tea_t alg, const uint8_t *ck);

#ifdef __cplusplus
}
#endif

#endif
