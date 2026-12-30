/* Real in-game cheats for Hercules, PAL SCES-00891.
 *
 * This is a backend-only trusted plugin: the in-game menu calls the C API in
 * herc_cheats.h, and every guest-RAM write happens here on the emulator's
 * VBlank callback.  No code bytes, save files, launcher settings or original
 * "Cheats" flags (D_80035078) are changed.
 *
 * Verified game state (SCES-00891, same addresses as hercules_addrs.h):
 *
 *   Helmet of Invincibility
 *     Power items are 16-bit charges in 0x8003506E..0x80035074; the power
 *     ring at 0x8005FE68..0x8005FEA4 skips any slot whose charge is zero.
 *     ENGINE1's hit handler func_8005CE98 returns before damage only when the
 *     active power slot at GP+0x15C is 4 (0x8005CF24: lb v1,0x15c(gp);
 *     0x8005CF2C: beq v1,4 -> return).  The per-frame code at 0x80058D1C
 *     keeps hero state 4 while that slot is active and drains the helmet
 *     charge 0x80035074, clearing the slot when it reaches zero.
 *     The cheat therefore writes ONLY the helmet charge 0x80035074 (held at
 *     0xFF), which makes helmet available in the normal shoulder-button
 *     power cycle and keeps it unlimited while selected.  It never writes
 *     the active slot 0x800721A4: the player equips and unequips helmet,
 *     lightning sword or normal exactly as usual, and invulnerability comes
 *     solely from the native active-slot==4 checks.  No Engine3 hero timer
 *     is touched (Engine3 levels have no power ring; forcing hero->0xEC
 *     would grant invulnerability while another item is selected).
 *     OV9's special hit handler (func_80076BDC) bypasses the engine hit
 *     handlers and checks the game's own invincibility bit at 0x80076C04
 *     (`andi v0,v0,2`).  Its instruction hook supplies that bit ONLY while
 *     active slot == 4 and Helmet is on, so it never protects another item.
 *
 *   Infinite Health (HP only; toggle HERC_CHEAT_INFINITE_HEALTH)
 *     Actual health is the signed halfword at 0x8003506C.  It is decremented
 *     by the Engine1/Engine3 hit handlers (0x8005D12C / the common
 *     0x800594EC path) and by the OV9 attack handler at
 *     0x80076CA8..0x80076CB8, using damage tables at 0x8006E714 /
 *     0x80063FA4 (largest entry 0x3C; lowest max energy is 0x80).  Keeping
 *     health at max_energy (0x80035066) every VBlank and replacing the
 *     stored result with max_energy through instruction hooks at
 *     0x8005D13C, 0x8005951C and 0x80076CB8 prevents damage from lowering
 *     gameplay health or triggering the death check.  Values stay in range,
 *     preserving OV2 threshold logic.  Disabling, or loading a state with an
 *     out-of-range value, clamps health back to 0x80035066.  No sword charge,
 *     weapon slot or helmet state is read or written by this toggle.
 *
 *   Unlimited Energy (sword charges only; toggle HERC_CHEAT_UNLIMITED_ENERGY)
 *     The three sword charges are 0x8003506E (lightning, slot 1), 0x80035070
 *     (fireball, slot 2) and 0x80035072 (sonic, slot 3).  Each pickup adds
 *     0x80 at 0x80061324/0x80061334/0x80061344 (clamped 0xFF at
 *     0x80061374..0x80061384), so charge > 0 means acquired.  All three use
 *     the same three native charge-reduction stores selected by active slot
 *     $a0 in 0x8005C2BC..0x8005C30C (-1), 0x8005C938..0x8005C988 (-1) and
 *     0x8005ED6C..0x8005EDBC (-0xC), each clearing the slot if the result is
 *     non-positive.  While Unlimited Energy is on, every acquired sword
 *     charge is held at 0xFF each VBlank and those three store hooks replace
 *     the reduced result with 0xFF for active slot 1..3 when that slot's
 *     charge is already non-zero.  It never grants an unowned sword (zero
 *     stays zero), never writes the active slot, never touches helmet charge
 *     0x80035074, and never reads or writes HP.  Disabling stops maintenance
 *     and leaves the current weapon selection and remaining charges alone.
 *     HERC_CHEAT_ENERGY (numeric id 1) is retained as a legacy combined alias
 *     switching both Unlimited Energy and Infinite Health together.
 *
 *   Infinite Lives
 *     Lives are the byte at 0x80035054 (normal range 1..9).  The Engine1
 *     death handler func_8005D284 (0x8005D2AC..0x8005D314) and the Engine3
 *     handler at 0x80059C60 decrement it and end the game only when it is 0.
 *     Holding lives at 9 every VBlank supplies the same effective safety as
 *     the game's own unlimited-lives flag (cheat bit 8), without touching it.
 *
 *   Have All Letters
 *     Letters collected in the current level are the 8 bits at 0x80035064
 *     (pickup handler func_80061200, case index 9).  The results screen
 *     compares the halfword with 0xFF (TITLE 0x8004AA50/0x8004ACDC).  A grant
 *     writes 0x00FF once.
 *
 *   100% Coins
 *     Collected coins are 0x8003505C and 0x80035060; the level totals loaded
 *     by ENGINE1 are 0x8003505E and 0x80035062.  TITLE's results code at
 *     0x8004C55C computes
 *         (lhu 0x5060 + lhu 0x505C) * 100 / (lhu 0x5062 + lhu 0x505E).
 *     A grant sets each collected count to the matching level total
 *     (0x505C = total 0x5062, 0x5060 = total 0x505E), keeping the totals
 *     authoritative.  The grant is latched for that level only: if a level
 *     later spawns extra coins (its total grows at 0x80061744/0x80061774),
 *     collected is topped up to the new total so the completion screen still
 *     reaches 100%.  A new level clears the latch.  If a level has no coin
 *     total at all (some ENGINE3 levels), both totals and collected counts
 *     become 1 so the game's completion calculation gives 100% instead of
 *     its 0/0 -> 0% fallback.
 *
 * Boundaries:
 *   - Only active when the exact SCES-00891 build is running.
 *   - Only while genuine gameplay is live: ENGINE1 or ENGINE3 decode marker
 *     present, TITLE absent, level 1..11, exit code 0, demo flags clear and
 *     a valid max-energy value.  TITLE, credits, attract demos, level
 *     transitions and overlay loads are never written.
 *   - Toggles are host state and reapply after savestate restore; the
 *     savestate callback only resets bookkeeping (no guest writes).
 *   - Active power slot 0x800721A4 and hero state are never written; only
 *     the item charges 0x8003506E (if already acquired) and 0x80035074 are
 *     maintained while their respective toggles are on.  Disabling stops
 *     maintenance and never restores/overrides a deliberate selection.
 *   - No writes to original cheat flags, memory-card save fields, game text
 *     or executable code.
 */
#include <stdint.h>
#include <string.h>

#include "mod_plugins.h"
#include "cpu_state.h"
#include "hercules_addrs.h"
#include "herc_cheats.h"

/* Engine-resident data used by the cheats (SCES-00891, verified above). */
#define HERC_E1_GP              0x80072048u
#define HERC_E1_ACTIVE_POWER    (HERC_E1_GP + 0x15Cu) /* 0x800721A4, read-only here */
#define HERC_POWER_SWORDS       (HERC_POWER + 0u)     /* 0x8003506E, slots 1..3 */
#define HERC_POWER_HELMET       (HERC_POWER + 6u)     /* 0x80035074, slot 4 */
#define HERC_SWORD_SLOT_FIRST   1u                    /* lightning */
#define HERC_SWORD_SLOT_LAST    3u                    /* sonic */

#define HERC_OV9_HIT_CHECK_SITE 0x80076C04u /* andi v0,v0,2 in OV9 func_80076BDC */
#define HERC_OV9_HIT_CHECK_WORD 0x30420002u
#define HERC_E1_ENERGY_STORE_SITE 0x8005D13Cu /* sh v0,0x506c(at) in hit handler */
#define HERC_E1_ENERGY_STORE_WORD 0xA422506Cu
#define HERC_E3_ENERGY_STORE_SITE 0x8005951Cu /* sh v0,($a0) in hit handler */
#define HERC_E3_ENERGY_STORE_WORD 0xA4820000u
#define HERC_OV9_ENERGY_STORE_SITE 0x80076CB8u /* sh v0,0x506c(at) in OV9 attack */
#define HERC_OV9_ENERGY_STORE_WORD 0xA422506Cu
/* Lightning sword charge-reduction stores (slot 1 => 0x8003506E).  At each
 * site $a0 is the active slot, $v1 the charge address and $v0 the reduced
 * value about to be stored; the following branch clears the slot if <= 0. */
#define HERC_E1_SWORD_DRAIN1_SITE 0x8005C2F8u /* addiu v0,v0,-1 path */
#define HERC_E1_SWORD_DRAIN2_SITE 0x8005C974u /* addiu v0,v0,-1 path */
#define HERC_E1_SWORD_DRAIN3_SITE 0x8005EDA8u /* addiu v0,v0,-0xc path */
#define HERC_SWORD_STORE_WORD     0xA4620000u /* sh v0,($v1) */

#define HERC_ACTIVE_HELMET      4u
#define HERC_POWER_FULL         0x00FFu
#define HERC_LIVES_MAX          9u
#define HERC_LETTERS_FULL       0x00FFu
/* The fallback registration can make on_vblank run twice in one VBlank when
 * both hercules.cheats and hercules.ntsc-speed are active.  Continuous item
 * maintenance is idempotent and applies on the first live VBlank (so a
 * restored save or a quickly used sword is protected immediately); one-shot
 * grants still wait for 4..8 VBlanks to let level init finish either way. */
#define HERC_APPLY_VBLANKS      1
#define HERC_GRANT_VBLANKS      8
#define HERC_LEVEL_FIRST        1u
#define HERC_LEVEL_LAST         11u

static volatile int s_toggle[HERC_CHEAT_COUNT];
static volatile int s_pending[HERC_CHEAT_COUNT];

/* Emulator-thread bookkeeping; never guest state. */
static int s_engine;
static int s_level;
static int s_stable;

static int s_helmet_applied;
static int s_unlimited_energy_applied;
static int s_health_applied;
static int s_lives_applied;

/* A consumed 100% Coins grant stays latched for the rest of that one level
 * so extra coins spawned later cannot take the completion ratio below 100%. */
static int s_coins_latched;
static int s_coins_latched_engine;
static int s_coins_latched_level;

/* Set by the savestate callback, consumed by the next safe VBlank. */
static int s_restored;

static int load_int(volatile int* p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static void store_int(volatile int* p, int value) {
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
}

static uint8_t rd_u8(uint32_t address) {
    return psx_mod_read_byte(address);
}

static uint16_t rd_u16(uint32_t address) {
    return psx_mod_read_half(address);
}

static int16_t rd_s16(uint32_t address) {
    const uint16_t v = psx_mod_read_half(address);
    return (int16_t)v;
}

static void wr_u8(uint32_t address, uint8_t value) {
    psx_mod_write_byte(address, value);
}

static void wr_u16(uint32_t address, uint16_t value) {
    psx_mod_write_half(address, value);
}

static int supported_build(void) {
    return strcmp(HERC_GAME_ID, "SCES-00891") == 0;
}

static int valid_cheat(int cheat) {
    return cheat >= 0 && cheat < HERC_CHEAT_COUNT;
}

static int is_one_shot(int cheat) {
    return cheat == HERC_CHEAT_LETTERS || cheat == HERC_CHEAT_COINS;
}

static int current_engine(void) {
    if (psx_mod_read_word(HERC_E1_DECODE_SITE) == HERC_E1_DECODE_WORD)
        return 1;
    if (psx_mod_read_word(HERC_E3_DECODE_SITE) == HERC_E3_DECODE_WORD)
        return 3;
    return 0;
}

static int title_resident(void) {
    return psx_mod_read_word(HERC_TI_DECODE_SITE) == HERC_TI_DECODE_WORD;
}

/* True only for a live, non-demo level controlled by ENGINE1 or ENGINE3. */
static int live_gameplay(int* engine, int* level) {
    const int eng = current_engine();
    const int lvl = (int)rd_u8(HERC_LEVEL);

    if (!eng || title_resident())
        return 0;
    if ((rd_u8(HERC_DEMO_FLAG_A) | rd_u8(HERC_DEMO_FLAG_B)) != 0u)
        return 0;
    if (lvl < (int)HERC_LEVEL_FIRST || lvl > (int)HERC_LEVEL_LAST)
        return 0;
    if (rd_u8(HERC_EXIT_CODE) != 0u)
        return 0;
    if (rd_s16(HERC_MAX_ENERGY) <= 0)
        return 0;

    *engine = eng;
    *level = lvl;
    return 1;
}

static void forget_level_state(void) {
    s_engine = 0;
    s_level = 0;
    s_stable = 0;
    s_helmet_applied = 0;
    s_unlimited_energy_applied = 0;
    s_health_applied = 0;
    s_lives_applied = 0;
    s_coins_latched = 0;
    s_coins_latched_engine = 0;
    s_coins_latched_level = 0;
}

/* Make helmet available in the normal power cycle and unlimited while it is
 * the chosen slot.  The active slot is never written.  ENGINE3 levels have no
 * power ring, so nothing is written there for Helmet. */
static void apply_helmet(int engine) {
    if (engine == 1) {
        if (rd_u16(HERC_POWER_HELMET) != (uint16_t)HERC_POWER_FULL)
            wr_u16(HERC_POWER_HELMET, (uint16_t)HERC_POWER_FULL);
    }
    if (!s_helmet_applied)
        psx_mod_counter_add("hercules.cheats.helmet.on", 1);
    s_helmet_applied = 1;
}

/* Unlimited Energy: preserve every acquired sword charge (slots 1..3:
 * lightning 0x506E, fireball 0x5070, sonic 0x5072).  Zero = not owned and
 * stays zero.  Helmet charge and HP are never touched here. */
static void apply_unlimited_energy(int engine) {
    if (engine == 1) {
        for (uint32_t slot = HERC_SWORD_SLOT_FIRST; slot <= HERC_SWORD_SLOT_LAST; ++slot) {
            const uint32_t address = HERC_POWER_SWORDS + 2u * (slot - 1u);
            const uint16_t charge = rd_u16(address);
            if (charge != 0u && charge != (uint16_t)HERC_POWER_FULL)
                wr_u16(address, (uint16_t)HERC_POWER_FULL);
        }
    }
    if (!s_unlimited_energy_applied)
        psx_mod_counter_add("hercules.cheats.unlimited_energy.on", 1);
    s_unlimited_energy_applied = 1;
}

/* Infinite Health: HP only.  Never reads/writes sword or helmet charges or
 * the active power slot. */
static void apply_infinite_health(void) {
    const int16_t max_energy = rd_s16(HERC_MAX_ENERGY);
    if (max_energy > 0 && rd_s16(HERC_ENERGY) != max_energy)
        wr_u16(HERC_ENERGY, (uint16_t)max_energy);
    if (!s_health_applied)
        psx_mod_counter_add("hercules.cheats.infinite_health.on", 1);
    s_health_applied = 1;
}

static void clamp_energy_to_max(void) {
    const int16_t max_energy = rd_s16(HERC_MAX_ENERGY);
    const int16_t energy = rd_s16(HERC_ENERGY);
    if (max_energy > 0 && energy > max_energy)
        wr_u16(HERC_ENERGY, (uint16_t)max_energy);
}

static void restore_infinite_health(void) {
    clamp_energy_to_max();
    if (s_health_applied)
        psx_mod_counter_add("hercules.cheats.infinite_health.off", 1);
    s_health_applied = 0;
}

static void apply_lives(void) {
    if (rd_u8(HERC_LIVES) != (uint8_t)HERC_LIVES_MAX)
        wr_u8(HERC_LIVES, (uint8_t)HERC_LIVES_MAX);
    if (!s_lives_applied)
        psx_mod_counter_add("hercules.cheats.lives.on", 1);
    s_lives_applied = 1;
}

static void apply_letters(void) {
    if (rd_u16(HERC_LETTERS) != (uint16_t)HERC_LETTERS_FULL)
        wr_u16(HERC_LETTERS, (uint16_t)HERC_LETTERS_FULL);
    psx_mod_counter_add("hercules.cheats.letters", 1);
}

static void fill_coins_to_totals(int fabricate_zero_totals) {
    uint16_t total_505e = rd_u16(HERC_COINS_A + 2u); /* type 0x2018 total */
    uint16_t total_5062 = rd_u16(HERC_COINS_B + 2u); /* type 0x2019 total */

    if ((uint32_t)total_505e + (uint32_t)total_5062 == 0u) {
        if (!fabricate_zero_totals)
            return;
        /* Keep the game's completion formula at 100% even in levels that
         * ship without a coin total: 1 collected / 1 total. */
        total_505e = 1u;
        total_5062 = 1u;
        wr_u16(HERC_COINS_A + 2u, total_505e);
        wr_u16(HERC_COINS_B + 2u, total_5062);
    }

    /* 0x505C collects the 0x2019 type, whose level total is 0x5062;
     * 0x5060 collects the 0x2018 type, whose level total is 0x505E. */
    wr_u16(HERC_COINS_A, total_5062);
    wr_u16(HERC_COINS_B, total_505e);
}

static void apply_coins(int engine, int level) {
    fill_coins_to_totals(1);
    s_coins_latched = 1;
    s_coins_latched_engine = engine;
    s_coins_latched_level = level;
    psx_mod_counter_add("hercules.cheats.coins", 1);
}

static void refresh_coins_latch(int engine, int level) {
    if (!s_coins_latched || s_coins_latched_engine != engine ||
        s_coins_latched_level != level)
        return;
    const uint32_t collected =
        (uint32_t)rd_u16(HERC_COINS_A) + (uint32_t)rd_u16(HERC_COINS_B);
    const uint32_t total = (uint32_t)rd_u16(HERC_COINS_A + 2u) +
                           (uint32_t)rd_u16(HERC_COINS_B + 2u);
    if (total > 0u && collected < total) {
        fill_coins_to_totals(0);
        psx_mod_counter_add("hercules.cheats.coins.latch_topup", 1);
    }
}

static void take_restore_cleanup(int health_on) {
    if (!s_restored)
        return;
    s_restored = 0;
    /* A savestate may have been captured with an out-of-range health value
     * (older cheat build or debug state).  If Infinite Health is now off, put
     * it back inside the normal game range during a normal VBlank, never
     * inside the restore callback. */
    if (!health_on)
        clamp_energy_to_max();
}

/* OV9's special hit handler does not check the power slot or hero->0xEC; it
 * checks the game's own invincibility bit (`cheats & 2`).  Feed that bit to
 * its local AND ONLY while Helmet is both enabled and is the manually
 * selected active slot (4), never while another sword/item or normal is
 * selected.  HERC_CHEATS itself is not modified. */
static void on_ov9_hit_check(struct CPUState* cpu, uint32_t address) {
    int engine = 0;
    int level = 0;
    (void)address;
    if (!cpu || !supported_build())
        return;
    if (load_int(&s_toggle[HERC_CHEAT_HELMET]) == 0)
        return;
    if (!live_gameplay(&engine, &level) || engine != 1)
        return;
    if (rd_u8(HERC_E1_ACTIVE_POWER) != (uint8_t)HERC_ACTIVE_HELMET)
        return;
    cpu->gpr[2] |= 2u; /* $v0: andi v0,v0,2 in OV9 func_80076BDC */
    psx_mod_counter_add("hercules.cheats.helmet.ov9_guard", 1);
}

/* Keep every acquired sword charged beyond its normal depletion.
 * All three native use paths load the active slot into $a0, compute the
 * reduced charge in $v0 and are about to store it with `sh $v0,($v1)`,
 * with $v1 = 0x8003506E + 2*(slot-1).  Slots 1..3 are lightning, fireball
 * and sonic.  Only a slot whose current charge is non-zero (already owned)
 * is rewritten to 0xFF; zero stays zero, helmet (slot 4) is untouched, and
 * the active slot is never written. */
static void on_sword_charge_store(struct CPUState* cpu, uint32_t address) {
    int engine = 0;
    int level = 0;
    (void)address;
    if (!cpu || !supported_build())
        return;
    if (load_int(&s_toggle[HERC_CHEAT_UNLIMITED_ENERGY]) == 0)
        return;
    const uint32_t slot = cpu->gpr[4]; /* $a0 = active power slot */
    if (slot < HERC_SWORD_SLOT_FIRST || slot > HERC_SWORD_SLOT_LAST)
        return;
    const uint32_t charge_address = HERC_POWER_SWORDS + 2u * (slot - 1u);
    if (cpu->gpr[3] != charge_address) /* $v1 = charge table entry */
        return;
    if (!live_gameplay(&engine, &level) || engine != 1)
        return;
    if (rd_u8(HERC_E1_ACTIVE_POWER) != (uint8_t)slot)
        return;
    if (rd_u16(charge_address) == 0u) /* not acquired: never grant */
        return;
    cpu->gpr[2] = (uint32_t)HERC_POWER_FULL; /* $v0 stored as sword charge */
    psx_mod_counter_add("hercules.cheats.unlimited_energy.guard", 1);
}

/* Infinite Health: replace the just-subtracted health value before any of
 * the three native store instructions, so gameplay health never leaves
 * max_energy.  Hit reactions and the invulnerability timer still run
 * normally.  Sword charges and active slot are untouched. */
static void on_health_store(struct CPUState* cpu, uint32_t address) {
    int engine = 0;
    int level = 0;
    (void)address;
    if (!cpu || !supported_build())
        return;
    if (load_int(&s_toggle[HERC_CHEAT_INFINITE_HEALTH]) == 0)
        return;
    if (!live_gameplay(&engine, &level))
        return;
    const int16_t max_energy = rd_s16(HERC_MAX_ENERGY);
    if (max_energy <= 0)
        return;
    cpu->gpr[2] = (uint32_t)(uint16_t)max_energy; /* $v0 is stored to health */
    psx_mod_counter_add("hercules.cheats.infinite_health.guard", 1);
}

static void on_vblank(void) {
    int engine = 0;
    int level = 0;

    if (!supported_build())
        return;

    if (!live_gameplay(&engine, &level)) {
        forget_level_state();
        return;
    }

    if (s_engine == engine && s_level == level) {
        if (s_stable < 1000)
            ++s_stable;
    } else {
        s_engine = engine;
        s_level = level;
        s_stable = 1;
        s_helmet_applied = 0;
        s_unlimited_energy_applied = 0;
        s_health_applied = 0;
        s_lives_applied = 0;
        s_coins_latched = 0;
        s_coins_latched_engine = 0;
        s_coins_latched_level = 0;
    }

    const int helmet_on = load_int(&s_toggle[HERC_CHEAT_HELMET]) != 0;
    const int unlimited_on = load_int(&s_toggle[HERC_CHEAT_UNLIMITED_ENERGY]) != 0;
    const int health_on = load_int(&s_toggle[HERC_CHEAT_INFINITE_HEALTH]) != 0;
    const int lives_on = load_int(&s_toggle[HERC_CHEAT_LIVES]) != 0;

    take_restore_cleanup(health_on);

    /* Disabling only stops maintaining charges/health; it never writes or
     * restores the active power slot over the player's selection. */
    if (!helmet_on && s_helmet_applied) {
        psx_mod_counter_add("hercules.cheats.helmet.off", 1);
        s_helmet_applied = 0;
    }
    if (!unlimited_on && s_unlimited_energy_applied) {
        psx_mod_counter_add("hercules.cheats.unlimited_energy.off", 1);
        s_unlimited_energy_applied = 0;
    }
    if (!health_on && s_health_applied)
        restore_infinite_health();

    if (s_stable >= HERC_APPLY_VBLANKS) {
        if (helmet_on)
            apply_helmet(engine);
        if (unlimited_on)
            apply_unlimited_energy(engine);
        if (health_on)
            apply_infinite_health();
        if (lives_on)
            apply_lives();
    }

    if (s_stable >= HERC_GRANT_VBLANKS) {
        if (load_int(&s_pending[HERC_CHEAT_LETTERS]) != 0) {
            apply_letters();
            store_int(&s_pending[HERC_CHEAT_LETTERS], 0);
        }
        if (load_int(&s_pending[HERC_CHEAT_COINS]) != 0) {
            apply_coins(engine, level);
            store_int(&s_pending[HERC_CHEAT_COINS], 0);
        }
    }

    refresh_coins_latch(engine, level);
}

static void on_activate(void) {
    /* Host-side bookkeeping only.  Fresh level entry is detected from the
     * engine markers themselves; nothing is written to guest RAM here. */
    forget_level_state();
    s_restored = 0;
}

static void on_savestate(void) {
    /* Runs on successful guest-state restore.  Mod contract: no gameplay
     * advancement and no guest writes here; only rebind host bookkeeping. */
    forget_level_state();
    s_restored = 1;
}

int herc_cheats_available(int cheat) {
    return supported_build() && valid_cheat(cheat);
}

int herc_cheats_enabled(int cheat) {
    if (!herc_cheats_available(cheat))
        return 0;
    if (cheat == HERC_CHEAT_ENERGY) { /* legacy combined alias */
        return load_int(&s_toggle[HERC_CHEAT_UNLIMITED_ENERGY]) != 0 &&
               load_int(&s_toggle[HERC_CHEAT_INFINITE_HEALTH]) != 0;
    }
    if (is_one_shot(cheat))
        return load_int(&s_pending[cheat]) != 0;
    return load_int(&s_toggle[cheat]) != 0;
}

int herc_cheats_grant(int cheat) {
    if (!herc_cheats_available(cheat))
        return 0;
    if (cheat == HERC_CHEAT_ENERGY) {
        store_int(&s_toggle[HERC_CHEAT_UNLIMITED_ENERGY], 1);
        store_int(&s_toggle[HERC_CHEAT_INFINITE_HEALTH], 1);
    } else if (is_one_shot(cheat)) {
        store_int(&s_pending[cheat], 1);
    } else {
        store_int(&s_toggle[cheat], 1);
    }
    return 1;
}

int herc_cheats_set(int cheat, int enabled) {
    if (!herc_cheats_available(cheat))
        return 0;
    const int on = enabled != 0;
    if (cheat == HERC_CHEAT_ENERGY) { /* legacy combined alias */
        store_int(&s_toggle[HERC_CHEAT_UNLIMITED_ENERGY], on ? 1 : 0);
        store_int(&s_toggle[HERC_CHEAT_INFINITE_HEALTH], on ? 1 : 0);
    } else if (is_one_shot(cheat)) {
        store_int(&s_pending[cheat], on ? 1 : 0);
    } else {
        store_int(&s_toggle[cheat], on ? 1 : 0);
    }
    return 1;
}

PSX_MOD_CONSTRUCTOR(hercules_register_cheats) {
    (void)psx_mod_register_activation_plugin("hercules.cheats", on_activate);
    (void)psx_mod_register_vblank_plugin("hercules.cheats", on_vblank);
    (void)psx_mod_register_savestate_plugin("hercules.cheats", on_savestate);

    /* Deployment fallback: the packaged title build already has
     * hercules.ntsc-speed active by default, and that plugin has no VBlank or
     * savestate callback of its own.  If the new hercules.cheats manifest has
     * not been staged into the installed bundle yet, registering the same
     * idempotent callbacks here still gives the menu working cheats.  When
     * both plans are active the second call in a VBlank only repeats the same
     * idempotent state values. */
    (void)psx_mod_register_vblank_plugin("hercules.ntsc-speed", on_vblank);
    (void)psx_mod_register_savestate_plugin("hercules.ntsc-speed", on_savestate);

    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_OV9_HIT_CHECK_SITE, HERC_OV9_HIT_CHECK_WORD, on_ov9_hit_check);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_OV9_HIT_CHECK_SITE, HERC_OV9_HIT_CHECK_WORD, on_ov9_hit_check);
    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_E1_ENERGY_STORE_SITE, HERC_E1_ENERGY_STORE_WORD, on_health_store);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_E1_ENERGY_STORE_SITE, HERC_E1_ENERGY_STORE_WORD, on_health_store);
    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_E3_ENERGY_STORE_SITE, HERC_E3_ENERGY_STORE_WORD, on_health_store);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_E3_ENERGY_STORE_SITE, HERC_E3_ENERGY_STORE_WORD, on_health_store);
    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_OV9_ENERGY_STORE_SITE, HERC_OV9_ENERGY_STORE_WORD, on_health_store);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_OV9_ENERGY_STORE_SITE, HERC_OV9_ENERGY_STORE_WORD, on_health_store);
    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_E1_SWORD_DRAIN1_SITE, HERC_SWORD_STORE_WORD, on_sword_charge_store);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_E1_SWORD_DRAIN1_SITE, HERC_SWORD_STORE_WORD, on_sword_charge_store);
    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_E1_SWORD_DRAIN2_SITE, HERC_SWORD_STORE_WORD, on_sword_charge_store);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_E1_SWORD_DRAIN2_SITE, HERC_SWORD_STORE_WORD, on_sword_charge_store);
    (void)psx_mod_register_instruction_plugin("hercules.cheats",
        HERC_E1_SWORD_DRAIN3_SITE, HERC_SWORD_STORE_WORD, on_sword_charge_store);
    (void)psx_mod_register_instruction_plugin("hercules.ntsc-speed",
        HERC_E1_SWORD_DRAIN3_SITE, HERC_SWORD_STORE_WORD, on_sword_charge_store);
}
