#ifndef PSX_DEBUG_OVERLAY_H
#define PSX_DEBUG_OVERLAY_H

/* On-screen debug overlay: F3 statistics (frame rate, CPU, GPU, RAM, HD
 * textures and their tracking), F4 object inspector (the topmost textured
 * draw under the mouse, its texture and why it is HD or SD). Off by default;
 * every hook returns at once while both are off. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Emulation thread: hotkeys, mouse (drawable pixels, top-left origin). */
void psx_dbgov_toggle_stats(void);
void psx_dbgov_toggle_inspect(void);
int  psx_dbgov_inspect_active(void);
void psx_dbgov_mouse_motion(int x, int y);
void psx_dbgov_mouse_click(void);
/* Debug server: set both modes (-1 keeps), point at a display-relative guest
 * pixel, read the panel text (lines joined by newlines). */
void psx_dbgov_set_modes(int stats, int inspect, int frozen);
/* F5 with the inspector on: freeze the game on its picture (the host runs
 * psx_dbgov_paused_tick + presents while psx_dbgov_paused()); wheel/Tab steps
 * through the objects under the pointer, a click marks one (texture_marks.txt). */
void psx_dbgov_toggle_pause(void);
int psx_dbgov_paused(void);
void psx_dbgov_cycle(int step);
void psx_dbgov_paused_tick(void);
/* Debug server: pause 0/1 (-1 = keep), cycle steps, mark = toggle the selection. */
void psx_dbgov_set_pause(int pause, int cycle, int mark);
/* Frame of the i-th mark while frozen: 1 drawn, -1 skip (no geometry), 0 past the end. */
int psx_dbgov_mark_rect(int i, int *x, int *y, int *w, int *h);
void psx_dbgov_point_guest(int gx, int gy);
int  psx_dbgov_panel_text(char *out, int cap);
int  psx_dbgov_draws_near(int gx, int gy, char *out, int cap);

/* Emulation thread, renderer facade: textured draws in draw coordinates
 * (before the draw offset). limits = u/v first/last texels. */
int  psx_dbgov_wants_draws(void);
void psx_dbgov_note_draw(const int *xs, const int *ys, int vertices, const int limits[4],
                         uint16_t clut_x, uint16_t clut_y, uint16_t texpage,
                         uint32_t texture_window, int semitransparent);
/* Emulation thread, once per guest frame. */
void psx_dbgov_frame_end(void);

/* Render thread (or the emulation thread without one), every present. */
void psx_dbgov_set_present_geometry(int disp_x, int disp_y, int disp_w, int disp_h,
                                    int lx, int ly, int lw, int lh, int ww, int wh);
void psx_dbgov_render_tick(void);
/* Where draws are matched (also without presents): answers the inspector's
 * pending question and refreshes the tracking summary. */
void psx_dbgov_service(void);
int  psx_dbgov_needs_present(void);
int  psx_dbgov_overlay_image(const uint32_t **pixels, int *w, int *h);
/* Selected object's frame in drawable pixels (top-left origin), colour ARGB. */
int  psx_dbgov_highlight(int *x, int *y, int *w, int *h, uint32_t *argb);

#ifdef __cplusplus
}
#endif

#endif /* PSX_DEBUG_OVERLAY_H */
