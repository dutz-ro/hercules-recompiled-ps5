#include "gpu_hd_textures.h"
#include "gpu_gl_renderer.h"
#include "gpu_vk_renderer.h"
#include <cstdio>
#include <cstring>

extern "C" {
void gl_renderer_set_hd_texture_mode(int enabled) { (void)enabled; }
void gl_renderer_clear_hd_texture_cache(void) {}
int gl_renderer_hd_texture_cached(uint64_t key, uint64_t generation,
                                  uint32_t* width, uint32_t* height) {
    (void)key; (void)generation; (void)width; (void)height; return 0;
}
void gl_renderer_render_thread_sync(const char* reason) { (void)reason; }
void vk_renderer_set_hd_texture_mode(int enabled) { (void)enabled; }
void vk_renderer_clear_hd_texture_cache(void) {}
int vk_renderer_hd_texture_cached(uint64_t key, uint64_t generation,
                                  uint32_t* width, uint32_t* height) {
    (void)key; (void)generation; (void)width; (void)height; return 0;
}
void psx_dbgov_service(void) {}
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s configure ROOT | off | bad ROOT\n", argv[0]);
        return 2;
    }
    char error[512] = {};
    if (!std::strcmp(argv[1], "configure")) {
        const int ok = gpu_hd_textures_configure(argv[2], 1, 0, error, sizeof error);
        GpuHdTextureDiag diag{};
        gpu_hd_textures_get_diag(&diag);
        std::printf("configure ok=%d active=%d repl=%d count=%d root=%s diag=%s error=%s\n",
                    ok, diag.active, diag.replacements, diag.replacement_count, diag.root ? diag.root : "",
                    diag.diagnostic ? diag.diagnostic : "", error);
        gpu_hd_textures_shutdown();
        return ok ? 0 : 1;
    }
    if (!std::strcmp(argv[1], "off")) {
        gpu_hd_textures_shutdown();
        GpuHdTextureDiag diag{};
        gpu_hd_textures_get_diag(&diag);
        std::printf("off active=%d repl=%d\n", diag.active, diag.replacements);
        return 0;
    }
    if (!std::strcmp(argv[1], "bad")) {
        const int ok = gpu_hd_textures_configure(argv[2], 1, 0, error, sizeof error);
        GpuHdTextureDiag diag{};
        gpu_hd_textures_get_diag(&diag);
        std::printf("bad ok=%d active=%d error=%s\n", ok, diag.active, error);
        return ok ? 1 : 0;
    }
    return 2;
}
