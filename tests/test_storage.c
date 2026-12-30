#include "../ps5port/herc_ps5_storage.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int exists(const char* p) { struct stat st; return stat(p, &st) == 0; }
static int is_dir(const char* p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const char* mode = argv[1];
    HercPs5Storage s;
    int ok = herc_ps5_prepare_storage(argv[2], argv[3], &s);
    if (strcmp(mode, "check") == 0) {
        char p[1600];
        int dirs_ok = 1;
        const char* subs[] = {"cache", "cache/mesa", "saves", "mods"};
        for (int i = 0; i < 4; ++i) {
            snprintf(p, sizeof p, "%s/%s", s.data_dir, subs[i]);
            if (!is_dir(p)) dirs_ok = 0;
        }
        printf("prepared=%d app_writable=%d data_writable=%d data_dir=%s log=%s log_exists=%d seeded=%d dirs_ok=%d\n",
               ok, s.app_writable, s.data_writable, s.data_dir, s.log_path, exists(s.log_path), s.seeded_files, dirs_ok);
        printf("env_PSX_DATA_DIR=%s\nenv_TMPDIR=%s\nenv_XDG_CACHE_HOME=%s\nenv_MESA_SHADER_CACHE_DIR=%s\nenv_PSX_KEYBINDS_INI=%s\n",
               getenv("PSX_DATA_DIR") ? getenv("PSX_DATA_DIR") : "",
               getenv("TMPDIR") ? getenv("TMPDIR") : "",
               getenv("XDG_CACHE_HOME") ? getenv("XDG_CACHE_HOME") : "",
               getenv("MESA_SHADER_CACHE_DIR") ? getenv("MESA_SHADER_CACHE_DIR") : "",
               getenv("PSX_KEYBINDS_INI") ? getenv("PSX_KEYBINDS_INI") : "");
        return 0;
    }
    if (strcmp(mode, "redirect") == 0) {
        int redirected = herc_ps5_redirect_stdio(&s);
        printf("STDOUT_MARK redirected=%d data=%s\n", redirected, s.data_dir);
        fprintf(stderr, "STDERR_MARK\n");
        fflush(NULL);
        return redirected ? 0 : 3;
    }
    if (strcmp(mode, "noredirect") == 0) {
        int redirected = herc_ps5_redirect_stdio(&s);
        printf("STILL_ALIVE redirected=%d data_writable=%d\n", redirected, s.data_writable);
        fprintf(stderr, "STILL_ALIVE_ERR\n");
        fflush(NULL);
        return redirected ? 3 : 0;
    }
    return 2;
}
