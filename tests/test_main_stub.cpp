#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

extern "C" {
int herc_ps5_entry_main(void);
FILE* __stderrp = nullptr;
FILE* __stdoutp = nullptr;
int sceKernelUsleep(unsigned int us) { usleep(us); return 0; }
int sceKernelDebugOutText(int, const char*) { return 0; }
int sceSystemServiceLoadExec(const char*, const char**) { _exit(0); }
int herc_main_cpp(int argc, char** argv) asm("_Z9herc_mainiPPc");
int herc_main_cpp(int argc, char** argv) {
    printf("HERC_MAIN_CALLED argc=%d argv0=%s data=%s tmp=%s cache=%s keybinds=%s\n",
           argc, argv && argv[0] ? argv[0] : "",
           getenv("PSX_DATA_DIR") ? getenv("PSX_DATA_DIR") : "",
           getenv("TMPDIR") ? getenv("TMPDIR") : "",
           getenv("XDG_CACHE_HOME") ? getenv("XDG_CACHE_HOME") : "",
           getenv("PSX_KEYBINDS_INI") ? getenv("PSX_KEYBINDS_INI") : "");
    fprintf(stderr, "HERC_STDERR_OK\n");
    fflush(NULL);
    return 3;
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
