/* ipf2adf_util.c - helpers for the undisk ipf2adf converter.
 *
 * The MFM decoding logic is taken verbatim from disk-utilities
 * (public domain, (c) 2011 Keir Fraser):
 *   https://github.com/keirf/disk-utilities
 *   files: libdisk/disk.c (mfm_decode_word, mfm_decode_bytes),
 *          libdisk/format/amiga/amigados.c (amigados_checksum)
 * Local additions for undisk: (c) Zorro DJ, Northern Italy,
 * SPDX-License-Identifier: GPL-2.0-or-later.
 */

#include <string.h>
#include <stdint.h>
#include "ipf2adf_util.h"

/* --- from disk-utilities libdisk/disk.c ---------------------------------- */

/* Collapse a 32-bit MFM register into the 16 data bits it carries.
 * Data bits are at cell positions 1,3,5,...,31 (bit indices 30,28,...,0). */
uint16_t mfm_decode_word(uint32_t w)
{
	return (uint16_t)((((w & 0x40000000u) >> 15) | ((w & 0x10000000u) >> 14) |
	    ((w & 0x04000000u) >> 13) | ((w & 0x01000000u) >> 12) |
	    ((w & 0x00400000u) >> 11) | ((w & 0x00100000u) >> 10) |
	    ((w & 0x00040000u) >>  9) | ((w & 0x00010000u) >>  8) |
	    ((w & 0x00004000u) >>  7) | ((w & 0x00001000u) >>  6) |
	    ((w & 0x00000400u) >>  5) | ((w & 0x00000100u) >>  4) |
	    ((w & 0x00000040u) >>  3) | ((w & 0x00000010u) >>  2) |
	    ((w & 0x00000004u) >>  1) | ((w & 0x00000001u) >>  0)));
}

/* bc_mfm_even_odd decode: bufs[0..n-1] = ODD half, bufs[n..2n-1] = EVEN half */
void mfm_decode_even_odd(const uint8_t *in, uint8_t *out, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++)
		out[i] = (uint8_t)(((in[i] & 0x55) << 1) | (in[i + n] & 0x55));
}

/* --- from disk-utilities libdisk/format/amiga/amigados.c ---------------- */

uint32_t amigados_checksum(const uint8_t *dat, unsigned int n)
{
	uint32_t csum = 0;
	for (unsigned int i = 0; i < n / 4; i++) {
		uint32_t v = ((uint32_t)dat[4*i] << 24) |
		             ((uint32_t)dat[4*i+1] << 16) |
		             ((uint32_t)dat[4*i+2] << 8) |
		             (uint32_t)dat[4*i+3];
		csum ^= v;
	}
	csum ^= csum >> 1;
	csum &= 0x55555555u;
	return csum;
}

/* --- local helpers -------------------------------------------------------- */

/* Fast probe: 8 data bits from 16 bit-cells starting at <pos>.
 * Works at any phase; the caller tries both. */
uint8_t cells_to_byte(const uint8_t *cells, size_t ncells, size_t pos)
{
	uint8_t v = 0;
	for (int i = 0; i < 8; i++) {
		size_t idx = (pos + 2 * i + 1) % ncells;
		v |= (uint8_t)((cells[idx] == 1) ? 1 : 0) << (7 - i);
	}
	return v;
}
