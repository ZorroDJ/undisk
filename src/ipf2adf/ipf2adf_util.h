/* ipf2adf_util.h - helpers from disk-utilities (public domain, (c) Keir Fraser).
 * Local additions: (c) Zorro DJ, GPL-2.0-or-later.
 */
#ifndef UNDISK_IPF2ADF_UTIL_H
#define UNDISK_IPF2ADF_UTIL_H

#include <stdint.h>
#include <stddef.h>

/* disk-utilities: collapse a 32-bit MFM register into its 16 data bits. */
uint16_t mfm_decode_word(uint32_t w);

/* disk-utilities: bc_mfm_even_odd decode.  in[0..n-1] = ODD, in[n..2n-1]=EVEN. */
void mfm_decode_even_odd(const uint8_t *in, uint8_t *out, unsigned int n);

/* disk-utilities: AmigaDOS sector checksum. */
uint32_t amigados_checksum(const uint8_t *dat, unsigned int n);

/* 8 data bits from 16 bit-cells starting at pos (odd positions). */
uint8_t cells_to_byte(const uint8_t *cells, size_t ncells, size_t pos);

#endif /* UNDISK_IPF2ADF_UTIL_H */
