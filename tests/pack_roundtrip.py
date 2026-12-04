#!/usr/bin/env python3
# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later
"""Round-trip checks for undisk create/pack/extract and basic editing."""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile


def run(undisk, *args):
    p = subprocess.run([undisk, *args], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True)
    if p.returncode != 0:
        sys.stderr.write(p.stdout + p.stderr)
        raise SystemExit(f"command failed ({p.returncode}): {' '.join(args)}")
    return p


def snapshot(root):
    result = {}
    for dirpath, dirnames, filenames in os.walk(root):
        for name in dirnames:
            rel = os.path.relpath(os.path.join(dirpath, name), root)
            result[rel] = ("dir", None)
        for name in filenames:
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, root)
            with open(path, "rb") as f:
                result[rel] = ("file", hashlib.sha256(f.read()).hexdigest())
    return result


def image_hash(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def expect_denied(undisk, *args):
    p = subprocess.run([undisk, *args], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True)
    assert p.returncode != 0, args
    assert "read access denied" in p.stderr, p.stderr


def make_tree(root):
    os.makedirs(os.path.join(root, "sub"))
    os.makedirs(os.path.join(root, "empty"))
    with open(os.path.join(root, "hello.txt"), "w") as f:
        f.write("hello amiga\n")
    with open(os.path.join(root, "zero"), "wb"):
        pass
    with open(os.path.join(root, "sub", "random.bin"), "wb") as f:
        f.write(bytes(range(256)) * 80)
    with open(os.path.join(root, "sub", "deep.txt"), "w") as f:
        f.write("deep\n")


def check(undisk, work, tracks, ext, mode):
    image = os.path.join(work, f"disk{tracks}.{ext}")
    src = os.path.join(work, f"src{tracks}{ext}")
    out = os.path.join(work, f"out{tracks}{ext}")
    make_tree(src)
    run(undisk, "pack", image, src, "-t", str(tracks), "-l", "TEST", "-f", "ffs")
    listing = run(undisk, "list", image).stdout
    assert "sub/deep.txt" in listing, listing
    run(undisk, "x", image, out)
    assert snapshot(src) == snapshot(os.path.join(out, "TEST"))
    run(undisk, "mkdir", "-p", image, "New/Deep")
    run(undisk, "add", image, os.path.join(src, "hello.txt"), "New/Deep/hello.txt")
    run(undisk, "mv", image, "New/Deep/hello.txt", "New/Deep/renamed.txt")
    run(undisk, "rm", "-r", image, "sub")
    run(undisk, "x", image, out + "2")
    root = os.path.join(out + "2", "TEST")
    assert not os.path.exists(os.path.join(root, "sub"))
    with open(os.path.join(root, "New", "Deep", "renamed.txt")) as f:
        assert f.read() == "hello amiga\n"
    assert run(undisk, "cat", image, "hello.txt").stdout == "hello amiga\n"
    got = os.path.join(work, f"got{tracks}{ext}.txt")
    run(undisk, "get", image, "New/Deep/renamed.txt", got)
    with open(got) as f:
        assert f.read() == "hello amiga\n"
    run(undisk, "label", image, "RENAMED")
    assert "RENAMED" in run(undisk, "info", image).stdout
    run(undisk, "comment", image, "hello.txt", "a comment")
    assert "a comment" in run(undisk, "list", "-c", image).stdout
    run(undisk, "protect", image, "hello.txt", "0x000000f8")
    run(undisk, "protect", image, "New/Deep/renamed.txt", "0x00000008")
    assert "hspa-wed" in run(undisk, "list", "-l", image).stdout
    before = image_hash(image)
    expect_denied(undisk, "cat", image, "hello.txt")
    expect_denied(undisk, "get", image, "hello.txt", got)
    expect_denied(undisk, "x", image, out + "denied")
    assert run(undisk, "cat", "--ignore-protection", image, "hello.txt").stdout == "hello amiga\n"
    run(undisk, "get", image, "hello.txt", got, "--ignore-protection")
    with open(got) as f:
        assert f.read() == "hello amiga\n"
    subtree = os.path.join(work, f"subtree{tracks}{ext}")
    run(undisk, "get", "--ignore-protection", image, "New", subtree)
    with open(os.path.join(subtree, "Deep", "renamed.txt")) as f:
        assert f.read() == "hello amiga\n"
    run(undisk, "xtract", image, out + "bypass", "--ignore-protection")
    with open(os.path.join(out + "bypass", "RENAMED", "hello.txt")) as f:
        assert f.read() == "hello amiga\n"
    assert "0 errors" in run(undisk, "fsck", image).stdout
    assert image_hash(image) == before
    doc = json.loads(run(undisk, "list", "-j", image).stdout)
    assert doc["volume"] == "RENAMED"
    assert any(e["comment"] == "a comment" for e in doc["entries"])
    assert "free blocks" in run(undisk, "bitmap", image).stdout
    boot = os.path.join(work, f"boot{tracks}{ext}.bin")
    run(undisk, "boot", image, "extract", boot)
    with open(boot, "rb") as f:
        data = bytearray(f.read())
    assert len(data) == 1024 and data[:3] == b"DOS"
    data[12:] = b"Z" * (1024 - 12)
    with open(boot, "wb") as f:
        f.write(data)
    run(undisk, "boot", image, "install", boot)
    boot2 = boot + "2"
    run(undisk, "boot", image, "extract", boot2)
    with open(boot2, "rb") as f:
        assert f.read()[12:] == b"Z" * (1024 - 12)
    assert "0 errors" in run(undisk, "fsck", image).stdout
    before = image_hash(image)
    repacked = os.path.join(work, f"repacked{tracks}.{ext}")
    run(undisk, "repack", image, repacked, "-t", str(tracks), "-l", "REPACK", "-f", "ffs")
    assert image_hash(image) == before
    expect_denied(undisk, "cat", repacked, "New/Deep/renamed.txt")
    assert run(undisk, "cat", "--ignore-protection", repacked, "New/Deep/renamed.txt").stdout == "hello amiga\n"
    assert "a comment" in run(undisk, "list", "-c", repacked).stdout
    assert "hspa-wed" in run(undisk, "list", "-l", repacked).stdout
    assert "0 errors" in run(undisk, "fsck", repacked).stdout
    run(undisk, "defrag", repacked)
    expect_denied(undisk, "cat", repacked, "New/Deep/renamed.txt")
    assert run(undisk, "cat", "--ignore-protection", repacked, "New/Deep/renamed.txt").stdout == "hello amiga\n"
    assert "hspa-wed" in run(undisk, "list", "-l", repacked).stdout
    run(undisk, "format", image, "-l", "REFORMAT", "--force")
    assert "REFORMAT" in run(undisk, "info", image).stdout
    assert "0 errors" in run(undisk, "fsck", image).stdout
    mismatch = subprocess.run([undisk, "format", image, "-t", "83"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert mismatch.returncode != 0 and (
        "geometry mismatch" in mismatch.stderr or "already contains a filesystem" in mismatch.stderr
    ), mismatch.stderr
    run(undisk, "format", image, "-t", "83", "-l", "REFORM83", "--force")
    info = run(undisk, "info", image).stdout
    assert "83 trk" in info and "REFORM83" in info, info
    assert "0 errors" in run(undisk, "fsck", image).stdout
    print(f"ok: {tracks} tracks, {ext}, {mode}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--undisk", default="build/undisk")
    args = ap.parse_args()
    undisk = os.path.abspath(args.undisk)
    work = tempfile.mkdtemp(prefix="undisk-pack-", dir=os.environ.get("TMPDIR") or None)
    try:
        for tracks in range(80, 85):
            check(undisk, work, tracks, "adf", "ADF")
            check(undisk, work, tracks, "dms", "DMS")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
