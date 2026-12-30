#include "herc_texture_archive.h"
#include <cstdio>
#include <cstring>
int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) return 2;
    const bool expect_open = argc == 3 && std::strcmp(argv[2], "--expect-open") == 0;
    const bool read_fail = argc == 3 && std::strcmp(argv[2], "--read-fail") == 0;
    HercPackArchive* archive = nullptr;
    char error[512]{};
    const int ok = herc_pack_archive_open(argv[1], &archive, error, sizeof error);
    if (read_fail) {
        if (!ok) { std::printf("open failed unexpectedly: %s\n", error); return 1; }
        uint8_t* data = nullptr; size_t size = 0; char rerr[512]{};
        const int read_ok = herc_pack_archive_read_entry(archive, 0, 64u * 1024u * 1024u,
                                                         &data, &size, rerr, sizeof rerr);
        if (data) herc_pack_archive_free(data);
        herc_pack_archive_close(archive);
        if (read_ok) { std::fprintf(stderr, "READ_TEST_UNEXPECTEDLY_SUCCEEDED\n"); return 1; }
        std::printf("read rejected: %s\n", rerr);
        return 0;
    }
    if (expect_open) {
        if (!ok) { std::fprintf(stderr, "OPEN_TEST_UNEXPECTEDLY_FAILED: %s\n", error); return 1; }
        herc_pack_archive_close(archive);
        std::puts("open accepted valid archive");
        return 0;
    }
    if (ok) {
        herc_pack_archive_close(archive);
        std::fprintf(stderr, "REJECT_TEST_UNEXPECTEDLY_OPENED\n");
        return 1;
    }
    std::printf("rejected: %s\n", error);
    return 0;
}
