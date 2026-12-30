<!-- Historical rofix4 engineering report, paths sanitized for this repository.
     Final verified artifacts: see release/v3.0.0/release.json. -->

# rofix4 — bounded sync-gate fix, worker decode evidence, renderer/present telemetry + final-frame capture

## 1. rofix2 mounted evidence diagnosis

### 1a. `archive entry exceeds bounded read size` (two L1_1 textures, 32 events)

Exact caller chain:
- `gpu_hd_textures.cpp: acquire_draw()` matched a Duck texture pack entry, called
  `duck_texture_pack_request_decode()` (queueing the **asynchronous worker** with
  `kMaxEncoded = 64 MiB`), then tried the synchronous fast path:
  `duck_texture_pack_decode_now(pack, entry_id, kSyncDecodeMaxBytes)` with
  `kSyncDecodeMaxBytes = 96 KiB`.
- `duck_texture_pack_decode_now()` passed `max_encoded = 96 KiB` into
  `decode_entry_image()` -> `herc_pack_archive_read_entry(..., max_size = 96 KiB)`.
- For the two L1_1 level PNGs, sizes were **1,508,710** and **1,596,506** bytes
  (archive indices 1964 and 1983, in `replacements/levels/L1_1/`). The archive
  reader correctly refused to read a full payload above its bound before touching
  bytes (`enc=0`, `read_ms=0`). This was **not** a metadata/header probe and not a
  worker-thread read: it was the synchronous full-read attempt with the 96 KiB
  sync cap. The log tag made it look like a decode failure.

Manifest/pack size facts:
- Archive has **2849** derived Level PNGs (`replacements/levels/**/*.png`) above
  96 KiB, from **98,309** up to **2,091,424** bytes; all are below the worker's
  **64 MiB** bound. (The only other >96 KiB `levels/` archive entry is
  `replacements/levels/rects.json` 590,779 B, not a PNG.)
- Full pack entries >96 KiB: 2850 total (including `rects.json`); boundary-size
  distribution: 303,420 <=96 KiB, 2,088 (96 KiB..512 KiB], 483 (512 KiB..1 MiB],
  279 (1..2 MiB], 0 >2 MiB.

### 1b. Why present/upload/atlas telemetry and capture were absent

- **Compilation-path cause:** local `gpu_vk_renderer.c` telemetry changes were
  never synchronized into `<build-host>/herc_native_v3/.../gpu_vk_renderer.c`.
  Remote source was still the Dec 29 version (different SHA-256), and the rofix2
  binary did not contain `present_first`, `hd_vk`, `hd_upload`, `hd_authority`,
  `present_slow`, `renderer_*` or `capture_*`. (The strings "hd_upload" and
  "present_slow" that could be found in the binary were unrelated pre-existing
  debug/profile strings.) So Vulkan present/atlas telemetry was simply not
  compiled in; the missing events were not evidence that Vulkan was inactive.
- **Persisted config checked:** the post-run `/download0/settings.toml` remained
  the image's 422-byte file (`47a97bbc…`) with `renderer = "vulkan"`; startup
  telemetry reported `phase name=startup … renderer=2` (Vulkan). No
  `/download0/launcher.ini` existed; the in-game menu opened at t=68955 without
  changing options. `launcher` is skipped (`skip_launcher=1`, `--no-launcher`).
  No persisted config override selected another renderer.
- **Capture cause:** existing capture paths looked for markers at
  `/app0/present_shot`, `/app0/overlay_shot`, and wrote `/app0/vk_present.ppm`,
  `/app0/vk_overlay.ppm`, `/app0/gl_present.ppm`, `/app0/ps5_present.ppm`.
  `/app0` is the read-only mounted image, so markers could not exist and outputs
  could not be written. The rofix2 telemetry had no capture attempt output; no
  capture files were in `/download0`.

## 2. Fixes in rofix4

### 2a. Decode sync gate (does not raise 96 KiB threshold)

- `duckstation_texture_pack.h/.cpp`:
  - `Entry` carries `encoded_size` from H3P index metadata (or loose `file_size`
    stat); new `duck_texture_pack_entry_encoded_size()` returns metadata size
    without reading payload.
  - `duck_texture_pack_decode_now()` checks declared size before any read. If
    `> max_encoded` it returns `HD_TEXTURE_LOOKUP_NONE` (skip, **not** ERROR) and
    logs `hd_sync_skip` (deduped, first 64 entries) with entry/archive index,
    encoded size, bound and filename. The worker queue remains eligible.
  - `decode_entry_image()` now checks metadata first; a full payload is read only
    when within the caller's bound, through `herc_pack_archive_read_entry`, which
    still verifies the complete payload CRC32 before returning it. Loose-file path
    checks file size before reading. Adds `async_worker` logging:
    - `hd_decode` success (all worker/sync successes, bounded log)
    - `hd_worker_ok` for large (>96 KiB) worker decodes (first 32 + slow)
    - `hd_decode_fail` for real read/CRC/decode failures (first 32)
    - `hd_worker_fail` for real worker failures (first 32)
  - Loose/archive decode/CRC parity unchanged.
- `gpu_hd_textures.cpp`: `hd_use` now records layer-tagged matched draws
  (`layer=levels|hud|sprites|hero-redraw|other`, relative pack path) for the
  first 16 global plus first 12 per layer, so Level/L1_1 and CARTOON redraw
  draw evidence is visible. Worker still receives `request_decode()` before the
  sync gate.

### 2b. Renderer selection + present/upload/atlas telemetry actually compiled

- Added direct telemetry (checked file writes) for:
  - `renderer_config` (settings path, requested renderer, has_renderer,
    skip_launcher, parse_error)
  - `sdl_window` (Vulkan flag/EGL result), `renderer_vulkan` (load library,
    physical/display/mode/surface selection), `renderer_init` (Vulkan init ok +
    error), `renderer_vulkan_ready` (format/extent/swapchain images/capture_src/
    hd_authority), `renderer_vulkan_fail` (`vk_die` reason), `renderer_active`
    (requested/gl/vk/backend/sdl renderer/texture)
  - `present_first`, periodic `present` (all/warm p50/p95/p99/max, over33/100),
    `hd_vk` (atlas/native tris, batches, acquire ok/fail reasons, cache, uploads,
    pages), `present_slow`, `hd_upload`, `hd_authority`
- Verified all source synced to the build host and the new binary contains these
  tags (`present_first`, `hd_vk`, `hd_upload`, `hd_authority`, `present_slow`,
  `renderer_active`, `renderer_vulkan_ready`, `capture_final`, `hd_sync_skip`,
  `hd_worker_ok`, `hd_decode_fail`, `hd_worker_fail`, `herc_final_frame.ppm`).

### 2c. Writable-data capture + one final composed frame for the next mounted check

- Added checked `herc_data_dir()` / `herc_data_path()` using `PSX_DATA_DIR`
  (writable `/download0` on image; `/app0` on writable folder install).
- Existing Vulkan `present_shot`/`overlay_shot`, GL capture, and SDL software
  presenter capture now read markers from writable `PSX_DATA_DIR` (falling back
  to `/app0`), write captures under `PSX_DATA_DIR`, check write/close results, and
  log `capture` events.
- Added one-shot **final composed frame** capture in the Vulkan swapchain path
  after `vk_osd_blit()` (so it is the final frame after game + OSD/menu, right
  before PRESENT_SRC):
  - Trigger: automatically once after 60 presented vblank frames in a live
    gameplay level (`level 1..11`, `demo=0`), or by creating
    `$PSX_DATA_DIR/herc_final_frame_shot`.
  - Output: `$PSX_DATA_DIR/herc_final_frame.ppm` (default; path helper checked).
  - Telemetry: `capture_request` (`reason=level_gameplay_60_frames`,
    frame/level) and `capture_final` (`ok`, `path`, `w`, `h`, `pixels`, `bytes`,
    `source=swapchain_after_osd_blit`, `menu`), with explicit failure reasons if
    swapchain lacks TRANSFER_SRC, unsupported format, staging allocation, or
    fence/write failure.
  - No marker injection or read-only `/app0` write is needed; the next one
    mounted test should collect `/download0/herc_final_frame.ppm` automatically.

## 3. Offline verification

- `tests/test_ro_hd_config.py` (read-only actual after-run config) — **PASS**,
  now also runs `tests/test_level_worker`:
  - `derived_levels_over_sync=2849 min=98309 max=2091424`
  - all **2849/2849** derived level PNG payloads read through the runtime H3P
    reader with full CRC validation and PNG signature: total **1,158,390,829 B**
    (`read_ok=2849/2849`, `png_sig=2849`, 2.68 s local).
  - sync gate: small entry `sync_small_ok`; both telemetry-failed L1_1 entries
    plus min/max boundary entries return `HD_TEXTURE_LOOKUP_NONE` (skip), not
    ERROR; telemetry emits `hd_sync_skip` for them.
  - full worker acquire/decode (`request_decode` -> wait `acquire_decoded`):
    - failed L1_1 `1,508,710 B` -> 1024x1024, hash `448d89e940c183ba`
    - failed L1_1 `1,596,506 B` -> 768x1024, hash `326a1d207278aadd`
    - representative levels L0_1, L11_1, L1_1, L3_1, L4_1, L5_1, L6_1, L7_1,
      L9_1 all decode via worker
    - boundary entries 98,309 B (256x256) and 2,091,424 B (1024x1024) via worker
  - level telemetry had `hd_worker_ok=13`, `hd_sync_skip=4`, no
    `hd_decode_fail`/`hd_worker_fail`.
  - read-only HD/CARTOON view config still **273501** replacements; HD vs
    CARTOON distinct decode hashes; >2 GiB tail read `archive_read_hi ok=1`;
    after-run resolver + explicit Original; read-only menu entry loads generated
    data-root views 7704/1932; app tree hashes unchanged.
- `test_texture_archive` — all layer views (including CARTOON redraw) loose-vs-H3P
  parity, 120 random raw/decode equal, 480 concurrent reads **PASS**.
- `tests/test_readonly_image.py` — **PASS**.
- `tests/test_telemetry.py` — **PASS** (direct writes, return checks, stdio-closed
  independence, `herc_data_path` PSX_DATA_DIR resolution).
- Off-device limitation: no PS5 Vulkan execution on host; next mounted check
  should show renderer telemetry, `present_first`/periodic `present`, `hd_vk`,
  `hd_upload`, `hd_authority`, layer-tagged `hd_use`, `hd_sync_skip` +
  `hd_worker_ok`, and `capture_final` + `/download0/herc_final_frame.ppm`.

## 4. Clean isolated candidate

- Local: `<release-workspace>/out/v3-rofix4-bin/eboot.bin`
  - SHA-256 `c0babac732dcea9eb309687ec246aa5cc03645e3af24af714e76cd86d00d0f4d`
  - size 60,865,597 bytes; ELF `eboot.elf`
    SHA-256 `40d0886984a63c46aaea72adcf2e34e619cf57bb1e817513df5cb4cbc0981767`
- Remote: `<build-host>/herc_build_vk_rofix4/dist/PPSA99222/eboot.bin`
  (clean 197/197 compiled, 0 failed, linked 143.3 MB; FSELF magic `4f153d1d`).
- H3P unchanged `cd16651a26b572e1f71140a8d902cf8475441e7123a0bedde8fc9998bfe6b81a`.
- Preserved: rofix2 release/image untouched (`a78cc915…` eboot; ffpkg
  `a440eb8a…`), published v2 (`841c03ac…`) and v3 (`0d05e3c7…`) untouched,
  personal saves and Storage Box untouched. No console launch/install/publication.
