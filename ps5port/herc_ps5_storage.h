#ifndef HERC_PS5_STORAGE_H
#define HERC_PS5_STORAGE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HERC_PS5_DEFAULT_APP_DIR
#define HERC_PS5_DEFAULT_APP_DIR "/app0"
#endif
#ifndef HERC_PS5_DEFAULT_DATA_DIR
#define HERC_PS5_DEFAULT_DATA_DIR "/download0"
#endif

typedef struct HercPs5Storage {
    char app_dir[512];
    char data_dir[768];
    char log_path[1024];
    int log_fd;
    int app_writable;
    int data_writable;
    int seeded_files;
} HercPs5Storage;

/* Resolve the title's writable storage without assuming /app0 is writable.
 * A folder install has a writable /app0 and keeps the exact v1/v2 layout.
 * A read-only mounted .ffpkg uses the title sandbox's writable /download0
 * (the same path SDL_GetPrefPath exposes), seeds small user-editable config
 * files from /app0, creates cache/saves/mods folders there, and exports
 * PSX_DATA_DIR / TMPDIR / XDG_CACHE_HOME / PSX_KEYBINDS_INI for the runtime. */
int herc_ps5_prepare_storage(const char* app_dir, const char* fallback_dir,
                             HercPs5Storage* out);

/* Redirect fd 1 and 2 to storage->log_fd with dup2. Never closes or reopens
 * stdout/stderr with freopen(), so a failed log-open cannot leave the C
 * stdio globals pointing at an invalid FILE. Returns 1 when redirected. */
int herc_ps5_redirect_stdio(HercPs5Storage* storage);

/* Append one diagnostic line to the selected log path (safe on read-only
 * /app0 and before/after stdio redirection). */
int herc_ps5_storage_append_log(const HercPs5Storage* storage, const char* text);

/* True when a small probe file can be created and removed in dir. */
int herc_ps5_path_writable(const char* dir);

#ifdef __cplusplus
}
#endif

#endif /* HERC_PS5_STORAGE_H */
