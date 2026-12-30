// Focused host regression for the PS5 "Mode - Window/Fullscreen" settings row.
//
// The Python driver appends this file to a copy of the real hl_launcher.cpp
// (with only the static registration disabled) and builds it twice: once as
// the desktop build and once with -DPS5_NATIVE_BUILD=1 as the PS5 build.  It
// exercises the real launcher pages(), in-game menu_pages(), nav() and step()
// paths: PS5 hides the row from rendering/navigation/activation, while the
// desktop keeps it and its settings format stays unchanged.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

extern "C" void psx_game_launcher_register(PsxGameLauncherFn) {}
extern "C" void psx_game_menu_register(const PsxGameMenuHooks*) {}
extern "C" void hercules_level_select_set_live(int) {}

static int g_fullscreen_calls = 0;
static int g_last_fullscreen = -1;
static int g_perspective_calls = 0;
static int g_last_perspective = -1;
static int g_quit_calls = 0;

extern "C" {
void psx_host_window_size(int* w, int* h) { if (w) *w = 1280; if (h) *h = 960; }
uint32_t psx_host_p1_buttons(void) { return 0; }
void psx_host_osd(const char*, int) {}
void psx_host_quit(void) { g_quit_calls++; }
int psx_host_save_state(int) { return 1; }
int psx_host_load_state(int) { return 1; }
void psx_host_set_scanlines(int, float) {}
void psx_host_set_crt(int, float, float) {}
void psx_host_set_screen_kind(int) {}
void psx_host_set_texture_filter(int) {}
int psx_host_set_display_aspect(int, int) { return 1; }
void psx_host_set_fullscreen(int mode) { g_fullscreen_calls++; g_last_fullscreen = mode; }
int psx_host_get_fullscreen(void) { return g_last_fullscreen > 0 ? g_last_fullscreen : 0; }
void psx_host_set_volume(int) {}
int psx_host_get_volume(void) { return 100; }
int psx_host_set_hd_pack(const char*) { return 1; }
void psx_host_set_perspective(int on) { g_perspective_calls++; g_last_perspective = on; }
void psx_host_set_geometry(int) {}
const char* psx_keybinds_button_name(int) { return "X"; }
SDL_Scancode psx_keybinds_get_button(int, int) { return SDL_SCANCODE_UNKNOWN; }
void psx_keybinds_set_button(int, int, SDL_Scancode) {}
void psx_keybinds_set_button_alt(int, int, SDL_Scancode) {}
void psx_keybinds_reset_player(int) {}
void psx_keybinds_save(void) {}
void psx_android_haptic(int) {}
unsigned short touch_pad_psx_buttons(void) { return 0; }
void touch_pad_configure(int, int, int, int) {}

static uint64_t g_ms = 1000;
Uint64 SDL_GetTicks(void) { return g_ms; }
Uint64 SDL_GetTicksNS(void) { return g_ms * 1000000ull; }
const char* SDL_GetBasePath(void) { return "/tmp"; }
const char* SDL_getenv(const char* name) { return getenv(name); }
const char* SDL_GetScancodeName(SDL_Scancode) { return "KEY"; }
bool SDL_GetWindowSizeInPixels(SDL_Window*, int* w, int* h) {
    if (w) *w = 1280; if (h) *h = 960; return true;
}
}

static void fail(const std::string& msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    std::exit(1);
}
static void expect_eq(const std::string& got, const std::string& want, const char* what) {
    if (got != want) fail(std::string(what) + ": got '" + got + "' want '" + want + "'");
}
static std::string join(const std::vector<std::string>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) { if (i) out += ","; out += v[i]; }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 2) fail("usage: test_ps5_hide_window_mode <scratch-dir>");
    const fs::path root = argv[1];
    fs::create_directories(root / "data");
    setenv("PSX_DATA_DIR", (root / "data").c_str(), 1);

    // --- outer native launcher settings page ------------------------------
    std::vector<std::string> video_rows;
    for (const auto& [name, rows] : hl::pages()) {
        if (name != "video") continue;
        for (const auto& r : rows) video_rows.push_back(r.key);
        bool found = false;
        for (const auto& r : rows) {
            if (r.key != "fullscreen") continue;
            found = true;
            std::string choices;
            for (const auto& c : r.choices) choices += (choices.empty() ? "" : ",") + c.first;
            expect_eq(choices, "0,1,2", "desktop fullscreen choices preserved");
        }
#ifdef PS5_NATIVE_BUILD
        if (found) fail("PS5 launcher video page still renders fullscreen row");
#else
        if (!found) fail("desktop launcher video page lost fullscreen row");
#endif
    }
#ifdef PS5_NATIVE_BUILD
    expect_eq(join(video_rows), "internal_resolution,aspect_ratio,vsync,preset",
              "PS5 launcher video rows keep adjacent controls");
#else
    expect_eq(join(video_rows), "internal_resolution,aspect_ratio,fullscreen,vsync,preset",
              "desktop launcher video rows unchanged");
#endif

    // Settings format/default stay intact on both builds.
    hl::ingame::m.ctx.exe_dir = root;
    hl::ingame::m.ctx.id = "SCES-00891";
    hl::ingame::m.ctx.store.path = root / "launcher.ini";
    hl::ingame::m.ctx.store.load();
    if (hl::ingame::m.ctx.store.get("fullscreen") != "0") fail("fullscreen setting default changed");
    hl::write_settings(hl::ingame::m.ctx);
    std::ifstream sf(root / "data" / "settings.toml");
    std::stringstream sb; sb << sf.rdbuf();
    if (sb.str().find("fullscreen = 0") == std::string::npos)
        fail("settings.toml lost fullscreen = 0 setting");

    // --- in-game menu page, rendering list and navigation ----------------
    std::vector<std::string> gfx_rows;
    int gfx_page = -1;
    hl::ingame::m.options = true;
    auto pages_now = hl::ingame::menu_pages();
    for (size_t i = 0; i < pages_now.size(); ++i) {
        if (pages_now[i].title != "gfx") continue;
        gfx_page = int(i);
        for (const auto& r : pages_now[i].rows) gfx_rows.push_back(r.key);
    }
    if (gfx_page < 0) fail("in-game gfx page missing");
#ifdef PS5_NATIVE_BUILD
    expect_eq(join(gfx_rows),
              "texture_filtering,aspect_ratio,perspective_texturing,geometry_correction",
              "PS5 in-game gfx rows omit fullscreen and keep neighbours");
#else
    expect_eq(join(gfx_rows),
              "texture_filtering,aspect_ratio,fullscreen,perspective_texturing,geometry_correction",
              "desktop in-game gfx rows unchanged");
#endif

    // Walk the actual pad/key navigation path over every row and collect the
    // rendered row order.  The row list and nav() must agree on both builds.
    hl::ingame::m.page = gfx_page;
    hl::ingame::m.row = 0;
    std::vector<std::string> navigated;
    const int n = int(pages_now[gfx_page].rows.size());
    for (int i = 0; i < n; ++i) {
        hl::ingame::nav(hl::Key::Down);
        if (hl::ingame::m.row == 0) fail("nav skipped title unexpectedly");
        navigated.push_back(pages_now[gfx_page].rows[size_t(hl::ingame::m.row - 1)].key);
    }
    hl::ingame::nav(hl::Key::Down);
    if (hl::ingame::m.row != 0) fail("nav did not wrap back to title");
    expect_eq(join(navigated), join(gfx_rows), "navigated row order matches rendered row list");

    // Activation: move to aspect_ratio, then Down and Right.  Desktop lands
    // on fullscreen and applies it; PS5 skips it and applies perspective.
    hl::ingame::m.page = gfx_page;
    hl::ingame::m.row = 1;                               // texture_filtering
    hl::ingame::nav(hl::Key::Down);              // aspect_ratio
    hl::ingame::nav(hl::Key::Down);              // desktop: fullscreen / PS5: perspective
    const std::string after_aspect = pages_now[gfx_page].rows[size_t(hl::ingame::m.row - 1)].key;
#ifdef PS5_NATIVE_BUILD
    expect_eq(after_aspect, "perspective_texturing", "PS5 skips fullscreen on controller navigation");
    hl::ingame::nav(hl::Key::Right);
    if (g_fullscreen_calls != 0) fail("PS5 menu activated psx_host_set_fullscreen");
    expect_eq(hl::ingame::m.ctx.store.get("fullscreen"), "0", "PS5 fullscreen setting untouched");
    if (g_perspective_calls != 1) fail("PS5 adjacent perspective_texturing control not activated");
#else
    expect_eq(after_aspect, "fullscreen", "desktop navigation reaches fullscreen");
    hl::ingame::nav(hl::Key::Right);
    if (g_fullscreen_calls != 1 || g_last_fullscreen != 1)
        fail("desktop fullscreen row did not activate");
    expect_eq(hl::ingame::m.ctx.store.get("fullscreen"), "1", "desktop fullscreen setting not saved");
#endif

    std::printf("PASS %s: launcher=[%s] gfx=[%s]\n",
#ifdef PS5_NATIVE_BUILD
                "PS5_NATIVE_BUILD",
#else
                "desktop",
#endif
                join(video_rows).c_str(), join(gfx_rows).c_str());
    return 0;
}
