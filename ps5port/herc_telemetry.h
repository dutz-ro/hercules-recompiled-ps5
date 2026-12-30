#pragma once
/* Direct file telemetry for the PS5 title: independent of stdout/stderr,
 * appended to a file under the writable PSX_DATA_DIR. */
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Explicitly open/truncate the telemetry file and write a header line.
 * Returns 1 only when open, header write and close all succeeded. */
int herc_tel_init(const char *path);

/* Append one compact line `t_ms=<n> tag=<tag> <formatted payload>\n`.
 * Opens/writes/closes the file on every call and checks every return value;
 * returns 1 only when all bytes were written and the file closed cleanly. */
int herc_tel_event(const char *tag, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

int herc_tel_failures(void);
const char *herc_tel_path(void);
uint64_t herc_tel_now_ms(void);

/* Writable title data root (PSX_DATA_DIR, falling back to /app0 for folder
 * installs) and a checked path join for captures/user files. */
const char *herc_data_dir(void);
int herc_data_path(const char *filename, char *out, size_t capacity);

#ifdef __cplusplus
}
#endif
