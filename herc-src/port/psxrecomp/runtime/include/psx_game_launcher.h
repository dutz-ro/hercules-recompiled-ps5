#ifndef PSX_GAME_LAUNCHER_H
#define PSX_GAME_LAUNCHER_H
/* A game's own launcher, compiled into the game executable.
 *
 * A title registers one function (usually from a static constructor). When it
 * is set, main() calls it right after parsing the command line, before any
 * disc, BIOS or window setup, unless the run asked for no launcher
 * (--no-launcher, PSX_NO_LAUNCHER, --headless*). Its return value becomes the
 * process exit code. The usual pattern: show a menu, write settings, then run
 * this same executable again with --no-launcher for the actual game. */
#ifdef __cplusplus
extern "C" {
#endif
typedef int (*PsxGameLauncherFn)(int argc, char** argv);
/* Where a process cannot start another (Android), the launcher instead closes
 * its window, sets PSX_LAUNCH_DISC (and any PSX_* environment the game reads)
 * and returns this: main() then boots the game in the same process, as if
 * started with --no-launcher --disc $PSX_LAUNCH_DISC. */
#define PSX_GAME_LAUNCHER_RUN_HERE 0x5245   /* 'RE' */
void psx_game_launcher_register(PsxGameLauncherFn fn);
#ifdef __cplusplus
}
#endif
#endif
