#!/usr/bin/env python3
"""One-command local flow: authorized SCES-00891 backup (+ optional HD/CARTOON
pack or prebuilt H3P archive) -> compact FFPKG title image.

What it does, in order, with validation before heavy work:
  1. Resolves a local disc backup (.cue+.bin, raw .bin, .chd, or .zip/.7z
     archive containing the dump) and normalizes/verifies it with the upstream
     psxrecomp prepare_disc.py against SCES-00891 game.toml (size/MD5/SHA-1/
     CRC32; .iso only with explicit --allow-iso-rebuild, which is not
     identity-pinned).
  2. Resolves the visual content:
       --hd-pack DIR|ZIP   builds an H3P v1 archive from loose HD/CARTOON files
       --hd-archive H3P    uses a verified H3P archive directly (no rebuild;
                           e.g. ../hercules-recompiled-ps5-assets/SCES-00891.h3p)
       neither             original-only title (no HD/CARTOON content; an
                           identical HD/CARTOON release needs the external pack)
  3. Resolves the PS5 executable: --eboot PREBUILT (verified FSELF magic) or
     builds from this repository with scripts/build_ps5.sh (requires external
     toolchain; checked first).  Prebuilt staging also needs --libc-prx or
     PS5APP/runtime/libc.prx.
  4. Stages the title folder from repository assets/configs (release/v3.0.0
     title settings, game.toml, OpenBIOS, bundled mod manifests, icons) plus
     the user's disc and optional H3P; compares against the historical
     accepted staging manifest and reports exactly what differs.
  5. Packs with an external ps5-dump-forge-cli (never bundled/downloaded) and
     writes a build manifest with hashes.

Nothing is downloaded.  No disc data, HD artwork, eboot, libc.prx, SDK or
packer is committed or copied into the Git repository.  No upload, console
deployment or publication is performed.

Examples:
  # original-only title (no HD/CARTOON pack)
  python3 scripts/package_local.py --disc /path/to/SCES-00891.cue \
      --eboot /path/to/eboot.bin --libc-prx /path/to/libc.prx \
      --ffpkg-tool /path/to/ps5-dump-forge-cli --out-dir /path/to/out

  # identical HD/CARTOON reference content using the durable companion asset
  python3 scripts/package_local.py --disc /path/to/SCES-00891.cue \
      --hd-archive ../hercules-recompiled-ps5-assets/SCES-00891.h3p \
      --eboot /path/to/eboot.bin --libc-prx /path/to/libc.prx \
      --ffpkg-tool /path/to/ps5-dump-forge-cli --out-dir /path/to/out

  # build eboot from HEAD (needs PS5 toolchain) and pack from an HD/CARTOON zip
  python3 scripts/package_local.py --disc /path/to/SCES-00891.cue \
      --hd-pack /path/to/hd-cartoon-pack.zip --out-dir /path/to/out
"""
from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GAME_DIR = ROOT / "herc-src/port/versions/SCES-00891"
GAME_TOML = GAME_DIR / "game.toml"
PREPARE_DISC = ROOT / "herc-src/port/psxrecomp/tools/prepare_disc.py"
H3P_TOOL = ROOT / "herc-src/decomp/tools/hd_pack_archive.py"
TITLE_ACCEPTED = ROOT / "release/v3.0.0/title"
TITLE_LOCAL = ROOT / "release/local/title"
RELEASE_JSON = ROOT / "release/v3.0.0/release.json"
ACCEPTED_MANIFEST = ROOT / "release/v3.0.0/staging_manifest.tsv"
ASSETS = ROOT / "assets"

UPSTREAM_PROJECT = "https://github.com/obaidr1/hercules-recompiled"
UPSTREAM_HD_PACKS = "https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs"

# SCES-00891 PAL (Redump) data track identity, from game.toml [prepare_disc].
DISC_SIZE = 409619616
DISC_MD5 = "1722a7ac7480b4f7e76b309714d097f7"
DISC_SHA1 = "a20855b9ddf3cc651f8dc0ffd5fa2f62cef6d5ca"
DISC_CRC32 = "f3ad0716"
HIST_DISC_BIN_SHA = "d4dbe49b7e7cf21713cf69839cd137eaff84f2156c061cc644ea7f4633ca9487"
HIST_DISC_CUE_SHA = "233db2f374d1efb60a332ace7161d8703e09a3d6598c92e969fc6df0998f1934"
HIST_EBOOT_SHA = "c0babac732dcea9eb309687ec246aa5cc03645e3af24af714e76cd86d00d0f4d"
HIST_EBOOT_SIZE = 60865597
HIST_FFPKG_SHA = "09b39056e70f7e09635b41a690674143e399b2eadc1be86b70c670152a3a9728"
HIST_H3P_SHA = "cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a"
HIST_H3P_SIZE = 2272900269
COMPANION_DIR = ROOT.parent / "hercules-recompiled-ps5-assets"
COMPANION_H3P = COMPANION_DIR / "SCES-00891.h3p"


class FlowError(RuntimeError):
    pass


def log(msg: str) -> None:
    print(f"[package-local] {msg}", flush=True)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(8 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def hash_disc_file(path: Path) -> dict:
    md5 = hashlib.md5()
    sha1 = hashlib.sha1()
    sha256 = hashlib.sha256()
    crc = 0
    size = 0
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 << 20), b""):
            md5.update(chunk)
            sha1.update(chunk)
            sha256.update(chunk)
            crc = zlib.crc32(chunk, crc)
            size += len(chunk)
    return {"size": size, "md5": md5.hexdigest(), "sha1": sha1.hexdigest(),
            "sha256": sha256.hexdigest(), "crc32": f"{crc & 0xffffffff:08x}"}


def run_capture(cmd, *, cwd=ROOT, env=None, log_path: Path | None = None) -> subprocess.CompletedProcess:
    p = subprocess.run([str(c) for c in cmd], cwd=str(cwd), env=env, text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if log_path:
        log_path.parent.mkdir(parents=True, exist_ok=True)
        log_path.write_text(p.stdout or "")
    return p


def tail(text: str, n: int = 30) -> str:
    lines = (text or "").strip().splitlines()
    return "\n".join(lines[-n:])


def load_h3_module():
    spec = importlib.util.spec_from_file_location("hd_pack_archive_local", H3P_TOOL)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# --------------------------------------------------------------------------- repo sanity

def check_repo_assets() -> None:
    needed = [
        RELEASE_JSON, ACCEPTED_MANIFEST, GAME_TOML, PREPARE_DISC, H3P_TOOL,
        TITLE_ACCEPTED / "settings.toml", TITLE_ACCEPTED / "game.toml",
        TITLE_ACCEPTED / "game_options.toml", TITLE_ACCEPTED / "mods/state.toml",
        TITLE_ACCEPTED / "mods/layers.txt", TITLE_ACCEPTED / "sce_sys/param.json",
        TITLE_LOCAL / "mods/state-original.toml", TITLE_LOCAL / "mods/state-hd-only.toml",
        ASSETS / "sce_sys/icon0.png", ASSETS / "sce_sys/pic0.dds", ASSETS / "sce_sys/pic1.dds",
        ROOT / "herc-src/port/assets/psxrecomp.png",
        ROOT / "herc-src/port/psxrecomp/bios/openbios.bin",
        ROOT / "herc-src/port/psxrecomp/bios/OpenBIOS.LICENSE",
        ROOT / "herc-src/port/mods/preloaded/README.md",
    ]
    missing = [str(p.relative_to(ROOT)) for p in needed if not p.is_file()]
    if missing:
        raise FlowError("repository is missing required files:\n  " + "\n  ".join(missing))


# --------------------------------------------------------------------------- disc input

def _safe_member(name: str) -> bool:
    if not name or name.startswith(("/", "\\")) or re.match(r"^[A-Za-z]:", name):
        return False
    parts = name.replace("\\", "/").split("/")
    return all(part not in ("..",) for part in parts)


def find_seven_zip() -> str:
    for name in ("7z", "7zz", "7za"):
        p = shutil.which(name)
        if p:
            return p
    raise FlowError("archive disc input needs a local 7z/7zz/7za executable (nothing is downloaded); "
                    "alternatively extract the archive yourself and pass the .cue/.bin or folder")


def extract_archive(archive: Path, dest: Path) -> None:
    seven = find_seven_zip()
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            for n in z.namelist():
                if not _safe_member(n):
                    raise FlowError(f"unsafe path in archive: {n!r}")
    else:
        p = run_capture([seven, "l", "-slt", "--", str(archive)])
        if p.returncode != 0:
            raise FlowError(f"7z cannot list archive {archive}:\n{tail(p.stdout, 10)}")
        for line in p.stdout.splitlines():
            if line.startswith("Path = "):
                name = line[len("Path = "):]
                if name and name != str(archive) and not _safe_member(name):
                    raise FlowError(f"unsafe path in archive: {name!r}")
    dest.mkdir(parents=True, exist_ok=True)
    p = run_capture([seven, "x", "-y", f"-o{dest}", "--", str(archive)])
    if p.returncode != 0:
        raise FlowError(f"7z extraction failed for {archive}:\n{tail(p.stdout, 15)}")


def pick_disc_in_dir(d: Path) -> Path:
    cues = sorted(d.glob("*.cue")) or sorted(d.rglob("*.cue"))
    if len(cues) == 1:
        return cues[0]
    if len(cues) > 1:
        raise FlowError(f"multiple .cue files found under {d}; pass the exact one:\n  " +
                        "\n  ".join(str(x) for x in cues[:10]))
    for pattern in ("*.chd", "*.iso", "*.bin"):
        files = sorted(d.glob(pattern)) or sorted(d.rglob(pattern))
        if len(files) == 1:
            return files[0]
        if len(files) > 1:
            raise FlowError(f"multiple {pattern} files found under {d}; pass the exact one")
    raise FlowError(f"no .cue, .chd, .iso or .bin backup found under {d}")


def resolve_disc_input(path: Path, work: Path) -> Path:
    p = path.expanduser()
    if not p.exists():
        raise FlowError(f"disc backup not found: {p}")
    if p.is_dir():
        return pick_disc_in_dir(p)
    suf = p.suffix.lower()
    if suf in (".zip", ".7z", ".rar"):
        out = work / "disc-extracted"
        log(f"extracting disc backup archive {p} -> {out}")
        extract_archive(p, out)
        return pick_disc_in_dir(out)
    if suf in (".cue", ".bin", ".iso", ".chd"):
        return p
    if suf == ".ecm":
        raise FlowError("%ECM input is not handled directly; decode it to .bin with your own ECM tool "
                        "and pass the .bin (or .cue+.bin)")
    raise FlowError(f"unsupported disc backup format {suf!r}; accepted: .cue (+.bin), .bin, .chd, "
                    ".zip/.7z containing them (or a folder)")

def parse_cue_files(cue: Path) -> list[Path]:
    bins: list[Path] = []
    text = cue.read_text(errors="replace")
    for line in text.splitlines():
        m = re.match(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))\s+(\S+)', line, re.I)
        if m:
            name = m.group(1) or m.group(2)
            p = (cue.parent / name).resolve()
            if not p.is_file():
                raise FlowError(f"cue references missing track file: {name} (from {cue})")
            bins.append(p)
    if not bins:
        raise FlowError(f"no FILE entries found in cue: {cue}")
    return bins


def prepare_and_validate_disc(input_path: Path, work: Path, args) -> dict:
    src = resolve_disc_input(input_path, work)
    suf = src.suffix.lower()
    iso_rebuild = suf == ".iso"
    if iso_rebuild and not args.allow_iso_rebuild:
        raise FlowError(
            "cooked .iso input cannot be validated against the pinned Redump SCES-00891 data-track "
            "digests (ISO->2352 conversion is not byte-identical). Provide a Redump .cue+.bin, raw .bin, "
            "or .chd; or pass --allow-iso-rebuild to accept boot-EXE-only validation.")
    norm = work / "disc-normalized"
    if norm.exists():
        shutil.rmtree(norm)
    log(f"validating/normalizing disc backup {src} (prepare_disc.py)")
    cmd = [sys.executable, str(PREPARE_DISC), str(src), "--config", str(GAME_TOML),
           "--project-root", str(GAME_DIR), "--out-dir", str(norm)]
    p = run_capture(cmd, log_path=work / "logs" / "prepare_disc.log")
    if p.returncode != 0:
        raise FlowError("disc validation failed (prepare_disc.py):\n" + tail(p.stdout, 30))
    m = re.findall(r"^RESULT_CUE=(.+)$", p.stdout, re.M)
    if not m:
        raise FlowError("prepare_disc.py did not return RESULT_CUE")
    cue_out = Path(m[-1].strip()).resolve()
    if norm.resolve() not in cue_out.parents:
        raise FlowError(f"normalized cue escaped output dir: {cue_out}")
    bins = parse_cue_files(cue_out)
    for b in bins:
        if norm.resolve() not in b.parents:
            raise FlowError(f"cue track escaped normalized dir: {b}")
    data_track = bins[0]
    info = hash_disc_file(data_track)
    identity_verified = True
    if iso_rebuild:
        identity_verified = False
        if "PC0=0x80013710" not in p.stdout:
            raise FlowError("ISO boot EXE check (SCES_008.91 PC0=0x80013710) was not reported by prepare_disc.py")
        log("WARNING: ISO converted to MODE2/2352; boot EXE/serial verified, but the rebuilt data track "
            "is not byte-identical to the pinned Redump dump (--allow-iso-rebuild).")
    else:
        if (info["size"], info["md5"], info["sha1"], info["crc32"]) != (
                DISC_SIZE, DISC_MD5, DISC_SHA1, DISC_CRC32):
            raise FlowError(
                "disc data-track identity mismatch:\n"
                f"  got size={info['size']} md5={info['md5']} sha1={info['sha1']} crc32={info['crc32']}\n"
                f"  expected size={DISC_SIZE} md5={DISC_MD5} sha1={DISC_SHA1} crc32={DISC_CRC32}")
    cue_sha = sha256_file(cue_out)
    matches_ref = (identity_verified and info["sha256"] == HIST_DISC_BIN_SHA and
                   cue_sha == HIST_DISC_CUE_SHA and len(bins) == 1)
    res = {
        "source": str(src),
        "source_format": suf.lstrip("."),
        "identity_verified": identity_verified,
        "iso_rebuilt": iso_rebuild,
        "data_track": info,
        "cue_sha256": cue_sha,
        "cue_name": cue_out.name,
        "tracks": [b.name for b in bins],
        "normalized_dir": str(norm),
        "cue_path": str(cue_out),
        "bin_paths": [str(b) for b in bins],
        "matches_historical_reference_disc": matches_ref,
    }
    log(f"disc OK: size={info['size']} md5={info['md5']} sha1={info['sha1']} crc32={info['crc32']} "
        f"tracks={len(bins)} matches_historical_reference={matches_ref}"
        + ("" if identity_verified else " (ISO rebuild: identity NOT pinned)"))
    return res


# --------------------------------------------------------------------------- HD content

def validate_h3p_archive(path: Path, work: Path, label: str) -> dict:
    h3 = load_h3_module()
    if not path.is_file():
        raise FlowError(f"{label} not found: {path}")
    log(f"verifying H3P archive {path} (index + full payload CRC)")
    try:
        parsed = h3.Parsed(path, payloads=True)
    except Exception as exc:  # noqa: BLE001
        raise FlowError(f"{label} failed H3P verification: {exc}") from exc
    entries = [rel for rel, _, _, _ in parsed.entries]
    bad_ext = sorted({Path(r).suffix.lower() for r in entries} - {".png", ".json", ".yaml"})
    if bad_ext:
        raise FlowError(f"{label} contains non-visual entry types: {bad_ext}")
    for prefix in ("disc/", "saves/", "audio/", "music/", "movies/", "xatracks/"):
        if any(r.startswith(prefix) for r in entries):
            raise FlowError(f"{label} contains forbidden non-visual prefix: {prefix}")
    if not any(r.startswith("replacements/") for r in entries):
        raise FlowError(f"{label} has no replacements/ entries")
    has_redraw = any(r.startswith("variants/hero-redraw/") for r in entries)
    digest = h3.sha256_file(path)
    size = path.stat().st_size
    info = {
        "path": str(path),
        "sha256": digest,
        "size": size,
        "entries": len(entries),
        "payload_bytes": parsed.payload_size,
        "has_hero_redraw_variants": has_redraw,
        "matches_accepted_h3p": digest == HIST_H3P_SHA and size == HIST_H3P_SIZE,
        "source": label,
    }
    log(f"H3P OK: entries={len(entries)} size={size} sha256={digest} "
        f"hero_redraw={has_redraw} matches_accepted_h3p={info['matches_accepted_h3p']}")
    return info


def prepare_hd_content(args, work: Path) -> dict | None:
    if args.hd_archive and args.hd_pack:
        raise FlowError("--hd-archive and --hd-pack are mutually exclusive")
    if args.hd_archive:
        p = args.hd_archive.expanduser().resolve()
        info = validate_h3p_archive(p, work, "hd-archive")
        info["h3p_path"] = str(p)
        info["origin"] = "prebuilt_archive"
        return info
    if args.hd_pack:
        src = args.hd_pack.expanduser().resolve()
        if not src.exists():
            raise FlowError(f"HD/CARTOON pack source not found: {src}")
        if src.is_dir():
            if not (src / "replacements").is_dir():
                raise FlowError(f"HD pack folder must contain replacements/: {src}")
            n_png = sum(1 for _, _, files in os.walk(src) for f in files if f.lower().endswith(".png"))
            if n_png == 0:
                raise FlowError(f"HD pack folder contains no PNG replacements: {src}")
            log(f"HD pack folder precheck: {n_png} PNG files under {src}")
        elif src.is_file() and zipfile.is_zipfile(src):
            with zipfile.ZipFile(src) as z:
                names = z.namelist()
            if not any(n.startswith("replacements/") for n in names):
                raise FlowError(f"HD pack zip has no replacements/ entries: {src}")
            log(f"HD pack zip precheck: {len(names)} entries under {src}")
        else:
            raise FlowError(f"--hd-pack must be a loose pack directory or .zip archive: {src}")
        out = work / "SCES-00891.h3p"
        log(f"building H3P from {src} -> {out} (authorized local pack; this reads/writes ~2.5 GiB)")
        cmd = [sys.executable, str(H3P_TOOL), "build", "--source", str(src), "--output", str(out)]
        p = run_capture(cmd, log_path=work / "logs" / "h3p-build.log")
        if p.returncode != 0 or not out.is_file():
            raise FlowError("H3P build failed:\n" + tail(p.stdout, 25))
        info = validate_h3p_archive(out, work, "hd-pack-built")
        info["h3p_path"] = str(out)
        info["origin"] = "built_from_pack"
        info["pack_source"] = str(src)
        # Upstream release marker JSONs (optional in loose pack).
        markers = {}
        if src.is_dir():
            for name in ("cartoon-release.json", "hd-release.json"):
                mp = src / name
                if mp.is_file():
                    try:
                        markers[name] = json.loads(mp.read_text())
                    except Exception:  # noqa: BLE001
                        pass
        info["upstream_release_markers"] = markers
        return info
    return None


def content_profile(hd: dict | None) -> str:
    if hd is None:
        return "original_only"
    if hd["has_hero_redraw_variants"]:
        return "hd_cartoon_reference" if hd["matches_accepted_h3p"] else "hd_cartoon_custom"
    return "hd_only"


# --------------------------------------------------------------------------- eboot / packer

def check_forge_tool(args) -> Path:
    cand = args.ffpkg_tool
    if cand is None:
        env = os.environ.get("PS5_DUMP_FORGE")
        if env:
            cand = Path(env)
        else:
            w = shutil.which("ps5-dump-forge-cli")
            if w:
                cand = Path(w)
            elif (ROOT / "external" / "ps5-dump-forge-cli").is_file():
                cand = ROOT / "external" / "ps5-dump-forge-cli"
    if not cand:
        raise FlowError("missing external FFPKG packer ps5-dump-forge-cli: pass --ffpkg-tool PATH, "
                        "set PS5_DUMP_FORGE, or put it on PATH (not bundled; see BUILDING.md)")
    p = cand.expanduser().resolve()
    if not p.is_file() or not os.access(p, os.X_OK):
        raise FlowError(f"FFPKG packer not executable: {p}")
    r = run_capture([p, "--help"])
    if r.returncode != 0:
        raise FlowError(f"FFPKG packer --help failed ({p}):\n{tail(r.stdout, 10)}")
    log(f"FFPKG packer OK: {p} sha256={sha256_file(p)}")
    return p


def resolve_eboot(args, work: Path) -> dict:
    if args.eboot:
        p = args.eboot.expanduser().resolve()
        if not p.is_file():
            raise FlowError(f"eboot not found: {p}")
        size = p.stat().st_size
        magic = p.read_bytes()[:6].hex()
        if not magic.startswith("4f153d1d"):
            raise FlowError(f"eboot FSELF magic mismatch: got {magic} (expected 4f153d1d...) from {p}")
        digest = sha256_file(p)
        if digest == HIST_EBOOT_SHA:
            log("WARNING: --eboot is the historical accepted rofix4 binary. It still forces the visible "
                "FPS OSD on; current repository HEAD defaults FPS OSD OFF. Rebuild eboot from HEAD for the "
                "new default; using this file reproduces the historical image for reference.")
        log(f"eboot OK (prebuilt): size={size} sha256={digest} magic={magic}")
        return {"mode": "prebuilt", "path": str(p), "sha256": digest, "size": size,
                "magic": magic, "is_historical_accepted": digest == HIST_EBOOT_SHA}
    # Build from this repository: validate repository and external prerequisites first.
    if not (GAME_DIR / "generated" / "SCES_008.91_dispatch.c").is_file():
        raise FlowError(
            "missing herc-src/port/versions/SCES-00891/generated/: the game's translated program code\n"
            "is not included in this source-only snapshot. Regenerate it from your own PAL SCES-00891\n"
            "backup (BUILDING.md, 'Static recompilation inputs'):\n"
            "  cd herc-src/port/versions/SCES-00891 && python3 psxrecomp/psxrecomp_cli.py generate \\\n"
            "      --config game.toml --project-root . --disc /path/to/SCES-00891.cue\n"
            "Or pass --eboot PREBUILT with --libc-prx.")
    log("no --eboot given: checking PS5 build prerequisites (scripts/build_ps5.sh --check-only)")
    chk = run_capture(["bash", str(ROOT / "scripts/build_ps5.sh"), "--check-only"], log_path=work / "logs" / "build-check.log")
    if chk.returncode != 0:
        raise FlowError(
            "PS5 build prerequisites are missing (nothing was downloaded; heavy work not started).\n"
            + tail(chk.stdout, 30) +
            "\nEither provide the external toolchain/SDK described in BUILDING.md, or pass "
            "--eboot PREBUILT (plus --libc-prx) to package without compiling.")
    build_dir = work / "build"
    log(f"building eboot from repository HEAD with scripts/build_ps5.sh (HERC_BUILD={build_dir})")
    env = dict(os.environ, HERC_BUILD=str(build_dir), HERC_VULKAN="1", JOBS=str(args.jobs))
    p = run_capture(["bash", str(ROOT / "scripts/build_ps5.sh"), "--jobs", str(args.jobs)],
                    env=env, log_path=work / "logs" / "build.log")
    if p.returncode != 0:
        raise FlowError("eboot build failed:\n" + tail(p.stdout, 40))
    dist = build_dir / "dist" / "PPSA99222"
    eb = dist / "eboot.bin"
    if not eb.is_file():
        raise FlowError(f"build finished but {eb} is missing")
    magic = eb.read_bytes()[:6].hex()
    if not magic.startswith("4f153d1d"):
        raise FlowError(f"built eboot has unexpected FSELF magic {magic}")
    digest = sha256_file(eb)
    log(f"eboot built from HEAD: size={eb.stat().st_size} sha256={digest}")
    return {"mode": "built_from_head", "path": str(eb), "sha256": digest,
            "size": eb.stat().st_size, "magic": magic, "dist_dir": str(dist),
            "is_historical_accepted": digest == HIST_EBOOT_SHA}


def find_libc(args) -> Path:
    cands = []
    if args.libc_prx:
        cands.append(args.libc_prx.expanduser())
    if os.environ.get("PS5APP"):
        cands.append(Path(os.environ["PS5APP"]) / "runtime" / "libc.prx")
    ext = Path(os.environ.get("HERC_EXTERNAL", str(ROOT / "external")))
    cands.append(ext / "ps5-homebrew-ui" / "runtime" / "libc.prx")
    cands.append(ROOT / "external" / "ps5-homebrew-ui" / "runtime" / "libc.prx")
    for p in cands:
        if p.is_file():
            log(f"libc.prx OK: {p} sha256={sha256_file(p)}")
            return p.resolve()
    raise FlowError("prebuilt eboot staging needs the PS5 runtime sce_module/libc.prx from the external "
                    "ps5-homebrew-ui/ps5title template: pass --libc-prx PATH or set PS5APP")


# --------------------------------------------------------------------------- staging

def stage_bundled_mods(bundled_root: Path) -> list[str]:
    """Stage all game preloaded + framework builtin manifests (matches accepted)."""
    out = []
    for base in (ROOT / "herc-src/port/mods/preloaded/packages",
                 ROOT / "herc-src/port/psxrecomp/mods/builtin/packages"):
        for m in sorted(base.glob("*/*/manifest.toml")):
            pkg, ver = m.parent.parent.name, m.parent.name
            dst = bundled_root / pkg / ver / "manifest.toml"
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(m, dst)
            out.append(f"{pkg}/{ver}")
    return sorted(out)


def stage_dist(args, work: Path, eboot: dict) -> Path:
    dist = work / "stage-dist" / "PPSA99222"
    if args.eboot:
        # Build a dist-compatible overlay from the prebuilt eboot + repo assets.
        libc = find_libc(args)
        (dist / "sce_sys").mkdir(parents=True)
        (dist / "sce_module").mkdir(parents=True)
        shutil.copy2(eboot["path"], dist / "eboot.bin")
        shutil.copy2(TITLE_ACCEPTED / "sce_sys" / "param.json", dist / "sce_sys" / "param.json")
        for asset in ("icon0.png", "pic0.dds", "pic1.dds"):
            shutil.copy2(ASSETS / "sce_sys" / asset, dist / "sce_sys" / asset)
        shutil.copy2(libc, dist / "sce_module" / "libc.prx")
    else:
        shutil.copytree(eboot["dist_dir"], dist)
    stage_bundled_mods(dist / "mods" / "bundled")
    return dist


def stage_title_data(work: Path, disc: dict, hd: dict | None) -> tuple[Path, str]:
    data = work / "data"
    (data / "assets" / "fonts").mkdir(parents=True)
    (data / "assets" / "img").mkdir(parents=True)
    shutil.copy2(ROOT / "herc-src/port/assets/psxrecomp.png", data / "assets" / "psxrecomp.png")
    (data / "bios").mkdir()
    shutil.copy2(ROOT / "herc-src/port/psxrecomp/bios/openbios.bin", data / "bios" / "openbios.bin")
    shutil.copy2(ROOT / "herc-src/port/psxrecomp/bios/OpenBIOS.LICENSE", data / "bios" / "OpenBIOS.LICENSE")
    disc_dir = data / "disc"
    disc_dir.mkdir()
    for b in disc["bin_paths"]:
        shutil.copy2(b, disc_dir / Path(b).name)
    shutil.copy2(disc["cue_path"], disc_dir / Path(disc["cue_path"]).name)
    shutil.copy2(TITLE_ACCEPTED / "game.toml", data / "game.toml")
    shutil.copy2(TITLE_ACCEPTED / "game_options.toml", data / "game_options.toml")
    (data / "mods").mkdir()
    shutil.copy2(ROOT / "herc-src/port/mods/preloaded/README.md", data / "mods" / "README.md")
    profile = content_profile(hd)
    if hd is None:
        state_src = TITLE_LOCAL / "mods" / "state-original.toml"
    else:
        tp = data / "mods" / "texture-packs" / "SCES-00891"
        tp.mkdir(parents=True)
        shutil.copy2(hd["h3p_path"], tp / "SCES-00891.h3p")
        if hd["has_hero_redraw_variants"]:
            state_src = TITLE_ACCEPTED / "mods" / "state.toml"
            view = data / "mods" / "texture-packs" / "SCES-00891.view-sprites+levels+hud-redraw"
            view.mkdir(parents=True)
            shutil.copy2(TITLE_ACCEPTED / "mods" / "layers.txt", view / "layers.txt")
        else:
            state_src = TITLE_LOCAL / "mods" / "state-hd-only.toml"
    state = work / "state.toml"
    shutil.copy2(state_src, state)
    return data, profile


def manifest_rows(stage: Path) -> dict[str, tuple[str, int]]:
    rows = {}
    for p in sorted(stage.rglob("*")):
        if p.is_file():
            rel = p.relative_to(stage).as_posix()
            rows[rel] = (sha256_file(p), p.stat().st_size)
    return rows


def load_accepted_manifest() -> dict[str, tuple[str, int]]:
    out = {}
    for line in ACCEPTED_MANIFEST.read_text().splitlines():
        if line.strip():
            h, sz, rel = line.split("\t", 2)
            out[rel] = (h, int(sz))
    return out


def compare_manifest(stage: Path, profile: str, hd: dict | None, eboot: dict) -> dict:
    accepted = load_accepted_manifest()
    current = manifest_rows(stage)
    missing = sorted(set(accepted) - set(current))
    extra = sorted(set(current) - set(accepted))
    changed = sorted(r for r in set(current) & set(accepted) if current[r][0] != accepted[r][0])
    allowed_changed = set()
    allowed_missing = set()
    allowed_extra = set()
    if not eboot["is_historical_accepted"]:
        allowed_changed.add("eboot.bin")
    if profile == "original_only":
        allowed_changed.add("mods/state.toml")
        allowed_missing.update({
            "mods/texture-packs/SCES-00891/SCES-00891.h3p",
            "mods/texture-packs/SCES-00891.view-sprites+levels+hud-redraw/layers.txt",
        })
    else:
        if not hd["matches_accepted_h3p"]:
            allowed_changed.add("mods/texture-packs/SCES-00891/SCES-00891.h3p")
        if profile == "hd_only":
            allowed_changed.add("mods/state.toml")
            allowed_missing.add("mods/texture-packs/SCES-00891.view-sprites+levels+hud-redraw/layers.txt")
    unexpected_changed = [r for r in changed if r not in allowed_changed]
    unexpected_missing = [r for r in missing if r not in allowed_missing]
    unexpected_extra = [r for r in extra if r not in allowed_extra]
    if unexpected_changed or unexpected_missing or unexpected_extra:
        raise FlowError("staged title differs from the verified accepted manifest in unexpected ways:\n"
                        f"  changed={unexpected_changed}\n  missing={unexpected_missing}\n  extra={unexpected_extra}")
    res = {
        "files": len(current),
        "logical_bytes": sum(sz for _, sz in current.values()),
        "matches_historical_manifest_file_set": not missing and not extra,
        "changed_vs_historical_manifest": changed,
        "missing_vs_historical_manifest": missing,
        "extra_vs_historical_manifest": extra,
    }
    log(f"staging manifest OK: files={res['files']} bytes={res['logical_bytes']} "
        f"changed={changed} missing={missing} extra={extra}")
    return res


# --------------------------------------------------------------------------- main

def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--disc", required=True, type=Path,
                    help="authorized local SCES-00891 backup: .cue, .bin, .chd, .zip/.7z or folder")
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--hd-pack", type=Path, help="local loose HD/CARTOON pack directory or zip (builds H3P)")
    g.add_argument("--hd-archive", type=Path,
                   help="verified prebuilt H3P archive to use directly (no H3P rebuild)")
    ap.add_argument("--eboot", type=Path, help="prebuilt PS5 eboot.bin (FSELF); default builds from HEAD")
    ap.add_argument("--libc-prx", type=Path, help="PS5 runtime libc.prx for prebuilt-eboot staging (or PS5APP)")
    ap.add_argument("--ffpkg-tool", type=Path, help="ps5-dump-forge-cli path (or PS5_DUMP_FORGE / PATH)")
    ap.add_argument("--out-dir", required=True, type=Path, help="folder for the output .ffpkg + build manifest")
    ap.add_argument("--name", help="optional output .ffpkg filename (stem <= 63 bytes)")
    ap.add_argument("--work-dir", type=Path, help="scratch folder (default: temp under out-dir)")
    ap.add_argument("--keep-work", action="store_true", help="keep scratch folder")
    ap.add_argument("--force", action="store_true", help="replace an existing output file")
    ap.add_argument("--jobs", type=int, default=8, help="parallel compile jobs when building eboot")
    ap.add_argument("--allow-iso-rebuild", action="store_true",
                    help="allow cooked .iso (boot EXE check only; rebuilt image is not identity-pinned)")
    ap.add_argument("--stage-only", action="store_true", help="stop after staging + manifest comparison")
    args = ap.parse_args()

    out_dir = args.out_dir.expanduser().resolve()
    if out_dir.exists() and not out_dir.is_dir():
        raise FlowError(f"--out-dir exists and is not a directory: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    ts = _dt.datetime.now(_dt.timezone.utc).strftime("%Y%m%d-%H%M%SZ")
    if args.work_dir:
        work = args.work_dir.expanduser().resolve()
        if work.exists():
            if not args.force:
                raise FlowError(f"work dir already exists: {work} (use --force or a new path)")
            shutil.rmtree(work)
    else:
        work = Path(tempfile.mkdtemp(prefix="herc-local-pkg-", dir=str(out_dir)))
    work.mkdir(parents=True, exist_ok=True)
    (work / "logs").mkdir(exist_ok=True)

    success = False
    try:
        check_repo_assets()
        log(f"repository OK: {ROOT} (HEAD source; FPS OSD default OFF unless --eboot is the historical binary)")

        # Validation order: cheap/identity checks first, then eboot/packer prereqs, then heavy HD work.
        disc = prepare_and_validate_disc(args.disc, work, args)

        eboot = resolve_eboot(args, work)
        if eboot["mode"] == "prebuilt":
            find_libc(args)  # fail before HD heavy work if missing
        forge = check_forge_tool(args)

        hd = prepare_hd_content(args, work)
        profile = content_profile(hd)
        log(f"content profile: {profile}" +
            (" (original PS1 graphics only; no HD/CARTOON pack)" if profile == "original_only" else
             f" (H3P sha256={hd['sha256']} matches_accepted_h3p={hd['matches_accepted_h3p']})"))

        dist = stage_dist(args, work, eboot)
        data, profile = stage_title_data(work, disc, hd)
        stage_root = work / "stage" / "PPSA99222"
        asm_cmd = [sys.executable, str(ROOT / "ps5port" / "assemble_ffpkg.py"),
                   "--dist", str(dist), "--data-src", str(data), "--out", str(stage_root),
                   "--settings", str(TITLE_ACCEPTED / "settings.toml"),
                   "--state", str(work / "state.toml")]
        if profile in ("original_only", "hd_only"):
            asm_cmd.append("--no-layers")
        else:
            asm_cmd += ["--layers", str(TITLE_ACCEPTED / "mods" / "layers.txt")]
        log("staging title folder (assemble_ffpkg.py)")
        p = run_capture(asm_cmd, log_path=work / "logs" / "assemble.log")
        if p.returncode != 0:
            raise FlowError("title staging failed:\n" + tail(p.stdout, 25))
        staging = compare_manifest(stage_root, profile, hd, eboot)

        if args.stage_only:
            args.keep_work = True
            print(json.dumps({"stage_only": True, "work_dir": str(work), "profile": profile,
                              "staging": staging}, indent=2))
            success = True
            return 0

        # Output name: PPSA99222-herc-local-<UTC>-<eboot8>.ffpkg (stem <= 63 bytes)
        if args.name:
            fname = args.name if args.name.endswith(".ffpkg") else args.name + ".ffpkg"
        else:
            fname = f"PPSA99222-herc-local-{ts.replace('Z','')}-{eboot['sha256'][:8]}.ffpkg"
        if len(Path(fname).stem.encode()) > 63:
            raise FlowError(f"output name stem exceeds 63 bytes (FFPKG/mount limit): {Path(fname).stem}")
        out_path = out_dir / fname
        if out_path.exists() and not args.force:
            raise FlowError(f"output already exists: {out_path} (use --force to replace)")

        log(f"packing FFPKG with {forge} -> {out_path} (this writes ~2.5-3 GiB)")
        forge_log = work / "logs" / "forge-convert.log"
        p = run_capture([forge, "convert", str(stage_root), "--to", "ffpkg", "-o", str(out_path),
                         "--full-verify"], log_path=forge_log)
        if p.returncode != 0 or not out_path.is_file():
            raise FlowError("FFPKG convert failed:\n" + tail(p.stdout, 25) + f"\n(log: {forge_log})")
        ff_size = out_path.stat().st_size
        ff_sha = sha256_file(out_path)
        log(f"FFPKG written: size={ff_size} sha256={ff_sha}")

        insp = run_capture([forge, "inspect", str(out_path), "--json"])
        insp_json = {}
        if insp.returncode == 0:
            try:
                insp_json = json.loads(insp.stdout)
            except json.JSONDecodeError:
                insp_json = {}
        (work / "logs" / "forge-inspect.json").write_text(insp.stdout or "")
        if insp.returncode != 0:
            raise FlowError(f"FFPKG inspect failed:\n{tail(insp.stdout, 15)}")
        findings = insp_json.get("findings", [])
        if findings:
            raise FlowError(f"FFPKG inspect reported findings: {findings}")
        files_in_image = insp_json.get("files", [])
        if len(files_in_image) != staging["files"]:
            raise FlowError(f"FFPKG inspect file count {len(files_in_image)} != staged {staging['files']}")

        matches_hist_image = (ff_sha == HIST_FFPKG_SHA)
        manifest = {
            "schema": "hercules-recompiled-ps5-local-package-v1",
            "created_utc": ts,
            "tool": "scripts/package_local.py",
            "repository_head": run_capture(["git", "-C", str(ROOT), "rev-parse", "HEAD"], cwd=ROOT).stdout.strip(),
            "content_profile": profile,
            "original_only": profile == "original_only",
            "hd_cartoon_included": hd is not None,
            "hd_artwork_attribution": {
                "note": "HD/CARTOON artwork is from the upstream Hercules Recompiled hd-packs release; "
                        "this project only repackages it (H3P container). See docs/ATTRIBUTION.md.",
                "upstream_project": UPSTREAM_PROJECT,
                "upstream_hd_packs_release": UPSTREAM_HD_PACKS,
                "cartoon_description": "upstream README: hand-finished redraw of Hercules, the muses and "
                                       "more (over 1,000 frames); no separate artist/licence stated upstream",
                "upscaling_models_named_upstream": ["IllustrationJaNai (CC BY-NC-SA 4.0)", "HDcube"],
            } if hd is not None else None,
            "source_defaults": {
                "fps_osd": "off (PSX_FPS_TELEMETRY opt-in; historical reference eboot forced it on)",
                "hud_menus": "unchanged/enabled",
            },
            "disc": disc,
            "eboot": {k: v for k, v in eboot.items() if k != "dist_dir"},
            "hd_asset": None if hd is None else {
                "origin": hd["origin"],
                "sha256": hd["sha256"],
                "size": hd["size"],
                "entries": hd["entries"],
                "payload_bytes": hd["payload_bytes"],
                "has_hero_redraw_variants": hd["has_hero_redraw_variants"],
                "matches_accepted_h3p": hd["matches_accepted_h3p"],
                "pack_source": hd.get("pack_source"),
            },
            "staging": staging,
            "ffpkg": {
                "filename": out_path.name,
                "size": ff_size,
                "sha256": ff_sha,
                "inspect_files": len(files_in_image),
                "inspect_findings": findings,
                "matches_historical_accepted_reference_ffpkg": matches_hist_image,
            },
            "historical_reference": {
                "note": "Hashes of the originally accepted rofix4 image. The current repository HEAD "
                        "changes the default FPS OSD to OFF, so an eboot rebuilt from HEAD (and any FFPKG "
                        "built with it) is expected to differ. Supplying the historical eboot reproduces "
                        "that reference build only if all other inputs are identical.",
                "eboot_sha256": HIST_EBOOT_SHA,
                "eboot_size": HIST_EBOOT_SIZE,
                "ffpkg_sha256": HIST_FFPKG_SHA,
                "h3p_sha256": HIST_H3P_SHA,
                "h3p_size": HIST_H3P_SIZE,
                "disc_bin_sha256": HIST_DISC_BIN_SHA,
                "disc_cue_sha256": HIST_DISC_CUE_SHA,
            },
        }
        manifest_path = out_path.with_name(out_path.stem + ".build.json")
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
        log(f"build manifest: {manifest_path}")
        log(f"RESULT FFPKG={out_path}")
        log(f"PROFILE={profile} EBOOT_SHA256={eboot['sha256']} FFPKG_SHA256={ff_sha} "
            f"MATCHES_HISTORICAL_REFERENCE={matches_hist_image}")
        if profile == "original_only":
            log("NOTE: original-only build: no HD/CARTOON textures were included. Identical HD/CARTOON "
                "content requires the external pack (--hd-pack) or the companion H3P (--hd-archive).")
        success = True
        return 0
    except FlowError as exc:
        print(f"[package-local] ERROR: {exc}", file=sys.stderr)
        if work.exists() and not args.keep_work and not args.work_dir:
            log(f"scratch kept for inspection at {work}")
            args.keep_work = True
        return 2
    finally:
        if success and not args.keep_work and work.exists():
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except FlowError as exc:
        print(f"[package-local] ERROR: {exc}", file=sys.stderr)
        sys.exit(2)
