/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_deep.h - DEEP (cmode 4) packer for undisk. */
#ifndef UNDISK_DMS_DEEP_H
#define UNDISK_DMS_DEEP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned char out[65536]; /* room for RLE expansion and Huffman bits */
    unsigned      bitpos;
} dms_deep_state;

void dms_deep_state_init(dms_deep_state *s);

/* Encodes the RLE intermediate stream (at most 22528 bytes).
 * Returns stored length, also in *stage2_out. *usum_out sums the input
 * to this function, not the original disk track. The writer must put
 * srclen in pklen2 and the original track checksum in usum. */
unsigned deep_pack_track(dms_deep_state *s, const unsigned char *src,
                         unsigned srclen, unsigned *usum_out,
                         unsigned *stage2_out);

#ifdef __cplusplus
}
#endif

#endif /* UNDISK_DMS_DEEP_H */
