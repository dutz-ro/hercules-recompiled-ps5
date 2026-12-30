#ifndef PSX_TOUCH_PAD_H
#define PSX_TOUCH_PAD_H
/*
 * On-screen touch controls (Android): D-pad, the four face buttons, L1/L2/R1/R2,
 * Select and Start, drawn half-transparent at the screen sides over the
 * letterbox bars. They drive an SDL virtual gamepad, so the runtime sees an
 * ordinary controller (Player 1 picks it like a physical pad). Hidden while a
 * physical gamepad is connected.
 *
 * On by default on Android, off elsewhere; PSX_TOUCH_PAD=0/1 overrides.
 */
#ifdef __cplusplus
extern "C" {
#endif

union SDL_Event;
struct SDL_Renderer;

/* Feed every host event; returns 1 when it was a touch the pad consumed. */
int touch_pad_event(const union SDL_Event *ev);

/* Draw over the composed frame (software / SDL_Renderer present path). */
void touch_pad_draw_sdl(struct SDL_Renderer *renderer);

/* The same picture for other present paths (GL): the vertex count of a
 * triangle list for a w x h output, 0 when nothing is to be drawn. Each
 * vertex is 8 floats: x, y in output pixels (y down), r, g, b, a, and two
 * unused. Valid until the next call. */
int touch_pad_triangles(int w, int h, const float **verts);

/* Haptic tick through the app's activity (Android: a static
 * haptic(int) method, View.performHapticFeedback -- follows the system's
 * touch-feedback setting, needs no permission). No-op elsewhere. */
enum { PSX_HAPTIC_PRESS = 0, PSX_HAPTIC_CONFIRM = 1 };
void psx_android_haptic(int kind);

/* The player's settings, live: show 0/1, size and opacity in percent of the
 * default (100 / 70 = the standard look), mid 1 = buttons at mid height
 * instead of low. At start-up they come from PSX_TOUCH_SHOW, PSX_TOUCH_SIZE,
 * PSX_TOUCH_ALPHA and PSX_TOUCH_POS (low|mid). */
void touch_pad_configure(int show, int size_pct, int alpha_pct, int mid);

/* The touch buttons as PSX pad bits (active-high: bit 14 cross, 4 up ...)
 * for Player 1's pad sample, each at least 50 ms long; 0 when hidden. */
unsigned short touch_pad_psx_buttons(void);

/* 1 when touch_pad_event takes every finger event (on and shown). */
int touch_pad_takes_touches(void);

#ifdef __cplusplus
}
#endif
#endif /* PSX_TOUCH_PAD_H */
