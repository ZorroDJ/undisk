/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* dms_compat.h - minimal stdio shim replacing WinUAE's zfile API for the
 * vendored xDMS code (public domain, Andre Rodrigues de la Rocha).
 * Part of the undisk project. */
#ifndef UNDISK_DMS_COMPAT_H
#define UNDISK_DMS_COMPAT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef struct zfile {
	FILE   *fp;
	unsigned char *mem;      /* in-memory "file" (for extras) */
	size_t   size;
	size_t   pos;
	char     name[64];
} zfile;

static inline unsigned char *xcalloc_shim(size_t n, size_t sz) {
	void *p = calloc(n ? n : 1, sz ? sz : 1);
	return (unsigned char *) p;
}
#define xcalloc(type, len) ((type *) xcalloc_shim((size_t)(len), sizeof(type)))
#define xmalloc(type, len)  ((type *) malloc(sizeof(type) * (size_t)(len)))
#define xfree(p)           free(p)

/* --- zfile API used by xDMS's pfile.cpp, implemented over FILE / memory --- */
static inline zfile *zfile_fopen_empty(const void *unused, const char *name,
                                       size_t size) {
	(void) unused;
	zfile *z = (zfile *) calloc(1, sizeof(zfile));
	if (!z) return NULL;
	z->mem = (unsigned char *) calloc(size + 1, 1);
	if (!z->mem) { free(z); return NULL; }
	z->size = size;
	z->pos = 0;
	snprintf(z->name, sizeof(z->name), "%s", name ? name : "extra");
	return z;
}

static inline size_t zfile_fwrite(const void *p, size_t size, size_t n, zfile *z) {
	if (!z) return 0;
	if (z->fp) return fwrite(p, size, n, z->fp);
	if (!z->mem) return 0;
	size_t total = size * n;
	if (z->pos + total > z->size) total = z->size - z->pos;
	if (total) memcpy(z->mem + z->pos, p, total);
	z->pos += total;
	return total / (size ? size : 1);
}

static inline size_t zfile_fread(void *p, size_t size, size_t n, zfile *z) {
	if (!z) return 0;
	if (z->fp) return fread(p, size, n, z->fp);
	if (!z->mem) return 0;
	/* memory file */
	size_t avail = z->pos <= z->size ? z->size - z->pos : 0;
	size_t want = size * n;
	if (want > avail) want = avail;
	if (want) memcpy(p, z->mem + z->pos, want);
	z->pos += want;
	return want / (size ? size : 1);
}

static inline int zfile_fseek(zfile *z, long off, int whence) {
	if (!z) return -1;
	if (z->fp) return fseek(z->fp, off, whence);
	switch (whence) {
	case SEEK_SET: z->pos = (size_t) off; break;
	case SEEK_CUR: z->pos = (size_t)((long) z->pos + off); break;
	case SEEK_END: z->pos = (size_t)((long) z->size + off); break;
	}
	return 0;
}

static inline long zfile_ftell(zfile *z) {
	if (!z) return -1;
	if (z->fp) return ftell(z->fp);
	return (long) z->pos;
}

static inline size_t zfile_size(zfile *z) {
	if (!z) return 0;
	if (z->fp) {
		long cur = ftell(z->fp);
		fseek(z->fp, 0, SEEK_END);
		long end = ftell(z->fp);
		fseek(z->fp, cur, SEEK_SET);
		return (size_t) end;
	}
	return z->size;
}

static inline void zfile_fclose(zfile *z) {
	if (!z) return;
	if (z->fp) fclose(z->fp);
	free(z->mem);
	free(z);
}

/* open a real file for read ("rb") or write ("wb") */
static inline zfile *zfile_fopen(const char *path, const char *mode) {
	zfile *z = (zfile *) calloc(1, sizeof(zfile));
	if (!z) return NULL;
	z->fp = fopen(path, mode);
	if (!z->fp) { free(z); return NULL; }
	return z;
}

/* TCHAR / au(): WinUAE text helpers -> plain char */
typedef unsigned char uae_u8;
typedef char TCHAR;
#define _T(x) x
static inline char *au(const char *s) { return strdup(s ? s : ""); }
static inline void write_log(const char *fmt, ...) {
	va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}

#endif /* UNDISK_DMS_COMPAT_H */
