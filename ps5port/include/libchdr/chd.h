/* CHD support stub for the PS5 build: Hercules Recompiled runs from CUE/BIN. */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct chd_file chd_file;
typedef struct chd_header {
    uint32_t hunkbytes;
} chd_header;

typedef enum chd_error {
    CHDERR_NONE = 0,
    CHDERR_METADATA_NOT_FOUND = 1,
    CHDERR_UNSUPPORTED = 2
} chd_error;

#define CHD_OPEN_READ 1
#define CD_MAX_TRACKS 99

chd_error chd_open(const char *filename, int mode, chd_file *parent, chd_file **chd);
void chd_close(chd_file *chd);
chd_error chd_read(chd_file *chd, uint32_t hunknum, void *buffer);
const chd_header *chd_get_header(chd_file *chd);
chd_error chd_get_metadata(chd_file *chd, uint32_t tag, uint32_t index, void *output, uint32_t output_len,
                            uint32_t *result_len, uint32_t *result_tag, uint8_t *result_flags);

#ifdef __cplusplus
}
#endif
