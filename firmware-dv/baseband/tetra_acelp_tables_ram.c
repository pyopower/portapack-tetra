// SPDX-License-Identifier: GPL-3.0-or-later
// The speech decoder's codebooks (in place of mbelib-neo's tetra_acelp_codebooks.c, which is not built): empty RAM.
// The M0 copies them here from the firmware's room, when the user has put ETSI's tables in it (tetra_tables_room.hpp)
#include <stdint.h>
int16_t tetra_lsp_cb1[256][3];
int16_t tetra_lsp_cb2[512][3];
int16_t tetra_lsp_cb3[512][4];
int16_t tetra_gain_cb[64][2];
