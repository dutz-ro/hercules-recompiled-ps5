#include "psx_video_timing.h"

#include <stdlib.h>

uint32_t g_psx_vblank_cycles   = PSX_VBLANK_CYCLES_NTSC;
uint32_t g_psx_hblank_cycles   = PSX_HBLANK_CYCLES_NTSC;
uint32_t g_psx_lines_per_frame = PSX_LINES_PER_FRAME_NTSC;

static int      s_pal;
static int      s_requested_pal;   /* what GP1(08h) selected */
static int      s_force_ntsc = -1; /* -1: read PSX_FORCE_NTSC_TIMING once */
static uint32_t s_generation;

/* NTSC timing for a PAL game ("force NTSC timings" in emulators): the GPU
 * keeps its PAL picture (its own display mode), only the frame period, the
 * HBlank clock and the line count follow NTSC, so a game that steps once per
 * VBlank runs at NTSC speed while the CPU, SPU and CD keep their clocks. */
static int force_ntsc(void) {
    if (s_force_ntsc < 0) {
        const char *e = getenv("PSX_FORCE_NTSC_TIMING");
        s_force_ntsc = (e && *e && *e != '0') ? 1 : 0;
    }
    return s_force_ntsc;
}

static int apply(void) {
    const int pal = s_requested_pal && !force_ntsc();
    if (pal == s_pal)
        return 0;
    s_pal = pal;
    g_psx_vblank_cycles   = pal ? PSX_VBLANK_CYCLES_PAL   : PSX_VBLANK_CYCLES_NTSC;
    g_psx_hblank_cycles   = pal ? PSX_HBLANK_CYCLES_PAL   : PSX_HBLANK_CYCLES_NTSC;
    g_psx_lines_per_frame = pal ? PSX_LINES_PER_FRAME_PAL : PSX_LINES_PER_FRAME_NTSC;
    s_generation++;
    return 1;
}

int psx_video_timing_set_pal(int pal) {
    s_requested_pal = pal ? 1 : 0;
    return apply();
}

int psx_video_timing_force_ntsc(int on) {
    s_force_ntsc = on < 0 ? -1 : on ? 1 : 0;
    return apply();
}

int psx_video_timing_is_pal(void) {
    return s_pal;
}

uint32_t psx_video_timing_generation(void) {
    return s_generation;
}
