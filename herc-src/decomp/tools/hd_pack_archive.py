#!/usr/bin/env python3
"""Build, verify and read Hercules v3 H3P texture archives.

H3P v1 is a compact read-only archive of a v2 texture pack's exact files
(raw PNG bytes, full pack-relative paths, config.yaml, variants and launcher
art).  The runtime opens only the immutable index at startup and reads bounded
payloads with positional reads; nothing is extracted.

Format (little-endian):
  0..127   header: magic "HERC3PK\\0", u32 version=1, u32 header_size=128,
           u64 file_size, u64 flags=0, u64 entry_count, u64 path_offset=128,
           u64 path_size, u64 entry_offset, u64 entry_size, u64 payload_offset
           (4096-aligned), u64 payload_size, u32 header_crc32, u32 index_crc32,
           four reserved u64 zero words
  header_crc32 = CRC32 of the 128 header bytes with header_crc32 set to zero
  index_crc32  = CRC32(path_table || entry_table)
  path table   = NUL-terminated paths, strictly sorted by unsigned UTF-8 bytes
  entry table  = 32 bytes each: u32 path_offset, u32 crc32, u64 data_offset,
                 u64 data_size, u16 path_len, u16 flags=0, u32 reserved=0
  payloads     = raw bytes at payload_offset + ...; non-overlapping ranges

CLI:
  hd_pack_archive.py build --source PACK.zip|PACKDIR --output PACK.h3p
  hd_pack_archive.py verify PACK.h3p [--payloads]
  hd_pack_archive.py info PACK.h3p
  hd_pack_archive.py list PACK.h3p [--prefix PREFIX]
  hd_pack_archive.py read PACK.h3p PATH OUTPUT
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path

MAGIC = b"HERC3PK\0"
VERSION = 1
HEADER_SIZE = 128
ENTRY_SIZE = 32
ALIGN = 4096
MAX_ENTRIES = 1_000_000
MAX_PATH_TABLE = 256 * 1024 * 1024
MAX_PATH_LEN = 65535
HEADER_FMT = "<8sIIQQQQQQQQQIIQQQQ"
assert struct.calcsize(HEADER_FMT) == HEADER_SIZE
ENTRY_FMT = "<IIQQHHI"
assert struct.calcsize(ENTRY_FMT) == ENTRY_SIZE


def align_up(value: int, align: int) -> int:
    return (value + align - 1) // align * align


def safe_relative(path: str) -> bytes:
    if not path or path.startswith("/") or path.endswith("/"):
        raise ValueError(f"unsafe path: {path!r}")
    if "\\" in path or "\x00" in path:
        raise ValueError(f"unsafe path: {path!r}")
    for part in path.split("/"):
        if part in ("", ".", ".."):
            raise ValueError(f"unsafe path: {path!r}")
    raw = path.encode("utf-8")
    if len(raw) > MAX_PATH_LEN:
        raise ValueError(f"path too long: {path!r}")
    return raw


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def index_crc(path_table: bytes, entry_table: bytes) -> int:
    return zlib.crc32(entry_table, zlib.crc32(path_table)) & 0xFFFFFFFF


class SourceReader:
    def __init__(self, source: Path):
        self.source = source
        self.zf = None
        self.root = None
        self.files = []          # [(rel, size, Path or ZipInfo)]
        if source.is_dir():
            self.root = source.resolve()
            files = []
            for base, dirs, names in os.walk(self.root, followlinks=False):
                dirs[:] = sorted(d for d in dirs if d not in ("dumps",))
                for name in sorted(names):
                    full = Path(base) / name
                    rel = full.relative_to(self.root).as_posix()
                    if rel in (".scan-cache", "layers.txt") or rel.startswith("dumps/"):
                        continue
                    if full.is_symlink():
                        raise ValueError(f"symbolic link in pack source: {rel}")
                    if not full.is_file():
                        continue
                    files.append((rel, full))
            files.sort(key=lambda item: item[0].encode("utf-8"))
            self.files = [(rel, full.stat().st_size, full) for rel, full in files]
        elif source.is_file() and zipfile.is_zipfile(source):
            self.zf = zipfile.ZipFile(source, "r")
            names = []
            for info in self.zf.infolist():
                if info.is_dir():
                    continue
                safe_relative(info.filename)
                names.append((info.filename, info))
            names.sort(key=lambda item: item[0].encode("utf-8"))
            seen = set()
            for rel, info in names:
                if rel in seen:
                    self.close()
                    raise ValueError(f"duplicate source path: {rel}")
                seen.add(rel)
                if info.flag_bits & 1:
                    self.close()
                    raise ValueError(f"encrypted zip entry unsupported: {rel}")
            self.files = [(rel, info.file_size, info) for rel, info in names]
        else:
            raise ValueError(f"source is neither a pack directory nor a zip: {source}")

    def read(self, rel: str, item) -> bytes:
        if self.zf is not None:
            data = self.zf.read(item)
            if item.file_size is not None and len(data) != item.file_size:
                raise ValueError(f"zip size mismatch: {rel}")
            if item.CRC is not None and (zlib.crc32(data) & 0xFFFFFFFF) != item.CRC:
                raise ValueError(f"zip CRC mismatch: {rel}")
            return data
        return item.read_bytes()

    def close(self):
        if self.zf is not None:
            self.zf.close()
            self.zf = None


def build(source: Path, output: Path) -> dict:
    source = source.resolve()
    output = output.resolve()
    if output == source or (source.is_dir() and output.is_relative_to(source)):
        raise ValueError("output must be outside the pack source directory")
    output.parent.mkdir(parents=True, exist_ok=True)
    tmp = output.with_name(output.name + ".partial")
    reader = SourceReader(source)
    try:
        entries_meta = []
        for rel, size, item in reader.files:
            raw = safe_relative(rel)
            entries_meta.append((rel, raw, item))
        if not entries_meta:
            raise ValueError("source pack is empty")
        if len(entries_meta) > MAX_ENTRIES:
            raise ValueError(f"too many entries: {len(entries_meta)}")
        paths = [raw for _, raw, _ in entries_meta]
        if any(paths[i - 1] >= paths[i] for i in range(1, len(paths))):
            raise ValueError("source paths are not strictly sorted/unique")

        path_table = bytearray()
        path_offsets = []
        for raw in paths:
            path_offsets.append(len(path_table))
            path_table += raw + b"\0"
        if len(path_table) > MAX_PATH_TABLE:
            raise ValueError("path table exceeds limit")
        entry_count = len(entries_meta)
        entry_table_size = entry_count * ENTRY_SIZE
        payload_offset = align_up(HEADER_SIZE + len(path_table) + entry_table_size, ALIGN)

        entries = []
        payload_size = 0
        try:
            with open(tmp, "wb") as out:
                out.truncate(payload_offset)
                out.seek(payload_offset)
                for index, (rel, raw, item) in enumerate(entries_meta):
                    data = reader.read(rel, item)
                    size = len(data)
                    crc = crc32(data)
                    offset = payload_offset + payload_size
                    entries.append((path_offsets[index], crc, offset, size, len(raw)))
                    if data:
                        out.write(data)
                    payload_size += size
                    if index and index % 25000 == 0:
                        print(f"build: {index}/{entry_count} files, {payload_size} payload bytes", flush=True)
                file_size = payload_offset + payload_size
                entry_table = bytearray(entry_table_size)
                for index, (path_off, crc, offset, size, plen) in enumerate(entries):
                    struct.pack_into(ENTRY_FMT, entry_table, index * ENTRY_SIZE,
                                     path_off, crc, offset, size, plen, 0, 0)
                index_crc_value = index_crc(bytes(path_table), bytes(entry_table))
                header = bytearray(struct.pack(
                    HEADER_FMT, MAGIC, VERSION, HEADER_SIZE, file_size, 0, entry_count,
                    HEADER_SIZE, len(path_table),
                    HEADER_SIZE + len(path_table), entry_table_size,
                    payload_offset, payload_size, 0, index_crc_value, 0, 0, 0, 0))
                header_crc_value = crc32(bytes(header))
                struct.pack_into("<I", header, 88, header_crc_value)
                out.seek(0)
                out.write(header)
                out.write(path_table)
                out.write(entry_table)
                out.flush()
                os.fsync(out.fileno())
            os.replace(tmp, output)
        except Exception:
            try:
                tmp.unlink()
            except OSError:
                pass
            raise
    finally:
        reader.close()
    return {
        "path": str(output),
        "size": file_size,
        "sha256": sha256_file(output),
        "entries": entry_count,
        "path_table_size": len(path_table),
        "entry_table_size": entry_table_size,
        "payload_offset": payload_offset,
        "payload_size": payload_size,
    }

def sha256_file(path: Path) -> str:
    import hashlib
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


class Parsed:
    def __init__(self, path: Path, payloads: bool = False):
        self.path = path
        self.file_size = path.stat().st_size
        if self.file_size < HEADER_SIZE:
            raise ValueError("archive is truncated")
        with open(path, "rb") as f:
            header = f.read(HEADER_SIZE)
            (magic, version, header_size, file_size, flags, entry_count,
             path_off, path_size, entry_off, entry_size, payload_off,
             payload_size, header_crc, idx_crc, r0, r1, r2, r3) = struct.unpack(HEADER_FMT, header)
            if magic != MAGIC:
                raise ValueError("bad magic")
            if version != VERSION or header_size != HEADER_SIZE:
                raise ValueError("unsupported header version/size")
            if r0 or r1 or r2 or r3:
                raise ValueError("reserved header fields are non-zero")
            hdr = bytearray(header)
            struct.pack_into("<I", hdr, 88, 0)
            if crc32(bytes(hdr)) != header_crc:
                raise ValueError("header CRC mismatch")
            if flags != 0:
                raise ValueError("unsupported flags")
            if file_size != self.file_size:
                raise ValueError("file size does not match header/stat")
            if entry_count == 0 or entry_count > MAX_ENTRIES:
                raise ValueError("invalid entry count")
            if path_off != HEADER_SIZE or path_size == 0 or path_size > MAX_PATH_TABLE:
                raise ValueError("invalid path table")
            if entry_size != entry_count * ENTRY_SIZE:
                raise ValueError("invalid entry table size")
            if entry_off != path_off + path_size:
                raise ValueError("invalid entry table offset")
            if payload_off < entry_off + entry_size or payload_off % ALIGN:
                raise ValueError("invalid payload offset/alignment")
            if payload_size != self.file_size - payload_off:
                raise ValueError("invalid payload size")
            f.seek(path_off)
            path_table = f.read(path_size)
            entries_bytes = f.read(entry_size)
            if len(path_table) != path_size or len(entries_bytes) != entry_size:
                raise ValueError("truncated index")
            if index_crc(path_table, entries_bytes) != idx_crc:
                raise ValueError("index CRC mismatch")
        self.path_table = path_table
        self.payload_offset = payload_off
        self.payload_size = payload_size
        self.entries = []
        prev = None
        ranges = []
        for i in range(entry_count):
            path_rel, crc, data_off, data_size, plen, flags, reserved = struct.unpack_from(
                ENTRY_FMT, entries_bytes, i * ENTRY_SIZE)
            if flags or reserved:
                raise ValueError("reserved entry fields are non-zero")
            if plen == 0 or path_rel + plen + 1 > path_size or path_table[path_rel + plen] != 0:
                raise ValueError("path entry out of range or unterminated")
            raw = path_table[path_rel:path_rel + plen]
            try:
                rel = raw.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise ValueError("path is not valid UTF-8") from exc
            safe_relative(rel)
            if prev is not None and not (prev < raw):
                raise ValueError("paths are not strictly sorted and unique")
            prev = raw
            if data_off < payload_off or data_size > self.file_size - payload_off or \
               data_off > self.file_size or data_size > self.file_size - data_off:
                raise ValueError(f"payload out of bounds: {rel}")
            if data_size:
                ranges.append((data_off, data_off + data_size))
            self.entries.append((rel, crc, data_off, data_size))
        ranges.sort()
        for i in range(1, len(ranges)):
            if ranges[i][0] < ranges[i - 1][1]:
                raise ValueError("payload ranges overlap")
        if payloads:
            self.verify_payloads()

    def verify_payloads(self):
        with open(self.path, "rb") as f:
            for index, (rel, expected_crc, off, size) in enumerate(self.entries):
                f.seek(off)
                remaining = size
                crc = 0
                while remaining:
                    chunk = f.read(min(1024 * 1024, remaining))
                    if not chunk:
                        raise ValueError(f"short read: {rel}")
                    crc = zlib.crc32(chunk, crc)
                    remaining -= len(chunk)
                if (crc & 0xFFFFFFFF) != expected_crc:
                    raise ValueError(f"payload CRC mismatch: {rel}")
                if index and index % 50000 == 0:
                    print(f"verify: {index}/{len(self.entries)} payloads", flush=True)

    def find(self, rel: str):
        raw = rel.encode("utf-8")
        lo, hi = 0, len(self.entries)
        while lo < hi:
            mid = (lo + hi) // 2
            if self.entries[mid][0].encode("utf-8") < raw:
                lo = mid + 1
            else:
                hi = mid
        if lo < len(self.entries) and self.entries[lo][0] == rel:
            return self.entries[lo]
        return None

    def read(self, rel: str) -> bytes:
        found = self.find(rel)
        if not found:
            raise ValueError(f"path not found: {rel}")
        _, expected_crc, off, size = found
        with open(self.path, "rb") as f:
            f.seek(off)
            data = f.read(size)
        if len(data) != size or (zlib.crc32(data) & 0xFFFFFFFF) != expected_crc:
            raise ValueError(f"payload read/CRC failure: {rel}")
        return data


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="command", required=True)
    b = sub.add_parser("build")
    b.add_argument("--source", required=True, type=Path)
    b.add_argument("--output", required=True, type=Path)
    v = sub.add_parser("verify")
    v.add_argument("archive", type=Path)
    v.add_argument("--payloads", action="store_true")
    i = sub.add_parser("info")
    i.add_argument("archive", type=Path)
    l = sub.add_parser("list")
    l.add_argument("archive", type=Path)
    l.add_argument("--prefix", default="")
    r = sub.add_parser("read")
    r.add_argument("archive", type=Path)
    r.add_argument("path")
    r.add_argument("output", type=Path)
    args = ap.parse_args()
    try:
        if args.command == "build":
            result = build(args.source, args.output)
            print(json.dumps(result, indent=2))
        elif args.command == "verify":
            parsed = Parsed(args.archive, payloads=args.payloads)
            print(json.dumps({
                "ok": True,
                "path": str(args.archive),
                "size": parsed.file_size,
                "sha256": sha256_file(args.archive),
                "entries": len(parsed.entries),
                "payload_bytes": parsed.payload_size,
                "payloads_verified": bool(args.payloads),
            }, indent=2))
        elif args.command == "info":
            parsed = Parsed(args.archive)
            prefixes = {}
            for rel, _, _, _ in parsed.entries:
                parts = rel.split("/")
                key = parts[0] if len(parts) == 1 else "/".join(parts[:2])
                prefixes[key] = prefixes.get(key, 0) + 1
            print(json.dumps({
                "path": str(args.archive),
                "size": parsed.file_size,
                "sha256": sha256_file(args.archive),
                "entries": len(parsed.entries),
                "payload_bytes": parsed.payload_size,
                "prefixes": prefixes,
            }, indent=2, sort_keys=True))
        elif args.command == "list":
            parsed = Parsed(args.archive)
            prefix = args.prefix.rstrip("/")
            for rel, crc, off, size in parsed.entries:
                if prefix and not (rel == prefix or rel.startswith(prefix + "/")):
                    continue
                print(f"{size}\t{crc:08x}\t{off}\t{rel}")
        elif args.command == "read":
            parsed = Parsed(args.archive)
            data = parsed.read(args.path)
            args.output.parent.mkdir(parents=True, exist_ok=True)
            tmp = args.output.with_name(args.output.name + ".partial")
            tmp.write_bytes(data)
            os.replace(tmp, args.output)
        else:
            return 2
    except Exception as exc:
        print(f"hd_pack_archive: error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
