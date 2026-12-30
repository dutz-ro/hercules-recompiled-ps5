/* Hercules single-player cheats -- C API for the in-game menu.
 *
 * Backend: mods/src/hercules_cheats.c.  It owns all guest-RAM writes and
 * runs them from the emulator's VBlank callback; menu/UI code only changes
 * the host-side state through these functions (safe from another thread).
 *
 * Supported build: PAL SCES-00891 only.  On any other game ID the functions
 * report "unavailable" and do nothing, because the engine data addresses
 * used by the backend were verified for SCES-00891.
 *
 * Semantics:
 *   HERC_CHEAT_HELMET, HERC_CHEAT_UNLIMITED_ENERGY,
 *   HERC_CHEAT_INFINITE_HEALTH, HERC_CHEAT_LIVES
 *       Persistent toggles.  herc_cheats_set(cheat, 1/0) turns them on/off;
 *       all are off by default and independent.  They apply only in real
 *       non-demo gameplay and stop when switched off.
 *       Helmet keeps the helmet charge available in the normal shoulder-button
 *       power ring and unlimited while the player chooses it; it never forces
 *       or restores the active power slot.
 *       Unlimited Energy preserves the charge of every acquired sword
 *       (lightning, fireball, sonic) and nothing else: it does not grant
 *       unowned swords, never equips/changes the current weapon, does not
 *       touch the helmet charge, and does not affect HP.
 *       Infinite Health keeps HP at max_energy and nothing else; it never
 *       changes sword charges or the current weapon.
 *       Disabling any toggle simply stops maintaining its values and leaves
 *       manual selections and current charge/health intact.
 *   HERC_CHEAT_ENERGY (legacy identifier, kept valid)
 *       Backwards-compatible combined id: set(1/0) switches both Unlimited
 *       Energy and Infinite Health together; enabled() reports both active;
 *       grant() turns both on.  New menu code uses the two independent ids.
 *   HERC_CHEAT_LETTERS, HERC_CHEAT_COINS
 *       One-shot grants.  herc_cheats_grant(cheat) or
 *       herc_cheats_set(cheat, 1) queues one grant; it is consumed once the
 *       level is ready and does not repeat on later levels.  While queued,
 *       herc_cheats_enabled(cheat) returns 1; after it is applied it returns 0.
 *       herc_cheats_set(cheat, 0) cancels a queued grant.  A consumed Coins
 *       grant keeps that one level at 100% if its coin total later grows
 *       (new coins spawned), without affecting later levels.
 *
 * Return values: 1 on success/active, 0 for an invalid cheat or a build
 * where that cheat is unavailable.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HERC_CHEAT_HELMET = 0,
    /* Legacy combined id from before the Unlimited Energy / Infinite Health
     * split; numeric value preserved for existing callers/settings. */
    HERC_CHEAT_ENERGY = 1,
    HERC_CHEAT_LIVES = 2,
    HERC_CHEAT_LETTERS = 3,
    HERC_CHEAT_COINS = 4,
    HERC_CHEAT_UNLIMITED_ENERGY = 5,
    HERC_CHEAT_INFINITE_HEALTH = 6,
    HERC_CHEAT_COUNT = 7
};

/* 1 if this build/version supports the cheat, else 0. */
int herc_cheats_available(int cheat);

/* Toggle state for toggles; pending grant for LETTERS/COINS. */
int herc_cheats_enabled(int cheat);

/* Set a toggle, or queue/cancel a one-shot grant for LETTERS/COINS. */
int herc_cheats_set(int cheat, int enabled);

/* Queue a one-shot grant (for toggles this is equivalent to set(cheat, 1)). */
int herc_cheats_grant(int cheat);

#ifdef __cplusplus
}
#endif
