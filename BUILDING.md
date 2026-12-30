# Building and packing Hercules Recompiled PS5 v3.0.0

This repository is a public, source-only snapshot of the accepted v3.0.0
(v3-rofix4) sources.  It contains everything needed to rebuild the title
**except** external authorized toolchains, game-owned data, and the game's
translated program code generated from the disc — none of which are committed
or downloaded by any script here.  All scripts fail with an explicit message
when an external input is missing (see *Static recompilation inputs* in §2).

Independent stages:

0. [One-command local backup → compact FFPKG](#0-one-command-local-backup--compact-ffpkg)
   — `scripts/package_local.py` orchestrates the stages below from a local
   authorized SCES-00891 backup, with either original-only graphics or an
   optional external HD/CARTOON pack / verified H3P archive.
1. [Host checks](#1-host-checks) — no proprietary inputs required.
2. [PS5 title build](#2-ps5-title-build) — needs the external PS5 homebrew
   toolchain (below).
3. [Texture archive, title folder and FFPKG](#3-texture-archive-title-folder-and-ffpkg)
   — manual steps for the individual stages.

Full local-flow details, examples, content profiles and validation results:
`docs/LOCAL_PACKAGING.md`.  HD/CARTOON artwork attribution, the official
[upstream Hercules Recompiled `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs),
and the H3P archive notes: `docs/ATTRIBUTION.md`.

---

## 0. One-command local backup → compact FFPKG

```sh
# Check inputs / prerequisites first without packing (optional):
python3 scripts/package_local.py --disc /path/to/SCES-00891.cue \
    --hd-archive ../hercules-recompiled-ps5-assets/SCES-00891.h3p \
    --eboot /path/to/eboot.bin --libc-prx /path/to/libc.prx \
    --ffpkg-tool /path/to/ps5-dump-forge-cli --out-dir /path/to/out --stage-only

# Full flow (original-only: omit --hd-archive/--hd-pack):
python3 scripts/package_local.py --disc /path/to/SCES-00891.cue \
    --hd-archive ../hercules-recompiled-ps5-assets/SCES-00891.h3p \
    --out-dir /path/to/out
```

- `--disc` accepts Redump `.cue`+`.bin`, raw `.bin`, `.chd`, or `.zip`/`.7z`
  containing them (or a folder).  Identity is validated against `game.toml`
  size/MD5/SHA-1/CRC32 before heavy work; `.iso` needs explicit
  `--allow-iso-rebuild` and is not identity-pinned.
- `--hd-archive PATH` uses a verified H3P directly (no recreation); the
  verified visual-only companion is a source-available local archive outside
  Git at `../hercules-recompiled-ps5-assets/SCES-00891.h3p` (2,272,900,269
  bytes, SHA-256 `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`),
  repackaged locally from the official
  [upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs).
  No prebuilt H3P is hosted in this repository or published upstream; see
  `docs/ATTRIBUTION.md`.
- `--hd-pack DIR|ZIP` builds H3P from official loose HD/CARTOON files from the
  [upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)
  (adds `variants/hero-redraw` for the CARTOON view); either HD option is optional.
- **No HD option = original-only title** (no H3P, HD disabled in
  `mods/state.toml`).  Identical HD/CARTOON content requires the external
  pack/archive; it is not in Git.
- `--eboot PATH` uses a prebuilt FSELF (with `--libc-prx`/`PS5APP`); without
  it, `package_local.py` runs `scripts/build_ps5.sh --check-only` first and
  builds from current HEAD using the external toolchain below.
- FFPKG packing needs the external `ps5-dump-forge-cli` (`--ffpkg-tool`,
  `PS5_DUMP_FORGE`, `PATH`, or `external/`).  Nothing is downloaded, uploaded
  or deployed to a console.

---

## 1. Host checks

Requirements: Linux x86-64, `gcc`, `g++` (C++17), `python3` (3.10+).  No SDK,
disc, HD pack, eboot or FFPKG is needed.

```sh
python3 scripts/check_host.py
python3 scripts/verify_release.py
```

`check_host.py` builds throwaway harnesses under `build/host-checks/`
(gitignored) and runs:

| Test | Covers |
|---|---|
| `tests/test_hd_pack_archive.py` | H3P v1 builder/verifier/reader CLI, deterministic output, 12 corrupt-input rejections by the real runtime reader `herc_texture_archive.cpp` |
| `tests/test_telemetry.py` | direct telemetry writes, failure accounting, `PSX_DATA_DIR` path helper, stdio independence |
| `tests/test_readonly_image.py` | read-only `/app0` + writable `/download0` storage seeding, stdio redirect, real `herc_ps5_main.c` startup harness, writable-folder legacy layout, both-read-only survival |

Optional full archive integration test (requires the authorized 2.2 GiB
`SCES-00891.h3p` built from the user's HD/CARTOON pack):

```sh
HERC_TEST_H3P=/path/to/SCES-00891.h3p python3 scripts/check_host.py --with-archive
```

That test (`tests/test_ro_hd_config.py`) additionally compiles the runtime
HD/duckstation/archive code and the host launcher harness (`menu-test/`) and
checks: all 2,849 derived level PNGs above the 96 KiB sync bound read with CRC,
worker decode of representative/boundary entries, sync-gate skip semantics,
HD vs CARTOON distinct decode, >2 GiB archive reads, resolver selection from the
post-run fixture state, explicit Original, and the read-only in-game menu.
Optionally point `HERC_TEST_DISC_DIR` at a folder containing the user's PS1 PAL
`SCES-00891` `.cue`/`.bin` so the menu harness can resolve the disc; the test
does not require it.

---

## 2. PS5 title build

Final v3.0.0 was built with the **Vulkan/RADV** path (`HERC_VULKAN=1`) on
Debian GNU/Linux 13 (trixie), Python 3.12.13.  Observed toolchain versions (final accepted reference build):

| Component | Version / identity | Environment variable |
|---|---|---|
| PS5 compiler | LLVM 18.1.8 (`clang`, Longshot Oberon deps) | `PS5_CLANG` |
| PS5 app boilerplate | `ps5-homebrew-ui` / `ps5title` (`ps5-native-tool`, `app_crt.o`, `app_cpp_runtime.o`, `prospero-clang18`, linker map/script, `param.json`, `runtime/libc.prx`) | `PS5APP` |
| PS5 OpenGL SDK | `ps5-opengl-sdk-1.0.0` (headers required even in Vulkan build) | `PS5_OPENGL_PREFIX` |
| PS5 payload SDK | `ps5-payload-sdk` (`prospero-lld`, `llvm-nm`, `target/lib/libps5platform.a`, target libs) | `PS5_PAYLOAD_SDK`, `PS5_PLATFORM_LIB` |
| RADV PS5 | `PS5_Vulkan` `.deps/native/radv-release/lib/libvulkan_radeon.ps5.a` | `PS5_VULKAN` |
| Vulkan headers | `v1.4.345` | `VULKAN_HEADERS` |
| Shader compiler | Debian `shaderc 2025.2-1` (`glslc`; spirv-tools 2025.1~rc1, glslang 15.1.0) | `GLSLC` (optional) |
| FFPKG packer | `ps5-dump-forge-cli` 0.7.2, outside Git | n/a |

Exact SHA-256 values of the files used by the accepted build are recorded in
`release/v3.0.0/external_toolchain_manifest.tsv`; compare them before relying
on a bit-identical rebuild.  No download URLs or automatic fetchers are
included for any of these.

Place toolchains under `external/` (gitignored) or export the variables:

```text
external/
  llvm/bin/clang                        # PS5_CLANG
  ps5-homebrew-ui/                      # PS5APP (built: build/host/ps5-native-tool, build/obj/app_crt.o, ...)
  ps5-opengl-sdk-1.0.0/sdk/             # PS5_OPENGL_PREFIX (includes + lib/libSceAgc*.so stubs)
  ps5-payload-sdk/                      # PS5_PAYLOAD_SDK (bin/prospero-lld, bin/llvm-nm, target/lib/...)
  PS5_Vulkan/                           # PS5_VULKAN (RADV archive + vendor/ps5/sdk/stubs + tooling/native)
  vulkanheaders/include/                # VULKAN_HEADERS
```

Then build:

```sh
# Uses repository defaults: HERC_SRC=herc-src/port, HERC_BUILD=build/herc_build_vk
scripts/build_ps5.sh --jobs 8
```

`build_ps5.py` keeps the exact source list, defines and flags of the final
build (`PSX_SDL3=1`, `PSX_NATIVE_BUILD=1`, `PS5_NATIVE_GL_BLIT=1`,
`PS5_NATIVE_NO_HOLDCOPY=1`, `PS5_HAVE_RADV=1`, `PSX_HAVE_VULKAN=1`, ...).
The only changes from the build-host copy are: local scratch-path defaults
were replaced with repository-relative or environment-variable paths,
`--with-data` now requires `--data-src`/`HERC_DATA_SRC`, and the OpenGL
platform library path follows `PS5_PAYLOAD_SDK` unless `PS5_PLATFORM_LIB` is
set.  The build-host copy had SHA-256
`a575da8e944ec8009e746b5f83da28cdd347042981103fa50e7270fca93c407d`.

Vulkan shaders (`herc-src/port/psxrecomp/runtime/shaders/*.{vert,frag,comp}`)
are embedded in `vk_shaders_spv.h`.  The exact generated header from the
accepted build is committed at `ps5port/vkgen/vk_shaders_spv.h`
(SHA-256 `690fc7d39d7106a0f9cee843b8fa1a067870c8ea8a5a4abc541288a36414d122`)
and copied to `$HERC_BUILD/vkgen/` when absent.  Set `REGEN_VKGEN=1` (with
`glslc` installed) to regenerate it from the shaders.

Outputs:

```text
build/herc_build_vk/dist/PPSA99222/
  eboot.bin                 # signed SELF; accepted build SHA-256 c0babac7... (see release/v3.0.0/release.json)
  sce_sys/param.json, icon0.png, pic0.dds, pic1.dds
  sce_module/libc.prx
  mods/bundled/...          # trusted-plugin manifests staged from herc-src/port/mods/preloaded
build/herc_build_vk/link/eboot.elf
```

For the OpenGL software-fallback variant use `HERC_VULKAN=0 scripts/build_ps5.sh`;
that path additionally needs `PS5_OPENGL_GROUP` (`libps5opengl-group.a`) and
`PS5_ZLIB_PREFIX` (`libz.a`).  It is not the accepted v3.0.0 variant.

Verify a built eboot:

```sh
python3 scripts/verify_release.py --eboot build/herc_build_vk/dist/PPSA99222/eboot.bin
```

A different compiler or SDK build may produce a different binary hash; the
verification script reports mismatches rather than hiding them.

### Static recompilation inputs

The PS5 build compiles the final static recompiler output under
`herc-src/port/versions/SCES-00891/generated/` (`SCES_008.91_full_00..07.c`,
`SCES_008.91_dispatch.c`, `SCES_008.91_decls.h`, `overlays_static*.c`,
`AOT_STATIC_AUDIT.json`) and `herc-src/port/psxrecomp/generated/OpenBIOS_*.c`.

- `herc-src/port/psxrecomp/generated/OpenBIOS_*.c` is generated from OpenBIOS
  (MIT) and is kept in this snapshot.
- `herc-src/port/versions/SCES-00891/generated/` is **omitted from this
  source-only snapshot**.  It is translated program code derived from the
  game disc and, as in the upstream project, stays out of Git.  You must
  regenerate it from your own PAL SCES-00891 backup before building from
  source.  The full upstream generator and its sources are included in this
  snapshot (`herc-src/port/psxrecomp/psxrecomp_cli.py`); prebuilt recompiler
  emitters are not, so the first run builds them from the bundled
  `psxrecomp/recompiler/` sources.

  **Prerequisites for regeneration:** Linux x86-64 with **Python 3.11+**,
  CMake, Ninja, and a C/C++ compiler with `gcc`/`g++` (or `clang`/`clang++`)
  on `PATH`.  Python 3.11+ is required by the upstream CLI to build the
  static overlay shard declared by `versions/SCES-00891/aot/overlays.json`
  (the PS5 build needs `generated/overlays_static*.c`).  On Debian/Ubuntu:
  `sudo apt install python3 cmake ninja-build build-essential`; check
  `python3 --version` is 3.11 or newer.  If these tools are missing, this
  snapshot cannot regenerate the game code by itself: run the steps on a
  machine that has them, or pass a prebuilt `--eboot` (plus `--libc-prx`) to
  `scripts/package_local.py` to package without compiling.
  **No network is needed** for the commands below (`--no-toolchain-download`
  keeps the upstream CLI on your installed tools; without that flag
  `psxrecomp_cli.py` may try to fetch its own `cmake-clang-v1` toolchain pack
  — the project's PS5 scripts never fetch anything).

  ```sh
  cd herc-src/port/versions/SCES-00891

  # 1. Build the recompiler emitters from the bundled sources (once; ~1-3 min).
  #    Output: herc-src/port/psxrecomp/recompiler/build/psxrecomp-{game,bios}
  python3 psxrecomp/psxrecomp_cli.py ensure-emitters --project-root . --no-download

  # 2. Optional: check your own PAL SCES-00891 dump before generating.
  python3 psxrecomp/psxrecomp_cli.py verify-disc --config game.toml \
      --disc "/path/to/Disneys Action Game featuring Hercules (Europe).cue"

  # 3. Normalize your dump into versions/SCES-00891/disc/ and write generated/.
  #    (Uses your gcc + cmake + Python 3.11+ for the static overlay shard.)
  python3 psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . \
      --no-toolchain-download \
      --disc "/path/to/Disneys Action Game featuring Hercules (Europe).cue"
  ```

  The generated files carry translated program code only (no graphics, audio
  or video); `generated/` and `disc/` are gitignored in this snapshot, so keep
  them private and do not redistribute them.  The disc itself is **not** in
  Git.  After step 3 succeeds, `scripts/package_local.py` and
  `ps5port/build_ps5.py` stop with an explicit message if the directory is
  still missing; the PS5 build (§2) then compiles the 197 sources including
  these regenerated files.

---

## 3. Texture archive, title folder and FFPKG

These steps need authorized game-owned data that is not in Git:

- PS1 PAL **SCES-00891** Redump disc dump (`.cue` + `.bin`, 409,619,616-byte
  data track, MD5 `1722a7ac7480b4f7e76b309714d097f7`,
  SHA-1 `a20855b9ddf3cc651f8dc0ffd5fa2f62cef6d5ca`, CRC32 `f3ad0716`) placed
  in the title folder under `disc/`;
- the user's HD/CARTOON texture pack sources (`replacements/`, `variants/`,
  `config.yaml`, `cartoon-release.json`, `hd-release.json`, `rects.json`, ...)
  used to build the H3P archive;
- `bios/openbios.bin` (included in the source tree under
  `herc-src/port/psxrecomp/bios/openbios.bin` with its license; also present in
  the prepared data folder), and the title `assets/` tree;
- `game.toml` / `game_options.toml` from the prepared data folder (the release
  copies are in `release/v3.0.0/title/` for reference).

### 3a. Build the H3P texture archive

```sh
python3 herc-src/decomp/tools/hd_pack_archive.py build \
    --source /path/to/HD-PACK-DIR-OR-ZIP \
    --output /path/to/SCES-00891.h3p
python3 herc-src/decomp/tools/hd_pack_archive.py verify /path/to/SCES-00891.h3p --payloads
```

The accepted/reference archive has 306,270 entries, 2,272,900,269 bytes,
SHA-256 `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`.
The build is deterministic for identical input paths and bytes.  The H3P
container is a local repackaging: **no prebuilt `SCES-00891.h3p` is hosted in
this repository or published upstream.**  Download the official loose
SCES-00891 files from the
[upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)
(`hd-SCES-00891-core.tar.xz`, `hd-SCES-00891-levels.tar`,
`cartoon-SCES-00891.tar`; checksums in
[`SHA256SUMS.txt`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/SHA256SUMS.txt)).
A verified copy can exist as a source-available local companion outside Git at
`../hercules-recompiled-ps5-assets/SCES-00891.h3p`; when present, use it
directly with
`scripts/package_local.py --hd-archive ../hercules-recompiled-ps5-assets/SCES-00891.h3p`
(see `docs/ATTRIBUTION.md` for credits).  Other CLI modes: `info`,
`list [--prefix PREFIX]`, `read PACK PATH OUTPUT`.

### 3b. Assemble the title folder

Prepare an authorized data folder containing `assets/`, `bios/`, `disc/`
(the user's SCES-00891 `.cue`/`.bin`), `mods/` with the H3P archive at
`mods/texture-packs/SCES-00891/SCES-00891.h3p`, plus `game.toml` and
`game_options.toml` (a previously prepared PC prefix from the upstream PC port
works).  `scripts/build_ps5.sh --with-data --data-src <DIR>` can copy the data
next to the build output as an alternative for folder installs.

```sh
python3 ps5port/assemble_ffpkg.py \
    --dist build/herc_build_vk/dist/PPSA99222 \
    --data-src /path/to/AUTHORIZED-DATA-DIR \
    --out /path/to/STAGE/PPSA99222
```

By default this uses the verified v3.0.0 title configuration committed in
`release/v3.0.0/title/` (`settings.toml`, `mods/state.toml`, `mods/layers.txt`),
merges `dist/mods` trusted-plugin manifests over the data folder's `mods/`,
patches `game.toml` for `renderer = "vulkan"`, `internal_resolution = "1080p"`
and `offer_vulkan = true`, creates empty `cache/` and `saves/`, and removes
stale logs/captures.  It refuses to overwrite an existing `--out` unless
`--force` is given.

The accepted staging folder has 33 files, 2,762,231,730 logical bytes and 4
empty directories (`assets/fonts`, `assets/img`, `cache`, `saves`).  The
per-file hashes are in `release/v3.0.0/staging_manifest.tsv`; compare your
staged folder against it before packing:

```sh
(cd /path/to/STAGE/PPSA99222 && find . -type f -printf '%P\n' | LC_ALL=C sort | while read -r f; do printf '%s\t%s\t%s\n' "$(sha256sum "$f" | cut -d' ' -f1)" "$(stat -c %s "$f")" "$f"; done)
```

(The accepted manifest rows are `sha256<TAB>size<TAB>path`, sorted by path.)

### 3c. Pack the FFPKG (external tool, not in Git)

The accepted image was produced with `ps5-dump-forge-cli` 0.7.2:

```sh
ps5-dump-forge-cli convert /path/to/STAGE/PPSA99222 --to ffpkg \
    -o /path/to/PPSA99222-hercules-recompiled-v3rofix4-20261230-1100Z-c0babac7.ffpkg \
    --full-verify
ps5-dump-forge-cli inspect /path/to/PPSA99222-hercules-recompiled-v3rofix4-20261230-1100Z-c0babac7.ffpkg --json
```

Historical accepted reference outputs (preserved; built before the current
HEAD FPS-OSD-default change, so a rebuild from HEAD is expected to differ):

- `PPSA99222-hercules-recompiled-v3rofix4-20261230-1100Z-c0babac7.ffpkg`
  — 2,838,822,912 bytes, SHA-256
  `09b39056e70f7e09635b41a690674143e399b2eadc1be86b70c670152a3a9728`;
- `eboot.bin` inside it — 60,865,597 bytes, SHA-256
  `c0babac732dcea9eb309687ec246aa5cc03645e3af24af714e76cd86d00d0f4d`,
  FSELF magic `4f153d1d000101120101000060051005`;
- `ps5-dump-forge-cli inspect`: 33 files, no findings, file list and sizes
  match staging, all 33 files re-read and hashed from the finished image match
  `staging_manifest.tsv` (`release/v3.0.0/image_contents_report.json`).

Verify any external artifacts you have:

```sh
python3 scripts/verify_release.py \
    --eboot /path/to/eboot.bin \
    --elf /path/to/eboot.elf \
    --ffpkg /path/to/PPSA99222-....ffpkg \
    --h3p /path/to/SCES-00891.h3p \
    --disc-bin "/path/to/Disney's Action Game featuring Hercules (Europe).bin"
```

This repository performs no publication, upload, console deployment or
packaging; none of those actions are automated here.

---

## 4. Provenance and reconciliation of the final snapshot

- A local working workspace supplied `herc-src/`, `ps5port/`, `tests/` and the
  final release notes.  Its `herc-src` lacked `versions/SCES-00891/generated/`
  and had four older files under `herc-src/port/psxrecomp/`
  (`overlay_toolchain/include/mod_plugins.h`, `tools/package_game_release.sh`,
  `tools/release_stage.py`, `tools/toolchain_pack.py`).
- A remote Linux build-host workspace supplied the newer
  `SCES-00891/generated/` static recompilation snapshot (30 files, 139,508 KiB)
  and the newer copies of those four files; these were merged in.  The build
  host files match the compiled object list in the accepted build log
  (`197/197 compiled, 0 failed`); `build_ps5.py` in this repository enumerates
  the same 197 sources.  The generated game code is **not** part of the
  published source-only snapshot (see §2); it is regenerated from the user's
  own backup.
- `tests/` and its fixtures came from the local workspace (newer than the copy
  on the build host, including the telemetry assertions in
  `test_readonly_image.py`).
- Excluded from Git (present on the build host or local scratch, never
  copied): `herc-src/port/versions/SCES-00891/disc/` (disc image/cue/receipt),
  `.cache/`, `toolchain/`, `__pycache__/`, `*.before-*` backup copies,
  build trees `obj/`/`link/`/`gen/`/`vkgen/` (the generated shader header is
  separately preserved), `eboot.bin`/`eboot.elf`, all `.ffpkg`/`.h3p`, logs,
  saves, and old one-off edit helper scripts.  The four obsolete helper scripts
  in `ps5port/` and the old `build_ps5.py.bak` / `app_heap.orig.c` backups were
  not carried over; their effects are already in the final source.
- `ps5port/build_ps5.py` and `ps5port/assemble_ffpkg.py` were parameterized as
  described above so no local scratch path is a hidden requirement.
- Changes after the historical `v3.0.0` snapshot (local tag `v3.0.1-local`):
  `ps5port/herc_ps5_main.c` no longer forces `PSX_FPS_TELEMETRY=1` (visible FPS
  OSD defaults OFF; existing env/key opt-in preserved); added
  `scripts/package_local.py`, local state templates, companion-asset
  verification and attribution/docs.  The historical accepted image and its
  hashes in `release/v3.0.0/` remain untouched; no byte identity with a HEAD
  rebuild is claimed.
- Publication snapshot: exported from a separate local working repository's
  final commit (`fbdbf89…`, "PS5: hide Window/Fullscreen settings row; keep PC
  unchanged") as a fresh single-commit history with that working repository
  left untouched.  Host-specific paths were replaced with relative or generic
  descriptions and the omissions listed in `NOTICE.md` and
  `docs/PUBLICATION_SNAPSHOT.md` were applied; code and hashes were not
  otherwise changed.

## 5. Known limitations

- The PS5 Vulkan/RADV binary cannot be executed on the host.  Host checks
  exercise the real storage/startup code, H3P reader, texture decoder, worker
  decode, launcher hooks and telemetry writer, not console rendering or audio.
  Console results quoted in `docs/RELEASE_v3.0.0.md` are from the accepted
  rofix4 test runs, not reproducible on the build host.
- The FFPKG packer is proprietary/external; its exact output hash depends on
  that tool and its version (`0.7.2` used for the accepted image).
- The H3P archive, HD/CARTOON pack, disc, eboot, ELF and FFPKG are not in Git
  by design; a clean clone alone cannot launch the game.  This source-only
  snapshot also omits `herc-src/port/versions/SCES-00891/generated/` (game
  program code translated from the disc) and the prebuilt Windows Python/TCC
  files under `herc-src/port/psxrecomp/overlay_toolchain/`; regenerate the
  former from your own backup as described in §2.  The verified H3P companion
  is a source-available local archive outside Git at
  `../hercules-recompiled-ps5-assets/SCES-00891.h3p` when present; no prebuilt
  H3P is hosted here or published upstream, so rebuild it from the official
  [upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)
  assets (see §3a).  HD/CARTOON artwork is upstream release content, not
  project-created (see `docs/ATTRIBUTION.md`).
- Some upstream framework sources still reference generic third-party
  URLs/tools for non-PS5 platforms (Windows/Linux/Android release staging);
  none of the PS5 scripts fetch anything.  The `hd/hd_auto.py` helper from the
  upstream PC port is retained as original source but is not invoked by the
  PS5 build and is not needed for it.
