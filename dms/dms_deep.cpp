/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_deep.cpp - DEEP (cmode 4) packer for undisk.
 *
 * Our own encoder written from the format spec.  The DEEP token format is
 * the one decoded by dms/u_deep.cpp (xDMS, public domain) and verified
 * against the DMS 1.11 format (see docs/dms-format.txt):
 *
 *   - adaptive Huffman tree over symbols 0..N_CHAR-1
 *     (N_CHAR = 256 - 2 + 60 = 314): symbol < 256 is a literal,
 *     symbol >= 256 is a match of length (symbol - 255) + THRESHOLD
 *   - DecodeChar walks root->leaf emitting one bit per level
 *     (bit 0 -> son[node], bit 1 -> son[node+1]); after each symbol
 *     frequency is incremented and the sibling order restored
 *     (update/reconst at MAX_FREQ 0x8000)
 *   - match distance = 1 + DecodePosition(); DecodePosition reads
 *     8 bits, then d_len[i] more: v = (d_code[i]<<8) | ((i<<d_len[i]|x)&0xFF)
 *     static canonical tables (same family as MEDIUM)
 *   - window 0x4000 (DBITMASK 0x3FFF), text_loc starts 0x3FC4, +60
 *     after each track; tree re-initialized when track flags bit0 = 0
 *     (we always emit flags=0 and rebuild the tree per track)
 */

#include <string.h>
#include <stdlib.h>

#include "cdata.h"
#include "tables.h"
#include "dms_deep.h"

#define F 60
#define THRESHOLD 2
#define N_CHAR (256 - THRESHOLD + F)
#define TdeeP (N_CHAR * 2 - 1)
#define ROOT (TdeeP - 1)
#define MAX_FREQ 0x8000
#define DBITMASK 0x3FFF

static USHORT d_freq[TdeeP + 1];
static USHORT d_prnt[TdeeP + N_CHAR];
static USHORT d_son[TdeeP];

static void deep_init_tabs(void)
{
    for (int i = 0; i < N_CHAR; i++) {
        d_freq[i] = 1;
        d_son[i] = (USHORT)(i + TdeeP);
        d_prnt[i + TdeeP] = i;
    }
    int i = 0, j = N_CHAR;
    while (j <= ROOT) {
        d_freq[j] = (USHORT)(d_freq[i] + d_freq[i + 1]);
        d_son[j] = i;
        d_prnt[i] = d_prnt[i + 1] = j;
        i += 2; j++;
    }
    d_freq[TdeeP] = 0xFFFF;
    d_prnt[ROOT] = 0;
}

static void deep_reconst(void)
{
    int j = 0;
    for (int i = 0; i < TdeeP; i++) {
        if (d_son[i] >= TdeeP) {
            d_freq[j] = (USHORT)((d_freq[i] + 1) / 2);
            d_son[j] = d_son[i];
            j++;
        }
    }
    int ii = 0, jj = N_CHAR;
    while (jj < TdeeP) {
        int k = ii + 1;
        int f = d_freq[jj] = (USHORT)(d_freq[ii] + d_freq[k]);
        for (k = jj - 1; f < d_freq[k]; k--)
            ;
        k++;
        int l = jj - k;
        memmove(&d_freq[k + 1], &d_freq[k], (size_t)l * sizeof(USHORT));
        d_freq[k] = f;
        memmove(&d_son[k + 1], &d_son[k], (size_t)l * sizeof(USHORT));
        d_son[k] = ii;
        ii += 2; jj++;
    }
    for (int t = 0; t < TdeeP; t++) {
        int k = d_son[t];
        if (k >= TdeeP) d_prnt[k] = t;
        else { d_prnt[k] = t; d_prnt[k + 1] = t; }
    }
}

static void deep_update(int c)
{
    if (d_freq[ROOT] == MAX_FREQ) deep_reconst();
    int node = d_prnt[c + TdeeP];
    do {
        int k = ++d_freq[node];
        int l = node + 1;
        if (k > d_freq[l]) {
            while (k > d_freq[++l])
                ;
            l--;
            d_freq[node] = d_freq[l];
            d_freq[l] = (USHORT)k;
            int a = d_son[node];
            d_prnt[a] = l;
            if (a < TdeeP) d_prnt[a + 1] = l;
            int b = d_son[l];
            d_son[l] = a;
            d_prnt[b] = node;
            if (b < TdeeP) d_prnt[b + 1] = node;
            d_son[node] = b;
            node = l;
        }
    } while ((node = d_prnt[node]) != 0);
}

void dms_deep_state_init(dms_deep_state *s)
{
    memset(s->out, 0, sizeof s->out);
    s->bitpos = 0;
}

static void dputbit(dms_deep_state *s, unsigned bit)
{
    if ((s->bitpos & 7) == 0) s->out[s->bitpos >> 3] = 0;
    if (bit) s->out[s->bitpos >> 3] |= (unsigned char) (0x80 >> (s->bitpos & 7));
    s->bitpos++;
}

static void dputbits(dms_deep_state *s, unsigned v, int n)
{
    for (int k = n - 1; k >= 0; k--) dputbit(s, (v >> k) & 1);
}

static void deep_encode_char(dms_deep_state *s, int c)
{
    /* A parent's children occupy consecutive slots: even = left,
       odd = right. Start at the symbol's slot, not its leaf marker.
       ROOT has no incoming edge and must not emit a bit. */
    int stack[N_CHAR], sp = 0;
    int node = d_prnt[c + TdeeP];
    while (node != ROOT) {
        stack[sp++] = node & 1;
        node = d_prnt[node];
    }
    while (sp) dputbit(s, (unsigned) stack[--sp]);
    deep_update(c);
}


static void deep_encode_position(dms_deep_state *s, unsigned dist)
{
    unsigned v = dist - 1;
    unsigned hi = v >> 8;
    /* find byte i with d_code[i] == hi such that the low byte is
       representable as (i << d_len[i] | extra) & 0xFF                */
    for (unsigned i = 0; i < 256; i++) {
        if (d_code[i] != hi) continue;
        int j = d_len[i];
        if (((i << j) & 0xFF) != (v & 0xFF & (unsigned) (0xFF << j) & 0xFF))
            continue;
        dputbits(s, i, 8);
        dputbits(s, v & ((1u << j) - 1), j);
        return;
    }
    /* unreachable in practice (tables cover 0..0x3FFF) */
    dputbits(s, 0, 8);
    dputbits(s, 0, 8);
}

unsigned deep_pack_track(dms_deep_state *s, const unsigned char *src,
                         unsigned srclen, unsigned *usum_out,
                         unsigned *stage2_out)
{
    static unsigned char text[0x4000];
    memset(text, 0, sizeof text);
    unsigned loc = 0x3FC4;
    s->bitpos = 0;
    unsigned usum = 0;
    for (unsigned k = 0; k < srclen; k++) usum = (usum + src[k]) & 0xFFFF;

    deep_init_tabs();

    /* match finder: hash of the first two bytes -> most recent position
       with that pair, plus per-slot chain walking older candidates      */
    static unsigned head[65536];
    static unsigned prev2[0x4000];
    memset(head, 0xFF, sizeof head);
    memset(prev2, 0xFF, sizeof prev2);

    unsigned pos = 0;
    while (pos < srclen) {
        unsigned bestlen = 0, bestdist = 0;
        if (pos + 1 < srclen) {
            unsigned key = (src[pos] << 8) | src[pos + 1];
            unsigned cand = head[key];
            int hops = 0;
            while (cand != 0xFFFFFFFFu && hops++ < 8) {
                unsigned dist = (loc - cand) & DBITMASK;
                if (dist == 0 || dist > loc) break;
                unsigned l = 0;
                while (l < 60 && pos + l < srclen) {
                    unsigned char ch = (l < dist)
                        ? text[(loc - dist + l) & DBITMASK]
                        : src[pos + l - dist];
                    if (ch != src[pos + l]) break;
                    l++;
                }
                if (l > bestlen) { bestlen = l; bestdist = dist; }
                if (bestlen == 60) break;
                cand = prev2[cand & DBITMASK];
            }
        }
        if (bestlen > srclen - pos) bestlen = srclen - pos;

        if (bestlen >= 3) {
            /* match symbol: 255 + len - THRESHOLD (len 3..61) */
            deep_encode_char(s, 255 + (int)bestlen - THRESHOLD);
            deep_encode_position(s, bestdist);
            for (unsigned k = 0; k < bestlen; k++)
                text[loc++ & DBITMASK] = src[pos + k];
            pos += bestlen;
        }
        else {
            /* literal path - always emits at least one byte per iteration */
            unsigned nlit = bestlen ? bestlen : 1;
            for (unsigned k = 0; k < nlit; k++) {
                deep_encode_char(s, src[pos]);
                text[loc++ & DBITMASK] = src[pos];
                pos++;
            }
        }
        /* record just-emitted two-byte key in the hash chain */
        if (pos >= 2) {
            unsigned r = (loc - 2) & DBITMASK;
            unsigned k2 = (src[pos - 2] << 8) | src[pos - 1];
            prev2[r] = head[k2];
            head[k2] = r;
        }
    }
    if (s->bitpos & 7) {
        s->out[s->bitpos >> 3] &= (unsigned char) (0xFF00 >> (s->bitpos & 7));
        s->bitpos = (s->bitpos + 7) & ~7u;
    }
    *usum_out = usum;
    *stage2_out = s->bitpos >> 3;
    return s->bitpos >> 3;
}
