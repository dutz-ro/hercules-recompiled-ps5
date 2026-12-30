#include "duckstation_texture_pack.h"
#include "herc_texture_archive.h"
#include "texture_image_decode.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>
namespace fs = std::filesystem;
static double ms(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
int main(int argc, char** argv) {
    if (argc != 4) return 2;
    const fs::path archive_path = fs::absolute(argv[1]);
    const fs::path archive_base = fs::absolute(argv[2]);
    const fs::path loose_base = fs::absolute(argv[3]);
    HercPackArchive* archive = nullptr; char err[512]{};
    auto t = std::chrono::steady_clock::now();
    if (!herc_pack_archive_open(archive_path.u8string().c_str(), &archive, err, sizeof err)) return 1;
    const double open_ms = ms(t);
    DuckTexturePack* pack = nullptr; char perr[512]{};
    t = std::chrono::steady_clock::now();
    if (!duck_texture_pack_create(archive_base.u8string().c_str(), &pack, perr, sizeof perr)) return 1;
    const double resolver_ms = ms(t);
    const size_t count = duck_texture_pack_entry_count(pack);
    std::mt19937_64 rng(42);
    const int N = 500;
    std::vector<size_t> idx; std::vector<std::string> rel;
    for (int i = 0; i < N; ++i) {
        const size_t at = size_t(rng() % count);
        DuckTextureKey k{}; const char* p = nullptr; int a = 0, arch = 0;
        duck_texture_pack_entry_get(pack, at, &k, &p, &a, &arch);
        idx.push_back(at); rel.push_back(fs::u8path(p).lexically_relative(archive_base).generic_u8string());
    }
    std::vector<uint8_t*> bufs(N, nullptr); std::vector<size_t> sizes(N, 0);
    t = std::chrono::steady_clock::now();
    for (int i = 0; i < N; ++i) {
        HercPackEntryInfo info{};
        if (!herc_pack_archive_find(archive, rel[i].c_str(), &info) ||
            !herc_pack_archive_read_entry(archive, info.index, 64u * 1024u * 1024u,
                                          &bufs[i], &sizes[i], err, sizeof err)) return 1;
    }
    const double arch_raw_ms = ms(t);
    std::vector<std::vector<uint8_t>> loose_bufs(N);
    t = std::chrono::steady_clock::now();
    for (int i = 0; i < N; ++i) {
        std::ifstream f(loose_base / fs::u8path(rel[i]), std::ios::binary | std::ios::ate);
        const auto n = f.tellg(); f.seekg(0);
        loose_bufs[i].resize(size_t(n));
        if (n > 0) f.read(reinterpret_cast<char*>(loose_bufs[i].data()), n);
    }
    const double loose_raw_ms = ms(t);
    size_t equal = 0;
    for (int i = 0; i < N; ++i)
        if (sizes[i] == loose_bufs[i].size() && std::memcmp(bufs[i], loose_bufs[i].data(), sizes[i]) == 0) ++equal;
    t = std::chrono::steady_clock::now();
    size_t dec_ok = 0;
    for (int i = 0; i < N; ++i) {
        DecodedTextureImage img; std::string e;
        if (texture_image_decode(bufs[i], sizes[i], TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET, img, e)) ++dec_ok;
    }
    const double arch_dec_ms = ms(t);
    t = std::chrono::steady_clock::now();
    size_t dec_l_ok = 0;
    for (int i = 0; i < N; ++i) {
        DecodedTextureImage img; std::string e;
        if (texture_image_decode(loose_bufs[i].data(), loose_bufs[i].size(), TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET, img, e)) ++dec_l_ok;
    }
    const double loose_dec_ms = ms(t);
    std::printf("{\"entries\":%zu,\"samples\":%d,\"archive_open_ms\":%.2f,\"resolver_create_ms\":%.2f,"
                "\"archive_read_%d_ms\":%.2f,\"loose_read_%d_ms\":%.2f,\"raw_equal\":%zu,"
                "\"archive_read_decode_%d_ms\":%.2f,\"loose_read_decode_%d_ms\":%.2f,\"decoded_ok\":%zu}\n",
                count, N, open_ms, resolver_ms, N, arch_raw_ms, N, loose_raw_ms, equal,
                N, arch_dec_ms, N, loose_dec_ms, (dec_ok == size_t(N) && dec_l_ok == size_t(N)) ? dec_ok : 0);
    for (auto* p : bufs) herc_pack_archive_free(p);
    duck_texture_pack_destroy(pack);
    herc_pack_archive_close(archive);
    return equal == size_t(N) ? 0 : 1;
}
