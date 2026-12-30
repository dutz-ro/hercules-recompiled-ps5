#include "duckstation_texture_pack.h"
#include <cstdio>
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    DuckTexturePack* p = nullptr; char err[512]{};
    if (!duck_texture_pack_create(argv[1], &p, err, sizeof err)) { std::fprintf(stderr, "create failed: %s\n", err); return 1; }
    DuckTexturePackInfo info{}; duck_texture_pack_get_info(p, &info);
    std::printf("view=%s replacements=%zu ambiguous=%zu ignored=%zu diag=%s\n", argv[1], info.replacement_count, info.ambiguous_count, info.ignored_count, info.diagnostic ? info.diagnostic : "");
    duck_texture_pack_destroy(p);
    return 0;
}
