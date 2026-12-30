#include "duckstation_texture_pack.h"
#include "herc_texture_archive.h"
#include "herc_telemetry.h"
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static uint64_t fnv1a(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
static bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s HD_ROOT REDRAW_ROOT\n", argv[0]); return 2; }
    if (const char* tel = std::getenv("HERC_TEST_TEL")) (void)herc_tel_init(tel);
    DuckTexturePack* hd = nullptr; DuckTexturePack* rd = nullptr;
    char err[512] = {};
    if (!duck_texture_pack_create(argv[1], &hd, err, sizeof err)) { std::fprintf(stderr, "hd create: %s\n", err); return 1; }
    if (!duck_texture_pack_create(argv[2], &rd, err, sizeof err)) { std::fprintf(stderr, "rd create: %s\n", err); return 1; }
    const size_t nh = duck_texture_pack_entry_count(hd), nr = duck_texture_pack_entry_count(rd);
    std::printf("packs hd_entries=%zu redraw_entries=%zu\n", nh, nr);
    std::string sample_name;
    size_t hd_index = 0, rd_index = 0;
    for (size_t i = 0; i < nh; ++i) {
        const char* path = nullptr; DuckTextureKey k{};
        if (!duck_texture_pack_entry_get(hd, i, &k, &path, nullptr, nullptr) || !path) continue;
        std::string p(path);
        if (p.find("/replacements/sprites/SD1/S1_1/") != std::string::npos && p.find("texupload-") != std::string::npos) {
            sample_name = fs::path(p).filename().string();
            hd_index = i + 1;
            std::printf("hd_entry index=%zu path=%s\n", i + 1, p.c_str());
            break;
        }
    }
    const std::string extra_prefix = "/mods/texture-packs/SCES-00891/variants/hero-redraw/SD1/S1_1/";
    (void)extra_prefix;
    for (size_t i = 0; i < nr; ++i) {
        const char* path = nullptr; DuckTextureKey k{};
        if (!duck_texture_pack_entry_get(rd, i, &k, &path, nullptr, nullptr) || !path) continue;
        std::string p(path);
        if (p.find("/variants/hero-redraw/SD1/S1_1/") != std::string::npos && ends_with(p, "/" + sample_name)) {
            rd_index = i + 1;
            std::printf("redraw_entry index=%zu path=%s\n", i + 1, p.c_str());
            break;
        }
    }
    if (!hd_index || !rd_index) { std::fprintf(stderr, "sample pair not found\n"); return 1; }
    auto decode = [&](DuckTexturePack* p, uint64_t id, const char* label, std::string& out_path) -> uint64_t {
        const char* path = nullptr; DuckTextureKey k{};
        if (!duck_texture_pack_entry_get(p, size_t(id - 1), &k, &path, nullptr, nullptr)) return 0;
        out_path = path ? path : "";
        int rc = duck_texture_pack_decode_now(p, id, 64u * 1024u * 1024u);
        if (rc != HD_TEXTURE_LOOKUP_FOUND) { std::fprintf(stderr, "%s decode rc=%d\n", label, rc); return 0; }
        DuckTexturePixels px{};
        if (duck_texture_pack_acquire_decoded(p, id, &px) != HD_TEXTURE_LOOKUP_FOUND) {
            std::fprintf(stderr, "%s acquire failed\n", label); return 0;
        }
        uint64_t h = fnv1a(px.rgba, size_t(px.height) * px.stride);
        std::printf("%s decoded w=%u h=%u stride=%u hash=%016llx\n", label, px.width, px.height, px.stride,
                    (unsigned long long)h);
        duck_texture_pixels_release(&px);
        return h;
    };
    std::string hp, rp;
    const uint64_t hh = decode(hd, hd_index, "hd", hp);
    const uint64_t rh = decode(rd, rd_index, "cartoon", rp);
    if (!hh || !rh || hh == rh) {
        std::fprintf(stderr, "distinct decode check failed hd=%016llx rd=%016llx\n",
                     (unsigned long long)hh, (unsigned long long)rh);
        return 1;
    }
    // Decode the final redraw entry (archive tail; crosses the 2 GiB payload offset).
    std::string lp; size_t last = nr;
    const char* last_path = nullptr; DuckTextureKey lk{};
    if (duck_texture_pack_entry_get(rd, nr - 1, &lk, &last_path, nullptr, nullptr) && last_path) {
        lp = last_path;
        uint64_t lh = decode(rd, last, "cartoon_tail", lp);
        if (!lh) return 1;
    }
    // Locate the archive and report the tail entry's payload offset/size from the index.
    char apath[4096] = {};
    fs::path rdroot = fs::absolute(fs::u8path(argv[2]));
    fs::path base = rdroot;
    {
        std::ifstream lf(rdroot / "layers.txt");
        std::string line;
        while (std::getline(lf, line)) {
            if (line.rfind("base ", 0) == 0) {
                base = fs::u8path(line.substr(5));
                break;
            }
        }
    }
    if (herc_pack_archive_locate_in_dir(base.u8string().c_str(), apath, sizeof apath)) {
        HercPackArchive* ar = nullptr; char aerr[256] = {};
        if (herc_pack_archive_open(apath, &ar, aerr, sizeof aerr)) {
            std::error_code ec;
            std::string rel = fs::u8path(lp).lexically_relative(base).generic_u8string();
            HercPackEntryInfo info{};
            if (herc_pack_archive_find(ar, rel.c_str(), &info)) {
                std::printf("tail_archive_entry path=%s offset=%llu size=%llu\n", rel.c_str(),
                            (unsigned long long)info.data_offset, (unsigned long long)info.size);
            }
            herc_pack_archive_close(ar);
        }
    }
    duck_texture_pack_destroy(hd);
    duck_texture_pack_destroy(rd);
    return 0;
}
