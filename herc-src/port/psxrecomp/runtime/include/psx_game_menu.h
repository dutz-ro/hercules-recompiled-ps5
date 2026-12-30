#pragma once
/* A title's own in-game menu (options, help), drawn and run by the game.
 *
 * The title registers hooks (usually from a static constructor). The host
 * opens it on Esc or Select+Start, freezes the guest like the save-state
 * menu, sends keys to it and composites its image over the held frame, full
 * window, until it closes. While Select is held, Start stays away from the
 * guest so the chord does not also open the game's own pause screen.
 *
 * psx_host_* change presentation settings live (no restart) for such a menu.
 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PsxGameMenuHooks {
    void (*open)(void);
    int  (*is_open)(void);
    /* SDL keycode / scancode / modifiers of a key press while open */
    void (*key)(int keycode, int scancode, int mod, int repeat);
    /* once per host loop while open (pad navigation, animation) */
    void (*tick)(uint32_t now_ms);
    /* 0xAARRGGBB image stretched over the whole window; 0 = nothing */
    int  (*image)(const uint32_t **pixels, int *w, int *h);
    /* optional: a finger on the touch screen while open, x/y as 0..1 of the
     * window (= of the image); phase 0 down, 1 move, 2 up. NULL: the touch
     * controls drive the menu like a pad instead. */
    void (*touch)(float x, float y, int phase);
    /* optional: leave the game for the launcher (what the menu's own "quit"
     * does); used by psx_mod_request_return_to_launcher. NULL: psx_host_quit. */
    void (*leave_game)(void);
    /* optional: a small hint over the running game while the menu is CLOSED
     * (e.g. how to open it, during the game's own pause screen); same image
     * format as image, transparent where nothing is drawn; 0 = nothing. */
    int  (*hint_image)(const uint32_t **pixels, int *w, int *h);
} PsxGameMenuHooks;

void psx_game_menu_register(const PsxGameMenuHooks *hooks);

/* host side, for the menu */
int      psx_game_menu_overlay_image(const uint32_t **pixels, int *w, int *h);
int      psx_game_menu_hint_image(const uint32_t **pixels, int *w, int *h);   /* menu closed */
int      psx_game_menu_visible(void);                   /* 1 while the menu is open */
void     psx_host_window_size(int *w, int *h);         /* drawable pixels */
uint32_t psx_host_p1_buttons(void);                     /* SDL gamepad button mask, P1 */
void     psx_host_osd(const char *message, int ms);
void     psx_host_quit(void);                            /* leave the game */
int      psx_host_save_state(int slot);                  /* 0..11, staged; 1 = ok */
int      psx_host_load_state(int slot);

void psx_host_set_scanlines(int on, float strength);
void psx_host_set_crt(int on, float mask, float bloom);
void psx_host_set_screen_kind(int kind);                 /* 0 raw 1 crt 2 composite 3 trinitron */
void psx_host_set_texture_filter(int mode);              /* 0 nearest 1 bilinear 3 xbr */
int  psx_host_set_display_aspect(int num, int den);      /* 16:9 native-wide or 4:3 */
void psx_host_set_fullscreen(int mode);                  /* 0 window 1 borderless 2 exclusive */
int  psx_host_get_fullscreen(void);
void psx_host_set_volume(int percent);
int  psx_host_get_volume(void);
int  psx_host_set_hd_pack(const char *root);             /* NULL/"" = off */
void psx_host_set_perspective(int on);
void psx_host_set_geometry(int on);

#ifdef __cplusplus
}
#endif
