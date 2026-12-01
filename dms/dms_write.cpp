/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_write.cpp - minimal DMS writer for the undisk project.
 *
 * Produces DMS archives (modes 0-6) from a raw DD ADF image, up to 84
 * cylinders / tracks 0-83. Mode selection, RLE preprocessing and track
 * records live here; DEEP, MEDIUM and HEAVY have separate encoder files.
 * Every compressed track may fall back to NOCOMP. Two checksums protect
 * the payload:
 *   - track data CRC   (dms_CreateCRC, the same polynomial used for the
 *     header and track-header CRCs) over the packed bytes,
 *   - track data checksum (dms_Calc_CheckSum, a 16-bit wrapping byte sum)
 *     over the original unpacked bytes.
 *
 * CRC/checksum routines are from xDMS by Andre Rodrigues de la Rocha
 * (public domain), same as the rest of the dms/ directory.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cdata.h"
#include "crc_csum.h"

#include "dms_write.h"
#include "dms_medium.h"
#include "dms_deep.h"
#include "dms_heavy.h"

/* RLE packer per track - SIMPLE cmode 1. See docs/dms-format.txt
 * (FUN_00224a20 of DMS 1.11).  Escape byte 0x90:
 *   byte                       -> byte                (literals)
 *   [0x90] run==1
 *   byte==esc, run==1          -> esc, 0x00           (escaped literal)
 *   run==2, byte!=esc          -> byte, byte
 *   run==2, byte==esc          -> esc, 0x00, esc, 0x00
 *   3<=run<255                 -> esc, run, byte
 *   run>=255                   -> esc, 0xff, byte, hi, lo (be16 run)
 * Returns packed length; *usum_out = 16-bit sum of ORIGINAL bytes
 * (the DMS track checksum). */

#define HEADLEN 56
#define THLEN   20
#define CYL_BLOCKS   22          /* 11 sectors * 2 heads */
#define CYL_BYTES    (CYL_BLOCKS * 512)
#define DMS_MAX_CYL  84          /* tracks 0..83 */

static void put_be16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char) ((v >> 8) & 0xff);
    p[1] = (unsigned char) (v & 0xff);
}

static void put_be24(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char) ((v >> 16) & 0xff);
    p[1] = (unsigned char) ((v >> 8) & 0xff);
    p[2] = (unsigned char) (v & 0xff);
}

static void put_be32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char) ((v >> 24) & 0xff);
    p[1] = (unsigned char) ((v >> 16) & 0xff);
    p[2] = (unsigned char) ((v >> 8) & 0xff);
    p[3] = (unsigned char) (v & 0xff);
}


static unsigned rle_pack_track(const unsigned char *src, unsigned srclen,
                               unsigned char *dst, unsigned *usum_out)
{
    unsigned esc = 0x90;
    unsigned i = 0, o = 0;
    unsigned usum = 0;
    while (i < srclen) {
        unsigned char b = src[i];
        unsigned run = 1;
        while (i + run < srclen && src[i + run] == b && run < 0xfffe)
            run++;
        i += run;
        usum = (usum + (b * (run & 0xffff))) & 0xffff; /* low 16 bits suffice */
        if (run == 1) {
            dst[o++] = b;
            if (b == esc) dst[o++] = 0;
        } else if (run == 2) {
            dst[o++] = b;
            if (b == esc) { dst[o++] = 0; dst[o++] = b; dst[o++] = 0; }
            else dst[o++] = b;
        } else if (run < 0xff) {
            dst[o++] = (unsigned char) esc;
            dst[o++] = (unsigned char) run;
            dst[o++] = b;
        } else {
            dst[o++] = (unsigned char) esc;
            dst[o++] = 0xff;
            dst[o++] = b;
            dst[o++] = (unsigned char) ((run >> 8) & 0xff);
            dst[o++] = (unsigned char) (run & 0xff);
        }
    }
    *usum_out = usum;
    return o;
}


/* ------------------------------------------------------------------ *
 * QUICK (cmode 2) packer - our own encoder, token format defined by
 * the decoder (dms/u_quick.cpp):
 *   bit 1 + 8 bits                -> literal byte
 *   bit 0 + 2 bits + 8 bits       -> match: len = bits2+2 (2..5),
 *                                    dist = bits8bit+1 (1..256)
 * Sliding window of 256 bytes (dms_text), MSB-first bit stream.
 * The decoder keeps the dictionary across tracks (text[] + text_loc
 * survive, loc is initialised to 251 = 0xFB at archive start and gets
 * +5 after each track) - the encoder must mirror that state exactly.
 * See docs/dms-format.txt.
 * ------------------------------------------------------------------ */
#define QWINDOW 256

typedef struct {
    unsigned char text[0x4000];   /* decoder-side dictionary ring */
    unsigned      loc;            /* next write position (& 0xff) */
    unsigned char out[CYL_BYTES * 2 + 16];
    unsigned      bitpos;         /* bits written so far          */
    unsigned      _lzlen;         /* QUICK: LZ-stage output length */
} dms_quick_state;

static void qputbit(dms_quick_state *q, unsigned bit)
{
    if ((q->bitpos & 7) == 0) q->out[q->bitpos >> 3] = 0;
    if (bit) q->out[q->bitpos >> 3] |= (unsigned char) (0x80 >> (q->bitpos & 7));
    q->bitpos++;
}

static void qputbits(dms_quick_state *q, unsigned val, int n)
{
    for (int k = n - 1; k >= 0; k--) qputbit(q, (val >> k) & 1);
}

/* emit one byte into the dictionary + output stream */
static void qliteral(dms_quick_state *q, unsigned char b)
{
    qputbit(q, 1);
    qputbits(q, b, 8);
    q->text[q->loc++ & (QWINDOW - 1)] = b;
}

static unsigned quick_pack_track(dms_quick_state *q, const unsigned char *src,
                                 unsigned srclen)
{
    q->bitpos = 0;                 /* fresh bit stream per track */
    for (unsigned pos = 0; pos < srclen; ) {
        /* greedy longest match, len 2..5, dist 1..256 over ring */
        unsigned bestlen = 0, bestdist = 0;
        for (unsigned dist = 1; dist <= QWINDOW && dist <= q->loc; dist++) {
            unsigned l = 0;
            while (l < 5 && pos + l < srclen) {
                /* byte the decoder would produce at offset l: for the
                   overlapping part (l >= dist) the copy reads its own
                   output, i.e. src[pos + l - dist]                  */
                unsigned char c = (l < dist)
                    ? q->text[(q->loc - dist + l) & (QWINDOW - 1)]
                    : src[pos + l - dist];
                if (c != src[pos + l]) break;
                l++;
            }
            if (l > bestlen) { bestlen = l; bestdist = dist; }
        }
        if (bestlen >= 2) {
            if (bestlen > srclen - pos) bestlen = srclen - pos;
            qputbit(q, 0);
            qputbits(q, bestlen - 2, 2);
            qputbits(q, bestdist - 1, 8);
            for (unsigned k = 0; k < bestlen; k++)
                q->text[q->loc++ & (QWINDOW - 1)] = src[pos + k];
            pos += bestlen;
        } else {
            qliteral(q, src[pos++]);
        }
    }
    /* flush partial byte */
    if (q->bitpos & 7) {
        /* decoder stops by output count, padding is ignored; still zero it */
        q->out[q->bitpos >> 3] &= (unsigned char) (0xff00 >> (q->bitpos & 7));
        q->bitpos = (q->bitpos + 7) & ~7u;
    }
    /* decoder post-track text_loc adjustment (+5), mirrored */
    q->loc = (q->loc + 5) & (QWINDOW - 1);
    return q->bitpos >> 3;
}

static void quick_state_init(dms_quick_state *q)
{
    memset(q->text, 0, sizeof q->text);
    q->loc = 0xfb;                /* 251, same as decoder init */
    q->bitpos = 0;
}

int dms_write_adf_as_dms(const char *adfpath, const char *dmspath,
                         char *err, size_t errlen, int mode)
{
    FILE *in = fopen(adfpath, "rb");
    if (!in) {
        snprintf(err, errlen, "cannot open %s", adfpath);
        return -1;
    }
    fseek(in, 0, SEEK_END);
    long fsize = ftell(in);
    fseek(in, 0, SEEK_SET);

    if (fsize % 512 != 0 || fsize == 0) {
        snprintf(err, errlen, "%s: size %ld is not a multiple of 512",
                 adfpath, fsize);
        fclose(in);
        return -1;
    }
    unsigned long blocks = (unsigned long) fsize / 512;
    if (blocks % CYL_BLOCKS != 0) {
        snprintf(err, errlen,
                 "%s: %lu blocks are not whole cylinders (%d blocks/cylinder)",
                 adfpath, blocks, CYL_BLOCKS);
        fclose(in);
        return -1;
    }
    unsigned long cylinders = blocks / CYL_BLOCKS;
    if (cylinders < 1 || cylinders > DMS_MAX_CYL) {
        snprintf(err, errlen,
                 "%s: %lu cylinders out of DMS range (1..%d)",
                 adfpath, cylinders, DMS_MAX_CYL);
        fclose(in);
        return -1;
    }

    FILE *out = fopen(dmspath, "wb");
    if (!out) {
        snprintf(err, errlen, "cannot create %s", dmspath);
        fclose(in);
        return -1;
    }

    unsigned char *cyl = (unsigned char *) malloc(CYL_BYTES);
    if (!cyl) {
        snprintf(err, errlen, "out of memory");
        fclose(in);
        fclose(out);
        return -1;
    }
    unsigned char *store = NULL;

    /* ---- archive header (56 bytes) ---- */
    unsigned char h[HEADLEN];
    memset(h, 0, sizeof h);
    h[0] = 'D'; h[1] = 'M'; h[2] = 'S'; h[3] = '!';
    memset(h + 4, ' ', 6);              /* info field (DMS uses spaces) */
    put_be16(h + 10, 0);                /* general info: no flags       */
    put_be32(h + 12, (unsigned long) time(NULL));
    put_be16(h + 16, 0);                /* lowest track                 */
    put_be16(h + 18, (unsigned) (cylinders - 1));
    /* h[20]: creation MS-DOS style drive/machine byte - leave 0         */
    unsigned long pk_total = cylinders * CYL_BYTES;   /* packed data only */
    put_be24(h + 21, (unsigned) pk_total & 0xffffff);
    /* h[24]: high size byte, zero for supported DD images              */
    put_be24(h + 25, (unsigned) blocks * 512);
    /* h[28..45]: 6*3 bytes disk info - all zero                         */
    put_be16(h + 46, mode >= 5 ? 111 : 100); /* format version          */
    put_be16(h + 48, mode >= 5 ? 111 : 100); /* minimum decoder version */
    put_be16(h + 50, 0);                /* disk type: 0 = FFS/OFS generic */
    put_be16(h + 52, (unsigned) mode);  /* mostly-used mode            */
    put_be16(h + 54, dms_CreateCRC(h + 4, HEADLEN - 6));
    fwrite(h, 1, HEADLEN, out);

    /* ---- one track (cylinder) per iteration ---- */
    store = (unsigned char *) malloc(CYL_BYTES * 2 + 8);
    unsigned mlen2 = CYL_BYTES;
    dms_quick_state qs;
    if (mode == 2) quick_state_init(&qs);
    unsigned long stored_total = 0;
    for (unsigned long t = 0; t < cylinders; t++) {
        if (fread(cyl, 1, CYL_BYTES, in) != CYL_BYTES) {
            snprintf(err, errlen, "short read at cylinder %lu", t);
            free(cyl);
            free(store);
            fclose(in);
            fclose(out);
            return -1;
        }
        unsigned char *packed = cyl;
        unsigned pklen  = CYL_BYTES;
        unsigned usum   = dms_Calc_CheckSum(cyl, CYL_BYTES);
        unsigned cmode  = 0;            /* NOCOMP                        */
        unsigned track_flags = 0;
        mlen2 = CYL_BYTES;
        if (mode == 1) {
            unsigned rlen = rle_pack_track(cyl, CYL_BYTES, store, &usum);
            if (rlen < CYL_BYTES) {     /* worth storing compressed      */
                packed = store;
                pklen  = rlen;
                cmode  = 1;             /* SIMPLE                        */
            }
        } else if (mode == 5 || mode == 6) {
            dms_heavy_result heavy;
            unsigned ignored_sum;
            unsigned intermediate_length = rle_pack_track(
                cyl, CYL_BYTES, store, &ignored_sum);
            if (dms_heavy_pack_track(cyl, CYL_BYTES, store, intermediate_length,
                                    mode, &heavy) != 0) {
                snprintf(err, errlen, "HEAVY encoding failed at cylinder %lu", t);
                free(cyl);
                free(store);
                fclose(in);
                fclose(out);
                return -1;
            }
            if (heavy.output_length < CYL_BYTES) {
                memcpy(store, heavy.output, heavy.output_length);
                packed = store;
                pklen = heavy.output_length;
                mlen2 = heavy.intermediate_length;
                cmode = mode;
                track_flags = heavy.flags;
            }
        } else if (mode == 4) {
            /* DEEP: two-stage like the others; decoder:
               Unpack_DEEP(b1,b2,pklen1,pklen2) then RLE stage.        */
            static dms_deep_state ds;
            dms_deep_state_init(&ds);
            unsigned usum2 = 0, stage2 = 0;
            unsigned midlen = rle_pack_track(cyl, CYL_BYTES, store, &usum2);
            unsigned dlen = deep_pack_track(&ds, store, midlen,
                                            &usum2, &stage2);
            if (dlen < CYL_BYTES) {
                pklen  = dlen;
                packed = ds.out;
                cmode  = 4;
                mlen2  = midlen;        /* pklen2: DEEP stage output */
            }
        }        else if (mode == 3) {
            /* MEDIUM: same two-stage shape as QUICK, stronger LZ
               (window 16 KiB, match len 3..66).  Decoder: MEDIUM-LZ
               (pklen2 bytes) then RLE (unpklen bytes).               */
            static dms_medium_state ms;
            dms_medium_state_init(&ms);
            unsigned usum2 = 0, stage2 = 0;
            unsigned midlen = rle_pack_track(cyl, CYL_BYTES, store, &usum2);
            unsigned mlen = medium_pack_track(&ms, store, midlen,
                                              &usum2, &stage2);
            if (getenv("UNDISK_MDEBUG")) fprintf(stderr,"track %lu midlen=%u mlen=%u stage2=%u\n",t,midlen,mlen,stage2);
            if (mlen < CYL_BYTES) {
                pklen  = mlen;
                packed = ms.out;
                cmode  = 3;
                mlen2  = midlen;        /* pklen2: MEDIUM stage output = mid */
            }
        }        else if (mode == 2) {
            /* QUICK is two-stage (mirrors the original DMS 1.11 and the
               xDMS decoder): track bytes are first RLE-packed, the RLE
               output is then LZ-packed, and that is what gets stored.
               Decoder: stored --LZ--> mid --RLE--> track bytes.       */
            unsigned midlen = rle_pack_track(cyl, CYL_BYTES, store, &usum);
            unsigned lzlen = quick_pack_track(&qs, store, midlen);
            if (lzlen < CYL_BYTES) {
                memcpy(store, qs.out, lzlen);
                pklen  = lzlen;         /* stored bytes (LZ of RLE)      */
                packed = store;
                cmode  = 2;
                mlen2  = midlen;        /* pklen2: LZ stage output size */
            }
        }
        unsigned dcrc = dms_CreateCRC(packed, pklen);
        unsigned char th[THLEN];
        memset(th, 0, sizeof th);
        th[0] = 'T'; th[1] = 'R';
        put_be16(th + 2, (unsigned) t);
        /* [4..5]: packed length needed to unpack: for SIMPLE the RLE
           decoder runs in place, same value as pklen1                    */
        put_be16(th + 4, pklen);
        put_be16(th + 6, pklen);        /* pklen1: stored length        */
        put_be16(th + 8, (unsigned) mlen2); /* pklen2: stage-1 output   */
        put_be16(th + 10, CYL_BYTES);   /* unpklen: final length        */
        th[12] = (unsigned char)track_flags; /* bit0 clear: reset after track */
        th[13] = (unsigned char) cmode;
        /* the decoder resets the dictionary after every track whose
           flags bit0 is clear (we always emit 0) - mirror that here,
           also when this very track fell back to NOCOMP               */
        if (mode == 2) quick_state_init(&qs);
        put_be16(th + 14, usum);
        put_be16(th + 16, dcrc);
        put_be16(th + 18, dms_CreateCRC(th, THLEN - 2));
        fwrite(th, 1, THLEN, out);
        fwrite(packed, 1, pklen, out);
        stored_total += pklen;
    }
    /* ---- optional trailing FILE_ID.DIZ track: omitted ----
       xDMS treats anything that is not a 'TR' header at this point as the
       end of the valid data and reports success. A final empty/thin
       record is not needed, but some tools like a terminator; xDMS's own
       writer semantics accept plain EOF, so stop here. */

    // Archive packed size counts payload only, not track headers. It is
    // only known after the per-track compression/fallback decisions.
    put_be24(h + 21, (unsigned) stored_total);
    put_be16(h + 54, dms_CreateCRC(h + 4, HEADLEN - 6));
    if (fseek(out, 0, SEEK_SET) != 0 || fwrite(h, 1, HEADLEN, out) != HEADLEN ||
        ferror(out)) {
        snprintf(err, errlen, "error finalizing %s", dmspath);
        free(cyl);
        free(store);
        fclose(in);
        fclose(out);
        return -1;
    }
    free(cyl);
    if (store) free(store);
    fclose(in);
    if (fclose(out) != 0) {
        snprintf(err, errlen, "error writing %s", dmspath);
        return -1;
    }
    return 0;
}
