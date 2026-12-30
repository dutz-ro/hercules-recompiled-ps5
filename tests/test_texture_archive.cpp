#include "duckstation_texture_pack.h"
#include "herc_texture_archive.h"
#include "texture_image_decode.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace {
int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what.c_str()); ++failures; }
}
double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
bool key_equal(const DuckTextureKey& a, const DuckTextureKey& b) {
    return a.source_hash == b.source_hash && a.palette_hash == b.palette_hash &&
           a.source_width_words == b.source_width_words && a.source_height == b.source_height &&
           a.offset_x == b.offset_x && a.offset_y == b.offset_y &&
           a.width == b.width && a.height == b.height && a.kind == b.kind &&
           a.depth == b.depth && a.semitransparent == b.semitransparent &&
           a.palette_min == b.palette_min && a.palette_max == b.palette_max;
}
struct PackDel {
    void operator()(DuckTexturePack* p) const { duck_texture_pack_destroy(p); }
};
using PackPtr = std::unique_ptr<DuckTexturePack, PackDel>;
PackPtr create_pack(const fs::path& root, std::string& error) {
    DuckTexturePack* raw = nullptr; char err[512]{};
    const int ok = duck_texture_pack_create(root.u8string().c_str(), &raw, err, sizeof(err));
    error = ok ? "" : err;
    if (!ok) return {};
    return PackPtr(raw);
}

std::string relative_display(const std::string& path, const fs::path& base) {
    return fs::u8path(path).lexically_relative(base).generic_u8string();
}

bool compare_packs(DuckTexturePack* a, DuckTexturePack* b,
                   const fs::path& base_a, const fs::path& base_b,
                   const std::string& label, bool expect_archive_b) {
    DuckTexturePackInfo ia{}, ib{};
    duck_texture_pack_get_info(a, &ia); duck_texture_pack_get_info(b, &ib);
    const size_t na = duck_texture_pack_entry_count(a);
    const size_t nb = duck_texture_pack_entry_count(b);
    if (na != nb) {
        check(false, label + ": entry count mismatch " + std::to_string(na) + " vs " + std::to_string(nb));
        return false;
    }
    check(ia.replacement_count == ib.replacement_count, label + ": replacement_count");
    check(ia.ambiguous_count == ib.ambiguous_count, label + ": ambiguous_count");
    check(ia.ignored_count == ib.ignored_count, label + ": ignored_count");
    DuckTextureConfig ca{}, cb{};
    duck_texture_pack_get_config(a, &ca); duck_texture_pack_get_config(b, &cb);
    check(std::memcmp(&ca, &cb, sizeof ca) == 0, label + ": config");
    check(duck_texture_pack_linear_filter(a) == duck_texture_pack_linear_filter(b), label + ": linear filter");
    size_t mismatches = 0;
    for (size_t i = 0; i < na && mismatches < 8; ++i) {
        DuckTextureKey ka{}, kb{}; const char* pa = nullptr; const char* pb = nullptr;
        int amba = 0, ambb = 0, archa = 0, archb = 0;
        if (!duck_texture_pack_entry_get(a, i, &ka, &pa, &amba, &archa) ||
            !duck_texture_pack_entry_get(b, i, &kb, &pb, &ambb, &archb)) {
            check(false, label + ": entry get failed"); break;
        }
        const std::string ra = relative_display(pa ? pa : "", base_a);
        const std::string rb = relative_display(pb ? pb : "", base_b);
        if (!key_equal(ka, kb) || ra != rb || amba != ambb || (expect_archive_b ? archb != 1 : archb != 0)) {
            if (mismatches == 0)
                std::fprintf(stderr, "first mismatch at %zu: %s vs %s (keys %d)\n", i, ra.c_str(), rb.c_str(),
                             int(key_equal(ka, kb)));
            ++mismatches;
        }
    }
    check(mismatches == 0, label + ": every entry key/path/ambiguity matches");
    std::printf("parity %-34s entries=%zu ambiguous=%zu ignored=%zu config_ok=1\n",
                label.c_str(), na, ia.ambiguous_count, ia.ignored_count);
    return mismatches == 0;
}

struct ViewSelection { std::vector<std::string> parts; std::string style; std::string name; };

std::string view_text(const std::string& name, const fs::path& base, const ViewSelection& sel) {
    std::string t = "# written by the launcher: " + name + "\nbase " + base.generic_u8string() + "\n";
    for (const char* p : {"sprites", "levels", "hud"})
        if (std::find(sel.parts.begin(), sel.parts.end(), p) == sel.parts.end())
            t += std::string("skip ") + p + "\n";
    if (sel.style == "redraw") {
        static const char* const hero[] = {"SD1/S1_1", "SD1/S1_4", "SD3/S3_1", "SD4/S4_1",
                                           "SD4/S4_5", "SD4/S4_8", "SD4/S4_15", "SD1/S1_77"};
        for (const char* h : hero) {
            t += std::string("skip sprites/") + h + "\n";
            t += "add " + (base / "variants" / "hero-redraw" / h).generic_u8string() + "\n";
        }
    }
    return t;
}
fs::path make_view(const fs::path& root, const fs::path& base, const ViewSelection& sel) {
    const fs::path view = root / sel.name;
    fs::create_directories(view / "dumps");
    const std::string text = view_text(sel.name, base, sel);
    std::ofstream f(view / "layers.txt", std::ios::binary | std::ios::trunc);
    f << text;
    return view;
}
std::vector<ViewSelection> menu_selections() {
    std::vector<ViewSelection> out;
    // Launcher pack_for: style hd/redraw with sprites, or original with no sprites.
    for (int mask = 0; mask < 4; ++mask) {
        std::vector<std::string> parts;
        if (mask & 1) parts.push_back("levels");
        if (mask & 2) parts.push_back("hud");
        // original style: sprites omitted; only non-empty subsets reach pack_for
        if (!parts.empty()) {
            ViewSelection s{parts, "hd", ""};
            s.name = "SCES-00891.view-" + parts[0] + (parts.size() > 1 ? "+" + parts[1] : "");
            out.push_back(s);
        }
        for (const char* style : {"hd", "redraw"}) {
            std::vector<std::string> sp = {"sprites"};
            sp.insert(sp.end(), parts.begin(), parts.end());
            ViewSelection s{sp, style, ""};
            std::string name = "SCES-00891.view-";
            for (size_t i = 0; i < sp.size(); ++i) name += (i ? "+" : "") + sp[i];
            if (std::string(style) != "hd") name += "-" + std::string(style);
            s.name = name;
            if (std::string(style) == "hd" && parts.size() == 2) continue; // full pack = base itself
            out.push_back(s);
        }
    }
    return out;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: %s ARCHIVE LOOSE_PACK ARCHIVE_PACK WORK_DIR\n", argv[0]);
        return 2;
    }
    const fs::path archive_path = fs::absolute(argv[1]);
    const fs::path loose_base = fs::absolute(argv[2]);
    const fs::path archive_base = fs::absolute(argv[3]);
    const fs::path work = fs::absolute(argv[4]);
    fs::create_directories(work);

    std::string error;
    auto t0 = std::chrono::steady_clock::now();
    HercPackArchive* archive = nullptr; char err[512]{};
    check(herc_pack_archive_open(archive_path.u8string().c_str(), &archive, err, sizeof err) == 1,
          std::string("open archive: ") + err);
    const double open_ms = ms_since(t0);
    if (!archive) return 1;
    std::printf("METRIC archive_open_ms=%.2f\n", open_ms);
    check(herc_pack_archive_entry_count(archive) == 306270, "archive entry count 306270");
    check(herc_pack_archive_has_prefix(archive, "replacements/sprites"), "prefix replacements/sprites");
    check(herc_pack_archive_has_prefix(archive, "replacements/levels"), "prefix replacements/levels");
    check(herc_pack_archive_has_prefix(archive, "replacements/hud"), "prefix replacements/hud");
    check(herc_pack_archive_has_prefix(archive, "variants/hero-redraw"), "prefix variants/hero-redraw");
    check(herc_pack_archive_has_prefix(archive, "variants/hero-redraw/launcher/SD4"), "prefix launcher SD4");
    check(!herc_pack_archive_has_prefix(archive, "replacements/missing"), "missing prefix false");
    HercPackEntryInfo cfg{};
    check(herc_pack_archive_find(archive, "config.yaml", &cfg) == 1, "archive config.yaml present");
    uint8_t* cfg_data = nullptr; size_t cfg_size = 0;
    check(herc_pack_archive_read_file(archive, "config.yaml", 1024 * 1024, &cfg_data, &cfg_size,
                                      err, sizeof err) == 1, "read config.yaml");
    if (cfg_data) {
        std::string text(reinterpret_cast<char*>(cfg_data), cfg_size);
        check(text.find("MaxVRAMWriteSplits: 64") != std::string::npos, "config.yaml payload matches");
        herc_pack_archive_free(cfg_data);
    }
    // Prefix enumeration count for every menu prefix.
    struct CountCtx { size_t n = 0; };
    auto counter = +[](const HercPackEntryInfo*, void* user) -> int {
        static_cast<CountCtx*>(user)->n++; return 0;
    };
    auto count_prefix = [&](const char* p) {
        CountCtx c; check(herc_pack_archive_enumerate_prefix(archive, p, counter, &c) >= 0,
                          std::string("enumerate ") + p); return c.n;
    };
    check(count_prefix("replacements/sprites") == 247441, "sprites count");
    check(count_prefix("replacements/levels") == 5773, "levels count");
    check(count_prefix("replacements/hud") == 1932, "hud count");
    check(count_prefix("variants/hero-redraw") == 51121, "variants count");
    check(count_prefix("variants/hero-redraw/launcher") == 45, "launcher variants count");

    // 1) Full pack base (HD, no layer view) parity.
    auto loose_full = create_pack(loose_base, error);
    check(bool(loose_full), "create loose full pack: " + error);
    auto t1 = std::chrono::steady_clock::now();
    auto arch_full = create_pack(archive_base, error);
    const double arch_create_ms = ms_since(t1);
    check(bool(arch_full), "create archive full pack: " + error);
    std::printf("METRIC archive_create_full_ms=%.2f\n", arch_create_ms);
    if (!loose_full || !arch_full) return 1;
    compare_packs(loose_full.get(), arch_full.get(), loose_base, archive_base, "full-base-hd", true);

    // 2) Every menu layer selection (parts × hero_style) parity.
    const auto selections = menu_selections();
    for (const auto& sel : selections) {
        const fs::path loose_view = make_view(work / "views-loose", loose_base, sel);
        const fs::path arch_view = make_view(work / "views-archive", archive_base, sel);
        auto lt = std::chrono::steady_clock::now();
        auto lp = create_pack(loose_view, error);
        const double lms = ms_since(lt);
        check(bool(lp), "create loose view " + sel.name + ": " + error);
        auto at = std::chrono::steady_clock::now();
        auto ap = create_pack(arch_view, error);
        const double ams = ms_since(at);
        check(bool(ap), "create archive view " + sel.name + ": " + error);
        if (lp && ap) {
            compare_packs(lp.get(), ap.get(), loose_base, archive_base, sel.name, true);
            std::printf("METRIC view=%s loose_create_ms=%.2f archive_create_ms=%.2f\n",
                        sel.name.c_str(), lms, ams);
        }
    }

    // 3) Random retrieval + decode parity (loose file vs archive offset read).
    std::mt19937_64 rng(0x5eed1234);
    const size_t full_count = duck_texture_pack_entry_count(arch_full.get());
    const size_t loose_count = duck_texture_pack_entry_count(loose_full.get());
    check(full_count == loose_count, "random sample entry counts");
    const size_t sample_count = 120;
    std::vector<size_t> sample;
    for (size_t i = 0; i < sample_count; ++i) sample.push_back(size_t(rng() % full_count));
    size_t decoded_ok = 0, bytes_ok = 0;
    for (size_t idx : sample) {
        DuckTextureKey ka{}, kl{}; const char* pa = nullptr; const char* pl = nullptr;
        int amb = 0, arch = 0;
        if (!duck_texture_pack_entry_get(arch_full.get(), idx, &ka, &pa, &amb, &arch) ||
            !duck_texture_pack_entry_get(loose_full.get(), idx, &kl, &pl, &amb, &arch)) continue;
        // path relative comparison maps idx to same entry; read loose file and archive entry directly.
        // Find archive index by archive relative path.
        const std::string rel = relative_display(pa, archive_base);
        HercPackEntryInfo info{};
        if (!herc_pack_archive_find(archive, rel.c_str(), &info)) { check(false, "sample archive path missing"); continue; }
        uint8_t* raw = nullptr; size_t raw_size = 0;
        if (!herc_pack_archive_read_entry(archive, info.index, 64u * 1024u * 1024u, &raw, &raw_size, err, sizeof err)) {
            check(false, std::string("sample archive read: ") + err); continue;
        }
        std::ifstream lf(fs::u8path(pl), std::ios::binary);
        std::vector<uint8_t> loose_bytes((std::istreambuf_iterator<char>(lf)), {});
        check(std::memcmp(raw, loose_bytes.data(), raw_size) == 0 && raw_size == loose_bytes.size(),
              "sample raw bytes identical: " + rel);
        if (raw_size == loose_bytes.size() && std::memcmp(raw, loose_bytes.data(), raw_size) == 0) ++bytes_ok;
        DecodedTextureImage da, dl; std::string e1, e2;
        const bool ok_a = texture_image_decode(raw, raw_size, TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET, da, e1);
        herc_pack_archive_free(raw);
        const bool ok_l = texture_image_decode(loose_bytes.data(), loose_bytes.size(), TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET, dl, e2);
        check(ok_a == ok_l && (!ok_a || (da.width == dl.width && da.height == dl.height && da.rgba == dl.rgba)),
              "sample decoded pixels identical: " + rel);
        if (ok_a && ok_l && da.width == dl.width && da.height == dl.height && da.rgba == dl.rgba) ++decoded_ok;
    }
    std::printf("METRIC random_samples=%zu raw_equal=%zu decoded_equal=%zu\n", sample_count, bytes_ok, decoded_ok);

    // 4) Concurrent archive reads + decodes across threads.
    constexpr int kThreads = 8;
    constexpr int kPerThread = 60;
    std::atomic<int> conc_ok{0}, conc_bad{0};
    auto ct0 = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937_64 local_rng(0x12345678u + uint64_t(t) * 1315423911u);
            for (int i = 0; i < kPerThread; ++i) {
                const size_t idx = size_t(local_rng() % full_count);
                DuckTextureKey k{}; const char* p = nullptr; int amb = 0, arch = 0;
                if (!duck_texture_pack_entry_get(arch_full.get(), idx, &k, &p, &amb, &arch)) { ++conc_bad; continue; }
                const std::string rel = relative_display(p, archive_base);
                HercPackEntryInfo info{};
                if (!herc_pack_archive_find(archive, rel.c_str(), &info)) { ++conc_bad; continue; }
                uint8_t* raw = nullptr; size_t size = 0; char e[256]{};
                if (!herc_pack_archive_read_entry(archive, info.index, 64u * 1024u * 1024u,
                                                  &raw, &size, e, sizeof e)) { ++conc_bad; continue; }
                DecodedTextureImage img; std::string derr;
                const bool ok = texture_image_decode(raw, size, TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET, img, derr);
                herc_pack_archive_free(raw);
                if (!ok) { ++conc_bad; continue; }
                // Compare with the loose file decoded in the same thread.
                std::ifstream lf((loose_base / fs::u8path(rel)), std::ios::binary);
                std::vector<uint8_t> lb((std::istreambuf_iterator<char>(lf)), {});
                DecodedTextureImage limg; std::string lerr;
                const bool lok = texture_image_decode(lb.data(), lb.size(), TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET, limg, lerr);
                if (!lok || limg.width != img.width || limg.height != img.height || limg.rgba != img.rgba) ++conc_bad;
                else ++conc_ok;
            }
        });
    }
    for (auto& th : threads) th.join();
    const double conc_ms = ms_since(ct0);
    check(conc_bad.load() == 0 && conc_ok.load() == kThreads * kPerThread, "concurrent archive read/decode parity");
    std::printf("METRIC concurrent_threads=%d reads=%d ok=%d bad=%d total_ms=%.2f reads_per_s=%.1f\n",
                kThreads, kThreads * kPerThread, conc_ok.load(), conc_bad.load(), conc_ms,
                conc_ms > 0 ? (kThreads * kPerThread) * 1000.0 / conc_ms : 0.0);

    // 5) Archive decoder path parity through DuckTexturePack: decode a few entries matched by entry id.
    size_t pack_decode_ok = 0;
    for (size_t i = 0; i < 20 && i < full_count; ++i) {
        const size_t idx = size_t(rng() % full_count);
        DuckTextureKey k{}; const char* p = nullptr; int amb = 0, arch = 0;
        duck_texture_pack_entry_get(arch_full.get(), idx, &k, &p, &amb, &arch);
        // Same sorted index exists in loose pack; request and compare decoded pixels.
        DuckTexturePixels lp{}, ap{};
        auto wait = [](DuckTexturePack* pack, uint64_t id, DuckTexturePixels& out) -> bool {
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            int st = duck_texture_pack_request_decode(pack, id);
            while (st == HD_TEXTURE_LOOKUP_NONE && std::chrono::steady_clock::now() < end) {
                st = duck_texture_pack_acquire_decoded(pack, id, &out);
                if (st == HD_TEXTURE_LOOKUP_NONE) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (st == HD_TEXTURE_LOOKUP_NONE) st = duck_texture_pack_acquire_decoded(pack, id, &out);
            return st == HD_TEXTURE_LOOKUP_FOUND;
        };
        const bool la = wait(loose_full.get(), idx + 1, lp);
        const bool aa = wait(arch_full.get(), idx + 1, ap);
        check(la && aa, "DuckTexturePack worker decode both");
        if (la && aa) {
            check(lp.width == ap.width && lp.height == ap.height && lp.stride == ap.stride &&
                  std::memcmp(lp.rgba, ap.rgba, size_t(lp.width) * lp.height * 4) == 0,
                  "DuckTexturePack worker decoded pixels identical");
            ++pack_decode_ok;
        }
        duck_texture_pixels_release(&lp); duck_texture_pixels_release(&ap);
    }
    std::printf("METRIC worker_decode_samples_ok=%zu\n", pack_decode_ok);

    herc_pack_archive_close(archive);
    if (failures) { std::fprintf(stderr, "test_texture_archive: %d failure(s)\n", failures); return 1; }
    std::puts("PASS: H3P archive resolver parity, random/concurrent retrieval+decode");
    return 0;
}
