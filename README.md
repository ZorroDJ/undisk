# Welcome to undisk: your one stop extraction / adf2dms / dms2adf solution

`undisk` - inspect, unpack & convert Amiga disk images, **`.adf` and
`.dms`**, from one command-line tool.

```
undisk info <image>              show image/volume information
undisk list [-c] <image> [vol#]  list contents (-c: show file comments)
undisk x[tract] <image> [outdir] [vol#]
                                 extract everything into <outdir>/<volname>/
undisk dms2adf <file.dms> [out]  decompact DMS to ADF file
undisk adf2dms [-r|-q|-m|-d|--heavy1|--heavy2] <f.adf> [out]
```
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
  both reads and writes it; the writer is our own implementation.

## Notes

* DMS writes go through `DMS_Process_File` with `CMD_UNPACK`; the
  `dms_compat.h` shim maps the handful of `zfile_*` calls onto
  `FILE*`/memory.
* Only one volume of a multi-volume HDF is shown by default; pass the
  volume number (`info` shows how many exist).
