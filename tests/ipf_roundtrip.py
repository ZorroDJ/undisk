#!/usr/bin/env python3
# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check AmigaDOS decoding against IPFs encoded independently by disk-analyse.

Run: python3 tests/ipf_roundtrip.py --undisk ./build/undisk
Requires disk-analyse on PATH. Temporary files stay in the project's .tmp/.
"""

import argparse
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import zlib


def rotate_tracks(image):
    """Move sector bodies and syncs across the index, at non-byte phases."""
    image = bytearray(image)
    pos = 0
    tracks = 0
    while pos < len(image):
        kind = image[pos:pos + 4]
        size = struct.unpack_from(">I", image, pos + 4)[0]
        assert size >= 12 and pos + size <= len(image)
        if kind == b"IMGE":
            track_type = struct.unpack_from(">I", image, pos + 20)[0]
            if track_type == 1:  # Unformatted/noise track, no sector data.
                pos += size
                continue
            trackbits = struct.unpack_from(">I", image, pos + 48)[0]
            if trackbits == 0:
                data_bits, gap_bits = struct.unpack_from(">II", image, pos + 40)
                trackbits = data_bits + gap_bits
            assert trackbits, f"IMGE has no track length: {image[pos:pos + size].hex()}"
            # Vary the phase and the amount of the first sector before index.
            startbit = (trackbits - 17 - tracks * 53) % trackbits
            struct.pack_into(">I", image, pos + 32, startbit // 8)
            struct.pack_into(">I", image, pos + 36, startbit)
            struct.pack_into(">I", image, pos + 8, 0)
            crc = zlib.crc32(image[pos:pos + size])
            struct.pack_into(">I", image, pos + 8, crc)
            tracks += 1
        extra = struct.unpack_from(">I", image, pos + 12)[0] if kind == b"DATA" else 0
        pos += size + extra
    assert pos == len(image) and tracks == 160
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--undisk", default="./build/undisk")
    parser.add_argument("--disk-analyse", default="disk-analyse")
    args = parser.parse_args()
    undisk = str(Path(args.undisk).resolve())
    root = Path(__file__).resolve().parents[1]
    temp = root / ".tmp"
    temp.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ipf-roundtrip-", dir=temp) as work:
        work = Path(work)
        # A raw sector dump need not contain a filesystem. Non-zero bootblocks
        # and random data catch skipped blocks, reformatting and bit-order bugs.
        rng = random.Random(20261206)
        expected = bytes(rng.getrandbits(8) for _ in range(80 * 2 * 11 * 512))
        source = work / "source.adf"
        source.write_bytes(expected)
        ipf = work / "source.ipf"
        subprocess.run([args.disk_analyse, "-q", str(source), str(ipf)], check=True)
        rotated = work / "rotated.ipf"
        rotated.write_bytes(rotate_tracks(ipf.read_bytes()))
        for image in (ipf, rotated):
            output = image.with_suffix(".decoded.adf")
            result = subprocess.run([undisk, "ipf2adf", str(image), str(output)],
                                    check=True, capture_output=True, text=True)
            assert "sectors recovered     : 1760" in result.stdout, result.stdout
            actual = output.read_bytes()
            assert actual[:len(expected)] == expected, f"sector mismatch: {image.name}"
            assert not any(actual[len(expected):]), "unformatted tracks must be zero"
            print(f"PASS: {image.name}: all 1760 sectors, including bootblocks")


if __name__ == "__main__":
    main()
