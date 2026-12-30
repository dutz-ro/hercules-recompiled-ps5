/* PS5 entry point for Hercules Recompiled: the runtime's main() is renamed
 * to herc_main (C++ mangled) at compile time; this file provides the real
 * main(), redirects stdout/stderr to a log file in the title folder (/app0,
 * i.e. /data/homebrew/PPSA99222) and turns exit() into the clean PS5 title
 * quit path. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <SDL3/SDL.h>
#include "herc_ps5_storage.h"
#include "herc_telemetry.h"

extern int herc_main_cpp(int argc, char **argv) __asm__("_Z9herc_mainiPPc");

extern int sceKernelUsleep(unsigned int us);
extern int sceKernelDebugOutText(int channel, const char *text);
extern int sceSystemServiceLoadExec(const char *path, const char **argv);

static HercPs5Storage g_storage;

static void raw_log(const char *s)
{
    (void)herc_ps5_storage_append_log(&g_storage, s);
    sceKernelDebugOutText(0, s);
}

static void ps5_quit_now(int status)
{
    char b[64];
    snprintf(b, sizeof b, "[herc-ps5] exit %d\n", status);
    raw_log(b);
    (void)herc_tel_event("exit", "status=%d", status);
    fflush(NULL);
    sceSystemServiceLoadExec("exit", NULL);
    for (;;) sceKernelUsleep(100000);
}

void __wrap_exit(int status) { ps5_quit_now(status); }
void __wrap__exit(int status) { ps5_quit_now(status); }
void __wrap_abort(void)
{
    raw_log("[herc-ps5] abort() called\n");
    (void)herc_tel_event("abort", "called=1");
    fflush(NULL);
    for (;;) sceKernelUsleep(100000);
}

int main(void)
{
    /* /app0 is read-only when launched from a mounted .ffpkg.  Resolve a
     * writable title data directory (/download0 fallback), redirect stdio by
     * descriptor without freopen(), and export PSX_DATA_DIR/TMPDIR before the
     * runtime opens logs, caches, saves or settings. */
    herc_ps5_prepare_storage(HERC_PS5_DEFAULT_APP_DIR, HERC_PS5_DEFAULT_DATA_DIR, &g_storage);
    char tel_path[1200];
    snprintf(tel_path, sizeof tel_path, "%s/herc_telemetry.log", g_storage.data_dir);
    int tel_ok = herc_tel_init(tel_path);
    {
        char b[2600];
        snprintf(b, sizeof b, "[herc-ps5] boot app=%s data=%s writable=%d seeded=%d log=%s\n",
                 g_storage.app_dir, g_storage.data_dir, g_storage.data_writable,
                 g_storage.seeded_files, g_storage.log_path);
        raw_log(b);
        (void)herc_tel_event("boot", "app=%s data=%s writable=%d seeded=%d tel_ok=%d tel=%s log=%s",
                             g_storage.app_dir, g_storage.data_dir, g_storage.data_writable,
                             g_storage.seeded_files, tel_ok, tel_path, g_storage.log_path);
    }
    if (chdir(g_storage.app_dir) != 0) { }
    errno = 0;
    int redir_ok = herc_ps5_redirect_stdio(&g_storage);
    int redir_errno = redir_ok ? 0 : errno;
    (void)herc_tel_event("stdio", "dup2_ok=%d errno=%d", redir_ok, redir_errno);
    if (redir_ok) {
        setvbuf(stdout, NULL, _IONBF, 0);
        /* stderr -> same FILE as stdout (the SDK exposes stderr as a FILE* variable) */
        extern FILE *__stderrp;
        extern FILE *__stdoutp;
        if (__stdoutp) {
            __stderrp = __stdoutp;
            setvbuf(__stderrp, NULL, _IONBF, 0);
        }
    }
    printf("[herc-ps5] main() entered (native PS5 title) app=%s data=%s writable=%d seeded=%d\n",
           g_storage.app_dir, g_storage.data_dir, g_storage.data_writable, g_storage.seeded_files);
    (void)herc_tel_event("phase", "name=entry app=%s data=%s writable=%d seeded=%d stdio_ok=%d",
                         g_storage.app_dir, g_storage.data_dir, g_storage.data_writable,
                         g_storage.seeded_files, redir_ok);
    fprintf(stderr, "[herc-ps5] log=%s\n", g_storage.log_path);
    fflush(NULL);
    FILE *tf = fopen("/app0/test_egl", "r"); int test_mode = tf != NULL; if (tf) fclose(tf);
    if (test_mode) {
        printf("[herc-ps5] TEST_EGL minimal path\n"); fflush(NULL);
        SDL_Init(SDL_INIT_VIDEO);
        SDL_Window *w = SDL_CreateWindow("test", 1920, 1080, SDL_WINDOW_OPENGL);
        printf("[herc-ps5] TEST_EGL window=%p err=%s\n", (void*)w, SDL_GetError()); fflush(NULL);
        SDL_GLContext c = SDL_GL_CreateContext(w);
        printf("[herc-ps5] TEST_EGL ctx=%p err=%s\n", (void*)c, SDL_GetError()); fflush(NULL);
        if (c) {
            printf("[herc-ps5] TEST_EGL context created ok\n"); fflush(NULL);
            SDL_GL_SwapWindow(w);
            printf("[herc-ps5] TEST_EGL swap ok\n"); fflush(NULL);
        }
        for (;;) sceKernelUsleep(100000);
    }

    /* FPS readout / OSD is opt-in.  The runtime defaults PSX_FPS_TELEMETRY
     * off (main.cpp fps_telemetry_enabled) and the existing DisplayPerf key
     * (F) toggles it live; do not force it on here, so the release default has
     * no permanent FPS panel.  A caller-supplied PSX_FPS_TELEMETRY=1 is left
     * untouched and still enables the diagnostic readout. */
    /* Clean black side bars on PS5: the bg fill's negative-x viewport draws
     * only the right margin and flashes a stale background strip. */
    setenv("PSX_PILLARBOX_FILL", "off", 1);
    setenv("PSX_GL_PERF", "1", 0);
    setenv("PSX_RUNTIME_PERF_DIAG", "0", 0);
    /* TMPDIR/TMP/TEMP/TEMPDIR/XDG_CACHE_HOME and PSX_DATA_DIR were set by
     * herc_ps5_prepare_storage to the writable data directory. */
    /* argv[0] anchors exe_dir_from_argv() to the read-only title folder. */
    static char arg0[600];
    snprintf(arg0, sizeof arg0, "%s/eboot.bin", g_storage.app_dir);
    static char arg1[] = "--no-launcher";
    static char *argv[] = { arg0, arg1, NULL };
    (void)herc_tel_event("phase", "name=runtime_enter argc=2 argv0=%s", arg0);
    int rc = herc_main_cpp(2, argv);
    (void)herc_tel_event("phase", "name=runtime_return rc=%d", rc);
    char b[128];
    snprintf(b, sizeof b, "[herc-ps5] herc_main returned %d\n", rc);
    raw_log(b);
    printf("[herc-ps5] herc_main returned %d\n", rc);
    ps5_quit_now(rc);
    return rc;
}
