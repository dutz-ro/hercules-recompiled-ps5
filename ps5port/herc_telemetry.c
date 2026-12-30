#include "herc_telemetry.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static char g_path[1024];
static int g_enabled;
static int g_failures;
static uint64_t g_boot_ns;

static uint64_t tel_clock_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    }
    return (uint64_t)time(NULL) * 1000000000ull;
}

uint64_t herc_tel_now_ms(void)
{
    const uint64_t now = tel_clock_ns();
    if (!g_boot_ns) g_boot_ns = now;
    return now >= g_boot_ns ? (now - g_boot_ns) / 1000000ull : 0;
}

static int write_all(int fd, const char *p, size_t n)
{
    size_t at = 0;
    while (at < n) {
        ssize_t w = write(fd, p + at, n - at);
        if (w < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (w == 0) return 0;
        at += (size_t)w;
    }
    return 1;
}

int herc_tel_init(const char *path)
{
    g_enabled = 0;
    g_path[0] = '\0';
    if (!path || !path[0]) { ++g_failures; return 0; }
    if (snprintf(g_path, sizeof g_path, "%s", path) >= (int)sizeof g_path) {
        g_path[0] = '\0';
        ++g_failures;
        return 0;
    }
    g_boot_ns = tel_clock_ns();
    int fd = open(g_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { ++g_failures; return 0; }
    static const char hdr[] = "# herc-telemetry v1\n";
    int ok = write_all(fd, hdr, sizeof(hdr) - 1);
    if (close(fd) != 0) ok = 0;
    if (!ok) { ++g_failures; return 0; }
    g_enabled = 1;
    return 1;
}

int herc_tel_event(const char *tag, const char *fmt, ...)
{
    if (!g_enabled || !g_path[0] || !tag) return 0;
    char body[3072];
    body[0] = '\0';
    if (fmt && fmt[0]) {
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(body, sizeof body, fmt, ap);
        va_end(ap);
        if (n < 0) body[0] = '\0';
        else if ((size_t)n >= sizeof body) body[sizeof body - 1] = '\0';
    }
    char line[3328];
    int n = snprintf(line, sizeof line, "t_ms=%llu tag=%s %s\n",
                     (unsigned long long)herc_tel_now_ms(), tag, body);
    if (n <= 0) { ++g_failures; return 0; }
    size_t len = (size_t)n;
    if (len >= sizeof line) len = sizeof line - 1;
    int fd = open(g_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) { ++g_failures; return 0; }
    int ok = write_all(fd, line, len);
    if (close(fd) != 0) ok = 0;
    if (!ok) { ++g_failures; return 0; }
    return 1;
}

int herc_tel_failures(void) { return g_failures; }
const char *herc_tel_path(void) { return g_path; }


const char *herc_data_dir(void)
{
    const char *d = getenv("PSX_DATA_DIR");
    return (d && d[0]) ? d : "/app0";
}

int herc_data_path(const char *filename, char *out, size_t capacity)
{
    if (!out || !capacity) return 0;
    out[0] = '\0';
    if (!filename || !filename[0]) return 0;
    const char *dir = herc_data_dir();
    size_t dl = strlen(dir);
    while (dl > 1 && dir[dl - 1] == '/') --dl;
    int n = snprintf(out, capacity, "%.*s/%s", (int)dl, dir, filename);
    return n > 0 && (size_t)n < capacity;
}
