#include "mod_packages.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace PSXRecompV4;
static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { std::cerr << "FAIL: " << what << "\n"; ++failures; }
}
static std::string read_text(const fs::path& p) {
    std::ifstream f(p); return std::string((std::istreambuf_iterator<char>(f)), {});
}
static fs::path next_color(const fs::path& p){ return p; }
int main(int argc, char** argv) {
    if (argc < 6) {
        std::fprintf(stderr, "usage: %s APP_MODS DATA_MODS APP_VIEW DATA_PACK_DIR GAME\n", argv[0]);
        return 2;
    }
    const fs::path app_mods = argv[1], data_mods = argv[2];
    const std::string app_view = argv[3];
    const fs::path data_pack = argv[4];
    const std::string game = argv[5];
    for (const char* id : {"hercules.hd-sprites","hercules.level-select","hercules.widescreen",
                           "hercules.skip-intro","hercules.skip-memcard","hercules.direct-start",
                           "hercules.launcher-return","hercules.skip-fmv","hercules.ntsc-speed",
                           "hercules.cheats","hercules.events","hercules.frame-blend",
                           "hercules.draw-distance","psx.hd-textures","psx.cd-speed",
                           "psx.8mb-ram","psx.fast-loading","psx.pgxp","psx.bezel"}) {
        (void)mod_register_activation_plugin(id, [] {});
    }
    ModPackageManager m(app_mods);
    m.set_state_root(data_mods);
    std::string err;
    check(m.scan(&err) && m.scan_errors().empty(), "scan actual bundled manifests: " + err);
    check(m.load_state(&err), "load actual after-run state: " + err);
    check(m.feature_enabled("hercules.hd-sprites", "hd-sprites"), "after-run state keeps HD sprites enabled");
    check(!m.feature_enabled("psx.enhancement.hd-textures", "hd-textures"),
          "after-run state keeps psx HD texture pack disabled");
    const auto plan = m.resolve(game);
    check(plan.ok, "plan resolves from actual after-run config: " +
          (plan.errors.empty() ? std::string() : plan.errors[0]));
    bool has_plugin = false, has_pack = false, psx_pack = false;
    for (const auto& p : plan.plugins)
        if (p.package_id == "hercules.hd-sprites" && p.id == "hercules.hd-sprites") has_plugin = true;
    for (const auto& r : plan.resources) {
        if (r.package_id == "hercules.hd-sprites" && r.feature_id == "hd-sprites" && r.id == "pack") {
            has_pack = true;
            check(r.path.u8string() == app_view,
                  "resolved HD pack is the packaged read-only view: " + r.path.u8string());
        }
        if (r.package_id == "psx.enhancement.hd-textures") psx_pack = true;
    }
    check(has_plugin, "hd-sprites activation plugin is in the resolved plan");
    check(has_pack, "hd-sprites pack resource is in the resolved plan");
    check(!psx_pack, "disabled psx HD texture pack is not in the resolved plan");
    check(m.save_state(&err), "save_state writes to writable data mods root: " + err);
    check(fs::exists(data_mods / "state.toml"), "state.toml written under data root");
    // Explicit packed state fallback when the writable state file is absent.
    const fs::path missing = data_mods.parent_path() / "empty-mods";
    fs::create_directories(missing);
    ModPackageManager fb(app_mods);
    fb.set_state_root(missing);
    check(fb.scan(&err) && fb.load_state(&err), "load falls back to packaged /app0 state.toml: " + err);
    const auto fb_plan = fb.resolve(game);
    check(fb_plan.ok && !fb_plan.resources.empty(), "fallback packaged selection still resolves");
    // Explicit Original / disabled selection stays disabled.
    const fs::path orig = data_mods.parent_path() / "original-mods";
    fs::create_directories(orig);
    std::string state = read_text(data_mods / "state.toml");
    const std::string marker = "package_id = \"hercules.hd-sprites\"\nid = \"hd-sprites\"\nenabled = true";
    const size_t pos = state.find(marker);
    check(pos != std::string::npos, "state contains hd-sprites feature");
    state.replace(pos, marker.size(),
                  "package_id = \"hercules.hd-sprites\"\nid = \"hd-sprites\"\nenabled = false");
    { std::ofstream out(orig / "state.toml"); out << state; }
    ModPackageManager om(app_mods);
    om.set_state_root(orig);
    check(om.scan(&err) && om.load_state(&err), "load explicit Original state: " + err);
    const auto orig_plan = om.resolve(game);
    check(orig_plan.ok, "explicit Original plan resolves");
    bool orig_hd = false;
    for (const auto& p : orig_plan.plugins)
        if (p.package_id == "hercules.hd-sprites") orig_hd = true;
    for (const auto& r : orig_plan.resources)
        if (r.package_id == "hercules.hd-sprites") orig_hd = true;
    check(!orig_hd, "explicit Original selection does not load the HD pack");
    (void)next_color; (void)data_pack;
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::printf("PASS: actual after-run resolver selection + explicit Original\n");
    return 0;
}
