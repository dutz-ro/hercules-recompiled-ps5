#!/usr/bin/env python3
"""Assemble a Hercules Recompiled PS5 title folder (PPSA99222) for FFPKG packing.

Inputs are never fetched automatically:
  --dist      build output folder (contains eboot.bin, sce_sys/, sce_module/, mods/)
  --data-src  authorized game-data folder (contains game.toml, game_options.toml,
              assets/, bios/, disc/, mods/ - typically a prepared PC prefix)
  --out       staging folder to create (must not exist unless --force)

Optional overrides default to the verified v3.0.0 title config in this repository:
  --settings  settings.toml      (default: release/v3.0.0/title/settings.toml)
  --state     mods/state.toml    (default: release/v3.0.0/title/mods/state.toml)
  --layers    view layers.txt    (default: release/v3.0.0/title/mods/layers.txt)

The resulting folder contains game data owned by the user (disc, HD pack, saves
are never part of this repository).  Packing the folder into an .ffpkg requires
an external FFPKG packer; see BUILDING.md.
"""
from __future__ import annotations

import argparse
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_TITLE = ROOT / "release" / "v3.0.0" / "title"
VIEW_REL = Path("mods/texture-packs/SCES-00891.view-sprites+levels+hud-redraw/layers.txt")
DEFAULT_SETTINGS = """[video]
internal_resolution = "1080p"
fullscreen = 0
aspect_ratio = "4:3"
vsync = "on"
texture_filtering = "nearest"
antialiasing = false
crt_filter = "raw"
scanlines = false
scanline_strength = 0.35
perspective_texturing = false
geometry_correction = false
auto_skip_fmv = false
rewind = true
renderer = "vulkan"

[audio]
frequency = 48000
spu_hq = true

[launcher]
skip_launcher = true

[controller]
p1_device = "auto"
"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dist", required=True, type=Path, help="build dist/PPSA99222 folder")
    ap.add_argument("--data-src", required=True, type=Path, help="authorized game-data folder")
    ap.add_argument("--out", required=True, type=Path, help="staging folder to create")
    ap.add_argument("--settings", type=Path, default=DEFAULT_TITLE / "settings.toml")
    ap.add_argument("--state", type=Path, default=DEFAULT_TITLE / "mods" / "state.toml")
    ap.add_argument("--layers", type=Path, default=DEFAULT_TITLE / "mods" / "layers.txt")
    ap.add_argument("--no-layers", action="store_true",
                    help="do not stage a view layers.txt (original-only or base HD-only pack)")
    ap.add_argument("--force", action="store_true", help="replace an existing --out folder")
    a = ap.parse_args()

    dist, data_src, root = a.dist.resolve(), a.data_src.resolve(), a.out.resolve()
    for label, p in (("dist", dist), ("data-src", data_src)):
        if not p.is_dir():
            raise SystemExit(f"missing {label}: {p}")
    if not (dist / "eboot.bin").is_file():
        raise SystemExit(f"missing {dist / 'eboot.bin'}; run scripts/build_ps5.sh first")
    checks = [("settings", a.settings), ("state", a.state)]
    if not a.no_layers:
        checks.append(("layers", a.layers))
    for label, p in checks:
        if not p.is_file():
            raise SystemExit(f"missing {label}: {p}")
    if root.exists():
        if not a.force:
            raise SystemExit(f"refusing to overwrite existing output folder: {root} (use --force)")
        shutil.rmtree(root)
    root.mkdir(parents=True)

    for name in ("eboot.bin", "sce_sys", "sce_module"):
        src = dist / name
        if not src.exists():
            raise SystemExit(f"missing build output: {src}")
        if src.is_dir():
            shutil.copytree(src, root / name)
        else:
            shutil.copy2(src, root / name)

    for name in ("assets", "bios", "disc", "mods"):
        src = data_src / name
        if not src.is_dir():
            raise SystemExit(f"authorized data folder is missing {name}/: {data_src}")
        shutil.copytree(src, root / name, dirs_exist_ok=True)
    # Merge the build's staged trusted-plugin manifests (e.g. hercules.cheats)
    # over the prebuilt prefix's mod tree without dropping bundled packages.
    if (dist / "mods").is_dir():
        shutil.copytree(dist / "mods", root / "mods", dirs_exist_ok=True)

    for name in ("game.toml", "game_options.toml"):
        src = data_src / name
        if not src.is_file():
            raise SystemExit(f"authorized data folder is missing {name}: {data_src}")
        shutil.copy2(src, root / name)
    (root / "cache").mkdir(exist_ok=True)
    (root / "saves").mkdir(exist_ok=True)

    if a.settings.is_file():
        shutil.copy2(a.settings, root / "settings.toml")
    else:
        (root / "settings.toml").write_text(DEFAULT_SETTINGS)
    s = (root / "game.toml").read_text()
    s = re.sub(r'renderer = "[^"]*"', 'renderer = "vulkan"', s)
    s = re.sub(r'internal_resolution = "[^"]*"', 'internal_resolution = "1080p"', s)
    if "offer_vulkan" not in s and "[video]\n" in s:
        s = s.replace("[video]\n", "[video]\noffer_vulkan = true\n", 1)
    (root / "game.toml").write_text(s)

    (root / "mods").mkdir(parents=True, exist_ok=True)
    shutil.copy2(a.state, root / "mods" / "state.toml")
    if not a.no_layers:
        (root / VIEW_REL).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(a.layers, root / VIEW_REL)

    for junk in ("psxrecomp.log", "heap.log", "herc_telemetry.log", "vk_present.ppm",
                 "ps5_present.ppm", "gl_present.ppm", "herc_final_frame.ppm", "present_shot"):
        p = root / junk
        if p.exists():
            p.unlink()
    print("assembled", root)
    return 0


if __name__ == "__main__":
    sys.exit(main())
