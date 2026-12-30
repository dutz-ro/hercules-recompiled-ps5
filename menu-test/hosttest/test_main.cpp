// Host harness for the real in-game menu hooks from hl_launcher.cpp.
// Compiles on the PC with SDL/runtime stubs; drives the actual pad tick and
// captures the actual pixels returned by hook_image().
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "psx_game_launcher.h"
#include "psx_game_menu.h"

#ifdef MOCK_CHEATS
#include "herc_cheats.h"
static int g_cheat_on[HERC_CHEAT_COUNT];
static int g_cheat_set_calls, g_cheat_grant_calls;
static int g_cheat_available[HERC_CHEAT_COUNT] = {1, 1, 1, 1, 1, 1, 1};
extern "C" int herc_cheats_available(int id) { return id >= 0 && id < HERC_CHEAT_COUNT ? g_cheat_available[id] : 0; }
extern "C" int herc_cheats_enabled(int id) {
    if (id == HERC_CHEAT_ENERGY) return g_cheat_on[HERC_CHEAT_UNLIMITED_ENERGY] && g_cheat_on[HERC_CHEAT_INFINITE_HEALTH];
    return id >= 0 && id < HERC_CHEAT_COUNT ? g_cheat_on[id] : 0;
}
extern "C" int herc_cheats_set(int id, int on) {
    g_cheat_set_calls++;
    if (id < 0 || id >= HERC_CHEAT_COUNT || !g_cheat_available[id]) return 0;
    if (id == HERC_CHEAT_ENERGY) {
        g_cheat_on[HERC_CHEAT_UNLIMITED_ENERGY] = on ? 1 : 0;
        g_cheat_on[HERC_CHEAT_INFINITE_HEALTH] = on ? 1 : 0;
    } else g_cheat_on[id] = on ? 1 : 0;
    return 1;
}
extern "C" int herc_cheats_grant(int id) {
    g_cheat_grant_calls++;
    if (id < 0 || id >= HERC_CHEAT_COUNT || !g_cheat_available[id]) return 0;
    if (id == HERC_CHEAT_ENERGY) {
        g_cheat_on[HERC_CHEAT_UNLIMITED_ENERGY] = 1; g_cheat_on[HERC_CHEAT_INFINITE_HEALTH] = 1;
    } else g_cheat_on[id] = 1;
    return 1;
}
#endif

static const PsxGameMenuHooks* g_menu = nullptr;
static std::string g_fix_storage = getenv("HERC_TEST_HOME") ? getenv("HERC_TEST_HOME") : "work-test/menu-host/fixture";
static const char* g_fix = g_fix_storage.c_str();
static uint32_t g_buttons = 0;
static int g_live_target = -99;
static int g_win_w = 1280, g_win_h = 960;
static int g_quit_called = 0;
static std::string g_osd;

extern "C" void psx_game_launcher_register(PsxGameLauncherFn) {}
extern "C" void psx_game_menu_register(const PsxGameMenuHooks* hooks) { g_menu = hooks; }
extern "C" void hercules_level_select_set_live(int level) { g_live_target = level; }

extern "C" {
void psx_host_window_size(int* w, int* h) { if (w) *w = g_win_w; if (h) *h = g_win_h; }
uint32_t psx_host_p1_buttons(void) { return g_buttons; }
void psx_host_osd(const char* msg, int) { g_osd = msg ? msg : ""; }
void psx_host_quit(void) { g_quit_called++; }
int psx_host_save_state(int) { return 1; }
int psx_host_load_state(int) { return 1; }
void psx_host_set_scanlines(int, float) {}
void psx_host_set_crt(int, float, float) {}
void psx_host_set_screen_kind(int) {}
void psx_host_set_texture_filter(int) {}
int psx_host_set_display_aspect(int, int) { return 1; }
void psx_host_set_fullscreen(int) {}
int psx_host_get_fullscreen(void) { return 0; }
void psx_host_set_volume(int) {}
int psx_host_get_volume(void) { return 100; }
static std::string g_hd_pack;
int psx_host_set_hd_pack(const char* p) { g_hd_pack = p ? p : ""; printf("set_hd_pack=%s\n", g_hd_pack.c_str()); return 1; }
void psx_host_set_perspective(int) {}
void psx_host_set_geometry(int) {}
const char* psx_keybinds_button_name(int b) {
    static const char* names[] = {"UP","DOWN","LEFT","RIGHT","CROSS","CIRCLE","SQUARE","TRIANGLE",
        "L1","R1","L2","R2","L3","R3","START","SELECT"};
    return b >= 0 && b < 16 ? names[b] : "?";
}
SDL_Scancode psx_keybinds_get_button(int, int b) {
    static const SDL_Scancode sc[] = {SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT,
        SDL_SCANCODE_RIGHT, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_Z, SDL_SCANCODE_S,
        SDL_SCANCODE_Q, SDL_SCANCODE_E, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_UNKNOWN,
        SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_RETURN, SDL_SCANCODE_RSHIFT};
    return b >= 0 && b < 16 ? sc[b] : SDL_SCANCODE_UNKNOWN;
}
void psx_keybinds_set_button(int, int, SDL_Scancode) {}
void psx_keybinds_set_button_alt(int, int, SDL_Scancode) {}
void psx_keybinds_reset_player(int) {}
void psx_keybinds_save(void) {}
void psx_android_haptic(int) {}
unsigned short touch_pad_psx_buttons(void) { return 0; }
void touch_pad_configure(int, int, int, int) {}
}

static uint64_t g_ms = 1000;
extern "C" {
Uint64 SDL_GetTicks(void) { return g_ms; }
Uint64 SDL_GetTicksNS(void) { return g_ms * 1000000ull; }
const char* SDL_GetBasePath(void) { return g_fix; }
const char* SDL_getenv(const char* name) { return getenv(name); }
const char* SDL_GetScancodeName(SDL_Scancode) { return "KEY"; }
bool SDL_GetWindowSizeInPixels(SDL_Window*, int* w, int* h) { if (w) *w = g_win_w; if (h) *h = g_win_h; return true; }
}

static void tick(uint32_t buttons) {
    g_buttons = buttons;
    g_ms += 16;
    if (g_menu && g_menu->tick) g_menu->tick((uint32_t)g_ms);
}
static void press(uint32_t buttons) { tick(buttons); tick(0); }

static void save_image(const char* path) {
    const uint32_t* px = nullptr; int w = 0, h = 0;
    if (!g_menu->image(&px, &w, &h) || !px) { printf("NO IMAGE %s\n", path); return; }
    FILE* f = fopen(path, "wb");
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> rgb((size_t)w * h * 3);
    for (int i = 0; i < w * h; ++i) {
        uint32_t p = px[i];
        rgb[(size_t)i * 3 + 0] = (p >> 16) & 255;
        rgb[(size_t)i * 3 + 1] = (p >> 8) & 255;
        rgb[(size_t)i * 3 + 2] = p & 255;
    }
    fwrite(rgb.data(), 1, rgb.size(), f);
    fclose(f);
    { // straight-alpha ARGB8888 pixels for the Vulkan overlay blend test
        std::string ap = std::string(path);
        const size_t dot = ap.rfind('.');
        if (dot != std::string::npos) ap = ap.substr(0, dot) + ".argb";
        FILE* af = fopen(ap.c_str(), "wb");
        if (af) {
            const uint32_t hdr[2] = {(uint32_t)w, (uint32_t)h};
            fwrite(hdr, sizeof hdr, 1, af);
            fwrite(px, 4, (size_t)w * h, af);
            fclose(af);
        }
    }
    int nonzero = 0;
    for (uint32_t p : std::vector<uint32_t>(px, px + (size_t)w * h)) nonzero += (p & 0xFFFFFF) != 0;
    printf("image %s %dx%d nonzero=%d\n", path, w, h, nonzero);
}
static std::string read_file(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb"); if (!f) return {};
    std::string s; char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f); return s;
}

#define B_BACK   (1u << SDL_GAMEPAD_BUTTON_BACK)
#define B_START  (1u << SDL_GAMEPAD_BUTTON_START)
#define B_UP     (1u << SDL_GAMEPAD_BUTTON_DPAD_UP)
#define B_DOWN   (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN)
#define B_LEFT   (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT)
#define B_RIGHT  (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT)
#define B_OK     (1u << SDL_GAMEPAD_BUTTON_SOUTH)
#define B_EAST   (1u << SDL_GAMEPAD_BUTTON_EAST)

int main(int argc, char** argv) {
    const char* outdir = argc > 1 ? argv[1] : "work-test/menu-host/out";
    if (!g_menu) { printf("menu hooks not registered\n"); return 2; }
    tick(0);
    if (g_menu->open) g_menu->open();
    if (!g_menu->is_open || !g_menu->is_open()) { printf("menu did not open (disc art missing?)\n"); return 3; }
    tick(0);
    save_image((std::string(outdir) + "/01_pause.ppm").c_str());

    // PAUSE: 1 Resume, 2 Save, 3 Load, 4 Options, 5 Level Select, 6 Cheats, 7 Quit.
    for (int i = 0; i < 4; ++i) press(B_DOWN);
    press(B_OK);                 // open Level Select
    save_image((std::string(outdir) + "/02_levels.ppm").c_str());
    // Select row 3 = 3rd level choice (index 2: value "3", THE CENTAUR'S FOREST).
    press(B_DOWN); press(B_DOWN);
    press(B_OK);
    printf("after level pick live_target=%d\n", g_live_target);
    save_image((std::string(outdir) + "/03_levels_picked.ppm").c_str());
    const std::string st = read_file(std::string(g_fix) + "/mods/state.toml");
    printf("state.toml level-select:\n");
    FILE* sf = fopen((std::string(g_fix) + "/mods/state.toml").c_str(), "rb");
    if (sf) {
        char line[512];
        bool in_ls = false;
        while (fgets(line, sizeof line, sf)) {
            if (strstr(line, "hercules.level-select")) in_ls = true;
            if (in_ls) printf("  %s", line);
            if (in_ls && strstr(line, "level = ")) { in_ls = false; }
        }
        fclose(sf);
    }
    const std::string li = read_file(std::string(g_fix) + "/launcher.ini");
    printf("launcher.ini start_level line: %s\n",
           li.find("start_level = 3") != std::string::npos ? "start_level = 3" : "MISSING");

    // Back (Circle) returns to PAUSE row 5 (Level Select), one Down reaches Cheats.
    press(B_EAST);
    press(B_DOWN);
    press(B_OK);                 // open Cheats
    save_image((std::string(outdir) + "/04_cheats.ppm").c_str());
#ifdef MOCK_CHEATS
    // Rows: 1 HELMET, 2 UNLIMITED ENERGY, 3 INFINITE HEALTH, 4 LIVES,
    // 5 LETTERS, 6 COINS.  Toggle the three independent toggles, then queue
    // the two one-shot grants.
    press(B_OK);                 // row 1 Helmet ON
    press(B_DOWN); press(B_OK);  // row 2 Unlimited Energy ON
    press(B_DOWN); press(B_OK);  // row 3 Infinite Health ON
    press(B_DOWN); press(B_DOWN); press(B_OK); // row 5 Letters grant
    press(B_DOWN); press(B_OK);  // row 6 Coins grant
    save_image((std::string(outdir) + "/05_cheats_queued.ppm").c_str());
    // Simulate the backend consuming the two queued one-shot grants.
    g_cheat_on[HERC_CHEAT_LETTERS] = 0; g_cheat_on[HERC_CHEAT_COINS] = 0;
    tick(0);
    save_image((std::string(outdir) + "/06_cheats_granted.ppm").c_str());
    printf("mock cheats on: helmet=%d unlimited_energy=%d infinite_health=%d lives=%d letters=%d coins=%d legacy_energy=%d calls set=%d grant=%d\n",
           g_cheat_on[HERC_CHEAT_HELMET], g_cheat_on[HERC_CHEAT_UNLIMITED_ENERGY],
           g_cheat_on[HERC_CHEAT_INFINITE_HEALTH], g_cheat_on[HERC_CHEAT_LIVES],
           g_cheat_on[HERC_CHEAT_LETTERS], g_cheat_on[HERC_CHEAT_COINS],
           herc_cheats_enabled(HERC_CHEAT_ENERGY), g_cheat_set_calls, g_cheat_grant_calls);
    // back to PAUSE
    press(B_EAST);
#else
    press(B_EAST);
#endif
    // Back on PAUSE closes the menu.
    press(B_EAST);
    printf("menu open after final back: %d\n", g_menu->is_open ? g_menu->is_open() : -1);
    printf("osd: %s\n", g_osd.c_str());
    if (getenv("HERC_TEST_GFX")) {
        if (g_menu->open) g_menu->open();
        tick(0);
        for (int i = 0; i < 3; ++i) press(B_DOWN);
        press(B_OK);                     // Options -> gfx page
        save_image((std::string(outdir) + "/07_gfx.ppm").c_str());
        press(B_LEFT);                   // hero_style redraw -> hd (full pack base)
        save_image((std::string(outdir) + "/08_gfx_hd.ppm").c_str());
        press(B_LEFT);                   // hero_style hd -> original (skip sprites)
        save_image((std::string(outdir) + "/09_gfx_orig.ppm").c_str());
        press(B_DOWN); press(B_OK);      // hd_levels off
        save_image((std::string(outdir) + "/10_gfx_hud.ppm").c_str());
        press(B_DOWN); press(B_OK);      // hd_hud off -> no parts, pack off
        printf("after gfx toggles set_hd_pack=%s\n", g_hd_pack.c_str());
    }
    return 0;
}
