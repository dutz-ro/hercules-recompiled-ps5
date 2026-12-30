# Notices, credits and licenses

This repository is a public, source-only, non-commercial preservation/build snapshot of a
native PS5 homebrew port of **Hercules Recompiled** (Disney's *Hercules*, PS1 PAL
SCES-00891), titled `PPSA99222`. It is a fan project, **not affiliated with or endorsed by
Disney or Sony**. *Disney's Hercules* and PlayStation are trademarks of their respective
owners.

## License scope — read this first

This is a **composite repository**. The root `LICENSE` does not cover every file and does
not relicense upstream or third-party code.

| Part | Terms |
|---|---|
| **Eligible project-authored PS5 port changes**: the PS5 port layer files in `ps5port/` written for this project (including `ps5port/sdl3_vulkan_ps5.inc`, which adapts Longshot Oberon's `host/ps5/hos_sdl_ps5.c`, and `ps5port/radv_link.py`), the project host tests in `tests/`, the project scripts in `scripts/`, and the project-authored port documentation | **GNU GPL v3.0** — the exact Longshot Oberon license. Unmodified text: `LICENSE` and `licenses/Longshot-Oberon-GPL-3.0.txt` (SHA-256 `3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986`). |
| **Upstream Hercules Recompiled code**: `herc-src/` (game configuration, mods, launchers, patches against psxrecomp, README, docs) | **No upstream license file.** Upstream's own code "has no license file yet" (upstream README § Licenses). Not relicensed here; all rights remain with the upstream authors. See *Known gaps* below. |
| **psxrecomp** framework and the patches against it (`herc-src/port/psxrecomp/`, `herc-src/port/patches/psxrecomp/`) | **PolyForm Noncommercial License 1.0.0** (noncommercial purposes only). Full text: `herc-src/port/psxrecomp/LICENSE`. Third-party terms preserved in `herc-src/port/psxrecomp/THIRD_PARTY_ATTRIBUTION.md` and beside each vendored component. |
| **Longshot Oberon components** used by the PS5 port | **GNU GPL v3.0** (rimidalv333/longshot-oberon, commit `3d88bcfe05332ee362321def2257ac316c93ea04`). See *Longshot Oberon* below. |
| **Other third-party components** (SDL3 headers, OpenBIOS, libchdr, libjuice, fmt, toml11, ELFIO, rabbitizer, stb_image, xxHash, TinyCC notices, Python notices, etc.) | Their own licenses; notices preserved beside the components and under `herc-src/port/psxrecomp/runtime/licenses/`. |
| **HD / CARTOON artwork and H3P archive** | Not in this repository. [Upstream Hercules Recompiled `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs) content; H3P is a local container repackaging, not hosted here. See *HD / CARTOON artwork* below. |
| **Game data and game-derived generated code** | Not included. All rights remain with the rights holders. |

### Known gaps (stated plainly)

1. **Upstream Hercules Recompiled has no license file.** Its source is public at
   <https://github.com/obaidr1/hercules-recompiled>, but no express license was published
   for the repository's own code, mods, launcher or patches. This snapshot does not claim
   any license for that code beyond what its authors provide.
2. **GPL-3.0 and PolyForm Noncommercial 1.0.0 are different terms.** The Longshot
   Oberon-derived PS5 port files are GPL-3.0, while psxrecomp is PolyForm Noncommercial
   1.0.0. Combining them in a distributed binary may be incompatible outside private,
   non-commercial use. This repository is a public, non-commercial, source-only snapshot
   and publishes no binary; anyone distributing a built title must resolve this with the
   respective authors.
3. **The HD/CARTOON artwork and the game itself are not ours and are not licensed here.**
   Upstream names no separate license or artist for the CARTOON redraw and no separate
   license for the HD texture output; the rights stay with the rights holders and upstream
   release. HD model weights (IllustrationJaNai, HDcube) are not included.
4. **Some vendored components carry their own terms** (for example TinyCC LGPL-2.1
   notices, libjuice MPL-2.0, OpenBIOS MIT, libchdr BSD-3-Clause, SDL3 zlib). Their notices
   are kept; they are not relicensed by this project.
5. **Prebuilt Windows overlay binaries from psxrecomp are omitted** from this source-only
   snapshot. The TinyCC/Python license notices are kept in
   `herc-src/port/psxrecomp/overlay_toolchain/{tcc,python}/`; anyone rebuilding the Windows
   overlay toolchain should get those binaries from upstream psxrecomp under their terms.

## No game data included in this snapshot

This repository contains **no disc image, cue sheet, music, audio, video, save, BIOS dump,
HD/CARTOON texture pack, H3P archive, `eboot.bin`, ELF, FFPKG, signed payload, packaged
release, log, or personal data**.

Omitted from this publication snapshot on purpose (they were not exported into this
repository):

- `herc-src/port/versions/SCES-00891/generated/` — the static recompiler's translated C
  output for the game disc ("translated program code"). It is derived from the copyrighted
  game and stays out of Git, just as it does in the upstream project. Regenerate it from
  your own PAL SCES-00891 backup with the upstream tooling (`BUILDING.md` § *Static
  recompilation inputs*).
- `herc-src/port/psxrecomp/overlay_toolchain/**/*.{exe,dll,pyd,a,cat}` — prebuilt Windows
  Python and TinyCC binaries from the psxrecomp overlay toolchain (not used by the PS5
  build). Text scripts, headers, and license notices are kept.
- `herc-src/port/psxrecomp/docs/assets/games/` and
  `herc-src/port/psxrecomp/docs/assets/widescreen/` — upstream psxrecomp documentation
  screenshots of other commercial games (Ape Escape, Mega Man X4/X5/X6, Tomba, Tomba 2).

Still included because they are free/open or project-created, not game data:

- `herc-src/port/psxrecomp/bios/openbios.bin` and the generated `OpenBIOS_*.c` backends —
  OpenBIOS by the PCSX-Redux authors, MIT (`bios/OpenBIOS.LICENSE` and
  `THIRD_PARTY_ATTRIBUTION.md`).
- `assets/sce_sys/icon0.png`, `pic0.dds`, `pic1.dds`, `assets/splash/loading.png` —
  original project icon/splash/abstract backgrounds, not extracted game art.
- Source archives `herc-src/port/psxrecomp/third_party/libchdr-*.tar.gz` (BSD-3-Clause) and
  `libjuice-v1.7.2.tar.gz` (MPL-2.0) — unmodified third-party source, pinned by hash.

The upstream game configuration, game-specific mods and launcher sources in `herc-src/`
are program/config code, not extracted graphics, audio or video.

## Upstream project — Hercules Recompiled (obaidr1)

- **Project:** Hercules Recompiled 0.5.12 by **obaidr1** and contributors —
  <https://github.com/obaidr1/hercules-recompiled> (tag `v0.5.12`, commit
  `fa1fbccd56ee7690466152ba83cdf86b2d8dbd4e`, released 2026-12-26). Upstream README
  preserved at `herc-src/UPSTREAM_README.md`.
- **What is upstream's:** the pc-recomp/config layout, game-specific mods (HD sprites,
  widescreen, level select, skip intro, NTSC speed, cheats), native launcher, the patches
  against psxrecomp, and related scripts/docs under `herc-src/`.
- **What is this project's:** the PS5 port layer (`ps5port/`), PS5 build/packaging scripts,
  host tests and port documentation, plus the Longshot Oberon-derived pieces noted below.
- **Upstream licensing:** upstream README § Licenses states that the framework in
  `port/psxrecomp` and the patches against it are under the PolyForm Noncommercial License
  1.0.0, and that "the repository's own code has no license file yet." No top-level license
  file exists on the upstream repository (verified 2026-12-30).
- **Upstream data policy:** upstream keeps everything made from the disc out of Git. This
  snapshot follows the same rule; the source-only export additionally omits the generated
  game code.

## psxrecomp framework and third-party components

- **psxrecomp** — <https://github.com/RetroPortingToolKit/psxrecomp>, pinned commit
  `2a4824fcb897cb635438958f0c8cffb5a27df656`, licensed under the **PolyForm Noncommercial
  License 1.0.0** (full text: `herc-src/port/psxrecomp/LICENSE`; copyright Matthew
  Stanley). Third-party attribution: `herc-src/port/psxrecomp/THIRD_PARTY_ATTRIBUTION.md`.
- Preserved third-party notices include: **OpenBIOS** (MIT), **libchdr** (BSD-3-Clause),
  **libjuice** (MPL-2.0), **libwebp** (BSD-3-Clause; decoder override drops it on PS5),
  **xBR** by Hyllian (MIT), **toml11** (MIT), **stb_image** (MIT / public domain),
  **xxHash** (BSD-2-Clause), **rabbitizer** (MIT), **ELFIO** (MIT), **{fmt}** (MIT),
  **TinyCC** (LGPL-2.1 notices), **Python** (PSF notices), **SDL3** headers (zlib), and
  others under `herc-src/port/psxrecomp/`.
- Upstream psxrecomp-derived files in this tree are not relicensed by this project.

## Longshot Oberon — actual components used by the PS5 port

- **Project:** Longshot Oberon by **rimidalv333 (vladimir)** —
  <https://github.com/rimidalv333/longshot-oberon>, commit
  `3d88bcfe05332ee362321def2257ac316c93ea04` (2026-12-29). Its README states: "Longshot Oberon
  is free software, licensed under the **GNU General Public License v3.0** … See LICENSE."
- **Exact license:** GPL-3.0. `LICENSE` in this repository is a byte-identical copy of
  Longshot Oberon's `LICENSE` (and of <https://www.gnu.org/licenses/gpl-3.0.txt>), 35,149
  bytes, SHA-256
  `3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986`.
- **Actual Longshot Oberon components used here:**
  - `ps5port/sdl3_vulkan_ps5.inc` adapts the `VK_KHR_display` surface creation from
    Longshot Oberon's `host/ps5/hos_sdl_ps5.c` (its PS5 RADV/VideoOut bring-up).
  - `ps5port/radv_link.py` links the Vulkan-only Hercules build against Longshot Oberon's
    PS5 RADV setup (the PS5_Vulkan link recipe: platform heap, libc shims, libc++, AGC and
    VideoOut).
  - Build-time inputs from Longshot Oberon's bundled PS5 toolchain, supplied externally and
    **not stored in this repository**: LLVM 18.1.8 (`deps/llvm/bin/clang`), the PS5_Vulkan
    RADV static archive `libvulkan_radeon.ps5.a`, and ps5-payload-sdk (`prospero-lld`,
    `libps5platform.a` platform/FS shims). Their SHA-256 values as used by the accepted
    build are recorded in `release/v3.0.0/external_toolchain_manifest.tsv`.
- **Scope of this project's GPL-3.0 grant:** only the eligible authored PS5 port changes
  listed in the table above. It is not a license for upstream Hercules Recompiled code,
  psxrecomp, or third-party components.

## HD / CARTOON visual artwork (external upstream release; not in this repository)

The HD and CARTOON texture artwork is **not ours** and is not committed. It comes from the
upstream Hercules Recompiled project's official **`hd-packs`** release:
<https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs> (tag `hd-packs`,
release commit `f2cbbf5f0874fd03f93f36bd57aec66f04080a8e`, published 2026-10-14 by
`obaidr1`; pre-release).

For SCES-00891 the official release assets are
[`hd-SCES-00891-core.tar.xz`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/hd-SCES-00891-core.tar.xz),
[`hd-SCES-00891-levels.tar`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/hd-SCES-00891-levels.tar),
[`cartoon-SCES-00891.tar`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/cartoon-SCES-00891.tar)
and [`SHA256SUMS.txt`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/SHA256SUMS.txt);
their official SHA-256 values are recorded in the pack's `hd-release.json` /
`cartoon-release.json` and in the upstream `SHA256SUMS.txt`. Upstream's README names
**IllustrationJaNai** (CC BY-NC-SA 4.0, <https://github.com/the-database/MangaJaNai>) and
**HDcube** (<https://github.com/Venomalia/HDcube>) as the upscaling models used for the HD
pack; their model weight files are not redistributed here. Upstream describes CARTOON as
*"a hand-finished redraw of Hercules, the muses and more (over 1,000 frames)"*. Neither
the upstream README, the release page nor the release JSONs name a separate CARTOON artist
or a separate CARTOON license, so none is invented here.

The verified visual-only H3P archive some local builds used (306,270 entries: 306,266 PNGs
+ 3 JSON + 1 YAML; no audio, music, video, disc, executable or save) is a **local H3P v1
container repackaging** of those upstream visual files (2,272,900,269 bytes, SHA-256
`cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`). H3P is not an
upstream-published asset: **no prebuilt H3P archive is hosted in this GitHub repository or
published in the upstream release.** A verified copy exists only as a source-available
local companion outside Git (`../hercules-recompiled-ps5-assets/SCES-00891.h3p`), not
uploaded here. Rebuild it locally from the official upstream release assets linked above
with `herc-src/decomp/tools/hd_pack_archive.py build`, or pass the unpacked official pack
to `--hd-pack`. Our only contribution to the H3P container is deterministic repackaging of
the upstream visual files. Full scoped credits: `docs/ATTRIBUTION.md`.

## Project-created assets

`assets/sce_sys/icon0.png`, `pic0.dds`, `pic1.dds` and `assets/splash/loading.png` were
created for this project. They are an original stylized icon/splash and abstract
backgrounds, not extracted game art. Upstream framework logos/icons under
`herc-src/port/assets/` are preserved as third-party assets.

## External inputs not distributed here

Use of PS5 homebrew toolchains, `ps5-homebrew-ui`, `ps5-payload-sdk`, RADV PS5 builds,
`ps5-opengl-sdk`, LLVM, Vulkan headers, `ps5-dump-forge-cli`, the FFPKG format, and any
console installation method is subject to its own authors' terms and the user's own
authorizations. This repository contains no exploit, payload, jailbreak or console
deployment tooling. The project's PS5 scripts (`scripts/`, `ps5port/`) perform no
downloads, uploads, publication or console operations; the vendored upstream
`herc-src/port/psxrecomp/psxrecomp_cli.py` can optionally fetch its portable
`cmake-clang-v1` toolchain pack unless `--no-toolchain-download` is passed (as in the
regeneration steps in `BUILDING.md` § *Static recompilation inputs*).

## Secrets and privacy

No credentials, tokens, private keys, cookies, personal saves, private logs or
machine-specific paths are included in this snapshot. It was exported from a separate
local working repository (original HEAD
`fbdbf89574995fbd1aa6d41cea2414ec7c178802`) into a fresh, single-commit Git history, so no
older blobs exist in the published history. Build-host and local-workspace paths in the
documentation and release metadata were replaced with relative paths or generic
descriptions; hashes and measurements were not changed.
