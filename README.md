# Hercules Recompiled for PS5

[![Buy Me a Coffee — support the AI development fund](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-AI%20development%20fund-FFDD00?style=for-the-badge&logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/dutzx)
[![Ko-fi — support the AI development fund](https://img.shields.io/badge/Ko--fi-AI%20development%20fund-FF5E5B?style=for-the-badge&logo=kofi&logoColor=white)](https://ko-fi.com/dutzx)

Like this project? You can support the **AI development fund** to keep making cool stuff:
[Buy Me a Coffee](https://buymeacoffee.com/dutzx) · [Ko-fi](https://ko-fi.com/dutzx)

**Hercules Recompiled for PS5** (`PPSA99222`) is a native PlayStation 5 homebrew port of
[Hercules Recompiled](https://github.com/obaidr1/hercules-recompiled), the 1997 PS1 game
*Disney's Hercules* recompiled for PC by **obaidr1**. This project takes that PC
recompilation to the PS5 using actual [Longshot Oberon](https://github.com/rimidalv333/longshot-oberon)
components.

> Fan project. Not affiliated with or endorsed by Disney or Sony. *Disney's Hercules*
> and PlayStation are trademarks of their respective owners.

## What it does

- **Native PS5 Vulkan** (RADV) at **1080p, 16:9**.
- **About 60 FPS** measured on **PS5 firmware 14.23** — this is a measurement, not a guarantee.
- **Three visual modes: Original, HD and CARTOON.**
  - **Original** uses the graphics from your own disc.
  - **HD** and **CARTOON** use the [upstream visual texture pack](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs) (not included; see below).
- **Menu chords**: **Touchpad + Options** or **L3 + R3** opens the in-game menu.
  In the menu: **D-pad** moves, **Cross** selects, **Circle / Triangle / Options** goes back or closes.
- **Level Select**: pick the level a new game starts in.
- **6 cheats**, all off by default and turned on only from the in-game menu:
  **Helmet of Invincibility**, **Unlimited Energy**, **Infinite Health**, **Infinite Lives**,
  **Have All Letters**, **100% Coins**.
- Extras carried over from the upstream project: widescreen, HD sprites, CRT picture filters, save states and more.

## What you need

- Your **own backup** of the **PAL SCES-00891** disc, *Disney's Action Game featuring Hercules* (Europe).
  This is the only disc version supported and tested. **NTSC discs are untested** and are not claimed to work.
- The external PS5 homebrew build toolchain described in [BUILDING.md](BUILDING.md).
  Nothing is downloaded automatically.
- Optional: the [upstream HD/CARTOON texture pack](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)
  for the HD and CARTOON modes, or a local H3P archive rebuilt from it.

**No game data is included in this repository.** There is no disc image, no music or audio,
no translated game program code, no HD/CARTOON artwork, no `eboot.bin`, no FFPKG and no H3P
archive. You build everything from your own legally obtained backup.

## Source-only snapshot

This repository is a **public, source-only** snapshot. These items are left out on purpose:

- `herc-src/port/versions/SCES-00891/generated/` — the game's program code translated from the disc.
  It stays out of Git, just as it does upstream. Regenerate it from your own backup (see
  [BUILDING.md](BUILDING.md#static-recompilation-inputs)).
- The prebuilt Windows Python/TinyCC files under `herc-src/port/psxrecomp/overlay_toolchain/`
  (they are not needed for the PS5 build). Their scripts, headers and license notices are kept.
- Upstream psxrecomp documentation screenshots of other games.
- HD/CARTOON artwork, H3P archives, disc backups, built executables, packages, logs and saves (never tracked).

More detail: [docs/PUBLICATION_SNAPSHOT.md](docs/PUBLICATION_SNAPSHOT.md).

## HD/CARTOON artwork and H3P archive

HD/CARTOON artwork is **not committed here**. Download the official loose SCES-00891 files from the
[upstream Hercules Recompiled `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs):
[`hd-SCES-00891-core.tar.xz`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/hd-SCES-00891-core.tar.xz),
[`hd-SCES-00891-levels.tar`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/hd-SCES-00891-levels.tar)
and [`cartoon-SCES-00891.tar`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/cartoon-SCES-00891.tar),
with checksums in [`SHA256SUMS.txt`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/SHA256SUMS.txt).
Pass the unpacked folder/zip to `--hd-pack`, or build `SCES-00891.h3p` locally with
`herc-src/decomp/tools/hd_pack_archive.py build`. Full attribution: [docs/ATTRIBUTION.md](docs/ATTRIBUTION.md).

An **H3P archive** is this project's local container repackaging of those upstream visual files (306,270
visual-only entries; pinned SHA-256 `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`).
No prebuilt H3P archive is published in this GitHub repository or in the upstream release. A verified copy
exists only as a source-available local companion outside Git (`../hercules-recompiled-ps5-assets/SCES-00891.h3p`);
it is not hosted or downloadable here. Without that local archive, build from the official upstream pack or
use original-only graphics.

## Credits

- **Hercules Recompiled** — [obaidr1/hercules-recompiled](https://github.com/obaidr1/hercules-recompiled),
  v0.5.12. Its game configuration, mods, launchers, patches and release tools are upstream work.
  Upstream publishes **no top-level license file** for its own code; all rights stay with its authors.
- **psxrecomp** — [RetroPortingToolKit/psxrecomp](https://github.com/RetroPortingToolKit/psxrecomp),
  pinned commit `2a4824fcb897cb635438958f0c8cffb5a27df656`, licensed under the
  **PolyForm Noncommercial License 1.0.0**. Its third-party notices are kept in the source tree.
- **Longshot Oberon** — [rimidalv333/longshot-oberon](https://github.com/rimidalv333/longshot-oberon),
  licensed under the **GNU General Public License v3.0**. This port uses actual Longshot Oberon components:
  its PS5 RADV/VideoOut bring-up and SDL3 Vulkan surface code (adapted in `ps5port/sdl3_vulkan_ps5.inc`),
  the PS5_Vulkan RADV link recipe used for its PS5 port (`ps5port/radv_link.py`), and build-time pieces
  from its PS5 toolchain bundle — LLVM 18.1.8, the PS5_Vulkan RADV static archive, and the
  ps5-payload-sdk platform/FS shims (external inputs, not stored in this repository).
  The exact, unmodified GPL-3.0 license text is in [`LICENSE`](LICENSE)
  (also as [`licenses/Longshot-Oberon-GPL-3.0.txt`](licenses/Longshot-Oberon-GPL-3.0.txt)).
- **HD and CARTOON artwork** — from the [upstream Hercules Recompiled `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)
  (tag `hd-packs`, commit `f2cbbf5f0874fd03f93f36bd57aec66f04080a8e`, 2026-10-14). Upstream names
  IllustrationJaNai (CC BY-NC-SA 4.0) and HDcube as the HD upscaling models; model files are not included.
  CARTOON is upstream's "hand-finished redraw"; upstream names no separate artist or license, so none is
  invented here. See [docs/ATTRIBUTION.md](docs/ATTRIBUTION.md).
- **OpenBIOS** — PCSX-Redux authors, MIT; see `herc-src/port/psxrecomp/bios/OpenBIOS.LICENSE`.
- Many more libraries and tools are credited in [NOTICE.md](NOTICE.md).

## License

This is a **composite repository**; no single license covers every file. See [NOTICE.md](NOTICE.md)
for the complete map and the known gaps.

- **Eligible project-authored PS5 port changes** (the PS5 port layer in `ps5port/` written for this
  project, including the Longshot Oberon adaptation, plus project tests, scripts and docs):
  **GNU GPL v3.0**, the exact Longshot Oberon license — text in [`LICENSE`](LICENSE).
- **psxrecomp and patches against it:** PolyForm Noncommercial License 1.0.0 (noncommercial use only).
- **Upstream Hercules Recompiled code and patches:** no license file was published upstream — a known
  gap. This project does not relicense them.
- **Other third-party components:** their own licenses, preserved beside the code.
- **Game data:** not included. All rights remain with the rights holders.

## Build

See [BUILDING.md](BUILDING.md). The host-only checks need no disc, SDK or game data:

```sh
python3 scripts/check_host.py
python3 scripts/verify_release.py
```

To make a playable package from your own PAL SCES-00891 backup, see
[docs/LOCAL_PACKAGING.md](docs/LOCAL_PACKAGING.md).
