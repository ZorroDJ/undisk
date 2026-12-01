/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_medium.cpp - MEDIUM (cmode 3) packer for undisk.
 *
 * Our own encoder (written from the format spec, no transliteration of the
 * 68k DMS 1.11 code).  Token format is the one decoded by dms/u_medium.cpp
 * (xDMS, public domain) and cross-checked against the DMS 1.11 disassembly
 * (see docs/dms-format.txt).
 *
 * Two-stage scheme, identical in shape to QUICK:
 *   encoder: track bytes --RLE--> mid --MEDIUM LZ--> stored
 *   decoder: stored --MEDIUM LZ (pklen2 bytes)--> mid --RLE--> track bytes
 *
 * MEDIUM LZ token format (bitstream MSB-first, window 0x4000):
 *   bit 1 + 8 bits                    -> literal
 *   bit 0 + 8 bits c + D_LEN[c] bits  -> match
 *           + D_LEN[c2] bits
 *   where:   u1 = d_len[c];  c2 = ((c<<u1)|tail1) & 0xFF
 *            u2 = d_len[c2]; tail2 = extra bits
 *            v   = (d_code[c2] << 8) | (((c2<<u2)|tail2) & 0xFF)
 *            len = d_code[c] + 3   (3..66)
 *            dist= v + 1           (1..16384)
 * d_code/d_len form a static canonical code (see dms/tables.cpp): the
 * encoder walks them backwards from the wanted (len,dist) pair.
 *
 * Dictionary: ring 0x4000, init 0x3FBE/... mirrored from
 * Init_Decrunchers(); decoder resets it after every track whose header
 * flags bit0 is clear (we always emit flags=0), so we reset per-track too.
 */

#include <string.h>
#include <stdlib.h>

#include "dms_compat.h"
#include "cdata.h"
#include "tables.h"
#include "dms_medium.h"

#define MWINDOW 0x4000
#define MMASK   (MWINDOW - 1)

void dms_medium_state_init(dms_medium_state *m)
{
    memset(m->text, 0, 0x4000);
    m->loc    = 0x3FBE;              /* same as decoder Init_Decrunchers() */
    m->bitpos = 0;
}

static void mputbit(dms_medium_state *m, unsigned bit)
{
    if ((m->bitpos & 7) == 0) m->out[m->bitpos >> 3] = 0;
    if (bit) m->out[m->bitpos >> 3] |= (unsigned char) (0x80 >> (m->bitpos & 7));
    m->bitpos++;
}

static void mputbits(dms_medium_state *m, unsigned val, int n)
{
    for (int k = n - 1; k >= 0; k--) mputbit(m, (val >> k) & 1);
}

/* find the minimal-bit (c,tail1,tail2) encoding for (len, dist).
 * Returns bit count, or 0 if not representable (should not happen: the
 * tree covers all len 3..66 x dist 1..16384 - verified offline). */
static unsigned medium_encode_dist(int len, unsigned dist,
                                   unsigned *pc, unsigned *pt1, unsigned *pt2)
{
    unsigned v = dist - 1;
    unsigned high = v >> 8, low = v & 0xFF;
    unsigned best = 0;
    unsigned bc, c, t1, t2;

    for (c = 0; c < 256; c++) {
        if ((int) d_code[c] != len - 3) continue;
        unsigned u1 = d_len[c];
        for (t1 = 0; t1 < (1u << u1); t1++) {
            unsigned c2 = ((c << u1) | t1) & 0xFF;
            unsigned u2 = d_len[c2];
            if (d_code[c2] != high) continue;
            /* the low byte must be reachable: (c2<<u2)|t2 == low (mod 256)
               needs the top (8-u2) bits of c2 to match the top of low */
            unsigned want = (low >> u2) << u2;
            if (((c2 << u2) & 0xFF) != want) continue;
            t2 = low & ((1u << u2) - 1);
            bc = 8 + u1 + u2;
            if (!best || bc < best) {
                best = bc;
                *pc = c; *pt1 = t1; *pt2 = t2;
                if (bc == 8 + 3 + 3) return bc;  /* can't do better  */
            }
        }
    }
    return best;
}

unsigned medium_pack_track(dms_medium_state *m, const unsigned char *src,
                           unsigned srclen, unsigned *usum_out,
                           unsigned *stage2_out)
{
    m->bitpos = 0;
    unsigned pos = 0;
    /* track checksum: 16-bit sum of the ORIGINAL bytes */
    unsigned usum = 0;
    for (unsigned k = 0; k < srclen; k++) usum = (usum + src[k]) & 0xFFFF;

    while (pos < srclen) {
        /* greedy longest match: len 3..66, dist 1..min(0x4000, bytes so
           far, in the ring the decoder holds); overlapping copies are
           handled exactly like the decoder does them, byte per byte. */
        unsigned bestlen = 0, bestdist = 0;
        unsigned maxd = m->loc < MWINDOW ? m->loc : MWINDOW;
        for (unsigned dist = 1; dist <= maxd; dist++) {
            unsigned l = 0;
            while (l < 66 && pos + l < srclen) {
                unsigned char c = (l < dist)
                    ? m->text[(m->loc - dist + l) & MMASK]
                    : src[pos + l - dist];
                if (c != src[pos + l]) break;
                l++;
            }
            if (l > bestlen) { bestlen = l; bestdist = dist; }
            if (bestlen == 66) break;
        }
        if (bestlen > srclen - pos) bestlen = srclen - pos;

        if (bestlen >= 3) {
            unsigned c, t1, t2;
            unsigned bc = medium_encode_dist(bestlen, bestdist,
                                             &c, &t1, &t2);
            if (bc && bc + 1 < 1 + 8 * bestlen) {   /* worth it vs literals */
                mputbit(m, 0);
                mputbits(m, c, 8);
                mputbits(m, t1, (int) d_len[c]);
                mputbits(m, t2, (int) d_len[(unsigned) (((c << d_len[c]) | t1) & 0xFF)]);
                for (unsigned k = 0; k < bestlen; k++)
                    m->text[m->loc++ & MMASK] = src[pos + k];
                pos += bestlen;
                continue;
            }
        }
        /* literal fallback (single byte, or no profitable match) */
        mputbit(m, 1);
        mputbits(m, src[pos], 8);
        m->text[m->loc++ & MMASK] = src[pos];
        pos++;
    }

    if (m->bitpos & 7) {
        m->out[m->bitpos >> 3] &= (unsigned char) (0xFF00 >> (m->bitpos & 7));
        m->bitpos = (m->bitpos + 7) & ~7u;
    }
    /* decoder advances text_loc by +66 after each track (mirror) */
    m->loc = (m->loc + 66) & MMASK;
    *usum_out = usum;
    *stage2_out = m->bitpos >> 3;
    return m->bitpos >> 3;
}
