#!/usr/bin/env python3
"""Off-device read-only /app0 image simulation for Hercules v3 startup/storage."""
from __future__ import annotations
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tests"
PORT = ROOT / "ps5port"


def run(cmd, env=None, expect=0):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env)
    if expect is not None and p.returncode != expect:
        raise AssertionError(f"cmd {cmd} rc={p.returncode} expect={expect}\n{p.stdout}\n{p.stderr}")
    return p


def chmod_tree(root: Path, dir_mode: int, file_mode: int):
    for base, dirs, files in os.walk(root):
        os.chmod(base, dir_mode)
        for f in files:
            os.chmod(Path(base) / f, file_mode)


def seed_app(app: Path):
    (app / "mods").mkdir(parents=True)
    (app / "saves").mkdir(parents=True)
    (app / "cache").mkdir(parents=True)
    files = {
        "settings.toml": b'[video]\nrenderer = "vulkan"\n',
        "launcher.ini": b"hero_style = redraw\nhd_levels = true\n",
        "input.ini": b"[controller]\nenabled = true\n",
        "keybinds.ini": b"cross = X\n",
        "mods/state.toml": b'format_version = 2\n[[package]]\nid = "hercules.hd-sprites"\n',
        "saves/card1.mcd": b"CARD1" * 1024,
    }
    for rel, data in files.items():
        (app / rel).write_bytes(data)
    return files


def build_bins(tmp: Path):
    storage_bin = tmp / "test_storage"
    run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
         TOOLS / "test_storage.c", PORT / "herc_ps5_storage.c", "-o", storage_bin])
    app_inc = ["-I", PORT / "include", "-I", PORT]
    main_obj = tmp / "herc_ps5_main_test.o"
    run(["gcc", "-std=gnu11", "-O2", "-Dmain=herc_ps5_entry_main"] + app_inc +
        ["-c", PORT / "herc_ps5_main.c", "-o", main_obj])
    stub_obj = tmp / "test_main_stub.o"
    run(["g++", "-std=gnu++17", "-O2"] + app_inc + ["-c", TOOLS / "test_main_stub.cpp", "-o", stub_obj])
    main_bin = tmp / "test_herc_ps5_main"
    run(["g++", "-O2", main_obj, stub_obj, PORT / "herc_ps5_storage.c", PORT / "herc_telemetry.c", "-o", main_bin])
    return storage_bin, main_bin


def build_main_for_dirs(tmp: Path, app: Path, data: Path):
    main_obj = tmp / f"herc_ps5_main_{app.name}.o"
    app_inc = ["-I", str(PORT / "include"), "-I", str(PORT)]
    defs = [f'-DHERC_PS5_DEFAULT_APP_DIR="{app}"', f'-DHERC_PS5_DEFAULT_DATA_DIR="{data}"']
    run(["gcc", "-std=gnu11", "-O2", "-Dmain=herc_ps5_entry_main"] + defs + app_inc +
        ["-c", PORT / "herc_ps5_main.c", "-o", main_obj])
    stub_obj = tmp / "test_main_stub.o"
    out = tmp / f"test_main_{app.name}"
    run(["g++", "-O2", main_obj, stub_obj, PORT / "herc_ps5_storage.c", PORT / "herc_telemetry.c", "-o", out])
    return out


def main():
    tmp = Path(tempfile.mkdtemp(prefix="herc-ro-image-"))
    try:
        storage_bin, _ = build_bins(tmp)
        # ---- storage module: read-only app + writable download ----
        app = tmp / "app_ro"; data = tmp / "download"
        app.mkdir(); data.mkdir()
        files = seed_app(app)
        chmod_tree(app, 0o555, 0o444)
        p = run([storage_bin, "check", app, data])
        out = p.stdout
        for expected in [
            "prepared=1 app_writable=0 data_writable=1",
            f"data_dir={data} log={data}/psxrecomp.log log_exists=1 seeded=6 dirs_ok=1",
            f"env_PSX_DATA_DIR={data}", f"env_TMPDIR={data}/cache",
            f"env_XDG_CACHE_HOME={data}/cache", f"env_MESA_SHADER_CACHE_DIR={data}/cache/mesa",
            f"env_PSX_KEYBINDS_INI={data}/keybinds.ini",
        ]:
            assert expected in out, (expected, out)
        for rel in files:
            assert (data / rel).read_bytes() == files[rel], f"seeded mismatch {rel}"
        for rel in ("cache", "cache/mesa", "saves", "mods"):
            assert (data / rel).is_dir(), rel
        # second prepare must not overwrite modified state
        (data / "settings.toml").write_bytes(b'[video]\nrenderer = "changed"\n')
        p = run([storage_bin, "check", app, data])
        assert "seeded=0" in p.stdout and b"changed" in (data / "settings.toml").read_bytes()
        # redirect writes stdout+stderr to download/psxrecomp.log
        p = run([storage_bin, "redirect", app, data])
        log = (data / "psxrecomp.log").read_text()
        assert "STDOUT_MARK redirected=1" in log and "STDERR_MARK" in log, log
        assert not (app / "psxrecomp.log").exists()

        # ---- storage module: writable app keeps legacy /app0 layout ----
        app2 = tmp / "app_rw"; data2 = tmp / "download2"
        app2.mkdir(); data2.mkdir(); seed_app(app2)
        p = run([storage_bin, "check", app2, data2])
        assert "app_writable=1 data_writable=1 data_dir=" + str(app2) in p.stdout
        assert "seeded=0" in p.stdout and f"env_PSX_DATA_DIR={app2}" in p.stdout
        p = run([storage_bin, "redirect", app2, data2])
        assert "STDOUT_MARK" in (app2 / "psxrecomp.log").read_text()
        assert "STDERR_MARK" in (app2 / "psxrecomp.log").read_text()

        # ---- storage module: both read-only -> no crash, valid stdout/stderr ----
        app3 = tmp / "app_ro2"; data3 = tmp / "download_ro"
        app3.mkdir(); data3.mkdir(); seed_app(app3)
        chmod_tree(app3, 0o555, 0o444)
        os.chmod(data3, 0o555)
        p = run([storage_bin, "noredirect", app3, data3])
        assert "STILL_ALIVE redirected=0" in p.stdout and "STILL_ALIVE_ERR" in p.stderr
        assert not (data3 / "psxrecomp.log").exists()

        # ---- actual herc_ps5_main.c with simulated read-only /app0 ----
        app4 = tmp / "image_app"; data4 = tmp / "image_download"
        app4.mkdir(); data4.mkdir(); seed_app(app4)
        chmod_tree(app4, 0o555, 0o444)
        main_bin = build_main_for_dirs(tmp, app4, data4)
        p = run([main_bin], expect=0)
        log4 = (data4 / "psxrecomp.log").read_text()
        assert "main() entered" in log4, log4
        assert f"HERC_MAIN_CALLED argc=2 argv0={app4}/eboot.bin" in log4, log4
        assert f"data={data4} tmp={data4}/cache" in log4, log4
        assert "HERC_STDERR_OK" in log4, log4
        assert "herc_main returned 3" in log4 and "[herc-ps5] exit 3" in log4, log4
        assert not (app4 / "psxrecomp.log").exists()
        tel4 = (data4 / "herc_telemetry.log").read_text()
        for tag in ("tag=boot", "tag=stdio", "tag=phase name=entry",
                    "tag=phase name=runtime_enter", "tag=phase name=runtime_return",
                    "tag=exit"):
            assert tag in tel4, (tag, tel4)
        assert f"data={data4}" in tel4 and "stdio_ok=" in tel4, tel4
        assert not (app4 / "herc_telemetry.log").exists()
        assert (data4 / "settings.toml").read_bytes() == files["settings.toml"]
        assert (data4 / "mods/state.toml").read_bytes() == files["mods/state.toml"]

        # ---- actual herc_ps5_main.c on writable folder keeps old layout ----
        app5 = tmp / "folder_app"; data5 = tmp / "folder_download"
        app5.mkdir(); data5.mkdir(); seed_app(app5)
        main_bin5 = build_main_for_dirs(tmp, app5, data5)
        p = run([main_bin5], expect=0)
        log5 = (app5 / "psxrecomp.log").read_text()
        assert f"data={app5} tmp={app5}/cache" in log5, log5
        assert "HERC_MAIN_CALLED" in log5 and "HERC_STDERR_OK" in log5
        assert not (data5 / "psxrecomp.log").exists()
        assert (app5 / "herc_telemetry.log").is_file()
        assert not (data5 / "herc_telemetry.log").exists()

        # ---- actual herc_ps5_main.c with both dirs read-only does not crash ----
        app6 = tmp / "image_app_ro"; data6 = tmp / "image_data_ro"
        app6.mkdir(); data6.mkdir(); seed_app(app6)
        chmod_tree(app6, 0o555, 0o444); os.chmod(data6, 0o555)
        main_bin6 = build_main_for_dirs(tmp, app6, data6)
        p = run([main_bin6], expect=0)
        assert "main() entered" in p.stdout and "HERC_MAIN_CALLED" in p.stdout, (p.stdout, p.stderr)
        assert "HERC_STDERR_OK" in p.stderr
        assert not (data6 / "psxrecomp.log").exists()
        print("PASS: read-only image storage + herc_ps5_main startup harness")
    finally:
        chmod_tree(tmp, 0o755, 0o644)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
