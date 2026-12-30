// Host stub for tests/test_fps_overlay_default.py: captures the environment
// herc_ps5_main.c hands to the renamed runtime main().
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

extern "C" {
int herc_ps5_entry_main(void);
FILE* __stderrp = nullptr;
FILE* __stdoutp = nullptr;
int sceKernelUsleep(unsigned int us) { usleep(us); return 0; }
int sceKernelDebugOutText(int, const char *) { return 0; }
int sceSystemServiceLoadExec(const char *, const char **) { _exit(0); }
int herc_main_cpp(int argc, char **argv) asm("_Z9herc_mainiPPc");
int herc_main_cpp(int argc, char **argv) {
    (void)argc; (void)argv;
    const char *e = getenv("PSX_FPS_TELEMETRY");
    printf("FPS_ENV=%s\n", e ? e : "<unset>");
    fflush(stdout);
    return 0;
}
}

extern "C" bool SDL_Init(SDL_InitFlags) { return false; }
extern "C" SDL_Window* SDL_CreateWindow(const char*, int, int, SDL_WindowFlags) { return nullptr; }
extern "C" const char* SDL_GetError(void) { return "stub"; }
extern "C" SDL_GLContext SDL_GL_CreateContext(SDL_Window*) { return nullptr; }
extern "C" bool SDL_GL_SwapWindow(SDL_Window*) { return false; }
extern "C" void SDL_Quit(void) {}

int main(void) {
    __stdoutp = stdout;
    __stderrp = stderr;
    return herc_ps5_entry_main();
}
