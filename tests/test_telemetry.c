#include "herc_telemetry.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    char path[1024];
    if (snprintf(path, sizeof path, "%s/herc_telemetry.log", argv[1]) >= (int)sizeof path) return 2;
    if (herc_tel_failures() != 0) return 3;
    if (!herc_tel_init(path)) return 4;
    if (strcmp(herc_tel_path(), path) != 0) return 5;
    if (!herc_tel_event("one", "a=%d b=%s", 42, "x")) return 6;
    setenv("PSX_DATA_DIR", argv[1], 1);
    char data_path[1024], expect_path[1024];
    if (!herc_data_path("herc_final_frame.ppm", data_path, sizeof data_path)) return 12;
    if (snprintf(expect_path, sizeof expect_path, "%s/herc_final_frame.ppm", argv[1]) >= (int)sizeof expect_path) return 12;
    if (strcmp(data_path, expect_path) != 0) return 13;
    if (herc_data_path("herc_final_frame.ppm", data_path, 8)) return 14;
    uint64_t t1 = herc_tel_now_ms();
    /* Telemetry must not depend on stdout/stderr being valid. */
    close(1);
    close(2);
    if (!herc_tel_event("after_close", "ok=1 now_ms=%llu", (unsigned long long)t1)) return 7;
    if (herc_tel_failures() != 0) return 8;
    /* A bad path must fail cleanly and be counted, not crash. */
    if (herc_tel_init("/definitely/missing/dir/telemetry.log")) return 9;
    if (herc_tel_failures() == 0) return 10;
    if (herc_tel_event("disabled", "x=1")) return 11;
    return 0;
}
