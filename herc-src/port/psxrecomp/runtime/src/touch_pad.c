/*
 * touch_pad.c -- on-screen touch controls driving an SDL virtual gamepad.
 * See touch_pad.h.
 *
 * Layout in units of the screen height h (landscape): the D-pad sits in the
 * left letterbox bar, the face buttons mirror it on the right, shoulder
 * buttons and Select/Start above them. On a 20:9 phone the 4:3 picture leaves
 * ~0.45 h per side, so nothing covers the game; narrower screens overlap it
 * half-transparently. Each finger is tracked on its own: a D-pad finger
 * steers by angle (8 directions) and may slide; a button finger presses
 * whatever button it is over, so sliding between face buttons works.
 */
#include "touch_pad.h"

#if defined(PSX_SDL3) && !defined(PSX_SDL_NO_RENDER)

#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "host_osd.h"

#if defined(__ANDROID__)
#include <jni.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum {
    TP_UP, TP_DOWN, TP_LEFT, TP_RIGHT,
    TP_CROSS, TP_CIRCLE, TP_SQUARE, TP_TRIANGLE,
    TP_L1, TP_R1, TP_L2, TP_R2, TP_SELECT, TP_START,
    TP_COUNT
};
#define TP_DPAD   100   /* finger owns the D-pad */
#define TP_NONE   (-1)
#define MAX_FINGERS 10

typedef struct { float x, y, r; } Disc;       /* centre and radius, pixels */
typedef struct { float x, y, w, h; } Box;

typedef struct {
    float W, H;                  /* output size the layout was made for */
    Disc dpad;                   /* r = half the cross size */
    Disc face[4];                /* cross, circle, square, triangle */
    Box  shoulder[4];            /* L1, R1, L2, R2 */
    Box  meta[2];                /* select, start */
} Layout;

static int       s_enabled = -1;
static int       s_show = 1;          /* drawn and taking touches */
static float     s_scale = 1.0f;      /* button size, 1 = standard */
static float     s_alpha = 1.0f;      /* opacity factor, 1 = standard (70 %) */
static int       s_mid = 0;           /* buttons at mid height */
static int       s_config_read;
static int       s_ready;
static SDL_Joystick* s_joy;
static SDL_JoystickID s_joy_id;
static Layout    s_lay;
static struct { SDL_FingerID id; int on; int what; float x, y; } s_fingers[MAX_FINGERS];
static uint32_t  s_pressed;      /* bit per TP_* */

void psx_android_haptic(int kind)
{
#if defined(__ANDROID__)
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass cls = (*env)->GetObjectClass(env, act);
    jmethodID m = cls ? (*env)->GetStaticMethodID(env, cls, "haptic", "(I)V") : NULL;
    if (m) (*env)->CallStaticVoidMethod(env, cls, m, (jint)kind);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
#else
    (void)kind;
#endif
}

static void push_state(uint32_t pressed);

static int enabled(void)
{
    if (s_enabled < 0) {
        const char* e = SDL_getenv("PSX_TOUCH_PAD");
#if defined(__ANDROID__)
        s_enabled = !(e && *e == '0');
#else
        s_enabled = e && *e && *e != '0';
#endif
    }
    return s_enabled;
}

static void read_config(void)
{
    if (s_config_read) return;
    s_config_read = 1;
    const char* e;
    if ((e = SDL_getenv("PSX_TOUCH_SHOW")) && *e) s_show = *e != '0';
    if ((e = SDL_getenv("PSX_TOUCH_SIZE")) && *e) s_scale = SDL_clamp(SDL_atoi(e), 50, 200) / 100.0f;
    if ((e = SDL_getenv("PSX_TOUCH_ALPHA")) && *e) s_alpha = SDL_clamp(SDL_atoi(e), 10, 140) / 70.0f;
    if ((e = SDL_getenv("PSX_TOUCH_POS")) && *e) s_mid = SDL_strcmp(e, "mid") == 0;
}

void touch_pad_configure(int show, int size_pct, int alpha_pct, int mid)
{
    s_config_read = 1;
    s_show = show != 0;
    s_scale = SDL_clamp(size_pct, 50, 200) / 100.0f;
    s_alpha = SDL_clamp(alpha_pct, 10, 140) / 70.0f;
    s_mid = mid != 0;
    s_lay.W = 0;                                      /* lay out again */
    if (!s_show) { memset(s_fingers, 0, sizeof s_fingers); push_state(0); }
}

static void make_layout(float W, float H)
{
    const float h = H;
    Layout* L = &s_lay;
    L->W = W; L->H = H;
    const float k = s_scale;
    const float rad = 0.19f * h * k;
    float cy = (s_mid ? 0.50f : 0.64f) * h;           /* D-pad / face centre height */
    cy = SDL_min(cy, h - 1.25f * rad);                /* bigger buttons stay on screen */
    L->dpad = (Disc){ SDL_max(0.24f * h, 1.15f * rad + 0.02f * h), cy, rad };
    const float d = 0.125f * h * k, br = 0.068f * h * k;
    const float fx = W - SDL_max(0.24f * h, d + 1.45f * br + 0.02f * h);
    L->face[0] = (Disc){ fx,     cy + d, br };       /* cross: bottom */
    L->face[1] = (Disc){ fx + d, cy,     br };       /* circle: right */
    L->face[2] = (Disc){ fx - d, cy,     br };       /* square: left */
    L->face[3] = (Disc){ fx,     cy - d, br };       /* triangle: top */
    const float sw = 0.17f * h * k, sh = 0.085f * h * k, sy = 0.06f * h;
    L->shoulder[0] = (Box){ 0.05f * h,          sy, sw, sh };          /* L1 */
    L->shoulder[1] = (Box){ W - 0.05f * h - sw, sy, sw, sh };          /* R1 */
    L->shoulder[2] = (Box){ 0.05f * h,          sy + sh + 0.03f * h, sw, sh };   /* L2 */
    L->shoulder[3] = (Box){ W - 0.05f * h - sw, sy + sh + 0.03f * h, sw, sh };   /* R2 */
    /* Select / Start between the shoulder buttons and the D-pad / face
     * buttons when they fit there; with big buttons there is no room, so
     * they move beside the clusters (towards the picture) instead of under
     * the triangle. */
    const float mw = 0.15f * h * k, mh = 0.065f * h * k, gap = 0.02f * h;
    const float below_shoulders = sy + 2 * sh + 0.03f * h + gap;
    const float face_top = cy - d - 1.45f * br, dpad_top = cy - 1.12f * rad;
    const float my = below_shoulders;
    if (my + mh + gap <= SDL_min(face_top, dpad_top)) {
        L->meta[0] = (Box){ L->dpad.x - mw / 2, my, mw, mh };           /* select */
        L->meta[1] = (Box){ fx - mw / 2,        my, mw, mh };           /* start */
    } else {
        const float side_y = cy - d - mh / 2;                           /* level with the triangle */
        L->meta[0] = (Box){ L->dpad.x + 1.12f * rad + gap, side_y, mw, mh };
        L->meta[1] = (Box){ fx - d - 1.45f * br - gap - mw, side_y, mw, mh };
    }
}

static int physical_gamepad_present(void)
{
    int n = 0, found = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; ++i)
        if (ids[i] != s_joy_id) { found = 1; break; }
    SDL_free(ids);
    return found;
}

static void ensure_ready(void)
{
    if (s_ready) return;
    s_ready = 1;
    /* Taps are controls, not mouse clicks. */
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Touch controls";
    s_joy_id = SDL_AttachVirtualJoystick(&desc);
    if (s_joy_id) s_joy = SDL_OpenJoystick(s_joy_id);
    if (!s_joy) { SDL_Log("touch_pad: no virtual gamepad: %s", SDL_GetError()); return; }
    /* Trigger axes rest at the minimum: a raw 0 reads as half pressed. */
    SDL_SetJoystickVirtualAxis(s_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(s_joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
}

/* When each button was last pressed (SDL ticks, ms): a tap shorter than
 * TP_MIN_HOLD_MS still reaches the game (touch_pad_psx_buttons). Hercules
 * reads its pad every second vblank; a tap whose down and up fall between two
 * reads (measured: adb taps under ~40 ms) was lost. */
#define TP_MIN_HOLD_MS 50
static Uint64 s_down_ms[TP_COUNT];

static void push_state(uint32_t pressed)
{
    if (pressed & ~s_pressed) psx_android_haptic(PSX_HAPTIC_PRESS);   /* a new press: tick */
    const Uint64 now = SDL_GetTicks();
    for (int b = 0; b < TP_COUNT; ++b)
        if ((pressed & ~s_pressed) >> b & 1) s_down_ms[b] = now;
    if (pressed == s_pressed || !s_joy) { s_pressed = pressed; return; }
    s_pressed = pressed;
    static const struct { int tp, button; } map[] = {
        {TP_UP, SDL_GAMEPAD_BUTTON_DPAD_UP}, {TP_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {TP_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {TP_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
        {TP_CROSS, SDL_GAMEPAD_BUTTON_SOUTH}, {TP_CIRCLE, SDL_GAMEPAD_BUTTON_EAST},
        {TP_SQUARE, SDL_GAMEPAD_BUTTON_WEST}, {TP_TRIANGLE, SDL_GAMEPAD_BUTTON_NORTH},
        {TP_L1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {TP_R1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
        {TP_SELECT, SDL_GAMEPAD_BUTTON_BACK}, {TP_START, SDL_GAMEPAD_BUTTON_START},
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i)
        SDL_SetJoystickVirtualButton(s_joy, map[i].button, (pressed >> map[i].tp) & 1);
    SDL_SetJoystickVirtualAxis(s_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
                               (pressed >> TP_L2) & 1 ? SDL_JOYSTICK_AXIS_MAX : SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(s_joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                               (pressed >> TP_R2) & 1 ? SDL_JOYSTICK_AXIS_MAX : SDL_JOYSTICK_AXIS_MIN);
}

static int in_box(const Box* b, float x, float y, float pad)
{
    return x >= b->x - pad && x < b->x + b->w + pad && y >= b->y - pad && y < b->y + b->h + pad;
}

/* What a finger at (x, y) presses: TP_DPAD, a button bit, or TP_NONE. */
static int hit(float x, float y)
{
    const Layout* L = &s_lay;
    const float dx = x - L->dpad.x, dy = y - L->dpad.y;
    if (dx * dx + dy * dy <= (1.35f * L->dpad.r) * (1.35f * L->dpad.r)) return TP_DPAD;
    int best = TP_NONE;
    float bd = 1e30f;
    for (int i = 0; i < 4; ++i) {                     /* nearest face button in reach */
        const float ex = x - L->face[i].x, ey = y - L->face[i].y, d2 = ex * ex + ey * ey;
        const float reach = 1.45f * L->face[i].r;
        if (d2 <= reach * reach && d2 < bd) { bd = d2; best = TP_CROSS + i; }
    }
    if (best != TP_NONE) return best;
    const float pad = 0.02f * L->H;
    for (int i = 0; i < 4; ++i) if (in_box(&L->shoulder[i], x, y, pad)) return TP_L1 + i;
    for (int i = 0; i < 2; ++i) if (in_box(&L->meta[i], x, y, pad)) return TP_SELECT + i;
    return TP_NONE;
}

/* D-pad bits for a finger at (x, y): 8 sectors, small dead zone. */
static uint32_t dpad_bits(float x, float y)
{
    const float dx = x - s_lay.dpad.x, dy = y - s_lay.dpad.y;
    if (dx * dx + dy * dy < (0.22f * s_lay.dpad.r) * (0.22f * s_lay.dpad.r)) return 0;
    const float a = atan2f(dy, dx);                   /* 0 = right, +pi/2 = down */
    const int s = ((int)floorf((a + (float)M_PI) / ((float)M_PI / 4) + 0.5f)) & 7;
    /* sector 0 = left, then clockwise: up-left, up, up-right, right, ... */
    static const uint32_t bits[8] = {
        1u << TP_LEFT, (1u << TP_LEFT) | (1u << TP_UP), 1u << TP_UP, (1u << TP_UP) | (1u << TP_RIGHT),
        1u << TP_RIGHT, (1u << TP_RIGHT) | (1u << TP_DOWN), 1u << TP_DOWN, (1u << TP_DOWN) | (1u << TP_LEFT),
    };
    return bits[s];
}

static uint32_t collect(void)
{
    uint32_t p = 0;
    for (int i = 0; i < MAX_FINGERS; ++i) {
        if (!s_fingers[i].on) continue;
        if (s_fingers[i].what == TP_DPAD) p |= dpad_bits(s_fingers[i].x, s_fingers[i].y);
        else if (s_fingers[i].what != TP_NONE) p |= 1u << s_fingers[i].what;
    }
    return p;
}

int touch_pad_event(const union SDL_Event* ev)
{
    if (!enabled()) return 0;
    read_config();
    if (!s_show) return 0;
    const Uint32 t = ev->type;
    if (t != SDL_EVENT_FINGER_DOWN && t != SDL_EVENT_FINGER_MOTION && t != SDL_EVENT_FINGER_UP &&
        t != SDL_EVENT_FINGER_CANCELED)
        return 0;
    ensure_ready();
    int pw = 0, ph = 0;
    SDL_Window* w = SDL_GetWindowFromID(ev->tfinger.windowID);
    if (w) SDL_GetWindowSizeInPixels(w, &pw, &ph);
    if (pw <= 0 || ph <= 0) return 1;
    if (s_lay.W != (float)pw || s_lay.H != (float)ph) make_layout((float)pw, (float)ph);
    const float x = ev->tfinger.x * (float)pw, y = ev->tfinger.y * (float)ph;
    int slot = -1, free_slot = -1;
    for (int i = 0; i < MAX_FINGERS; ++i) {
        if (s_fingers[i].on && s_fingers[i].id == ev->tfinger.fingerID) slot = i;
        else if (!s_fingers[i].on && free_slot < 0) free_slot = i;
    }
    if (t == SDL_EVENT_FINGER_DOWN) {
        if (slot < 0) slot = free_slot;
        if (slot < 0) return 1;
        s_fingers[slot].on = 1;
        s_fingers[slot].id = ev->tfinger.fingerID;
        s_fingers[slot].what = hit(x, y);
        SDL_Log("touch_pad: finger down at %.0f,%.0f of %dx%d -> %d", x, y, pw, ph, s_fingers[slot].what);
    } else if (slot < 0) {
        return 1;
    } else if (t == SDL_EVENT_FINGER_MOTION) {
        if (s_fingers[slot].what != TP_DPAD) {        /* slide between buttons */
            const int now = hit(x, y);
            s_fingers[slot].what = now == TP_DPAD ? TP_NONE : now;
        }
    } else {
        s_fingers[slot].on = 0;
    }
    s_fingers[slot].x = x;
    s_fingers[slot].y = y;
    push_state(collect());
    return 1;
}

/* ------------------------------------------------------------- drawing */

/* Everything is built as one list of coloured triangles in output pixels
 * (y down), so the SDL_Renderer path and the GL present path look the same. */
enum { TP_MAX_VERTS = 16384 };
static SDL_Vertex s_v[TP_MAX_VERTS];
static int        s_nv;

static void tri(float x0, float y0, float x1, float y1, float x2, float y2, SDL_FColor c)
{
    if (s_nv + 3 > TP_MAX_VERTS) return;
    SDL_Vertex* v = &s_v[s_nv];
    v[0] = (SDL_Vertex){{x0, y0}, c, {0, 0}};
    v[1] = (SDL_Vertex){{x1, y1}, c, {0, 0}};
    v[2] = (SDL_Vertex){{x2, y2}, c, {0, 0}};
    s_nv += 3;
}

/* corners in order a, b, d, c (a strip: a-b on one side, c-d on the other) */
static void quad(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy, SDL_FColor c)
{
    tri(ax, ay, bx, by, cx, cy, c);
    tri(cx, cy, bx, by, dx, dy, c);
}

static void fill_disc(float cx, float cy, float rad, SDL_FColor c)
{
    enum { N = 40 };
    for (int i = 0; i < N; ++i) {
        const float a0 = (float)i * 2.0f * (float)M_PI / N, a1 = (float)(i + 1) * 2.0f * (float)M_PI / N;
        tri(cx, cy, cx + rad * cosf(a0), cy + rad * sinf(a0), cx + rad * cosf(a1), cy + rad * sinf(a1), c);
    }
}

static void ring(float cx, float cy, float rad, float width, SDL_FColor c)
{
    enum { N = 40 };
    const float ri = rad - width;
    for (int i = 0; i < N; ++i) {
        const float a0 = (float)i * 2.0f * (float)M_PI / N, a1 = (float)(i + 1) * 2.0f * (float)M_PI / N;
        const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
        quad(cx + rad * c0, cy + rad * s0, cx + ri * c0, cy + ri * s0,
             cx + rad * c1, cy + rad * s1, cx + ri * c1, cy + ri * s1, c);
    }
}

static void thick_line(float x0, float y0, float x1, float y1, float w, SDL_FColor c)
{
    const float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    if (len <= 0) return;
    const float nx = -dy / len * w / 2, ny = dx / len * w / 2;
    quad(x0 + nx, y0 + ny, x0 - nx, y0 - ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, c);
}

static void rect(float x, float y, float w, float h, SDL_FColor c)
{
    quad(x, y, x, y + h, x + w, y, x + w, y + h, c);
}

static void fill_box(const Box* b, SDL_FColor c) { rect(b->x, b->y, b->w, b->h, c); }

/* Centred label in the OSD's 8x8 font. */
static void label(const char* s, float cx, float cy, float px, SDL_FColor c)
{
    const int n = (int)strlen(s);
    float x = cx - n * 8 * px / 2, y = cy - 8 * px / 2;
    for (int k = 0; k < n; ++k, x += 8 * px) {
        const uint8_t* g = host_osd_glyph((unsigned char)s[k]);
        if (!g) continue;
        for (int row = 0; row < 8; ++row)
            for (int col = 0; col < 8; ++col)
                if (g[row] & (1u << col)) rect(x + col * px, y + row * px, px, px, c);
    }
}

extern int psx_game_menu_visible(void);   /* main.cpp: the title's in-game menu is open */

/* The pad's triangles for a W x H output; 0 when nothing is to be drawn. */
static int build(int W, int H)
{
    s_nv = 0;
    if (!enabled()) return 0;
    read_config();
    if (!s_show) return 0;
    if (psx_game_menu_visible()) {                    /* the menu is tapped directly */
        if (s_pressed) push_state(0);
        memset(s_fingers, 0, sizeof s_fingers);
        return 0;
    }
    ensure_ready();
    if (physical_gamepad_present()) {                 /* a real pad takes over */
        if (s_pressed) push_state(0);
        memset(s_fingers, 0, sizeof s_fingers);
        return 0;
    }
    if (W <= 0 || H <= 0) return 0;
    if (s_lay.W != (float)W || s_lay.H != (float)H) make_layout((float)W, (float)H);
    const Layout* L = &s_lay;
    const float A = s_alpha;
    const SDL_FColor base = {1, 1, 1, SDL_min(0.16f * A, 0.6f)}, edge = {1, 1, 1, SDL_min(0.38f * A, 0.9f)},
                     hot = {1, 1, 1, SDL_min(0.42f * A + 0.1f, 0.85f)};
    const float u = (float)H / 100.0f;              /* 1 % of the height */
    /* D-pad: a cross, the pressed arms brighter */
    const float a = L->dpad.r, t = 0.36f * L->dpad.r;
    const Box arms[4] = {
        { L->dpad.x - t / 2, L->dpad.y - a, t, a - t / 2 },          /* up */
        { L->dpad.x - t / 2, L->dpad.y + t / 2, t, a - t / 2 },      /* down */
        { L->dpad.x - a, L->dpad.y - t / 2, a - t / 2, t },          /* left */
        { L->dpad.x + t / 2, L->dpad.y - t / 2, a - t / 2, t },      /* right */
    };
    const Box hub = { L->dpad.x - t / 2, L->dpad.y - t / 2, t, t };
    const SDL_FColor arm_on = {1, 0.85f, 0.35f, 0.55f};   /* pressed direction: warm highlight */
    for (int i = 0; i < 4; ++i) fill_box(&arms[i], (s_pressed >> (TP_UP + i)) & 1 ? arm_on : base);
    fill_box(&hub, base);
    ring(L->dpad.x, L->dpad.y, a * 1.08f, 0.35f * u, edge);
    /* Face buttons with their PlayStation symbols */
    const SDL_FColor sym[4] = {
        {0.55f, 0.70f, 1.00f, 0.85f}, {1.00f, 0.45f, 0.50f, 0.85f},   /* cross, circle */
        {1.00f, 0.60f, 0.85f, 0.85f}, {0.40f, 0.90f, 0.70f, 0.85f},   /* square, triangle */
    };
    for (int i = 0; i < 4; ++i) {
        const Disc* d = &L->face[i];
        const int on = (s_pressed >> (TP_CROSS + i)) & 1;
        fill_disc(d->x, d->y, on ? d->r * 1.08f : d->r, on ? hot : base);
        ring(d->x, d->y, on ? d->r * 1.08f : d->r, 0.3f * u, edge);
        if (on) ring(d->x, d->y, d->r * 1.32f, 0.6f * u, sym[i]);   /* glow in the button's colour */
        const float s = 0.45f * d->r, lw2 = 0.55f * u;
        if (i == 0) {
            thick_line(d->x - s, d->y - s, d->x + s, d->y + s, lw2, sym[0]);
            thick_line(d->x - s, d->y + s, d->x + s, d->y - s, lw2, sym[0]);
        } else if (i == 1) {
            ring(d->x, d->y, s * 1.1f, lw2, sym[1]);
        } else if (i == 2) {
            thick_line(d->x - s, d->y - s, d->x + s, d->y - s, lw2, sym[2]);
            thick_line(d->x + s, d->y - s, d->x + s, d->y + s, lw2, sym[2]);
            thick_line(d->x + s, d->y + s, d->x - s, d->y + s, lw2, sym[2]);
            thick_line(d->x - s, d->y + s, d->x - s, d->y - s, lw2, sym[2]);
        } else {
            const float tx = 1.15f * s;
            thick_line(d->x, d->y - tx, d->x + tx, d->y + 0.7f * tx, lw2, sym[3]);
            thick_line(d->x + tx, d->y + 0.7f * tx, d->x - tx, d->y + 0.7f * tx, lw2, sym[3]);
            thick_line(d->x - tx, d->y + 0.7f * tx, d->x, d->y - tx, lw2, sym[3]);
        }
    }
    static const char* names[6] = {"L1", "R1", "L2", "R2", "SELECT", "START"};
    const SDL_FColor text = {1, 1, 1, SDL_min(0.75f * A, 1.0f)};
    for (int i = 0; i < 4; ++i) {
        const Box* b = &L->shoulder[i];
        fill_box(b, (s_pressed >> (TP_L1 + i)) & 1 ? arm_on : base);
        label(names[i], b->x + b->w / 2, b->y + b->h / 2, 0.45f * u, text);
    }
    for (int i = 0; i < 2; ++i) {
        const Box* b = &L->meta[i];
        fill_box(b, (s_pressed >> (TP_SELECT + i)) & 1 ? arm_on : base);
        label(names[4 + i], b->x + b->w / 2, b->y + b->h / 2, 0.28f * u, text);
    }
    return s_nv;
}

int touch_pad_triangles(int w, int h, const float** verts)
{
    const int n = build(w, h);
    if (verts) *verts = n ? (const float*)s_v : NULL;
    return n;
}

void touch_pad_draw_sdl(struct SDL_Renderer* r)
{
    if (!r) return;
    /* Draw in output pixels over the whole screen, not the game's logical
     * 4:3 area, so the controls can sit in the letterbox bars. (The "current"
     * output size is the logical one while a logical presentation is set.) */
    int W = 0, H = 0;
    SDL_GetRenderOutputSize(r, &W, &H);
    if (!build(W, H)) return;
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(r, &lw, &lh, &mode);
    SDL_Rect vp;
    const bool had_vp = SDL_RenderViewportSet(r);
    SDL_GetRenderViewport(r, &vp);
    float sx = 1, sy = 1;
    SDL_GetRenderScale(r, &sx, &sy);
    SDL_SetRenderLogicalPresentation(r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderViewport(r, NULL);
    SDL_SetRenderScale(r, 1, 1);
    SDL_BlendMode bm;
    SDL_GetRenderDrawBlendMode(r, &bm);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(r, NULL, s_v, s_nv, NULL, 0);
    SDL_SetRenderDrawBlendMode(r, bm);
    SDL_SetRenderScale(r, sx, sy);
    SDL_SetRenderViewport(r, had_vp ? &vp : NULL);
    SDL_SetRenderLogicalPresentation(r, lw, lh, mode);
}

#else   /* no SDL3 renderer: nothing to draw, nothing to read */

int touch_pad_event(const union SDL_Event* ev) { (void)ev; return 0; }
void touch_pad_draw_sdl(struct SDL_Renderer* r) { (void)r; }
int touch_pad_triangles(int w, int h, const float** verts) { (void)w; (void)h; if (verts) *verts = 0; return 0; }
void psx_android_haptic(int kind) { (void)kind; }
void touch_pad_configure(int show, int size_pct, int alpha_pct, int mid) { (void)show; (void)size_pct; (void)alpha_pct; (void)mid; }

#endif

/* PSX pad bits (active-high) of the touch buttons for Player 1, read by the
 * runtime at its pad sample: straight into SIO, without the virtual gamepad's
 * extra event-pump step (measured: it delayed a press by a vblank cycle). A
 * released button stays down until TP_MIN_HOLD_MS after its press. */
int touch_pad_takes_touches(void)
{
    if (!enabled()) return 0;
    read_config();
    return s_show;
}

uint16_t touch_pad_psx_buttons(void)
{
    if (!s_ready || !s_show) return 0;
    static const uint8_t psx_bit[TP_COUNT] = {
        [TP_UP] = 4, [TP_DOWN] = 6, [TP_LEFT] = 7, [TP_RIGHT] = 5,
        [TP_CROSS] = 14, [TP_CIRCLE] = 13, [TP_SQUARE] = 15, [TP_TRIANGLE] = 12,
        [TP_L1] = 10, [TP_R1] = 11, [TP_L2] = 8, [TP_R2] = 9, [TP_SELECT] = 0, [TP_START] = 3,
    };
    const Uint64 now = SDL_GetTicks();
    uint16_t out = 0;
    for (int b = 0; b < TP_COUNT; ++b)
        if ((s_pressed >> b & 1) || (s_down_ms[b] && now - s_down_ms[b] < TP_MIN_HOLD_MS))
            out |= (uint16_t)(1u << psx_bit[b]);
    return out;
}
