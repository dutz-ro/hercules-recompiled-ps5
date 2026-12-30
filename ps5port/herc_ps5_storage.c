#include "herc_ps5_storage.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void copy_str(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
    size_t n = strlen(dst);
    while (n > 1 && dst[n - 1] == '/') dst[--n] = '\0';
}

static int mkdir_one(const char* path) {
    if (!path || !path[0]) return -1;
    if (mkdir(path, 0755) == 0) return 0;
    return errno == EEXIST ? 0 : -1;
}

static int mkdir_p(const char* path) {
    if (!path || !path[0]) return -1;
    char tmp[1024];
    if (snprintf(tmp, sizeof tmp, "%s", path) >= (int)sizeof tmp) return -1;
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (size_t i = 1; i < len; ++i) {
        if (tmp[i] != '/') continue;
        tmp[i] = '\0';
        if (mkdir_one(tmp) != 0) return -1;
        tmp[i] = '/';
    }
    return mkdir_one(tmp);
}

int herc_ps5_path_writable(const char* dir) {
    if (!dir || !dir[0]) return 0;
    char path[1200];
    static unsigned probe_counter;
    if (snprintf(path, sizeof path, "%s/.herc_write_probe_%ld_%u",
                 dir, (long)getpid(), ++probe_counter) >= (int)sizeof path)
        return 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return 0;
    close(fd);
    unlink(path);
    return 1;
}

static int copy_file_if_missing(const char* src, const char* dst) {
    if (!src || !dst || !src[0] || !dst[0]) return 0;
    if (access(dst, F_OK) == 0) return 0;
    int in = open(src, O_RDONLY);
    if (in < 0) return 0;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (out < 0) {
        close(in);
        return 0;
    }
    char buf[65536];
    int ok = 1;
    for (;;) {
        ssize_t n = read(in, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        if (n == 0) break;
        ssize_t at = 0;
        while (at < n) {
            ssize_t w = write(out, buf + at, (size_t)(n - at));
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = 0;
                break;
            }
            at += w;
        }
        if (!ok) break;
    }
    if (close(out) != 0) ok = 0;
    close(in);
    if (!ok) unlink(dst);
    return ok;
}


int herc_ps5_prepare_storage(const char* app_dir, const char* fallback_dir,
                             HercPs5Storage* out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    out->log_fd = -1;
    copy_str(out->app_dir, sizeof out->app_dir,
             app_dir && app_dir[0] ? app_dir : HERC_PS5_DEFAULT_APP_DIR);
    char fallback[768];
    copy_str(fallback, sizeof fallback,
             fallback_dir && fallback_dir[0] ? fallback_dir : HERC_PS5_DEFAULT_DATA_DIR);

    out->app_writable = herc_ps5_path_writable(out->app_dir);
    if (out->app_writable) {
        copy_str(out->data_dir, sizeof out->data_dir, out->app_dir);
        out->data_writable = 1;
    } else {
        copy_str(out->data_dir, sizeof out->data_dir, fallback);
        if (!herc_ps5_path_writable(out->data_dir)) {
            mkdir_p(out->data_dir);
        }
        out->data_writable = herc_ps5_path_writable(out->data_dir);
    }

    char cache_dir[1024], mesa_dir[1024], saves_dir[1024], mods_dir[1024];
    snprintf(cache_dir, sizeof cache_dir, "%s/cache", out->data_dir);
    snprintf(mesa_dir, sizeof mesa_dir, "%s/cache/mesa", out->data_dir);
    snprintf(saves_dir, sizeof saves_dir, "%s/saves", out->data_dir);
    snprintf(mods_dir, sizeof mods_dir, "%s/mods", out->data_dir);
    if (out->data_writable) {
        mkdir_p(cache_dir);
        mkdir_p(mesa_dir);
        mkdir_p(saves_dir);
        mkdir_p(mods_dir);
    }

    if (out->data_writable && strcmp(out->data_dir, out->app_dir) != 0) {
        static const char* const seeds[] = {
            "settings.toml", "launcher.ini", "input.ini", "keybinds.ini",
            "mods/state.toml", "saves/card1.mcd", "saves/card2.mcd"
        };
        for (size_t i = 0; i < sizeof seeds / sizeof seeds[0]; ++i) {
            char src[1200], dst[1600];
            if (snprintf(src, sizeof src, "%s/%s", out->app_dir, seeds[i]) >= (int)sizeof src) continue;
            if (access(src, F_OK) != 0) continue;
            if (snprintf(dst, sizeof dst, "%s/%s", out->data_dir, seeds[i]) >= (int)sizeof dst) continue;
            char parent[1600];
            snprintf(parent, sizeof parent, "%s", dst);
            char* slash = strrchr(parent, '/');
            if (slash && slash != parent) { *slash = '\0'; mkdir_p(parent); }
            if (copy_file_if_missing(src, dst)) ++out->seeded_files;
        }
    }

    snprintf(out->log_path, sizeof out->log_path, "%s/psxrecomp.log", out->data_dir);
    if (out->data_writable) {
        out->log_fd = open(out->log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    }

    setenv("PSX_DATA_DIR", out->data_dir, 1);
    setenv("TMPDIR", cache_dir, 1);
    setenv("TMP", cache_dir, 1);
    setenv("TEMP", cache_dir, 1);
    setenv("TEMPDIR", cache_dir, 1);
    setenv("XDG_CACHE_HOME", cache_dir, 1);
    setenv("MESA_SHADER_CACHE_DIR", mesa_dir, 1);
    char keybinds[1024];
    snprintf(keybinds, sizeof keybinds, "%s/keybinds.ini", out->data_dir);
    setenv("PSX_KEYBINDS_INI", keybinds, 1);
    return out->data_writable;
}

int herc_ps5_redirect_stdio(HercPs5Storage* s) {
    if (!s || s->log_fd < 0) return 0;
    fflush(NULL);
    const int lf = s->log_fd;
    int ok = (dup2(lf, STDOUT_FILENO) >= 0 && dup2(lf, STDERR_FILENO) >= 0);
    if (lf > STDERR_FILENO) close(lf);
    s->log_fd = -1;
    return ok;
}

int herc_ps5_storage_append_log(const HercPs5Storage* s, const char* text) {
    if (!s || !s->log_path[0] || !text) return -1;
    int fd = open(s->log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(text), at = 0;
    while (at < len) {
        ssize_t w = write(fd, text + at, len - at);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        at += (size_t)w;
    }
    close(fd);
    return (int)len;
}
