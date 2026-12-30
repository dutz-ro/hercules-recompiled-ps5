#!/usr/bin/env python3
from pathlib import Path
import subprocess, tempfile, os, shutil
ROOT = Path(__file__).resolve().parent.parent
def main():
    work = ROOT / "work-test"
    work.mkdir(exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="tel-", dir=work))
    try:
        exe = tmp / "test_telemetry"
        subprocess.run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "ps5port"), str(ROOT / "tests/test_telemetry.c"),
                        str(ROOT / "ps5port/herc_telemetry.c"), "-o", str(exe)], check=True)
        out = tmp / "out"; out.mkdir()
        p = subprocess.run([str(exe), str(out)], capture_output=True, text=True)
        assert p.returncode == 0, (p.returncode, p.stdout, p.stderr)
        log = (out / "herc_telemetry.log").read_text()
        assert log.startswith("# herc-telemetry v1\n"), log
        assert "tag=one a=42 b=x" in log, log
        assert "tag=after_close ok=1" in log, log
        assert "tag=disabled" not in log, log
        assert "t_ms=" in log
        print("PASS: direct telemetry writes, return checks, stdio independence")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
if __name__ == "__main__":
    main()
