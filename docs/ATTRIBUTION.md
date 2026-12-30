# Visual asset attribution and companion H3P asset

The PS5 port source in this repository contains **no HD/CARTOON artwork**.
The user-facing HD and CARTOON graphics are game-derived visual content
published by the upstream **Hercules Recompiled** project.  Our team did not
create, upscale, redraw or license that artwork; our only work on the archive
is deterministic repackaging into the H3P v1 container used by the PS5 port.
**No prebuilt H3P archive is hosted in this GitHub repository or published in
the upstream release.**  Download the official loose pack from the
[upstream `hd-packs` release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs),
or build the H3P archive locally from those official files.

## Verified durable companion asset (outside Git objects)

To make a complete local package without recreating the archive, a verified
visual-only H3P asset can be kept alongside this Git project as a
source-available local companion (not hosted in this repository):

| | |
|---|---|
| Path | Sibling folder outside this repository: `../hercules-recompiled-ps5-assets/SCES-00891.h3p` (not tracked by Git, not part of this source snapshot) |
| Availability | **Not hosted in this GitHub repository** and no public prebuilt-H3P download is published upstream; local companion only. Rebuild from the official upstream assets below. |
| Size | `2,272,900,269` bytes |
| SHA-256 | `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a` |
| Checksum file | `../hercules-recompiled-ps5-assets/SCES-00891.h3p.sha256` |
| Adjacent credits | `../hercules-recompiled-ps5-assets/CREDITS.md`, `../hercules-recompiled-ps5-assets/README.md` |
| Contents | 306,270 entries: 306,266 PNGs + 3 JSON + 1 YAML — `replacements/levels` 5,773; `replacements/hud` 1,932; `replacements/sprites` 247,441; `variants/hero-redraw` 51,121; `config.yaml`, `cartoon-release.json`, `hd-release.json` |
| Excluded | no audio, music, recordings, FMV, disc image, executable, save or personal data |
| Pin / metadata in repo | `release/local/companion-asset.json`, `release/v3.0.0/release.json` (`h3p_texture_archive`) |
| Verify | `python3 scripts/verify_companion_asset.py` (size, SHA-256, full payload CRC, entry types, upstream marker hashes) |

The asset is **not tracked by Git** (`.gitignore` excludes `*.h3p`).  Put it
back at the sibling path if moving the project, or pass its location with
`--hd-archive`.

## Official upstream source and links

- **Upstream project:** Hercules Recompiled —
  https://github.com/obaidr1/hercules-recompiled
- **Official HD/CARTOON pack release:**
  https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs
  (tag `hd-packs`, release commit
  `f2cbbf5f0874fd03f93f36bd57aec66f04080a8e`, published 2026-10-14 by
  `obaidr1`; marked pre-release; 36 assets, none of them a prebuilt H3P)
- **Official checksum list:**
  [`SHA256SUMS.txt`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/SHA256SUMS.txt)
  (copy retained at `../hercules-recompiled-ps5-assets/upstream-release/SHA256SUMS.txt`)

SCES-00891 release components consumed (and their official SHA-256 values,
matching the pack's own release marker JSONs and `SHA256SUMS.txt`):

| Official asset | Size | SHA-256 | Marker in pack |
|---|---|---|---|
| [`cartoon-SCES-00891.tar`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/cartoon-SCES-00891.tar) | 585,338,880 B | `afb05bcd328fb7017bd06ab0e90ddd07aab31fd2186a8679f363e4c86068154f` | `cartoon-release.json` `sha256` |
| [`hd-SCES-00891-core.tar.xz`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/hd-SCES-00891-core.tar.xz) | 237,596,008 B | `f8eb93fcbd28cde03fd50e9756468519fa25c89ab4307cd981a0f6397b9bd9bc` | `hd-release.json` `core` |
| [`hd-SCES-00891-levels.tar`](https://github.com/obaidr1/hercules-recompiled/releases/download/hd-packs/hd-SCES-00891-levels.tar) | 1,323,100,160 B | `400dfd7c070a11aa98c45e039a851534df6943b9c10b641af732585812903df5` | `hd-release.json` `levels` |

The upstream release page states: *"HD replacement textures for the five PAL
versions (SCES-00891 EN, -00892 FR, -00893 DE, -00894 IT, -00895 ES). The
launcher downloads the pack matching the player's own disc; movies, sound and
the game itself always come from that disc."*

## Scoped credits (no invented artists or licences)

From the upstream README (current `main`, accessed 2026-12-30; preserved at
`herc-src/UPSTREAM_README.md`) and the `hd-packs` release page:

- **HD textures (scenery/levels, HUD, sprites):** produced and published by the
  upstream **Hercules Recompiled** project (`obaidr1/hercules-recompiled`) as
  upscaled graphics from the game's own art.  The upstream README names the
  upscaling models used by its pack builder:
  - **IllustrationJaNai** — https://github.com/the-database/MangaJaNai,
    CC BY-NC-SA 4.0;
  - **HDcube** — https://github.com/Venomalia/HDcube.
  The upstream README states the model weight files are downloaded by the
  player and *"their licences forbid redistribution"*; no model weights are
  included in this repository or the companion asset.  We do not claim a
  separate licence for the HD texture output beyond the upstream release and
  the underlying game rights.
- **CARTOON (`variants/hero-redraw`, 51,121 entries for SCES-00891):** from the
  same upstream release, asset `cartoon-SCES-00891.tar`.  Upstream's README
  describes it as *"a hand-finished redraw of Hercules, the muses and more
  (over 1,000 frames)"*, downloaded with the HD graphics or on its own.
  Neither the upstream README, the release page, nor
  `cartoon-release.json` names an individual CARTOON artist, contributor, or
  separate licence; we therefore credit only the upstream **Hercules
  Recompiled** project (`obaidr1/hercules-recompiled`, `hd-packs` release) and
  do not invent an artist or licence.  We do not describe CARTOON as
  AI/upscaler output; "hand-finished redraw" is upstream's description.
- **H3P container:** a local repackaging built with this repository's
  `herc-src/decomp/tools/hd_pack_archive.py build` from the official loose
  SCES-00891 HD+CARTOON files linked above.  It preserves PNG bytes and
  relative paths exactly; the container is not an upstream-published file and
  is not hosted in this GitHub repository.  The local scratch build inputs are
  reproducible from the official assets above (their pins are recorded in
  `release/local/companion-asset.json`).
- **Upstream code licence:** upstream README: *"The framework in
  `port/psxrecomp` and the patches against it are under the PolyForm
  Noncommercial License 1.0.0 ... The repository's own code has no license
  file yet."*  The psxrecomp licence text is preserved at
  `herc-src/port/psxrecomp/LICENSE`; third-party notices are preserved under
  `herc-src/port/psxrecomp/`.
- **Rights holders:** all Hercules game artwork, characters, sound and code
  remain the property of their respective rights holders.  Fan project, not
  affiliated with or endorsed by Disney or Sony.  Use only with your own
  legally obtained copy of the game and under the upstream release's terms.

## Using the companion H3P directly (no recreation)

`scripts/package_local.py` accepts `--hd-archive` and verifies the archive
(index + full payload CRC, visual-only entry types, pinned SHA-256/size and
upstream marker hashes) before staging:

```sh
python3 scripts/package_local.py \
    --disc /path/to/SCES-00891.cue \
    --hd-archive ../hercules-recompiled-ps5-assets/SCES-00891.h3p \
    --eboot /path/to/eboot.bin --libc-prx /path/to/libc.prx \
    --ffpkg-tool /path/to/ps5-dump-forge-cli \
    --out-dir /path/to/output
```

- **Original-only** (no HD/CARTOON): omit `--hd-archive`/`--hd-pack`.  The
  resulting state disables HD sprites and includes no texture pack.
- **Identical HD/CARTOON content** requires the external pack: either the
  companion H3P above when present locally (`--hd-archive`) or the
  [upstream release](https://github.com/obaidr1/hercules-recompiled/releases/tag/hd-packs)'s
  official loose HD+CARTOON files (`--hd-pack DIR|ZIP`, which rebuilds an H3P
  whose SHA-256 should equal `cd16651a…` if the loose files are identical).
- Another verified H3P archive can be passed to `--hd-archive`; the build
  manifest records whether it matches the pinned reference hash and whether
  CARTOON variants are present.
