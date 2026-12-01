/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_medium.h - MEDIUM (cmode 3) packer for undisk. */
#ifndef UNDISK_DMS_MEDIUM_H
#define UNDISK_DMS_MEDIUM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One-shot state for an archive (dictionary mirrors the decoder). */
typedef struct {
    unsigned char text[0x4000];
    unsigned      loc;
    unsigned char out[11264 * 2 + 16];
    unsigned      bitpos;
} dms_medium_state;

void dms_medium_state_init(dms_medium_state *m);

/* Packs one track (srclen bytes, typically 11264) into m->out.
 * Returns the packed length; sets *usum_out to the sum of the
 * ORIGINAL bytes (the DMS track checksum) and *stage2_out to the
 * length after the first decode stage (the MEDIUM token stream),
 * to be stored in track-header field pklen2. */
unsigned medium_pack_track(dms_medium_state *m, const unsigned char *src,
                           unsigned srclen, unsigned *usum_out,
                           unsigned *stage2_out);

#ifdef __cplusplus
}
#endif

#endif /* UNDISK_DMS_MEDIUM_H */
