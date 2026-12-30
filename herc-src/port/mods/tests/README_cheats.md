# Hercules SCES-00891 single-player cheat backend

Files:

- `mods/src/herc_cheats.h` — C API for the in-game menu.
- `mods/src/hercules_cheats.c` — VBlank/savestate/instruction-hook backend.
- `mods/preloaded/packages/hercules.cheats/1.0.0/manifest.toml` — default-on
  trusted plugin package (`hercules.cheats`). For a build where the new
  manifest has not been staged into `mods/bundled` yet, the backend also
  registers its idempotent VBlank/savestate/instruction callbacks under the
  existing `hercules.ntsc-speed` plugin id.

## Menu API (`herc_cheats.h`, C linkage)

```c
int herc_cheats_available(int cheat);
int herc_cheats_enabled(int cheat);
int herc_cheats_set(int cheat, int enabled);
int herc_cheats_grant(int cheat);
```

Cheat ids (all off by default and independently switchable):
`HERC_CHEAT_HELMET`, `HERC_CHEAT_UNLIMITED_ENERGY`,
`HERC_CHEAT_INFINITE_HEALTH`, `HERC_CHEAT_LIVES`, `HERC_CHEAT_LETTERS`,
`HERC_CHEAT_COINS`.

- Helmet / Unlimited Energy / Infinite Health / Lives are persistent toggles
  through `set(id, 0/1)`.
- Letters / Coins are one-shot grants through `grant(id)` or `set(id, 1)`;
  `enabled(id)` reports a queued grant until it is applied. A consumed Coins
  grant stays at 100% for that same level if later spawned coins increase the
  level total; the next level clears it.
- The API only changes host-side flags (atomic); guest RAM is written solely
  from the emulator VBlank / instruction callbacks.
- All functions return 0 on other game IDs. This backend is verified for
  `SCES-00891` only.

### Legacy combined energy id

`HERC_CHEAT_ENERGY` (numeric id `1`, existing ids of Helmet/Lives/Letters/Coins
unchanged) is kept valid for old callers/settings. `set(1/0)` switches both
Unlimited Energy and Infinite Health together, `grant()` turns both on, and
`enabled()` reports 1 only when both are active. The new menu does not show
this legacy row; it shows the two independent toggles. Old string key
`cheats.energy` is kept alongside the new `cheats.unlimited_energy` and
`cheats.infinite_health` keys.

## Real effects (not HUD writes)

- **Helmet**: only the helmet charge `0x80035074` (slot 4) is held at `0xFF`,
  making it available in the normal shoulder-button power ring and unlimited
  while the player manually selects it. Active slot `0x800721A4` is never
  written; normal, sword and helmet selections are left to the player. Native
  invulnerability applies only when slot 4 is actually selected
  (`0x8005CF24..0x8005CF2C`); OV9's bypass hit guard at `0x80076C04` is
  supplied only while slot 4 is selected and Helmet is on. Engine3 hero
  `0xEC` is never touched.
- **Unlimited Energy**: preserves charge for every acquired sword — lightning
  `0x8003506E` (slot 1), fireball `0x80035070` (slot 2), sonic `0x80035072`
  (slot 3). While on, each non-zero sword charge is held at `0xFF`; the three
  native drain stores (`0x8005C2F8`, `0x8005C974`, `0x8005EDA8`) are clamped to
  `0xFF` only when the active slot is `1..3`, `$v1` is that slot's charge
  address, and its current charge is non-zero. Zero stays zero (never grants
  an unowned sword), active slot is never written, and helmet charge
  `0x80035074` and HP `0x8003506C` are untouched. Disabling lets swords drain
  and deactivate normally.
- **Infinite Health**: HP only. Health `0x8003506C` is held at `max_energy`
  (`0x80035066`) every VBlank and the three native health stores (ENGINE1
  `0x8005D13C`, ENGINE3 `0x8005951C`, OV9 `0x80076CB8`) receive `max_energy`
  through instruction hooks while on. No sword charge, active slot or helmet
  is read/written. Disabling, or loading a state with an out-of-range value,
  clamps health back to `max_energy`; native damage resumes normally.
- **Infinite Lives**: `0x80035054` is held at 9 each VBlank; native death
  handlers (`0x8005D284`, `0x80059C60`) decrement from 9 and cannot reach 0.
- **Have All Letters**: `0x80035064` = `0x00FF` once per level.
- **100% Coins**: collected `0x8003505C/0x80035060` set from per-level totals
  `0x80035062/0x8003505E`, with same-level top-up if totals grow; zero-total
  level gets `1/1`. TITLE formula: `(0x5060+0x505C)*100/(0x5062+0x505E)`.

## Native damage / cause of "no damage after helmet" (offline finding)

- ENGINE1 hit handler (`0x8005CE98`): returns early only if hero->`0xEC` is
  non-zero (legitimate cooldown, `0x8005CF14/1C`) or active slot == 4
  (`0x8005CF24/2C`). Otherwise it subtracts damage at `0x8005D12C..0x8005D150`
  and sets hero->`0xEC=0x3C` (`0x8005D170`).
- While helmet is selected, per-frame code (`0x80058D78`) clears hero->`0xEC`;
  after switching to slot 1/0 the non-helmet path calls `func_800588E4`
  (`0x80058E90`, `0x800588E4..0x80058914`) which clears state-4 flag bit 2 and
  hero->`0xEC`. There is no lingering helmet timer/flag that blocks damage.
- Engine3 (`0x80058EF8/F00`, `0x80059510..1C`) and OV9 (`0x80076BFc..0x80076C08`,
  `0x80076CB8`) were also checked. Helmet's OV9 guard is conditional on active
  slot 4; UE never affects HP; Infinite Health clamps HP on all three paths.
- Therefore switching away from helmet removes transparency and, with both
  Unlimited Energy and Infinite Health OFF, native HP damage applies. Seeing
  no damage while Infinite Health is ON is the expected HP cheat overlap, not
  a helmet defect. Host regressions reproduce this with native damage models;
  they are not an emulator/console run.

## Boundaries

The backend only acts while ENGINE1/ENGINE3 is resident and TITLE is absent,
demo flags are clear, level is 1..11, exit code is 0, and max energy is valid.
TITLE, demo/attract, level transitions and overlay loads are never written.
Original `HERC_CHEATS` flags (`0x80035078`), memory-card save fields and code
bytes are not modified. The savestate callback resets bookkeeping only; a
restored out-of-range health value is clamped on the next VBlank.

## Host checks

```sh
gcc -std=gnu11 -O2 -Wall -Wextra -Werror \
  -I herc-src/port/psxrecomp/runtime/include \
  -I herc-src/port/versions/SCES-00891 \
  -I herc-src/port/mods/src \
  herc-src/port/mods/src/hercules_cheats.c \
  herc-src/port/mods/tests/test_hercules_cheats.c \
  -o /tmp/test_hercules_cheats && /tmp/test_hercules_cheats

python3 herc-src/port/mods/tests/verify_cheats_game_semantics.py <disc-extract-dir>
```

`test_hercules_cheats.c` is a synthetic RAM/register harness covering the API,
legacy id, every sword slot × every drain path, all ON/OFF combinations,
manual selection, native damage models for ENGINE1/ENGINE3/OV9, cooldown
preservation, disable/re-enable, transitions and boundaries. It is not a
gameplay run. `verify_cheats_game_semantics.py` checks 97 exact SCES-00891
instruction words plus damage/init tables on an extracted disc. Neither
replaces a PS5/console run.
