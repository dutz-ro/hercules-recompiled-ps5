#!/usr/bin/env python3
"""Release default: the visible FPS OSD is OFF unless explicitly opted in.

Traces the real path:
  herc_ps5_main.c (no forced PSX_FPS_TELEMETRY)
    -> runtime main.cpp fps_telemetry_enabled() (env opt-in, cached)
    -> per-second status string -> host_osd_set_status(osd)
    -> host_osd.c (PSX_HOST_OSD_VISUAL=1) rasterizes status text
    -> gpu_vk_renderer.c vk_osd_blit()/vk_osd_copy_rect() copies it onto the
       swapchain before present.
Also runs the real herc_ps5_main.c startup harness to prove that the default
environment leaves PSX_FPS_TELEMETRY unset and that an explicit PSX_FPS_TELEMETRY
value from the caller is preserved rather than overwritten.
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PORT = ROOT / "ps5port"
RT = ROOT / "herc-src/port/psxrecomp/runtime"


def run(cmd, env=None):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env)
    if p.returncode != 0:
        raise AssertionError(f"cmd {cmd} rc={p.returncode}\nSTDOUT:\n{p.stdout}\nSTDERR:\n{p.stderr}")
    return p


def check_visible_osd_sources():
    main_c = (PORT / "herc_ps5_main.c").read_text()
    assert 'setenv("PSX_FPS_TELEMETRY"' not in main_c, "herc_ps5_main.c must not force PSX_FPS_TELEMETRY"
    assert 'putenv' not in main_c

    runtime_main = (RT / "src/main.cpp").read_text()
    for needle in (
        'std::getenv("PSX_FPS_TELEMETRY")',
        "s_fps_telemetry_enabled = (e && e[0] && e[0] != '0') ? 1 : 0;",
        "if (fps_telemetry_enabled() && !psx_netplay_in_load_barrier()) {",
        "host_osd_set_status(osd);",
        "static void fps_telemetry_toggle(void)",
        "host_osd_set_status(NULL);",
        "fps_telemetry_toggle();",
    ):
        assert needle in runtime_main, f"runtime FPS opt-in/OSD path changed: missing {needle!r}"
    # The visible OSD call must sit inside the opt-in block (between the block
    # start and the periodic [FPS] stderr line), not outside it.
    blk = runtime_main.index("if (fps_telemetry_enabled() && !psx_netplay_in_load_barrier()) {")
    osd_pos = runtime_main.index("host_osd_set_status(osd);", blk)
    log_pos = runtime_main.index('[FPS] game: %.1f fps', blk)
    assert blk < osd_pos < log_pos, "visible status OSD is not inside the FPS opt-in block"

    osd = (RT / "src/host_osd.c").read_text()
    for needle in ("void host_osd_set_status(const char *msg)", "s_status_active = 1;", "int host_osd_image("):
        assert needle in osd, f"host_osd.c status path changed: missing {needle!r}"

    vk = (RT / "src/gpu_vk_renderer.c").read_text()
    for needle in ("static void vk_osd_blit(", "host_osd_image(&text_px", "vk_osd_copy_rect(", "vk_osd_blit(cb, sc, img_idx);"):
        assert needle in vk, f"Vulkan OSD path changed: missing {needle!r}"

    build_py = (PORT / "build_ps5.py").read_text()
    assert '"PSX_HOST_OSD_VISUAL=1"' in build_py, "PS5 build must compile the visible host OSD path"

    # Upstream guard that title/stderr telemetry stays opt-in.
    run([sys.executable, RT / "tests/test_fps_telemetry_opt_in.py"])


def compile_startup_harness(tmp: Path) -> Path:
    app = tmp / "app"
    data = tmp / "download"
    app.mkdir()
    data.mkdir()
    os.chmod(app, 0o555)  # read-only /app0 -> writable data dir is tmp/download
    main_obj = tmp / "herc_ps5_main.o"
    stub_obj = tmp / "fps_env_stub.o"
    out = tmp / "test_fps_env"
    run(["gcc", "-std=gnu11", "-O2", "-Dmain=herc_ps5_entry_main",
         f'-DHERC_PS5_DEFAULT_APP_DIR="{app}"', f'-DHERC_PS5_DEFAULT_DATA_DIR="{data}"',
         "-I", PORT / "include", "-I", PORT, "-c", PORT / "herc_ps5_main.c", "-o", main_obj])
    run(["g++", "-std=gnu++17", "-O2", "-I", PORT / "include", "-I", PORT,
         "-c", ROOT / "tests/fps_env_stub.cpp", "-o", stub_obj])
    run(["g++", "-O2", main_obj, stub_obj, PORT / "herc_ps5_storage.c", PORT / "herc_telemetry.c", "-o", out])
    return out


def run_case(binary: Path, tmp: Path, fps_env):
    data = tmp / "download"
    log = data / "psxrecomp.log"
    if log.exists():
        log.unlink()
    env = dict(os.environ)
    env.pop("PSX_FPS_TELEMETRY", None)
    if fps_env is not None:
        env["PSX_FPS_TELEMETRY"] = fps_env
    run([binary], env=env)
    return log.read_text()


def main():
    check_visible_osd_sources()
    tmp = Path(tempfile.mkdtemp(prefix="fps-default-"))
    try:
        binary = compile_startup_harness(tmp)
        log = run_case(binary, tmp, None)
        assert "FPS_ENV=<unset>" in log, log
        assert "FPS readout" not in log, log
        log2 = run_case(binary, tmp, "1")
        assert "FPS_ENV=1" in log2, log2
        log3 = run_case(binary, tmp, "0")
        assert "FPS_ENV=0" in log3, log3
        print("PASS: FPS OSD defaults OFF via PSX_FPS_TELEMETRY; opt-in preserved; visible OSD path intact")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
