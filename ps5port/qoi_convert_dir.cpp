// Convert a texture-pack tree from PNG to QOI, preserving relative paths.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"
#define QOI_IMPLEMENTATION
#include "qoi.h"

namespace fs = std::filesystem;
static std::atomic<size_t> next_index{0};
static std::atomic<size_t> done_count{0};
static std::atomic<size_t> fail_count{0};

static void convert_one(const fs::path& src, const fs::path& dst) {
    FILE* f = fopen(src.c_str(), "rb");
    if (!f) { ++fail_count; return; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 64 * 1024 * 1024) { fclose(f); ++fail_count; return; }
    std::vector<unsigned char> encoded(static_cast<size_t>(size));
    if (fread(encoded.data(), 1, encoded.size(), f) != encoded.size()) { fclose(f); ++fail_count; return; }
    fclose(f);
    int w = 0, h = 0, channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &w, &h, &channels, 4);
    if (!pixels || w <= 0 || h <= 0) { if (pixels) stbi_image_free(pixels); ++fail_count; return; }
    fs::create_directories(dst.parent_path());
    qoi_desc desc{};
    desc.width = static_cast<unsigned>(w);
    desc.height = static_cast<unsigned>(h);
    desc.channels = 4;
    desc.colorspace = QOI_SRGB;
    int ok = qoi_write(dst.c_str(), pixels, &desc);
    stbi_image_free(pixels);
    if (!ok) { ++fail_count; return; }
    ++done_count;
}

static void worker(const std::vector<fs::path>& files, const fs::path& src_root, const fs::path& dst_root) {
    for (;;) {
        size_t i = next_index.fetch_add(1);
        if (i >= files.size()) return;
        fs::path rel = files[i].lexically_relative(src_root);
        rel.replace_extension(".qoi");
        convert_one(files[i], dst_root / rel);
        if ((done_count.load() + fail_count.load()) % 25000 == 0)
            fprintf(stderr, "progress: %zu ok, %zu failed, %zu total\n", done_count.load(), fail_count.load(), done_count.load() + fail_count.load());
    }
}

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "usage: qoi_convert_dir SRC_ROOT DST_ROOT [THREADS]\n"); return 2; }
    fs::path src = argv[1], dst = argv[2];
    unsigned nt = argc > 3 ? static_cast<unsigned>(atoi(argv[3])) : 8;
    if (!nt) nt = 1;
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(src)) {
        if (!entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        if (ext == ".png" || ext == ".PNG") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    fprintf(stderr, "converting %zu files with %u threads\n", files.size(), nt);
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < nt; ++i) threads.emplace_back(worker, std::cref(files), std::cref(src), std::cref(dst));
    for (auto& t : threads) t.join();
    fprintf(stderr, "done: %zu ok, %zu failed\n", done_count.load(), fail_count.load());
    return fail_count.load() ? 1 : 0;
}
