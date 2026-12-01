#!/usr/bin/env python3
# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later

"""DEEP integration checks; scratch files stay under project .tmp/."""
import argparse
import pathlib
import random
import struct
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("--undisk", default="build/undisk")
parser.add_argument("--xdms", help="optional independent upstream decoder")
args = parser.parse_args()
root = pathlib.Path(__file__).resolve().parents[1]
tool = pathlib.Path(args.undisk).resolve()
scratch = root / ".tmp"
scratch.mkdir(exist_ok=True)
rng = random.Random(12345)
track_size = 11264

with tempfile.TemporaryDirectory(prefix="deep-test-", dir=scratch) as name:
    work = pathlib.Path(name)
    for cylinders in range(80, 85):
        # Mix compressible/incompressible tracks to exercise fallback and
        # reset, escape expansion, overlapping matches and ring wrap.
        patterns = [
            bytes(track_size),
            rng.randbytes(track_size),
            b"\x90" * track_size,
            (b"\x90A\x90B" * (track_size // 4)),
            (bytes(range(256)) * (track_size // 256)),
            (b"abcabcabc0123456789" * track_size)[:track_size],
        ]
        original = b"".join(patterns[i % len(patterns)]
                            for i in range(cylinders))
        source = work / f"input-{cylinders}.adf"
        archive = work / f"deep-{cylinders}.dms"
        restored = work / f"restored-{cylinders}.adf"
        source.write_bytes(original)
        subprocess.run([str(tool), "adf2dms", "-d", str(source), str(archive)],
                       check=True, stdout=subprocess.DEVNULL)
        modes = set()
        data = archive.read_bytes()
        offset = 56
        for cylinder in range(cylinders):
            assert data[offset:offset + 2] == b"TR"
            assert struct.unpack_from(">H", data, offset + 2)[0] == cylinder
            modes.add(data[offset + 13])
            offset += 20 + struct.unpack_from(">H", data, offset + 6)[0]
        assert offset == len(data)
        assert modes == {0, 4}, modes
        subprocess.run([str(tool), "dms2adf", str(archive), str(restored)],
                       check=True, stdout=subprocess.DEVNULL)
        assert restored.read_bytes() == original
        if args.xdms:
            external = work / f"external-{cylinders}"
            external.mkdir()
            subprocess.run([str(pathlib.Path(args.xdms).resolve()),
                            "-d", str(external), "u", str(archive)],
                           check=True, stdout=subprocess.DEVNULL)
            decoded = list(external.glob("*.adf"))
            assert len(decoded) == 1, decoded
            # Upstream xDMS 1.3.2 explicitly discards disk tracks >=80.
            # Check its full supported range; undisk above checks all 84.
            assert decoded[0].read_bytes() == original[:80 * track_size]
        print(f"DEEP: {cylinders} cylinders, mixed modes {sorted(modes)}: OK")
