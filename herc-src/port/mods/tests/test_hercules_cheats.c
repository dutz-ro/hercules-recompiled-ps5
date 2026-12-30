/* Host-side state-machine and boundary checks for hercules_cheats.c.
 *
 * Synthetic guest-RAM/register harness for the C API, split Unlimited Energy
 * / Infinite Health toggles, legacy combined id, every sword charge/drain
 * path, manual-selection preservation, native damage models, boundaries and
 * one-shot/restore logic.  It does NOT execute the PS1 game; gameplay
 * semantics are verified statically in hercules_cheats.c and by
 * verify_cheats_game_semantics.py against the SCES-00891 disassembly.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mod_plugins.h"
#include "cpu_state.h"
#include "hercules_addrs.h"
#include "herc_cheats.h"

/* ---- narrow runtime stubs ------------------------------------------------ */

#define RAM_BASE 0x80000000u
#define RAM_SIZE (2u << 20)
static uint8_t g_ram[RAM_SIZE];

#define MAX_TEST_HOOKS 16
typedef struct {
    uint32_t site;
    uint32_t word;
    PSXModFunctionEntryCallback callback;
} TestHook;

typedef struct {
    char id[64];
    PSXModVBlankCallback vblank;
    PSXModActivationCallback activate;
    PSXModActivationCallback savestate;
    TestHook hooks[MAX_TEST_HOOKS];
    int nhooks;
} Reg;

static Reg g_regs[16];
static int g_nregs;

static Reg* reg_for(const char* id) {
    for (int i = 0; i < g_nregs; ++i)
        if (strcmp(g_regs[i].id, id) == 0) return &g_regs[i];
    if (g_nregs >= 16) return NULL;
    Reg* r = &g_regs[g_nregs++];
    memset(r, 0, sizeof *r);
    snprintf(r->id, sizeof r->id, "%s", id);
    return r;
}

int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback cb) {
    Reg* r = reg_for(id);
    if (!r || r->activate) return 0;
    r->activate = cb; return 1;
}

int psx_mod_register_vblank_plugin(const char* id, PSXModVBlankCallback cb) {
    Reg* r = reg_for(id);
    if (!r || r->vblank) return 0;
    r->vblank = cb; return 1;
}

int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback cb) {
    Reg* r = reg_for(id);
    if (!r || r->savestate) return 0;
    r->savestate = cb; return 1;
}

int psx_mod_register_instruction_plugin(const char* id, uint32_t address,
                                        uint32_t expected,
                                        PSXModFunctionEntryCallback cb) {
    Reg* r = reg_for(id);
    if (!r || !cb || r->nhooks >= MAX_TEST_HOOKS) return 0;
    for (int i = 0; i < r->nhooks; ++i)
        if (r->hooks[i].site == address) return 0;
    r->hooks[r->nhooks].site = address;
    r->hooks[r->nhooks].word = expected;
    r->hooks[r->nhooks].callback = cb;
    ++r->nhooks;
    return 1;
}

static const TestHook* find_hook(const Reg* r, uint32_t site) {
    if (!r) return NULL;
    for (int i = 0; i < r->nhooks; ++i)
        if (r->hooks[i].site == site) return &r->hooks[i];
    return NULL;
}

void psx_mod_counter_add(const char* name, uint32_t delta) { (void)name; (void)delta; }

static int in_ram(uint32_t address, uint32_t bytes) {
    return address >= RAM_BASE &&
           (uint64_t)address + bytes <= (uint64_t)RAM_BASE + RAM_SIZE;
}

uint8_t psx_mod_read_byte(uint32_t address) {
    return in_ram(address, 1) ? g_ram[address - RAM_BASE] : 0;
}
void psx_mod_write_byte(uint32_t address, uint8_t value) {
    if (!in_ram(address, 1)) { fprintf(stderr, "write out of RAM: %08x\n", address); return; }
    g_ram[address - RAM_BASE] = value;
}
uint16_t psx_mod_read_half(uint32_t address) {
    if (!in_ram(address, 2)) return 0;
    const uint32_t o = address - RAM_BASE;
    return (uint16_t)(g_ram[o] | ((uint16_t)g_ram[o + 1] << 8));
}
void psx_mod_write_half(uint32_t address, uint16_t value) {
    if (!in_ram(address, 2)) { fprintf(stderr, "write out of RAM: %08x\n", address); return; }
    const uint32_t o = address - RAM_BASE;
    g_ram[o] = (uint8_t)value; g_ram[o + 1] = (uint8_t)(value >> 8);
}
uint32_t psx_mod_read_word(uint32_t address) {
    if (!in_ram(address, 4)) return 0;
    const uint32_t o = address - RAM_BASE;
    return (uint32_t)g_ram[o] | ((uint32_t)g_ram[o + 1] << 8) |
           ((uint32_t)g_ram[o + 2] << 16) | ((uint32_t)g_ram[o + 3] << 24);
}
void psx_mod_write_word(uint32_t address, uint32_t value) {
    if (!in_ram(address, 4)) { fprintf(stderr, "write out of RAM: %08x\n", address); return; }
    const uint32_t o = address - RAM_BASE;
    for (int i = 0; i < 4; ++i) g_ram[o + i] = (uint8_t)(value >> (8 * i));
}

/* ---- helpers ------------------------------------------------------------- */

static int failures;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); ++failures; } \
} while (0)

static void put8(uint32_t a, uint8_t v) { psx_mod_write_byte(a, v); }
static void put16(uint32_t a, uint16_t v) { psx_mod_write_half(a, v); }
static void put32(uint32_t a, uint32_t v) { psx_mod_write_word(a, v); }
static uint8_t get8(uint32_t a) { return psx_mod_read_byte(a); }
static uint16_t get16(uint32_t a) { return psx_mod_read_half(a); }
static int16_t gets16(uint32_t a) { return (int16_t)psx_mod_read_half(a); }

static const uint32_t ACTIVE_SLOT = 0x800721A4u; /* ENGINE1 GP+0x15C */
static const uint32_t PWR_LIGHTNING = HERC_POWER + 0u; /* 0x8003506E, slot 1 */
static const uint32_t PWR_FIREBALL  = HERC_POWER + 2u; /* 0x80035070, slot 2 */
static const uint32_t PWR_SONIC     = HERC_POWER + 4u; /* 0x80035072, slot 3 */
static const uint32_t PWR_HELMET    = HERC_POWER + 6u; /* 0x80035074, slot 4 */
static const uint32_t E3_HERO_PTR   = 0x80068428u;
static const uint32_t E1_HERO_PTR   = 0x80074850u;
static const uint32_t TEST_HERO     = 0x80150000u;

static uint32_t sword_addr(uint32_t slot) { return HERC_POWER + 2u * (slot - 1u); }

static PSXModVBlankCallback g_vblank;
static PSXModActivationCallback g_savestate, g_savestate_fallback;

static void reset_guest(void) {
    memset(g_ram, 0, sizeof g_ram);
    put32(HERC_E1_DECODE_SITE, HERC_E1_DECODE_WORD);
    put8(HERC_LEVEL, 1);
    put8(HERC_EXIT_CODE, 0);
    put8(HERC_DEMO_FLAG_A, 0);
    put8(HERC_DEMO_FLAG_B, 0);
    put16(HERC_MAX_ENERGY, 0x80);
    put16(HERC_ENERGY, 0x40);
    put8(HERC_LIVES, 3);
    put16(HERC_LETTERS, 0);
    put16(HERC_CHEATS, 0);
    put16(HERC_COINS_A, 1); put16(HERC_COINS_A + 2u, 10);
    put16(HERC_COINS_B, 2); put16(HERC_COINS_B + 2u, 20);
    /* normal selected; no swords owned; helmet already owned at 0x40 */
    put8(ACTIVE_SLOT, 0);
    put16(PWR_LIGHTNING, 0);
    put16(PWR_FIREBALL, 0);
    put16(PWR_SONIC, 0);
    put16(PWR_HELMET, 0x40);
    put32(E1_HERO_PTR, TEST_HERO);
    put32(E3_HERO_PTR, TEST_HERO);
    put32(TEST_HERO + 0x54u, 0);
    put8(TEST_HERO + 0xECu, 0);
}

static void tick(int n) { for (int i = 0; i < n; ++i) g_vblank(); }

static void reset_api(void) {
    for (int i = 0; i < HERC_CHEAT_COUNT; ++i) herc_cheats_set(i, 0);
    herc_cheats_set(HERC_CHEAT_LETTERS, 0);
    herc_cheats_set(HERC_CHEAT_COINS, 0);
    if (g_savestate) g_savestate();
}

static const TestHook* own_hook(uint32_t site) { return find_hook(reg_for("hercules.cheats"), site); }
static CPUState cpu_for(uint32_t gpr4_slot, uint32_t gpr3_addr, uint32_t gpr2_val) {
    CPUState cpu; memset(&cpu, 0, sizeof cpu);
    cpu.gpr[4] = gpr4_slot; cpu.gpr[3] = gpr3_addr; cpu.gpr[2] = gpr2_val;
    return cpu;
}

/* ---- registration / API / legacy identifier ------------------------------ */

static void test_registration(void) {
    Reg* own = reg_for("hercules.cheats");
    Reg* fb = reg_for("hercules.ntsc-speed");
    g_vblank = own->vblank ? own->vblank : fb->vblank;
    g_savestate = own->savestate ? own->savestate : fb->savestate;
    g_savestate_fallback = fb->savestate;
    CHECK(own->vblank && own->activate && own->savestate, "primary callbacks registered");
    CHECK(fb->vblank && g_savestate_fallback, "fallback callbacks registered");
    CHECK(HERC_CHEAT_HELMET == 0 && HERC_CHEAT_ENERGY == 1 && HERC_CHEAT_LIVES == 2 &&
          HERC_CHEAT_LETTERS == 3 && HERC_CHEAT_COINS == 4 &&
          HERC_CHEAT_UNLIMITED_ENERGY == 5 && HERC_CHEAT_INFINITE_HEALTH == 6 &&
          HERC_CHEAT_COUNT == 7, "enum numeric compatibility and new ids");
    CHECK(find_hook(own, 0x80076C04u) && find_hook(own, 0x80076C04u)->word == 0x30420002u,
          "OV9 helmet guard hook/word");
    CHECK(find_hook(own, 0x8005D13Cu) && find_hook(own, 0x8005D13Cu)->word == 0xA422506Cu &&
          find_hook(own, 0x8005951Cu) && find_hook(own, 0x8005951Cu)->word == 0xA4820000u &&
          find_hook(own, 0x80076CB8u) && find_hook(own, 0x80076CB8u)->word == 0xA422506Cu,
          "three health-store hooks/words");
    const uint32_t drains[3] = {0x8005C2F8u, 0x8005C974u, 0x8005EDA8u};
    for (int i = 0; i < 3; ++i)
        CHECK(find_hook(own, drains[i]) && find_hook(own, drains[i])->word == 0xA4620000u &&
              find_hook(fb, drains[i]) && find_hook(fb, drains[i])->word == 0xA4620000u,
              "sword charge drain hook/word");
}

static void test_api_validation_and_defaults(void) {
    reset_api();
    for (int i = 0; i < HERC_CHEAT_COUNT; ++i) {
        CHECK(herc_cheats_available(i) == 1, "all ids including legacy available");
        CHECK(herc_cheats_enabled(i) == 0, "all cheats off by default");
    }
    CHECK(herc_cheats_available(-1) == 0 && herc_cheats_available(HERC_CHEAT_COUNT) == 0,
          "invalid ids unavailable");
    CHECK(herc_cheats_set(-1, 1) == 0 && herc_cheats_set(HERC_CHEAT_COUNT, 1) == 0,
          "invalid set rejected");
    CHECK(herc_cheats_grant(-1) == 0 && herc_cheats_enabled(-1) == 0, "invalid grant/enabled");
}

static void test_legacy_energy_alias(void) {
    reset_api();
    CHECK(herc_cheats_set(HERC_CHEAT_ENERGY, 1) == 1, "legacy set on accepted");
    CHECK(herc_cheats_enabled(HERC_CHEAT_UNLIMITED_ENERGY) == 1 &&
          herc_cheats_enabled(HERC_CHEAT_INFINITE_HEALTH) == 1 &&
          herc_cheats_enabled(HERC_CHEAT_ENERGY) == 1, "legacy on enables both new toggles");
    CHECK(herc_cheats_enabled(HERC_CHEAT_HELMET) == 0 && herc_cheats_enabled(HERC_CHEAT_LIVES) == 0 &&
          herc_cheats_enabled(HERC_CHEAT_LETTERS) == 0 && herc_cheats_enabled(HERC_CHEAT_COINS) == 0,
          "legacy alias does not affect other cheats");
    CHECK(herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 0) == 1, "independent off accepted");
    CHECK(herc_cheats_enabled(HERC_CHEAT_ENERGY) == 0 &&
          herc_cheats_enabled(HERC_CHEAT_INFINITE_HEALTH) == 1, "legacy reflects both-on state");
    CHECK(herc_cheats_grant(HERC_CHEAT_ENERGY) == 1, "legacy grant accepted");
    CHECK(herc_cheats_enabled(HERC_CHEAT_UNLIMITED_ENERGY) == 1 &&
          herc_cheats_enabled(HERC_CHEAT_INFINITE_HEALTH) == 1, "legacy grant enables both");
    CHECK(herc_cheats_set(HERC_CHEAT_ENERGY, 0) == 1, "legacy set off");
    CHECK(herc_cheats_enabled(HERC_CHEAT_UNLIMITED_ENERGY) == 0 &&
          herc_cheats_enabled(HERC_CHEAT_INFINITE_HEALTH) == 0, "legacy off disables both");
    reset_api();
}

/* ---- boundaries ---------------------------------------------------------- */

static void test_title_and_demo_boundaries(void) {
    reset_guest(); reset_api();
    put16(PWR_LIGHTNING, 0x20); put16(PWR_FIREBALL, 0x30); put16(PWR_SONIC, 0x40);
    put8(ACTIVE_SLOT, 2);
    put32(HERC_TI_DECODE_SITE, HERC_TI_DECODE_WORD);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    herc_cheats_set(HERC_CHEAT_LIVES, 1);
    herc_cheats_grant(HERC_CHEAT_LETTERS); herc_cheats_grant(HERC_CHEAT_COINS);
    tick(12);
    CHECK(get8(ACTIVE_SLOT) == 2, "title: active slot untouched");
    CHECK(get16(PWR_HELMET) == 0x40 && get16(PWR_LIGHTNING) == 0x20 &&
          get16(PWR_FIREBALL) == 0x30 && get16(PWR_SONIC) == 0x40, "title: charges untouched");
    CHECK(gets16(HERC_ENERGY) == 0x40 && get8(HERC_LIVES) == 3, "title: health/lives untouched");
    CHECK(get16(HERC_LETTERS) == 0 && get16(HERC_COINS_A) == 1, "title: grants wait");
    CHECK(herc_cheats_enabled(HERC_CHEAT_LETTERS) == 1, "title: letters pending");

    reset_guest(); reset_api();
    put16(PWR_LIGHTNING, 0x20); put8(ACTIVE_SLOT, 4); put8(HERC_DEMO_FLAG_A, 1);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(12);
    CHECK(get8(ACTIVE_SLOT) == 4 && get16(PWR_HELMET) == 0x40 && get16(PWR_LIGHTNING) == 0x20 &&
          gets16(HERC_ENERGY) == 0x40, "demo flags protect all toggles");

    reset_guest(); reset_api();
    put8(HERC_EXIT_CODE, 5); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    herc_cheats_grant(HERC_CHEAT_LETTERS);
    tick(12);
    CHECK(get16(PWR_LIGHTNING) == 0x20 && gets16(HERC_ENERGY) == 0x40 && get16(HERC_LETTERS) == 0,
          "exit_code guard");

    reset_guest(); reset_api(); put8(HERC_LEVEL, 0); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1); herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(12);
    CHECK(get16(PWR_LIGHTNING) == 0x20 && gets16(HERC_ENERGY) == 0x40, "level 0 guard");

    reset_guest(); reset_api(); put8(HERC_LEVEL, 12); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1); herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(12);
    CHECK(get16(PWR_LIGHTNING) == 0x20 && gets16(HERC_ENERGY) == 0x40, "level 12 guard");

    reset_guest(); reset_api(); put16(HERC_MAX_ENERGY, 0); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1); herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(12);
    CHECK(get16(PWR_LIGHTNING) == 0x20 && gets16(HERC_ENERGY) == 0x40, "max_energy guard");

    reset_guest(); reset_api(); put32(HERC_E1_DECODE_SITE, 0); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1); herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(12);
    CHECK(get16(PWR_LIGHTNING) == 0x20 && gets16(HERC_ENERGY) == 0x40, "overlay absence guard");
}

/* ---- continuous toggles + one-shot grants --------------------------------- */

static void test_continuous_and_grants(void) {
    reset_guest(); reset_api();
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    herc_cheats_set(HERC_CHEAT_LIVES, 1);
    herc_cheats_grant(HERC_CHEAT_LETTERS); herc_cheats_grant(HERC_CHEAT_COINS);
    tick(1);
    CHECK(get8(ACTIVE_SLOT) == 0, "continuous toggles never select a power slot");
    CHECK(get16(PWR_HELMET) == 0xFF, "helmet charge available");
    CHECK(get16(PWR_LIGHTNING) == 0 && get16(PWR_FIREBALL) == 0 && get16(PWR_SONIC) == 0,
          "Unlimited Energy does not grant unowned swords");
    CHECK(gets16(HERC_ENERGY) == 0x80 && get8(HERC_LIVES) == 9, "health/lives maintained");
    CHECK(get16(HERC_LETTERS) == 0 && get16(HERC_COINS_A) == 1, "grants wait for stable level");

    put16(PWR_LIGHTNING, 0x20); put16(PWR_FIREBALL, 0x40); put16(PWR_SONIC, 0x60);
    tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0xFF && get16(PWR_FIREBALL) == 0xFF && get16(PWR_SONIC) == 0xFF,
          "Unlimited Energy holds all acquired swords full");
    CHECK(get8(ACTIVE_SLOT) == 0, "Unlimited Energy never forces selection");
    tick(6); /* total 8 single callbacks */
    CHECK(get16(HERC_LETTERS) == 0x00FF && get16(HERC_COINS_A) == 20 && get16(HERC_COINS_B) == 10,
          "one-shot grants applied after stability");
    CHECK(herc_cheats_enabled(HERC_CHEAT_LETTERS) == 0 &&
          herc_cheats_enabled(HERC_CHEAT_COINS) == 0, "grant pending flags consumed");
    put16(HERC_LETTERS, 0); tick(10);
    CHECK(get16(HERC_LETTERS) == 0, "letters grant does not repeat");

    /* Level reset clears unacquired swords; Unlimited Energy must not grant. */
    put8(ACTIVE_SLOT, 0);
    put16(PWR_LIGHTNING, 0); put16(PWR_FIREBALL, 0); put16(PWR_SONIC, 0);
    put16(PWR_HELMET, 0); put16(HERC_ENERGY, 0x10); put8(HERC_LIVES, 1);
    tick(1);
    CHECK(get8(ACTIVE_SLOT) == 0, "level reset: slot remains normal");
    CHECK(get16(PWR_HELMET) == 0xFF, "level reset: helmet available");
    CHECK(get16(PWR_LIGHTNING) == 0 && get16(PWR_FIREBALL) == 0 && get16(PWR_SONIC) == 0,
          "level reset: unowned swords remain zero");
    CHECK(gets16(HERC_ENERGY) == 0x80 && get8(HERC_LIVES) == 9, "level reset health/lives");
}

static void test_grant_cancel_and_zero_totals(void) {
    reset_guest(); reset_api();
    herc_cheats_grant(HERC_CHEAT_LETTERS);
    CHECK(herc_cheats_enabled(HERC_CHEAT_LETTERS) == 1, "letters pending after grant");
    herc_cheats_set(HERC_CHEAT_LETTERS, 0);
    CHECK(herc_cheats_enabled(HERC_CHEAT_LETTERS) == 0, "letters pending cancelled");
    tick(12);
    CHECK(get16(HERC_LETTERS) == 0, "cancelled letters not applied");
    CHECK(herc_cheats_set(HERC_CHEAT_COINS, 1) == 1 && herc_cheats_enabled(HERC_CHEAT_COINS) == 1,
          "set coins queues grant");
    reset_guest(); reset_api();
    put16(HERC_COINS_A, 0); put16(HERC_COINS_A + 2u, 0);
    put16(HERC_COINS_B, 0); put16(HERC_COINS_B + 2u, 0);
    herc_cheats_grant(HERC_CHEAT_COINS); tick(10);
    CHECK(get16(HERC_COINS_A + 2u) == 1 && get16(HERC_COINS_B + 2u) == 1 &&
          get16(HERC_COINS_A) + get16(HERC_COINS_B) == 2, "zero-total coins become 1/1 = 100%");
}

static void test_coin_latch_and_next_level(void) {
    reset_guest(); reset_api();
    herc_cheats_grant(HERC_CHEAT_COINS); tick(10);
    CHECK(get16(HERC_COINS_A) == 20 && get16(HERC_COINS_B) == 10, "initial coin grant reaches totals");
    put16(HERC_COINS_A + 2u, 12); put16(HERC_COINS_B + 2u, 21); tick(1);
    CHECK(get16(HERC_COINS_A) == 21 && get16(HERC_COINS_B) == 12, "coin latch tops up on total growth");
    put8(HERC_LEVEL, 3);
    put16(HERC_COINS_A, 0); put16(HERC_COINS_A + 2u, 5);
    put16(HERC_COINS_B, 0); put16(HERC_COINS_B + 2u, 6);
    tick(12);
    CHECK(get16(HERC_COINS_A) == 0 && get16(HERC_COINS_B) == 0, "coin latch is per-level one-shot");
}

/* ---- Helmet manual selection ---------------------------------------------- */

static void test_helmet_manual_selection_and_disable(void) {
    reset_guest(); reset_api();
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    tick(1);
    CHECK(get8(ACTIVE_SLOT) == 0 && get16(PWR_HELMET) == 0xFF, "Helmet ON: available, not forced");
    put8(ACTIVE_SLOT, 1); put16(PWR_LIGHTNING, 0x55); tick(3);
    CHECK(get8(ACTIVE_SLOT) == 1 && get16(PWR_LIGHTNING) == 0x55 && get16(PWR_HELMET) == 0xFF,
          "manual sword selection preserved; other item untouched");
    put8(ACTIVE_SLOT, 4); tick(3);
    CHECK(get8(ACTIVE_SLOT) == 4 && get16(PWR_HELMET) == 0xFF, "manual helmet selection held");
    put16(PWR_HELMET, 0x10); tick(1);
    CHECK(get16(PWR_HELMET) == 0xFF && get8(ACTIVE_SLOT) == 4, "selected helmet never depletes");
    put8(ACTIVE_SLOT, 0); tick(3);
    CHECK(get8(ACTIVE_SLOT) == 0, "manual unequip to normal preserved");

    put8(ACTIVE_SLOT, 4); put16(PWR_HELMET, 0x03);
    herc_cheats_set(HERC_CHEAT_HELMET, 0); tick(3);
    CHECK(get8(ACTIVE_SLOT) == 4 && get16(PWR_HELMET) == 0x03,
          "Helmet OFF: no slot/charge overwrite");
    put16(PWR_HELMET, 0); put8(ACTIVE_SLOT, 0); tick(1);
    CHECK(get16(PWR_HELMET) == 0 && get8(ACTIVE_SLOT) == 0, "helmet depletes normally when OFF");
    herc_cheats_set(HERC_CHEAT_HELMET, 1); tick(1);
    CHECK(get16(PWR_HELMET) == 0xFF && get8(ACTIVE_SLOT) == 0,
          "Helmet re-enable supplies charge without forcing selection");
}

/* ---- Unlimited Energy: every acquired sword, every drain path ------------ */

static uint16_t native_sword_drain(uint32_t slot, uint32_t drain_index) {
    const uint32_t sites[3] = {0x8005C2F8u, 0x8005C974u, 0x8005EDA8u};
    const uint16_t decrement[3] = {1u, 1u, 0x0Cu};
    const uint32_t addr = sword_addr(slot);
    uint16_t charge = get16(addr);
    uint16_t reduced = (uint16_t)(charge - decrement[drain_index]);
    CPUState cpu = cpu_for(slot, addr, reduced);
    own_hook(sites[drain_index])->callback(&cpu, sites[drain_index]);
    uint16_t stored = (uint16_t)cpu.gpr[2];
    put16(addr, stored);
    if ((int16_t)stored <= 0) { put16(addr, 0); put8(ACTIVE_SLOT, 0); }
    return stored;
}

static void test_unlimited_energy_all_swords(void) {
    static const uint16_t initial[4] = {0, 0x20, 0x40, 0x60};
    reset_guest(); reset_api();
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    put16(PWR_LIGHTNING, 0); put16(PWR_FIREBALL, 0); put16(PWR_SONIC, 0);
    tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0 && get16(PWR_FIREBALL) == 0 && get16(PWR_SONIC) == 0,
          "Unlimited Energy grants no unowned sword");
    CHECK(gets16(HERC_ENERGY) == 0x40 && get16(PWR_HELMET) == 0x40 && get8(ACTIVE_SLOT) == 0,
          "Unlimited Energy alone leaves HP, helmet and slot unchanged");

    for (uint32_t slot = 1; slot <= 3; ++slot) put16(sword_addr(slot), initial[slot]);
    tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0xFF && get16(PWR_FIREBALL) == 0xFF && get16(PWR_SONIC) == 0xFF,
          "Unlimited Energy holds all acquired swords at 0xFF");
    CHECK(gets16(HERC_ENERGY) == 0x40 && get16(PWR_HELMET) == 0x40,
          "Unlimited Energy VBlank never touches HP or helmet charge");

    for (uint32_t slot = 1; slot <= 3; ++slot) {
        put8(ACTIVE_SLOT, slot);
        tick(1);
        CHECK(get8(ACTIVE_SLOT) == slot, "manual sword selection preserved");
        for (uint32_t d = 0; d < 3; ++d) {
            const uint32_t sites[3] = {0x8005C2F8u, 0x8005C974u, 0x8005EDA8u};
            CPUState cpu = cpu_for(slot, sword_addr(slot), 0);
            own_hook(sites[d])->callback(&cpu, sites[d]);
            CHECK(cpu.gpr[2] == 0xFF, "drain hook clamps acquired sword for every slot/path");
            CHECK(get8(ACTIVE_SLOT) == slot, "drain hook never changes active slot");
            CHECK(gets16(HERC_ENERGY) == 0x40 && get16(PWR_HELMET) == 0x40,
                  "drain hook never changes HP or helmet charge");
        }
        /* Far beyond normal depletion for each sword. */
        for (int i = 0; i < 600; ++i) native_sword_drain(slot, (uint32_t)(i % 3));
        CHECK(get16(sword_addr(slot)) > 0 && get8(ACTIVE_SLOT) == slot,
              "sword usable beyond normal depletion and stays selected");
    }

    /* Zero/unowned, wrong-address, non-sword slots are never touched. */
    put16(PWR_LIGHTNING, 0);
    CPUState cpu = cpu_for(1, PWR_LIGHTNING, 0);
    own_hook(0x8005C2F8u)->callback(&cpu, 0x8005C2F8u);
    CHECK(cpu.gpr[2] == 0, "unowned sword not granted by drain hook");
    put8(ACTIVE_SLOT, 4); put16(PWR_HELMET, 0x55);
    cpu = cpu_for(4, PWR_HELMET, 0x44);
    own_hook(0x8005C2F8u)->callback(&cpu, 0x8005C2F8u);
    CHECK(cpu.gpr[2] == 0x44, "helmet slot untouched by Unlimited Energy hook");
    put16(PWR_LIGHTNING, 0x30);
    cpu = cpu_for(1, PWR_FIREBALL, 0x11); /* wrong $v1 for slot 1 */
    own_hook(0x8005C2F8u)->callback(&cpu, 0x8005C2F8u);
    CHECK(cpu.gpr[2] == 0x11, "drain hook validates charge address");
    put8(ACTIVE_SLOT, 1);
    cpu = cpu_for(2, PWR_FIREBALL, 0x22); /* $a0 disagrees with active slot */
    own_hook(0x8005C2F8u)->callback(&cpu, 0x8005C2F8u);
    CHECK(cpu.gpr[2] == 0x22, "drain hook validates active slot match");

    /* Disable: current charge/slot preserved; native drain can deactivate. */
    put8(ACTIVE_SLOT, 2); put16(PWR_FIREBALL, 0xFF);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 0); tick(2);
    CHECK(get8(ACTIVE_SLOT) == 2 && get16(PWR_FIREBALL) == 0xFF,
          "Unlimited Energy OFF preserves selection and current charge");
    CHECK(native_sword_drain(2, 0) == 0xFE, "Unlimited Energy OFF lets sword drain normally");
    put8(ACTIVE_SLOT, 2); put16(PWR_FIREBALL, 1);
    CHECK(native_sword_drain(2, 0) == 0 && get8(ACTIVE_SLOT) == 0,
          "Unlimited Energy OFF allows native depletion/deactivation");
    tick(2);
    CHECK(get16(PWR_FIREBALL) == 0 && get8(ACTIVE_SLOT) == 0, "depleted sword not restored while OFF");
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1); tick(2);
    CHECK(get16(PWR_FIREBALL) == 0 && get8(ACTIVE_SLOT) == 0,
          "re-enable never grants a depleted/unowned sword");
    put16(PWR_FIREBALL, 0x40); tick(1);
    CHECK(get16(PWR_FIREBALL) == 0xFF && get8(ACTIVE_SLOT) == 0,
          "re-acquired sword preserved without forced selection");
}

/* ---- Infinite Health only + ON/OFF combination matrix --------------------- */

static void test_infinite_health_only_and_combos(void) {
    reset_guest(); reset_api();
    put16(PWR_LIGHTNING, 0x20); put16(PWR_FIREBALL, 0x40); put16(PWR_SONIC, 0x60);
    put16(HERC_ENERGY, 0x40); put8(ACTIVE_SLOT, 2);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x80, "Infinite Health fills HP");
    CHECK(get16(PWR_LIGHTNING) == 0x20 && get16(PWR_FIREBALL) == 0x40 && get16(PWR_SONIC) == 0x60,
          "Infinite Health does not alter sword charges");
    CHECK(get16(PWR_HELMET) == 0x40 && get8(ACTIVE_SLOT) == 2,
          "Infinite Health does not alter helmet charge or active slot");

    const uint32_t health_sites[3] = {0x8005D13Cu, 0x8005951Cu, 0x80076CB8u};
    for (int mode = 0; mode < 4; ++mode) {
        const int ue_on = (mode & 1) != 0;
        const int ih_on = (mode & 2) != 0;
        reset_guest(); reset_api();
        put16(PWR_LIGHTNING, 0x20); put16(HERC_ENERGY, 0x40); put8(ACTIVE_SLOT, 1);
        if (ue_on) herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
        if (ih_on) herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
        tick(1);
        CHECK(get16(PWR_LIGHTNING) == (ue_on ? 0xFF : 0x20), "matrix: sword depends only on UE");
        CHECK(gets16(HERC_ENERGY) == (ih_on ? 0x80 : 0x40), "matrix: HP depends only on IH");
        for (int s = 0; s < 3; ++s) {
            CPUState h = cpu_for(0, 0, 0x11);
            own_hook(health_sites[s])->callback(&h, health_sites[s]);
            CHECK(h.gpr[2] == (uint32_t)(ih_on ? 0x80 : 0x11),
                  "matrix: health hook depends only on IH");
        }
        CPUState sw = cpu_for(1, PWR_LIGHTNING, 0);
        own_hook(0x8005C2F8u)->callback(&sw, 0x8005C2F8u);
        CHECK(sw.gpr[2] == (uint32_t)(ue_on ? 0xFF : 0), "matrix: sword hook depends only on UE");
    }

    /* Turning one off leaves the other active; disabling IH stops HP clamp. */
    reset_guest(); reset_api();
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    put16(PWR_LIGHTNING, 0x20); put16(HERC_ENERGY, 0x40); tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0xFF && gets16(HERC_ENERGY) == 0x80, "both ON");
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 0); tick(1);
    put16(HERC_ENERGY, 0x30); put16(PWR_LIGHTNING, 0x22); tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x30 && get16(PWR_LIGHTNING) == 0xFF, "IH off, UE still active");
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1); put16(HERC_ENERGY, 0x30); tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x80, "IH re-enabled refills HP");
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 0); put16(PWR_LIGHTNING, 0x22); tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0x22 && gets16(HERC_ENERGY) == 0x80, "UE off, IH still active");
}

/* ---- native damage-path models (offline evidence only) -------------------- */

static void native_e1_helmet_frame(uint32_t hero) {
    put32(hero + 0x54u, (psx_mod_read_word(hero + 0x54u) & ~3u) | 4u);
    put16(hero + 0x4Au, 0x0004u);
    put8(hero + 0xECu, 0);
    uint16_t c = get16(PWR_HELMET);
    if (c > 0) --c;
    put16(PWR_HELMET, c);
    if (c == 0) { put8(ACTIVE_SLOT, 0); put16(PWR_HELMET, 0); }
}

static void native_e1_nonhelmet_frame(uint32_t hero) {
    put32(hero + 0x54u, psx_mod_read_word(hero + 0x54u) & ~4u);
    put16(hero + 0x4Au, 0x00A0u);
    put8(hero + 0xECu, 0);
}

static uint16_t native_e1_hit(uint32_t hero, uint16_t damage) {
    if (get8(hero + 0xECu) != 0) return get16(HERC_ENERGY);
    if (get8(ACTIVE_SLOT) == 4) return get16(HERC_ENERGY);
    uint16_t reduced = (uint16_t)(get16(HERC_ENERGY) - damage);
    CPUState cpu; memset(&cpu, 0, sizeof cpu); cpu.gpr[2] = reduced;
    own_hook(0x8005D13Cu)->callback(&cpu, 0x8005D13Cu);
    uint16_t stored = (uint16_t)cpu.gpr[2];
    if ((int16_t)stored <= 0) stored = 0;
    put16(HERC_ENERGY, stored);
    if (stored > 0) put8(hero + 0xECu, 0x3C);
    return stored;
}

static uint16_t native_e3_hit(uint32_t hero, uint16_t damage) {
    if (get8(hero + 0xECu) != 0) return get16(HERC_ENERGY);
    uint16_t reduced = (uint16_t)(get16(HERC_ENERGY) - damage);
    CPUState cpu; memset(&cpu, 0, sizeof cpu); cpu.gpr[2] = reduced;
    own_hook(0x8005951Cu)->callback(&cpu, 0x8005951Cu);
    uint16_t stored = (uint16_t)cpu.gpr[2];
    put16(HERC_ENERGY, stored);
    if ((int16_t)stored > 0) put8(hero + 0xECu, 0x40);
    return stored;
}

static int native_ov9_hit(uint16_t damage) {
    CPUState cpu; memset(&cpu, 0, sizeof cpu);
    cpu.gpr[2] = get16(HERC_CHEATS);
    own_hook(0x80076C04u)->callback(&cpu, 0x80076C04u);
    if (cpu.gpr[2] & 2u) return 0;
    uint16_t reduced = (uint16_t)(get16(HERC_ENERGY) - damage);
    memset(&cpu, 0, sizeof cpu); cpu.gpr[2] = reduced;
    own_hook(0x80076CB8u)->callback(&cpu, 0x80076CB8u);
    put16(HERC_ENERGY, (uint16_t)cpu.gpr[2]);
    return 1;
}

static void test_native_helmet_damage_no_health_cheat(void) {
    const uint32_t hero = TEST_HERO;
    reset_guest(); reset_api();
    put8(ACTIVE_SLOT, 0); put16(HERC_ENERGY, 0x80);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    tick(1);
    put8(ACTIVE_SLOT, 4); native_e1_helmet_frame(hero); tick(1);
    CHECK((psx_mod_read_word(hero + 0x54u) & 7u) == 4u && get8(hero + 0xECu) == 0,
          "helmet frame: state 4, ec 0");
    CHECK(native_e1_hit(hero, 0x20) == 0x80 && get8(hero + 0xECu) == 0,
          "selected helmet blocks hit before cooldown");
    put8(ACTIVE_SLOT, 1); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(get8(ACTIVE_SLOT) == 1 && (psx_mod_read_word(hero + 0x54u) & 7u) == 0u &&
          get8(hero + 0xECu) == 0, "switch to sword clears state 4; no timer");
    CHECK(native_e1_hit(hero, 0x20) == 0x60 && get8(hero + 0xECu) == 0x3C,
          "Helmet-only: native health damage after slot 4->1 (no health cheat)");
    tick(4);
    CHECK(get8(hero + 0xECu) == 0x3C && get16(HERC_ENERGY) == 0x60,
          "backend preserves legitimate cooldown and damaged health");
    CHECK(native_e1_hit(hero, 0x20) == 0x60, "legitimate cooldown blocks immediate hit");
    put8(hero + 0xECu, 0);
    put8(ACTIVE_SLOT, 0); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(native_e1_hit(hero, 0x20) == 0x40, "Helmet-only: damage after slot 4->0");
}

static void test_overlap_and_split_native_behaviour(void) {
    const uint32_t hero = TEST_HERO;
    /* Helmet + Infinite Health ON, Unlimited Energy OFF: this is the overlap
       that removes visible damage after leaving helmet. */
    reset_guest(); reset_api();
    put8(ACTIVE_SLOT, 0); put16(HERC_ENERGY, 0x80);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(1);
    put8(ACTIVE_SLOT, 4); native_e1_helmet_frame(hero); tick(1);
    CHECK(native_e1_hit(hero, 0x20) == 0x80, "helmet + Infinite Health blocks at helmet");
    put8(ACTIVE_SLOT, 1); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(get8(ACTIVE_SLOT) == 1 && get8(hero + 0xECu) == 0, "leaves helmet normally");
    CHECK(native_e1_hit(hero, 0x20) == 0x80 && get8(hero + 0xECu) == 0x3C,
          "OVERLAP: Infinite Health clamps HP after slot 4->1; cooldown still runs");
    tick(3);
    CHECK(get8(hero + 0xECu) == 0x3C && get16(HERC_ENERGY) == 0x80,
          "backend preserves cooldown and HP clamp");
    put8(hero + 0xECu, 0);
    put8(ACTIVE_SLOT, 0); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(native_e1_hit(hero, 0x20) == 0x80, "Infinite Health clamps in normal slot too");

    /* Helmet + Unlimited Energy ON, Infinite Health OFF: swords survive but
       native HP damage still applies after leaving helmet. */
    reset_guest(); reset_api();
    put8(ACTIVE_SLOT, 0); put16(HERC_ENERGY, 0x80); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    tick(1);
    put8(ACTIVE_SLOT, 4); native_e1_helmet_frame(hero); tick(1);
    put8(ACTIVE_SLOT, 1); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0xFF, "Unlimited Energy preserves acquired sword");
    CHECK(native_e1_hit(hero, 0x20) == 0x60,
          "Unlimited Energy alone does NOT prevent HP damage after slot 4->1");
    CHECK(get8(hero + 0xECu) == 0x3C, "native hit cooldown runs with UE alone");
}

static void test_native_engine3_and_ov9_paths(void) {
    const uint32_t hero = TEST_HERO;
    reset_guest(); reset_api();
    put32(HERC_E1_DECODE_SITE, 0); put32(HERC_E3_DECODE_SITE, HERC_E3_DECODE_WORD);
    put8(HERC_LEVEL, 2); put16(HERC_MAX_ENERGY, 0x80); put16(HERC_ENERGY, 0x80);
    put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    tick(1);
    CHECK(get16(PWR_LIGHTNING) == 0x20, "Engine3: Unlimited Energy does not touch Engine1 sword array");
    CHECK(gets16(HERC_ENERGY) == 0x80 && get8(hero + 0xECu) == 0,
          "Engine3: Helmet/Unlimited Energy alone write no invulnerability/HP");
    CHECK(native_e3_hit(hero, 0x20) == 0x60 && get8(hero + 0xECu) == 0x40,
          "Engine3: native damage/cooldown with Health OFF even if UE ON");
    tick(2);
    CHECK(get8(hero + 0xECu) == 0x40 && get16(HERC_ENERGY) == 0x60,
          "Engine3: backend preserves cooldown/HP");
    put8(hero + 0xECu, 0);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1); tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x80, "Engine3: Infinite Health refills HP");
    CHECK(native_e3_hit(hero, 0x20) == 0x80, "Engine3: Infinite Health clamps HP");
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 0); herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 0);
    put8(hero + 0xECu, 0); tick(1);
    CHECK(native_e3_hit(hero, 0x20) == 0x60, "Engine3: both off restores native damage");

    /* OV9 special hit handler on ENGINE1. */
    reset_guest(); reset_api();
    put8(ACTIVE_SLOT, 0); put16(HERC_ENERGY, 0x80); put16(PWR_LIGHTNING, 0x20);
    herc_cheats_set(HERC_CHEAT_HELMET, 1);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    tick(1);
    put8(ACTIVE_SLOT, 4); native_e1_helmet_frame(hero); tick(1);
    CHECK(native_ov9_hit(0x20) == 0 && get16(HERC_ENERGY) == 0x80,
          "OV9: selected helmet blocks attack; UE doesn't interfere");
    CHECK(get16(HERC_CHEATS) == 0, "OV9 guard does not persist cheat flags");
    put8(ACTIVE_SLOT, 1); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(native_ov9_hit(0x20) == 1 && get16(HERC_ENERGY) == 0x60,
          "OV9: UE ON + slot1, Health OFF -> native HP damage applies");
    put8(ACTIVE_SLOT, 0); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(native_ov9_hit(0x20) == 1 && get16(HERC_ENERGY) == 0x40,
          "OV9: UE ON + normal, Health OFF -> native HP damage applies");
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1); tick(1);
    CHECK(get16(HERC_ENERGY) == 0x80, "OV9: Infinite Health refills HP");
    put8(ACTIVE_SLOT, 1); native_e1_nonhelmet_frame(hero); tick(1);
    CHECK(native_ov9_hit(0x20) == 1 && get16(HERC_ENERGY) == 0x80,
          "OV9: Infinite Health clamps HP after non-helmet attack");
    herc_cheats_set(HERC_CHEAT_HELMET, 0); put8(ACTIVE_SLOT, 4);
    native_e1_helmet_frame(hero); tick(1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 0); tick(1);
    CHECK(native_ov9_hit(0x20) == 1 && get16(HERC_ENERGY) == 0x60,
          "OV9: all off/slot4 -> native damage applies");
}

/* ---- savestate / transitions / duplicate callbacks ------------------------ */

static void test_savestate_and_transitions(void) {
    reset_guest(); reset_api();
    put8(ACTIVE_SLOT, 3); put16(PWR_SONIC, 0x20); put16(PWR_LIGHTNING, 0x10);
    put16(HERC_ENERGY, 0x40);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x80 && get16(PWR_SONIC) == 0xFF &&
          get16(PWR_LIGHTNING) == 0xFF && get8(ACTIVE_SLOT) == 3,
          "toggles apply on first live VBlank, selection unchanged");

    put16(PWR_LIGHTNING, 0x01); put16(PWR_FIREBALL, 0x02); put16(HERC_ENERGY, 0x7FFF);
    put8(ACTIVE_SLOT, 2);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 0);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 0);
    uint8_t before[RAM_SIZE]; memcpy(before, g_ram, sizeof before);
    g_savestate();
    CHECK(memcmp(before, g_ram, sizeof before) == 0, "savestate callback performs no guest writes");
    tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x80 && get16(PWR_LIGHTNING) == 0x01 &&
          get16(PWR_FIREBALL) == 0x02 && get8(ACTIVE_SLOT) == 2,
          "restore cleanup clamps bad HP only; charges/slot untouched while OFF");

    put16(HERC_ENERGY, 0x40); put16(PWR_SONIC, 0x05); put16(PWR_LIGHTNING, 0);
    herc_cheats_set(HERC_CHEAT_UNLIMITED_ENERGY, 1);
    herc_cheats_set(HERC_CHEAT_INFINITE_HEALTH, 1);
    g_savestate(); tick(1);
    CHECK(gets16(HERC_ENERGY) == 0x80 && get16(PWR_SONIC) == 0xFF &&
          get16(PWR_FIREBALL) == 0xFF && get16(PWR_LIGHTNING) == 0 && get8(ACTIVE_SLOT) == 2,
          "restore with toggles on refreshes acquired swords/HP only; slot untouched");

    put8(HERC_LEVEL, 4); put8(ACTIVE_SLOT, 0);
    put16(PWR_LIGHTNING, 0); put16(PWR_FIREBALL, 0); put16(PWR_SONIC, 0);
    tick(1);
    CHECK(get8(ACTIVE_SLOT) == 0 && get16(PWR_LIGHTNING) == 0 &&
          get16(PWR_FIREBALL) == 0 && get16(PWR_SONIC) == 0,
          "level transition: unowned swords stay zero, no forced slot");
}

static void test_duplicate_vblank_callbacks(void) {
    Reg* own = reg_for("hercules.cheats");
    Reg* fb = reg_for("hercules.ntsc-speed");
    reset_guest(); reset_api();
    herc_cheats_grant(HERC_CHEAT_LETTERS);
    for (int i = 0; i < 3; ++i) { own->vblank(); fb->vblank(); }
    CHECK(get16(HERC_LETTERS) == 0, "one-shot waits through duplicate callbacks");
    own->vblank(); fb->vblank();
    CHECK(get16(HERC_LETTERS) == 0x00FF, "one-shot applied by 4th physical VBlank");
}

int main(void) {
    test_registration();
    test_api_validation_and_defaults();
    test_legacy_energy_alias();
    test_title_and_demo_boundaries();
    test_continuous_and_grants();
    test_grant_cancel_and_zero_totals();
    test_coin_latch_and_next_level();
    test_helmet_manual_selection_and_disable();
    test_unlimited_energy_all_swords();
    test_infinite_health_only_and_combos();
    test_native_helmet_damage_no_health_cheat();
    test_overlap_and_split_native_behaviour();
    test_native_engine3_and_ov9_paths();
    test_savestate_and_transitions();
    test_duplicate_vblank_callbacks();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("hercules_cheats host checks: all passed");
    return 0;
}
