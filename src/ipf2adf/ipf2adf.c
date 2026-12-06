/* ipf2adf.c - undisk subcommand: read an SPS/IPF floppy image and emit
 * a sector-based ADF by extracting every AmigaDOS sector that
 * passes header + data checksums.
 *
 * Raw bit-cells come from libipf (native IPF decoder).
 * MFM / AmigaDOS sector decoding derived from disk-utilities
 * (public domain, (c) 2011 Keir Fraser):
 *   https://github.com/keirf/disk-utilities
 * Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <adflib.h>

#include "ipf.h"
#include "ipf2adf_util.h"

#define IPF2ADF_MAX_TRACKS  168
#define IPF2ADF_HEADS       2
#define IPF2ADF_SECTORS     11
#define IPF2ADF_SECTOR_SIZE 512

/* Header, label, two checksums and data: 540 decoded bytes,
 * represented by 1080 raw MFM bytes (8640 bit-cells). */
#define ADOS_BODY_BYTES (2 * (4 + 16 + 4 + 4 + IPF2ADF_SECTOR_SIZE))
#define ADOS_CELLS_PER_SECTOR (32 + ADOS_BODY_BYTES * 8)

/* Count of cells to skip from sync to first data word: we expect the
 * first 4489 to be a 16-cell prefix normally followed by the second
 * 4489, for a total of 32 cells; after that the "raw" MFM bytes begin
 * on a byte boundary aligned to the A1 sync. */
#define ADOS_SKIP_AFTER_SYNC_CELLS 32

/* Fast probe: check that 32 consecutive cells match the A1 A1 pattern.
 * 0x4489 0x4489 = 0100 0100 1000 1001 0100 0100 1000 1001 (32 cells). */
static int is_a1a1_sync(const uint8_t *cells, size_t ncells, size_t pos)
{
	static const uint8_t want[16] = {
		0,1,0,0, 0,1,0,0, 1,0,0,0, 1,0,0,1
	};
	if (ncells < 32)
		return 0;
	for (int s = 0; s < 2; ++s) {
		for (int k = 0; k < 16; ++k) {
			int c = cells[(pos + s * 16 + k) % ncells];
			if (c != want[k])
				return 0;
		}
	}
	return 1;
}

/* Try to decode ONE AmigaDOS sector whose A1 A1 sync starts at cell <pos>.
 * Keep clock and data bits until the odd/even halves are combined.
 * Reads wrap at the index, since a track is circular.
 * Returns 1 on success (both checksums verify). */
static int try_decode_sector(
	const uint8_t *cells, size_t ncells, size_t sync_pos,
	uint8_t *hdr_out, uint8_t *data_out)
{
	size_t body = sync_pos + ADOS_SKIP_AFTER_SYNC_CELLS;
	if (ncells < ADOS_CELLS_PER_SECTOR)
		return 0;

	uint8_t raw[ADOS_BODY_BYTES];
	for (size_t i = 0; i < sizeof raw; ++i) {
		uint8_t byte = 0;
		for (int k = 0; k < 8; ++k) {
			int c = cells[(body + i * 8 + k) % ncells];
			if (c > 1)
				return 0;
			byte = (uint8_t)((byte << 1) | c);
		}
		raw[i] = byte;
	}

	/* Each field has its own odd/even halves in the raw MFM stream. */
	uint8_t lbl[16], hdr_crc[4], dat_crc[4];
	memset(lbl, 0, sizeof lbl);
	memset(hdr_crc, 0, sizeof hdr_crc);
	memset(dat_crc, 0, sizeof dat_crc);

	mfm_decode_even_odd(raw, hdr_out, 4);
	mfm_decode_even_odd(raw + 8, lbl, 16);
	mfm_decode_even_odd(raw + 40, hdr_crc, 4);
	mfm_decode_even_odd(raw + 48, dat_crc, 4);
	mfm_decode_even_odd(raw + 56, data_out, IPF2ADF_SECTOR_SIZE);

	if (hdr_out[0] != 0xff)
		return 0;
	uint32_t hc = amigados_checksum(hdr_out, 4) ^ amigados_checksum(lbl, 16);
	uint32_t hs = ((uint32_t)hdr_crc[0] << 24) | ((uint32_t)hdr_crc[1] << 16) |
	    ((uint32_t)hdr_crc[2] << 8) | (uint32_t)hdr_crc[3];
	if (hc != hs)
		return 0;
	uint32_t dc = amigados_checksum(data_out, IPF2ADF_SECTOR_SIZE);
	uint32_t ds = ((uint32_t)dat_crc[0] << 24) | ((uint32_t)dat_crc[1] << 16) |
	    ((uint32_t)dat_crc[2] << 8) | (uint32_t)dat_crc[3];
	if (dc != ds)
		return 0;
	return 1;
}

int undisk_ipf2adf(int argc, char **argv)
{
	const char *in = NULL, *out = NULL;
	int verbose = 0, force = 0;
	char autoname[512];

	for (int i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose"))
			verbose = 1;
		else if (!strcmp(argv[i], "--force"))
			force = 1;
		else if (!in) in = argv[i];
		else if (!out) out = argv[i];
		else { fprintf(stderr, "too many args\n"); return 2; }
	}
	if (!in) { fprintf(stderr, "no input IPF\n"); return 2; }
	if (!out) {
		snprintf(autoname, sizeof autoname, "%s", in);
		char *dot = strrchr(autoname, '.');
		if (dot && !strcasecmp(dot, ".ipf")) *dot = 0;
		snprintf(autoname + strlen(autoname),
		    sizeof autoname - strlen(autoname), ".adf");
		out = autoname;
	}
	if (!force && access(out, F_OK) == 0) {
		fprintf(stderr, "'%s' exists (use --force)\n", out);
		return 1;
	}

	if (ipf_init() != 1) { fprintf(stderr, "libipf init failed\n"); return 1; }
	if (ipf_load_image_file(0, in) != 0) {
		fprintf(stderr, "cannot load IPF %s\n", in);
		ipf_exit(); return 1;
	}
	int image_tracks = ipf_image_tracks(0);
	if (image_tracks <= 0 || image_tracks > IPF2ADF_MAX_TRACKS)
		image_tracks = IPF2ADF_MAX_TRACKS;
	int cylinders = (image_tracks + 1) / 2;

	struct AdfDevice *dev = adfDevCreate("dump", out,
	    (uint32_t)cylinders, IPF2ADF_HEADS, IPF2ADF_SECTORS);
	if (!dev) { fprintf(stderr, "cannot create ADF\n"); ipf_exit(); return 1; }

	int tracks_amigados = 0, tracks_not = 0, tracks_total = 0;
	long sectors_recovered = 0;
	int rc = 0;

	for (int trk = 0; trk < image_tracks; ++trk) {
		struct ipf_cells pc;
		memset(&pc, 0, sizeof pc);
		if (ipf_track_cells(0, trk, &pc) != 0) continue;
		int cyl = trk / IPF2ADF_HEADS, head = trk % IPF2ADF_HEADS;
		++tracks_total;
		if (!pc.cells || pc.cell_count < 1000) {
			++tracks_not; free(pc.cells); continue;
		}

		int found_mask = 0;
		static uint8_t sector_data[IPF2ADF_SECTORS][IPF2ADF_SECTOR_SIZE];

		/* Slide a window over the cell stream looking for the A1A1
		 * sync pattern; when found, try decoding the whole sector. */
		for (size_t pos = 0; pos < pc.cell_count; ++pos) {
			if (!is_a1a1_sync(pc.cells, pc.cell_count, pos))
				continue;
			uint8_t hdr[4], sec_data[IPF2ADF_SECTOR_SIZE];
			memset(hdr, 0, sizeof hdr);
			memset(sec_data, 0, sizeof sec_data);
			if (!try_decode_sector(pc.cells, pc.cell_count, pos,
			    hdr, sec_data))
				continue;
			int secnum = hdr[2];
			if (hdr[1] != trk || secnum >= IPF2ADF_SECTORS) continue;
			if (found_mask & (1 << secnum)) continue;
			memcpy(sector_data[secnum], sec_data,
			    IPF2ADF_SECTOR_SIZE);
			found_mask |= 1 << secnum;
			if (verbose)
				printf("cyl %2d head %d: sec %d @ cell %zu\n",
				    cyl, head, secnum, pos);
		}

		int found = 0;
		for (int k = 0; k < IPF2ADF_SECTORS; ++k)
			if (found_mask & (1 << k)) ++found;

		if (verbose)
			printf("cyl %2d head %d: %d sectors\n", cyl, head, found);
		if (found > 0) {
			++tracks_amigados;
			for (int sec = 0; sec < IPF2ADF_SECTORS; ++sec) {
				if (!(found_mask & (1 << sec))) continue;
				long block = (long)cyl * IPF2ADF_HEADS * IPF2ADF_SECTORS +
				    (long)head * IPF2ADF_SECTORS + sec;
				if (adfDevWriteBlock(dev, (uint32_t)block, IPF2ADF_SECTOR_SIZE,
				    sector_data[sec]) == ADF_RC_OK)
					++sectors_recovered;
				else {
					fprintf(stderr, "cannot write ADF block %ld\n", block);
					rc = 1;
				}
			}
		} else {
			++tracks_not;
		}
		free(pc.cells);
	}

	adfDevClose(dev);
	ipf_exit();

	printf("%s -> %s\n", in, out);
	printf("  tracks total          : %d\n", tracks_total);
	printf("  tracks with AmigaDOS  : %d\n", tracks_amigados);
	printf("  tracks without        : %d\n", tracks_not);
	printf("  sectors recovered     : %ld\n", sectors_recovered);
	if (sectors_recovered == 0)
		printf("  (no AmigaDOS found - fully protected?)\n");
	return rc;
}
