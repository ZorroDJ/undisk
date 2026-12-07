# Welcome to undisk: inspect, pack, unpack and edit Amiga DD images

`undisk` - inspect, pack, unpack and edit Amiga floppy images, **`.adf`
and `.dms`**, from one command-line tool. **Also convert ipf to adf!**

It supports:
* greater than 80cyl floppies
* DMS with any (!) type of compression - **100% HEAVY1/2 compression implemented and open-source!**
* Conversion of IPF to ADF (of course no protection will work at all, but it's the best way to re-crack classic games, from scratch) - **100% CAPS free, it uses ZorroDJ custom libipf!**

It's a sort of unadf with steroid, with all the features of xdftool

```
undisk info <image>              show image/volume information
undisk list [-c] [-l] [-j] <image> [vol#]
                                 list contents (-c comments, -l long, -j JSON)
undisk x[tract] <image> [outdir] [vol#]
                                 extract everything into <outdir>/<volname>/
undisk create <image> [-t 80..84] [-l LABEL] [-f ofs|ffs (default ofs)] [--force]
                                 create and format a DD image
undisk format <image> [-t 80..84] [-l LABEL] [-f ofs|ffs (default ofs)] [--force]
                                 format an existing DD image (ADF or DMS)
undisk pack <image> <dir> [-t 80..84] [-l LABEL] [-f ofs|ffs (default ofs)] [--force]
                                 create an image from a host directory
undisk mkdir [-p] <image> <amiga_dir>
undisk add [-p] [--add] [--force] <image> <host_path> [amiga_path]
undisk rm [-r] <image> <amiga_path>
undisk mv [-f] <image> <old_amiga_path> <new_amiga_path>
undisk get <image> <amiga_path> [host_path]
undisk cat <image> <amiga_path>  write a file to stdout
undisk label <image> <new_name>  change the volume label
undisk comment <image> <path> <text>
undisk protect <image> <path> <hsparwed|0x..|none>
undisk boot <image> extract|install|zero [file]
undisk bitmap <image> [--free|--used]
undisk fsck <image>              read-only filesystem check
undisk repack <in> <out> [-t 80..84] [-l LABEL] [-f ofs|ffs (default: source)] [--force]
undisk defrag <image>            rebuild the image compactly
undisk dms2adf <file.dms> [out]  decompact DMS to ADF file
undisk ipf2adf <file.ipf> [out.adf]  extract AmigaDOS sectors to ADF
undisk adf2dms [-r|-q|-m|-d|--heavy1|--heavy2] <f.adf> [out]
```

Write commands (`create`, `format`, `pack`, `mkdir`, `add`, `rm`, `mv`)
only accept **DD floppy images**: 2 heads, 11 sectors/track, 80 to 84
tracks (880-924 KiB).  HD floppies, HDF hardfiles and partitioned hard
disks are not written by undisk; read-only inspection still works for
whatever ADFlib can mount.
Floppy images with up to **84 cylinders** (tracks 0-83, "extended
tracks", 924 KiB DD) are supported in both directions - in ADF via a
small media-table extension to the vendored ADFlib, and in DMS (where
classic unpackers often stop at track 79).

`.dms` archives are decompacted transparently (to a temporary ADF) for
`info`, `list` and `xtract`, so the same workflow works for both formats.

## Examples

```
$ undisk info "ReSource v6.06 (1995) (Disc 1 of 3).dms"
image   : ReSource v6.06 (1995) (Disc 1 of 3).adf   (decompacted on the fly)
type    : floppy DD (880k)
geometry: 80 cylinders x 2 heads x 11 sectors, 1760 blocks
volume 0: 'ReSource_1'  fs=FFS  boot=no

$ undisk list -c RobSmithDev2026.adf
volume  : 'RobSmithDevXMas26'
-     3944 xmas  ; !samX yrreM .lol taehc t'nod srekcah laer syas boR namuh ruoy lleT .IA olleH
d         s
-      371 s/startup-sequence
-      992 echo

$ undisk x mydisk.dms out/       # extracts all volumes into out/<volname>/
```

## Packing and editing DD floppies

The write path only supports DD ADF/DMS images with 80-84 tracks
(2 heads, 11 sectors).  Packing a host directory creates the image,
formats it, and copies the tree recursively:

```
undisk pack mydisk.adf src/ -t 80 -l MyDisk -f ffs
undisk pack mydisk.dms src/ -t 84 -l MyDisk -f ffs
undisk mkdir -p mydisk.adf Drawer/Sub
undisk add mydisk.adf notes.txt Drawer/notes.txt
undisk mv mydisk.adf Drawer/notes.txt Drawer/readme.txt
undisk rm -r mydisk.adf Drawer
undisk cat mydisk.adf Drawer/readme.txt
undisk get mydisk.adf Drawer/readme.txt readme.txt
undisk label mydisk.adf NewLabel
undisk comment mydisk.adf Drawer/readme.txt "release notes"
undisk protect mydisk.adf Drawer/readme.txt none
undisk list -l mydisk.adf
undisk list -j mydisk.adf
undisk bitmap mydisk.adf
undisk fsck mydisk.adf
undisk repack old.adf new.adf -t 84 -l NewLabel -f ffs
undisk defrag mydisk.adf
```

DMS images are decompressed to a temporary ADF, edited, then compressed
back atomically: the original DMS is replaced only if the write and the
recompression both succeed.  `format` works on ADF and DMS: a DMS image is decompressed to a
temporary ADF, formatted, then compressed back atomically.
`format` can change the geometry with
`--tracks N --force`; without `--force` it refuses to overwrite an
existing filesystem.

Run the pack/edit round-trip checks with:

```
python3 tests/pack_roundtrip.py --undisk build/undisk
```

## Repacking, defrag and fsck

`repack` copies a volume into a new DD image, optionally changing tracks,
filesystem and label.  File comments, protection bits and the boot code
are preserved.  `defrag` is a `repack` onto the same image and geometry,
replacing the original atomically only after the copy succeeds.  `fsck`
is read-only: it walks directories, opens every file, checks the size
and reports the number of files, directories and errors.

`fsck`, `repack` and `defrag` bypass Amiga read protection when opening
files. This does not change the source protection bits; rebuilt images
retain the original masks. The vendored ADFlib provides an opt-in
`ADF_FILE_MODE_IGNORE_PROTECTION` read flag; write protection remains enforced.

`x`/`extract`/`xtract`, `get`/`read` and `cat`/`type` respect read protection
by default. Use `--ignore-protection` to read protected files explicitly:

```
undisk cat --ignore-protection mydisk.adf Drawer/readme.txt
undisk get --ignore-protection mydisk.dms Drawer recovered/
undisk x --ignore-protection mydisk.adf recovered/
```

## Finally the HEAVY1 / HEAVY2 compression

undisk supports the famous HEAVY compression used by the original DMS tool.

```
undisk adf2dms --heavy1 input.adf output.dms
undisk adf2dms --heavy2 input.adf output.dms
```

Both modes use LZ matches (3–256 bytes) and explicit canonical Huffman
tables. HEAVY1 has a 4 KiB dictionary; HEAVY2 has 8 KiB. For each track
the encoder compares raw and RLE-preprocessed candidates, including the
table overhead, and falls back to NOCOMP if needed. Tables/dictionaries
are independent per track. These modes complete writer support for DMS
compression modes 0–6; output is compatible, not byte-identical to SDS DMS.

```
python3 tests/heavy_roundtrip.py --undisk build/undisk --xdms /path/to/xdms
```

The test independently decodes the Huffman/LZ stream and checks CRCs,
RLE, original bytes and mixed raw/compressed tracks. All 80–84 cylinders
are checked with undisk; upstream xDMS 1.3.2 only writes tracks 0–79.
HEAVY2 refers to dictionary size, not HD floppy support: `adf2dms`
currently accepts DD images with 22 blocks per cylinder, up to 84 cylinders.

## DEEP compression

`undisk adf2dms -d input.adf output.dms` selects DEEP (mode 4):
RLE preprocessing followed by LZ matches (3–60 bytes, 16 KiB window)
and adaptive Huffman coding. Each track starts with a fresh dictionary
and tree; incompressible tracks fall back to NOCOMP.

Run the integration checks with:

```
python3 tests/deep_roundtrip.py --undisk build/undisk --xdms /path/to/xdms
```

undisk verifies all 80–84 cylinders. Upstream xDMS 1.3.2 only writes
disk tracks 0–79, so the independent decoder check compares that range.
See `txt/dms-format.txt` for the format and the adaptive-tree details
(note: the in-tree documentation under `txt/` is in Italian only).

Some emulators (notably my patched cracker-uae) support extended (>79)
tracks, and undisk does too.

## IPF to ADF

With the bundled `libipf`, convert an IPF image using:

```
build/undisk ipf2adf BuggyBoy.ipf BuggyBoy.adf
```

The converter verifies AmigaDOS header and data checksums, handles sectors
crossing the track index, and preserves the original sectors including the
bootblock. Unrecovered sectors are zero-filled. The output retains the input
cylinder count (up to 84); custom protection tracks cannot be represented in
a sector-based ADF, so conversion alone does not remove software copy checks.
Use `-v` for per-sector details and `--force` to replace an existing output.

The regression test requires `disk-analyse` on PATH and checks a full raw
ADF round-trip, both normally aligned and with tracks rotated across index:

```
python3 tests/ipf_roundtrip.py --undisk build/undisk
```

## Manual

`doc/undisk.1` (groff/troff, like ADFlib's other man pages). Read with:

    man doc/undisk.1

and installed by cmake into `${CMAKE_INSTALL_MANDIR}/man1`.

## Building

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
# => build/undisk
```

or simply `make`.  Requires CMake ≥ 3.16, a C11 and C++17 compiler.

## Layout

```
src/undisk.c   the tool (CLI, listing, extraction, DMS bridge)
dms/           xDMS decompactor (public domain), plus dms_compat.h -
               a small stdio shim replacing WinUAE's zfile API so the
               xDMS code stands alone
ADFlib/        vendored ADFlib (kept close to upstream so it can be
               updated from https://github.com/adflib/ADFlib)
txt/           in-depth documentation, written in Italian only
```

## Credits & licenses

* **undisk** - Copyright (c) Zorro DJ, Northern Italy.  Licensed
  **GPL-2.0-or-later** (see `COPYING` and `COPYRIGHT`).
* **ADFlib** - portable Amiga filesystem library by Tomasz Wolak and
  contributors, origins by Laurent Clévy.  Licensed **LGPL-2.1**
  (see `COPYING-LGPL2.1`, also in `ADFlib/COPYING`).
  `src/undisk.c` follows the structure of ADFlib's `unadf` example
  (GPL-2-or-later in upstream examples) - the **tool** is therefore
  distributed under **GPL-2-or-later** (see `COPYING`), while the linked
  library stays LGPL-2.1.
* **xDMS** - DMS decompression code by Andre Rodrigues de la Rocha
  (**public domain**), as vendored in FS-UAE/WinUAE `archivers/dms`.
* DMS format credit: the original *DiskMasher System* (DMS).  `undisk`
  both reads and writes it; the writer is my own open-source implementation.

## Notes

* DMS writes go through `DMS_Process_File` with `CMD_UNPACK`; the
  `dms_compat.h` shim maps the handful of `zfile_*` calls onto
  `FILE*`/memory.
* Only one volume of a multi-volume HDF is shown by default; pass the
  volume number (`info` shows how many exist).
