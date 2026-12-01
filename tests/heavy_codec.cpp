/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Direct codec boundary checks (no filesystem/archive involved).
 * Link with the vendored decoder to verify single-symbol trees,
 * minimum inputs, long matches and dictionary boundaries. */
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "cdata.h"
#include "dms_heavy.h"
#include "u_heavy.h"
#include "u_init.h"
#include "u_rle.h"

int main() {
    dms_text = static_cast<UCHAR *>(std::calloc(32000, 1));
    assert(dms_text);
    for (unsigned size : {1u, 2u, 3u, 255u, 256u, 257u, 4096u, 8192u, 11264u}) {
        for (int mode : {5, 6}) {
            for (unsigned pattern = 0; pattern < 3; ++pattern) {
                std::vector<UCHAR> source(size), decoded(size + 256);
                for (unsigned index = 0; index < size; ++index)
                    source[index] = pattern == 0 ? 42 : pattern == 1
                        ? index % 251 : (index * 37 + index / 256) % 251;
                dms_heavy_result result;
                // Identical candidates tie -> raw path; no RLE escapes
                // need interpreting in this direct-codec test.
                assert(dms_heavy_pack_track(source.data(), size, source.data(), size,
                                            mode, &result) == 0);
                assert(result.flags == 2);
                assert(result.intermediate_length == size);
                Init_Decrunchers();
                unsigned flags = result.flags | (mode == 6 ? 8 : 0);
                assert(Unpack_HEAVY(result.output, decoded.data(), flags,
                                    result.output_length, size) == 0);
                assert(std::memcmp(source.data(), decoded.data(), size) == 0);
            }
        }
    }
    std::free(dms_text);
}
