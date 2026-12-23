// SPDX-License-Identifier: GPL-3.0-or-later AND Apache-2.0
// Copyright 2023, Midnight Blue (TETRA_crypto, Apache License 2.0)
// Copyright (c) 2026 M17Forge contributors
// TETRA air interface encryption (tetra_tea.h). The ciphers' tables and steps are TETRA_crypto's, changed: one round for
// the three, on 32 bits, and the functions of the state a byte at a time instead of a bit
#include <string.h>
#include "tetra_tea.h"

#if TETRA_TEA_RAM
uint8_t tetra_tea_ram[6][256];
#define TABLES tetra_tea_ram
#else
#include "tetra_tea_tables.h"
#define TABLES tetra_tea_tables
#endif
#define sbox TABLES
#define hurdle TABLES[3]
#define hurdle_inv TABLES[4]

// The two functions of 16 bits of the state (eight of one table of 16 entries each, on taps that go around with the bit),
// by the taps' value: which of the eight give a 1. And the order one byte's bits are put in, by its halves
typedef struct {
	uint8_t a[16], b[16], low[16], high[16];
} mix_t;
#define mix ((const mix_t *)TABLES[5])

static uint8_t ror8(uint8_t v, unsigned n) { return (uint8_t)(v >> n | v << (8u - n)); }

// A function of the state's bytes lo and hi: bit i of the result from table i, at the taps turned i places. The taps are
// lo's bits p and q and hi's r and s, from the index's lowest bit up
static uint8_t taps(const uint8_t t[16], uint8_t lo, uint8_t hi, const uint8_t at[4])
{
	const uint8_t p = ror8(lo, at[0]), q = ror8(lo, at[1]), r = ror8(hi, at[2]), s = ror8(hi, at[3]);
	const uint8_t n0 = (uint8_t)~(p | q), n1 = (uint8_t)(p & ~q), n2 = (uint8_t)(q & ~p), n3 = p & q;
	uint8_t v[4];

	for (unsigned i = 0; i < 4; i++, t += 4)
		v[i] = (uint8_t)((n0 & t[0]) | (n1 & t[1]) | (n2 & t[2]) | (n3 & t[3]));
	return (uint8_t)((~s & ((~r & v[0]) | (r & v[1]))) | (s & ((~r & v[2]) | (r & v[3]))));
}

bool tetra_tea(tetra_tea_t alg, const uint8_t eck[TETRA_KEY_BYTES], uint32_t iv, uint8_t *ks, unsigned n)
{
	static const uint32_t with[3] = { 0x96724FA1u, 0x5A6E3278u, 0xC43A7D51u };
	static const uint8_t at[3][4] = { { 7, 0, 1, 2 }, { 1, 2, 7, 0 }, { 5, 6, 5, 6 } };
	const unsigned k = (unsigned)alg - TETRA_TEA1;
	const uint8_t *box;
	uint32_t hi, lo, x, reg = 0;
	uint8_t key[16];			// a ring: a new byte takes the place of the one ten steps before
	unsigned head = 0, rounds = k == 0 ? 54u : 51u;

	if (k > 2)
		return false;
	box = sbox[k];
	x = iv ^ with[k];
	x = x << 8 | x >> 24;
	hi = iv >> 8 | x << 24;			// the two words, turned a byte
	lo = x >> 8 | iv << 24;
	memcpy(key, eck, TETRA_KEY_BYTES);
	if (k == 0)				// TEA1 goes on with 32 bits of its key's 80
		for (unsigned i = 0; i < TETRA_KEY_BYTES; i++)
			reg = reg << 8 | box[(reg >> 24 ^ eck[i] ^ reg) & 0xFFu];
	for (unsigned i = 0; i < n; i++, rounds = 19) {
		while (rounds--) {
			uint8_t s, a, b, r, in = (uint8_t)(hi >> 24);

			if (k == 0) {
				s = box[(reg >> 24 ^ reg) & 0xFFu];
				reg = reg << 8 | s;
			} else {
				if (k == 1)
					s = box[key[head] ^ key[(head + 7u) & 15u]];
				else
					s = box[key[(head + 7u) & 15u] ^ key[(head + 2u) & 15u]] ^ key[head];
				key[(head + 10u) & 15u] = s;
				head = (head + 1u) & 15u;
			}
			if (k == 1) {
				a = taps(mix[1].a, (uint8_t)lo, (uint8_t)(lo >> 8), at[1]);
				b = taps(mix[1].b, (uint8_t)(lo >> 24), (uint8_t)hi, at[1]);
				r = (uint8_t)(hi >> 8);
				in = (uint8_t)(in ^ lo >> 16 ^ a);
			} else {
				a = taps(mix[k].a, (uint8_t)(lo >> 8), (uint8_t)(lo >> 16), at[k]);
				b = taps(mix[k].b, (uint8_t)(hi >> 8), (uint8_t)(hi >> 16), at[k]);
				r = (uint8_t)hi;
				in ^= k == 0 ? b : a;
			}
			in = (uint8_t)(in ^ mix[k].low[r & 15u] ^ mix[k].high[r >> 4] ^ s);
			hi = hi << 8 | lo >> 24;
			lo = lo << 8 | in;
			if (k == 0)
				hi ^= a;
			else if (k == 1)
				lo ^= (uint32_t)b << 24;
			else
				hi ^= (uint32_t)b << 8;
		}
		ks[i] = (uint8_t)(hi >> 24);
	}
	return true;
}

uint32_t tetra_tea_iv(unsigned tn, unsigned fn, unsigned mn, uint32_t hn)
{
	return ((tn - 1u) & 3u) | (fn & 31u) << 2 | (mn & 63u) << 7 | (hn & 0x7FFFu) << 13;	// bit 28: 0, the downlink
}

// n bits of v from bit pos of an 80-bit key on, most significant first
static void add(uint8_t *key, unsigned pos, uint32_t v, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		key[(pos + i) >> 3] ^= (uint8_t)(((v >> (n - 1u - i)) & 1u) << (7u - ((pos + i) & 7u)));
}

void tetra_tb5(const uint8_t ck[TETRA_KEY_BYTES], unsigned carrier, unsigned la, unsigned cc, uint8_t eck[TETRA_KEY_BYTES])
{
	memmove(eck, ck, TETRA_KEY_BYTES);
	add(eck, 0, la, 14);
	for (unsigned i = 0; i < 4; i++) {
		add(eck, 14 + i * 18, carrier, 12);
		if (i < 3)
			add(eck, 26 + i * 18, cc, 6);
	}
}

void tetra_tb6(const uint8_t sck[TETRA_KEY_BYTES], unsigned carrier, uint32_t ssi, uint8_t eck[TETRA_KEY_BYTES])
{
	memmove(eck, sck, TETRA_KEY_BYTES);
	add(eck, 0, carrier, 12);
	add(eck, 12, ssi, 24);
	add(eck, 36, carrier, 12);
	add(eck, 48, ssi, 24);
	add(eck, 72, ssi, 8);
}

// TA61 (EN 300 392-7 4.2.6), TETRA_crypto's: the cipher HURDLE makes a key of 8 bytes from the cipher key, and three rounds
// of an S-box turn an identity into its encrypted one

static uint32_t le32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

static void put_le32(uint8_t *b, uint32_t v)
{
	for (unsigned i = 0; i < 4; i++)
		b[i] = (uint8_t)(v >> (8u * i));
}

// HURDLE's round: bit i of each S-box output from the fifth on goes to bit 7 of byte 3 - i, all moving down a bit each time
static uint32_t hurdle_f(uint32_t rhs, const uint8_t *rk)
{
	static const uint8_t pick[12] = { 3, 2, 1, 0, 3, 1, 2, 0, 1, 3, 0, 2 };
	uint32_t out = 0;
	uint8_t s = 0;

	for (unsigned i = 0; i < 12; i++) {
		s = hurdle[(uint8_t)((uint8_t)((rhs >> (8u * pick[i])) + rk[15 - i]) ^ s)];
		if (i >= 4) {
			out >>= 1;
			for (unsigned j = 0; j < 4; j++)
				if ((s >> j) & 1u)
					out |= 0x80u << (8u * (3u - j));
		}
	}
	return out;
}

void tetra_esi_key(const uint8_t ck[TETRA_KEY_BYTES], uint8_t c[TETRA_ESI_BYTES])
{
	static const uint8_t rot[16] = { 0, 5, 5, 5, 5, 3, 7, 5, 5, 5, 5, 7, 3, 5, 5, 5 };
	static const uint8_t rc[16] = { 0x3C, 0xA7, 0xEC, 0x25, 0x79, 0x57, 0xDF, 0xC0, 0x38, 0x0A, 0x33, 0x1E, 0xF3, 0x8C,
					0xF4, 0xF7 };
	uint8_t rk[16][16], in[8];
	uint32_t lhs, rhs;

	for (unsigned i = 0; i < 5; i++) {		// the 80 bits as 128
		rk[0][1 + 3 * i] = (uint8_t)(ck[i] + ck[9 - i]);
		rk[0][2 + 3 * i] = ck[i];
		rk[0][3 + 3 * i] = ck[9 - i];
	}
	rk[0][0] = rk[0][1] ^ rk[0][4] ^ rk[0][7] ^ rk[0][10] ^ rk[0][13];
	for (unsigned i = 1; i < 16; i++)
		for (unsigned j = 0; j < 16; j++)
			rk[i][j] = rk[i - 1][(j + rot[i]) & 15u] ^ rc[j];
	for (unsigned i = 0; i < 8; i++)
		in[i] = ck[i] ^ ck[i + 2];
	lhs = le32(in);
	rhs = le32(in + 4);
	for (unsigned i = 0; i < 16; i++) {
		uint32_t t = hurdle_f(rhs, rk[i]) ^ lhs;

		lhs = rhs;
		rhs = t;
	}
	put_le32(c, rhs);
	put_le32(c + 4, lhs);
}

static void id_mix(uint8_t v[3])
{
	uint8_t a = v[0], b = v[1], d = v[2];

	v[0] = hurdle[(uint8_t)(((a + b) << 1) - d)];
	v[1] = hurdle[(uint8_t)(((a + d) << 1) - b)];
	v[2] = hurdle[(uint8_t)(((b + d) << 1) - a)];
}

static void id_unmix(uint8_t v[3])
{
	uint8_t x = hurdle_inv[v[0]], y = hurdle_inv[v[1]], z = hurdle_inv[v[2]];

	v[0] = (uint8_t)(114 * x + 114 * y - 57 * z);
	v[1] = (uint8_t)(114 * x - 57 * y + 114 * z);
	v[2] = (uint8_t)(-57 * x + 114 * y + 114 * z);
}

static void bytes3(uint8_t v[3], uint32_t x)
{
	v[0] = (uint8_t)(x >> 16);
	v[1] = (uint8_t)(x >> 8);
	v[2] = (uint8_t)x;
}

static uint32_t word3(const uint8_t v[3]) { return (uint32_t)v[0] << 16 | (uint32_t)v[1] << 8 | v[2]; }

static void add3(uint8_t v[3], const uint8_t c[TETRA_ESI_BYTES], unsigned a, unsigned b, unsigned d)
{
	v[0] ^= c[a];
	v[1] ^= c[b];
	v[2] ^= c[d];
}

uint32_t tetra_esi(const uint8_t c[TETRA_ESI_BYTES], uint32_t ssi)
{
	uint8_t v[3];

	bytes3(v, ssi);
	add3(v, c, 0, 3, 6);
	id_mix(v);
	add3(v, c, 1, 4, 7);
	id_mix(v);
	add3(v, c, 2, 5, 0);
	return word3(v);
}

uint32_t tetra_ssi(const uint8_t c[TETRA_ESI_BYTES], uint32_t esi)
{
	uint8_t v[3];

	bytes3(v, esi);
	add3(v, c, 2, 5, 0);
	id_unmix(v);
	add3(v, c, 1, 4, 7);
	id_unmix(v);
	add3(v, c, 0, 3, 6);
	return word3(v);
}

void tetra_key_set(tetra_key_t *k, tetra_tea_t alg, const uint8_t *ck)
{
	memset(k, 0, sizeof *k);
	if (!ck || alg < TETRA_TEA1 || alg > TETRA_TEA3)
		return;
	k->alg = alg;
	memcpy(k->ck, ck, TETRA_KEY_BYTES);
	tetra_esi_key(ck, k->esi);
}
