#!/usr/bin/env python3
# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later

"""HEAVY1/2: independent bitstream decoder, CRCs and optional xDMS check."""
import argparse
import pathlib
import random
import struct
import subprocess
import tempfile


def crc16(data):
    value = 0
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0xA001 if value & 1 else 0)
    return value


class Bits:
    def __init__(self, data):
        self.data, self.position = data, 0

    def read(self, count):
        value = 0
        for _ in range(count):
            assert self.position < len(self.data) * 8, "truncated bitstream"
            value = (value << 1) | (
                (self.data[self.position // 8] >> (7 - self.position % 8)) & 1)
            self.position += 1
        return value


def read_tree(bits, count_bits, length_bits):
    count = bits.read(count_bits)
    if count == 0:
        symbol = bits.read(count_bits)
        return lambda: symbol
    lengths = [bits.read(length_bits) for _ in range(count)]
    # Independent canonical construction; complete trees must satisfy Kraft.
    maximum = max(lengths)
    assert sum(1 << (maximum - length) for length in lengths if length) == 1 << maximum
    symbols = sorted((length, symbol) for symbol, length in enumerate(lengths) if length)
    codes = {}
    code = previous_length = 0
    for length, symbol in symbols:
        code <<= length - previous_length
        codes[length, code] = symbol
        code += 1
        previous_length = length

    def decode():
        value = 0
        for length in range(1, maximum + 1):
            value = (value << 1) | bits.read(1)
            if (length, value) in codes:
                return codes[length, value]
        raise AssertionError("invalid Huffman symbol")
    return decode


def decode_heavy(payload, mode, flags, intermediate_length):
    assert flags & 2 and not flags & 1
    bits = Bits(payload)
    character = read_tree(bits, 9, 5)
    position = read_tree(bits, 5, 4)
    window = 4096 if mode == 5 else 8192
    repeat = 13 if mode == 5 else 14
    output = bytearray()
    distance_value = 0
    have_distance = False
    while len(output) < intermediate_length:
        symbol = character()
        if symbol < 256:
            output.append(symbol)
            continue
        length = symbol - 253
        bucket = position()
        assert have_distance or bucket != repeat, "repeat before explicit distance"
        if bucket != repeat:
            distance_value = (1 << (bucket - 1)) | bits.read(bucket - 1) if bucket else 0
            have_distance = True
        distance = distance_value + 1
        assert 1 <= distance <= window
        assert distance <= len(output)  # our encoder only references emitted bytes
        for _ in range(length):
            output.append(output[-distance])
    assert len(output) == intermediate_length
    return output


def decode_rle(data):
    result, position = bytearray(), 0
    while position < len(data):
        byte = data[position]; position += 1
        if byte != 0x90:
            result.append(byte)
            continue
        count = data[position]; position += 1
        if not count:
            result.append(0x90)
            continue
        byte = data[position]; position += 1
        if count == 255:
            count = int.from_bytes(data[position:position + 2], "big"); position += 2
        result.extend(bytes([byte]) * count)
    return result


def inspect(archive, expected, requested_mode):
    data = archive.read_bytes()
    assert data[:4] == b"DMS!"
    assert crc16(data[4:54]) == int.from_bytes(data[54:56], "big")
    offset, stored_total, cylinder = 56, 0, 0
    modes, flags_seen = set(), set()
    while offset < len(data):
        header = data[offset:offset + 20]
        assert header[:2] == b"TR"
        assert crc16(header[:18]) == int.from_bytes(header[18:20], "big")
        number = int.from_bytes(header[2:4], "big")
        packed_length, intermediate_length, final_length = struct.unpack_from(">HHH", header, 6)
        flags, mode = header[12:14]
        payload = data[offset + 20:offset + 20 + packed_length]
        assert len(payload) == packed_length
        assert crc16(payload) == int.from_bytes(header[16:18], "big")
        modes.add(mode)
        if mode == 0:
            restored = payload
        else:
            assert mode == requested_mode
            flags_seen.add(flags)
            restored = decode_heavy(payload, mode, flags, intermediate_length)
            if flags & 4:
                restored = decode_rle(restored)
        assert len(restored) == final_length == 11264
        assert (sum(restored) & 65535) == int.from_bytes(header[14:16], "big")
        assert number == cylinder
        assert restored == expected[number * 11264:(number + 1) * 11264]
        offset += 20 + packed_length
        stored_total += packed_length
        cylinder += 1
    assert stored_total == int.from_bytes(data[20:24], "big")
    assert modes == {0, requested_mode}, modes
    assert flags_seen == {2, 6}, flags_seen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--undisk", default="build/undisk")
    parser.add_argument("--xdms")
    args = parser.parse_args()
    tool = str(pathlib.Path(args.undisk).resolve())
    root = pathlib.Path(__file__).resolve().parents[1]
    scratch = root / ".tmp"
    scratch.mkdir(exist_ok=True)
    rng = random.Random(20261201)
    random_track = rng.randbytes(11264)
    distant = rng.randbytes(6000)
    patterns = [bytes(11264), random_track, bytes([0x90]) * 11264,
                (bytes(range(256)) * 44), (b"\x90A\x90B" * 2816),
                (distant + distant)[:11264], (b"abcdefg" * 1610)[:11264]]
    with tempfile.TemporaryDirectory(prefix="heavy-test-", dir=scratch) as name:
        work = pathlib.Path(name)
        for cylinders in range(80, 85):
            expected = b"".join(patterns[i % len(patterns)] for i in range(cylinders))
            assert len(expected) == cylinders * 11264
            source = work / f"input-{cylinders}.adf"
            source.write_bytes(expected)
            for mode in (5, 6):
                label = "heavy1" if mode == 5 else "heavy2"
                archive = work / f"{label}-{cylinders}.dms"
                restored = work / f"restored-{label}-{cylinders}.adf"
                subprocess.run([tool, "adf2dms", "--" + label, str(source), str(archive)],
                               check=True, stdout=subprocess.DEVNULL)
                inspect(archive, expected, mode)
                subprocess.run([tool, "dms2adf", str(archive), str(restored)],
                               check=True, stdout=subprocess.DEVNULL)
                assert restored.read_bytes() == expected
                if args.xdms:
                    external = work / f"external-{label}-{cylinders}"
                    external.mkdir()
                    subprocess.run([str(pathlib.Path(args.xdms).resolve()),
                                    "-d", str(external), "u", str(archive)],
                                   check=True, stdout=subprocess.DEVNULL)
                    decoded = list(external.glob("*.adf"))
                    assert len(decoded) == 1
                    assert decoded[0].read_bytes() == expected[:80 * 11264]
                print(f"{label}: {cylinders} cylinders, CRCs, Huffman, raw/RLE/fallback: OK")


if __name__ == "__main__":
    main()
