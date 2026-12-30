#include <libchdr/chd.h>
#include <stddef.h>

chd_error chd_open(const char *filename, int mode, chd_file *parent, chd_file **chd)
{
    (void)filename; (void)mode; (void)parent; if (chd) *chd = NULL; return CHDERR_UNSUPPORTED;
}
void chd_close(chd_file *chd) { (void)chd; }
chd_error chd_read(chd_file *chd, uint32_t hunknum, void *buffer) { (void)chd; (void)hunknum; (void)buffer; return CHDERR_UNSUPPORTED; }
const chd_header *chd_get_header(chd_file *chd) { (void)chd; return NULL; }
chd_error chd_get_metadata(chd_file *chd, uint32_t tag, uint32_t index, void *output, uint32_t output_len,
                            uint32_t *result_len, uint32_t *result_tag, uint8_t *result_flags)
{
    (void)chd; (void)tag; (void)index; (void)output; (void)output_len; (void)result_len; (void)result_tag; (void)result_flags;
    return CHDERR_METADATA_NOT_FOUND;
}
