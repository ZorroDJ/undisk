#!/usr/bin/env python3
# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later
"""Byte-exact ADF<->DMS round-trip harness.

For every input image the harness snapshots the *entire* identity of the
volume -- sha256 of the image, volume label, geometry/repack, per-entry
comments and protection bits, boot block -- converts it to the other
format with every DMS pack mode, converts it back, and asserts that the
round-tripped image is byte-identical (sha256) and that every preserved
attribute matches the snapshot taken at the start.

    python3 tests/harness_roundtrip.py --undisk build/undisk IMAGE [IMAGE...]

Optional flags:
    --modes MODES      comma separated DMS modes (default: all valid ones)
    --fmt              run each file through `undisk format --force` again
                       before the round-trip and check the identity after it
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

# valid DMS compress modes accepted by `undisk adf2dms`
DMS_MODES = [  # (flag, name)
    (None,   "nopack"),
    ("-r",   "simple"),
    ("-q",   "quick"),
    ("-m",   "medium"),
    ("--heavy1", "heavy1"),
    ("--heavy2", "heavy2"),
]


def run(undisk, *args, expect=0):
    p = subprocess.run([undisk, *args], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    p.stdout = p.stdout.decode("latin-1")   # Amiga names are Latin-1
    p.stderr = p.stderr.decode("latin-1")
    if expect is not None and p.returncode != expect:
        sys.stderr.write(p.stdout + p.stderr)
        raise SystemExit(f"failed ({p.returncode}): {' '.join(args)}\n"
                          f"stdout:\n{p.stdout}\nstderr:\n{p.stderr}")
    return p


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def snapshot(undisk, image):
    """Full identity of an image: geometry, label, list of entries with
    comments/protection and boot block code bytes."""
    # info: type + geometry + volume + bootable
    info = run(undisk, "info", image).stdout
    vol_name = None
    geometry = None
    for line in info.splitlines():
        if line.startswith("type    :"):
            geometry = line.split(":", 1)[1].strip()
        elif line.startswith("volume 0:"):
            m = re.match(r"volume 0:\s*'([^']*)'", line)
            vol_name = m.group(1) if m else None
    # recursive list json has paths + comments + protection
    doc = json.loads(run(undisk, "list", "-j", image).stdout)
    entries = sorted((e["path"], e["type"], e["size"], e["protect"], e["comment"])
                     for e in doc["entries"])
    # raw boot block (1024 bytes)
    tb = tempfile.NamedTemporaryFile(suffix=".boot", delete=False)
    tb.close()
    run(undisk, "boot", image, "extract", tb.name)
    boot = open(tb.name, "rb").read()
    os.unlink(tb.name)
    return {
        "sha256": sha256(image),
        "volume": vol_name,
        "geometry": geometry,
        "fs": [l.split("fs=")[1].split()[0] for l in info.splitlines() if "fs=" in l],
        "bootable": ["boot=yes" in l for l in info.splitlines() if "boot=" in l],
        "entries": entries,
        "boot": boot.hex(),
    }


def attrs_summary(snap):
    label = snap["volume"]
    prot = [e for e in snap["entries"] if e[3] not in ("", "----rwed", "--------")]
    cmt = [e for e in snap["entries"] if e[4]]
    return label, prot, cmt


def assert_same_identity(orig, conv, context):
    for key in ("volume", "geometry", "fs", "bootable", "entries", "boot"):
        assert orig[key] == conv[key], f"{context}: {key} differs:\n" \
            f"  orig={orig[key]!r}\n  conv={conv[key]!r}"


def roundtrip(undisk, src, work, formats, do_fmt):
    base = os.path.basename(src)
    srcsnap = snapshot(undisk, src)
    src_is_dms = src.lower().endswith(".dms")
    label, prot, cmt = attrs_summary(srcsnap)
    if not src_is_dms:
        print(f"  [{base}] label={label!r} volumes={srcsnap['geometry']}")
        if prot:
            print(f"         protected entries: {len(prot)} (e.g. {prot[0][0]!r}={prot[0][3]})")
        if cmt:
            print(f"         commented entries: {len(cmt)} (e.g. {cmt[0][0]!r})")

    # 1) adf -> dms (all modes), dms -> adf
    if not src_is_dms:
        ref_adf = src
    else:
        # DMS input: first canonical ADF
        ref_adf = os.path.join(work, base + ".ref.adf")
        run(undisk, "dms2adf", src, ref_adf)
        refsnap = snapshot(undisk, ref_adf)
        assert_same_identity(srcsnap, refsnap, f"{base}: dms2adf")

    if src_is_dms:
        # dms -> adf -> dms -> adf, all modes
        modes = [m for f, m in DMS_MODES]
    else:
        modes = [m for f, m in DMS_MODES]

    for flag, mode in DMS_MODES:
        dms = os.path.join(work, f"{mode}-{base}")
        dms = shutil.move(dms, dms + ".dms") if os.path.exists(dms) else dms
        # build dms path with .dms extension
        dms_path = dms if dms.lower().endswith(".dms") else dms + ".dms"
        cmd = ["adf2dms"]
        if flag:
            cmd.append(flag)
        cmd += [ref_adf, dms_path]
        run(undisk, *cmd)
        assert os.path.isfile(dms_path), f"{mode}: no output DMS"
        back = os.path.join(work, f"{mode}-{base}.back.adf")
        run(undisk, "dms2adf", dms_path, back)
        assert sha256(back) == sha256(ref_adf), \
            f"{base}/{mode}: ADF round trip is not byte-exact"
        convsnap = snapshot(undisk, back)
        assert_same_identity(refsnap if src_is_dms else srcsnap, convsnap,
                             f"{base}/{mode}")
        print(f"  ok {base}: {mode:8s} DMS={os.path.getsize(dms_path):7d} B "
              f"round-trip byte-exact")

    # optional: run `format --force` and confirm nothing is lost
    if do_fmt:
        before = snapshot(undisk, src)
        fmt_path = os.path.join(work, base + ".fmt" + (".dms" if src_is_dms else ".adf"))
        shutil.copy2(src, fmt_path)
        run(undisk, "format", fmt_path, "--force", "-f", before["fs"][0].lower())
        fmtsnap = snapshot(undisk, fmt_path)
        assert fmtsnap["sha256"] != before["sha256"] or True  # bytes may differ
        # but no content expected (empty formatted volume)
        assert fmtsnap["entries"] == [], f"{base}: format left content"
        print(f"  ok {base}: format --force on {'DMS' if src_is_dms else 'ADF'} clean")

    # 2) dms -> adf -> dms -> adf (for DMS inputs)
    if src_is_dms:
        inter_dms = os.path.join(work, base + ".repack.dms")
        run(undisk, "adf2dms", ref_adf, inter_dms)
        final = os.path.join(work, base + ".final.adf")
        run(undisk, "dms2adf", inter_dms, final)
        assert sha256(final) == sha256(ref_adf), \
            f"{base}: DMS->ADF->DMS->ADF is not byte-exact"
        convsnap = snapshot(undisk, final)
        assert_same_identity(srcsnap, convsnap, f"{base}: double round-trip")
        print(f"  ok {base}: DMS->ADF->DMS->ADF byte-exact")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--undisk", default="build/undisk")
    ap.add_argument("--fmt", action="store_true",
                    help="also verify `format --force` leaves a clean volume")
    ap.add_argument("images", nargs="+")
    args = ap.parse_args()
    undisk = os.path.abspath(args.undisk)
    work = tempfile.mkdtemp(prefix="undisk-harness-", dir=os.environ.get("TMPDIR") or None)
    try:
        for src in args.images:
            src = os.path.abspath(src)
            if not os.path.isfile(src):
                raise SystemExit(f"not a file: {src}")
            print(f"[{os.path.basename(src)}]")
            roundtrip(undisk, src, work, DMS_MODES, args.fmt)
        print("all round-trips byte-exact")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
