/* latency_ring.c — always-on input->photon latency ring.  See latency_ring.h. */

#include "latency_ring.h"
#include "psx_sdl.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define LAT_RING_SIZE 4096   /* power of two; ~68s at 60Hz */

typedef struct {
    uint64_t ts[LAT_STAGE_COUNT];
    uint64_t frame;
} LatSlot;

static LatSlot   s_ring[LAT_RING_SIZE];
static uint64_t  s_head;            /* number of frames begun (head = s_head-1) */
static char      s_backend[16] = "?";
static int       s_present_mode = 1;

static uint64_t qpc(void) { return SDL_GetPerformanceCounter(); }
static double   qpc_freq(void) {
    double f = (double)SDL_GetPerformanceFrequency();
    return f > 0.0 ? f : 1.0;
}

void latency_ring_frame_begin(void) {
    uint64_t idx = s_head % LAT_RING_SIZE;
    LatSlot *s = &s_ring[idx];
    memset(s, 0, sizeof(*s));
    s->frame = s_head;
    s->ts[LAT_INPUT] = qpc();
    s_head++;
}

void latency_ring_mark(LatencyStage stage) {
    if (stage <= LAT_INPUT || stage >= LAT_STAGE_COUNT) return;
    if (s_head == 0) return;                     /* no frame begun yet */
    LatSlot *s = &s_ring[(s_head - 1) % LAT_RING_SIZE];
    s->ts[stage] = qpc();
    if (stage == LAT_SWAP_END) input_trace_swap_end();
}

/* ---- input trace (PSX_INPUT_TRACE=1): one line per touch press ------------
 * Stamps with CLOCK_MONOTONIC (the clock of Android's SurfaceFlinger
 * "--latency" columns, so the swaps can be matched to the frames' real
 * display time): the touch event as SDL queued it, when the runtime handled
 * it, the first pad sample into SIO that carries the press, and the next
 * eight swap ends after that sample. Each stage also in vblank cycles. */
static int s_it_on = -1, s_it_state;      /* 0 idle, 1 touched, 2 sampled */
static uint64_t s_it_t_queued, s_it_t_handled, s_it_t_sampled, s_it_swaps[8];
static int s_it_nswaps;
static uint32_t s_it_cycle, s_it_c_handled, s_it_c_sampled;
static uint16_t s_it_prev_pressed;

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static int it_enabled(void) {
    if (s_it_on < 0) { const char *e = getenv("PSX_INPUT_TRACE"); s_it_on = e && *e == '1'; }
    return s_it_on;
}

void input_trace_touch(uint64_t queued_age_ns) {
    if (!it_enabled() || s_it_state != 0) return;
    s_it_t_handled = mono_ns();
    s_it_t_queued = s_it_t_handled - queued_age_ns;
    s_it_c_handled = s_it_cycle;
    s_it_state = 1;
}

void input_trace_sampled(uint16_t sio_buttons) {
    if (!it_enabled()) return;
    ++s_it_cycle;
    const uint16_t pressed = (uint16_t)~sio_buttons;
    const uint16_t fresh = (uint16_t)(pressed & ~s_it_prev_pressed);
    s_it_prev_pressed = pressed;
    if (s_it_state == 1 && fresh) {
        s_it_t_sampled = mono_ns();
        s_it_c_sampled = s_it_cycle;
        s_it_nswaps = 0;
        s_it_state = 2;
        fprintf(stdout, "input-trace press bits=%04x\n", fresh);
    } else if (s_it_state == 1 && s_it_cycle - s_it_c_handled > 30) {
        s_it_state = 0;                           /* a touch that was no button */
    }
}

void input_trace_swap_end(void) {
    if (!it_enabled() || s_it_state != 2) return;
    s_it_swaps[s_it_nswaps++] = mono_ns();
    if (s_it_nswaps < 8) return;
    fprintf(stdout, "input-trace queued=%llu handled+%.1fms sio+%.1fms (cycles %u) swaps_after_sio_ms",
            (unsigned long long)s_it_t_queued, (s_it_t_handled - s_it_t_queued) / 1e6,
            (s_it_t_sampled - s_it_t_handled) / 1e6, s_it_c_sampled - s_it_c_handled);
    for (int i = 0; i < 8; ++i) fprintf(stdout, " %.1f", (s_it_swaps[i] - s_it_t_sampled) / 1e6);
    fprintf(stdout, " swap_ns");
    for (int i = 0; i < 8; ++i) fprintf(stdout, " %llu", (unsigned long long)s_it_swaps[i]);
    fprintf(stdout, "\n");
    fflush(stdout);
    s_it_state = 0;
}

void latency_ring_restamp_input(void) {
    if (s_head == 0) return;
    s_ring[(s_head - 1) % LAT_RING_SIZE].ts[LAT_INPUT] = qpc();
}

void latency_ring_set_backend(const char *name) {
    if (!name) return;
    strncpy(s_backend, name, sizeof(s_backend) - 1);
    s_backend[sizeof(s_backend) - 1] = '\0';
}

void latency_ring_set_present_mode(int mode) { s_present_mode = mode; }

/* Collect a delta series (in microseconds) over the last `window` completed
 * frames into `out`, returning the count. `a`/`b` are the two stages whose
 * difference forms each sample; `prev_a` true means use stage `a` of the
 * PREVIOUS frame (for frame_period = INPUT[n] - INPUT[n-1]). Only frames whose
 * required stamps are all present contribute. */
static int collect(double *out, int cap, int window,
                   LatencyStage a, LatencyStage b, int prev_a) {
    double inv_us = 1.0e6 / qpc_freq();
    int n = 0;
    if (s_head == 0) return 0;
    uint64_t total = s_head;
    uint64_t take = window > 0 && (uint64_t)window < total ? (uint64_t)window : total;
    uint64_t start = total - take;
    for (uint64_t f = start; f < total && n < cap; f++) {
        const LatSlot *cur = &s_ring[f % LAT_RING_SIZE];
        if (cur->frame != f) continue;            /* evicted/torn */
        uint64_t t_b = cur->ts[b];
        uint64_t t_a;
        if (prev_a) {
            if (f == 0) continue;
            const LatSlot *pv = &s_ring[(f - 1) % LAT_RING_SIZE];
            if (pv->frame != f - 1) continue;
            t_a = pv->ts[a];
        } else {
            t_a = cur->ts[a];
        }
        if (t_a == 0 || t_b == 0 || t_b < t_a) continue;
        out[n++] = (double)(t_b - t_a) * inv_us;
    }
    return n;
}

static int dcmp(const void *p, const void *q) {
    double a = *(const double *)p, b = *(const double *)q;
    return (a > b) - (a < b);
}

/* Append "name":{mean,min,max,p50,p95,n} stats for a delta series to buf. */
static int stat_obj(char *buf, int cap, const char *name,
                    double *vals, int n) {
    double mn = 0, mx = 0, sum = 0, p50 = 0, p95 = 0, mean = 0;
    if (n > 0) {
        qsort(vals, n, sizeof(double), dcmp);
        mn = vals[0]; mx = vals[n - 1];
        for (int i = 0; i < n; i++) sum += vals[i];
        mean = sum / n;
        p50 = vals[(int)(n * 0.50)];
        p95 = vals[n > 1 ? (int)(n * 0.95) : 0];
    }
    return snprintf(buf, cap,
        "\"%s\":{\"mean_us\":%.1f,\"min_us\":%.1f,\"max_us\":%.1f,"
        "\"p50_us\":%.1f,\"p95_us\":%.1f,\"n\":%d}",
        name, mean, mn, mx, p50, p95, n);
}

int latency_ring_summary_json(char *buf, int buf_size, int window) {
    static double tmp[LAT_RING_SIZE];
    if (window <= 0) window = 240;
    int off = 0;
    off += snprintf(buf + off, buf_size - off,
                    "{\"backend\":\"%s\",\"present_mode\":%d,\"frames\":%llu,",
                    s_backend, s_present_mode, (unsigned long long)s_head);

    int n;
    n = collect(tmp, LAT_RING_SIZE, window, LAT_INPUT, LAT_INPUT, 1);
    off += stat_obj(buf + off, buf_size - off, "frame_period", tmp, n);
    off += snprintf(buf + off, buf_size - off, ",");

    n = collect(tmp, LAT_RING_SIZE, window, LAT_INPUT, LAT_SWAP_BEGIN, 0);
    off += stat_obj(buf + off, buf_size - off, "input_to_swap", tmp, n);
    off += snprintf(buf + off, buf_size - off, ",");

    n = collect(tmp, LAT_RING_SIZE, window, LAT_SWAP_BEGIN, LAT_SWAP_END, 0);
    off += stat_obj(buf + off, buf_size - off, "swap_block", tmp, n);
    off += snprintf(buf + off, buf_size - off, ",");

    n = collect(tmp, LAT_RING_SIZE, window, LAT_INPUT, LAT_PACED, 0);
    off += stat_obj(buf + off, buf_size - off, "input_to_paced", tmp, n);

    off += snprintf(buf + off, buf_size - off, "}");
    return off;
}

int latency_ring_dump_json(char *buf, int buf_size, int max_frames) {
    double inv_us = 1.0e6 / qpc_freq();
    if (max_frames <= 0) max_frames = 120;
    int off = 0;
    off += snprintf(buf + off, buf_size - off, "[");
    if (s_head == 0) { off += snprintf(buf + off, buf_size - off, "]"); return off; }
    uint64_t total = s_head;
    uint64_t take = (uint64_t)max_frames < total ? (uint64_t)max_frames : total;
    uint64_t start = total - take;
    uint64_t base = 0;
    int first = 1;
    for (uint64_t f = start; f < total; f++) {
        const LatSlot *s = &s_ring[f % LAT_RING_SIZE];
        if (s->frame != f) continue;
        if (first) { base = s->ts[LAT_INPUT]; first = 0; }
        double ti  = (double)(s->ts[LAT_INPUT]      - base) * inv_us;
        double tp  = s->ts[LAT_PACED]      ? (double)(s->ts[LAT_PACED]      - base) * inv_us : -1;
        double tsb = s->ts[LAT_SWAP_BEGIN] ? (double)(s->ts[LAT_SWAP_BEGIN] - base) * inv_us : -1;
        double tse = s->ts[LAT_SWAP_END]   ? (double)(s->ts[LAT_SWAP_END]   - base) * inv_us : -1;
        off += snprintf(buf + off, buf_size - off,
            "%s{\"f\":%llu,\"input\":%.1f,\"paced\":%.1f,\"swap_begin\":%.1f,\"swap_end\":%.1f}",
            (f == start ? "" : ","), (unsigned long long)s->frame, ti, tp, tsb, tse);
        if (buf_size - off < 128) break;
    }
    off += snprintf(buf + off, buf_size - off, "]");
    return off;
}
