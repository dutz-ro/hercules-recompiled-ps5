/* libc functions the PS5 payload SDK's libc does not export but libc++ 18
 * (BSD locale defaults) and psxrecomp reference. Minimal C-locale behaviour.
 * Uses the SDK's own FreeBSD headers (xlocale, runetype, nl_types) so the
 * signatures match the declarations exactly. */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>
#include <nl_types.h>
#include <runetype.h>
#include <xlocale.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------------- ctype / rune locale ---------------- */
static _RuneLocale g_rune_locale;
static int g_rune_ready;

#define CT_A 0x00000100ul
#define CT_C 0x00000200ul
#define CT_D 0x00000400ul
#define CT_G 0x00000800ul
#define CT_L 0x00001000ul
#define CT_P 0x00002000ul
#define CT_S 0x00004000ul
#define CT_U 0x00008000ul
#define CT_X 0x00010000ul
#define CT_B 0x00020000ul
#define CT_R 0x00040000ul

static void rune_init(void)
{
    if (g_rune_ready) return;
    g_rune_ready = 1;
    memset(&g_rune_locale, 0, sizeof g_rune_locale);
    memcpy(g_rune_locale.__magic, _RUNE_MAGIC_1, sizeof g_rune_locale.__magic);
    for (int c = 0; c < _CACHED_RUNES; c++) {
        unsigned long m = 0;
        int ch = c;
        if (ch < 32 || ch == 127) m |= CT_C;
        if (ch == ' ' || ch == '\t') m |= CT_S | CT_B;
        if (ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' || ch == '\r') m |= CT_S;
        if (ch >= '0' && ch <= '9') m |= CT_D | CT_X | CT_G | CT_R;
        if (ch >= 'a' && ch <= 'f') m |= CT_X;
        if (ch >= 'A' && ch <= 'F') m |= CT_X;
        if (ch >= 'a' && ch <= 'z') m |= CT_L | CT_A | CT_G | CT_R;
        if (ch >= 'A' && ch <= 'Z') m |= CT_U | CT_A | CT_G | CT_R;
        if (ch > 32 && ch < 127 && !(m & (CT_D | CT_A))) m |= CT_P | CT_G | CT_R;
        g_rune_locale.__runetype[c] = m;
        g_rune_locale.__maplower[c] = (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch;
        g_rune_locale.__mapupper[c] = (ch >= 'a' && ch <= 'z') ? ch - 32 : ch;
    }
}
_RuneLocale *__runes_for_locale(locale_t loc, int *mb_sb_limit)
{
    (void)loc;
    rune_init();
    if (mb_sb_limit) *mb_sb_limit = 128;
    return &g_rune_locale;
}

/* ---------------- locale helpers ---------------- */
int ___mb_cur_max_l(locale_t loc) { (void)loc; return 1; }
int ___mb_cur_max(void) { return 1; }
struct lconv *localeconv_l(locale_t loc)
{
    (void)loc;
    static struct lconv lc;
    static int init;
    if (!init) {
        init = 1;
        lc.decimal_point = ".";
        lc.thousands_sep = "";
        lc.grouping = "";
        lc.int_curr_symbol = "";
        lc.currency_symbol = "";
        lc.mon_decimal_point = "";
        lc.mon_thousands_sep = "";
        lc.mon_grouping = "";
        lc.positive_sign = "";
        lc.negative_sign = "";
        lc.int_frac_digits = 127;
        lc.frac_digits = 127;
        lc.p_cs_precedes = 127;
        lc.p_sep_by_space = 127;
        lc.n_cs_precedes = 127;
        lc.n_sep_by_space = 127;
        lc.p_sign_posn = 127;
        lc.n_sign_posn = 127;
        lc.int_p_cs_precedes = 127;
        lc.int_p_sep_by_space = 127;
        lc.int_n_cs_precedes = 127;
        lc.int_n_sep_by_space = 127;
        lc.int_p_sign_posn = 127;
        lc.int_n_sign_posn = 127;
    }
    return &lc;
}

int asprintf_l(char **strp, locale_t loc, const char *fmt, ...)
{
    (void)loc;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return n; }
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { va_end(ap2); return -1; }
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    if (strp) *strp = buf; else free(buf);
    return n;
}
int vasprintf_l(char **strp, locale_t loc, const char *fmt, va_list ap)
{
    (void)loc;
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    if (n < 0) { va_end(ap2); return n; }
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { va_end(ap2); return -1; }
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    if (strp) *strp = buf; else free(buf);
    return n;
}
int snprintf_l(char *s, size_t n, locale_t loc, const char *fmt, ...)
{
    (void)loc;
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(s, n, fmt, ap);
    va_end(ap);
    return r;
}
int sscanf_l(const char *s, locale_t loc, const char *fmt, ...)
{
    (void)loc;
    va_list ap; va_start(ap, fmt);
    int assigned = 0;
    const char *p = s;
    for (const char *f = fmt; *f; f++) {
        if (*f == '%' && f[1] != '%') {
            f++;
            int lng = 0, shrt = 0;
            while (*f == 'l' || *f == 'h') { if (*f == 'l') lng++; else shrt++; f++; }
            if (*f == 'd' || *f == 'i') {
                char *end; long v = strtol(p, &end, 10);
                if (end == p) break;
                if (lng) *va_arg(ap, long long *) = v;
                else if (shrt) *va_arg(ap, short *) = (short)v;
                else *va_arg(ap, int *) = (int)v;
                p = end; assigned++;
            } else if (*f == 'u') {
                char *end; unsigned long v = strtoul(p, &end, 10);
                if (end == p) break;
                if (lng) *va_arg(ap, unsigned long long *) = v;
                else if (shrt) *va_arg(ap, unsigned short *) = (unsigned short)v;
                else *va_arg(ap, unsigned *) = (unsigned)v;
                p = end; assigned++;
            } else if (*f == 'x' || *f == 'X' || *f == 'p') {
                char *end; unsigned long v = strtoul(p, &end, 16);
                if (end == p) break;
                if (*f == 'p') *va_arg(ap, void **) = (void *)(uintptr_t)v;
                else if (lng) *va_arg(ap, unsigned long long *) = v;
                else if (shrt) *va_arg(ap, unsigned short *) = (unsigned short)v;
                else *va_arg(ap, unsigned *) = (unsigned)v;
                p = end; assigned++;
            } else if (*f == 'f' || *f == 'g' || *f == 'e' || *f == 'G' || *f == 'E') {
                char *end; double v = strtod(p, &end);
                if (end == p) break;
                if (lng) *va_arg(ap, long double *) = (long double)v; else *va_arg(ap, double *) = v;
                p = end; assigned++;
            } else if (*f == 's') {
                char *out = va_arg(ap, char *);
                while (*p == ' ' || *p == '\t' || *p == '\n') p++;
                while (*p && *p != ' ' && *p != '\n' && *p != '\t') *out++ = *p++;
                *out = 0; assigned++;
            } else if (*f == 'c') {
                char *out = va_arg(ap, char *); if (!*p) break; *out = *p++; assigned++;
            } else {
                break;
            }
        } else if (*f == ' ' || *f == '\t' || *f == '\n') {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        } else {
            if (*p != *f) break;
            p++;
        }
    }
    va_end(ap);
    return assigned;
}

int atoi_l(const char *s, locale_t loc) { (void)loc; return atoi(s); }
long atol_l(const char *s, locale_t loc) { (void)loc; return atol(s); }
long long atoll_l(const char *s, locale_t loc) { (void)loc; return atoll(s); }
unsigned long long strtoull_l(const char *nptr, char **endptr, int base, locale_t loc) { (void)loc; return strtoull(nptr, endptr, base); }
long long strtoll_l(const char *nptr, char **endptr, int base, locale_t loc) { (void)loc; return strtoll(nptr, endptr, base); }
long strtol_l(const char *nptr, char **endptr, int base, locale_t loc) { (void)loc; return strtol(nptr, endptr, base); }
unsigned long strtoul_l(const char *nptr, char **endptr, int base, locale_t loc) { (void)loc; return strtoul(nptr, endptr, base); }
double strtod_l(const char *nptr, char **endptr, locale_t loc) { (void)loc; return strtod(nptr, endptr); }
float strtof_l(const char *nptr, char **endptr, locale_t loc) { (void)loc; return strtof(nptr, endptr); }
long double strtold_l(const char *nptr, char **endptr, locale_t loc) { (void)loc; return strtold(nptr, endptr); }

size_t strftime_l(char * __restrict s, size_t max, const char * __restrict format, const struct tm * __restrict tm, locale_t loc)
{
    (void)loc;
    return strftime(s, max, format, tm);
}
size_t wcsftime_l(wchar_t * __restrict s, size_t max, const wchar_t * __restrict format, const struct tm * __restrict tm, locale_t loc)
{
    (void)loc; (void)s; (void)max; (void)format; (void)tm;
    return 0;
}

/* ---------------- multibyte (UTF-8, C locale) ---------------- */
size_t mbrtowc_l(wchar_t * __restrict pwc, const char * __restrict s, size_t n, mbstate_t * __restrict ps, locale_t loc)
{
    (void)ps; (void)loc;
    if (!s) return 0;
    if (n == 0) return (size_t)-2;
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) { if (pwc) *pwc = c; return c ? 1 : 0; }
    int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (!len || n < (size_t)len) return (size_t)-1;
    unsigned int cp = c & (0x7Fu >> len);
    for (int i = 1; i < len; i++) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) return (size_t)-1;
        cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
    }
    if (pwc) *pwc = (wchar_t)cp;
    return (size_t)len;
}
int mbtowc_l(wchar_t * __restrict pwc, const char * __restrict s, size_t n, locale_t loc)
{
    size_t r = mbrtowc_l(pwc, s, n, NULL, loc);
    return (r == (size_t)-1 || r == (size_t)-2) ? -1 : (int)r;
}
size_t mbrlen_l(const char * __restrict s, size_t n, mbstate_t * __restrict ps, locale_t loc)
{
    return mbrtowc_l(NULL, s, n, ps, loc);
}
int mblen_l(const char *s, size_t n, locale_t loc) { wchar_t wc; return mbtowc_l(&wc, s, n, loc); }
int mbsinit_l(const mbstate_t *ps, locale_t loc) { (void)ps; (void)loc; return 1; }
size_t mbsrtowcs_l(wchar_t * __restrict dst, const char ** __restrict src, size_t len, mbstate_t * __restrict ps, locale_t loc)
{
    (void)ps;
    const char *s = *src;
    size_t count = 0;
    while (*s) {
        wchar_t wc;
        size_t r = mbrtowc_l(&wc, s, 4, NULL, loc);
        if (r == (size_t)-1 || r == (size_t)-2) return (size_t)-1;
        if (dst) { if (count >= len) { *src = s; return count; } dst[count] = wc; }
        count++; s += r;
    }
    if (dst) *src = NULL; else *src = s;
    return count;
}
size_t mbsnrtowcs_l(wchar_t * __restrict dst, const char ** __restrict src, size_t nms, size_t len, mbstate_t * __restrict ps, locale_t loc)
{
    (void)ps;
    const char *s = *src;
    const char *end = s + nms;
    size_t count = 0;
    while (s < end && *s) {
        wchar_t wc;
        size_t r = mbrtowc_l(&wc, s, (size_t)(end - s), NULL, loc);
        if (r == (size_t)-1 || r == (size_t)-2) return (size_t)-1;
        if (dst) { if (count >= len) { *src = s; return count; } dst[count] = wc; }
        count++; s += r;
    }
    if (dst) *src = NULL; else *src = s;
    return count;
}
size_t mbstowcs_l(wchar_t * __restrict dst, const char * __restrict src, size_t len, locale_t loc)
{
    const char *s = src;
    return mbsrtowcs_l(dst, &s, len, NULL, loc);
}
wint_t btowc_l(int c, locale_t loc) { (void)loc; return (c >= 0 && c < 128) ? (wint_t)c : WEOF; }
int wctob_l(wint_t c, locale_t loc) { (void)loc; return (c >= 0 && c < 128) ? (int)c : EOF; }
size_t wcrtomb_l(char * __restrict s, wchar_t wc, mbstate_t * __restrict ps, locale_t loc)
{
    (void)ps; (void)loc;
    if (wc < 0x80) { s[0] = (char)wc; return 1; }
    if (wc < 0x800) { s[0] = (char)(0xC0 | (wc >> 6)); s[1] = (char)(0x80 | (wc & 0x3F)); return 2; }
    if (wc < 0x10000) { s[0] = (char)(0xE0 | (wc >> 12)); s[1] = (char)(0x80 | ((wc >> 6) & 0x3F)); s[2] = (char)(0x80 | (wc & 0x3F)); return 3; }
    s[0] = (char)(0xF0 | (wc >> 18)); s[1] = (char)(0x80 | ((wc >> 12) & 0x3F)); s[2] = (char)(0x80 | ((wc >> 6) & 0x3F)); s[3] = (char)(0x80 | (wc & 0x3F));
    return 4;
}
size_t wcsnrtombs_l(char * __restrict dst, const wchar_t ** __restrict src, size_t nwc, size_t len, mbstate_t * __restrict ps, locale_t loc)
{
    const wchar_t *w = *src; size_t count = 0;
    while (nwc-- > 0 && *w) {
        char tmp[4]; size_t r = wcrtomb_l(tmp, *w, ps, loc);
        if (dst) { if (count + r > len) { *src = w; return count; } memcpy(dst + count, tmp, r); }
        count += r; w++;
    }
    if (dst) *src = NULL; else *src = w;
    return count;
}
size_t wcsrtombs_l(char * __restrict dst, const wchar_t ** __restrict src, size_t len, mbstate_t * __restrict ps, locale_t loc)
{
    return wcsnrtombs_l(dst, src, (size_t)-1, len, ps, loc);
}
size_t wcstombs_l(char * __restrict dst, const wchar_t * __restrict src, size_t len, locale_t loc)
{
    const wchar_t *w = src;
    return wcsrtombs_l(dst, &w, len, NULL, loc);
}
int wctomb_l(char *s, wchar_t wc, locale_t loc) { return (int)wcrtomb_l(s, wc, NULL, loc); }

/* ---------------- messages / time / misc ---------------- */
nl_catd catopen(const char *name, int flag) { (void)name; (void)flag; return (nl_catd)-1; }
char *catgets(nl_catd catd, int set_id, int msg_id, const char *s) { (void)catd; (void)set_id; (void)msg_id; return (char *)s; }
int catclose(nl_catd catd) { (void)catd; return -1; }

int timespec_get(struct timespec *ts, int base)
{
    if (base != TIME_UTC || !ts) return 0;
    if (clock_gettime(CLOCK_REALTIME, ts) != 0) return 0;
    return base;
}
struct tm *gmtime_r(const time_t * __restrict t, struct tm * __restrict out)
{
    if (!t || !out) return NULL;
    long long secs = (long long)*t;
    long long days = secs / 86400; long long rem = secs % 86400;
    if (rem < 0) { rem += 86400; days--; }
    out->tm_hour = (int)(rem / 3600); out->tm_min = (int)((rem % 3600) / 60); out->tm_sec = (int)(rem % 60);
    out->tm_wday = (int)((days + 4) % 7); if (out->tm_wday < 0) out->tm_wday += 7;
    long long z = days + 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned long long doe = (unsigned long long)(z - era * 146097);
    unsigned long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = (long long)yoe + era * 400;
    unsigned long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned long long mp = (5 * doy + 2) / 153;
    unsigned long long d = doy - (153 * mp + 2) / 5 + 1;
    unsigned long long m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);
    out->tm_year = (int)(y - 1900); out->tm_mon = (int)(m - 1); out->tm_mday = (int)d;
    out->tm_yday = 0; out->tm_isdst = 0;
    return out;
}
int execl(const char *path, const char *arg, ...) { (void)path; (void)arg; errno = ENOSYS; return -1; }
FILE *popen(const char *cmd, const char *mode) { (void)cmd; (void)mode; errno = ENOSYS; return NULL; }
int pclose(FILE *f) { (void)f; errno = ENOSYS; return -1; }
int nice(int inc) { (void)inc; return 0; }


/* ---------------- extra locale / ctype / misc shims ---------------- */
int strcoll_l(const char *a, const char *b, locale_t l) { (void)l; return strcmp(a, b); }
size_t strxfrm_l(char *d, const char *s, size_t n, locale_t l)
{
    (void)l; size_t len = strlen(s);
    if (n) { size_t c = len < n ? len : n - 1; memcpy(d, s, c); d[c] = 0; }
    return len;
}
int wcscoll_l(const wchar_t *a, const wchar_t *b, locale_t l) { (void)l; return wcscmp(a, b); }
size_t wcsxfrm_l(wchar_t *d, const wchar_t *s, size_t n, locale_t l)
{
    (void)l; size_t len = wcslen(s);
    if (n) { size_t c = len < n ? len : n - 1; wmemcpy(d, s, c); d[c] = 0; }
    return len;
}
locale_t newlocale(int mask, const char *loc, locale_t base) { (void)mask; (void)loc; (void)base; return (locale_t)(uintptr_t)1; }
int freelocale(locale_t l) { (void)l; return 0; }
locale_t uselocale(locale_t l) { (void)l; return (locale_t)(uintptr_t)1; }
locale_t duplocale(locale_t l) { return l; }
const char *querylocale(int mask, locale_t l) { (void)mask; (void)l; return "C"; }
unsigned long ___runetype_l(__ct_rune_t c, locale_t l)
{
    (void)l; rune_init();
    return (c >= 0 && c < _CACHED_RUNES) ? g_rune_locale.__runetype[c] : 0ul;
}
__ct_rune_t ___tolower_l(__ct_rune_t c, locale_t l)
{
    (void)l; rune_init();
    return (c >= 0 && c < _CACHED_RUNES) ? g_rune_locale.__maplower[c] : c;
}
__ct_rune_t ___toupper_l(__ct_rune_t c, locale_t l)
{
    (void)l; rune_init();
    return (c >= 0 && c < _CACHED_RUNES) ? g_rune_locale.__mapupper[c] : c;
}
int iswctype_l(wint_t wc, wctype_t t, locale_t l)
{
    (void)l; rune_init();
    if (wc >= 0 && wc < _CACHED_RUNES) return (g_rune_locale.__runetype[wc] & (unsigned long)t) != 0;
    return 0;
}
wctype_t wctype_l(const char *p, locale_t l)
{
    (void)l;
    if (!p) return 0;
    if (!strcmp(p, "alnum")) return CT_A | CT_D;
    if (!strcmp(p, "alpha")) return CT_A;
    if (!strcmp(p, "blank")) return CT_B;
    if (!strcmp(p, "cntrl")) return CT_C;
    if (!strcmp(p, "digit")) return CT_D;
    if (!strcmp(p, "graph")) return CT_G;
    if (!strcmp(p, "lower")) return CT_L;
    if (!strcmp(p, "print")) return CT_R;
    if (!strcmp(p, "punct")) return CT_P;
    if (!strcmp(p, "space")) return CT_S;
    if (!strcmp(p, "upper")) return CT_U;
    if (!strcmp(p, "xdigit")) return CT_X;
    return 0;
}
void __assert(const char *expr, const char *file, int line)
{
    fprintf(stderr, "assertion failed: %s (%s:%d)\n", expr ? expr : "?", file ? file : "?", line);
    fflush(NULL);
    abort();
}
struct tm *localtime_r(const time_t * __restrict t, struct tm * __restrict out) { return gmtime_r(t, out); }

int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)
{
    (void)dirfd; (void)path; (void)times; (void)flags; return 0;
}
int mkstemps(char *tmpl, int suffixlen)
{
    static unsigned counter;
    size_t len = strlen(tmpl);
    if (suffixlen < 0 || (size_t)suffixlen > len) return -1;
    char *x = tmpl + len - suffixlen;
    if (x - tmpl < 6 || strncmp(x - 6, "XXXXXX", 6) != 0) return -1;
    for (int tries = 0; tries < 1000; tries++) {
        unsigned v = (unsigned)time(NULL) * 2654435761u + ++counter * 40503u + (unsigned)(uintptr_t)&counter;
        static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
        for (int i = 0; i < 6; i++) { x[i - 6] = chars[v % 36]; v /= 36; }
        int fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) return fd;
    }
    return -1;
}
void openlog(const char *ident, int option, int facility) { (void)ident; (void)option; (void)facility; }
void closelog(void) { }
void syslog(int priority, const char *fmt, ...) { (void)priority; (void)fmt; }
int vsyslog(int priority, const char *fmt, va_list ap) { (void)priority; (void)fmt; (void)ap; return 0; }

/* libmesa.a (built with emulated TLS) has a weak TLS-init reference for
 * _mesa_glapi_tls_Context that no SDK stub exports; define it empty. */
void herc_mesa_tls_init_stub(void) __asm__("_ZTH23_mesa_glapi_tls_Context");
void herc_mesa_tls_init_stub(void) { }

int isatty(int fd) { (void)fd; errno = ENOTTY; return 0; }
int mkstemp(char *tmpl) { return mkstemps(tmpl, 0); }
