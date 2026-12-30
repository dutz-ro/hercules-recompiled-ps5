#!/usr/bin/env python3
"""Host tests for the H3P builder/verifier/runtime corrupt-input rejection."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "herc-src/decomp/tools/hd_pack_archive.py"
REJECT = Path(os.environ.get("HERC_TEST_ARCHIVE_REJECT", ROOT / "build-host" / "test_archive_reject"))
sys.path.insert(0, str(TOOL.parent))
import hd_pack_archive as h3  # noqa: E402


def run(cmd, expect=0):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if expect is not None and p.returncode != expect:
        raise AssertionError(f"cmd {cmd} rc={p.returncode} expect={expect}\n{p.stdout}\n{p.stderr}")
    return p


def make_fixture(root: Path):
    src = root / "src"
    (src / "replacements" / "sprites" / "SD1" / "S1_1").mkdir(parents=True)
    (src / "replacements" / "hud").mkdir(parents=True)
    (src / "variants" / "hero-redraw" / "SD1" / "S1_1").mkdir(parents=True)
    (src / "variants" / "hero-redraw" / "launcher" / "SD4" / "S4_5").mkdir(parents=True)
    (src / "config.yaml").write_bytes(b"MaxVRAMWriteSplits: 64\n")
    (src / "cartoon-release.json").write_bytes(b'{"sha256":"abc"}\n')
    payloads = {
        "replacements/sprites/SD1/S1_1/texupload-C16-0000000000000001-4x2-0-0-4x2.png":
            b"\x89PNG\r\n\x1a\n" + os.urandom(257) + b"END1",
        "replacements/hud/texpage-P4-0000000000000002-0000000000000003-64x256-0-0-4x1-P0-15.png":
            b"\x89PNG\r\n\x1a\n" + os.urandom(111) + b"END2",
        "variants/hero-redraw/SD1/S1_1/texupload-P8-0000000000000004-0000000000000005-16x24-0-0-32x24-P0-248.png":
            b"\x89PNG\r\n\x1a\n" + os.urandom(701) + b"END3",
        "variants/hero-redraw/launcher/SD4/S4_5/f0001.png":
            b"\x89PNG\r\n\x1a\n" + os.urandom(333) + b"END4",
    }
    for rel, data in payloads.items():
        (src / rel).write_bytes(data)
    return src, payloads


def rebuild_header_index(entries, path_table: bytes, payload: bytes = b"", *,
                         payload_offset=None, flags=0, entry_flags=0, reserved_entry=0):
    """Write a structurally valid archive with caller-supplied entry table rows
    so negative tests reach deep validation rather than only the header CRC."""
    entry_table = bytearray(len(entries) * 32)
    for i, (path_off, crc, off, size, plen) in enumerate(entries):
        struct.pack_into("<IIQQHHI", entry_table, i * 32, path_off, crc, off, size, plen,
                         entry_flags, reserved_entry)
    if payload_offset is None:
        payload_offset = h3.align_up(128 + len(path_table) + len(entry_table), 4096)
    file_size = payload_offset + len(payload)
    idx_crc = zlib.crc32(entry_table, zlib.crc32(path_table)) & 0xFFFFFFFF
    hdr = bytearray(struct.pack(
        "<8sIIQQQQQQQQQIIQQQQ", h3.MAGIC, 1, 128, file_size, flags, len(entries),
        128, len(path_table), 128 + len(path_table), len(entry_table),
        payload_offset, len(payload), 0, idx_crc, 0, 0, 0, 0))
    struct.pack_into("<I", hdr, 88, zlib.crc32(hdr) & 0xFFFFFFFF)
    head = bytes(hdr) + path_table + bytes(entry_table)
    assert len(head) <= payload_offset
    return head + b"\0" * (payload_offset - len(head)) + payload

def main():
    tmp = Path(tempfile.mkdtemp(prefix="h3p-test-"))
    try:
        src, payloads = make_fixture(tmp)
        good = tmp / "good.h3p"
        r = run([sys.executable, TOOL, "build", "--source", src, "--output", good])
        info = run([sys.executable, TOOL, "info", good])
        assert '"entries": %d' % (len(payloads) + 2) in info.stdout
        run([sys.executable, TOOL, "verify", good, "--payloads"])
        # deterministic build
        good2 = tmp / "good2.h3p"
        run([sys.executable, TOOL, "build", "--source", src, "--output", good2])
        assert good.read_bytes() == good2.read_bytes(), "deterministic archive output"
        # list prefix + read exact payloads
        listed = run([sys.executable, TOOL, "list", good, "--prefix", "variants/hero-redraw"]).stdout.splitlines()
        assert len(listed) == 2 and all("\tvariants/hero-redraw/" in line for line in listed)
        for rel, expected in payloads.items():
            out = tmp / ("read-" + Path(rel).name)
            run([sys.executable, TOOL, "read", good, rel, out])
            assert out.read_bytes() == expected, f"read mismatch {rel}"
        # deterministic source zip with stored entries and duplicate rejection
        import zipfile
        zpath = tmp / "src.zip"
        with zipfile.ZipFile(zpath, "w", zipfile.ZIP_STORED) as z:
            for rel, data in payloads.items():
                z.writestr(rel, data)
            z.writestr("config.yaml", (src / "config.yaml").read_bytes())
        zout = tmp / "fromzip.h3p"
        run([sys.executable, TOOL, "build", "--source", zpath, "--output", zout])
        run([sys.executable, TOOL, "verify", zout, "--payloads"])
        with zipfile.ZipFile(tmp / "dup.zip", "w") as z:
            z.writestr("config.yaml", b"x")
            z.writestr("config.yaml", b"y")
        run([sys.executable, TOOL, "build", "--source", tmp / "dup.zip", "--output", tmp / "bad.h3p"], expect=1)
        with zipfile.ZipFile(tmp / "unsafe.zip", "w") as z:
            z.writestr("../escape.png", b"x")
        run([sys.executable, TOOL, "build", "--source", tmp / "unsafe.zip", "--output", tmp / "bad2.h3p"], expect=1)

        # Verify/read must reject corrupt archives.
        good_bytes = good.read_bytes()
        parsed = h3.Parsed(good)
        # 1 bad magic
        bad = bytearray(good_bytes); bad[0] ^= 1; p = tmp / "bad-magic.h3p"; p.write_bytes(bad)
        run([sys.executable, TOOL, "verify", p], expect=1)
        run([REJECT, p])
        # 2 truncated
        p = tmp / "truncated.h3p"; p.write_bytes(good_bytes[:-10])
        run([sys.executable, TOOL, "verify", p], expect=1)
        run([REJECT, p])
        # 3 header CRC flip in reserved area
        bad = bytearray(good_bytes); bad[100] ^= 1; p = tmp / "header-crc.h3p"; p.write_bytes(bad)
        run([sys.executable, TOOL, "verify", p], expect=1)
        run([REJECT, p])
        # 4 index CRC flip path table byte
        bad = bytearray(good_bytes); bad[128 + 1] ^= 1; p = tmp / "index-crc.h3p"; p.write_bytes(bad)
        run([sys.executable, TOOL, "verify", p], expect=1)
        run([REJECT, p])
        # 5 payload CRC flip payload byte
        off = parsed.entries[0][2]
        bad = bytearray(good_bytes); bad[off] ^= 1; p = tmp / "payload-crc.h3p"; p.write_bytes(bad)
        run([sys.executable, TOOL, "verify", p])  # index-only verify accepts; --payloads fails
        run([sys.executable, TOOL, "verify", p, "--payloads"], expect=1)
        run([sys.executable, TOOL, "read", p, parsed.entries[0][0], tmp / "nope"], expect=1)
        run([REJECT, p, "--read-fail"])  # startup open is index-only; bounded read verifies CRC
        # 6 crafted structural negatives with valid header/index CRCs
        paths = [e[0].encode() for e in parsed.entries]
        pt = b"".join(x + b"\0" for x in paths)
        poff = h3.align_up(128 + len(pt) + len(paths) * 32, 4096)
        poffs = []
        o = 0
        for x in paths:
            poffs.append(o); o += len(x) + 1
        payload = b"".join(good_bytes[e[2]:e[2] + e[3]] for e in parsed.entries)
        entries = []
        cur = poff
        for i, (rel, crc, oldoff, size) in enumerate(parsed.entries):
            entries.append((poffs[i], crc, cur, size, len(paths[i])))
            cur += size
        base = None
        valid = rebuild_header_index(entries, pt, payload, payload_offset=poff)
        p = tmp / "crafted-valid.h3p"; p.write_bytes(valid)
        run([sys.executable, TOOL, "verify", p, "--payloads"])
        run([REJECT, p, "--expect-open"])

        crafted = {}
        # overlap: second entry data overlaps first
        e2 = list(entries); e2[1] = (e2[1][0], e2[1][1], e2[0][2], e2[1][3], e2[1][4])
        crafted["overlap"] = rebuild_header_index(e2, pt, payload, payload_offset=poff)
        # out of bounds
        e3 = list(entries); e3[0] = (e3[0][0], e3[0][1], poff + len(payload) - 1, e3[0][3], e3[0][4])
        crafted["oob"] = rebuild_header_index(e3, pt, payload, payload_offset=poff)
        # unsorted / duplicate paths: swap entries order
        e4 = [entries[1], entries[0]] + entries[2:]
        crafted["unsorted"] = rebuild_header_index(e4, pt, payload, payload_offset=poff)
        # reserved entry field nonzero
        crafted["reserved"] = rebuild_header_index(entries, pt, payload, payload_offset=poff,
                                                   reserved_entry=1)
        # unaligned payload offset
        crafted["unaligned"] = rebuild_header_index(entries, pt, payload, payload_offset=poff + 1)
        # bad flags
        crafted["flags"] = rebuild_header_index(entries, pt, payload, payload_offset=poff, flags=1)
        # unsafe path ../evil with valid CRC and index
        badpaths = b"../evil\0"
        p0 = h3.align_up(128 + len(badpaths) + 32, 4096)
        crafted["unsafe"] = rebuild_header_index([(0, 0, p0, 0, 7)], badpaths, payload_offset=p0)
        # path table unterminated
        rawbad = b"12345678X"
        p1 = h3.align_up(128 + len(rawbad) + 32, 4096)
        crafted["unterminated"] = rebuild_header_index([(0, 0, p1, 0, 8)], rawbad, payload_offset=p1)
        for name, data in crafted.items():
            p = tmp / f"crafted-{name}.h3p"
            p.write_bytes(data)
            run([sys.executable, TOOL, "verify", p], expect=1)
            pr = run([REJECT, p])
            assert pr.returncode == 0, f"runtime accepted corrupt {name}: {pr.stdout} {pr.stderr}"
            print(f"corrupt rejected {name}: {pr.stdout.strip()}")
        print("PASS: H3P builder/verifier/corrupt-rejection tests")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
