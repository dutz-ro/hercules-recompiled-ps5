#!/usr/bin/env python3
"""PS5 hides the settings Mode - Window/Fullscreen row; desktop keeps it.

Builds the real native launcher / in-game menu source (hl_launcher.cpp) twice,
desktop and with -DPS5_NATIVE_BUILD=1, and runs the focused C++ harness that
exercises pages(), menu_pages(), controller nav() and step()/apply().
"""
from __future__ import annotations
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LAUNCHER = ROOT / "herc-src/port/launcher_native/hl_launcher.cpp"
HARNESS = ROOT / "tests/test_ps5_hide_window_mode.cpp"
PARTS = ROOT / "herc-src/port/psxrecomp/runtime"


def run(cmd, env=None):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env)
    if p.returncode != 0:
        raise AssertionError(f"cmd={cmd} rc={p.returncode}\nSTDOUT:\n{p.stdout}\nSTDERR:\n{p.stderr}")
    return p.stdout


def main() -> int:
    work = ROOT / "work-test" / "ps5-hide-window-mode"
    work.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="run-", dir=work))
    try:
        build_py = (ROOT / "ps5port/build_ps5.py").read_text()
        if '"PS5_NATIVE_BUILD=1"' not in build_py:
            raise AssertionError("PS5 build must define PS5_NATIVE_BUILD=1")
        inc = [
            "-I", str(ROOT / "menu-test/hostinc"),
            "-I", str(ROOT / "herc-src/port/launcher_native"),
            "-I", str(PARTS / "include"),
            "-I", str(PARTS / "src"),
            "-I", str(PARTS / "third_party"),
            "-I", str(ROOT / "herc-src/port/psxrecomp/recompiler/include"),
            "-I", str(ROOT / "herc-src/port/psxrecomp/recompiler/lib/toml11"),
            "-I", str(ROOT / "ps5port"),
            "-I", str(ROOT / "ps5port/include"),
        ]
        # Disable only the static launcher/menu registration so unused hook
        # entry points (disc art loader) are not needed by this focused test.
        src = LAUNCHER.read_text()
        src = src.replace("        psx_game_launcher_register(&launcher_main);\n",
                          "        // host test: launcher_main not registered\n", 1)
        src = src.replace("        psx_game_menu_register(&ingame::kHooks);\n",
                          "        // host test: menu hooks not registered\n", 1)
        combined = tmp / "hl_mode_test.cpp"
        combined.write_text(src + '\n#include "' + str(HARNESS) + '"\n')

        sdl_stub = tmp / "sdl_stubs.o"
        run(["gcc", "-c", str(ROOT / "menu-test/hosttest/sdl_stubs.S"), "-o", sdl_stub])
        common = [
            ROOT / "herc-src/port/launcher_native/hl_data.cpp",
            ROOT / "ps5port/overrides/texture_image_decode.cpp",
            ROOT / "tests/stb_impl.c",
            ROOT / "herc-src/port/psxrecomp/runtime/src/disc_path.cpp",
            ROOT / "herc-src/port/psxrecomp/runtime/src/iso_reader.cpp",
            ROOT / "herc-src/port/psxrecomp/runtime/src/cue_sheet.cpp",
            ROOT / "herc-src/port/psxrecomp/runtime/src/herc_texture_archive.cpp",
            ROOT / "herc-src/port/psxrecomp/runtime/src/crc32.c",
            ROOT / "ps5port/chd_stub.c",
            ROOT / "ps5port/herc_telemetry.c",
        ]
        common_objs = []
        for i, p in enumerate(common):
            obj = tmp / f"common_{i}.o"
            is_cxx = p.suffix == ".cpp"
            cmd = ["g++" if is_cxx else "gcc", "-O2", "-ffunction-sections", "-fdata-sections"]
            if is_cxx:
                cmd += ["-std=gnu++17"]
            cmd += [*inc, "-c", str(p), "-o", str(obj)]
            run(cmd)
            common_objs.append(obj)

        for mode, define in (("desktop", []), ("ps5", ["-DPS5_NATIVE_BUILD=1"])):
            obj = tmp / f"mode_{mode}.o"
            run(["g++", "-std=gnu++17", "-O2", "-ffunction-sections", "-fdata-sections",
                 '-DHERCULES_GAME_ID="SCES-00891"', *define, *inc,
                 "-c", str(combined), "-o", str(obj)])
            exe = tmp / f"test_mode_{mode}"
            run(["g++", "-O2", "-Wl,--gc-sections", str(obj), *map(str, common_objs),
                 str(sdl_stub), "-pthread", "-o", str(exe)])
            out = run([exe, tmp / f"run-{mode}"])
            expected = "PASS PS5_NATIVE_BUILD:" if mode == "ps5" else "PASS desktop:"
            if expected not in out:
                raise AssertionError(f"{mode}: missing {expected!r} in {out!r}")
            print(out.strip())
        print("PASS: PS5 hides Window/Fullscreen row; desktop unchanged; settings format preserved")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
