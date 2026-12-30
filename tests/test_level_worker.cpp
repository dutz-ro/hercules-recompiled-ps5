#include "duckstation_texture_pack.h"
#include "herc_texture_archive.h"
#include "herc_telemetry.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>
namespace fs = std::filesystem;
static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what.c_str()); ++failures; }
}
static uint64_t fnv1a(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
static bool ends_with(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}
static int worker_decode(DuckTexturePack* p, uint64_t id, DuckTexturePixels* out, int timeout_ms) {
    *out = {};
    int rc = duck_texture_pack_request_decode(p, id);
    if (rc == HD_TEXTURE_LOOKUP_FOUND) return duck_texture_pack_acquire_decoded(p, id, out);
    if (rc == HD_TEXTURE_LOOKUP_ERROR) return rc;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        int got = duck_texture_pack_acquire_decoded(p, id, out);
        if (got == HD_TEXTURE_LOOKUP_FOUND) return got;
        if (got == HD_TEXTURE_LOOKUP_ERROR) return got;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return HD_TEXTURE_LOOKUP_NONE;
}
int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s VIEW_ROOT\n", argv[0]); return 2; }
    if (const char* tel = std::getenv("HERC_TEST_TEL")) (void)herc_tel_init(tel);
    const fs::path view_root = fs::absolute(fs::u8path(argv[1]));
    fs::path base = view_root;
    {
        std::ifstream lf(view_root / "layers.txt");
        std::string line;
        while (std::getline(lf, line)) if (line.rfind("base ", 0) == 0) { base = fs::u8path(line.substr(5)); break; }
    }
    char apath[4096] = {};
    check(herc_pack_archive_locate_in_dir(base.u8string().c_str(), apath, sizeof apath), "locate H3P");
    HercPackArchive* ar = nullptr; char err[512] = {};
    check(herc_pack_archive_open(apath, &ar, err, sizeof err) == 1, std::string("open H3P: ") + err);
    if (!ar) return 1;
    check(herc_pack_archive_entry_count(ar) == 306270, "archive entries 306270");
    DuckTexturePack* pack = nullptr;
    if (!duck_texture_pack_create(view_root.u8string().c_str(), &pack, err, sizeof err)) {
        std::fprintf(stderr, "pack create failed: %s\n", err); return 1;
    }
    const size_t n = duck_texture_pack_entry_count(pack);
    std::printf("pack entries=%zu\n", n);
    struct LvlEntry { uint64_t id; std::string path; std::string rel; uint64_t size; };
    std::vector<LvlEntry> big_levels;
    std::vector<uint64_t> small_ids;
    std::map<std::string, LvlEntry> level_rep;
    LvlEntry failed_a{}, failed_b{};
    LvlEntry min_big{}, max_big{};
    bool have_min_big = false, have_max_big = false;
    for (size_t i = 0; i < n; ++i) {
        const char* path = nullptr; DuckTextureKey k{};
        if (!duck_texture_pack_entry_get(pack, i, &k, &path, nullptr, nullptr) || !path) continue;
        const std::string p(path);
        uint64_t sz = 0;
        if (!duck_texture_pack_entry_encoded_size(pack, i + 1, &sz)) continue;
        if (p.find("/replacements/levels/") == std::string::npos || !ends_with(p, ".png")) {
            if (sz <= PSX_HD_SYNC_DECODE_MAX_BYTES && p.find("/variants/") != std::string::npos && small_ids.size() < 4)
                small_ids.push_back(i + 1);
            continue;
        }
        if (sz <= PSX_HD_SYNC_DECODE_MAX_BYTES) continue;
        std::string rel = fs::path(p).lexically_relative(base).generic_u8string();
        big_levels.push_back({i + 1, p, rel, sz});
        const std::string fname = fs::path(p).filename().string();
        if (fname == "texupload-P4-067EA4A73A535C24-20D4508F595C01E7-384x512-768-0-256x256-P0-15.png")
            failed_a = {i + 1, p, rel, sz};
        if (fname == "texupload-P4-067EA4A73A535C24-4206D4ECCE6550A4-384x512-0-256-192x256-P0-15.png")
            failed_b = {i + 1, p, rel, sz};
        if (!have_min_big || sz < min_big.size) { min_big = {i + 1, p, rel, sz}; have_min_big = true; }
        if (!have_max_big || sz > max_big.size) { max_big = {i + 1, p, rel, sz}; have_max_big = true; }
        for (const char* lv : {"L0_1","L1_1","L3_1","L4_1","L5_1","L6_1","L7_1","L9_1","L11_1"}) {
            if (p.find(std::string("/replacements/levels/") + lv + "/") != std::string::npos &&
                !level_rep.count(lv)) level_rep[lv] = {i + 1, p, rel, sz};
        }
    }
    std::sort(big_levels.begin(), big_levels.end(), [](const LvlEntry& a, const LvlEntry& b){ return a.size < b.size; });
    std::printf("derived_levels_over_sync=%zu min=%llu max=%llu\n", big_levels.size(),
                (unsigned long long)(big_levels.empty()?0:big_levels.front().size),
                (unsigned long long)(big_levels.empty()?0:big_levels.back().size));
    check(big_levels.size() == 2849, "2849 derived Level PNGs above 96 KiB");
    check(!big_levels.empty() && big_levels.back().size == 2091424u, "max level PNG 2,091,424 bytes");
    check(failed_a.id && failed_b.id, "telemetry L1_1 failed entries found");
    check(min_big.id && max_big.id, "boundary large entries found");
    // Full archive path read + CRC verification for every derived level PNG.
    uint64_t total_bytes = 0, max_seen = 0; int read_ok = 0, png_sig_ok = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (const auto& e : big_levels) {
        HercPackEntryInfo info{};
        if (!herc_pack_archive_find(ar, e.rel.c_str(), &info)) { check(false, "missing archive path " + e.rel); continue; }
        check(info.size == e.size, "metadata size matches for " + e.rel);
        uint8_t* raw = nullptr; size_t raw_sz = 0; char rerr[256] = {};
        if (!herc_pack_archive_read_entry(ar, info.index, 64u * 1024u * 1024u, &raw, &raw_sz, rerr, sizeof rerr)) {
            check(false, "read/crc failed " + e.rel + ": " + rerr); continue;
        }
        static const uint8_t sig[8] = {0x89,'P','N','G','\r','\n',0x1a,'\n'};
        if (raw_sz == e.size) ++read_ok;
        if (raw_sz >= 8 && std::memcmp(raw, sig, 8) == 0) ++png_sig_ok;
        total_bytes += raw_sz; max_seen = std::max<uint64_t>(max_seen, raw_sz);
        herc_pack_archive_free(raw);
    }
    const double read_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("archive_full_levels read_ok=%d/%zu png_sig=%d total_bytes=%llu max=%llu seconds=%.2f\n",
                read_ok, big_levels.size(), png_sig_ok, (unsigned long long)total_bytes,
                (unsigned long long)max_seen, read_s);
    check(read_ok == (int)big_levels.size() && png_sig_ok == (int)big_levels.size(),
          "all 2849 level payloads read with CRC and PNG signature");
    // Sync gate: small entry decodes now; large entries must be skipped (not error).
    for (uint64_t sid : small_ids) {
        int rc = duck_texture_pack_decode_now(pack, sid, PSX_HD_SYNC_DECODE_MAX_BYTES);
        if (rc == HD_TEXTURE_LOOKUP_FOUND) {
            DuckTexturePixels px{};
            if (duck_texture_pack_acquire_decoded(pack, sid, &px) == HD_TEXTURE_LOOKUP_FOUND)
                duck_texture_pixels_release(&px);
            std::printf("sync_small_ok entry=%llu\n", (unsigned long long)sid);
            break;
        }
    }
    for (const LvlEntry* e : {&failed_a, &failed_b, &min_big, &max_big}) {
        const int rc = duck_texture_pack_decode_now(pack, e->id, PSX_HD_SYNC_DECODE_MAX_BYTES);
        check(rc == HD_TEXTURE_LOOKUP_NONE, "large sync attempt returns NONE (skip), not ERROR");
        std::printf("sync_skip entry=%llu enc=%llu rc=%d\n", (unsigned long long)e->id,
                    (unsigned long long)e->size, rc);
    }
    // Full worker acquire/decode for the two telemetry-failed L1_1 entries.
    for (const LvlEntry* e : {&failed_a, &failed_b}) {
        DuckTexturePixels px{}; int rc = worker_decode(pack, e->id, &px, 15000);
        check(rc == HD_TEXTURE_LOOKUP_FOUND, "worker decode failed entry " + e->path);
        if (rc == HD_TEXTURE_LOOKUP_FOUND) {
            uint64_t h = fnv1a(px.rgba, size_t(px.height) * px.stride);
            std::printf("worker_failed_entry_ok entry=%llu enc=%llu w=%u h=%u hash=%016llx name=%s\n",
                        (unsigned long long)e->id, (unsigned long long)e->size,
                        px.width, px.height, (unsigned long long)h,
                        fs::path(e->path).filename().c_str());
            duck_texture_pixels_release(&px);
        }
    }
    // Representative levels across every derived level directory.
    for (const auto& [lv, e] : level_rep) {
        DuckTexturePixels px{}; int rc = worker_decode(pack, e.id, &px, 15000);
        check(rc == HD_TEXTURE_LOOKUP_FOUND, "worker representative level " + lv);
        if (rc == HD_TEXTURE_LOOKUP_FOUND) {
            std::printf("worker_level_ok level=%s entry=%llu enc=%llu w=%u h=%u\n",
                        lv.c_str(), (unsigned long long)e.id, (unsigned long long)e.size,
                        px.width, px.height);
            duck_texture_pixels_release(&px);
        }
    }
    for (const LvlEntry* e : {&min_big, &max_big}) {
        DuckTexturePixels px{}; int rc = worker_decode(pack, e->id, &px, 15000);
        check(rc == HD_TEXTURE_LOOKUP_FOUND, "worker boundary size entry");
        if (rc == HD_TEXTURE_LOOKUP_FOUND) {
            std::printf("worker_boundary_ok entry=%llu enc=%llu w=%u h=%u\n",
                        (unsigned long long)e->id, (unsigned long long)e->size,
                        px.width, px.height);
            duck_texture_pixels_release(&px);
        }
    }
    duck_texture_pack_destroy(pack);
    herc_pack_archive_close(ar);
    if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    std::printf("PASS: 2849 level PNG archive/CRC + worker decode + sync gate\n");
    return 0;
}
