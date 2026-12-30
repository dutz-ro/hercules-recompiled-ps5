#!/usr/bin/env python3
"""Reproduce the mounted rofix after-run config locally (read-only app tree).

Covers: no throw on read-only view, packaged after-run resolver selection,
explicit Original stays off, HD vs CARTOON distinct decoded assets, >2 GiB
archive read + direct telemetry.
"""
from __future__ import annotations
import hashlib, os, shutil, stat, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FIX = ROOT / "tests" / "fixtures"
ARCHIVE = Path(os.environ.get("HERC_TEST_H3P", ROOT / "archive-pack" / "SCES-00891.h3p"))

def run(cmd, env=None):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env)
    if p.returncode != 0:
        raise AssertionError(f"cmd={cmd} rc={p.returncode}\nSTDOUT:\n{p.stdout}\nSTDERR:\n{p.stderr}")
    return p.stdout

def hash_tree(root: Path):
    rows = []
    for base, dirs, files in os.walk(root):
        dirs.sort(); files.sort()
        for d in dirs:
            p = Path(base) / d
            st = p.lstat()
            rows.append(("d", str(p.relative_to(root)), stat.S_IMODE(st.st_mode)))
        for f in files:
            p = Path(base) / f
            st = p.lstat()
            if p.is_symlink():
                rows.append(("l", str(p.relative_to(root)), os.readlink(p)))
            else:
                rows.append(("f", str(p.relative_to(root)), stat.S_IMODE(st.st_mode),
                             hashlib.sha256(p.read_bytes()).hexdigest()))
    return rows

def chmod_tree(root: Path, dmode: int, fmode: int):
    for base, dirs, files in os.walk(root):
        os.chmod(base, dmode)
        for d in dirs:
            p = Path(base) / d
            if not p.is_symlink(): os.chmod(p, dmode)
        for f in files:
            p = Path(base) / f
            if not p.is_symlink(): os.chmod(p, fmode)

def build_host(tmp: Path):
    inc = ["-I", str(ROOT / "herc-src/port/psxrecomp/runtime/include"),
           "-I", str(ROOT / "herc-src/port/psxrecomp/runtime/src"),
           "-I", str(ROOT / "herc-src/port/psxrecomp/runtime/third_party"),
           "-I", str(ROOT / "herc-src/port/psxrecomp/recompiler/include"),
           "-I", str(ROOT / "herc-src/port/psxrecomp/recompiler/lib/toml11"),
           "-I", str(ROOT / "ps5port"), "-I", str(ROOT / "ps5port/include")]
    src = ROOT / "herc-src/port/psxrecomp/runtime/src"
    o = {}
    def cc(name, path, cxx=False, extra=()):
        obj = tmp / (name + ".o")
        cmd = [("g++" if cxx else "gcc"), "-O2", *inc, *extra, "-c", str(path), "-o", str(obj)]
        run(cmd); o[name] = obj
    cc("stb", ROOT / "tests/stb_impl.c")
    cc("tel", ROOT / "ps5port/herc_telemetry.c")
    cc("decode", ROOT / "ps5port/overrides/texture_image_decode.cpp", True)
    cc("archive", src / "herc_texture_archive.cpp", True, ["-std=gnu++17"])
    cc("duck", src / "duckstation_texture_pack.cpp", True, ["-std=gnu++17"])
    cc("hdpack", src / "hd_texture_pack.cpp", True, ["-std=gnu++17"])
    cc("gpu_hd", src / "gpu_hd_textures.cpp", True, ["-std=gnu++17"])
    cc("crc32", src / "crc32.c")
    cc("sha", src / "psx_sha256.c")
    cc("mod_pkg", src / "mod_packages.cpp", True, ["-std=gnu++17"])
    cc("mod_media", src / "mod_media.cpp", True, ["-std=gnu++17"])
    cc("iso", src / "iso_reader.cpp", True, ["-std=gnu++17"])
    cc("cue", src / "cue_sheet.cpp", True, ["-std=gnu++17"])
    cc("chd", ROOT / "ps5port/chd_stub.c")
    common_libs = [o["archive"], o["duck"], o["decode"], o["stb"], o["tel"]]
    def exe(name, srcpath, objs, cxx=True):
        outp = tmp / name
        cc(name + "_src", srcpath, cxx, ["-std=gnu++17"] if cxx else [])
        run([("g++" if cxx else "gcc"), "-O2", str(o[name + "_src"]), *map(str, objs), "-pthread", "-o", str(outp)])
        return outp
    view = exe("test_view_ro", ROOT / "tests/test_view_ro.cpp", common_libs)
    hd_ro = exe("test_hd_ro", ROOT / "tests/test_hd_ro.cpp",
                [o["gpu_hd"], o["hdpack"], *common_libs])
    assets = exe("test_hd_assets", ROOT / "tests/test_hd_assets.cpp", common_libs)
    level = exe("test_level_worker", ROOT / "tests/test_level_worker.cpp", common_libs)
    config = exe("test_ro_config", ROOT / "tests/test_ro_config.cpp",
                 [o["mod_pkg"], o["mod_media"], o["iso"], o["cue"], o["crc32"], o["sha"], o["chd"]])
    return (view, hd_ro, assets, level, config, o, inc)

def build_host_menu(tmp: Path, o, inc):
    menu_inc = ["-I", str(ROOT / "menu-test/hostinc"), "-I", str(ROOT / "herc-src/port/launcher_native"), *inc]
    src = ROOT / "herc-src/port/launcher_native"
    hl = tmp / "hl_launcher_host.cpp"
    txt = (src / "hl_launcher.cpp").read_text().replace(
        "        psx_game_launcher_register(&launcher_main);\n",
        "        // host test: launcher_main not registered\n", 1)
    hl.write_text(txt)
    def cxx(name, path, extra=()):
        obj = tmp / (name + ".o")
        run(["g++", "-std=gnu++17", "-O2", "-ffunction-sections", "-fdata-sections",
             *extra, *menu_inc, "-c", str(path), "-o", str(obj)])
        return obj
    hlo = cxx("hl_launcher_host", hl, ['-DHERCULES_GAME_ID="SCES-00891"'])
    hdo = cxx("hl_data", src / "hl_data.cpp")
    tmo = cxx("menu_test_main", ROOT / "menu-test/hosttest/test_main.cpp")
    dpo = cxx("disc_path", ROOT / "herc-src/port/psxrecomp/runtime/src/disc_path.cpp")
    old_stub = ROOT / "menu-test/hosttest/sdl_stubs.o"
    if not old_stub.exists():
        old_stub = tmp / "sdl_stubs.o"
        run(["gcc", "-c", str(ROOT / "menu-test/hosttest/sdl_stubs.S"), "-o", str(old_stub)])
    out = tmp / "test_archive_menu"
    run(["g++", "-O2", "-Wl,--gc-sections", str(hlo), str(hdo), str(tmo), str(dpo),
         str(o["archive"]), str(o["decode"]), str(o["stb"]), str(o["tel"]),
         str(o["iso"]), str(o["cue"]), str(o["chd"]), str(old_stub),
         "-pthread", "-o", str(out)])
    return out

def main():
    work = ROOT / "work-test" / "ro-hd-config"
    work.mkdir(parents=True, exist_ok=True)
    if not ARCHIVE.is_file():
        raise SystemExit(f"SKIP/OPTIONAL: missing authorized H3P test archive {ARCHIVE}\n"
                         "Set HERC_TEST_H3P to a verified SCES-00891.h3p built from the user's HD pack.")
    tmp = Path(tempfile.mkdtemp(prefix="rohd-", dir=work))
    try:
        view, hd_ro, assets, level, config, objs, inc = build_host(tmp)
        app = tmp / "app0"; data = tmp / "download0"
        shutil.copytree(FIX / "image", app, symlinks=True)
        shutil.copytree(FIX / "postrun-download0", data, symlinks=True)
        pack = app / "mods/texture-packs/SCES-00891"
        pack.mkdir(parents=True)
        os.symlink(ARCHIVE, pack / "SCES-00891.h3p")
        view_dir = app / "mods/texture-packs/SCES-00891.view-sprites+levels+hud-redraw"
        layers = (view_dir / "layers.txt").read_text().replace("/app0", str(app))
        (view_dir / "layers.txt").write_text(layers)
        # actual post-run data root: rewrite container-absolute roots to our simulation
        dstate = data / "mods/state.toml"
        dstate.write_text(dstate.read_text().replace("/app0", str(app)).replace("/download0", str(data)))
        # post-run runtime also created these empty dirs from the default pack path
        (data / "mods/texture-packs/SCES-00891/replacements").mkdir(parents=True, exist_ok=True)
        (data / "mods/texture-packs/SCES-00891/dumps").mkdir(parents=True, exist_ok=True)
        chmod_tree(app, 0o555, 0o444)
        before = hash_tree(app)

        # 1) normal direct runtime pack root (packaged view) on read-only app0
        p = run([hd_ro, "configure", view_dir])
        assert "configure ok=1 active=1 repl=1 count=273501" in p, p
        p = run([view, view_dir])
        assert "replacements=273501 ambiguous=0 ignored=0 diag=" in p, p
        p = run([hd_ro, "off"])
        assert "off active=0 repl=0" in p, p
        # relative base/add layer paths resolve the same archive view
        rel_view = data / "mods/texture-packs/SCES-00891.view-relative-redraw"
        (rel_view / "dumps").mkdir(parents=True)
        rel_base = os.path.relpath(pack, rel_view)
        lines = ["# relative layer test", f"base {rel_base}"]
        for h in ("SD1/S1_1", "SD1/S1_4", "SD3/S3_1", "SD4/S4_1", "SD4/S4_5", "SD4/S4_8", "SD4/S4_15", "SD1/S1_77"):
            lines.append(f"skip sprites/{h}")
            lines.append(f"add {os.path.relpath(pack / 'variants/hero-redraw' / h, rel_view)}")
        (rel_view / "layers.txt").write_text("\n".join(lines) + "\n")
        o = run([hd_ro, "configure", rel_view])
        assert "configure ok=1 active=1 repl=1 count=273501" in o, o

        # 2) HD vs CARTOON distinct matched assets + >2GiB archive tail + telemetry
        tel = tmp / "assets.telemetry.log"
        p = run([assets, pack, view_dir], env=dict(os.environ, HERC_TEST_TEL=str(tel)))
        lines = p.splitlines()
        hd_hash = next(l.split("hash=")[1] for l in lines if l.startswith("hd decoded"))
        rd_hash = next(l.split("hash=")[1] for l in lines if l.startswith("cartoon decoded"))
        assert hd_hash != rd_hash, (hd_hash, rd_hash)
        tail_off = int(next(l for l in lines if l.startswith("tail_archive_entry")).split("offset=")[1].split()[0])
        assert tail_off > 2**31, tail_off
        tlog = tel.read_text()
        assert "tag=hd_decode ok=1" in tlog and "arch=1" in tlog, tlog
        assert "tag=archive_read_hi ok=1" in tlog and f"off={tail_off}" in tlog, tlog

        # 2b) full 2849 level-PNG archive path/CRC + worker decode + sync gate
        tel_lv = tmp / "levels.telemetry.log"
        p = run([level, view_dir], env=dict(os.environ, HERC_TEST_TEL=str(tel_lv)))
        assert "derived_levels_over_sync=2849 min=98309 max=2091424" in p, p
        assert "archive_full_levels read_ok=2849/2849 png_sig=2849" in p, p
        assert "sync_small_ok" in p and "sync_skip entry=" in p, p
        assert "worker_failed_entry_ok" in p and "worker_boundary_ok" in p, p
        assert p.count("worker_level_ok") >= 9, p
        lvlog = tel_lv.read_text()
        assert "tag=hd_sync_skip" in lvlog, lvlog
        assert "tag=hd_worker_ok" in lvlog, lvlog
        assert "tag=hd_decode_fail" not in lvlog, lvlog
        assert "tag=hd_worker_fail" not in lvlog, lvlog

        # 3) resolver from actual after-run state vs packaged defaults and explicit Original
        p = run([config, app / "mods", data / "mods", view_dir, data / "mods/texture-packs/SCES-00891", "SCES-00891"])
        assert "PASS: actual after-run resolver selection + explicit Original" in p, p

        # 4) in-game menu / launcher entry point on read-only app0 + writable data
        app2 = tmp / "menu_app0"; data2 = tmp / "menu_download0"; out2 = tmp / "menu_out"
        shutil.copytree(FIX / "image", app2, symlinks=True)
        shutil.copytree(FIX / "postrun-download0", data2, symlinks=True)
        out2.mkdir()
        mp = app2 / "mods/texture-packs/SCES-00891"; mp.mkdir(parents=True)
        os.symlink(ARCHIVE, mp / "SCES-00891.h3p")
        mv = app2 / "mods/texture-packs/SCES-00891.view-sprites+levels+hud-redraw"
        (mv / "layers.txt").write_text((mv / "layers.txt").read_text().replace("/app0", str(app2)))
        dstate2 = data2 / "mods/state.toml"
        dstate2.write_text(dstate2.read_text().replace("/app0", str(app2)).replace("/download0", str(data2)))
        disc = app2 / "disc"; disc.mkdir()
        # Optional authorized PS1 disc inputs (never committed): dir via HERC_TEST_DISC_DIR.
        herc = Path(os.environ.get("HERC_TEST_DISC_DIR", ROOT / "disc-input"))
        cue = "Disney's Action Game featuring Hercules (Europe).cue"
        binf = "Disney's Action Game featuring Hercules (Europe).bin"
        have_disc = (herc / cue).exists() and (herc / binf).exists()
        if have_disc:
            os.symlink(herc / cue, disc / cue); os.symlink(herc / binf, disc / binf)
        if not have_disc:
            print("SKIP: in-game menu sub-test needs the authorized SCES-00891 .cue/.bin under HERC_TEST_DISC_DIR")
        else:
            chmod_tree(app2, 0o555, 0o444)
            before2 = hash_tree(app2)
            menu_bin = build_host_menu(tmp, objs, inc)
            env = dict(os.environ, HERC_TEST_HOME=str(app2), PSX_DATA_DIR=str(data2), HERC_TEST_GFX="1")
            p = run([menu_bin, out2], env=env)
            packs = [l.split("set_hd_pack=", 1)[1] for l in p.splitlines() if l.startswith("set_hd_pack=")]
            assert len(packs) == 4, packs
            assert packs[0] == str(mp), packs
            assert packs[1] == str(data2 / "mods/texture-packs/SCES-00891.view-levels+hud"), packs
            assert packs[2] == str(data2 / "mods/texture-packs/SCES-00891.view-hud"), packs
            assert packs[3] == "", packs
            for rel, want in (("SCES-00891.view-levels+hud", 7704), ("SCES-00891.view-hud", 1932)):
                vp = data2 / "mods/texture-packs" / rel
                assert (vp / "layers.txt").is_file(), vp
                assert f"base {mp}" in (vp / "layers.txt").read_text()
                o = run([hd_ro, "configure", vp])
                assert f"configure ok=1 active=1 repl=1 count={want}" in o, o
            after2 = hash_tree(app2)
            assert before2 == after2, "read-only menu app tree changed"

        after = hash_tree(app)
        assert before == after, "read-only app tree changed"
        print("PASS: read-only actual after-run config loads HD+CARTOON, resolver, >2GiB telemetry")
    finally:
        chmod_tree(tmp, 0o755, 0o644)
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    main()
