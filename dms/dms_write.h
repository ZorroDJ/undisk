/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_write.h - DMS writer for undisk (uncompressed cmode 0, 1..84 cylinders).
 * CRC/checksum support by xDMS (public domain). Part of the undisk project. */
#ifndef UNDISK_DMS_WRITE_H
#define UNDISK_DMS_WRITE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Converts a raw ADF image (size multiple of 512, whole cylinders of 22
 * blocks, at most 84 cylinders) into a DMS archive.
 * mode: 0 = NOCOMP, 1 = SIMPLE (RLE), 2 = QUICK, 3 = MEDIUM,
 * 4 = DEEP, 5 = HEAVY1, 6 = HEAVY2. Modes 2-4 apply RLE before LZ;
 * HEAVY chooses raw or RLE input according to final size. Per-track fallback
 * to NOCOMP when a compressed track would not be smaller.
 * Returns 0 on success; on failure -1 and a message in err. */
int dms_write_adf_as_dms(const char *adfpath, const char *dmspath,
                         char *err, size_t errlen, int mode);

#ifdef __cplusplus
}
#endif

#endif /* UNDISK_DMS_WRITE_H */
