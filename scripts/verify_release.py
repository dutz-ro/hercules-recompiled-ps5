#!/usr/bin/env python3
"""Verify the v3.0.0 release metadata and any user-supplied release artifacts.

Always checks the title configuration files committed under release/v3.0.0 and
assets/ against the 33-entry release staging manifest and release.json.
Optionally hashes external artifacts supplied by the user (nothing is fetched):

  python3 scripts/verify_release.py \
      --eboot /path/to/eboot.bin \
      --ffpkg /path/to/PPSA99222-hercules-recompiled-v3rofix4-20261230-1100Z-c0babac7.ffpkg \
      --h3p /path/to/SCES-00891.h3p
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REL = ROOT / "release" / "v3.0.0"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(8 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def check_artifact(label: str, path: Path, expected_sha: str, expected_size: int | None = None) -> list[str]:
    errors = []
    if not path.is_file():
        return [f"{label}: missing {path}"]
    size = path.stat().st_size
    digest = sha256_file(path)
    if expected_size is not None and size != expected_size:
        errors.append(f"{label}: size {size} != expected {expected_size}")
    if digest != expected_sha:
        errors.append(f"{label}: sha256 {digest} != expected {expected_sha}")
    if not errors:
        print(f"OK {label}: sha256={digest} size={size}")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--eboot", type=Path)
    ap.add_argument("--elf", type=Path)
    ap.add_argument("--ffpkg", type=Path)
    ap.add_argument("--h3p", type=Path)
    ap.add_argument("--disc-bin", type=Path)
    a = ap.parse_args()

    meta = json.loads((REL / "release.json").read_text())
    manifest = {}
    for line in (REL / "staging_manifest.tsv").read_text().splitlines():
        if not line.strip():
            continue
        h, sz, rel = line.split("\t", 2)
        manifest[rel] = (h, int(sz))
    errors: list[str] = []
    if len(manifest) != meta["release_staging"]["files"]:
        errors.append(f"staging_manifest.tsv entries {len(manifest)} != {meta['release_staging']['files']}")
    if sum(sz for _, sz in manifest.values()) != meta["release_staging"]["logical_bytes"]:
        errors.append("staging_manifest.tsv logical bytes mismatch")

    # Committed title configuration files must match the accepted staging hashes.
    for rel, info in meta["title_config"].items():
        p = ROOT / info["path"]
        if not p.is_file():
            errors.append(f"title_config {rel}: missing {p}")
            continue
        if sha256_file(p) != info["sha256"] or p.stat().st_size != info["size"]:
            errors.append(f"title_config {rel}: does not match accepted staging hash/size")
        elif manifest.get(rel) != (info["sha256"], info["size"]):
            errors.append(f"title_config {rel}: disagrees with staging_manifest.tsv")
        else:
            print(f"OK title_config {rel}: {info['sha256']}")

    arts = meta["artifacts"]
    if a.eboot:
        errors += check_artifact("eboot.bin", a.eboot, arts["eboot_self"]["sha256"], arts["eboot_self"]["size"])
        if a.eboot.is_file() and a.eboot.read_bytes()[:6].hex() != "4f153d1d0001":
            errors.append("eboot.bin: unexpected magic")
    if a.elf:
        errors += check_artifact("eboot.elf", a.elf, arts["eboot_elf"]["sha256"], arts["eboot_elf"]["size"])
    if a.ffpkg:
        errors += check_artifact("ffpkg", a.ffpkg, arts["ffpkg"]["sha256"], arts["ffpkg"]["size"])
    if a.h3p:
        errors += check_artifact("h3p", a.h3p, arts["h3p_texture_archive"]["sha256"], arts["h3p_texture_archive"]["size"])
    if a.disc_bin:
        errors += check_artifact("disc bin", a.disc_bin, arts["authorized_disc"]["bin"]["sha256"],
                                 arts["authorized_disc"]["bin"]["size"])

    if errors:
        for e in errors:
            print(f"FAIL {e}", file=sys.stderr)
        return 1
    print("PASS: historical v3.0.0 reference metadata verified "
          "(artifact hashes are historical; current HEAD changes the FPS OSD default)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
