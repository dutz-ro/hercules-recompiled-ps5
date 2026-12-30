#!/usr/bin/env python3
"""Run all self-contained host checks for the Hercules Recompiled PS5 project.

These checks need only a C/C++ compiler (gcc/g++) and Python 3; they never need
the proprietary game disc, HD texture pack, PS5 SDK, eboot or FFPKG.  They build
small host binaries under build/host-checks/ (gitignored) and run the tests in
tests/.

Optional full archive test (needs an authorized H3P texture archive, ~2.2 GiB):
  HERC_TEST_H3P=/path/to/SCES-00891.h3p python3 scripts/check_host.py --with-archive
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "host-checks"


def run(cmd, *, env=None, label=None):
    print(f"\n== {label or ' '.join(map(str, cmd))}", flush=True)
    p = subprocess.run([str(c) for c in cmd], cwd=ROOT, env=env)
    if p.returncode != 0:
        print(f"FAILED (rc={p.returncode}): {' '.join(map(str, cmd))}", file=sys.stderr)
        raise SystemExit(p.returncode)


def py_compile(paths):
    print("\n== python syntax check", flush=True)
    for p in paths:
        src = p.read_text(encoding="utf-8")
        compile(src, str(p), "exec")
        print(f"  ok {p.relative_to(ROOT)}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--with-archive", action="store_true",
                    help="also run tests/test_ro_hd_config.py (needs HERC_TEST_H3P / archive-pack/SCES-00891.h3p)")
    ap.add_argument("--with-companion", action="store_true",
                    help="also verify the durable local companion H3P asset (../hercules-recompiled-ps5-assets)")
    a = ap.parse_args()

    for tool in ("gcc", "g++", "python3"):
        if not shutil.which(tool):
            raise SystemExit(f"required host tool missing: {tool}")
    BUILD.mkdir(parents=True, exist_ok=True)

    py_files = sorted(list((ROOT / "ps5port").glob("*.py")) + list((ROOT / "scripts").glob("*.py")) +
                      list((ROOT / "tests").glob("*.py")) + [ROOT / "herc-src/decomp/tools/hd_pack_archive.py"])
    py_compile(py_files)

    # 1) H3P archive builder/verifier/reader + runtime corrupt-input rejection.
    reject = BUILD / "test_archive_reject"
    run(["g++", "-std=gnu++17", "-O2",
         "-I", ROOT / "herc-src/port/psxrecomp/runtime/include",
         "-I", ROOT / "ps5port",
         ROOT / "tests/test_archive_reject.cpp",
         ROOT / "herc-src/port/psxrecomp/runtime/src/herc_texture_archive.cpp",
         ROOT / "ps5port/herc_telemetry.c",
         "-o", reject], label="build H3P runtime reject harness")
    env = dict(os.environ, HERC_TEST_ARCHIVE_REJECT=str(reject), PYTHONDONTWRITEBYTECODE="1")
    run([sys.executable, "tests/test_hd_pack_archive.py"], env=env, label="test_hd_pack_archive.py")

    # 2) Direct telemetry writer.
    run([sys.executable, "tests/test_telemetry.py"], env=env, label="test_telemetry.py")

    # 3) Read-only mounted image storage + herc_ps5_main startup harness.
    run([sys.executable, "tests/test_readonly_image.py"], env=env, label="test_readonly_image.py")

    # 4) Release FPS OSD default OFF + opt-in preservation + visible OSD path.
    run([sys.executable, "tests/test_fps_overlay_default.py"], env=env, label="test_fps_overlay_default.py")

    # 5) PS5 hides the Window/Fullscreen settings row; desktop keeps it.
    run([sys.executable, "tests/test_ps5_hide_window_mode.py"], env=env,
        label="test_ps5_hide_window_mode.py")

    # 6) Optional companion visual H3P asset verification (outside Git objects).
    if a.with_companion:
        run([sys.executable, "scripts/verify_companion_asset.py"], env=env,
            label="verify_companion_asset.py (full payload CRC)")

    # 7) Optional full archive integration test (requires the 2.2 GiB H3P pack).
    if a.with_archive:
        run([sys.executable, "tests/test_ro_hd_config.py"], env=env, label="test_ro_hd_config.py (full H3P archive)")
    else:
        print("\n== optional full H3P archive test skipped "
              "(pass --with-archive and set HERC_TEST_H3P to run it)")
    print("\nPASS: all selected host checks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
