#!/usr/bin/env python3
"""Verify the durable local companion visual H3P asset (outside Git objects).

Default location: ../hercules-recompiled-ps5-assets/SCES-00891.h3p
(pinned size/SHA-256, full payload CRC, visual-only entry types, and upstream
release marker hashes against the copied official SHA256SUMS.txt).

This never downloads anything.  It only reads the authorized local asset.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Default: sibling folder next to the Git project; override with HERC_COMPANION_DIR
# when the project is cloned elsewhere (e.g. a temporary clone smoke test).
DEFAULT_DIR = Path(os.environ.get("HERC_COMPANION_DIR", str(ROOT.parent / "hercules-recompiled-ps5-assets")))
PINNED_SHA = "cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a"
PINNED_SIZE = 2272900269
UPSTREAM_CARTOON_TAR = "afb05bcd328fb7017bd06ab0e90ddd07aab31fd2186a8679f363e4c86068154f"
UPSTREAM_CORE = "f8eb93fcbd28cde03fd50e9756468519fa25c89ab4307cd981a0f6397b9bd9bc"
UPSTREAM_LEVELS = "400dfd7c070a11aa98c45e039a851534df6943b9c10b641af732585812903df5"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(8 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_h3():
    tool = ROOT / "herc-src/decomp/tools/hd_pack_archive.py"
    spec = importlib.util.spec_from_file_location("hd_pack_archive", tool)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", type=Path, default=DEFAULT_DIR, help="companion asset folder")
    ap.add_argument("--quick", action="store_true", help="skip full payload CRC verification")
    a = ap.parse_args()
    d = a.dir.resolve()
    asset = d / "SCES-00891.h3p"
    errors: list[str] = []

    if not asset.is_file():
        print(f"FAIL missing companion asset: {asset}", file=sys.stderr)
        return 1
    size = asset.stat().st_size
    if size != PINNED_SIZE:
        errors.append(f"size {size} != pinned {PINNED_SIZE}")
    digest = sha256_file(asset)
    if digest != PINNED_SHA:
        errors.append(f"sha256 {digest} != pinned {PINNED_SHA}")
    sha_file = d / "SCES-00891.h3p.sha256"
    if not sha_file.is_file() or sha_file.read_text().split()[:1] != [PINNED_SHA]:
        errors.append("SCES-00891.h3p.sha256 missing or not matching pin")
    if not errors:
        print(f"OK companion H3P SHA-256/size: {digest} {size}")

    h3 = load_h3()
    try:
        parsed = h3.Parsed(asset, payloads=not a.quick)
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL H3P verify: {exc}", file=sys.stderr)
        return 1
    entries = [rel for rel, _, _, _ in parsed.entries]
    if len(entries) != 306270:
        errors.append(f"entry count {len(entries)} != 306270")
    bad_ext = sorted({Path(r).suffix.lower() for r in entries} - {".png", ".json", ".yaml"})
    if bad_ext:
        errors.append(f"non-visual entry types present: {bad_ext}")
    for forbidden in ("disc/", "saves/", "audio/", "music/", "movies/", "xatracks/"):
        if any(r.startswith(forbidden) for r in entries):
            errors.append(f"forbidden prefix present: {forbidden}")
    if not any(r.startswith("replacements/") for r in entries):
        errors.append("no replacements/ entries")
    has_redraw = any(r.startswith("variants/hero-redraw/") for r in entries)
    if not has_redraw:
        errors.append("CARTOON variants/hero-redraw missing")
    print(f"OK H3P entries={len(entries)} payloads_verified={not a.quick} "
          f"redraw={'yes' if has_redraw else 'no'} types=png/json/yaml only")

    # Upstream release markers and official SHA256SUMS.txt copy.
    markers = {}
    for name in ("cartoon-release.json", "hd-release.json"):
        p = d / "upstream-release" / name
        if not p.is_file():
            errors.append(f"missing upstream release marker: {p}")
            continue
        markers[name] = json.loads(p.read_text())
    sums = {}
    sums_path = d / "upstream-release" / "SHA256SUMS.txt"
    if sums_path.is_file():
        for line in sums_path.read_text().splitlines():
            parts = line.split()
            if len(parts) == 2:
                sums[parts[1]] = parts[0]
    else:
        errors.append(f"missing upstream SHA256SUMS copy: {sums_path}")
    if markers:
        cr = markers.get("cartoon-release.json", {})
        hd = markers.get("hd-release.json", {})
        if cr.get("sha256") != UPSTREAM_CARTOON_TAR:
            errors.append("cartoon-release.json sha256 mismatch")
        if hd.get("core") != UPSTREAM_CORE or hd.get("levels") != UPSTREAM_LEVELS:
            errors.append("hd-release.json core/levels mismatch")
        if hd.get("serial") != "SCES-00891":
            errors.append("hd-release.json serial mismatch")
        if sums:
            if sums.get("cartoon-SCES-00891.tar") != cr.get("sha256"):
                errors.append("cartoon-release.json does not match upstream SHA256SUMS copy")
            if sums.get("hd-SCES-00891-core.tar.xz") != hd.get("core"):
                errors.append("hd-release core does not match upstream SHA256SUMS copy")
            if sums.get("hd-SCES-00891-levels.tar") != hd.get("levels"):
                errors.append("hd-release levels does not match upstream SHA256SUMS copy")
        if not errors:
            print("OK upstream release markers match official SHA256SUMS.txt "
                  "(cartoon-SCES-00891.tar, hd-SCES-00891-core.tar.xz, hd-SCES-00891-levels.tar)")

    if errors:
        for e in errors:
            print(f"FAIL {e}", file=sys.stderr)
        return 1
    print("PASS: companion visual H3P asset verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
