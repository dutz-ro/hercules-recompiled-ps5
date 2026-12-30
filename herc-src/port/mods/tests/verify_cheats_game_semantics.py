#!/usr/bin/env python3
"""Verify the SCES-00891 instruction bytes the cheats backend relies on.

Usage:
    python3 verify_cheats_game_semantics.py /path/to/extracted/disc

The directory must contain the extraction made by
decomp/tools/iso_extract.py: EX/ENGINE1., EX/ENGINE3., EX/TITLE., OV/OV9.
This is a static host check of the original disc program, not a gameplay run.
It checks the exact PAL SCES-00891 instructions and data values documented in
mods/src/hercules_cheats.c; it does not prove emulator/console runtime
behaviour on its own.
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

E1_BASE, E3_BASE, TI_BASE = 0x80038350, 0x80038350, 0x80038350
E1_HDR, E3_HDR, TI_HDR = 0x800, 0x800, 0x800
OV9_BASE = 0x80074A14

# (file, header offset, base, address, expected word, description)
CHECKS = [
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D1C, 0x8382015C,
     "ENGINE1 per-frame active power slot: lb v0,0x15c(gp)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D94, 0x94425074,
     "ENGINE1 per-frame helmet charge: lhu v0,0x5074(v0)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005CF20, 0x34020004,
     "ENGINE1 hit handler loads helmet slot id 4"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005CF24, 0x8383015C,
     "ENGINE1 hit handler reads active power slot"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005CF2C, 0x10620095,
     "ENGINE1 hit handler returns early when helmet slot == 4"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D0E8, 0x30420006,
     "ENGINE1 hit handler native damage-skip check (original flags)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D12C, 0x9442506C,
     "ENGINE1 hit handler reads health 0x506c"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D13C, 0xA422506C,
     "ENGINE1 hit handler stores subtracted health 0x506c"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D284, 0x27BDFFD0,
     "ENGINE1 death handler func_8005D284 entry"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D2AC, 0x80845054,
     "ENGINE1 death handler decrements lives 0x5054"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D2C8, 0xA0225054,
     "ENGINE1 death handler stores decremented lives"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D2D8, 0x30420008,
     "ENGINE1 death handler native unlimited-lives bit 8 check"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058898, 0xA4205064,
     "ENGINE1 level init clears collected letters 0x5064"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x800613E0, 0x24845064,
     "ENGINE1 letter pickup ORs bit into 0x5064"),

    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80057144, 0xAF84330C,
     "ENGINE3 stores hero pointer at GP+0x330c (0x80068428)"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80058EF8, 0x90A200EC,
     "ENGINE3 hit handler reads hero->0xec invulnerability timer"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80058F00, 0x14400187,
     "ENGINE3 hit handler returns when hero->0xec is non-zero"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80059510, 0x94820000,
     "ENGINE3 hit handler reads health"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80059518, 0x00431023,
     "ENGINE3 hit handler subtracts damage"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x8005951C, 0xA4820000,
     "ENGINE3 hit handler stores subtracted health"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80059C74, 0x8C425078,
     "ENGINE3 death handler reads original cheat flags"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80059C8C, 0x90425055,
     "ENGINE3 death handler updates lives/deaths"),

    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C55C, 0x24425062,
     "TITLE results denominator loads total 0x5062"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C564, 0x9442FFFC,
     "TITLE results denominator adds total at 0x505E"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C570, 0x1060000B,
     "TITLE results handles zero coin denominator as 0%"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C5B0, 0x24845060,
     "TITLE results numerator loads collected 0x5060"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C5B8, 0x9482FFFC,
     "TITLE results numerator adds collected at 0x505C"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C5D8, 0x94830002,
     "TITLE results adds total 0x5062"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C5DC, 0x9484FFFE,
     "TITLE results adds total 0x505E"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004C5E8, 0x0043001A,
     "TITLE results divides collected*100 by total"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004AA50, 0x340200FF,
     "TITLE full-letters check compares 0x5064 with 0xFF"),
    ("EX/TITLE.", TI_HDR, TI_BASE, 0x8004ACDC, 0x94635064,
     "TITLE full-letters check loads 0x5064"),

    ("OV/OV9.", 0, OV9_BASE, 0x80076BFC, 0x8C425078,
     "OV9 special hit handler reads original cheat flags"),
    ("OV/OV9.", 0, OV9_BASE, 0x80076C04, 0x30420002,
     "OV9 special hit guard: andi v0,v0,2 (our instruction hook site)"),
    ("OV/OV9.", 0, OV9_BASE, 0x80076C08, 0x14400067,
     "OV9 special hit handler skips attack when guard bit is set"),
    ("OV/OV9.", 0, OV9_BASE, 0x80076CB8, 0xA422506C,
     "OV9 direct attack subtracts/stores health 0x506c"),
    ("OV/OV9.", 0, OV9_BASE, 0x80076CC0, 0x8442506C,
     "OV9 checks health after direct attack"),
    ("OV/OV9.", 0, OV9_BASE, 0x80076CD4, 0x8C425078,
     "OV9 death check reads original cheat flags"),
    ("OV/OV9.", 0, OV9_BASE, 0x80076CDC, 0x30420001,
     "OV9 death check uses original invincibility bit 1"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D1C, 0x8382015C,
     "ENGINE1 per-frame power code reads active slot 0x15c(gp)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D28, 0x34030004,
     "ENGINE1 helmet branch compares slot to 4"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D2C, 0x14430026,
     "ENGINE1 non-helmet selected slots skip the helmet branch"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D94, 0x94425074,
     "ENGINE1 helmet branch drains charge 0x5074"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058DA4, 0xA4225074,
     "ENGINE1 helmet branch stores drained charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058DB8, 0xA4205074,
     "ENGINE1 helmet branch clears charge at zero"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058DBC, 0xA380015C,
     "ENGINE1 helmet branch clears active slot at zero"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FE68, 0x9382015C,
     "ENGINE1 power ring reads active slot"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FE70, 0x2442FFFF,
     "ENGINE1 power ring steps slot down by one"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FE98, 0x00431021,
     "ENGINE1 power ring indexes 0x8003506c charge table"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FE9C, 0x84420000,
     "ENGINE1 power ring loads slot charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FEA4, 0x1040FFF0,
     "ENGINE1 power ring skips slots whose charge is zero"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FEE4, 0xA382015C,
     "ENGINE1 power ring stores manually selected slot"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005FEFC, 0xA380015C,
     "ENGINE1 power ring returns to normal slot 0"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061324, 0x3C038003,
     "ENGINE1 lightning pickup branch base 0x8003"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061328, 0x2463506E,
     "ENGINE1 pickup type 0x2015 adds lightning charge 0x506e"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061334, 0x3C038003,
     "ENGINE1 fireball pickup branch base 0x8003"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061338, 0x24635070,
     "ENGINE1 pickup type 0x2016 adds fireball charge 0x5070"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061344, 0x3C038003,
     "ENGINE1 sonic pickup branch base 0x8003"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061348, 0x24635072,
     "ENGINE1 pickup type 0x2017 adds sonic charge 0x5072"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061358, 0x24635074,
     "ENGINE1 pickup type 0x2014 adds helmet charge 0x5074"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8006135C, 0x94620000,
     "ENGINE1 power pickup reads existing charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061368, 0xA4620000,
     "ENGINE1 power pickup stores +0x80 charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061374, 0x28420100,
     "ENGINE1 power pickup clamps against 0x100"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061380, 0x340200FF,
     "ENGINE1 power pickup cap is 0xFF"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80061384, 0xA4620000,
     "ENGINE1 power pickup stores capped 0xFF"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C2BC, 0x8384015C,
     "ENGINE1 sword drain path 1 loads active slot into $a0"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C2E4, 0x2463506C,
     "ENGINE1 sword drain path 1 indexes charge base 0x506c"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C2F4, 0x2442FFFF,
     "ENGINE1 sword drain path 1 subtracts 1"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C2F8, 0xA4620000,
     "ENGINE1 sword drain path 1 store site (hook)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C300, 0x1C400007,
     "ENGINE1 sword drain path 1 branches on positive charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C308, 0xA4600000,
     "ENGINE1 sword drain path 1 zeroes charge at depletion"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C30C, 0xA380015C,
     "ENGINE1 sword drain path 1 clears active slot at depletion"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C938, 0x8384015C,
     "ENGINE1 sword drain path 2 loads active slot into $a0"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C974, 0xA4620000,
     "ENGINE1 sword drain path 2 store site (hook)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C97C, 0x1C400010,
     "ENGINE1 sword drain path 2 branches on positive charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C984, 0xA4600000,
     "ENGINE1 sword drain path 2 zeroes charge at depletion"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005C988, 0xA380015C,
     "ENGINE1 sword drain path 2 clears active slot at depletion"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005ED6C, 0x8384015C,
     "ENGINE1 sword drain path 3 loads active slot into $a0"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005EDA4, 0x2442FFF4,
     "ENGINE1 sword drain path 3 subtracts 0xC"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005EDA8, 0xA4620000,
     "ENGINE1 sword drain path 3 store site (hook)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005EDB0, 0x1C400003,
     "ENGINE1 sword drain path 3 branches on positive charge"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005EDB8, 0xA4600000,
     "ENGINE1 sword drain path 3 zeroes charge at depletion"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005EDBC, 0xA380015C,
     "ENGINE1 sword drain path 3 clears active slot at depletion"),

    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058D78, 0xA06000EC,
     "ENGINE1 selected-helmet branch clears hero->0xEC every frame"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058E90, 0x0C016239,
     "ENGINE1 non-helmet selected path calls 0x800588E4"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x800588E4, 0x3C028007,
     "ENGINE1 state-4 exit routine func_800588E4 entry"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x800588F0, 0xA04000EC,
     "ENGINE1 state-4 exit clears hero->0xEC"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x800588FC, 0x8C830054,
     "ENGINE1 state-4 exit reads hero flags"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058900, 0x340200A0,
     "ENGINE1 state-4 exit sets normal animation 0xA0"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058908, 0x2402FFFB,
     "ENGINE1 state-4 exit masks out flag bit 2 (state 4)"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005890C, 0x00621824,
     "ENGINE1 state-4 exit ANDs flags"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058914, 0xAC830054,
     "ENGINE1 state-4 exit writes cleared hero flags"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005CF14, 0x904200EC,
     "ENGINE1 hit handler reads hero->0xEC legitimate cooldown"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005CF1C, 0x14400099,
     "ENGINE1 hit handler returns early on legitimate cooldown"),
    ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8005D170, 0xA06200EC,
     "ENGINE1 damaging hit stores hero->0xEC cooldown (0x3C)"),

    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80058E28, 0x34020040,
     "ENGINE3 hit reaction cooldown value 0x40"),
    ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80058E30, 0xA06200EC,
     "ENGINE3 damaging hit stores hero->0xEC cooldown 0x40"),
]


def word_at(files: dict[str, bytes], name: str, hdr: int, base: int, addr: int) -> int:
    off = hdr + (addr - base)
    return struct.unpack_from("<I", files[name], off)[0]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    root = Path(sys.argv[1])
    names = sorted({c[0] for c in CHECKS})
    files = {}
    for name in names:
        path = root / name
        if not path.is_file():
            print(f"missing extracted disc file: {path}", file=sys.stderr)
            return 2
        files[name] = path.read_bytes()

    failures = 0
    for name, hdr, base, addr, expected, desc in CHECKS:
        got = word_at(files, name, hdr, base, addr)
        if got != expected:
            print(f"FAIL {name} 0x{addr:08X}: got 0x{got:08X}, expected 0x{expected:08X} ({desc})")
            failures += 1

    # Damage tables used by ENGINE1/ENGINE3/OV9: largest entry must be <= 0x3c,
    # below the minimum normal max energy 0x80 stored by level initialisation.
    for name, hdr, base, addr in (
        ("EX/ENGINE1.", E1_HDR, E1_BASE, 0x8006E714),
        ("EX/ENGINE3.", E3_HDR, E3_BASE, 0x80063FA4),
    ):
        vals = []
        for i in range(24):
            off = hdr + (addr - base) + 4 * i
            vals.append(struct.unpack_from("<I", files[name], off)[0])
        worst = max(vals[:24])
        if worst > 0x3C:
            print(f"FAIL {name} damage table at 0x{addr:08X} has {worst:#x} > 0x3c")
            failures += 1
        else:
            print(f"ok   {name} damage table max entry {worst:#x} <= 0x3c")

    # Level initialisation writes max energy 0x80 and min lives 1..9.
    init_max_e1 = word_at(files, "EX/ENGINE1.", E1_HDR, E1_BASE, 0x80058888)
    init_max_e3 = word_at(files, "EX/ENGINE3.", E3_HDR, E3_BASE, 0x8005619C)
    for name, word in (("EX/ENGINE1.", init_max_e1), ("EX/ENGINE3.", init_max_e3)):
        if word != 0xA4235066:  # sh $v1, 0x5066($at)
            print(f"FAIL {name} level init max-energy store mismatch: 0x{word:08X}")
            failures += 1

    if failures:
        print(f"{failures} check(s) failed")
        return 1
    print(f"PASS: {len(CHECKS)} exact instruction word checks + damage/init checks")
    print("static evidence for hercules_cheats.c on the extracted SCES-00891 disc")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
