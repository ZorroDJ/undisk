/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* HEAVY writer API. Original undisk code, GPL-2.0-or-later. */
#ifndef UNDISK_DMS_HEAVY_H
#define UNDISK_DMS_HEAVY_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned char output[65536];
    unsigned output_length;
    unsigned intermediate_length;
    unsigned flags;
} dms_heavy_result;

/* Encodes raw and RLE-preprocessed candidates, choosing the smaller.
 * mode=5: HEAVY1 (4 KiB); mode=6: HEAVY2 (8 KiB).
 * Fresh dictionary and explicit tables per track, flags bit0 clear.
 * Returns 0 on success, -1 for invalid arguments/oversize output. */
int dms_heavy_pack_track(const unsigned char *original, unsigned original_length,
                         const unsigned char *rle, unsigned rle_length,
                         int mode, dms_heavy_result *result);

#ifdef __cplusplus
}
#endif
#endif
