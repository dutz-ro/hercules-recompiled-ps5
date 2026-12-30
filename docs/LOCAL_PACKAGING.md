# Local backup → compact FFPKG packaging

`scripts/package_local.py` is the single entry point that turns an authorized
local **SCES-00891** backup (and optional local HD/CARTOON pack or verified
H3P) into a compact installable `.ffpkg`.  It performs no downloads, uploads,
publication or console operations.

## Inputs and prerequisites

| Input | Required | Notes |
|---|---|---|
| SCES-00891 disc backup (`--disc`) | yes | `.cue` + `.bin` (Redump), raw `.bin`, `.chd` (needs libchdr for CHD extraction), or `.zip`/`.7z`/`.rar` containing the dump (uses local `7z`/`7zz`/`7za`). `.iso` only with `--allow-iso-rebuild` (boot-EXE check only; converted image is not identity-pinned). Validated **before** heavy work: size `409,619,616`, MD5 `1722a7ac7480b4f7e76b309714d097f7`, SHA-1 `a20855b9ddf3cc651f8dc0ffd5fa2f62cef6d5ca`, CRC32 `f3ad0716`. |
| HD/CARTOON content | optional | `--hd-archive PATH` uses a verified local H3P directly (no rebuild); a verified copy exists only as a source-available local companion outside Git (`../hercules-recompiled-ps5-assets/SCES-00891.h3p`, 2,272,900,269 B, SHA-256 `cd1665…`), **not hosted in this repository**. `--hd-pack DIR|ZIP` builds H3P from the official loose `replacements/` (+ `variants/hero-redraw/` for CARTOON) from the [upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs). Neither given → **original-only** title (no HD/CARTOON). |
| PS5 executable | yes | `--eboot PATH` stages a prebuilt FSELF (magic `4f153d1d` verified). Without it, the script validates the external toolchain with `scripts/build_ps5.sh --check-only` and builds from current HEAD (Vulkan, ~77 s). Building needs the external SDK/toolchain from `BUILDING.md`; nothing is auto-fetched. |
| PS5 runtime `libc.prx` | only for `--eboot` | `--libc-prx PATH`, `$PS5APP/runtime/libc.prx`, or `$HERC_EXTERNAL/ps5-homebrew-ui/runtime/libc.prx` (from the external ps5-homebrew-ui template; not in Git). A built eboot already carries it. |
| FFPKG packer | yes | `--ffpkg-tool PATH`, `$PS5_DUMP_FORGE`, `ps5-dump-forge-cli` on `PATH`, or `external/ps5-dump-forge-cli`. External proprietary-adjacent tool (0.7.2 used for the reference image); never downloaded or committed. |
| repo assets | yes | Automatic: icons/DDS, OpenBIOS + licence, bundled mod manifests (9 game + 6 framework builtin), title `settings.toml`/`game.toml`/`game_options.toml`/`param.json`, `state` templates. |

Optional flags: `--out-dir` (required), `--name`, `--work-dir`, `--keep-work`,
`--force`, `--jobs`, `--stage-only`, `--allow-iso-rebuild`.

## Examples

Original-only (no HD/CARTOON artwork; original PS1 graphics with the existing
widescreen/NTSC/menu mods):

```sh
python3 scripts/package_local.py \
    --disc "/path/to/Disney's Action Game featuring Hercules (Europe).cue" \
    --eboot /path/to/eboot.bin --libc-prx /path/to/libc.prx \
    --ffpkg-tool /path/to/ps5-dump-forge-cli \
    --out-dir /path/to/output
```

Identical HD/CARTOON reference content using the companion H3P directly (no
archive recreation):

```sh
python3 scripts/package_local.py \
    --disc "/path/to/Disney's Action Game featuring Hercules (Europe).cue" \
    --hd-archive ../hercules-recompiled-ps5-assets/SCES-00891.h3p \
    --eboot /path/to/eboot.bin --libc-prx /path/to/libc.prx \
    --ffpkg-tool /path/to/ps5-dump-forge-cli \
    --out-dir /path/to/output
```

From official loose HD+CARTOON files (download from the
[upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs);
rebuilds the H3P, then stages/packs):

```sh
python3 scripts/package_local.py --disc "/path/to/SCES-00891.cue" \
    --hd-pack /path/to/loose-HD-CARTOON-pack --out-dir /path/to/output
```

Without `--eboot` the packer still has to be supplied via `--ffpkg-tool` /
`PS5_DUMP_FORGE` / `PATH` and the PS5 toolchain via environment variables
(`BUILDING.md` §2).  Add `--stage-only --keep-work` to stop after staging and
manifest comparison.

## What the script validates and reports

1. **Repository assets** present; SHA-256 of title config is checked later
   against the accepted staging manifest.
2. **Disc** normalized by `herc-src/port/psxrecomp/tools/prepare_disc.py`
   with `versions/SCES-00891/game.toml`; data-track size/MD5/SHA-1/CRC32
   verified; normalized cue/track hashes recorded; normalized `.cue` + tracks
   copied to `disc/`.
3. **Ebooter** FSELF magic/size/hash verified.  If it equals the historical
   `c0babac7…` accepted binary the script warns that it still forces the FPS
   OSD on (current HEAD defaults it off).
4. **FFPKG packer** executable and `--help` checked before heavy work.
5. **HD content** before heavy H3P build:
   - `--hd-pack`: folder must contain `replacements/*.png`, zip must contain
     `replacements/…`; then `hd_pack_archive.py build` (atomic, rejects
     duplicates/unsafe paths) and full `Parsed(..., payloads=True)` CRC check.
   - `--hd-archive`: full payload CRC + entry type check (only `.png`, `.json`,
     `.yaml`; no `disc/`, `saves/`, `audio/`, `music/`, `movies/`, `xatracks/`);
     at least `replacements/`; reports whether `variants/hero-redraw/` exists
     and whether SHA-256/size match the pinned reference H3P `cd1665…`.
6. **Staging**: `ps5port/assemble_ffpkg.py` builds the title folder from
   repo assets + normalized disc + optional H3P; `state.toml` is:
   - accepted `state.toml` (`hd-sprites` enabled, view
     `SCES-00891.view-sprites+levels+hud-redraw`) for cartoon packs;
   - `release/local/title/mods/state-hd-only.toml` (base pack path, no layers)
     when the pack has no `hero-redraw` variants;
   - `release/local/title/mods/state-original.toml` (`hd-sprites` disabled, no
     texture pack/view) for original-only.
   Staging is compared file-by-file with `release/v3.0.0/staging_manifest.tsv`.
   Only expected differences are allowed (`eboot.bin` if not the historical
   binary; H3P/layers/state depending on profile); anything else aborts.
7. **Packing**: `ps5-dump-forge-cli convert <stage> --to ffpkg -o <out>
   --full-verify`, then `inspect --json` (title id, 33/31 files, no findings).
   Writes `<out>.build.json` with profile, disc/eboot/H3P hashes, staging
   diff, FFPKG size/SHA-256, historical comparison, attribution links, and
   whether FPS OSD default is off in source.
8. **Cleanup**: scratch under `--out-dir` (or `--work-dir`) removed on success
   unless `--keep-work`; on failure the script stops before heavy work where
   possible and keeps scratch for diagnosis.

Output names default to
`PPSA99222-herc-local-<UTC-YYYYMMDD-HHMMSS>-<eboot8>.ffpkg` (stem ≤ 63 bytes,
same mount limit as the reference name).  Existing output is never overwritten
without `--force`.

## Content profiles and expected staging differences

| Profile | Condition | Files | Expected differences vs historical manifest |
|---|---|---|---|
| `original_only` | no `--hd-pack`/`--hd-archive` | 31 | missing H3P + view `layers.txt`; `mods/state.toml` changed (HD disabled); `eboot.bin` changed if not historical |
| `hd_cartoon_reference` | H3P SHA-256 `cd1665…` + `variants/hero-redraw` | 33 | none (if historical eboot and Redump disc) |
| `hd_cartoon_custom` | another valid H3P with redraw variants | 33 | H3P may differ; `eboot.bin` if not historical |
| `hd_only` | pack/archive has no `variants/hero-redraw` | 32 | view `layers.txt` missing; `mods/state.toml` changed to base pack; H3P may differ; `eboot.bin` if not historical |

**Identical HD/CARTOON content requires the external pack** (companion H3P or
official loose files).  The Git repository alone builds only original-only.

## Hash expectations — historical reference vs current HEAD

- The historical accepted rofix4 image (`eboot.bin` `c0babac7…`, FFPKG
  `09b39056…`) was built **before** the FPS OSD default change.  Supplying that
  historical eboot + identical Redump disc + companion H3P (`cd1665…`) +
  `libc.prx` (`e6ff45d1…`) with `ps5-dump-forge-cli` 0.7.2 reproduces the
  historical FFPKG byte-for-byte (`09b39056…`) — validated locally; this is
  reference reproduction, not a build from current HEAD.
- Building eboot from **current HEAD** applies the FPS-OSD-default-OFF change,
  so the eboot and resulting FFPKG SHA-256 must be recorded from that build
  and are **not** claimed to equal the historical hashes.  `release/v3.0.0/`
  and `docs/RELEASE_v3.0.0.md` keep the historical hashes as reference only.

## Validation completed on this host (2026-12-30)

Authorized local dependencies available for validation: Redump SCES-00891
`.cue`/`.bin`, official upstream HD+CARTOON loose pack and companion H3P,
historical accepted `eboot.bin`/`eboot.elf`, `libc.prx` from the external
ps5-homebrew-ui template, and `ps5-dump-forge-cli` 0.7.2.  **Not available
locally:** the full PS5 build toolchain/SDK (so no eboot was compiled from
current HEAD here).

Validated on 2026-12-30:

1. **Working tree and fresh clone** — `python3 scripts/check_host.py
   --with-companion --with-archive` (with `HERC_COMPANION_DIR`,
   `HERC_TEST_H3P`, `HERC_TEST_DISC_DIR` pointing at the local authorized
   files for the clone): all self-contained tests PASS, including
   `test_fps_overlay_default.py`, companion H3P full-payload verification,
   and the optional full 2.2 GiB archive test.
2. **Fresh clone, `--hd-archive` end-to-end** (historical eboot + external
   libc.prx + forge 0.7.2 + local Redump disc):
   `python3 scripts/package_local.py --disc <cue> --hd-archive
   ../hercules-recompiled-ps5-assets/SCES-00891.h3p --eboot <historical>
   --libc-prx <external> --ffpkg-tool <external> --out-dir <scratch>` —
   completed in ~59 s: staging 33 files / 2,762,231,730 bytes, zero
   differences vs historical manifest, FFPKG 2,838,822,912 bytes SHA-256
   `09b39056e70f7e09635b41a690674143e399b2eadc1be86b70c670152a3a9728`
   (matches historical reference; `inspect` no findings; clone worktree clean).
3. **Fresh clone, original-only end-to-end** — same command without
   `--hd-archive`: staged 31 files / 489,330,515 bytes, H3P and view
   `layers.txt` absent, `mods/state.toml` changed via
   `state-original.toml` (`hd-sprites` disabled); FFPKG 563,150,848 bytes,
   SHA-256 `8521b0d61903a9cc2f55f33cf77d3d055110085719c219cc736fb4d0dc4f143c`
   (with the historical eboot; scratch test output only, not a published
   release; clone worktree clean).
4. **Working tree, `--hd-pack` stage-only** — built H3P locally from the
   official 306,266-PNG loose pack in ~2.5 min; output SHA-256 `cd1665…`,
   size 2,272,900,269, 306,270 entries; staging matched the historical
   manifest with zero differences.
5. **Fresh clone, no `--eboot`** — validates the disc first, then stops with
   exit code 2 at the PS5 build prerequisite check listing the missing
   external inputs before any HD/staging/packing work (this host has no PS5
   SDK/LLVM/RADV/OpenGL SDK/ps5-homebrew-ui).  No eboot could therefore be
   compiled from current HEAD here, so no new eboot/FFPKG hash for the
   FPS-OSD-OFF build is claimed; only the FPS source change and its host test
   are verified.
