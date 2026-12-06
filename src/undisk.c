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
#include <sys/types.h>
#include <dirent.h>
#include <ctype.h>
#include <unistd.h>
#include <errno.h>

#include <adflib.h>
#define BUILDING_WITH_CMAKE 1
#include <adf_util.h>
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

static void usage(void);
#ifdef HAVE_IPF2ADF
int undisk_ipf2adf(int argc, char **argv);
#endif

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
static int join_path(char *dst, size_t n, const char *a, const char *b)
{
    int r = snprintf(dst, n, "%s/%s", a, b);
    return (r >= 0 && (size_t) r < n) ? 0 : -1;
}

static int ensure_dir(const char *path)
{
    if (mkdir(path, 0777) == 0) return 0;
    if (errno != EEXIST) return -1;
    struct stat st;
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : -1;
}

static int extract_file_from(struct AdfVolume *vol, ADF_SECTNUM dir,
                             const char *name, const char *outpath,
                             int ignore_protection)
{
    ADF_SECTNUM old = vol->curDirPtr;
    vol->curDirPtr = dir;
    struct AdfFile *fh = adfFileOpen(vol, name, ADF_FILE_MODE_READ |
        (ignore_protection ? ADF_FILE_MODE_IGNORE_PROTECTION : 0));
    vol->curDirPtr = old;
    if (!fh) return -1;
    FILE *out = fopen(outpath, "wb");
    if (!out) { adfFileClose(fh); return -1; }
    unsigned char buf[8192];
    size_t r;
    int rc = 0;
    while ((r = adfFileRead(fh, sizeof buf, buf)) > 0) {
        if (fwrite(buf, 1, r, out) != r) { rc = -1; break; }
    }
    if (fclose(out) != 0) rc = -1;
    adfFileClose(fh);
    return rc;
}

static void extract_dir(struct AdfVolume *vol, ADF_SECTNUM dir,
                        const char *outdir, int *files, int *errors,
                        int ignore_protection)
{
    if (ensure_dir(outdir) != 0) {
        fprintf(stderr, "%s: cannot create directory %s: %s\n",
                progname, outdir, strerror(errno));
        ++*errors;
        return;
    }
    struct AdfList *list = adfGetDirEnt(vol, dir);
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        char target[4096];
        if (join_path(target, sizeof target, outdir, e->name) != 0) {
            fprintf(stderr, "%s: path too long: %s/%s\n", progname, outdir, e->name);
            ++*errors;
            continue;
        }
        if (e->type == ADF_ST_DIR) {
            extract_dir(vol, e->sector, target, files, errors, ignore_protection);
        } else if (e->type == ADF_ST_FILE) {
            if (extract_file_from(vol, dir, e->name, target, ignore_protection) == 0) {
                ++*files;
                printf("  extracted %-40s (%u bytes)\n", target,
                       (unsigned) e->size);
            } else {
                fprintf(stderr, "%s: cannot extract %s\n", progname, target);
                ++*errors;
            }
        }
    }
    adfFreeDirList(list);
}



/* ------------------------------------------------------- meta database --- */
/* xdftool-compatible sidecar files, written as *siblings* of the unpacked
 * volume directory (exactly like amitools Imager unpack/pack):
 *   <dir>.xdfmeta   line text db: "vol:DOSn,create_ts,disk_ts,mod_ts" header,
 *                   then "path:protect_short,mod_ts,comment" per entry
 *   <dir>.bootcode  raw 1024 byte boot block
 *   <dir>.blkdev    "cylinders,heads,sectors" and "blocksize" lines
 * Timestamps use the xdftool format "dd.mm.yyyy hh:mm:ss.tt"
 * (amiga epoch 1.1.1978).  The format is read/written also by xdftool. */

#define XDFMETA_SUFFIX   ".xdfmeta"
#define BOOTCODE_SUFFIX  ".bootcode"
#define BLKDEV_SUFFIX    ".blkdev"
#define AMIGA_EPOCH_YEAR 1978

static void meta_date_to_amiga(int year, int mon, int day,
                               int hour, int min, int sec, int frac,
                               int32_t *days, int32_t *mins, int32_t *ticks)
{
    struct DateTime dt = { year, mon, day, hour, min, sec };
    adfTime2AmigaTime(dt, days, mins, ticks);
    /* adfTime2AmigaTime() only handles whole seconds: add the .tt
       fraction (the xdftool timestamp format) on top of its result. */
    *ticks += (int32_t) frac;
}

static void meta_amiga_to_str(int32_t days, int32_t mins, int32_t ticks, char *out,
                              size_t n)
{
    int yy, mm, dd;
    adfDays2Date(days, &yy, &mm, &dd);
    snprintf(out, n, "%02d.%02d.%04d %02d:%02d:%02d.%02d",
             dd, mm, yy, mins / 60, mins % 60, (int) (ticks / 50),
             (int) (ticks % 50));
}

static int meta_str_to_amiga(const char *s, int32_t *days, int32_t *mins,
                             int32_t *ticks)
{
    int yy = AMIGA_EPOCH_YEAR, mm = 1, dd = 1, hh = 0, mi = 0, ss = 0, ft = 0;
    char dot;
    if (sscanf(s, "%2d.%2d.%4d %2d:%2d:%2d.%2d",
               &dd, &mm, &yy, &hh, &mi, &ss, &ft) < 3) {
        /* time-only or garbage: fall back to epoch */
        if (sscanf(s, "%2d:%2d:%2d.%2d", &hh, &mi, &ss, &ft) < 1)
            return -1;
        yy = AMIGA_EPOCH_YEAR; mm = 1; dd = 1;
    }
    if (mm < 1 || mm > 12 || dd < 1 || dd > 31 || hh < 0 || hh > 23 ||
        mi < 0 || mi > 59 || ft < 0 || ft > 49)
        return -1;
    meta_date_to_amiga(yy, mm, dd, hh, mi, ss, ft, days, mins, ticks);
    return 0;
}

/* xdftool short protection string: letters for attributes h/s/p/a and for
 * *allowed* r/w/e/d; everything else is dropped.  Round-trips through
 * amitools ProtectFlags.parse()/short_str(). */
static void meta_protect_short(int32_t acc, char out[9])
{
    char *o = out;
    if (acc & ADF_ACCMASK_H) *o++ = 'h';
    if (acc & ADF_ACCMASK_S) *o++ = 's';
    if (acc & ADF_ACCMASK_P) *o++ = 'p';
    if (acc & ADF_ACCMASK_A) *o++ = 'a';
    if (! (acc & ADF_ACCMASK_R)) *o++ = 'r';
    if (! (acc & ADF_ACCMASK_W)) *o++ = 'w';
    if (! (acc & ADF_ACCMASK_E)) *o++ = 'e';
    if (! (acc & ADF_ACCMASK_D)) *o++ = 'd';
    *o = 0;
}

/* exact inverse of amitools ProtectFlags.parse() for short strings:
 * "" -> 0, else base 0xF (r/w/e/d denied) plus named bits */
static int meta_protect_parse_short(const char *s, int32_t *mask)
{
    if (!*s) { *mask = 0; return 0; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        char *end = NULL;
        unsigned long v = strtoul(s, &end, 0);
        if (!s[2] || !end || *end || v > 0xffffffffUL) return -1;
        *mask = (int32_t) v;
        return 0;
    }
    int32_t m = 0xF;
    for (const unsigned char *p = (const unsigned char *) s; *p; p++) {
        switch (tolower(*p)) {
        case 'h': m |= ADF_ACCMASK_H; break;
        case 's': m |= ADF_ACCMASK_S; break;
        case 'p': m |= ADF_ACCMASK_P; break;
        case 'a': m |= ADF_ACCMASK_A; break;
        case 'r': m &= ~ADF_ACCMASK_R; break;
        case 'w': m &= ~ADF_ACCMASK_W; break;
        case 'e': m &= ~ADF_ACCMASK_E; break;
        case 'd': m &= ~ADF_ACCMASK_D; break;
        default: return -1;
        }
    }
    *mask = m;
    return 0;
}


/* ------------------------------------------------------- write support ---- */

#define UNDISK_MAX_TRACKS 84
#define UNDISK_MIN_TRACKS 80
#define UNDISK_HEADS      2
#define UNDISK_SECTORS    11

struct imgctx {
    char *path;
    char *adf_path;
    int is_dms;
    int volnum;
    int dirty;
    struct AdfDevice *dev;
    struct AdfVolume *vol;
};

static int is_dms_name(const char *path)
{
    const char *dot = strrchr(path, '.');
    return dot && strcasecmp(dot, ".dms") == 0;
}

static char *make_temp_file(const char *near, const char *tag)
{
    char *copy = strdup(near);
    if (!copy) return NULL;
    char *dir = dirname(copy);
    size_t n = strlen(dir) + strlen(tag) + 32;
    char *tmpl = malloc(n);
    if (!tmpl) { free(copy); return NULL; }
    snprintf(tmpl, n, "%s/.undisk-%s-XXXXXX", dir, tag);
    int fd = mkstemp(tmpl);
    if (fd < 0) { free(tmpl); free(copy); return NULL; }
    close(fd);
    free(copy);
    return tmpl;
}

static char *make_temp_generic(const char *tag)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) dir = "/tmp";
    size_t n = strlen(dir) + strlen(tag) + 32;
    char *tmpl = malloc(n);
    if (!tmpl) return NULL;
    snprintf(tmpl, n, "%s/undisk-%s-XXXXXX", dir, tag);
    int fd = mkstemp(tmpl);
    if (fd < 0) { free(tmpl); return NULL; }
    close(fd);
    return tmpl;
}

static int parse_tracks(const char *s, int *tracks)
{
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!s[0] || !end || *end || v < UNDISK_MIN_TRACKS || v > UNDISK_MAX_TRACKS)
        return -1;
    *tracks = (int) v;
    return 0;
}

static int parse_fs(const char *s, uint8_t *fs)
{
    if (!strcasecmp(s, "ofs")) { *fs = ADF_DOSFS_OFS; return 0; }
    if (!strcasecmp(s, "ffs")) { *fs = ADF_DOSFS_FFS; return 0; }
    if (!strcasecmp(s, "ffs-intl")) { *fs = ADF_DOSFS_FFS | ADF_DOSFS_INTL; return 0; }
    if (!strcasecmp(s, "ffs-dircache")) { *fs = ADF_DOSFS_FFS | ADF_DOSFS_DIRCACHE; return 0; }
    return -1;
}

static int ami_name_ok(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len > ADF_MAX_NAME_LEN) return 0;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 0;
    for (const unsigned char *p = (const unsigned char *) name; *p; p++)
        if (*p == '/' || *p == ':' || *p < 32) return 0;
    return 1;
}

static int split_target(const char *path, char **dirpart, char **name)
{
    char *tmp = strdup(path ? path : "");
    if (!tmp) return -1;
    char *p = tmp;
    while (*p == '/') p++;
    size_t len = strlen(p);
    while (len > 0 && p[len - 1] == '/') p[--len] = 0;
    if (len == 0) { free(tmp); return -1; }
    char *slash = strrchr(p, '/');
    if (slash) {
        *slash = 0;
        *dirpart = strdup(*p ? p : "");
        *name = strdup(slash + 1);
    } else {
        *dirpart = strdup("");
        *name = strdup(p);
    }
    free(tmp);
    if (!*dirpart || !*name || !**name) {
        free(*dirpart); free(*name); *dirpart = *name = NULL;
        return -1;
    }
    return 0;
}

static int resolve_dir(struct AdfVolume *vol, const char *path, int create,
                       ADF_SECTNUM *out)
{
    ADF_SECTNUM cur = vol->rootBlock;
    char *tmp = strdup(path ? path : "");
    if (!tmp) return -1;
    char *save = NULL;
    for (char *tok = strtok_r(tmp, "/", &save); tok;
         tok = strtok_r(NULL, "/", &save)) {
        if (!*tok) continue;
        if (!ami_name_ok(tok)) { free(tmp); return -1; }
        struct AdfEntryBlock eb;
        ADF_SECTNUM sect = adfGetEntryBlock(vol, cur, tok, &eb);
        if (sect == -1) {
            if (!create || adfCreateDir(vol, cur, tok) != ADF_RC_OK) {
                free(tmp);
                return -1;
            }
            sect = adfGetEntryBlock(vol, cur, tok, &eb);
            if (sect == -1) { free(tmp); return -1; }
        }
        if (eb.secType != ADF_ST_DIR) { free(tmp); return -1; }
        cur = sect;
    }
    free(tmp);
    *out = cur;
    return 0;
}

static int remove_path(struct AdfVolume *vol, ADF_SECTNUM parent,
                       const char *name, int recursive)
{
    struct AdfEntryBlock eb;
    ADF_SECTNUM sect = adfGetEntryBlock(vol, parent, name, &eb);
    if (sect == -1) return -1;
    if (eb.secType == ADF_ST_DIR) {
        struct AdfList *list = adfGetDirEnt(vol, sect);
        if (!recursive && list && list->content) {
            adfFreeDirList(list);
            fprintf(stderr, "%s: directory '%s' is not empty\n", progname, name);
            return -1;
        }
        if (recursive) {
            for (struct AdfList *l = list; l; l = l->next) {
                struct AdfEntry *e = (struct AdfEntry *) l->content;
                if (remove_path(vol, sect, e->name, 1) != 0) {
                    adfFreeDirList(list);
                    return -1;
                }
            }
        }
        adfFreeDirList(list);
    }
    return adfRemoveEntry(vol, parent, name) == ADF_RC_OK ? 0 : -1;
}

static int write_host_file(struct AdfVolume *vol, ADF_SECTNUM parent,
                           const char *name, const char *hostpath)
{
    if (!ami_name_ok(name)) {
        fprintf(stderr, "%s: invalid Amiga name '%s'\n", progname, name);
        return -1;
    }
    if (adfGetEntryBlockNum(vol, parent, name) != -1) {
        fprintf(stderr, "%s: '%s' already exists\n", progname, name);
        return -1;
    }
    FILE *in = fopen(hostpath, "rb");
    if (!in) {
        fprintf(stderr, "%s: cannot open %s\n", progname, hostpath);
        return -1;
    }
    ADF_SECTNUM old = vol->curDirPtr;
    vol->curDirPtr = parent;
    struct AdfFile *fh = adfFileOpen(vol, name, ADF_FILE_MODE_WRITE);
    vol->curDirPtr = old;
    if (!fh) {
        fclose(in);
        fprintf(stderr, "%s: cannot create '%s'\n", progname, name);
        return -1;
    }
    unsigned char buf[8192];
    size_t r;
    int rc = 0;
    while ((r = fread(buf, 1, sizeof buf, in)) > 0) {
        if (adfFileWrite(fh, (uint32_t) r, buf) != r) { rc = -1; break; }
    }
    if (ferror(in)) rc = -1;
    adfFileClose(fh);
    fclose(in);
    if (rc != 0) fprintf(stderr, "%s: write error on '%s'\n", progname, name);
    return rc;
}

static int pack_host_dir(struct AdfVolume *vol, const char *hostdir,
                         ADF_SECTNUM parent);

static int pack_host_entry(struct AdfVolume *vol, const char *hostdir,
                           const char *name, ADF_SECTNUM parent)
{
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", hostdir, name);
    struct stat st;
    if (lstat(path, &st) != 0) {
        fprintf(stderr, "%s: cannot stat %s\n", progname, path);
        return -1;
    }
    if (S_ISLNK(st.st_mode)) {
        fprintf(stderr, "%s: symbolic links are not supported: %s\n", progname, path);
        return -1;
    }
    if (!ami_name_ok(name)) {
        fprintf(stderr, "%s: invalid Amiga name '%s'\n", progname, name);
        return -1;
    }
    if (S_ISDIR(st.st_mode)) {
        if (adfCreateDir(vol, parent, name) != ADF_RC_OK) {
            fprintf(stderr, "%s: cannot create dir '%s'\n", progname, name);
            return -1;
        }
        ADF_SECTNUM sub = adfGetEntryBlockNum(vol, parent, name);
        if (sub == -1) return -1;
        return pack_host_dir(vol, path, sub);
    }
    if (S_ISREG(st.st_mode))
        return write_host_file(vol, parent, name, path);
    fprintf(stderr, "%s: unsupported file type: %s\n", progname, path);
    return -1;
}

static int pack_host_dir(struct AdfVolume *vol, const char *hostdir,
                         ADF_SECTNUM parent)
{
    DIR *d = opendir(hostdir);
    if (!d) {
        fprintf(stderr, "%s: cannot open directory %s\n", progname, hostdir);
        return -1;
    }
    struct dirent *de;
    int rc = 0;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (pack_host_entry(vol, hostdir, de->d_name, parent) != 0) {
            rc = -1;
            break;
        }
    }
    closedir(d);
    return rc;
}


struct meta_entry {
    char path[2048];
    int32_t access;
    int32_t days, mins, ticks;
    char comment[ADF_MAX_COMMENT_LEN + 1];
};

struct meta_db {
    char volume[ADF_MAX_NAME_LEN + 1];
    int have_header;
    int dos_type;
    int32_t cdays, cmins, cticks;
    int32_t ddays, dmins, dticks;
    struct meta_entry *ents;
    int nents;
};

static void meta_db_free(struct meta_db *db)
{
    free(db->ents);
    memset(db, 0, sizeof *db);
}

static char *meta_sidecar_path(const char *dir, const char *suffix)
{
    char *copy = strdup(dir);
    if (!copy) return NULL;
    size_t len = strlen(copy);
    while (len > 1 && copy[len - 1] == '/') copy[--len] = 0;
    size_t n = len + strlen(suffix) + 1;
    char *out = malloc(n);
    if (out) snprintf(out, n, "%s%s", copy, suffix);
    free(copy);
    return out;
}

static void meta_sanitize(char *s)
{
    for (char *p = s; *p; p++)
        if (*p == '\n' || *p == '\r') *p = ' ';
}

static int meta_write_entry_lines(struct AdfVolume *vol, ADF_SECTNUM sect,
                                  const char *dirpath, FILE *out)
{
    struct AdfList *list = adfGetDirEnt(vol, sect);
    if (!list) return -1;
    int rc = 0;
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        struct AdfEntryBlock eb;
        char pathbuf[1024], ts[40];
        if (snprintf(pathbuf, sizeof pathbuf, "%s%s%s", dirpath,
                     dirpath[0] ? "/" : "", e->name) >= (int) sizeof pathbuf) {
            fprintf(stderr, "%s: meta path too long: %s/%s\n",
                    progname, dirpath, e->name);
            rc = -1;
            break;
        }
        if (adfReadEntryBlock(vol, e->sector, &eb) != ADF_RC_OK) {
            fprintf(stderr, "%s: meta: cannot read entry %s\n", progname, pathbuf);
            rc = -1;
            break;
        }
        char prot[9];
        meta_protect_short(eb.access, prot);
        meta_amiga_to_str(eb.days, eb.mins, eb.ticks, ts, sizeof ts);
        char comment[sizeof eb.comment + 1];
        memcpy(comment, eb.comment, sizeof eb.comment);
        comment[sizeof eb.comment] = 0;
        meta_sanitize(comment);
        fprintf(out, "%s:%s,%s,%s\n", pathbuf, prot, ts, comment);
        if (e->type == ADF_ST_DIR) {
            char sub[1024];
            snprintf(sub, sizeof sub, "%s", pathbuf);
            if (meta_write_entry_lines(vol, e->sector, sub, out) != 0) {
                rc = -1;
                break;
            }
        }
    }
    adfFreeDirList(list);
    return rc;
}

/* writes <dir>.xdfmeta, <dir>.bootcode and <dir>.blkdev next to the
 * extracted volume directory (xdftool layout). */
static void meta_write_sidecars(struct AdfVolume *vol, const char *vdir)
{
    char *meta_path = meta_sidecar_path(vdir, XDFMETA_SUFFIX);
    char *boot_path = meta_sidecar_path(vdir, BOOTCODE_SUFFIX);
    char *dev_path = meta_sidecar_path(vdir, BLKDEV_SUFFIX);
    if (!meta_path || !boot_path || !dev_path) {
        fprintf(stderr, "%s: out of memory writing meta files\n", progname);
        goto done;
    }
    FILE *out = fopen(meta_path, "wb");
    if (!out) {
        fprintf(stderr, "%s: warning: cannot write %s: %s\n",
                progname, meta_path, strerror(errno));
        goto done;
    }
    struct AdfRootBlock root;
    char ts[40];
    if (adfReadRootBlock(vol, vol->rootBlock, &root) == ADF_RC_OK) {
        meta_amiga_to_str(root.cDays, root.cMins, root.cTicks, ts, sizeof ts);
        fprintf(out, "%s:DOS%c,%s,", vol->volName ? vol->volName : "",
                '0' + (char) (vol->fs.type & 7), ts);
        meta_amiga_to_str(root.days, root.mins, root.ticks, ts, sizeof ts);
        fprintf(out, "%s,%s\n", ts, ts);
        if (meta_write_entry_lines(vol, vol->rootBlock, "", out) != 0)
            fprintf(stderr, "%s: warning: incomplete meta database in %s\n",
                    progname, meta_path);
    } else {
        fprintf(stderr, "%s: warning: cannot read root block for meta\n", progname);
    }
    fclose(out);

    uint8_t boot[1024];
    if (adfVolReadBlock(vol, 0, boot) == ADF_RC_OK &&
        adfVolReadBlock(vol, 1, boot + 512) == ADF_RC_OK) {
        FILE *b = fopen(boot_path, "wb");
        if (b) {
            if (fwrite(boot, 1, sizeof boot, b) != sizeof boot ||
                fclose(b) != 0)
                fprintf(stderr, "%s: warning: cannot write %s\n", progname, boot_path);
        } else {
            fprintf(stderr, "%s: warning: cannot write %s: %s\n",
                    progname, boot_path, strerror(errno));
        }
    }
    FILE *d = fopen(dev_path, "w");
    if (d) {
        fprintf(d, "%u,%u,%u\n%u\n", vol->dev->geometry.cylinders,
                vol->dev->geometry.heads, vol->dev->geometry.sectors,
                vol->dev->geometry.blockSize);
        fclose(d);
    } else {
        fprintf(stderr, "%s: warning: cannot write %s: %s\n",
                progname, dev_path, strerror(errno));
    }
done:
    free(meta_path);
    free(boot_path);
    free(dev_path);
}

static int meta_db_load(const char *meta_path, struct meta_db *db)
{
    FILE *in = fopen(meta_path, "rb");
    if (!in) return -1;
    memset(db, 0, sizeof *db);
    db->dos_type = -1;
    int cap = 0, first = 1, rc = 0;
    char line[4096];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *rest = colon + 1;
        if (first) {
            first = 0;
            snprintf(db->volume, sizeof db->volume, "%s", line);
            db->have_header = 1;
            if (!strncmp(rest, "DOS", 3) && rest[3] >= '0' && rest[3] <= '7')
                db->dos_type = rest[3] - '0';
            /* create,disk,mod timestamps: keep the first two */
            char *c1 = strchr(rest, ',');
            if (!c1) { rc = -1; break; }
            char *c2 = strchr(c1 + 1, ',');
            if (!c2) { rc = -1; break; }
            *c1 = 0;
            char *c3 = strchr(c2 + 1, ',');
            if (c3) *c3 = 0;
            if (meta_str_to_amiga(c1 + 1, &db->cdays, &db->cmins, &db->cticks) != 0 ||
                meta_str_to_amiga(c2 + 1, &db->ddays, &db->dmins, &db->dticks) != 0) {
                rc = -1;
                break;
            }
            continue;
        }
        char *c1 = strchr(rest, ',');
        if (!c1) { rc = -1; break; }
        *c1 = 0;
        char *c2 = strchr(c1 + 1, ',');
        char *comment = NULL;
        if (c2) {
            *c2 = 0;
            comment = c2 + 1;
        }
        struct meta_entry *e = NULL;
        if (db->nents == cap) {
            cap = cap ? cap * 2 : 64;
            struct meta_entry *n =
                realloc(db->ents, (size_t) cap * sizeof *db->ents);
            if (!n) { rc = -1; break; }
            db->ents = n;
        }
        e = &db->ents[db->nents];
        memset(e, 0, sizeof *e);
        snprintf(e->path, sizeof e->path, "%s", line);
        if (meta_protect_parse_short(rest, &e->access) != 0 ||
            meta_str_to_amiga(c1 + 1, &e->days, &e->mins, &e->ticks) != 0) {
            fprintf(stderr, "%s: warning: bad meta line for %s\n",
                    progname, e->path);
            continue;
        }
        if (comment) snprintf(e->comment, sizeof e->comment, "%s", comment);
        db->nents++;
    }
    fclose(in);
    if (rc != 0) {
        fprintf(stderr, "%s: invalid meta database %s\n", progname, meta_path);
        meta_db_free(db);
        return -1;
    }
    return 0;
}

static int meta_apply_entry(struct AdfVolume *vol, const struct meta_entry *e)
{
    char *dir = NULL, *name = NULL;
    if (split_target(e->path, &dir, &name) != 0) return -1;
    ADF_SECTNUM parent;
    struct AdfEntryBlock eb;
    int rc = -1;
    if (resolve_dir(vol, dir, 0, &parent) == 0 &&
        adfGetEntryBlock(vol, parent, name, &eb) != -1) {
        rc = 0;
        if (adfSetEntryComment(vol, parent, name, e->comment) != ADF_RC_OK) rc = -1;
        if (adfSetEntryAccess(vol, parent, name, e->access) != ADF_RC_OK) rc = -1;
        if (adfSetEntryDate(vol, parent, name, e->days, e->mins, e->ticks) != ADF_RC_OK)
            rc = -1;
    }
    free(dir);
    free(name);
    return rc;
}

static int meta_apply_root(struct AdfVolume *vol, const struct meta_db *db)
{
    struct AdfRootBlock root;
    if (adfReadRootBlock(vol, vol->rootBlock, &root) != ADF_RC_OK) return -1;
    root.cDays = root.coDays = db->cdays;
    root.cMins = root.coMins = db->cmins;
    root.cTicks = root.coTicks = db->cticks;
    root.days = db->ddays;
    root.mins = db->dmins;
    root.ticks = db->dticks;
    return adfWriteRootBlock(vol, vol->rootBlock, &root) == ADF_RC_OK ? 0 : -1;
}

/* applies the sidecar .xdfmeta/.bootcode to a freshly built volume */
static int meta_apply_db(struct AdfVolume *vol, const char *srcdir,
                         const struct meta_db *db, int *meta_errors)
{
    if (db->have_header) {
        if (meta_apply_root(vol, db) != 0) ++*meta_errors;
        for (int i = 0; i < db->nents; i++) {
            if (meta_apply_entry(vol, &db->ents[i]) != 0) {
                fprintf(stderr, "%s: warning: cannot apply meta to %s\n",
                        progname, db->ents[i].path);
                ++*meta_errors;
            }
        }
    }
    char *boot_path = meta_sidecar_path(srcdir, BOOTCODE_SUFFIX);
    if (boot_path) {
        FILE *in = fopen(boot_path, "rb");
        if (in) {
            uint8_t boot[1024];
            if (fread(boot, 1, sizeof boot, in) == sizeof boot) {
                if (adfVolInstallBootBlock(vol, boot) != ADF_RC_OK) {
                    fprintf(stderr, "%s: warning: invalid boot code in %s\n",
                            progname, boot_path);
                    ++*meta_errors;
                }
            } else {
                fprintf(stderr, "%s: warning: short boot code in %s\n",
                        progname, boot_path);
                ++*meta_errors;
            }
            fclose(in);
        }
        free(boot_path);
    }
    return *meta_errors == 0 ? 0 : -1;
}

/* tracks geometry from the sidecar .blkdev, if any */
static int meta_load_blkdev(const char *srcdir, int *cyls, int *heads,
                            int *sects)
{
    char *p = meta_sidecar_path(srcdir, BLKDEV_SUFFIX);
    if (!p) return -1;
    FILE *in = fopen(p, "r");
    free(p);
    if (!in) return -1;
    unsigned h = 0, s = 0;
    int rc = fscanf(in, "%d,%u,%u", cyls, &h, &s);
    fclose(in);
    if (rc != 3) return -1;
    if (*cyls < UNDISK_MIN_TRACKS || *cyls > UNDISK_MAX_TRACKS ||
        h != UNDISK_HEADS || s != UNDISK_SECTORS)
        return -1;
    return 0;
}

static int build_adf_meta(const char *adfpath, int tracks, const char *label,
                          uint8_t fs, const char *srcdir,
                          const struct meta_db *db, const char *srcroot,
                          int *meta_errors);

static int build_adf(const char *adfpath, int tracks, const char *label,
                     uint8_t fs, const char *srcdir)
{
    return build_adf_meta(adfpath, tracks, label, fs, srcdir, NULL, NULL, NULL);
}

static int build_adf_meta(const char *adfpath, int tracks, const char *label,
                          uint8_t fs, const char *srcdir,
                          const struct meta_db *db, const char *srcroot,
                          int *meta_errors)
{
    struct AdfDevice *dev = adfDevCreate("dump", adfpath, (uint32_t) tracks,
                                         UNDISK_HEADS, UNDISK_SECTORS);
    if (!dev) {
        fprintf(stderr, "%s: cannot create %s\n", progname, adfpath);
        return -1;
    }
    if (adfCreateFlop(dev, label, fs) != ADF_RC_OK) {
        fprintf(stderr, "%s: cannot format %s\n", progname, adfpath);
        adfDevClose(dev);
        return -1;
    }
    adfDevClose(dev);

    dev = adfDevOpen(adfpath, ADF_ACCESS_MODE_READWRITE);
    if (!dev) {
        fprintf(stderr, "%s: cannot reopen %s\n", progname, adfpath);
        return -1;
    }
    if (adfDevMount(dev) != ADF_RC_OK) {
        fprintf(stderr, "%s: cannot mount %s\n", progname, adfpath);
        adfDevClose(dev);
        return -1;
    }
    struct AdfVolume *vol = adfVolMount(dev, 0, ADF_ACCESS_MODE_READWRITE);
    if (!vol) {
        fprintf(stderr, "%s: cannot mount volume in %s\n", progname, adfpath);
        adfDevUnMount(dev);
        adfDevClose(dev);
        return -1;
    }
    int rc = 0, ignored = 0;
    if (!meta_errors) meta_errors = &ignored;
    if (srcdir) rc = pack_host_dir(vol, srcdir, vol->rootBlock);
    if (rc == 0 && db && srcroot)
        if (meta_apply_db(vol, srcroot, db, meta_errors) != 0)
            rc = -1;
    adfVolUnMount(vol);
    adfDevUnMount(dev);
    adfDevClose(dev);
    return rc;
}

static int finish_output(const char *adf, const char *outpath)
{
    int rc = 0;
    if (is_dms_name(outpath)) {
        char *dms = make_temp_file(outpath, "dms");
        char err[256] = "";
        if (!dms || dms_write_adf_as_dms(adf, dms, err, sizeof err, 3) != 0) {
            fprintf(stderr, "%s: %s\n", progname,
                    dms ? err : "cannot create temporary DMS");
            if (dms) remove(dms);
            rc = 1;
        } else if (rename(dms, outpath) != 0) {
            fprintf(stderr, "%s: cannot rename %s to %s\n", progname, dms, outpath);
            remove(dms);
            rc = 1;
        }
        free(dms);
    } else if (rename(adf, outpath) != 0) {
        fprintf(stderr, "%s: cannot rename %s to %s\n", progname, adf, outpath);
        rc = 1;
    }
    return rc;
}

static int build_output(const char *outpath, int tracks, const char *label,
                        uint8_t fs, const char *srcdir, int force)
{
    if (!force && access(outpath, F_OK) == 0) {
        fprintf(stderr, "%s: '%s' already exists (use --force)\n", progname, outpath);
        return 1;
    }
    char *adf = make_temp_file(outpath, "adf");
    if (!adf) {
        fprintf(stderr, "%s: cannot create temporary file near %s\n", progname, outpath);
        return 1;
    }
    if (build_adf(adf, tracks, label, fs, srcdir) != 0) {
        remove(adf);
        free(adf);
        return 1;
    }
    int rc = finish_output(adf, outpath);
    remove(adf);
    free(adf);
    return rc;
}

/* Formats an already-opened dump device.  Returns 0 on success, 1 on error,
 * 2 when the requested geometry does not match the device (--force recreate). */
static int format_adf_dev(struct AdfDevice *dev, int tracks, const char *label,
                          uint8_t fs, int force)
{
    if (tracks > 0 && (uint32_t) tracks != dev->geometry.cylinders)
        return 2;
    int has_fs = 0;
    if (adfDevMount(dev) == ADF_RC_OK) {
        struct AdfVolume *v = adfVolMount(dev, 0, ADF_ACCESS_MODE_READONLY);
        if (v) {
            has_fs = adfVolIsFsValid(v);
            adfVolUnMount(v);
        }
        adfDevUnMount(dev);
    }
    if (has_fs && !force)
        return 3;
    if (adfCreateFlop(dev, label, fs) != ADF_RC_OK)
        return 1;
    return 0;
}

static int format_adf_image(const char *path, int tracks, const char *label,
                            uint8_t fs, int force)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        int t = tracks > 0 ? tracks : UNDISK_MIN_TRACKS;
        return build_output(path, t, label, fs, NULL, force);
    }
    if (is_dms_name(path)) {
        char *tmp = make_temp_generic("dmsfmt");
        if (!tmp) {
            fprintf(stderr, "%s: cannot create temporary file\n", progname);
            return 1;
        }
        char *adf = dms_to_adf(path, tmp);
        free(tmp);
        if (!adf) {
            fprintf(stderr, "%s: cannot decompact %s\n", progname, path);
            return 1;
        }
        struct AdfDevice *dev = adfDevOpen(adf, ADF_ACCESS_MODE_READWRITE);
        if (!dev) {
            fprintf(stderr, "%s: cannot open decompressed %s\n", progname, adf);
            remove(adf);
            free(adf);
            return 1;
        }
        int rc = format_adf_dev(dev, tracks, label, fs, force);
        adfDevClose(dev);
        if (rc == 2) {
            if (!force) {
                fprintf(stderr, "%s: geometry mismatch (use --force to recreate)\n", progname);
                rc = 1;
            } else {
                remove(adf);
                free(adf);
                return build_output(path, tracks, label, fs, NULL, 1);
            }
        } else if (rc == 3) {
            fprintf(stderr, "%s: image already contains a filesystem (use --force)\n", progname);
            rc = 1;
        } else if (rc == 0) {
            rc = finish_output(adf, path);
        }
        remove(adf);
        free(adf);
        return rc;
    }
    struct AdfDevice *dev = adfDevOpen(path, ADF_ACCESS_MODE_READWRITE);
    if (!dev) {
        fprintf(stderr, "%s: cannot open %s\n", progname, path);
        return 1;
    }
    int rc = format_adf_dev(dev, tracks, label, fs, force);
    adfDevClose(dev);
    if (rc == 2) {
        if (!force) {
            fprintf(stderr, "%s: geometry mismatch (use --force to recreate)\n", progname);
            rc = 1;
        } else {
            return build_output(path, tracks, label, fs, NULL, 1);
        }
    } else if (rc == 3) {
        fprintf(stderr, "%s: image already contains a filesystem (use --force)\n", progname);
        rc = 1;
    } else if (rc == 1) {
        fprintf(stderr, "%s: cannot format %s\n", progname, path);
    }
    return rc;
}

static void imgctx_init(struct imgctx *ctx)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->volnum = 0;
}

static int imgctx_open(struct imgctx *ctx, const char *path, int rw, int volnum)
{
    imgctx_init(ctx);
    ctx->volnum = volnum;
    ctx->path = strdup(path);
    if (!ctx->path) return -1;
    if (sniff_type(path) == IMG_DMS) {
        char *tmp = make_temp_generic("dmsadf");
        if (!tmp) return -1;
        char *adf = dms_to_adf(path, tmp);
        free(tmp);
        if (!adf) return -1;
        ctx->is_dms = 1;
        ctx->adf_path = adf;
    } else {
        ctx->adf_path = strdup(path);
        if (!ctx->adf_path) return -1;
    }
    ctx->dev = adfDevOpen(ctx->adf_path,
                          rw ? ADF_ACCESS_MODE_READWRITE : ADF_ACCESS_MODE_READONLY);
    if (!ctx->dev) {
        fprintf(stderr, "%s: cannot open %s\n", progname, ctx->adf_path);
        return -1;
    }
    if (adfDevMount(ctx->dev) != ADF_RC_OK) {
        fprintf(stderr, "%s: cannot mount %s\n", progname, ctx->adf_path);
        return -1;
    }
    ctx->vol = adfVolMount(ctx->dev, volnum,
                           rw ? ADF_ACCESS_MODE_READWRITE : ADF_ACCESS_MODE_READONLY);
    if (!ctx->vol) {
        fprintf(stderr, "%s: cannot mount volume %d\n", progname, volnum);
        return -1;
    }
    return 0;
}

static int imgctx_close(struct imgctx *ctx)
{
    int rc = 0;
    if (ctx->vol) adfVolUnMount(ctx->vol);
    if (ctx->dev) {
        adfDevUnMount(ctx->dev);
        adfDevClose(ctx->dev);
    }
    if (ctx->is_dms) {
        if (ctx->dirty) {
            char *tmp = make_temp_file(ctx->path, "dms");
            char err[256] = "";
            if (!tmp || dms_write_adf_as_dms(ctx->adf_path, tmp, err,
                                             sizeof err, 3) != 0) {
                fprintf(stderr, "%s: %s\n", progname,
                        tmp ? err : "cannot create temporary DMS");
                if (tmp) remove(tmp);
                rc = 1;
            } else if (rename(tmp, ctx->path) != 0) {
                fprintf(stderr, "%s: cannot replace %s\n", progname, ctx->path);
                remove(tmp);
                rc = 1;
            }
            free(tmp);
        }
        if (ctx->adf_path) remove(ctx->adf_path);
    }
    free(ctx->path);
    free(ctx->adf_path);
    return rc;
}

static int cmd_create(int argc, char **argv)
{
    int tracks = UNDISK_MIN_TRACKS, force = 0;
    const char *label = "Empty", *out = NULL;
    uint8_t fs = ADF_DOSFS_OFS;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--tracks")) {
            if (++i >= argc || parse_tracks(argv[i], &tracks) != 0) {
                fprintf(stderr, "%s: tracks must be 80..84\n", progname);
                return 1;
            }
        } else if (!strcmp(argv[i], "-l") || !strcmp(argv[i], "--label")) {
            if (++i >= argc) return 1;
            label = argv[i];
        } else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fs")) {
            if (++i >= argc || parse_fs(argv[i], &fs) != 0) {
                fprintf(stderr, "%s: fs must be ofs or ffs\n", progname);
                return 1;
            }
        } else if (!strcmp(argv[i], "--force")) {
            force = 1;
        } else if (!out) {
            out = argv[i];
        } else {
            usage();
            return 1;
        }
    }
    if (!out) { usage(); return 1; }
    return build_output(out, tracks, label, fs, NULL, force);
}

static int cmd_format(int argc, char **argv)
{
    int tracks = 0, force = 0;
    const char *label = "Empty", *image = NULL;
    uint8_t fs = ADF_DOSFS_OFS;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--tracks")) {
            if (++i >= argc || parse_tracks(argv[i], &tracks) != 0) {
                fprintf(stderr, "%s: tracks must be 80..84\n", progname);
                return 1;
            }
        } else if (!strcmp(argv[i], "-l") || !strcmp(argv[i], "--label")) {
            if (++i >= argc) return 1;
            label = argv[i];
        } else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fs")) {
            if (++i >= argc || parse_fs(argv[i], &fs) != 0) {
                fprintf(stderr, "%s: fs must be ofs or ffs\n", progname);
                return 1;
            }
        } else if (!strcmp(argv[i], "--force")) {
            force = 1;
        } else if (!image) {
            image = argv[i];
        } else {
            usage();
            return 1;
        }
    }
    if (!image) { usage(); return 1; }
    return format_adf_image(image, tracks, label, fs, force);
}

static int cmd_pack(int argc, char **argv)
{
    int tracks = -1, force = 0, fs_set = 0;
    const char *label = NULL, *out = NULL, *srcdir = NULL;
    uint8_t fs = ADF_DOSFS_OFS;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--tracks")) {
            if (++i >= argc || parse_tracks(argv[i], &tracks) != 0) {
                fprintf(stderr, "%s: tracks must be 80..84\n", progname);
                return 1;
            }
        } else if (!strcmp(argv[i], "-l") || !strcmp(argv[i], "--label")) {
            if (++i >= argc) return 1;
            label = argv[i];
        } else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fs")) {
            if (++i >= argc || parse_fs(argv[i], &fs) != 0) {
                fprintf(stderr, "%s: fs must be ofs or ffs\n", progname);
                return 1;
            }
            fs_set = 1;
        } else if (!strcmp(argv[i], "--force")) {
            force = 1;
        } else if (!out) {
            out = argv[i];
        } else if (!srcdir) {
            srcdir = argv[i];
        } else {
            usage();
            return 1;
        }
    }
    if (!out || !srcdir) { usage(); return 1; }
    struct stat st;
    if (stat(srcdir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "%s: not a directory: %s\n", progname, srcdir);
        return 1;
    }
    struct meta_db db;
    memset(&db, 0, sizeof db);
    db.dos_type = -1;
    struct meta_db *metap = NULL;
    char *meta_path = meta_sidecar_path(srcdir, XDFMETA_SUFFIX);
    if (!meta_path) return 1;
    if (meta_db_load(meta_path, &db) == 0) {
        metap = &db;
        if (tracks < 0) {
            int ct = -1, h, s2;
            if (meta_load_blkdev(srcdir, &ct, &h, &s2) == 0)
                tracks = ct;
        }
        if (!label && db.have_header && db.volume[0]) label = db.volume;
        if (!fs_set && db.dos_type >= 0) fs = (uint8_t) db.dos_type;
    } else {
        fprintf(stderr,
                "%s: warning: no '%s' found: packing file contents only "
                "(no comments/protections/dates/bootcode)\n",
                progname, meta_path);
    }
    free(meta_path);
    if (tracks < 0) tracks = UNDISK_MIN_TRACKS;
    char labelbuf[ADF_MAX_NAME_LEN + 1];
    if (!label) {
        char *copy = strdup(srcdir);
        if (!copy) { meta_db_free(&db); return 1; }
        size_t len = strlen(copy);
        while (len > 1 && copy[len - 1] == '/') copy[--len] = 0;
        label = basename(copy);
        snprintf(labelbuf, sizeof labelbuf, "%.*s", ADF_MAX_NAME_LEN, label);
        label = labelbuf;
        free(copy);
    }
    /* build the volume, then apply the meta db and boot code */
    char *adf = make_temp_file(out, "adf");
    if (!adf) { meta_db_free(&db); return 1; }
    int meta_errors = 0;
    int rc = 1;
    if (build_adf_meta(adf, tracks, label, fs, srcdir, metap, srcdir,
                       &meta_errors) == 0 &&
        finish_output(adf, out) == 0)
        rc = meta_errors ? 1 : 0;
    remove(adf);
    free(adf);
    meta_db_free(&db);
    return rc;
}

static int cmd_mkdir(int argc, char **argv)
{
    int parents = 0;
    const char *image = NULL, *path = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-p") || !strcmp(argv[i], "--parents")) parents = 1;
        else if (!image) image = argv[i];
        else if (!path) path = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !path) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { imgctx_close(&ctx); return 1; }
    int rc = 1;
    if (parents) {
        ADF_SECTNUM d;
        if (resolve_dir(ctx.vol, path, 1, &d) == 0) { ctx.dirty = 1; rc = 0; }
    } else {
        char *dir = NULL, *name = NULL;
        if (split_target(path, &dir, &name) == 0) {
            ADF_SECTNUM parent;
            if (resolve_dir(ctx.vol, dir, 0, &parent) == 0 &&
                ami_name_ok(name) &&
                adfGetEntryBlockNum(ctx.vol, parent, name) == -1 &&
                adfCreateDir(ctx.vol, parent, name) == ADF_RC_OK) {
                ctx.dirty = 1;
                rc = 0;
            }
            free(dir); free(name);
        }
    }
    if (rc != 0) fprintf(stderr, "%s: cannot create directory '%s'\n", progname, path);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}

static int cmd_add(int argc, char **argv)
{
    int parents = 0, add = 0, force = 0;
    const char *image = NULL, *host = NULL, *amipath = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-p") || !strcmp(argv[i], "--parents")) parents = 1;
        else if (!strcmp(argv[i], "--add")) add = 1;
        else if (!strcmp(argv[i], "--force")) force = 1;
        else if (!image) image = argv[i];
        else if (!host) host = argv[i];
        else if (!amipath) amipath = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !host) { usage(); return 1; }
    struct stat st;
    if (stat(host, &st) != 0) {
        fprintf(stderr, "%s: cannot stat %s\n", progname, host);
        return 1;
    }
    char *hcopy = strdup(host);
    if (!hcopy) return 1;
    const char *hbase = basename(hcopy);
    char destbuf[4096];
    if (!amipath) {
        snprintf(destbuf, sizeof destbuf, "%s", hbase);
        amipath = destbuf;
    } else if (amipath[0] && amipath[strlen(amipath) - 1] == '/') {
        snprintf(destbuf, sizeof destbuf, "%s%s", amipath, hbase);
        amipath = destbuf;
    }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { free(hcopy); imgctx_close(&ctx); return 1; }
    int rc = 1;
    char *dir = NULL, *name = NULL;
    if (split_target(amipath, &dir, &name) == 0) {
        ADF_SECTNUM parent;
        if (resolve_dir(ctx.vol, dir, parents, &parent) == 0) {
            if (S_ISDIR(st.st_mode)) {
                ADF_SECTNUM dest = -1;
                struct AdfEntryBlock eb;
                if (add) {
                    dest = adfGetEntryBlock(ctx.vol, parent, name, &eb);
                    if (dest == -1 || eb.secType != ADF_ST_DIR) dest = -1;
                }
                if (dest == -1) {
                    if (!ami_name_ok(name)) {
                        fprintf(stderr, "%s: invalid Amiga name '%s'\n", progname, name);
                    } else {
                        if (adfGetEntryBlockNum(ctx.vol, parent, name) != -1) {
                            if (!force) {
                                fprintf(stderr, "%s: '%s' already exists\n", progname, name);
                                dest = -1;
                            } else {
                                remove_path(ctx.vol, parent, name, 1);
                            }
                        }
                        if (adfGetEntryBlockNum(ctx.vol, parent, name) == -1 &&
                            adfCreateDir(ctx.vol, parent, name) == ADF_RC_OK)
                            dest = adfGetEntryBlockNum(ctx.vol, parent, name);
                    }
                }
                if (dest != -1 && pack_host_dir(ctx.vol, host, dest) == 0) {
                    ctx.dirty = 1;
                    rc = 0;
                }
            } else if (S_ISREG(st.st_mode) && ami_name_ok(name)) {
                if (adfGetEntryBlockNum(ctx.vol, parent, name) != -1) {
                    if (!force) {
                        fprintf(stderr, "%s: '%s' already exists\n", progname, name);
                    } else if (remove_path(ctx.vol, parent, name, 1) != 0) {
                        fprintf(stderr, "%s: cannot replace '%s'\n", progname, name);
                    }
                }
                if (adfGetEntryBlockNum(ctx.vol, parent, name) == -1 &&
                    write_host_file(ctx.vol, parent, name, host) == 0) {
                    ctx.dirty = 1;
                    rc = 0;
                }
            } else {
                fprintf(stderr, "%s: unsupported file type: %s\n", progname, host);
            }
        }
        free(dir); free(name);
    }
    free(hcopy);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}

static int cmd_rm(int argc, char **argv)
{
    int recursive = 0;
    const char *image = NULL, *path = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-r") || !strcmp(argv[i], "--recursive")) recursive = 1;
        else if (!image) image = argv[i];
        else if (!path) path = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !path) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { imgctx_close(&ctx); return 1; }
    int rc = 1;
    char *dir = NULL, *name = NULL;
    if (split_target(path, &dir, &name) == 0) {
        ADF_SECTNUM parent;
        if (resolve_dir(ctx.vol, dir, 0, &parent) == 0 &&
            remove_path(ctx.vol, parent, name, recursive) == 0) {
            ctx.dirty = 1;
            rc = 0;
        }
        free(dir); free(name);
    }
    if (rc != 0) fprintf(stderr, "%s: cannot remove '%s'\n", progname, path);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}

static int cmd_mv(int argc, char **argv)
{
    int force = 0;
    const char *image = NULL, *oldpath = NULL, *newpath = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--force")) force = 1;
        else if (!image) image = argv[i];
        else if (!oldpath) oldpath = argv[i];
        else if (!newpath) newpath = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !oldpath || !newpath) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { imgctx_close(&ctx); return 1; }
    int rc = 1;
    char *odir = NULL, *oname = NULL, *ndir = NULL, *nname = NULL;
    if (split_target(oldpath, &odir, &oname) == 0) {
        ADF_SECTNUM oparent;
        if (resolve_dir(ctx.vol, odir, 0, &oparent) == 0 &&
            adfGetEntryBlockNum(ctx.vol, oparent, oname) != -1) {
            if (newpath[0] && !strchr(newpath, '/')) {
                ndir = strdup(odir);
                nname = strdup(newpath);
            } else if (split_target(newpath, &ndir, &nname) != 0) {
                ndir = nname = NULL;
            }
            if (ndir && nname) {
                ADF_SECTNUM nparent;
                if (resolve_dir(ctx.vol, ndir, 0, &nparent) == 0 &&
                    ami_name_ok(nname)) {
                    if (adfGetEntryBlockNum(ctx.vol, nparent, nname) != -1) {
                        if (!force) fprintf(stderr, "%s: '%s' already exists\n", progname, nname);
                        else remove_path(ctx.vol, nparent, nname, 1);
                    }
                    if (adfGetEntryBlockNum(ctx.vol, nparent, nname) == -1 &&
                        adfRenameEntry(ctx.vol, oparent, oname, nparent, nname) == ADF_RC_OK) {
                        ctx.dirty = 1;
                        rc = 0;
                    }
                }
            }
        }
    }
    free(odir); free(oname); free(ndir); free(nname);
    if (rc != 0) fprintf(stderr, "%s: cannot rename '%s' to '%s'\n",
                        progname, oldpath, newpath);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}


static int cmd_get(int argc, char **argv)
{
    int ignore_protection = 0;
    const char *image = NULL, *amipath = NULL, *outpath = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--ignore-protection")) ignore_protection = 1;
        else if (!image) image = argv[i];
        else if (!amipath) amipath = argv[i];
        else if (!outpath) outpath = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !amipath) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 0, 0) != 0) { imgctx_close(&ctx); return 1; }
    int rc = 1;
    char *dir = NULL, *name = NULL;
    if (split_target(amipath, &dir, &name) == 0) {
        ADF_SECTNUM parent;
        struct AdfEntryBlock eb;
        ADF_SECTNUM sect = -1;
        if (resolve_dir(ctx.vol, dir, 0, &parent) == 0 &&
            (sect = adfGetEntryBlock(ctx.vol, parent, name, &eb)) != -1) {
            char target[4096];
            if (!outpath) {
                snprintf(target, sizeof target, "%s", name);
            } else {
                struct stat st;
                if (stat(outpath, &st) == 0 && S_ISDIR(st.st_mode)) {
                    if (join_path(target, sizeof target, outpath, name) != 0)
                        target[0] = 0;
                } else {
                    snprintf(target, sizeof target, "%s", outpath);
                }
            }
            if (target[0]) {
                if (eb.secType == ADF_ST_DIR) {
                    int files = 0, errors = 0;
                    extract_dir(ctx.vol, sect, target, &files, &errors, ignore_protection);
                    printf("extracted %d files into %s%s\n", files, target,
                           errors ? " (with errors)" : "");
                    if (errors == 0) rc = 0;
                } else if (eb.secType == ADF_ST_FILE) {
                    if (extract_file_from(ctx.vol, parent, name, target, ignore_protection) == 0) {
                        printf("extracted %s\n", target);
                        rc = 0;
                    } else {
                        fprintf(stderr, "%s: cannot extract %s\n", progname, target);
                    }
                }
            }
        }
        free(dir); free(name);
    }
    if (rc != 0) fprintf(stderr, "%s: cannot get '%s'\n", progname, amipath);
    imgctx_close(&ctx);
    return rc;
}

static int cmd_cat(int argc, char **argv)
{
    int ignore_protection = 0;
    const char *image = NULL, *amipath = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--ignore-protection")) ignore_protection = 1;
        else if (!image) image = argv[i];
        else if (!amipath) amipath = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !amipath) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 0, 0) != 0) { imgctx_close(&ctx); return 1; }
    int rc = 1;
    char *dir = NULL, *name = NULL;
    if (split_target(amipath, &dir, &name) == 0) {
        ADF_SECTNUM parent;
        struct AdfEntryBlock eb;
        if (resolve_dir(ctx.vol, dir, 0, &parent) == 0 &&
            adfGetEntryBlock(ctx.vol, parent, name, &eb) != -1 &&
            eb.secType == ADF_ST_FILE) {
            ADF_SECTNUM old = ctx.vol->curDirPtr;
            ctx.vol->curDirPtr = parent;
            struct AdfFile *fh = adfFileOpen(ctx.vol, name, ADF_FILE_MODE_READ |
                (ignore_protection ? ADF_FILE_MODE_IGNORE_PROTECTION : 0));
            ctx.vol->curDirPtr = old;
            if (fh) {
                unsigned char buf[8192];
                size_t r;
                rc = 0;
                while ((r = adfFileRead(fh, sizeof buf, buf)) > 0) {
                    if (fwrite(buf, 1, r, stdout) != r) { rc = 1; break; }
                }
                adfFileClose(fh);
            }
        }
        free(dir); free(name);
    }
    if (rc != 0) fprintf(stderr, "%s: cannot cat '%s'\n", progname, amipath);
    imgctx_close(&ctx);
    return rc;
}

static int cmd_label(int argc, char **argv)
{
    const char *image = NULL, *label = NULL;
    for (int i = 2; i < argc; i++) {
        if (!image) image = argv[i];
        else if (!label) label = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !label) { usage(); return 1; }
    size_t len = strlen(label);
    if (len == 0 || len > ADF_MAX_NAME_LEN) {
        fprintf(stderr, "%s: label must be 1..%d characters\n",
                progname, ADF_MAX_NAME_LEN);
        return 1;
    }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { imgctx_close(&ctx); return 1; }
    struct AdfRootBlock root;
    int rc = 1;
    if (adfReadRootBlock(ctx.vol, ctx.vol->rootBlock, &root) == ADF_RC_OK) {
        memset(root.diskName, 0, sizeof root.diskName);
        memcpy(root.diskName, label, len);
        root.nameLen = (uint8_t) len;
        if (adfWriteRootBlock(ctx.vol, ctx.vol->rootBlock, &root) == ADF_RC_OK) {
            ctx.dirty = 1;
            rc = 0;
        }
    }
    if (rc != 0) fprintf(stderr, "%s: cannot relabel '%s'\n", progname, image);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}


static void protect_to_string(int32_t acc, char out[9])
{
    strcpy(out, "----rwed");
    if (acc & ADF_ACCMASK_H) out[0] = 'h';
    if (acc & ADF_ACCMASK_S) out[1] = 's';
    if (acc & ADF_ACCMASK_P) out[2] = 'p';
    if (acc & ADF_ACCMASK_A) out[3] = 'a';
    if (acc & ADF_ACCMASK_R) out[4] = '-';
    if (acc & ADF_ACCMASK_W) out[5] = '-';
    if (acc & ADF_ACCMASK_E) out[6] = '-';
    if (acc & ADF_ACCMASK_D) out[7] = '-';
    out[8] = 0;
}

static int parse_protect(const char *s, int32_t *mask)
{
    if (!strcasecmp(s, "none")) { *mask = 0; return 0; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        char *end = NULL;
        unsigned long v = strtoul(s, &end, 0);
        if (!s[2] || !end || *end || v > 0xffffffffUL) return -1;
        *mask = (int32_t) v;
        return 0;
    }
    if (strlen(s) == 8) {
        int32_t m = 0;
        for (int i = 0; i < 8; i++) {
            const char c = (char) tolower((unsigned char) s[i]);
            static const char letters[] = "hsparwed";
            if (c != '-' && c != letters[i]) return -1;
            const int bit = 7 - i;
            if (i < 4) {
                if (c != '-') m |= 1 << bit;
            } else {
                if (c == '-') m |= 1 << bit;
            }
        }
        *mask = m;
        return 0;
    }
    int32_t m = 0;
    for (const char *p = s; *p; p++) {
        switch (*p) {
        case 'h': case 'H': m |= ADF_ACCMASK_H; break;
        case 's': case 'S': m |= ADF_ACCMASK_S; break;
        case 'p': case 'P': m |= ADF_ACCMASK_P; break;
        case 'a': case 'A': m |= ADF_ACCMASK_A; break;
        case 'r': case 'R': m |= ADF_ACCMASK_R; break;
        case 'w': case 'W': m |= ADF_ACCMASK_W; break;
        case 'e': case 'E': m |= ADF_ACCMASK_E; break;
        case 'd': case 'D': m |= ADF_ACCMASK_D; break;
        case '-': break;
        default: return -1;
        }
    }
    *mask = m;
    return 0;
}

static int entry_target(struct AdfVolume *vol, const char *path,
                        ADF_SECTNUM *parent, char **name,
                        struct AdfEntryBlock *eb)
{
    char *dir = NULL;
    *name = NULL;
    if (split_target(path, &dir, name) != 0) return -1;
    int rc = -1;
    if (resolve_dir(vol, dir, 0, parent) == 0 &&
        adfGetEntryBlock(vol, *parent, *name, eb) != -1)
        rc = 0;
    free(dir);
    if (rc != 0) { free(*name); *name = NULL; }
    return rc;
}

static int cmd_comment(int argc, char **argv)
{
    const char *image = NULL, *path = NULL, *comment = NULL;
    for (int i = 2; i < argc; i++) {
        if (!image) image = argv[i];
        else if (!path) path = argv[i];
        else if (!comment) comment = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !path || !comment) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { imgctx_close(&ctx); return 1; }
    ADF_SECTNUM parent;
    char *name = NULL;
    struct AdfEntryBlock eb;
    int rc = 1;
    if (entry_target(ctx.vol, path, &parent, &name, &eb) == 0) {
        if (adfSetEntryComment(ctx.vol, parent, name, comment) == ADF_RC_OK) {
            ctx.dirty = 1;
            rc = 0;
        }
    }
    free(name);
    if (rc != 0) fprintf(stderr, "%s: cannot set comment on '%s'\n", progname, path);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}

static int cmd_protect(int argc, char **argv)
{
    const char *image = NULL, *path = NULL, *spec = NULL;
    for (int i = 2; i < argc; i++) {
        if (!image) image = argv[i];
        else if (!path) path = argv[i];
        else if (!spec) spec = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !path || !spec) { usage(); return 1; }
    int32_t acc;
    if (parse_protect(spec, &acc) != 0) {
        fprintf(stderr, "%s: invalid protection '%s' (use hsparwed, 0x.., or none)\n",
                progname, spec);
        return 1;
    }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 1, 0) != 0) { imgctx_close(&ctx); return 1; }
    ADF_SECTNUM parent;
    char *name = NULL;
    struct AdfEntryBlock eb;
    int rc = 1;
    if (entry_target(ctx.vol, path, &parent, &name, &eb) == 0) {
        if (adfSetEntryAccess(ctx.vol, parent, name, acc) == ADF_RC_OK) {
            ctx.dirty = 1;
            rc = 0;
        }
    }
    free(name);
    if (rc != 0) fprintf(stderr, "%s: cannot set protection on '%s'\n", progname, path);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}

static int cmd_bitmap(int argc, char **argv)
{
    int show_free = 1, show_used = 1;
    const char *image = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--free")) { show_used = 0; }
        else if (!strcmp(argv[i], "--used")) { show_free = 0; }
        else if (!image) image = argv[i];
        else { usage(); return 1; }
    }
    if (!image) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 0, 0) != 0) { imgctx_close(&ctx); return 1; }
    long total = (long) (ctx.vol->lastBlock - ctx.vol->firstBlock + 1);
    long freeBlocks = adfCountFreeBlocks(ctx.vol);
    long used = total - freeBlocks;
    if (show_free) printf("free blocks: %ld\n", freeBlocks);
    if (show_used) {
        printf("used blocks: %ld\n", used);
        printf("total blocks: %ld\n", total);
    }
    imgctx_close(&ctx);
    return 0;
}

static void json_escape(const char *s)
{
    for (const unsigned char *p = (const unsigned char *) (s ? s : ""); *p; p++) {
        switch (*p) {
        case '"': printf("\\\""); break;
        case '\\': printf("\\\\"); break;
        case '\b': printf("\\b"); break;
        case '\f': printf("\\f"); break;
        case '\n': printf("\\n"); break;
        case '\r': printf("\\r"); break;
        case '\t': printf("\\t"); break;
        default:
            if (*p < 0x20) printf("\\u%04x", *p);
            else putchar(*p);
        }
    }
}

static void list_json_volume(struct AdfVolume *vol, const char *dirpath, int *first)
{
    struct AdfList *list = adfGetDirEnt(vol, vol->curDirPtr);
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        char pathbuf[2048];
        char acc[9];
        protect_to_string(e->access, acc);
        snprintf(pathbuf, sizeof pathbuf, "%s%s%s",
                 dirpath ? dirpath : "", dirpath ? "/" : "", e->name);
        if (!*first) printf(",\n");
        *first = 0;
        printf("    {\"path\":\"");
        json_escape(pathbuf);
        printf("\",\"type\":\"%s\",\"size\":%u,\"protect\":\"%s\",\"comment\":\"",
               e->type == ADF_ST_DIR ? "dir" : "file", (unsigned) e->size, acc);
        if (e->comment) json_escape(e->comment);
        printf("\"}");
        if (e->type == ADF_ST_DIR && adfChangeDir(vol, e->name) == ADF_RC_OK) {
            list_json_volume(vol, pathbuf, first);
            adfParentDir(vol);
        }
    }
    adfFreeDirList(list);
}

static void list_long_volume(struct AdfVolume *vol, const char *dirpath,
                             int show_comments)
{
    struct AdfList *list = adfGetDirEnt(vol, vol->curDirPtr);
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        char pathbuf[2048];
        char acc[9];
        protect_to_string(e->access, acc);
        snprintf(pathbuf, sizeof pathbuf, "%s%s%s",
                 dirpath ? dirpath : "", dirpath ? "/" : "", e->name);
        if (e->type == ADF_ST_DIR) {
            printf("d %s          %s\n", acc, pathbuf);
            if (adfChangeDir(vol, e->name) == ADF_RC_OK) {
                list_long_volume(vol, pathbuf, show_comments);
                adfParentDir(vol);
            }
        } else if (e->type == ADF_ST_FILE) {
            printf("- %s %8u %s%s%s\n", acc, (unsigned) e->size, pathbuf,
                   (show_comments && e->comment && e->comment[0]) ? "  ; " : "",
                   (show_comments && e->comment && e->comment[0]) ? e->comment : "");
        }
    }
    adfFreeDirList(list);
}

static int cmd_boot(int argc, char **argv)
{
    const char *image = NULL, *sub = NULL, *file = NULL;
    for (int i = 2; i < argc; i++) {
        if (!image) image = argv[i];
        else if (!sub) sub = argv[i];
        else if (!file) file = argv[i];
        else { usage(); return 1; }
    }
    if (!image || !sub) { usage(); return 1; }
    if (strcmp(sub, "extract") && strcmp(sub, "install") && strcmp(sub, "zero")) {
        usage();
        return 1;
    }
    if ((!strcmp(sub, "extract") || !strcmp(sub, "install")) && !file) {
        usage();
        return 1;
    }
    struct imgctx ctx;
    int rw = strcmp(sub, "extract") != 0;
    if (imgctx_open(&ctx, image, rw, 0) != 0) { imgctx_close(&ctx); return 1; }
    int rc = 1;
    if (!strcmp(sub, "extract")) {
        uint8_t boot[1024];
        if (adfVolReadBlock(ctx.vol, 0, boot) == ADF_RC_OK &&
            adfVolReadBlock(ctx.vol, 1, boot + 512) == ADF_RC_OK) {
            FILE *out = fopen(file, "wb");
            if (out) {
                rc = fwrite(boot, 1, sizeof boot, out) == sizeof boot ? 0 : 1;
                if (fclose(out) != 0) rc = 1;
            }
        }
    } else if (!strcmp(sub, "install")) {
        FILE *in = fopen(file, "rb");
        if (in) {
            uint8_t boot[1024];
            if (fread(boot, 1, sizeof boot, in) == sizeof boot &&
                adfVolInstallBootBlock(ctx.vol, boot) == ADF_RC_OK) {
                ctx.dirty = 1;
                rc = 0;
            }
            fclose(in);
        }
    } else {
        struct AdfBootBlock boot;
        if (adfReadBootBlock(ctx.vol, &boot) == ADF_RC_OK) {
            memset(boot.data, 0, sizeof boot.data);
            boot.rootBlock = ctx.vol->rootBlock;
            if (adfWriteBootBlock(ctx.vol, &boot) == ADF_RC_OK) {
                ctx.dirty = 1;
                ctx.vol->bootCode = false;
                rc = 0;
            }
        }
    }
    if (rc != 0) fprintf(stderr, "%s: boot %s failed on '%s'\n", progname, sub, image);
    if (imgctx_close(&ctx) != 0) rc = 1;
    return rc;
}


static int copy_boot_block(struct AdfVolume *src, struct AdfVolume *dst)
{
    struct AdfBootBlock boot;
    if (adfReadBootBlock(src, &boot) != ADF_RC_OK) return -1;
    boot.dosType[3] = (char) dst->fs.type;
    boot.rootBlock = dst->rootBlock;
    if (adfWriteBootBlock(dst, &boot) != ADF_RC_OK) return -1;
    dst->bootCode = boot.data[0] != 0;
    return 0;
}

/* convert an AdfEntry date (compacted y/m/d h:m:s, as returned by
 * adfGetDirEnt) to Amiga days/mins/ticks */
static void entry_date_to_amiga(const struct AdfEntry *e,
                                int32_t *days, int32_t *mins, int32_t *ticks)
{
    struct DateTime dt = { e->year, e->month, e->days,
                           e->hour, e->mins, e->secs };
    adfTime2AmigaTime(dt, days, mins, ticks);
}

static int copy_file_between(struct AdfVolume *src, ADF_SECTNUM srcDir,
                             struct AdfEntry *e, struct AdfVolume *dst,
                             ADF_SECTNUM dstDir)
{
    ADF_SECTNUM oldsrc = src->curDirPtr;
    ADF_SECTNUM olddst = dst->curDirPtr;
    src->curDirPtr = srcDir;
    dst->curDirPtr = dstDir;
    struct AdfFile *sf = adfFileOpen(src, e->name,
        ADF_FILE_MODE_READ | ADF_FILE_MODE_IGNORE_PROTECTION);
    struct AdfFile *df = sf ? adfFileOpen(dst, e->name, ADF_FILE_MODE_WRITE) : NULL;
    src->curDirPtr = oldsrc;
    dst->curDirPtr = olddst;
    if (!sf || !df) {
        if (df) adfFileClose(df);
        if (sf) adfFileClose(sf);
        return -1;
    }
    unsigned char buf[8192];
    size_t r;
    int rc = 0;
    while ((r = adfFileRead(sf, sizeof buf, buf)) > 0) {
        if (adfFileWrite(df, (uint32_t) r, buf) != r) { rc = -1; break; }
    }
    adfFileClose(df);
    adfFileClose(sf);
    if (rc != 0) return rc;
    if (e->comment && e->comment[0])
        adfSetEntryComment(dst, dstDir, e->name, e->comment);
    adfSetEntryAccess(dst, dstDir, e->name, e->access);
    /* AdfEntry rounds seconds (ticks/50): read the exact date from the
     * source entry block to preserve the original ticks */
    struct AdfEntryBlock eb;
    int32_t d = 0, m = 0, t = 0;
    if (adfReadEntryBlock(src, e->sector, &eb) == ADF_RC_OK) {
        d = eb.days; m = eb.mins; t = eb.ticks;
    } else {
        entry_date_to_amiga(e, &d, &m, &t);
    }
    adfSetEntryDate(dst, dstDir, e->name, d, m, t);
    return 0;
}

static int copy_tree(struct AdfVolume *src, ADF_SECTNUM srcDir,
                     struct AdfVolume *dst, ADF_SECTNUM dstDir)
{
    struct AdfList *list = adfGetDirEnt(src, srcDir);
    int rc = 0;
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        if (e->type == ADF_ST_DIR) {
            if (!ami_name_ok(e->name) ||
                adfCreateDir(dst, dstDir, e->name) != ADF_RC_OK) {
                rc = -1;
                break;
            }
            ADF_SECTNUM sub = adfGetEntryBlockNum(dst, dstDir, e->name);
            if (sub == -1) { rc = -1; break; }
            if (e->comment && e->comment[0])
                adfSetEntryComment(dst, dstDir, e->name, e->comment);
            adfSetEntryAccess(dst, dstDir, e->name, e->access);
            /* NOTE: entry dates are set AFTER filling the directory: every
             * create inside a parent updates the parent's last-modified
             * time, so pre-setting the date here would be lost. */
            if (copy_tree(src, e->sector, dst, sub) != 0) { rc = -1; break; }
            int32_t d = 0, m = 0, t = 0;
            struct AdfEntryBlock eb;
            if (adfReadEntryBlock(src, e->sector, &eb) == ADF_RC_OK) {
                d = eb.days; m = eb.mins; t = eb.ticks;
            } else {
                entry_date_to_amiga(e, &d, &m, &t);
            }
            adfSetEntryDate(dst, dstDir, e->name, d, m, t);
        } else if (e->type == ADF_ST_FILE) {
            if (copy_file_between(src, srcDir, e, dst, dstDir) != 0) {
                rc = -1;
                break;
            }
        }
    }
    adfFreeDirList(list);
    return rc;
}

static int copy_root_dates(struct AdfVolume *src, struct AdfVolume *dst)
{
    struct AdfRootBlock sb, db;
    if (adfReadRootBlock(src, src->rootBlock, &sb) != ADF_RC_OK) return -1;
    if (adfReadRootBlock(dst, dst->rootBlock, &db) != ADF_RC_OK) return -1;
    db.cDays   = sb.cDays;
    db.cMins   = sb.cMins;
    db.cTicks  = sb.cTicks;
    db.coDays  = sb.coDays;
    db.coMins  = sb.coMins;
    db.coTicks = sb.coTicks;
    db.days = sb.days;
    db.mins = sb.mins;
    db.ticks = sb.ticks;
    return adfWriteRootBlock(dst, dst->rootBlock, &db) == ADF_RC_OK ? 0 : -1;
}

static int do_repack(const char *inpath, const char *outpath, int tracks,
                     const char *label, uint8_t fs, int fs_set,
                     int force, int allow_same)
{
    if (!allow_same && !strcmp(inpath, outpath)) {
        fprintf(stderr, "%s: source and destination are the same image\n", progname);
        return 1;
    }
    if (!force && access(outpath, F_OK) == 0) {
        fprintf(stderr, "%s: '%s' already exists (use --force)\n", progname, outpath);
        return 1;
    }
    struct imgctx src;
    if (imgctx_open(&src, inpath, 0, 0) != 0) { imgctx_close(&src); return 1; }
    int t = tracks > 0 ? tracks : (int) src.vol->dev->geometry.cylinders;
    if (t < UNDISK_MIN_TRACKS || t > UNDISK_MAX_TRACKS) {
        fprintf(stderr, "%s: target must be a DD floppy with 80..84 tracks\n", progname);
        imgctx_close(&src);
        return 1;
    }
    const char *lab = label ? label :
        (src.vol->volName && src.vol->volName[0] ? src.vol->volName : "Empty");
    uint8_t f = fs_set ? fs : src.vol->fs.type;
    char *adf = make_temp_file(outpath, "adf");
    if (!adf) {
        fprintf(stderr, "%s: cannot create temporary file near %s\n", progname, outpath);
        imgctx_close(&src);
        return 1;
    }
    int rc = 1;
    if (build_adf(adf, t, lab, f, NULL) == 0) {
        struct AdfDevice *dst = adfDevOpen(adf, ADF_ACCESS_MODE_READWRITE);
        if (dst && adfDevMount(dst) == ADF_RC_OK) {
            struct AdfVolume *dvol = adfVolMount(dst, 0, ADF_ACCESS_MODE_READWRITE);
            if (dvol) {
                int copied = copy_boot_block(src.vol, dvol) == 0 &&
                             copy_tree(src.vol, src.vol->rootBlock, dvol,
                                       dvol->rootBlock) == 0;
                /* restore root dates AFTER the copy: creating entries
                   updates the parent's last-modified time */
                if (copied && copy_root_dates(src.vol, dvol) != 0)
                    fprintf(stderr, "%s: warning: cannot restore root dates\n",
                            progname);
                if (copied)
                    rc = 0;
                adfVolUnMount(dvol);
            }
            adfDevUnMount(dst);
        }
        if (dst) adfDevClose(dst);
        if (rc == 0 && finish_output(adf, outpath) != 0) rc = 1;
    }
    remove(adf);
    free(adf);
    imgctx_close(&src);
    if (rc != 0) fprintf(stderr, "%s: cannot repack %s to %s\n", progname, inpath, outpath);
    return rc;
}

static int cmd_repack(int argc, char **argv)
{
    int tracks = 0, force = 0, fs_set = 0;
    const char *label = NULL, *inpath = NULL, *outpath = NULL;
    uint8_t fs = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--tracks")) {
            if (++i >= argc || parse_tracks(argv[i], &tracks) != 0) {
                fprintf(stderr, "%s: tracks must be 80..84\n", progname);
                return 1;
            }
        } else if (!strcmp(argv[i], "-l") || !strcmp(argv[i], "--label")) {
            if (++i >= argc) return 1;
            label = argv[i];
        } else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fs")) {
            if (++i >= argc || parse_fs(argv[i], &fs) != 0) {
                fprintf(stderr, "%s: fs must be ofs or ffs\n", progname);
                return 1;
            }
            fs_set = 1;
        } else if (!strcmp(argv[i], "--force")) {
            force = 1;
        } else if (!inpath) {
            inpath = argv[i];
        } else if (!outpath) {
            outpath = argv[i];
        } else {
            usage();
            return 1;
        }
    }
    if (!inpath || !outpath) { usage(); return 1; }
    return do_repack(inpath, outpath, tracks, label, fs, fs_set, force, 0);
}

static int cmd_defrag(int argc, char **argv)
{
    const char *image = NULL;
    for (int i = 2; i < argc; i++) {
        if (!image) image = argv[i];
        else { usage(); return 1; }
    }
    if (!image) { usage(); return 1; }
    return do_repack(image, image, 0, NULL, 0, 0, 1, 1);
}

struct fsck_stats {
    long files;
    long dirs;
    long errors;
};

static void fsck_dir(struct AdfVolume *vol, ADF_SECTNUM dir,
                     const char *path, struct fsck_stats *st)
{
    struct AdfList *list = adfGetDirEnt(vol, dir);
    for (struct AdfList *l = list; l; l = l->next) {
        struct AdfEntry *e = (struct AdfEntry *) l->content;
        char full[2048];
        snprintf(full, sizeof full, "%s%s%s", path, path[0] ? "/" : "", e->name);
        if (e->type == ADF_ST_DIR) {
            ++st->dirs;
            fsck_dir(vol, e->sector, full, st);
        } else if (e->type == ADF_ST_FILE) {
            ++st->files;
            ADF_SECTNUM old = vol->curDirPtr;
            vol->curDirPtr = dir;
            struct AdfFile *fh = adfFileOpen(vol, e->name,
                ADF_FILE_MODE_READ | ADF_FILE_MODE_IGNORE_PROTECTION);
            vol->curDirPtr = old;
            if (!fh) {
                fprintf(stderr, "fsck: cannot open %s\n", full);
                ++st->errors;
                continue;
            }
            unsigned char buf[8192];
            size_t r;
            uint64_t total = 0;
            while ((r = adfFileRead(fh, sizeof buf, buf)) > 0) total += r;
            adfFileClose(fh);
            if (total != e->size) {
                fprintf(stderr, "fsck: size mismatch for %s (%llu != %u)\n",
                        full, (unsigned long long) total, (unsigned) e->size);
                ++st->errors;
            }
        }
    }
    adfFreeDirList(list);
}

static int cmd_fsck(int argc, char **argv)
{
    const char *image = NULL;
    for (int i = 2; i < argc; i++) {
        if (!image) image = argv[i];
        else { usage(); return 1; }
    }
    if (!image) { usage(); return 1; }
    struct imgctx ctx;
    if (imgctx_open(&ctx, image, 0, 0) != 0) { imgctx_close(&ctx); return 1; }
    struct fsck_stats st = { 0, 0, 0 };
    if (!adfVolIsFsValid(ctx.vol)) {
        fprintf(stderr, "fsck: invalid filesystem on %s\n", image);
        st.errors = 1;
    } else {
        fsck_dir(ctx.vol, ctx.vol->rootBlock, ctx.vol->volName ? ctx.vol->volName : "", &st);
    }
    printf("%s: %ld files, %ld dirs, %ld errors\n", image,
           st.files, st.dirs, st.errors);
    imgctx_close(&ctx);
    return st.errors ? 1 : 0;
}

/* ------------------------------------------------------------------ usage - */
static void usage(void)
{
    printf(
        "undisk - inspect, pack and edit Amiga DD disk images (.adf, .dms)\n\n"
        "usage:\n"
        "  undisk info <image>              show image/volume information\n"
        "  undisk list [-c] <image> [vol#]  list contents (-c: show comments)\n"
        "  undisk x[tract] [--ignore-protection] <image> [outdir] [vol#]\n"
        "                                   extract all files\n"
        "  undisk create <image> [-t 80..84] [-l LABEL] [-f ofs|ffs] [--force]\n"
        "                                   create and format a DD image\n"
        "  undisk format <image> [-t 80..84] [-l LABEL] [-f ofs|ffs] [--force]\n"
        "                                   format an existing DD image\n"
        "  undisk pack <image> <dir> [-t 80..84] [-l LABEL] [-f ofs|ffs] [--force]\n"
        "                                   create an image from a host directory\n"
        "  undisk mkdir [-p] <image> <amiga_dir>\n"
        "  undisk add [-p] [--add] [--force] <image> <host_path> [amiga_path]\n"
        "  undisk rm [-r] <image> <amiga_path>\n"
        "  undisk mv [-f] <image> <old_amiga_path> <new_amiga_path>\n"
        "  undisk get [--ignore-protection] <image> <amiga_path> [host_path]\n"
        "  undisk cat [--ignore-protection] <image> <amiga_path>\n"
        "  undisk label <image> <new_name>   change the volume label\n"
        "  undisk comment <image> <path> <text>\n"
        "  undisk protect <image> <path> <hsparwed|0x..|none>\n"
        "  undisk boot <image> extract|install|zero [file]\n"
        "  undisk bitmap <image> [--free|--used]\n"
        "  undisk fsck <image>             read-only filesystem check\n"
        "  undisk repack <in_image> <out_image> [-t 80..84] [-l LABEL] [-f ofs|ffs]\n"
        "  undisk defrag <image>           rebuild the image compactly\n"
        "  undisk list [-c] [-l|--long] [-j|--json] <image> [vol#]\n"
        "  undisk ipf2adf <file.ipf> [out.adf]  extract AmigaDOS sectors to ADF\n"
        "  undisk dms2adf <file.dms> [out]  decompact DMS to ADF\n"
        "  undisk adf2dms [-r|-q|-m|-d|--heavy1|--heavy2] <file.adf> [out]\n"
        "                                   NOCOMP / SIMPLE / QUICK / MEDIUM / DEEP / HEAVY1/2\n\n"
        "Write commands only accept DD floppies: 2 heads, 11 sectors, 80..84 tracks.\n"
        "DMS images are decompacted to a temporary ADF transparently; edits are\n"
        "recompressed back to DMS.\n");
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

static int cmd_list(const char *image, int volnum, int show_comments,
                    int long_format, int json)
{
    struct AdfDevice *dev = adfDevOpen(image, ADF_ACCESS_MODE_READONLY);
    if (!dev) return 1;
    if (adfDevMount(dev) != ADF_RC_OK) { adfDevClose(dev); return 1; }
    struct AdfVolume *vol = adfVolMount(dev, volnum, ADF_ACCESS_MODE_READONLY);
    if (!vol) { adfDevUnMount(dev); adfDevClose(dev); return 1; }
    if (json) {
        int first = 1;
        printf("{\n  \"volume\": \"");
        json_escape(vol->volName ? vol->volName : "");
        printf("\",\n  \"entries\": [\n");
        list_json_volume(vol, NULL, &first);
        printf("\n  ]\n}\n");
    } else {
        printf("volume  : '%s'\n", vol->volName ? vol->volName : "(none)");
        if (long_format) list_long_volume(vol, vol->volName, show_comments);
        else list_volume(vol, vol->volName, show_comments, NULL);
    }
    adfVolUnMount(vol);
    adfDevUnMount(dev);
    adfDevClose(dev);
    return 0;
}

static int cmd_extract(const char *image, const char *outdir, int volnum,
                       int ignore_protection)
{
    struct AdfDevice *dev = adfDevOpen(image, ADF_ACCESS_MODE_READONLY);
    if (!dev) return 1;
    if (adfDevMount(dev) != ADF_RC_OK) { adfDevClose(dev); return 1; }
    struct AdfVolume *vol = adfVolMount(dev, volnum, ADF_ACCESS_MODE_READONLY);
    if (!vol) { adfDevUnMount(dev); adfDevClose(dev); return 1; }
    if (ensure_dir(outdir) != 0) {
        fprintf(stderr, "%s: cannot create directory %s: %s\n",
                progname, outdir, strerror(errno));
        adfVolUnMount(vol);
        adfDevUnMount(dev);
        adfDevClose(dev);
        return 1;
    }
    char vdir[2048];
    const char *vname = vol->volName && vol->volName[0] ? vol->volName : "volume0";
    if (join_path(vdir, sizeof vdir, outdir, vname) != 0) {
        fprintf(stderr, "%s: output path too long\n", progname);
        adfVolUnMount(vol);
        adfDevUnMount(dev);
        adfDevClose(dev);
        return 1;
    }
    int files = 0, errors = 0;
    extract_dir(vol, vol->rootBlock, vdir, &files, &errors, ignore_protection);
    printf("extracted %d files into %s%s\n", files, vdir,
           errors ? " (with errors)" : "");
    meta_write_sidecars(vol, vdir);
    adfVolUnMount(vol);
    adfDevUnMount(dev);
    adfDevClose(dev);
    return errors ? 1 : 0;
}

/* Decompact DMS images transparently.  For DMS inputs returns a malloc'd
 * temp path; for ADF inputs returns the original path (not owned). */
static char *prepare_image(const char *image, int *is_temp)
{
    *is_temp = 0;
    if (sniff_type(image) == IMG_DMS) {
        char *tmp = make_temp_generic("dmsread");
        if (!tmp) return NULL;
        char *adf = dms_to_adf(image, tmp);
        free(tmp);
        if (!adf) return NULL;
        fprintf(stderr, "%s: DMS decompacted to %s\n", progname, adf);
        *is_temp = 1;
        return adf;
    }
    return (char *) image;
}

int main(int argc, char *argv[])
{
    if (argc < 3) { usage(); return 1; }
    const char *cmd = argv[1];

    adfLibInit();

    int rc = 1;
    if (!strcmp(cmd, "info") && argc >= 3) {
        int is_temp = 0;
        char *img = prepare_image(argv[2], &is_temp);
        if (!img) { adfLibCleanUp(); return 1; }
        rc = cmd_info(img);
        if (is_temp) { remove(img); free(img); }
    } else if (!strcmp(cmd, "list") && argc >= 3) {
        int cmode = 0, vi = 0, longfmt = 0, json = 0;
        const char *imgarg = NULL;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "-c")) cmode = 1;
            else if (!strcmp(argv[i], "-l") || !strcmp(argv[i], "--long")) longfmt = 1;
            else if (!strcmp(argv[i], "-j") || !strcmp(argv[i], "--json")) json = 1;
            else if (!imgarg) imgarg = argv[i];
            else vi = atoi(argv[i]);
        }
        int is_temp = 0;
        char *img = prepare_image(imgarg, &is_temp);
        if (!img) { adfLibCleanUp(); return 1; }
        rc = cmd_list(img, vi, cmode, longfmt, json);
        if (is_temp) { remove(img); free(img); }
    } else if ((!strcmp(cmd, "x") || !strcmp(cmd, "extract") ||
                !strcmp(cmd, "xtract")) && argc >= 3) {
        int ignore_protection = 0, vi = 0;
        const char *image = NULL, *outdir = NULL;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--ignore-protection")) ignore_protection = 1;
            else if (!image) image = argv[i];
            else if (!outdir) outdir = argv[i];
            else vi = atoi(argv[i]);
        }
        if (!image) { usage(); adfLibCleanUp(); return 1; }
        int is_temp = 0;
        char *img = prepare_image(image, &is_temp);
        if (!img) { adfLibCleanUp(); return 1; }
        rc = cmd_extract(img, outdir ? outdir : ".", vi, ignore_protection);
        if (is_temp) { remove(img); free(img); }
    } else if (!strcmp(cmd, "create")) {
        rc = cmd_create(argc, argv);
    } else if (!strcmp(cmd, "format")) {
        rc = cmd_format(argc, argv);
    } else if (!strcmp(cmd, "pack")) {
        rc = cmd_pack(argc, argv);
    } else if (!strcmp(cmd, "mkdir")) {
        rc = cmd_mkdir(argc, argv);
    } else if (!strcmp(cmd, "add") || !strcmp(cmd, "write")) {
        rc = cmd_add(argc, argv);
    } else if (!strcmp(cmd, "rm") || !strcmp(cmd, "delete")) {
        rc = cmd_rm(argc, argv);
    } else if (!strcmp(cmd, "mv") || !strcmp(cmd, "rename")) {
        rc = cmd_mv(argc, argv);
    } else if (!strcmp(cmd, "get") || !strcmp(cmd, "read")) {
        rc = cmd_get(argc, argv);
    } else if (!strcmp(cmd, "cat") || !strcmp(cmd, "type")) {
        rc = cmd_cat(argc, argv);
    } else if (!strcmp(cmd, "label") || !strcmp(cmd, "relabel")) {
        rc = cmd_label(argc, argv);
    } else if (!strcmp(cmd, "comment")) {
        rc = cmd_comment(argc, argv);
    } else if (!strcmp(cmd, "protect")) {
        rc = cmd_protect(argc, argv);
    } else if (!strcmp(cmd, "boot")) {
        rc = cmd_boot(argc, argv);
    } else if (!strcmp(cmd, "bitmap")) {
        rc = cmd_bitmap(argc, argv);
    } else if (!strcmp(cmd, "fsck")) {
        rc = cmd_fsck(argc, argv);
    } else if (!strcmp(cmd, "repack")) {
        rc = cmd_repack(argc, argv);
    } else if (!strcmp(cmd, "defrag")) {
        rc = cmd_defrag(argc, argv);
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
    } else if (!strcmp(cmd, "ipf2adf") && argc >= 2) {
#ifdef HAVE_IPF2ADF
        rc = undisk_ipf2adf(argc, argv);
#else
        fprintf(stderr, "%s: ipf2adf requires libipf (not compiled in)\n", progname);
        rc = 1;
#endif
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
