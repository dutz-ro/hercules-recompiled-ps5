# Publication snapshot — what is included, what was left out, and audit notes

This repository is a **public, source-only snapshot** prepared for review and published
on GitHub. It is not a release and no binary, package or game data is published here. The
local working repository it was exported from was left untouched.

## Export provenance

- Source: separate local working repository at commit
  `fbdbf89574995fbd1aa6d41cea2414ec7c178802` (tree
  `ee88ab80d0c28fd71f7b9405d5c93f8bf2b9fa3d`), branch `main`, 2,878 tracked files.
- Export: the tracked tree was extracted with `git archive`, filtered as listed below, and
  committed as a **new single root commit** (no parent, no old tags or old blobs). The old
  history is not published, so removed material cannot be recovered from this repository's
  history.
- Original local repository: untouched (not rewritten, no remote added, no files deleted).

## Omitted from this snapshot

| Path | Files | Bytes | Why |
|---|---:|---:|---|
| `herc-src/port/versions/SCES-00891/generated/` | 30 | 142,768,265 | Static recompiler output (the game's translated program code) derived from the copyrighted disc. Upstream keeps generated output out of Git; regenerate it from your own PAL SCES-00891 backup (see `BUILDING.md` § *Static recompilation inputs*). |
| `herc-src/port/psxrecomp/overlay_toolchain/**/*.{exe,dll,pyd,a,cat}` | 38 | 22,641,471 | Prebuilt Windows Python / TinyCC overlay binaries. Not needed for the PS5 build and not source. Scripts, headers and license notices are kept. |
| `herc-src/port/psxrecomp/docs/assets/games/`, `.../docs/assets/widescreen/` | 9 | 4,736,100 | Upstream psxrecomp documentation screenshots of other commercial games (Ape Escape, Mega Man X4/X5/X6, Tomba, Tomba 2). Copyrighted game imagery; omitted. |

Notable files that were **never** in Git and remain outside it: disc backup, HD/CARTOON
texture pack, H3P archive, `eboot.bin`/`eboot.elf`, FFPKG, logs, saves, external PS5
toolchains/SDKs, built objects and scratch trees.

The export also keeps no old Git history, so the earlier import commit (which contained the
omitted generated game code) is not reachable from this repository.

## Sanitized in the export

- `README.md` — rewritten as a simple public-facing overview.
- `NOTICE.md` — rewritten: explicit license map, third-party credits, known gaps, omissions.
- `BUILDING.md` — generated game code documented as omitted, with actionable
  own-backup regeneration steps (`ensure-emitters` → `verify-disc` → `generate`,
  prerequisites, and offline `--no-toolchain-download`); local/build-host paths
  replaced with generic descriptions. `README.md` lists the hardware-confirmed
  in-game menu chords (**Touchpad + Options** or **L3 + R3**).
- `docs/ATTRIBUTION.md` — absolute local path replaced with a relative, outside-repository
  description; `/var/tmp` wording generalized.
- `release/v3.0.0/release.json` — local workspace path, remote build-host path and build-host
  release-directory identifier sanitized (hashes and fields unchanged).
- `release/v3.0.0/build_summary.json`, `release/v3.0.0/candidate_stage_report.json`,
  `docs/evidence/readonly_image_fix.md` — build-host identifier in historical release
  directory names replaced with `buildhost` (hashes/measurements unchanged).
- `.gitignore` — ignores `herc-src/port/versions/*/generated/` so regenerated game code
  stays out of Git.
- `ps5port/build_ps5.py`, `scripts/package_local.py` — explicit error message when the
  omitted generated game code is missing; no other behaviour changed.

## Added license / provenance files

- `LICENSE` — exact, unmodified GNU GPL v3.0 text, byte-identical to Longshot Oberon's
  `LICENSE` (35,149 bytes, SHA-256
  `3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986`).
- `licenses/Longshot-Oberon-GPL-3.0.txt` — identical copy; `licenses/README.md` — provenance.
- `docs/PUBLICATION_SNAPSHOT.md` — this file.

## Audit results (2026-12-30)

- **Secrets/keys:** scans of the exported tree (and of all commits in the original local
  history) for GitHub tokens, AWS keys, private key blocks, API-secret patterns and common
  credential file names returned no findings. No `.env`, key, certificate, credential or
  log file is tracked. Untracked log files present in the original working directory were
  not exported.
- **Host/user paths:** after sanitization, no occurrences of the local username/home path,
  local scratch workspace, remote build workspace, build-host identifier or provider name
  in the exported tree (outside `.git`). Remaining `/home/...`/`C:\Users\...` strings in the
  tree are generic upstream documentation examples (e.g. SDL3 comments, ELFIO example).
- **Copyrighted media:** no disc image, ROM, audio, music, video, saves, HD/CARTOON artwork,
  H3P, FFPKG, `eboot.bin`/ELF or packaged release is present. The 9 third-party game
  screenshots from psxrecomp docs were removed. Remaining images are the project icon,
  splash and abstract backgrounds, OpenBIOS (MIT), third-party project logos, psxrecomp
  documentation UI screenshots, synthetic texture test fixtures, and vendored MIT
  ELFIO/fmt documentation assets.
- **Binaries remaining:** OpenBIOS `openbios.bin` (MIT, runtime BIOS), project icon/DDS
  assets, vendored MIT ELFIO test ELF specimens and docs, fmt docs fonts/images, synthetic
  test fixtures, and two pinned third-party **source** archives (libchdr BSD-3-Clause,
  libjuice MPL-2.0). No game code or prebuilt game title exists in the snapshot.
- **Offensive / exploit tooling:** no exploit, payload, jailbreak, piracy or console
  deployment tooling is included; the project's PS5 scripts perform no downloads, uploads or
  console operations. The vendored upstream `psxrecomp_cli.py` can optionally fetch its own
  `cmake-clang-v1` toolchain pack unless `--no-toolchain-download` is passed (the
  `BUILDING.md` regeneration commands pass it).
- **Licensing:** exact Longshot Oberon GPL-3.0 text included and scoped to eligible
  authored PS5 port changes only; psxrecomp PolyForm Noncommercial 1.0.0 text and
  third-party notices preserved; upstream Hercules Recompiled has no license file (known
  gap, stated); GPL-3.0 / PolyForm Noncommercial combination gap stated; HD/CARTOON rights
  gap stated.
- **Host checks on the export (before committing):**
  - `python3 scripts/verify_release.py` → PASS (all 7 title configuration hashes match the
    accepted staging manifest; historical metadata intact).
  - `python3 scripts/check_host.py` → PASS (H3P builder/corrupt-rejection, telemetry,
    read-only image startup, FPS OSD default OFF, PS5 hidden Window/Fullscreen row).
    The optional full 2.2 GiB H3P archive integration test was skipped (no archive in this
    source-only snapshot), as expected.
- **Regeneration path check:** on a clone of this snapshot,
  `python3 psxrecomp/psxrecomp_cli.py ensure-emitters --project-root . --no-download`
  (run from `herc-src/port/versions/SCES-00891`) built `psxrecomp-game` and
  `psxrecomp-bios` from the bundled `psxrecomp/recompiler/` sources with system
  CMake/Ninja/compiler (exit 0), and `generate ... --no-toolchain-download` reached the
  disc check normally. The full `generate` run was not executed here because no PAL
  SCES-00891 disc backup is present in this environment; its prerequisites are
  Python 3.11+, CMake, Ninja and `gcc`/`clang`, documented in `BUILDING.md`.
- **Public asset and link audit (2026-12-30):** the official upstream
  [`hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)
  is publicly reachable (tag `hd-packs`, 36 assets, including
  `hd-SCES-00891-core.tar.xz`, `hd-SCES-00891-levels.tar`,
  `cartoon-SCES-00891.tar` and `SHA256SUMS.txt`; the official checksum list
  matches the local copy). No prebuilt `SCES-00891.h3p` is published in the
  upstream release or in this repository. The verified H3P container
  (2,272,900,269 bytes, SHA-256
  `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`,
  306,270 visual-only entries) remains a source-available local companion
  outside Git; it and the local FFPKG package are not hosted or linked here.
  README/BUILDING/NOTICE/ATTRIBUTION link to the public upstream artwork
  release; no HD/CARTOON artwork, H3P binary or private-host URL was added to
  the repository.
- **Visibility:** the repository was made public and the public endpoint was
  cloned fresh to re-check visibility, `main` SHA, tracked tree SHA, file
  inventory and the same audit scans.
