#ifndef PSXRECOMP_HERC_TEXTURE_ARCHIVE_H
#define PSXRECOMP_HERC_TEXTURE_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compact, immutable, read-only Hercules v3 texture archive ("H3P").
 *
 * On-disk layout (all little-endian, payloads are the original raw bytes):
 *   0..127   header (magic "HERC3PK\0", version 1, offsets/sizes, CRCs)
 *   128..    NUL-terminated path table, full relative paths sorted bytewise
 *            (for example "config.yaml", "replacements/hud/texpage-...png",
 *            "variants/hero-redraw/SD1/S1_1/texupload-...png")
 *            followed by a 32-byte entry table in the same sorted order:
 *            u32 path_offset, u32 crc32, u64 data_offset, u64 data_size,
 *            u16 path_len, u16 flags, u32 reserved
 *   aligned  raw payload bytes (payload_offset is 4096-byte aligned)
 *
 * The index is validated once when opened and never mutated. Payload reads
 * use positional I/O (pread) and are safe to run concurrently on one handle.
 * Every read verifies the entry's CRC32 before returning data. No payload is
 * read or extracted at open time. */
typedef struct HercPackArchive HercPackArchive;

typedef struct HercPackEntryInfo {
    const char* path;      /* NUL-terminated, valid until archive close */
    uint64_t data_offset;  /* absolute file offset of raw payload */
    uint64_t size;         /* payload byte count */
    uint32_t crc32;        /* standard CRC-32 of raw payload */
    uint32_t flags;        /* reserved, must be 0 in v1 */
    uint64_t index;        /* 0-based sorted entry index */
} HercPackEntryInfo;

typedef int (*HercPackEnumCallback)(const HercPackEntryInfo* info, void* user);

/* Opens and fully validates the header and immutable index (not payloads).
 * Returns 1 on success. On failure returns 0, sets error, and *out is NULL. */
int herc_pack_archive_open(const char* path, HercPackArchive** out,
                           char* error, size_t error_capacity);
void herc_pack_archive_close(HercPackArchive* archive);

/* Finds the canonical archive inside a pack directory. Checks
 * <dir>/<basename>.h3p, then <dir>/pack.h3p, then the lexicographically first
 * *.h3p regular file in <dir>. Returns 1 and writes the path if found. */
int herc_pack_archive_locate_in_dir(const char* pack_directory, char* out_path,
                                    size_t out_capacity);

uint64_t herc_pack_archive_entry_count(const HercPackArchive* archive);
int herc_pack_archive_entry_get(const HercPackArchive* archive, uint64_t index,
                                HercPackEntryInfo* out_info);
/* Exact full-path lookup. Returns 1 when found. */
int herc_pack_archive_find(const HercPackArchive* archive, const char* path,
                           HercPackEntryInfo* out_info);
/* True when at least one entry equals prefix or lies below prefix/ (a
 * trailing slash on prefix is accepted). */
int herc_pack_archive_has_prefix(const HercPackArchive* archive,
                                 const char* prefix);
/* Enumerates all entries matching prefix in sorted path order. Stops and
 * returns -1 if callback returns nonzero; otherwise returns match count. */
int64_t herc_pack_archive_enumerate_prefix(const HercPackArchive* archive,
                                           const char* prefix,
                                           HercPackEnumCallback callback,
                                           void* user);

/* Reads the exact bounded payload for entry index, verifies its CRC32, and
 * returns a malloc'd buffer in *out_data (free with herc_pack_archive_free).
 * Fails if size exceeds max_size or any read/short read/CRC check fails. */
int herc_pack_archive_read_entry(const HercPackArchive* archive, uint64_t index,
                                 uint64_t max_size, uint8_t** out_data,
                                 size_t* out_size, char* error,
                                 size_t error_capacity);
int herc_pack_archive_read_file(const HercPackArchive* archive, const char* path,
                                uint64_t max_size, uint8_t** out_data,
                                size_t* out_size, char* error,
                                size_t error_capacity);
void herc_pack_archive_free(void* data);

/* Positional bounded read of raw archive bytes at an arbitrary offset. */
int herc_pack_archive_read_at(const HercPackArchive* archive, uint64_t offset,
                              void* destination, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* PSXRECOMP_HERC_TEXTURE_ARCHIVE_H */
