/* Minimal SDL3 implementation for PS5 native homebrew (psxrecomp / Hercules Recompiled).
 * Uses the real SDL3 headers; this file supplies the subset of functions the runtime uses:
 * EGL/OpenGL via the ps5-opengl SDK, DualSense via scePad, audio via sceAudioOut,
 * pthreads for threads/mutexes, monotonic timers. */
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <ps5_opengl_display.h>
#include <ps5_opengl_display_modes.h>

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "herc_telemetry.h"

/* PS5 SDK system services (stubs in $PS5_PAYLOAD_SDK/target/lib) */
extern int sceKernelUsleep(unsigned int us);
extern int sceKernelDebugOutText(int channel, const char *text);
extern int sceSystemServiceHideSplashScreen(void);
extern int sceSystemServiceLoadExec(const char *path, const char **argv);
extern int sceUserServiceInitialize(const void *params);
extern int sceUserServiceGetInitialUser(int *user);
extern int scePadInit(void);
extern int scePadOpen(int user, int type, int index, const void *params);
extern int scePadRead(int handle, void *samples, int count);
extern int scePadClose(int handle);
extern int scePadSetVibration(int handle, const void *vibration);
extern int scePadSetLightBar(int handle, const void *color);
extern int sceAudioOutInit(void);
extern int sceAudioOutOpen(int user, int type, int index, unsigned int grain_frames,
                           unsigned int frequency, unsigned int format);
extern int sceAudioOutOutput(int handle, const void *samples);
extern int sceAudioOutClose(int handle);

#define PS5_LOG(fmt, ...) do { char _b[512]; int _n = snprintf(_b, sizeof _b, "[sdl3ps5] " fmt "\n", ##__VA_ARGS__); if (_n > 0) { fputs(_b, stdout); fflush(stdout); sceKernelDebugOutText(0, _b); } } while (0)

/* ------------------------------------------------------------------ error */
static char g_error[512];
bool SDLCALL SDL_SetError(SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vsnprintf(g_error, sizeof g_error, fmt, ap); va_end(ap);
    return false;
}
bool SDLCALL SDL_SetErrorV(SDL_PRINTF_FORMAT_STRING const char *fmt, va_list ap)
{
    vsnprintf(g_error, sizeof g_error, fmt, ap); return false;
}
const char * SDLCALL SDL_GetError(void) { return g_error[0] ? g_error : "no error"; }
bool SDLCALL SDL_ClearError(void) { g_error[0] = 0; return true; }
bool SDLCALL SDL_OutOfMemory(void) { return SDL_SetError("out of memory"); }

/* ------------------------------------------------------------------ timer */
static uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
uint64_t SDLCALL SDL_GetPerformanceCounter(void) { return mono_ns(); }
uint64_t SDLCALL SDL_GetPerformanceFrequency(void) { return 1000000000ull; }
Uint64 SDLCALL SDL_GetTicksNS(void) { return mono_ns(); }
Uint64 SDLCALL SDL_GetTicks(void) { return mono_ns() / 1000000ull; }
Uint64 SDLCALL SDL_GetTicks64(void) { return mono_ns() / 1000000ull; }
void SDLCALL SDL_Delay(Uint32 ms) { if (ms) sceKernelUsleep(ms * 1000u); }
void SDLCALL SDL_DelayNS(Uint64 ns) { if (ns) sceKernelUsleep((unsigned)(ns / 1000ull)); }
void SDLCALL SDL_DelayPrecise(Uint64 ns) { SDL_DelayNS(ns); }

/* ------------------------------------------------------------------ atomics */
bool SDLCALL SDL_CompareAndSwapAtomicInt(SDL_AtomicInt *a, int oldv, int newv) { return __sync_bool_compare_and_swap(&a->value, oldv, newv); }
int SDLCALL SDL_SetAtomicInt(SDL_AtomicInt *a, int v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
int SDLCALL SDL_GetAtomicInt(SDL_AtomicInt *a) { return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST); }
int SDLCALL SDL_AddAtomicInt(SDL_AtomicInt *a, int v) { return __atomic_fetch_add(&a->value, v, __ATOMIC_SEQ_CST); }
bool SDLCALL SDL_CompareAndSwapAtomicU32(SDL_AtomicU32 *a, Uint32 oldv, Uint32 newv) { return __sync_bool_compare_and_swap(&a->value, oldv, newv); }
Uint32 SDLCALL SDL_SetAtomicU32(SDL_AtomicU32 *a, Uint32 v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
Uint32 SDLCALL SDL_GetAtomicU32(SDL_AtomicU32 *a) { return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST); }
Uint32 SDLCALL SDL_AddAtomicU32(SDL_AtomicU32 *a, int v) { return __atomic_fetch_add(&a->value, v, __ATOMIC_SEQ_CST); }
bool SDLCALL SDL_CompareAndSwapAtomicPointer(void **a, void *oldv, void *newv) { return __sync_bool_compare_and_swap(a, oldv, newv); }
void * SDLCALL SDL_SetAtomicPointer(void **a, void *v) { return __atomic_exchange_n(a, v, __ATOMIC_SEQ_CST); }
void * SDLCALL SDL_GetAtomicPointer(void **a) { return __atomic_load_n(a, __ATOMIC_SEQ_CST); }
void SDLCALL SDL_LockSpinlock(SDL_SpinLock *lock) { while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE)) { } }
void SDLCALL SDL_UnlockSpinlock(SDL_SpinLock *lock) { __atomic_store_n(lock, 0, __ATOMIC_RELEASE); }
bool SDLCALL SDL_TryLockSpinlock(SDL_SpinLock *lock) { return __atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE) == 0; }
void SDLCALL SDL_MemoryBarrierReleaseFunction(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }
void SDLCALL SDL_MemoryBarrierAcquireFunction(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }

/* ------------------------------------------------------------------ threads / sync */
struct SDL_Thread { pthread_t tid; SDL_ThreadFunction fn; void *data; int ret; bool joined; };
struct SDL_Mutex { pthread_mutex_t m; };
struct SDL_Condition { pthread_cond_t c; };
struct SDL_Semaphore { int dummy; };

static void *thread_trampoline(void *arg)
{
    struct SDL_Thread *t = (struct SDL_Thread *)arg;
    t->ret = t->fn(t->data);
    return NULL;
}
SDL_Thread * SDLCALL SDL_CreateThreadRuntime(SDL_ThreadFunction fn, const char *name, void *data, SDL_FunctionPointer pfnBeginThread, SDL_FunctionPointer pfnEndThread)
{
    (void)name; (void)pfnBeginThread; (void)pfnEndThread;
    struct SDL_Thread *t = (struct SDL_Thread *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fn = fn; t->data = data;
    if (pthread_create(&t->tid, NULL, thread_trampoline, t) != 0) { free(t); return NULL; }
    return t;
}
SDL_Thread * SDLCALL SDL_CreateThreadWithPropertiesRuntime(SDL_PropertiesID props, SDL_FunctionPointer pfnBeginThread, SDL_FunctionPointer pfnEndThread)
{
    (void)props; (void)pfnBeginThread; (void)pfnEndThread;
    return NULL;
}
void SDLCALL SDL_WaitThread(SDL_Thread *t, int *status)
{
    if (!t) return;
    if (!t->joined) { pthread_join(t->tid, NULL); t->joined = true; }
    if (status) *status = t->ret;
    free(t);
}
void SDLCALL SDL_DetachThread(SDL_Thread *t)
{
    if (!t) return;
    pthread_detach(t->tid); free(t);
}
SDL_ThreadID SDLCALL SDL_GetCurrentThreadID(void) { return (SDL_ThreadID)(uintptr_t)pthread_self(); }
void SDLCALL SDL_SetThreadPriority(SDL_ThreadPriority p) { (void)p; }

SDL_Mutex * SDLCALL SDL_CreateMutex(void)
{
    struct SDL_Mutex *m = (struct SDL_Mutex *)calloc(1, sizeof *m);
    if (m) pthread_mutex_init(&m->m, NULL);
    return m;
}
void SDLCALL SDL_LockMutex(SDL_Mutex *m) { if (m) pthread_mutex_lock(&m->m); }
bool SDLCALL SDL_TryLockMutex(SDL_Mutex *m) { return m ? pthread_mutex_trylock(&m->m) == 0 : false; }
void SDLCALL SDL_UnlockMutex(SDL_Mutex *m) { if (m) pthread_mutex_unlock(&m->m); }
void SDLCALL SDL_DestroyMutex(SDL_Mutex *m) { if (m) { pthread_mutex_destroy(&m->m); free(m); } }

SDL_Condition * SDLCALL SDL_CreateCondition(void)
{
    struct SDL_Condition *c = (struct SDL_Condition *)calloc(1, sizeof *c);
    if (c) pthread_cond_init(&c->c, NULL);
    return c;
}
void SDLCALL SDL_DestroyCondition(SDL_Condition *c) { if (c) { pthread_cond_destroy(&c->c); free(c); } }
void SDLCALL SDL_SignalCondition(SDL_Condition *c) { if (c) pthread_cond_signal(&c->c); }
void SDLCALL SDL_BroadcastCondition(SDL_Condition *c) { if (c) pthread_cond_broadcast(&c->c); }
void SDLCALL SDL_WaitCondition(SDL_Condition *c, SDL_Mutex *m) { if (c && m) pthread_cond_wait(&c->c, &m->m); }
bool SDLCALL SDL_WaitConditionTimeout(SDL_Condition *c, SDL_Mutex *m, Sint32 ms)
{
    if (!c || !m) return false;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000; ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) == 0;
}
SDL_Semaphore * SDLCALL SDL_CreateSemaphore(Uint32 v) { (void)v; return (SDL_Semaphore *)calloc(1, sizeof(struct SDL_Semaphore)); }
void SDLCALL SDL_DestroySemaphore(SDL_Semaphore *s) { free(s); }
void SDLCALL SDL_WaitSemaphore(SDL_Semaphore *s) { (void)s; }
bool SDLCALL SDL_TryWaitSemaphore(SDL_Semaphore *s) { (void)s; return true; }
bool SDLCALL SDL_WaitSemaphoreTimeout(SDL_Semaphore *s, Sint32 ms) { (void)s; (void)ms; return true; }
void SDLCALL SDL_SignalSemaphore(SDL_Semaphore *s) { (void)s; }
Uint32 SDLCALL SDL_GetSemaphoreValue(SDL_Semaphore *s) { (void)s; return 0; }

/* ------------------------------------------------------------------ init / hints / errors / fs */
static SDL_InitFlags g_inited;
static bool g_video_up;
bool SDLCALL SDL_InitSubSystem(SDL_InitFlags flags)
{
    if (flags & SDL_INIT_VIDEO) g_video_up = true;
    g_inited |= flags;
    return true;
}
bool SDLCALL SDL_Init(SDL_InitFlags flags) { return SDL_InitSubSystem(flags); }
void SDLCALL SDL_QuitSubSystem(SDL_InitFlags flags) { g_inited &= ~flags; }
void SDLCALL SDL_Quit(void) { g_inited = 0; }
SDL_InitFlags SDLCALL SDL_WasInit(SDL_InitFlags flags)
{
    return flags ? (g_inited & flags) : g_inited;
}
bool SDLCALL SDL_SetHintWithPriority(const char *name, const char *value, SDL_HintPriority prio)
{
    (void)name; (void)value; (void)prio; return true;
}
bool SDLCALL SDL_SetHint(const char *name, const char *value) { return SDL_SetHintWithPriority(name, value, SDL_HINT_DEFAULT); }
const char * SDLCALL SDL_GetHint(const char *name) { (void)name; return NULL; }
bool SDLCALL SDL_GetHintBoolean(const char *name, bool def) { (void)name; return def; }
bool SDLCALL SDL_ResetHint(const char *name) { (void)name; return true; }
bool SDLCALL SDL_SetBooleanProperty(SDL_PropertiesID p, const char *n, bool v) { (void)p; (void)n; (void)v; return true; }
const char * SDLCALL SDL_GetBasePath(void) { return "/app0/"; }
char * SDLCALL SDL_GetPrefPath(const char *org, const char *app) { (void)org; (void)app; return strdup("/download0/"); }
bool SDLCALL SDL_CreateDirectory(const char *path) { (void)path; return true; }
bool SDLCALL SDL_RemovePath(const char *path) { return remove(path) == 0; }
bool SDLCALL SDL_RenamePath(const char *o, const char *n) { return rename(o, n) == 0; }
bool SDLCALL SDL_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    if (!info) return false; memset(info, 0, sizeof *info);
    FILE *f = fopen(path, "rb");
    if (!f) { info->type = SDL_PATHTYPE_NONE; return false; }
    fseek(f, 0, SEEK_END); info->size = ftell(f); fclose(f); info->type = SDL_PATHTYPE_FILE; return true;
}
bool SDLCALL SDL_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *ud)
{
    (void)path; (void)cb; (void)ud; return true;
}
char * SDLCALL SDL_GetCurrentDirectory(void) { return strdup("/app0"); }
bool SDLCALL SDL_SetCurrentDirectory(const char *path) { return chdir(path) == 0; }

/* ------------------------------------------------------------------ window / display / GL */
struct SDL_Window
{
    int w, h;
    SDL_WindowFlags flags;
    char title[256];
    EGLDisplay dpy;
    EGLSurface surf;
    EGLContext ctx;
    int draw_w, draw_h;
    bool egl_up;
    int gl_major, gl_minor, gl_profile, gl_depth, gl_stencil, gl_double, gl_red, gl_green, gl_blue, gl_alpha;
};
static struct SDL_Window *g_window;
static SDL_DisplayMode g_display_mode = { 1, SDL_PIXELFORMAT_RGBA8888, 1920, 1080, 1.0f, 60.0f, 60, 1, NULL };

static bool egl_start(struct SDL_Window *w)
{
    EGLint major = 0, minor = 0, count = 0;
    EGLConfig config = NULL;
    static const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE
    };
    w->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (w->dpy == EGL_NO_DISPLAY) { PS5_LOG("eglGetDisplay failed"); return false; }
    if (!eglInitialize(w->dpy, &major, &minor)) { PS5_LOG("eglInitialize failed 0x%x", eglGetError()); return false; }
    PS5_LOG("EGL %d.%d", (int)major, (int)minor);
    if (!eglBindAPI(EGL_OPENGL_API)) { PS5_LOG("eglBindAPI failed"); return false; }
    if (!eglChooseConfig(w->dpy, cfg_attrs, &config, 1, &count) || count < 1) { PS5_LOG("eglChooseConfig failed"); return false; }
    w->surf = eglCreateWindowSurface(w->dpy, config, (EGLNativeWindowType)0, NULL);
    if (w->surf == EGL_NO_SURFACE) { PS5_LOG("eglCreateWindowSurface failed 0x%x", eglGetError()); return false; }
    w->egl_up = true;
    return true;
}
static bool egl_make_context(struct SDL_Window *w)
{
    EGLConfig config = NULL; EGLint count = 0;
    static const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE
    };
    eglChooseConfig(w->dpy, cfg_attrs, &config, 1, &count);
    EGLint attrs46[] = {
        EGL_CONTEXT_MAJOR_VERSION_KHR, 4, EGL_CONTEXT_MINOR_VERSION_KHR, 6,
        EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_NONE
    };
    EGLint attrs33[] = {
        EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_NONE
    };
    PS5_LOG("eglCreateContext 4.6 ...");
    w->ctx = eglCreateContext(w->dpy, config, EGL_NO_CONTEXT, attrs46);
    PS5_LOG("eglCreateContext 4.6 -> %p (err 0x%x)", (void *)w->ctx, (unsigned)eglGetError());
    if (w->ctx == EGL_NO_CONTEXT) {
        PS5_LOG("eglCreateContext 3.3 ...");
        w->ctx = eglCreateContext(w->dpy, config, EGL_NO_CONTEXT, attrs33);
        PS5_LOG("eglCreateContext 3.3 -> %p (err 0x%x)", (void *)w->ctx, (unsigned)eglGetError());
    }
    if (w->ctx == EGL_NO_CONTEXT) { PS5_LOG("eglCreateContext failed 0x%x", eglGetError()); return false; }
    if (!eglMakeCurrent(w->dpy, w->surf, w->surf, w->ctx)) { PS5_LOG("eglMakeCurrent failed 0x%x", eglGetError()); return false; }
    EGLint ww = 0, hh = 0;
    eglQuerySurface(w->dpy, w->surf, EGL_WIDTH, &ww);
    eglQuerySurface(w->dpy, w->surf, EGL_HEIGHT, &hh);
    w->draw_w = ww > 0 ? ww : 1920; w->draw_h = hh > 0 ? hh : 1080;
    eglSwapInterval(w->dpy, 1);
    PS5_LOG("GL context up, surface %dx%d", w->draw_w, w->draw_h);
    return true;
}

SDL_Window * SDLCALL SDL_CreateWindow(const char *title, int w, int h, SDL_WindowFlags flags)
{
    struct SDL_Window *win = (struct SDL_Window *)calloc(1, sizeof *win);
    if (!win) return NULL;
    win->w = w > 0 ? w : 1920; win->h = h > 0 ? h : 1080;
    win->flags = flags;
    snprintf(win->title, sizeof win->title, "%s", title ? title : "Hercules Recompiled");
    win->gl_major = 3; win->gl_minor = 3;
    g_window = win;
    if (flags & SDL_WINDOW_VULKAN) {
        /* RADV owns VideoOut through VK_KHR_display; do not also start EGL. */
        win->draw_w = win->w; win->draw_h = win->h;
        herc_tel_event("sdl_window", "ok=1 flags=0x%x w=%d h=%d vulkan=1",
                       (unsigned)flags, win->w, win->h);
    } else {
        int egl_ok = egl_start(win);
        if (!egl_ok) PS5_LOG("EGL start failed at CreateWindow");
        herc_tel_event("sdl_window", "ok=%d flags=0x%x w=%d h=%d vulkan=0 err=%s",
                       egl_ok ? 1 : 0, (unsigned)flags, win->w, win->h,
                       egl_ok ? "" : SDL_GetError());
    }
    return win;
}
void SDLCALL SDL_DestroyWindow(SDL_Window *w)
{
    if (!w) return;
    if (w->ctx != EGL_NO_CONTEXT && w->dpy != EGL_NO_DISPLAY) eglDestroyContext(w->dpy, w->ctx);
    if (w->surf != EGL_NO_SURFACE && w->dpy != EGL_NO_DISPLAY) eglDestroySurface(w->dpy, w->surf);
    if (w->dpy != EGL_NO_DISPLAY) eglTerminate(w->dpy);
    if (g_window == w) g_window = NULL;
    free(w);
}
bool SDLCALL SDL_GL_SetAttribute(SDL_GLAttr attr, int value)
{
    struct SDL_Window *w = g_window;
    if (w) {
        switch (attr) {
        case SDL_GL_CONTEXT_MAJOR_VERSION: w->gl_major = value; break;
        case SDL_GL_CONTEXT_MINOR_VERSION: w->gl_minor = value; break;
        case SDL_GL_CONTEXT_PROFILE_MASK: w->gl_profile = value; break;
        case SDL_GL_DEPTH_SIZE: w->gl_depth = value; break;
        case SDL_GL_STENCIL_SIZE: w->gl_stencil = value; break;
        case SDL_GL_DOUBLEBUFFER: w->gl_double = value; break;
        default: break;
        }
    }
    return true;
}
bool SDLCALL SDL_GL_GetAttribute(SDL_GLAttr attr, int *value)
{
    if (value) *value = 0;
    if (!value) return false;
    switch (attr) {
    case SDL_GL_CONTEXT_MAJOR_VERSION: *value = 4; return true;
    case SDL_GL_CONTEXT_MINOR_VERSION: *value = 6; return true;
    case SDL_GL_STENCIL_SIZE: *value = 8; return true;
    case SDL_GL_DEPTH_SIZE: *value = 24; return true;
    case SDL_GL_DOUBLEBUFFER: *value = 1; return true;
    default: return true;
    }
}
SDL_GLContext SDLCALL SDL_GL_CreateContext(SDL_Window *w)
{
    if (!w) return NULL;
    if (!w->egl_up && !egl_start(w)) return NULL;
    if (w->ctx == EGL_NO_CONTEXT && !egl_make_context(w)) return NULL;
    else if (w->ctx != EGL_NO_CONTEXT) eglMakeCurrent(w->dpy, w->surf, w->surf, w->ctx);
    return (SDL_GLContext)w->ctx;
}
bool SDLCALL SDL_GL_MakeCurrent(SDL_Window *w, SDL_GLContext ctx)
{
    if (!w || !ctx) return false;
    return eglMakeCurrent(w->dpy, w->surf, w->surf, (EGLContext)ctx) == EGL_TRUE;
}
void SDLCALL SDL_GL_DeleteContext(SDL_GLContext ctx)
{
    if (g_window && ctx) { eglMakeCurrent(g_window->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroyContext(g_window->dpy, (EGLContext)ctx); g_window->ctx = EGL_NO_CONTEXT; }
}
bool SDLCALL SDL_GL_SetSwapInterval(int interval)
{
    if (!g_window) return false;
    return eglSwapInterval(g_window->dpy, interval ? 1 : 0) == EGL_TRUE;
}
bool SDLCALL SDL_GL_GetSwapInterval(int *interval) { if (interval) *interval = 1; return true; }
/* Diagnostic run: buffer timestamps in RAM so file I/O cannot stall a
 * measured interval. The marker is checked only at the first successful swap. */
static void record_swap_trace(void)
{
    static uint64_t stamps[6001];
    static size_t count;
    static int enabled = -1;
    if (enabled < 0) enabled = access("/app0/measure_swaps", F_OK) == 0;
    if (!enabled) return;
    stamps[count++] = mono_ns();
    if (count < sizeof stamps / sizeof stamps[0]) return;
    enabled = 0;
    FILE *trace = fopen("/app0/swap-trace.bin", "wb");
    if (trace) {
        fwrite(stamps, sizeof stamps, 1, trace);
        fclose(trace);
    }
}
bool SDLCALL SDL_GL_SwapWindow(SDL_Window *w)
{
    static bool splash_hidden = false;
    if (!w || w->dpy == EGL_NO_DISPLAY) return false;
    bool ok = eglSwapBuffers(w->dpy, w->surf) == EGL_TRUE;
    if (ok) record_swap_trace();
    if (!splash_hidden) { splash_hidden = true; sceSystemServiceHideSplashScreen(); }
    return ok;
}
bool SDLCALL SDL_GL_GetDrawableSize(SDL_Window *w, int *width, int *height)
{
    if (!w) return false;
    if (width) *width = w->draw_w > 0 ? w->draw_w : 1920;
    if (height) *height = w->draw_h > 0 ? w->draw_h : 1080;
    return true;
}
SDL_FunctionPointer SDLCALL SDL_GL_GetProcAddress(const char *proc)
{
    return proc ? (SDL_FunctionPointer)eglGetProcAddress(proc) : NULL;
}
SDL_FunctionPointer SDLCALL SDL_EGL_GetProcAddress(const char *proc) { return proc ? (SDL_FunctionPointer)eglGetProcAddress(proc) : NULL; }
bool SDLCALL SDL_GL_SetVSync(int vsync) { (void)vsync; return true; }

bool SDLCALL SDL_GetWindowSize(SDL_Window *w, int *width, int *height)
{
    if (!w) return false;
    if (width) *width = w->draw_w > 0 ? w->draw_w : w->w;
    if (height) *height = w->draw_h > 0 ? w->draw_h : w->h;
    return true;
}
bool SDLCALL SDL_GetWindowSizeInPixels(SDL_Window *w, int *width, int *height) { return SDL_GL_GetDrawableSize(w, width, height); }
bool SDLCALL SDL_SetWindowSize(SDL_Window *w, int width, int height) { if (!w) return false; w->w = width; w->h = height; return true; }
SDL_WindowFlags SDLCALL SDL_GetWindowFlags(SDL_Window *w) { return w ? w->flags : 0; }
bool SDLCALL SDL_SetWindowTitle(SDL_Window *w, const char *t) { if (w && t) snprintf(w->title, sizeof w->title, "%s", t); return true; }
const char * SDLCALL SDL_GetWindowTitle(SDL_Window *w) { return w ? w->title : ""; }
bool SDLCALL SDL_SetWindowFullscreen(SDL_Window *w, bool fs) { (void)w; (void)fs; return true; }
bool SDLCALL SDL_SetWindowFullscreenMode(SDL_Window *w, const SDL_DisplayMode *m) { (void)w; (void)m; return true; }
const SDL_DisplayMode * SDLCALL SDL_GetWindowFullscreenMode(SDL_Window *w) { (void)w; return &g_display_mode; }
bool SDLCALL SDL_SetWindowBordered(SDL_Window *w, bool b) { (void)w; (void)b; return true; }
bool SDLCALL SDL_SetWindowResizable(SDL_Window *w, bool b) { (void)w; (void)b; return true; }
bool SDLCALL SDL_SetWindowPosition(SDL_Window *w, int x, int y) { (void)w; (void)x; (void)y; return true; }
bool SDLCALL SDL_GetWindowPosition(SDL_Window *w, int *x, int *y) { (void)w; if (x) *x = 0; if (y) *y = 0; return true; }
bool SDLCALL SDL_SetWindowIcon(SDL_Window *w, SDL_Surface *s) { (void)w; (void)s; return true; }
bool SDLCALL SDL_ShowWindow(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_HideWindow(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_RaiseWindow(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_MaximizeWindow(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_RestoreWindow(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_SyncWindow(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_SetWindowRelativeMouseMode(SDL_Window *w, bool on) { (void)w; (void)on; return true; }
bool SDLCALL SDL_SetRelativeMouseMode(bool on) { (void)on; return true; }
bool SDLCALL SDL_GetRelativeMouseMode(void) { return false; }
bool SDLCALL SDL_ShowCursor(void) { return true; }
bool SDLCALL SDL_HideCursor(void) { return true; }
bool SDLCALL SDL_CursorVisible(void) { return true; }
SDL_WindowID SDLCALL SDL_GetWindowID(SDL_Window *w) { (void)w; return 1; }
SDL_Window * SDLCALL SDL_GetWindowFromID(SDL_WindowID id) { (void)id; return g_window; }
SDL_Window * SDLCALL SDL_GetKeyboardFocus(void) { return g_window; }
SDL_Window * SDLCALL SDL_GetMouseFocus(void) { return g_window; }
SDL_DisplayID SDLCALL SDL_GetDisplayForWindow(SDL_Window *w) { (void)w; return 1; }
SDL_DisplayID SDLCALL SDL_GetWindowDisplayIndex(SDL_Window *w) { (void)w; return 1; }

SDL_DisplayID SDLCALL SDL_GetPrimaryDisplay(void) { return 1; }
SDL_DisplayID * SDLCALL SDL_GetDisplays(int *count) { if (count) *count = 1; SDL_DisplayID *d = (SDL_DisplayID *)malloc(sizeof *d); if (d) *d = 1; return d; }
const SDL_DisplayMode * SDLCALL SDL_GetCurrentDisplayMode(SDL_DisplayID id) { (void)id; return &g_display_mode; }
const SDL_DisplayMode * SDLCALL SDL_GetDesktopDisplayMode(SDL_DisplayID id) { (void)id; return &g_display_mode; }
const SDL_DisplayMode * SDLCALL SDL_GetDisplayMode(SDL_DisplayID id, int i) { (void)id; (void)i; return &g_display_mode; }
bool SDLCALL SDL_GetDisplayBounds(SDL_DisplayID id, SDL_Rect *r) { (void)id; if (!r) return false; r->x = 0; r->y = 0; r->w = 1920; r->h = 1080; return true; }
bool SDLCALL SDL_GetDisplayUsableBounds(SDL_DisplayID id, SDL_Rect *r) { return SDL_GetDisplayBounds(id, r); }
SDL_DisplayID SDLCALL SDL_GetDisplayForPoint(const SDL_Point *p) { (void)p; return 1; }
SDL_DisplayID SDLCALL SDL_GetDisplayForRect(const SDL_Rect *p) { (void)p; return 1; }
SDL_DisplayMode ** SDLCALL SDL_GetFullscreenDisplayModes(SDL_DisplayID id, int *count) { (void)id; if (count) *count = 0; return NULL; }
int SDLCALL SDL_GetNumDisplayModes(SDL_DisplayID id) { (void)id; return 1; }
bool SDLCALL SDL_GetClosestFullscreenDisplayMode(SDL_DisplayID id, int w, int h, float r, bool a, SDL_DisplayMode *closest) { (void)id; (void)w; (void)h; (void)r; (void)a; if (closest) *closest = g_display_mode; return true; }
float SDLCALL SDL_GetDisplayContentScale(SDL_DisplayID id) { (void)id; return 1.0f; }
float SDLCALL SDL_GetWindowDisplayScale(SDL_Window *w) { (void)w; return 1.0f; }
const char * SDLCALL SDL_GetDisplayName(SDL_DisplayID id) { (void)id; return "PS5"; }
bool SDLCALL SDL_ScreenSaverEnabled(void) { return false; }
bool SDLCALL SDL_DisableScreenSaver(void) { return true; }
bool SDLCALL SDL_EnableScreenSaver(void) { return true; }

/* ------------------------------------------------------------------ events / keyboard / mouse */
static Uint8 g_kbd_state[SDL_SCANCODE_COUNT];
void SDLCALL SDL_PumpEvents(void) { }
static bool g_pad_pump(void);
bool SDLCALL SDL_PollEvent(SDL_Event *ev)
{
    g_pad_pump();
    if (ev) memset(ev, 0, sizeof *ev);
    return false;
}
bool SDLCALL SDL_WaitEvent(SDL_Event *ev) { SDL_Delay(1); if (ev) memset(ev, 0, sizeof *ev); return false; }
bool SDLCALL SDL_WaitEventTimeout(SDL_Event *ev, Sint32 ms) { SDL_Delay(ms > 0 ? (Uint32)ms : 1); if (ev) memset(ev, 0, sizeof *ev); return false; }
bool SDLCALL SDL_PushEvent(SDL_Event *ev) { (void)ev; return true; }
void SDLCALL SDL_FlushEvent(Uint32 type) { (void)type; }
void SDLCALL SDL_FlushEvents(Uint32 min, Uint32 max) { (void)min; (void)max; }
const bool * SDLCALL SDL_GetKeyboardState(int *numkeys) { if (numkeys) *numkeys = SDL_SCANCODE_COUNT; return (const bool *)g_kbd_state; }
void SDLCALL SDL_ResetKeyboard(void) { memset(g_kbd_state, 0, sizeof g_kbd_state); }
SDL_Keymod SDLCALL SDL_GetModState(void) { return SDL_KMOD_NONE; }
void SDLCALL SDL_SetModState(SDL_Keymod m) { (void)m; }
SDL_Keycode SDLCALL SDL_GetKeyFromScancode(SDL_Scancode s, SDL_Keymod m, bool d) { (void)m; (void)d; return (SDL_Keycode)s; }
SDL_Scancode SDLCALL SDL_GetScancodeFromKey(SDL_Keycode k, SDL_Keymod *m) { if (m) *m = SDL_KMOD_NONE; return (SDL_Scancode)k; }
const char * SDLCALL SDL_GetKeyName(SDL_Keycode k) { return SDL_GetScancodeName((SDL_Scancode)k); }
const char * SDLCALL SDL_GetScancodeName(SDL_Scancode s)
{
    static const char *names[] = { "A","B","C","D","E","F","G","H","I","J","K","L","M","N","O","P","Q","R","S","T","U","V","W","X","Y","Z",
        "1","2","3","4","5","6","7","8","9","0","Return","Escape","Backspace","Tab","Space" };
    if ((int)s >= 4 && (int)s <= 29) return names[(int)s - 4];
    if ((int)s >= 30 && (int)s <= 39) return names[26 + (int)s - 30];
    switch (s) {
    case SDL_SCANCODE_RETURN: return "Return";
    case SDL_SCANCODE_ESCAPE: return "Escape";
    case SDL_SCANCODE_BACKSPACE: return "Backspace";
    case SDL_SCANCODE_TAB: return "Tab";
    case SDL_SCANCODE_SPACE: return "Space";
    default: return "Unknown";
    }
}
SDL_Keycode SDLCALL SDL_GetKeyFromName(const char *name) { (void)name; return SDLK_UNKNOWN; }
SDL_Scancode SDLCALL SDL_GetScancodeFromName(const char *name) { (void)name; return SDL_SCANCODE_UNKNOWN; }
SDL_MouseButtonFlags SDLCALL SDL_GetMouseState(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
SDL_MouseButtonFlags SDLCALL SDL_GetGlobalMouseState(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
bool SDLCALL SDL_GetMousePosition(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; return false; }
bool SDLCALL SDL_GetGlobalMousePosition(float *x, float *y) { return SDL_GetMousePosition(x, y); }
SDL_MouseButtonFlags SDLCALL SDL_GetRelativeMouseState(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
bool SDLCALL SDL_SetWindowMouseGrab(SDL_Window *w, bool g) { (void)w; (void)g; return true; }
SDL_Locale ** SDLCALL SDL_GetPreferredLocales(int *count)
{
    if (count) *count = 1;
    SDL_Locale **arr = (SDL_Locale **)calloc(2, sizeof *arr);
    if (!arr) return NULL;
    SDL_Locale *l = (SDL_Locale *)calloc(1, sizeof *l);
    if (l) { l->language = "en"; l->country = "GB"; }
    arr[0] = l;
    return arr;
}

/* ------------------------------------------------------------------ pad (DualSense via scePad) */
struct PadSample { uint32_t buttons; uint8_t lx, ly, rx, ry, l2, r2; uint8_t pad0[66]; int32_t connected; uint64_t ts; uint8_t ext[16]; uint8_t connected_count; uint8_t pad1[15]; };
struct SDL_Joystick { int index; SDL_JoystickID id; };
struct SDL_Gamepad { struct SDL_Joystick joy; };
static int g_pad_handle = -1;
static int g_pad_user = -1;
static bool g_pad_tried = false;
static uint32_t g_pad_buttons;
static uint8_t g_pad_lx = 128, g_pad_ly = 128, g_pad_rx = 128, g_pad_ry = 128, g_pad_l2 = 0, g_pad_r2 = 0;
static struct SDL_Joystick g_joy = { 0, 1 };
static struct SDL_Gamepad g_pad = { { 0, 1 } };

static void pad_open_try(void)
{
    if (g_pad_tried) return;
    g_pad_tried = true;
    sceUserServiceInitialize(NULL);
    if (sceUserServiceGetInitialUser(&g_pad_user) != 0) g_pad_user = 0;
    scePadInit();
    for (int i = 0; i < 30; i++) {
        g_pad_handle = scePadOpen(g_pad_user, 0, 0, NULL);
        if (g_pad_handle >= 0) break;
        sceKernelUsleep(50000);
    }
    PS5_LOG("scePadOpen user=%d handle=%d", g_pad_user, g_pad_handle);
}
static bool g_pad_pump(void)
{
    pad_open_try();
    if (g_pad_handle < 0) return false;
    struct PadSample s[16];
    int n = scePadRead(g_pad_handle, s, 16);
    if (n <= 0) return false;
    uint32_t bits = 0;
    for (int i = 0; i < n && i < 16; i++) bits |= s[i].buttons;
    static uint32_t last_logged_buttons;
    if (bits != last_logged_buttons) {
        PS5_LOG("pad raw buttons=0x%08x", bits);
        last_logged_buttons = bits;
    }
    g_pad_buttons = bits;
    if (n > 0) {
        const struct PadSample *last = &s[n - 1];
        g_pad_lx = last->lx; g_pad_ly = last->ly; g_pad_rx = last->rx; g_pad_ry = last->ry;
        g_pad_l2 = last->l2; g_pad_r2 = last->r2;
    }
    return true;
}
static SDL_JoystickID SDLCALL *joystick_ids(int *count)
{
    pad_open_try();
    if (count) *count = 1;
    SDL_JoystickID *ids = (SDL_JoystickID *)malloc(sizeof(SDL_JoystickID));
    if (ids) ids[0] = 1;
    return ids;
}
SDL_JoystickID * SDLCALL SDL_GetJoysticks(int *count) { return joystick_ids(count); }
SDL_JoystickID * SDLCALL SDL_GetGamepads(int *count) { return joystick_ids(count); }
int SDLCALL SDL_NumJoysticks(void) { pad_open_try(); return 1; }
bool SDLCALL SDL_IsGameController(int index) { return index == 0; }
bool SDLCALL SDL_IsGamepad(SDL_JoystickID id) { return id == 1; }
SDL_JoystickID SDLCALL SDL_JoystickGetDeviceInstanceID(int index) { return index == 0 ? 1 : 0; }
SDL_JoystickID SDLCALL SDL_JoystickInstanceID(SDL_Joystick *j) { return j ? j->id : 0; }
SDL_JoystickID SDLCALL SDL_GamepadGetID(SDL_Gamepad *g) { return g ? g->joy.id : 0; }
SDL_Joystick * SDLCALL SDL_GameControllerGetJoystick(SDL_Gamepad *g) { return g ? &g->joy : NULL; }
SDL_Joystick * SDLCALL SDL_GetJoystickFromID(SDL_JoystickID id) { return id == 1 ? &g_joy : NULL; }
SDL_Gamepad * SDLCALL SDL_GetGamepadFromID(SDL_JoystickID id) { return id == 1 ? &g_pad : NULL; }
SDL_Gamepad * SDLCALL SDL_GameControllerFromInstanceID(SDL_JoystickID id) { return id == 1 ? &g_pad : NULL; }
bool SDLCALL SDL_IsGameControllerOpen(int index) { (void)index; return true; }
SDL_Gamepad * SDLCALL SDL_GameControllerOpen(int index) { pad_open_try(); return index == 0 ? &g_pad : NULL; }
SDL_Gamepad * SDLCALL SDL_OpenGamepad(SDL_JoystickID id) { pad_open_try(); return id == 1 ? &g_pad : NULL; }
void SDLCALL SDL_GameControllerClose(SDL_Gamepad *g) { (void)g; }
void SDLCALL SDL_CloseGamepad(SDL_Gamepad *g) { (void)g; }
bool SDLCALL SDL_GameControllerGetAttached(SDL_Gamepad *g) { return g != NULL; }
bool SDLCALL SDL_GamepadConnected(SDL_Gamepad *g) { return g != NULL; }
const char * SDLCALL SDL_GameControllerName(SDL_Gamepad *g) { (void)g; return "PS5 Controller"; }
const char * SDLCALL SDL_GetGamepadName(SDL_Gamepad *g) { (void)g; return "PS5 Controller"; }
void SDLCALL SDL_GameControllerUpdate(void) { g_pad_pump(); }
void SDLCALL SDL_UpdateGamepads(void) { g_pad_pump(); }
SDL_GUID SDLCALL SDL_GetJoystickGUIDForID(SDL_JoystickID id) { (void)id; SDL_GUID g; memset(&g, 0, sizeof g); return g; }
void SDLCALL SDL_GUIDToString(SDL_GUID g, char *s, int cb) { (void)g; if (s && cb > 0) snprintf(s, cb, "00000000000000000000000000000000"); }
SDL_GUID SDLCALL SDL_GUIDFromString(const char *s) { (void)s; SDL_GUID g; memset(&g, 0, sizeof g); return g; }
bool SDLCALL SDL_GameControllerHasAxis(SDL_Gamepad *g, SDL_GamepadAxis a)
{
    (void)g; return a >= SDL_GAMEPAD_AXIS_LEFTX && a <= SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
}
bool SDLCALL SDL_GamepadHasAxis(SDL_Gamepad *g, SDL_GamepadAxis a) { return SDL_GameControllerHasAxis(g, a); }
bool SDLCALL SDL_GameControllerHasButton(SDL_Gamepad *g, SDL_GamepadButton b) { (void)g; return b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT; }
bool SDLCALL SDL_GamepadHasButton(SDL_Gamepad *g, SDL_GamepadButton b) { return SDL_GameControllerHasButton(g, b); }

static Sint16 axis_value(SDL_GamepadAxis axis)
{
    g_pad_pump();
    switch (axis) {
    case SDL_GAMEPAD_AXIS_LEFTX: return (Sint16)(((int)g_pad_lx - 128) * 256);
    case SDL_GAMEPAD_AXIS_LEFTY: return (Sint16)(((int)g_pad_ly - 128) * 256);
    case SDL_GAMEPAD_AXIS_RIGHTX: return (Sint16)(((int)g_pad_rx - 128) * 256);
    case SDL_GAMEPAD_AXIS_RIGHTY: return (Sint16)(((int)g_pad_ry - 128) * 256);
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return (Sint16)((int)g_pad_l2 * 128);
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return (Sint16)((int)g_pad_r2 * 128);
    default: return 0;
    }
}
static bool button_value(SDL_GamepadButton b)
{
    g_pad_pump();
    uint32_t bits = g_pad_buttons;
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return (bits & 0x00004000u) != 0; /* Cross */
    case SDL_GAMEPAD_BUTTON_EAST: return (bits & 0x00002000u) != 0;  /* Circle */
    case SDL_GAMEPAD_BUTTON_WEST: return (bits & 0x00008000u) != 0;  /* Square */
    case SDL_GAMEPAD_BUTTON_NORTH: return (bits & 0x00001000u) != 0; /* Triangle */
    case SDL_GAMEPAD_BUTTON_BACK: return (bits & 0x00000001u) != 0;  /* Create */
    case SDL_GAMEPAD_BUTTON_START: return (bits & 0x00000008u) != 0; /* Options */
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return (bits & 0x00000002u) != 0;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return (bits & 0x00000004u) != 0;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return (bits & 0x00000400u) != 0;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return (bits & 0x00000800u) != 0;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return (bits & 0x00000010u) != 0;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return (bits & 0x00000020u) != 0;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return (bits & 0x00000040u) != 0;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return (bits & 0x00000080u) != 0;
    case SDL_GAMEPAD_BUTTON_MISC1: return (bits & 0x00100000u) != 0; /* touchpad click */
    case SDL_GAMEPAD_BUTTON_GUIDE: return (bits & 0x00010000u) != 0; /* PS */
    default: return false;
    }
}
bool SDLCALL SDL_GameControllerGetButton(SDL_Gamepad *g, SDL_GamepadButton b) { return g ? button_value(b) : false; }
bool SDLCALL SDL_GetGamepadButton(SDL_Gamepad *g, SDL_GamepadButton b) { return g ? button_value(b) : false; }
Sint16 SDLCALL SDL_GameControllerGetAxis(SDL_Gamepad *g, SDL_GamepadAxis a) { return g ? axis_value(a) : 0; }
Sint16 SDLCALL SDL_GetGamepadAxis(SDL_Gamepad *g, SDL_GamepadAxis a) { return g ? axis_value(a) : 0; }
SDL_GamepadButton SDLCALL SDL_GameControllerGetButtonFromString(const char *s)
{
    if (!s) return SDL_GAMEPAD_BUTTON_INVALID;
    if (!strcmp(s, "a")) return SDL_GAMEPAD_BUTTON_SOUTH;
    if (!strcmp(s, "b")) return SDL_GAMEPAD_BUTTON_EAST;
    if (!strcmp(s, "x")) return SDL_GAMEPAD_BUTTON_WEST;
    if (!strcmp(s, "y")) return SDL_GAMEPAD_BUTTON_NORTH;
    if (!strcmp(s, "back") || !strcmp(s, "select")) return SDL_GAMEPAD_BUTTON_BACK;
    if (!strcmp(s, "start")) return SDL_GAMEPAD_BUTTON_START;
    if (!strcmp(s, "leftshoulder")) return SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
    if (!strcmp(s, "rightshoulder")) return SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    if (!strcmp(s, "leftstick")) return SDL_GAMEPAD_BUTTON_LEFT_STICK;
    if (!strcmp(s, "rightstick")) return SDL_GAMEPAD_BUTTON_RIGHT_STICK;
    if (!strcmp(s, "dpup")) return SDL_GAMEPAD_BUTTON_DPAD_UP;
    if (!strcmp(s, "dpdown")) return SDL_GAMEPAD_BUTTON_DPAD_DOWN;
    if (!strcmp(s, "dpleft")) return SDL_GAMEPAD_BUTTON_DPAD_LEFT;
    if (!strcmp(s, "dpright")) return SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
    return SDL_GAMEPAD_BUTTON_INVALID;
}
SDL_GamepadButton SDLCALL SDL_GetGamepadButtonFromString(const char *s) { return SDL_GameControllerGetButtonFromString(s); }
SDL_GamepadAxis SDLCALL SDL_GameControllerGetAxisFromString(const char *s)
{
    if (!s) return SDL_GAMEPAD_AXIS_INVALID;
    if (!strcmp(s, "leftx")) return SDL_GAMEPAD_AXIS_LEFTX;
    if (!strcmp(s, "lefty")) return SDL_GAMEPAD_AXIS_LEFTY;
    if (!strcmp(s, "rightx")) return SDL_GAMEPAD_AXIS_RIGHTX;
    if (!strcmp(s, "righty")) return SDL_GAMEPAD_AXIS_RIGHTY;
    if (!strcmp(s, "lefttrigger")) return SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
    if (!strcmp(s, "righttrigger")) return SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
    return SDL_GAMEPAD_AXIS_INVALID;
}
SDL_GamepadAxis SDLCALL SDL_GetGamepadAxisFromString(const char *s) { return SDL_GameControllerGetAxisFromString(s); }
bool SDLCALL SDL_GameControllerRumble(SDL_Gamepad *g, Uint16 lo, Uint16 hi, Uint32 ms) { (void)g; (void)lo; (void)hi; (void)ms; return false; }
bool SDLCALL SDL_RumbleGamepad(SDL_Gamepad *g, Uint16 lo, Uint16 hi, Uint32 ms) { (void)g; (void)lo; (void)hi; (void)ms; return false; }
bool SDLCALL SDL_RumbleJoystick(SDL_Joystick *j, Uint16 lo, Uint16 hi, Uint32 ms) { (void)j; (void)lo; (void)hi; (void)ms; return false; }
bool SDLCALL SDL_GameControllerHasRumble(SDL_Gamepad *g) { (void)g; return true; }
bool SDLCALL SDL_GamepadHasRumble(SDL_Gamepad *g) { (void)g; return true; }

/* ------------------------------------------------------------------ audio (sceAudioOut) */
#define AUDIO_RING_BYTES (1u << 18)
struct SDL_AudioStream
{
    SDL_AudioSpec spec;
    SDL_AudioStreamCallback cb;
    void *user;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    uint8_t *ring;
    unsigned rpos, wpos, count;
    bool paused, quit;
    pthread_t thread;
    bool thread_started;
};

static void *audio_thread(void *arg)
{
    struct SDL_AudioStream *s = (struct SDL_AudioStream *)arg;
    const unsigned frames = 1024;
    const unsigned grain_bytes = frames * 4; /* S16 stereo */
    int handle = sceAudioOutOpen(0xff, 0, 0, frames, s->spec.freq ? s->spec.freq : 48000, 1);
    PS5_LOG("audio thread: handle=%d freq=%d", handle, (int)s->spec.freq);
    int16_t *buf = (int16_t *)calloc(grain_bytes, 1);
    while (!s->quit) {
        if (handle < 0) { sceKernelUsleep(10000); continue; }
        pthread_mutex_lock(&s->lock);
        while (!s->quit && (s->paused || s->count < grain_bytes)) {
            if (s->cb && !s->paused && s->count < grain_bytes) {
                size_t want = grain_bytes - s->count;
                if (want > 4096) want = 4096;
                pthread_mutex_unlock(&s->lock);
                s->cb(s->user, s, (int)want, 0);
                pthread_mutex_lock(&s->lock);
            } else {
                struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 2000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
                pthread_cond_timedwait(&s->cond, &s->lock, &ts);
            }
        }
        if (s->quit) { pthread_mutex_unlock(&s->lock); break; }
        /* copy one grain */
        unsigned first = AUDIO_RING_BYTES - s->rpos;
        if (first > grain_bytes) first = grain_bytes;
        memcpy(buf, s->ring + s->rpos, first);
        if (first < grain_bytes) memcpy((uint8_t *)buf + first, s->ring, grain_bytes - first);
        s->rpos = (s->rpos + grain_bytes) % AUDIO_RING_BYTES;
        s->count -= grain_bytes;
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->lock);
        sceAudioOutOutput(handle, buf);
    }
    if (handle >= 0) { sceAudioOutOutput(handle, NULL); sceAudioOutClose(handle); }
    free(buf);
    return NULL;
}

SDL_AudioStream * SDLCALL SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec, SDL_AudioStreamCallback callback, void *userdata)
{
    (void)devid;
    struct SDL_AudioStream *s = (struct SDL_AudioStream *)calloc(1, sizeof *s);
    if (!s) return NULL;
    if (spec) s->spec = *spec;
    if (s->spec.freq <= 0) s->spec.freq = 48000;
    if (s->spec.channels <= 0) s->spec.channels = 2;
    s->cb = callback; s->user = userdata;
    s->ring = (uint8_t *)malloc(AUDIO_RING_BYTES);
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->cond, NULL);
    s->paused = true;
    sceAudioOutInit();
    if (pthread_create(&s->thread, NULL, audio_thread, s) == 0) {
        s->thread_started = true;
    } else {
        PS5_LOG("audio worker thread creation failed");
    }
    return s;
}
SDL_AudioDeviceID SDLCALL SDL_GetAudioStreamDevice(SDL_AudioStream *s) { return s ? 1 : 0; }
bool SDLCALL SDL_ResumeAudioStreamDevice(SDL_AudioStream *s)
{
    if (!s) return false;
    pthread_mutex_lock(&s->lock); s->paused = false; pthread_cond_broadcast(&s->cond); pthread_mutex_unlock(&s->lock);
    return true;
}
bool SDLCALL SDL_PauseAudioStreamDevice(SDL_AudioStream *s)
{
    if (!s) return false;
    pthread_mutex_lock(&s->lock); s->paused = true; pthread_mutex_unlock(&s->lock);
    return true;
}
bool SDLCALL SDL_PutAudioStreamData(SDL_AudioStream *s, const void *buf, int len)
{
    if (!s || !buf || len <= 0) return s != NULL;
    const uint8_t *p = (const uint8_t *)buf;
    int left = len;
    pthread_mutex_lock(&s->lock);
    while (left > 0) {
        unsigned space = AUDIO_RING_BYTES - s->count;
        if (!space) {
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 5000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&s->cond, &s->lock, &ts);
            space = AUDIO_RING_BYTES - s->count;
            if (!space) continue;
        }
        unsigned chunk = (unsigned)left < space ? (unsigned)left : space;
        unsigned first = AUDIO_RING_BYTES - s->wpos;
        if (first > chunk) first = chunk;
        memcpy(s->ring + s->wpos, p, first);
        if (first < chunk) memcpy(s->ring, p + first, chunk - first);
        s->wpos = (s->wpos + chunk) % AUDIO_RING_BYTES;
        s->count += chunk;
        p += chunk; left -= (int)chunk;
    }
    pthread_cond_broadcast(&s->cond);
    pthread_mutex_unlock(&s->lock);
    return true;
}
int SDLCALL SDL_GetAudioStreamQueued(SDL_AudioStream *s)
{
    if (!s) return 0;
    pthread_mutex_lock(&s->lock); int n = (int)s->count; pthread_mutex_unlock(&s->lock); return n;
}
bool SDLCALL SDL_ClearAudioStream(SDL_AudioStream *s)
{
    if (!s) return false;
    pthread_mutex_lock(&s->lock); s->rpos = s->wpos = s->count = 0; pthread_mutex_unlock(&s->lock);
    return true;
}
void SDLCALL SDL_DestroyAudioStream(SDL_AudioStream *s)
{
    if (!s) return;
    pthread_mutex_lock(&s->lock); s->quit = true; pthread_cond_broadcast(&s->cond); pthread_mutex_unlock(&s->lock);
    if (s->thread_started) pthread_join(s->thread, NULL);
    pthread_mutex_destroy(&s->lock); pthread_cond_destroy(&s->cond);
    free(s->ring); free(s);
}
bool SDLCALL SDL_LockAudioStream(SDL_AudioStream *s) { if (s) pthread_mutex_lock(&s->lock); return true; }
bool SDLCALL SDL_UnlockAudioStream(SDL_AudioStream *s) { if (s) pthread_mutex_unlock(&s->lock); return true; }
bool SDLCALL SDL_GetAudioStreamFormat(SDL_AudioStream *s, SDL_AudioSpec *src, SDL_AudioSpec *dst)
{
    if (!s) return false; if (src) *src = s->spec; if (dst) *dst = s->spec; return true;
}
bool SDLCALL SDL_SetAudioStreamFormat(SDL_AudioStream *s, const SDL_AudioSpec *src, const SDL_AudioSpec *dst)
{
    if (!s) return false; if (src) s->spec = *src; else if (dst) s->spec = *dst; return true;
}

/* SDL2-style device audio API (used by the non-SDL3 path and some helpers) */
static struct SDL_AudioStream *g_legacy_stream;
SDL_AudioDeviceID SDLCALL SDL_OpenAudioDevice(SDL_AudioDeviceID dev, const SDL_AudioSpec *want)
{
    (void)dev;
    if (g_legacy_stream) return 1;
    g_legacy_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, want, NULL, NULL);
    return g_legacy_stream ? 1 : 0;
}
bool SDLCALL SDL_PauseAudioDevice(SDL_AudioDeviceID dev) { (void)dev; if (g_legacy_stream) SDL_PauseAudioStreamDevice(g_legacy_stream); return true; }
void SDLCALL SDL_CloseAudioDevice(SDL_AudioDeviceID dev) { (void)dev; if (g_legacy_stream) { SDL_DestroyAudioStream(g_legacy_stream); g_legacy_stream = NULL; } }
void SDLCALL SDL_ClearQueuedAudio(SDL_AudioDeviceID dev) { (void)dev; if (g_legacy_stream) SDL_ClearAudioStream(g_legacy_stream); }
Uint32 SDLCALL SDL_GetQueuedAudioSize(SDL_AudioDeviceID dev) { (void)dev; return g_legacy_stream ? (Uint32)SDL_GetAudioStreamQueued(g_legacy_stream) : 0; }
bool SDLCALL SDL_QueueAudio(SDL_AudioDeviceID dev, const void *data, Uint32 len) { (void)dev; return g_legacy_stream ? SDL_PutAudioStreamData(g_legacy_stream, data, (int)len) : false; }
void SDLCALL SDL_LockAudioDevice(SDL_AudioDeviceID dev) { (void)dev; if (g_legacy_stream) SDL_LockAudioStream(g_legacy_stream); }
void SDLCALL SDL_UnlockAudioDevice(SDL_AudioDeviceID dev) { (void)dev; if (g_legacy_stream) SDL_UnlockAudioStream(g_legacy_stream); }
bool SDLCALL SDL_GetAudioDeviceFormat(SDL_AudioDeviceID dev, SDL_AudioSpec *spec, int *sample_frames)
{
    (void)dev; if (spec) { memset(spec, 0, sizeof *spec); spec->freq = 48000; spec->channels = 2; spec->format = SDL_AUDIO_S16; }
    if (sample_frames) *sample_frames = 1024; return true;
}
SDL_AudioDeviceID * SDLCALL SDL_GetAudioOutputDevices(int *count) { if (count) *count = 0; return NULL; }
SDL_AudioDeviceID * SDLCALL SDL_GetAudioDevices(int *count) { if (count) *count = 0; return NULL; }
const char * SDLCALL SDL_GetAudioDeviceName(SDL_AudioDeviceID dev) { (void)dev; return "PS5 Audio"; }
SDL_AudioDeviceID SDLCALL SDL_OpenAudioDeviceStream_default(void) { return 1; }

/* ------------------------------------------------------------------ surfaces / renderer stubs */
SDL_Surface * SDLCALL SDL_CreateSurface(int w, int h, SDL_PixelFormat f)
{
    SDL_Surface *s = (SDL_Surface *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->w = w; s->h = h; s->format = f; s->pitch = w * 4; s->pixels = calloc((size_t)w * (size_t)h, 4);
    s->flags = 0; /* allocated pixels are owned by this surface */
    return s;
}
SDL_Surface * SDLCALL SDL_CreateSurfaceFrom(int w, int h, SDL_PixelFormat f, void *pixels, int pitch)
{
    SDL_Surface *s = (SDL_Surface *)calloc(1, sizeof *s);
    if (s) {
        s->w = w; s->h = h; s->format = f; s->pixels = pixels; s->pitch = pitch;
        s->flags = SDL_SURFACE_PREALLOCATED; /* caller retains pixel ownership */
    }
    return s;
}
SDL_Surface * SDLCALL SDL_CreateRGBSurfaceFrom(void *pixels, int w, int h, int depth, int pitch, Uint32 r, Uint32 g, Uint32 b, Uint32 a)
{
    (void)depth; (void)r; (void)g; (void)b; (void)a; return SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, pixels, pitch);
}
SDL_Surface * SDLCALL SDL_ConvertSurface(SDL_Surface *s, SDL_PixelFormat f) { if (!s) return NULL; return SDL_CreateSurface(s->w, s->h, f); }
void SDLCALL SDL_DestroySurface(SDL_Surface *s) { if (s) { if (s->pixels && !(s->flags & SDL_SURFACE_PREALLOCATED)) free(s->pixels); free(s); } }
void SDLCALL SDL_FreeSurface(SDL_Surface *s) { SDL_DestroySurface(s); }
bool SDLCALL SDL_LockSurface(SDL_Surface *s) { (void)s; return true; }
void SDLCALL SDL_UnlockSurface(SDL_Surface *s) { (void)s; }
bool SDLCALL SDL_SetSurfaceBlendMode(SDL_Surface *s, SDL_BlendMode m) { (void)s; (void)m; return true; }
bool SDLCALL SDL_SetSurfaceColorMod(SDL_Surface *s, Uint8 r, Uint8 g, Uint8 b) { (void)s; (void)r; (void)g; (void)b; return true; }
bool SDLCALL SDL_SetSurfaceAlphaMod(SDL_Surface *s, Uint8 a) { (void)s; (void)a; return true; }
bool SDLCALL SDL_GetSurfaceBlendMode(SDL_Surface *s, SDL_BlendMode *m) { (void)s; if (m) *m = SDL_BLENDMODE_NONE; return true; }
bool SDLCALL SDL_GetSurfaceColorMod(SDL_Surface *s, Uint8 *r, Uint8 *g, Uint8 *b) { (void)s; if (r) *r = 255; if (g) *g = 255; if (b) *b = 255; return true; }
bool SDLCALL SDL_GetSurfaceAlphaMod(SDL_Surface *s, Uint8 *a) { (void)s; if (a) *a = 255; return true; }
SDL_Surface * SDLCALL SDL_ScaleSurface(SDL_Surface *s, int w, int h, SDL_ScaleMode m) { (void)w; (void)h; (void)m; return s; }
bool SDLCALL SDL_SaveBMP(SDL_Surface *s, const char *path) { (void)s; (void)path; return false; }
bool SDLCALL SDL_SaveBMP_IO(SDL_Surface *s, SDL_IOStream *io, bool closeio) { (void)s; (void)io; (void)closeio; return false; }
bool SDLCALL SDL_SetSurfaceRLE(SDL_Surface *s, bool on) { (void)s; (void)on; return true; }
bool SDLCALL SDL_FillSurfaceRect(SDL_Surface *s, const SDL_Rect *r, Uint32 c) { (void)s; (void)r; (void)c; return true; }

#include "sdl3_renderer_ps5.inc"

/* ------------------------------------------------------------------ properties / env / process / io / misc stubs */
struct Props { int dummy; };
SDL_PropertiesID SDLCALL SDL_CreateProperties(void) { return (SDL_PropertiesID)calloc(1, sizeof(struct Props)); }
void SDLCALL SDL_DestroyProperties(SDL_PropertiesID p) { free((void *)(uintptr_t)p); }
bool SDLCALL SDL_SetPointerProperty(SDL_PropertiesID p, const char *n, void *v) { (void)p; (void)n; (void)v; return true; }
bool SDLCALL SDL_SetStringProperty(SDL_PropertiesID p, const char *n, const char *v) { (void)p; (void)n; (void)v; return true; }
bool SDLCALL SDL_SetNumberProperty(SDL_PropertiesID p, const char *n, Sint64 v) { (void)p; (void)n; (void)v; return true; }
bool SDLCALL SDL_SetFloatProperty(SDL_PropertiesID p, const char *n, float v) { (void)p; (void)n; (void)v; return true; }
void * SDLCALL SDL_GetPointerProperty(SDL_PropertiesID p, const char *n, void *d) { (void)p; (void)n; return d; }
const char * SDLCALL SDL_GetStringProperty(SDL_PropertiesID p, const char *n, const char *d) { (void)p; (void)n; return d; }
Sint64 SDLCALL SDL_GetNumberProperty(SDL_PropertiesID p, const char *n, Sint64 d) { (void)p; (void)n; return d; }
bool SDLCALL SDL_HasProperty(SDL_PropertiesID p, const char *n) { (void)p; (void)n; return false; }
bool SDLCALL SDL_ClearProperty(SDL_PropertiesID p, const char *n) { (void)p; (void)n; return true; }
SDL_PropertyType SDLCALL SDL_GetPropertyType(SDL_PropertiesID p, const char *n) { (void)p; (void)n; return SDL_PROPERTY_TYPE_INVALID; }
SDL_Environment * SDLCALL SDL_CreateEnvironment(bool empty) { (void)empty; return NULL; }
void SDLCALL SDL_DestroyEnvironment(SDL_Environment *e) { (void)e; }
const char * SDLCALL SDL_GetEnvironmentVariable(SDL_Environment *e, const char *n) { (void)e; return getenv(n); }
bool SDLCALL SDL_SetEnvironmentVariable(SDL_Environment *e, const char *n, const char *v, bool o) { (void)e; (void)o; return setenv(n, v ? v : "", 1) == 0; }
bool SDLCALL SDL_UnsetEnvironmentVariable(SDL_Environment *e, const char *n) { (void)e; return unsetenv(n) == 0; }
const char * SDLCALL SDL_getenv(const char *n) { return getenv(n); }
int SDLCALL SDL_setenv_unsafe(const char *n, const char *v, int o) { return setenv(n, v ? v : "", o) == 0; }
int SDLCALL SDL_unsetenv_unsafe(const char *n) { return unsetenv(n) == 0; }
void SDLCALL SDL_free(void *p) { free(p); }
SDL_IOStream * SDLCALL SDL_IOFromFile(const char *file, const char *mode) { (void)mode; return (SDL_IOStream *)fopen(file, "rb"); }
SDL_IOStream * SDLCALL SDL_IOFromConstMem(const void *m, size_t sz) { (void)m; (void)sz; return NULL; }
SDL_IOStream * SDLCALL SDL_IOFromMem(void *m, size_t sz) { (void)m; (void)sz; return NULL; }
size_t SDLCALL SDL_ReadIO(SDL_IOStream *io, void *ptr, size_t sz) { return io ? fread(ptr, 1, sz, (FILE *)io) : 0; }
size_t SDLCALL SDL_WriteIO(SDL_IOStream *io, const void *ptr, size_t sz) { return io ? fwrite(ptr, 1, sz, (FILE *)io) : 0; }
Sint64 SDLCALL SDL_SeekIO(SDL_IOStream *io, Sint64 off, SDL_IOWhence w) { return io ? fseek((FILE *)io, (long)off, w) : -1; }
Sint64 SDLCALL SDL_TellIO(SDL_IOStream *io) { return io ? ftell((FILE *)io) : -1; }
bool SDLCALL SDL_CloseIO(SDL_IOStream *io) { if (io) fclose((FILE *)io); return true; }
SDL_IOStatus SDLCALL SDL_GetIOStatus(SDL_IOStream *io) { (void)io; return SDL_IO_STATUS_READY; }
Sint64 SDLCALL SDL_GetIOSize(SDL_IOStream *io) { if (!io) return -1; long cur = ftell((FILE *)io); fseek((FILE *)io, 0, SEEK_END); long e = ftell((FILE *)io); fseek((FILE *)io, cur, SEEK_SET); return e; }
bool SDLCALL SDL_OpenURL(const char *url) { (void)url; return false; }
bool SDLCALL SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags flags, const char *title, const char *msg, SDL_Window *w) { (void)flags; (void)w; PS5_LOG("msgbox: %s: %s", title ? title : "", msg ? msg : ""); return true; }
bool SDLCALL SDL_ShowMessageBox(const SDL_MessageBoxData *d, int *id) { (void)d; if (id) *id = 0; return false; }
void SDLCALL SDL_ShowOpenFileDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *w, const SDL_DialogFileFilter *f, int nf, const char *dir, bool multi) { (void)cb; (void)ud; (void)w; (void)f; (void)nf; (void)dir; (void)multi; }
void SDLCALL SDL_ShowSaveFileDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *w, const SDL_DialogFileFilter *f, int nf, const char *dir) { (void)cb; (void)ud; (void)w; (void)f; (void)nf; (void)dir; }
void SDLCALL SDL_ShowOpenFolderDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *w, const char *dir, bool multi) { (void)cb; (void)ud; (void)w; (void)dir; (void)multi; }
SDL_Process * SDLCALL SDL_CreateProcessWithProperties(SDL_PropertiesID p) { (void)p; return NULL; }
SDL_Process * SDLCALL SDL_CreateProcess(const char *const *args, bool inherit) { (void)args; (void)inherit; return NULL; }
bool SDLCALL SDL_KillProcess(SDL_Process *p, bool force) { (void)p; (void)force; return false; }
bool SDLCALL SDL_WaitProcess(SDL_Process *p, bool block, int *exitcode) { (void)p; (void)block; if (exitcode) *exitcode = -1; return false; }
void SDLCALL SDL_DestroyProcess(SDL_Process *p) { (void)p; }
void * SDLCALL SDL_GetAndroidActivity(void) { return NULL; }
void * SDLCALL SDL_GetAndroidJNIEnv(void) { return NULL; }
void * SDLCALL SDL_GetAndroidExternalStoragePath(void) { return NULL; }
void * SDLCALL SDL_GetAndroidCachePath(void) { return NULL; }

#if defined(PS5_HAVE_RADV)
#include "sdl3_vulkan_ps5.inc"
#else
/* Vulkan stubs (the Vulkan backend is inert without PSX_HAVE_VULKAN) */
bool SDLCALL SDL_Vulkan_LoadLibrary(const char *path) { (void)path; return false; }
void SDLCALL SDL_Vulkan_UnloadLibrary(void) { }
void * SDLCALL SDL_Vulkan_GetVkGetInstanceProcAddr(void) { return NULL; }
const char * const * SDLCALL SDL_Vulkan_GetInstanceExtensions(Uint32 *count)
{
    if (count) *count = 0; return NULL;
}
bool SDLCALL SDL_Vulkan_CreateSurface(SDL_Window *w, void *instance, void *alloc, Uint64 *surface) { (void)w; (void)instance; (void)alloc; (void)surface; return false; }
void SDLCALL SDL_Vulkan_DestroySurface(void *instance, Uint64 surface, void *alloc) { (void)instance; (void)surface; (void)alloc; }
bool SDLCALL SDL_Vulkan_GetDrawableSize(SDL_Window *w, int *width, int *height) { return SDL_GL_GetDrawableSize(w, width, height); }
bool SDLCALL SDL_Vulkan_GetPresentationSupport(void *instance, void *phys, Uint32 idx) { (void)instance; (void)phys; (void)idx; return false; }
#endif

/* error-reporting hook for SDL_assert */
SDL_AssertState SDLCALL SDL_ReportAssertion(SDL_AssertData *data, const char *func, const char *file, int line)
{
    (void)func; (void)file; (void)line;
    if (data) PS5_LOG("SDL assert: %s", data->condition ? data->condition : "?");
    return SDL_ASSERTION_IGNORE;
}
void SDLCALL SDL_LogMessageV(int category, SDL_LogPriority priority, const char *fmt, va_list ap)
{
    (void)category; (void)priority; char b[512]; vsnprintf(b, sizeof b, fmt, ap); fputs(b, stdout);
}
void SDLCALL SDL_LogMessage(int category, SDL_LogPriority priority, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); SDL_LogMessageV(category, priority, fmt, ap); va_end(ap);
}
void SDLCALL SDL_Log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); SDL_LogMessageV(0, SDL_LOG_PRIORITY_INFO, fmt, ap); va_end(ap); }
void SDLCALL SDL_LogError(int c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); SDL_LogMessageV(c, SDL_LOG_PRIORITY_ERROR, fmt, ap); va_end(ap); }
void SDLCALL SDL_LogWarn(int c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); SDL_LogMessageV(c, SDL_LOG_PRIORITY_WARN, fmt, ap); va_end(ap); }
void SDLCALL SDL_LogInfo(int c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); SDL_LogMessageV(c, SDL_LOG_PRIORITY_INFO, fmt, ap); va_end(ap); }
void SDLCALL SDL_LogDebug(int c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); SDL_LogMessageV(c, SDL_LOG_PRIORITY_DEBUG, fmt, ap); va_end(ap); }
void SDLCALL SDL_LogVerbose(int c, const char *fmt, ...) { va_list ap; va_start(ap, fmt); SDL_LogMessageV(c, SDL_LOG_PRIORITY_VERBOSE, fmt, ap); va_end(ap); }
bool SDLCALL SDL_FlashWindow(SDL_Window *w, SDL_FlashOperation op) { (void)w; (void)op; return true; }
bool SDLCALL SDL_ClipboardHasText(void) { return false; }
bool SDLCALL SDL_SetClipboardText(const char *t) { (void)t; return false; }
char * SDLCALL SDL_GetClipboardText(void) { return NULL; }
SDL_SystemTheme SDLCALL SDL_GetSystemTheme(void) { return SDL_SYSTEM_THEME_DARK; }
bool SDLCALL SDL_StartTextInput(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_StopTextInput(SDL_Window *w) { (void)w; return true; }
bool SDLCALL SDL_TextInputActive(SDL_Window *w) { (void)w; return false; }
bool SDLCALL SDL_StartTextInputWithProperties(SDL_Window *w, SDL_PropertiesID p) { (void)w; (void)p; return true; }
bool SDLCALL SDL_IsTextInputActive(void) { return false; }

/* ------------------------------------------------------------------ extra SDL3 functions referenced by the runtime */
int SDLCALL SDL_atoi(const char *str) { return atoi(str); }
int SDLCALL SDL_strcmp(const char *a, const char *b) { return strcmp(a, b); }
SDL_JoystickID SDLCALL SDL_AttachVirtualJoystick(const SDL_VirtualJoystickDesc *desc) { (void)desc; return 0; }
bool SDLCALL SDL_SetJoystickVirtualAxis(SDL_Joystick *j, int axis, Sint16 value) { (void)j; (void)axis; (void)value; return true; }
bool SDLCALL SDL_SetJoystickVirtualButton(SDL_Joystick *j, int button, bool down) { (void)j; (void)button; (void)down; return true; }
bool SDLCALL SDL_SetJoystickVirtualHat(SDL_Joystick *j, int hat, Uint8 value) { (void)j; (void)hat; (void)value; return true; }
SDL_Joystick * SDLCALL SDL_GetGamepadJoystick(SDL_Gamepad *g) { return g ? &g->joy : NULL; }
SDL_GUID SDLCALL SDL_GetJoystickGUID(SDL_Joystick *j) { (void)j; SDL_GUID g; memset(&g, 0, sizeof g); return g; }
SDL_JoystickID SDLCALL SDL_GetJoystickID(SDL_Joystick *j) { return j ? j->id : 0; }
SDL_Joystick * SDLCALL SDL_OpenJoystick(SDL_JoystickID id) { pad_open_try(); return id == 1 ? &g_joy : NULL; }
bool SDLCALL SDL_GetRenderDrawBlendMode(SDL_Renderer *r, SDL_BlendMode *m) { (void)r; if (m) *m = SDL_BLENDMODE_BLEND; return true; }
bool SDLCALL SDL_GL_DestroyContext(SDL_GLContext c) { SDL_GL_DeleteContext(c); return true; }
SDL_Window * SDLCALL SDL_GL_GetCurrentWindow(void) { return g_window; }
int SDLCALL SDL_PeepEvents(SDL_Event *events, int numevents, SDL_EventAction action, Uint32 minType, Uint32 maxType)
{
    (void)events; (void)numevents; (void)action; (void)minType; (void)maxType; return 0;
}
bool SDLCALL SDL_RenderGeometry(SDL_Renderer *r, SDL_Texture *t, const SDL_Vertex *v, int nv, const int *idx, int ni)
{
    (void)r; (void)t; (void)v; (void)nv; (void)idx; (void)ni; return true;
}
bool SDLCALL SDL_RenderViewportSet(SDL_Renderer *r) { (void)r; return false; }
bool SDLCALL SDL_SetCurrentThreadPriority(SDL_ThreadPriority p) { (void)p; return true; }
