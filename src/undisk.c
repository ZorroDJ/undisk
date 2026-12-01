/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * undisk - unzip-like utility for Amiga disk images (.adf and .dms)
 *
 * ADF support based on ADFlib (https://github.com/adflib/ADFlib, LGPL-2.1),
 * following the structure of its unadf example.  DMS decompaction uses the
 * xDMS code by Andre Rodrigues de la Rocha (public domain), vendored in
 * dms/ and lifted from FS-UAE's archivers/dms.
 *
 * License: GPL-2-or-later (the tool). ADFlib remains LGPL-2.1.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <libgen.h>
#include <sys/stat.h>

#include <adflib.h>
#include "dms/dms_compat.h"
#include "dms/dms_write.h"

/* dms/pfile.cpp entry */
#ifdef __cplusplus
extern "C"
#endif
unsigned short DMS_Process_File(struct zfile *fi, struct zfile *fo,
                                unsigned short cmd, unsigned short opt,
                                unsigned short PCRC, unsigned short pwd,
                                int part, struct zfile **extra);
#define DMS_CMD_UNPACK 6 /* CMD_UNPACK */

enum img_type { IMG_UNKNOWN, IMG_ADF, IMG_DMS };

static const char *progname = "undisk";

static enum img_type sniff_type(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return IMG_UNKNOWN;
    unsigned char b[4] = { 0 };
    size_t n = fread(b, 1, 4, f);
    fclose(f);
    if (n == 4 && b[0] == 'D' && b[1] == 'M' && b[2] == 'S' && b[3] == '!')
        return IMG_DMS;
    /* an ADF of any size (DD 901120, HD 1802240, ...) - just be OFS/FFS-ish:
       bootblock 'DO[S\\xNN]' or size multiple of 512 */
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size % 512 == 0 && st.st_size > 0)
        return IMG_ADF;
    (void) b;
    return n == 0 ? IMG_UNKNOWN : IMG_ADF;
}

/* Decompress a DMS to a temporary ADF file. Returns malloc'd path or NULL. */
static char *dms_to_adf(const char *dmspath, const char *outhint)
{
    zfile *fi = zfile_fopen(dmspath, "rb");
    if (!fi) {
        fprintf(stderr, "%s: cannot open %s\n", progname, dmspath);
        return NULL;
    }
    char outname[512];
    if (outhint) {
        snprintf(outname, sizeof outname, "%s", outhint);
    } else {
        char base[400];
        snprintf(base, sizeof base, "%s", dmspath);
        char *dot = strrchr(base, '.');
        if (dot && strcasecmp(dot, ".dms") == 0) *dot = 0;
        snprintf(outname, sizeof outname, "%s.adf", base);
    }
    zfile *fo = zfile_fopen(outname, "wb+");
    if (!fo) {
        fprintf(stderr, "%s: cannot create %s\n", progname, outname);
        zfile_fclose(fi);
        return NULL;
    }
    unsigned short rc = DMS_Process_File(fi, fo, DMS_CMD_UNPACK, 0, 0,
                                         (unsigned short)-1, 0, NULL);
    zfile_fclose(fi);
    zfile_fclose(fo);
    if (rc != 0) {
        fprintf(stderr, "%s: DMS decompaction failed (code %u)\n",
                progname, rc);
        remove(outname);
        return NULL;
    }
    return strdup(outname);
}

/* ------------------------------------------------------------------ list -- */
static void list_volume(struct AdfVolume *vol, const char *vname,
                        int show_comments, const char *dirpath)
{
    struct AdfList *list = adfGetDirEnt(vol, vol->curDirPtr);
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        char pathbuf[1024];
        snprintf(pathbuf, sizeof pathbuf, "%s%s%s",
                 dirpath ? dirpath : "", dirpath ? "/" : "", e->name);
        switch (e->type) {
        case ADF_ST_DIR:
            printf("d         %s\n", pathbuf);
            if (adfChangeDir(vol, e->name) == ADF_RC_OK) {
                list_volume(vol, vname, show_comments, pathbuf);
                adfParentDir(vol); /* then go back */
            }
            break;
        case ADF_ST_FILE:
            printf("- %8u %s%s%s\n",
                   (unsigned) e->size, pathbuf,
                   (show_comments && e->comment && e->comment[0]) ? "  ; " : "",
                   (show_comments && e->comment && e->comment[0]) ? e->comment : "");
            break;
        default:
            break;
        }
    }
    adfFreeDirList(list);
}

/* --------------------------------------------------------------- extract -- */
static int buf_extract_file(struct AdfVolume *vol, struct AdfEntry *e,
                            const char *outpath);

static int buf_extract_volume(struct AdfVolume *vol, const char *outdir,
                              const char *sub)
{
    int n = 0;
    struct AdfList *list = adfGetDirEnt(vol, vol->curDirPtr);
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        char target[1024];
        snprintf(target, sizeof target, "%s/%s%s%s", outdir, sub ? sub : "",
                 sub ? "/" : "", e->name);
        if (e->type == ADF_ST_DIR) {
            mkdir(target, 0777);
            if (adfChangeDir(vol, e->name) == ADF_RC_OK) {
                char subbuf[1024];
                snprintf(subbuf, sizeof subbuf, "%s%s%s", sub ? sub : "",
                         sub ? "/" : "", e->name);
                n += buf_extract_volume(vol, outdir, subbuf);
                adfParentDir(vol);
            }
        } else if (e->type == ADF_ST_FILE) {
            n += buf_extract_file(vol, e, target) == 0 ? 1 : 0;
            printf("  extracted %-40s (%u bytes)\n", target,
                   (unsigned) e->size);
        }
    }
    adfFreeDirList(list);
    return n;
}

static int buf_extract_file(struct AdfVolume *vol, struct AdfEntry *e,
                            const char *outpath)
{
    struct AdfFile *fh = adfFileOpen(vol, e->name, ADF_FILE_MODE_READ);
    if (!fh) return -1;
    FILE *out = fopen(outpath, "wb");
    if (!out) { adfFileClose(fh); return -1; }
    unsigned char buf[8192];
    size_t r;
    while ((r = adfFileRead(fh, sizeof buf, buf)) > 0)
        fwrite(buf, 1, r, out);
    fclose(out);
    adfFileClose(fh);
    return 0;
}

/* ------------------------------------------------------------------ usage - */
static void usage(void)
{
    printf(
        "undisk - inspect and unpack Amiga disk images (.adf, .dms)\n\n"
        "usage:\n"
        "  undisk info <image>              show image/volume information\n"
        "  undisk list [-c] <image> [vol#]  list contents (-c: show comments)\n"
        "  undisk x[tract] <image> [outdir] [vol#]\n"
        "                                   extract all files\n"
        "  undisk dms2adf <file.dms> [out]  decompact DMS to ADF\n"
        "  undisk adf2dms [-r|-q|-m|-d|--heavy1|--heavy2] <file.adf> [out]\n"
        "                                   NOCOMP / SIMPLE / QUICK / MEDIUM / DEEP / HEAVY1/2\n\n"
        "DMS images are decompacted to a temporary ADF transparently.\n");
}

static int cmd_info(const char *image)
{
    struct AdfDevice *dev = adfDevOpen(image, ADF_ACCESS_MODE_READONLY);
    if (!dev) {
        fprintf(stderr, "%s: cannot open device %s\n", progname, image);
        return 1;
    }
    if (adfDevMount(dev) != ADF_RC_OK) {
        fprintf(stderr, "%s: cannot mount device\n", progname);
        adfDevClose(dev);
        return 1;
    }
    printf("image   : %s\n", image);
    const char *tname = "unknown";
    switch (dev->type) {
    case ADF_DEVTYPE_FDD:   tname = "floppy DD (880k)"; break;
    case ADF_DEVTYPE_FDD81: tname = "floppy DD (81 trk)"; break;
    case ADF_DEVTYPE_FDD82: tname = "floppy DD (82 trk)"; break;
    case ADF_DEVTYPE_FDD83: tname = "floppy DD (83 trk)"; break;
    case ADF_DEVTYPE_FDD84: tname = "floppy DD (84 trk)"; break;
    case ADF_DEVTYPE_FHD:   tname = "floppy HD (1760k)"; break;
    case ADF_DEVTYPE_FHD1520: tname = "floppy HD (1520k)"; break;
    case ADF_DEVTYPE_HDF:   tname = "hardfile"; break;
    case ADF_DEVTYPE_HD:    tname = "harddisk"; break;
    default: break;
    }
    printf("type    : %s\n", tname);
    printf("geometry: %u cylinders x %u heads x %u sectors, %u blocks\n",
           (unsigned) dev->geometry.cylinders, (unsigned) dev->geometry.heads,
           (unsigned) dev->geometry.sectors, (unsigned) dev->sizeBlocks);
    for (int i = 0; i < dev->nVol; i++) {
        struct AdfVolume *vol = adfVolMount(dev, (int) i,
                                            ADF_ACCESS_MODE_READONLY);
        if (!vol) continue;
        printf("volume %u: '%s'  fs=%s  boot=%s\n", i,
               vol->volName ? vol->volName : "(none)",
               (vol->fs.type & 1) ? "FFS" : "OFS",
               vol->bootCode ? "yes" : "no");
        adfVolUnMount(vol);
    }
    adfDevUnMount(dev);
    adfDevClose(dev);
    return 0;
}

static int cmd_list(const char *image, int volnum, int show_comments)
{
    struct AdfDevice *dev = adfDevOpen(image, ADF_ACCESS_MODE_READONLY);
    if (!dev) return 1;
    if (adfDevMount(dev) != ADF_RC_OK) { adfDevClose(dev); return 1; }
    struct AdfVolume *vol = adfVolMount(dev, volnum, ADF_ACCESS_MODE_READONLY);
    if (!vol) { adfDevUnMount(dev); adfDevClose(dev); return 1; }
    printf("volume  : '%s'\n", vol->volName ? vol->volName : "(none)");
    list_volume(vol, vol->volName, show_comments, NULL);
    adfVolUnMount(vol);
    adfDevUnMount(dev);
    adfDevClose(dev);
    return 0;
}

static int cmd_extract(const char *image, const char *outdir, int volnum)
{
    struct AdfDevice *dev = adfDevOpen(image, ADF_ACCESS_MODE_READONLY);
    if (!dev) return 1;
    if (adfDevMount(dev) != ADF_RC_OK) { adfDevClose(dev); return 1; }
    struct AdfVolume *vol = adfVolMount(dev, volnum, ADF_ACCESS_MODE_READONLY);
    if (!vol) { adfDevUnMount(dev); adfDevClose(dev); return 1; }
    char vdir[1024];
    snprintf(vdir, sizeof vdir, "%s/%s", outdir,
             vol->volName && vol->volName[0] ? vol->volName : "volume0");
    mkdir(outdir, 0777);
    mkdir(vdir, 0777);
    int n = buf_extract_volume(vol, vdir, NULL);
    printf("extracted %d files into %s\n", n, vdir);
    adfVolUnMount(vol);
    adfDevUnMount(dev);
    adfDevClose(dev);
    return 0;
}

/* Decompact DMS images transparently: returns an image path (malloc'd for
 * DMS inputs, or the original for ADF) - or NULL on error. */
static char *prepare_image(const char *image)
{
    if (sniff_type(image) == IMG_DMS) {
        char *adf = dms_to_adf(image, NULL);
        if (!adf) return NULL;
        fprintf(stderr, "%s: DMS decompacted to %s\n", progname, adf);
        return adf;
    }
    return strdup(image);
}

int main(int argc, char *argv[])
{
    if (argc < 3) { usage(); return 1; }
    const char *cmd = argv[1];

    adfLibInit();

    int rc = 1;
    if (!strcmp(cmd, "info") && argc >= 3) {
        char *img = prepare_image(argv[2]);
        if (!img) { adfLibCleanUp(); return 1; }
        rc = cmd_info(img);
        free(img);
    } else if (!strcmp(cmd, "list") && argc >= 3) {
        int cmode = 0, vi = 0;
        const char *imgarg = NULL;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "-c")) cmode = 1;
            else if (!imgarg) imgarg = argv[i];
            else vi = atoi(argv[i]);
        }
        char *img = prepare_image(imgarg);
        if (!img) { adfLibCleanUp(); return 1; }
        rc = cmd_list(img, vi, cmode);
        if (img != imgarg) { remove(img); free(img); }
    } else if ((!strcmp(cmd, "x") || !strcmp(cmd, "extract")) && argc >= 3) {
        char *img = prepare_image(argv[2]);
        if (!img) { adfLibCleanUp(); return 1; }
        rc = cmd_extract(img, argc > 3 ? argv[3] : ".", argc > 4 ? atoi(argv[4]) : 0);
        if (img != argv[2]) { remove(img); free(img); }
    } else if (!strcmp(cmd, "adf2dms") && argc >= 3) {
        int mode = 0;
        char err[256] = "";
        const char *in = NULL, *out = NULL;
        char autoname[512];
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "-r") || !strcmp(argv[i], "--rle")) mode = 1;
            else if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quick")) mode = 2;
            else if (!strcmp(argv[i], "-m") || !strcmp(argv[i], "--medium")) mode = 3;
            else if (!strcmp(argv[i], "-d") || !strcmp(argv[i], "--deep")) mode = 4;
            else if (!strcmp(argv[i], "--heavy1")) mode = 5;
            else if (!strcmp(argv[i], "--heavy2")) mode = 6;
            else if (!in) in = argv[i];
            else if (!out) out = argv[i];
        }
        if (!in) { usage(); adfLibCleanUp(); return 1; }
        if (!out) {
            snprintf(autoname, sizeof autoname, "%s", in);
            char *dot = strrchr(autoname, '.');
            if (dot && strcasecmp(dot, ".adf") == 0) *dot = 0;
            snprintf(autoname + strlen(autoname),
                     sizeof autoname - strlen(autoname), ".dms");
            out = autoname;
        }
        if (dms_write_adf_as_dms(in, out, err, sizeof err, mode) == 0) {
            printf("%s -> %s%s\n", in, out,
                   mode == 1 ? " (rle)" : mode == 2 ? " (quick)" :
                   mode == 3 ? " (medium)" : mode == 4 ? " (deep)" :
                   mode == 5 ? " (heavy1)" : mode == 6 ? " (heavy2)" : "");
            rc = 0;
        } else {
            fprintf(stderr, "%s: %s\n", progname, err);
            rc = 1;
        }
    } else if (!strcmp(cmd, "dms2adf") && argc >= 3) {
        char *out = dms_to_adf(argv[2], argc > 3 ? argv[3] : NULL);
        if (out) { printf("%s -> %s\n", argv[2], out); free(out); rc = 0; }
        else rc = 1;
    } else {
        usage();
    }

    adfLibCleanUp();
    return rc;
}
