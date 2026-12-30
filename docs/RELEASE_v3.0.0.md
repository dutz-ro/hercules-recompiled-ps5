# Hercules Recompiled PS5 v3.0.0 (`v3-rofix4`) — historical accepted reference

> **Historical reference status.** The hashes below identify the originally
> accepted rofix4 image, built before the local packaging flow and the FPS-OSD
> default change.  That installed/reference image is preserved untouched and
> remains the acceptance record.  Current repository HEAD (tag `v3.0.1-local`)
> removes the forced `PSX_FPS_TELEMETRY=1` in `ps5port/herc_ps5_main.c`, so the
> visible FPS OSD defaults OFF; an eboot/FFPKG rebuilt from HEAD is expected to
> have different hashes, and no byte identity with the historical image is
> claimed.  See `docs/LOCAL_PACKAGING.md` and `release/v3.0.0/release.json`
> (`artifact_status: historical_reference_only`).

Accepted: 2026-12-30.  Title: **Hercules Recompiled** (`PPSA99222`), native PS5
homebrew title on psxrecomp 2a4824f / Hercules Recompiled 0.5.12, PAL
SCES-00891.

## Historical artifacts (external, verified offline)

| Item | Value |
|---|---|
| `eboot.bin` SELF | size 60,865,597 B; SHA-256 `c0babac732dcea9eb309687ec246aa5cc03645e3af24af714e76cd86d00d0f4d`; magic `4f153d1d000101120101000060051005` |
| `eboot.elf` | size 63,304,856 B; SHA-256 `40d0886984a63c46aaea72adcf2e34e619cf57bb1e817513df5cb4cbc0981767` |
| FFPKG | `PPSA99222-hercules-recompiled-v3rofix4-20261230-1100Z-c0babac7.ffpkg`; size 2,838,822,912 B; SHA-256 `09b39056e70f7e09635b41a690674143e399b2eadc1be86b70c670152a3a9728` |
| H3P archive | size 2,272,900,269 B; SHA-256 `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`; 306,270 entries |
| `sce_sys/icon0.png` | size 400,481 B; SHA-256 `6fadf54ca19d306b7b85005e217b6f5e54ab428697455560b91de7885e3fb0ee` |
| staging | 33 files, 2,762,231,730 logical bytes, 4 empty dirs (`assets/fonts`, `assets/img`, `cache`, `saves`) |
| image re-read | all 33 files hashed in-stream from finished FFPKG match staging; inspect: no findings; file list/sizes match |

Release metadata and full per-file hashes: `release/v3.0.0/release.json`,
`release/v3.0.0/staging_manifest.tsv`, `release/v3.0.0/build_summary.json`,
`release/v3.0.0/image_contents_report.json`.

## Build

- Vulkan/RADV build (`HERC_VULKAN=1`), 197 sources, `197/197 compiled in 77s,
  0 failed`, linked 143.3 MB, signed SELF.  Compiled from
  `herc-src/port` (SCES-00891 with generated static recompilation), `ps5port`
  and `ps5port/overrides/texture_image_decode.cpp`; trusted-plugin manifests
  staged from `herc-src/port/mods/preloaded/packages`.
- Toolchain pins/hashes: `release/v3.0.0/external_toolchain_manifest.tsv`.
- Generated Vulkan shader header from the accepted build:
  `ps5port/vkgen/vk_shaders_spv.h`
  (SHA-256 `690fc7d39d7106a0f9cee843b8fa1a067870c8ea8a5a4abc541288a36414d122`).

## What rofix4 changed (no other runtime behavior changes)

1. **Bounded sync decode gate** — `duckstation_texture_pack.{h,cpp}` carries
   `encoded_size` from H3P index metadata (or loose stat).  The synchronous
   decode path (`duck_texture_pack_decode_now`, 96 KiB cap) checks declared size
   before reading; oversized entries return `HD_TEXTURE_LOOKUP_NONE` (skip, not
   error) and log deduped `hd_sync_skip`.  The background worker still decodes
   large payloads and logs `hd_worker_ok` / bounded `hd_decode`; genuine
   read/CRC/decode failures log `hd_decode_fail` / `hd_worker_fail`.  The 96 KiB
   threshold was **not** raised.  Loose/archive decode parity is unchanged.
2. **Renderer/present telemetry compiled in** — direct file telemetry for
   `renderer_config`, `sdl_window`, `renderer_vulkan*`, `renderer_init`,
   `renderer_active`, `present_first`, periodic `present`, `hd_vk` (atlas,
   batches, acquire reasons, cache/uploads/pages), `present_slow`, `hd_upload`,
   `hd_authority`; layer-tagged `hd_use` in `gpu_hd_textures.cpp`.
3. **One-shot final frame capture** — after `vk_osd_blit()` and before
   `PRESENT_SRC`, automatically once after 60 presented vblank frames in live
   gameplay (level 1..11, demo=0) or via marker
   `$PSX_DATA_DIR/herc_final_frame_shot`; writes
   `$PSX_DATA_DIR/herc_final_frame.ppm` with checked writes and
   `capture_request` / `capture_final` events.  Capture markers/outputs now use
   writable data paths rather than read-only `/app0`.

The earlier rofix/rofix2/rofix3 fixes are also included: read-only mounted-image
storage/startup (`herc_ps5_storage.{c,h}`, `herc_telemetry.{c,h}`,
`herc_ps5_main.c`, runtime/launcher data-root handling), H3P archive support,
and `libc_shims`/SDL/Vulkan port layer.

## Offline verification recorded for rofix4

- `tests/test_ro_hd_config.py` (against the real accepted H3P archive and
  post-run fixture config, read-only `app0` simulation) — PASS:
  - 2,849 derived Level PNGs above 96 KiB (98,309–2,091,424 B); all 2,849
    payloads read through the runtime H3P reader with CRC+PNG signature check
    (1,158,390,829 B in 2.68 s).
  - sync gate: one small entry decodes synchronously; both previously failing
    L1_1 entries (1,508,710 B and 1,596,506 B) plus min/max boundary entries
    return skip (`hd_sync_skip`), not error.
  - worker decode: the two failed L1_1 entries (1024x1024 hash
    `448d89e940c183ba`, 768x1024 hash `326a1d207278aadd`), 9 representative
    levels (`L0_1, L11_1, L1_1, L3_1, L4_1, L5_1, L6_1, L7_1, L9_1`) and both
    boundary entries (98,309 B / 2,091,424 B) decode via worker; level
    telemetry had `hd_worker_ok=13`, `hd_sync_skip=4`, no decode/worker
    failures.
  - HD and CARTOON sample decode hashes differ; >2 GiB archive tail entry read
    (`archive_read_hi ok=1`); after-run resolver and explicit Original cases
    pass; read-only menu creates generated views in writable data root
    (levels+hud 7,704; hud 1,932 replacements) and leaves the app tree
    byte-identical.
- `tests/test_hd_pack_archive.py` — H3P builder/verifier/corrupt-input
  rejection set (bad magic, truncation, header/index/payload CRC, overlap, out
  of bounds, unsorted, reserved fields, unaligned offsets, flags, unsafe path,
  unterminated path) + valid crafted archive PASS.
- `tests/test_readonly_image.py` — PASS (read-only `app0` + writable
  `download0`, stdio redirect, startup harness, both-read-only survival).
- `tests/test_telemetry.py` — PASS.
- Previously recorded for the same H3P/runtime: `test_texture_archive` loose vs
  H3P parity across all layers, 120/120 random raw+decode equal, 480/480
  concurrent reads+decode equal to loose.

## Changes on current HEAD after the historical reference (tag `v3.0.1-local`)

- **Visible FPS OSD defaults OFF.**  The historical reference binary forced
  `PSX_FPS_TELEMETRY=1` in `ps5port/herc_ps5_main.c`, which made `main.cpp`
  call `host_osd_set_status("Game … FPS …")` every second; the PS5 build
  (`PSX_HOST_OSD_VISUAL=1`) rasterized that status in `host_osd.c` and
  `gpu_vk_renderer.c` copied it onto the swapchain in `vk_osd_blit()` before
  present.  Current HEAD removes only that forced `setenv`: the default has no
  FPS panel; a caller-supplied `PSX_FPS_TELEMETRY=1` or the existing
  `DisplayPerf` key (F) still enables toggles it live.  HUD and menus are not
  disabled, and no explicit user setting is overridden.
- **Working local backup → compact FFPKG flow** (`scripts/package_local.py`),
  local original-only/HD-only state templates, companion H3P asset pinning and
  attribution docs.
- **Verification:** `tests/test_fps_overlay_default.py` traces the visible OSD
  path and runs the real `herc_ps5_main.c` startup harness (default env
  unset; explicit `1`/`0` preserved).  Full local packaging was validated with
  local authorized inputs and the historical eboot (reproduced FFPKG
  `09b39056…`); building eboot from HEAD needs the external PS5 toolchain/SDK,
  which was not available on this host.  No new eboot/FFPKG hash is claimed.

## Limitations

- No PS5 Vulkan/RADV execution is possible on the build/host machine.  The
  console-side acceptance of rofix4 comes from the user's final test session;
  host evidence covers startup/storage/H3P/decoder/worker/menu/telemetry only.
- `test_ro_hd_config.py` needs the 2.2 GiB H3P archive and is therefore
  optional in a clean clone (`HERC_TEST_H3P=... scripts/check_host.py
  --with-archive`).  The self-contained checks do not require it.
- The accepted eboot/FFPKG/H3P/disc are intentionally not in Git.
- Historical engineering reports under `docs/evidence/` had build-host paths
  replaced with placeholders; hashes and measurements are unchanged.
