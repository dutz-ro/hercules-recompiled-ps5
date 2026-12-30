<!-- Historical rofix4 engineering report, paths sanitized for this repository.
     Final verified artifacts: see release/v3.0.0/release.json. -->

# Hercules v3 mounted-.ffpkg startup diagnosis (offline)

## Concrete findings

1. **The mounted v3 `.ffpkg` is read-only.** Existing console evidence
   `ps5native/swap-trace/v3-image-1798619569/postrun-mount.log` reports
   `read_only:true`, `kernel_ro:true` for the image source. The game log read
   from the image was 0 bytes.
2. **`herc_ps5_main.c` assumed `/app0` writable and used the unsafe `freopen`
   pattern.** On a read-only `/app0`, `freopen("/app0/psxrecomp.log","w",stdout)`
   fails; per C `freopen` semantics the stream is closed on failure, while the
   PS5 stdio macros use `__stdoutp`/`__stderrp` (`stdio.h`: `#define stdout
   __stdoutp`, `#define stderr __stderrp`). The old code then unconditionally
   assigned `__stderrp = __stdoutp`, called `setvbuf(stderr,...)`, and printed
   through the now-invalid stdio pointer, explaining the exit before any runtime
   log. `raw_log` also opened `/app0/psxrecomp.log` and failed silently.
3. **Temporary/cache/save paths assumed `/app0` writable.** `TMPDIR` and friends
   were `/app0/cache`; `settings.toml`, `launcher.ini`, `mods/state.toml`,
   `input.ini`, `keybinds.ini`, `saves/`, savestates, game-options state,
   overlay cache and launcher view folders were read/written next to the
   executable (`/app0`). `/app0` is read-only in the mounted image.
4. **Executable format was checked and is not the differentiator.** Both v2 and
   v3 use the same fake-signed SELF container (`4f153d1d`, 0x1D3D154F, 60 MB),
   which `ps5upload-fpkg` classifies as a launchable SELF wrapper
   (`source.rs` accepts `SELF_PS4`/`SELF_PS5`); `ps5-dump-forge-cli inspect` on
   the v3 image reports `findings: []`, `unsigned: []`. The same wrapper
   launched successfully from the writable folder install. No loader/system or
   executable-format workaround was made.

## Smallest app-level fix

- New `ps5port/herc_ps5_storage.{c,h}`:
  - probes `/app0` for writability; if writable (folder install), **keeps the
    exact legacy layout** (`data_dir=/app0`, no seeding);
  - if `/app0` is read-only (mounted `.ffpkg`), uses the title sandbox's
    supported writable `/download0` as `data_dir` (same root exposed by
    `SDL_GetPrefPath`), creates `cache/`, `cache/mesa/`, `saves/`, `mods/`,
    seeds only missing small user-config files from `/app0` (never overwrites
    existing data), opens `<data_dir>/psxrecomp.log`, and exports
    `PSX_DATA_DIR`, `TMPDIR/TMP/TEMP/TEMPDIR`, `XDG_CACHE_HOME`,
    `MESA_SHADER_CACHE_DIR`, `PSX_KEYBINDS_INI`;
  - redirects stdio with `dup2(log_fd, 1/2)` only after the log is open; **no
    `freopen` anywhere**; on failure leaves stdout/stderr valid.
- `ps5port/herc_ps5_main.c`: uses the storage module, logs startup data/log
  path, builds `argv[0]` from the app dir, no longer calls `freopen` or hardcodes
  `/app0/cache` for temp.
- `psxrecomp/runtime/src/main.cpp`: `PSX_DATA_DIR`-aware user/writable helpers;
  `settings.toml`, `bios.cfg`/`disc.cfg`, `input.ini`, memcard/save directory,
  game-options state, overlay cache/capture directory use the writable data
  root; immutable assets/disc/BIOS/game.toml remain read from `/app0`.
- `psxrecomp/runtime/src/mod_packages.{h,cpp}` + `mod_runtime.cpp`: optional
  `state_root_` for `mods/state.toml` (data dir first, fallback read from
  `/app0`), default texture-pack folder under data dir on read-only image.
- `launcher_native/hl_launcher.cpp`: writes `settings.toml`, `launcher.ini`,
  `mods/state.toml`, disc sidecars, save/state paths and view folders under the
  writable data root; keeps reading the read-only archive/disc/art from `/app0`.
  View `layers.txt` still uses the `/app0` archive base path, so generated views
  load H3P from the read-only image while living under `/download0`.
- `ps5port/build_ps5.py`: compiles `herc_ps5_storage.c`.

## Off-device read-only image tests added and passing

- `tests/test_readonly_image.py` (`PASS: read-only image storage + herc_ps5_main
  startup harness`):
  - simulates read-only `/app0` (`chmod 0555/0444`) + writable `/download0`;
  - verifies `data_dir=/download0`, seed copy, cache/saves/mods creation, env
    exports, second-run no-overwrite, stdio redirect into `psxrecomp.log`;
  - compiles and runs the real `herc_ps5_main.c` with temp read-only app dir and
    writable data dir; confirms `main() entered`, `herc_main_called`, stderr,
    exit log all written to `data/psxrecomp.log`, none in app dir;
  - tests writable folder path keeps legacy `/app0` layout;
  - tests both-read-only case does not crash and stdout/stderr remain valid.
- Focused launcher read-only test (host menu harness, same v3 archive):
  `hostfix-ro` (`chmod 0555/0444`) + `PSX_DATA_DIR=data-ro-seeded`:
  - app tree hashes before/after identical (no writes in image);
  - level-select wrote data `mods/state.toml` preserving features;
  - gfx option changes wrote data `launcher.ini` and created data view dirs
    `data/mods/texture-packs/SCES-00891.view-{levels+hud,hud}/layers.txt`;
  - runtime `duck_texture_pack_create` loaded those data views against the
    read-only archive base: `1932` (hud) and `7704` (levels+hud) replacements.
- Host archive resolver/read/decode parity tests from v3 remain unchanged and
  pass; H3P archive SHA is unchanged.
- Off-device limitation: cannot execute the PS5 Vulkan/RADV binary on the host;
  these tests exercise the real startup path/stdio/storage code and launcher
  logic, not console graphics. No console operations were performed.

## Candidate / preservation

- Clean isolated Vulkan build (new build dir, 196/196 sources compiled, 0 failed,
  linked 143.3 MB):
  - remote `herc_build_vk_ro/dist/PPSA99222/eboot.bin`
    `a134c8c7bfd7b0f146936e04cd1e216bf05e0ce77593dc53f4a623fd70e6ce14`,
    size 60,836,349; ELF `27f9251d03ea2a7bb9bd5a59bc2d4c86bc2b42248df06b75b062c441bf587a1a`
  - local `<workspace>/out/v3-rofix-bin/eboot.bin` + `eboot.elf`.
- Published v2/v3 packages were not modified:
  - v2 ffpkg still `841c03ac…` (`herc_release_buildhost_20261230-0635Z`)
  - v3 ffpkg still `0d05e3c7…` (`herc_release_buildhost_v3-compact_20261230-0705Z`)
  - v2 source/build `<build-host>/herc_native` untouched; published release folders
    untouched; no Storage Box write; personal save backups untouched; no console
    operations, launch, or republish.
