/* gpu_vk_renderer.c — hardware Vulkan renderer backend.  See gpu_vk_renderer.h.
 *
 * GPU-authoritative VRAM (mirrors the GL backend's model): the canonical copy of
 * VRAM is a Vulkan image (s_vram_img, RGBA8, 1024*S x 512*S).  A CPU mirror is
 * kept only for readback (screenshots / debug server / 24-bit FMV present) and
 * is synced lazily.  Present blits the displayed region straight from the VRAM
 * image to the swapchain — no per-frame readback.
 *
 * Vulkan is loaded entirely at runtime (SDL_Vulkan_LoadLibrary +
 * vkGetInstanceProcAddr), so the exe never link-depends on vulkan-1 and falls
 * back to software when no ICD is present.
 *
 * BUILD STATUS: instance/device/swapchain + VRAM image + fills + CPU<->VRAM
 * transfers + present are implemented; geometry pipelines (triangles/rects/
 * lines), texturing/CLUT, mask-bit, semi-transparency, SSAA and the native-wide
 * compositor are added in later phases — those vtable entries currently abort
 * via psx_fatal_halt rather than silently no-op (no stubs).
 */

#include "gpu.h"
#include "gpu_render.h"
#include "gpu_vk_renderer.h"
#include "gpu_sw_renderer.h"
#include "gpu_hd_textures.h"
#include "host_osd.h"
#include "psx_game_menu.h"
#include "psx_savestate_menu.h"
#include "psx_rewind.h"
#include "crash_trace.h"
#include "gpu_vk_upload.h"
#include "herc_telemetry.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#if !defined(PSX_HAVE_VULKAN)
/* Vulkan SDK headers/glslc were not found at configure time: compile an inert
 * backend so the runtime still builds and simply falls back to software. */
int  vk_renderer_init_context(struct SDL_Window *win) { (void)win; return 0; }
void vk_renderer_shutdown(void) {}
int  vk_renderer_present_vram(int a,int b,int c,int d,int e,int f){(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;return 0;}
int  vk_renderer_present_wide(int a,int b,int c,int d){(void)a;(void)b;(void)c;(void)d;return 0;}
void vk_renderer_present_cpu(const uint32_t*p,int w,int h,int l,int f){(void)p;(void)w;(void)h;(void)l;(void)f;}
void vk_renderer_present_blank(void){}
void vk_renderer_request_final_frame_capture(const char *path){(void)path;}
void vk_renderer_sync_cpu(void){}
void vk_renderer_restage_vram_after_savestate(void){}
void vk_renderer_set_present_mode(int m){(void)m;}
void vk_renderer_set_display_aspect(int n,int d){(void)n;(void)d;}
void vk_renderer_set_hd_texture_mode(int enabled){(void)enabled;}
void vk_renderer_clear_hd_texture_cache(void){}
int  vk_renderer_hd_texture_cached(uint64_t key,uint64_t generation,uint32_t* width,uint32_t* height){(void)key;(void)generation;(void)width;(void)height;return 0;}
int  vk_perf_json(char *out,int cap,int count){(void)count; return cap>2?snprintf(out,cap,"[]"):0;}
const GpuRenderBackend *vk_backend_get(void) { return 0; }

#else  /* PSX_HAVE_VULKAN */

#include "psx_sdl.h"
#if defined(PSX_SDL3)
#include <SDL3/SDL_vulkan.h>
#else
#include <SDL_vulkan.h>
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vk_shaders_spv.h"   /* generated: spv_geo_vert/frag, spv_geo_tex_vert/frag,
                               *            spv_pack_comp, spv_blit_vert/frag */

#define VRAM_W 1024
#define VRAM_H 512

static int s_aspect_num = 4, s_aspect_den = 3;

void vk_renderer_set_display_aspect(int num, int den) {
    if (num <= 0 || den <= 0) { num = 4; den = 3; }
    s_aspect_num = num; s_aspect_den = den;
}

/* ---- dynamic loader ---------------------------------------------------- */
/* vkGetInstanceProcAddr comes from SDL; everything else is loaded through it
 * (global/instance scope) or vkGetDeviceProcAddr (device scope). */
static PFN_vkGetInstanceProcAddr p_vkGetInstanceProcAddr;
static PFN_vkGetDeviceProcAddr   p_vkGetDeviceProcAddr;

#define VK_GLOBAL_FUNCS(X) \
    X(vkCreateInstance) \
    X(vkEnumerateInstanceExtensionProperties) \
    X(vkEnumerateInstanceLayerProperties)

#define VK_INSTANCE_FUNCS(X) \
    X(vkDestroyInstance) \
    X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    X(vkCreateDevice) \
    X(vkDestroySurfaceKHR)

#define VK_DEVICE_FUNCS(X) \
    X(vkDestroyDevice) \
    X(vkGetDeviceQueue) \
    X(vkDeviceWaitIdle) \
    X(vkQueueWaitIdle) \
    X(vkCreateSwapchainKHR) \
    X(vkDestroySwapchainKHR) \
    X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) \
    X(vkQueuePresentKHR) \
    X(vkCreateImageView) \
    X(vkDestroyImageView) \
    X(vkCreateImage) \
    X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) \
    X(vkCreateBuffer) \
    X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) \
    X(vkAllocateMemory) \
    X(vkFreeMemory) \
    X(vkMapMemory) \
    X(vkUnmapMemory) \
    X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) \
    X(vkResetCommandPool) \
    X(vkAllocateCommandBuffers) \
    X(vkFreeCommandBuffers) \
    X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) \
    X(vkResetCommandBuffer) \
    X(vkQueueSubmit) \
    X(vkCreateSemaphore) \
    X(vkDestroySemaphore) \
    X(vkCreateFence) \
    X(vkDestroyFence) \
    X(vkWaitForFences) \
    X(vkResetFences) \
    X(vkCmdPipelineBarrier) \
    X(vkCmdClearColorImage) \
    X(vkCmdClearDepthStencilImage) \
    X(vkCmdCopyBufferToImage) \
    X(vkCmdCopyImageToBuffer) \
    X(vkCmdBlitImage) \
    X(vkCmdCopyImage) \
    X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) \
    X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) \
    X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) \
    X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) \
    X(vkCreateSampler) \
    X(vkDestroySampler) \
    X(vkCmdBeginRenderPass) \
    X(vkCmdEndRenderPass) \
    X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) \
    X(vkCmdBindDescriptorSets) \
    X(vkCmdPushConstants) \
    X(vkCmdSetViewport) \
    X(vkCmdSetScissor) \
    X(vkCmdSetStencilReference) \
    X(vkCmdDispatch) \
    X(vkCmdDraw) \
    X(vkCmdClearAttachments)

#define DECL_FP(n) static PFN_##n p_##n;
VK_GLOBAL_FUNCS(DECL_FP)
VK_INSTANCE_FUNCS(DECL_FP)
VK_DEVICE_FUNCS(DECL_FP)
#undef DECL_FP

/* ---- state ------------------------------------------------------------- */
static SDL_Window      *s_win;
static VkInstance       s_instance;
static VkSurfaceKHR     s_surface;
static VkPhysicalDevice s_phys;
static VkDevice         s_dev;
static uint32_t         s_qfam = 0;       /* graphics+present queue family */
static VkQueue          s_queue;
static VkCommandPool    s_cmd_pool;       /* present command buffers */
static VkCommandPool    s_work_pool;      /* one-shot work CBs (reset at gpu_sync) */
static int              s_work_pending;   /* submitted work not yet waited */
static VkPhysicalDeviceMemoryProperties s_memprops;

/* Staging buffers whose GPU consumption is still in flight; freed at gpu_sync
 * after the queue goes idle (work is submitted without per-op waits now). */
#define PENDING_STAGING_MAX 1024
static VkBuffer       s_pending_buf[PENDING_STAGING_MAX];
static VkDeviceMemory s_pending_mem[PENDING_STAGING_MAX];
static int            s_pending_n;

#define STAGING_CACHE_MAX 16
typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    VkDeviceSize size;
    void *map;
    int busy;
} StagingCacheEntry;
static StagingCacheEntry s_staging_cache[STAGING_CACHE_MAX];

static void staging_release(VkBuffer buf, VkDeviceMemory mem) {
    for (int i = 0; i < STAGING_CACHE_MAX; ++i) {
        if (s_staging_cache[i].buf == buf && s_staging_cache[i].mem == mem) {
            s_staging_cache[i].busy = 0;
            return;
        }
    }
    p_vkUnmapMemory(s_dev, mem);
    p_vkDestroyBuffer(s_dev, buf, NULL);
    p_vkFreeMemory(s_dev, mem, NULL);
}

static void staging_destroy(VkBuffer buf, VkDeviceMemory mem) {
    for (int i = 0; i < STAGING_CACHE_MAX; ++i) {
        StagingCacheEntry *entry = &s_staging_cache[i];
        if (entry->buf == buf && entry->mem == mem) {
            if (entry->map) p_vkUnmapMemory(s_dev, mem);
            p_vkDestroyBuffer(s_dev, buf, NULL);
            p_vkFreeMemory(s_dev, mem, NULL);
            memset(entry, 0, sizeof *entry);
            return;
        }
    }
    p_vkUnmapMemory(s_dev, mem);
    p_vkDestroyBuffer(s_dev, buf, NULL);
    p_vkFreeMemory(s_dev, mem, NULL);
}

static VkSwapchainKHR   s_swapchain;
static VkFormat         s_sc_format;
static VkExtent2D       s_sc_extent;
static uint32_t         s_sc_count;
static int              s_sc_capture_supported;   /* swapchain created with TRANSFER_SRC */
static VkImage          s_sc_images[8];
static int              s_present_mode_req = 1;   /* 1 tear-free, 0 IMMEDIATE, -1 MAILBOX */

/* Per-frame sync (double-buffered command recording). */
#define VK_FRAMES 2
static VkCommandBuffer  s_cmd[VK_FRAMES];
static VkSemaphore      s_sem_acquire[VK_FRAMES];
static VkSemaphore      s_sem_render[VK_FRAMES];
static VkFence          s_fence[VK_FRAMES];
static uint32_t         s_frame_idx;

/* GPU-authoritative VRAM image + CPU mirror. */
static int        s_scale = 1;
static VkImage    s_vram_img;
static VkDeviceMemory s_vram_mem;
static VkImageLayout s_vram_layout = VK_IMAGE_LAYOUT_UNDEFINED;  /* tracked */
static uint16_t  *s_vram;                 /* gpu.c's CPU VRAM array (1024x512) */
static int        s_cpu_dirty;            /* CPU mirror stale vs GPU image */

static int        s_ready;                /* full pipeline ready (Phase 2+) */
static int        s_ctx_ok;              /* instance/device/swapchain up */

static int        s_texfilter;

/* ---- geometry / render targets ----------------------------------------- */
static VkImageView     s_vram_view;       /* RGBA8 hr render target view */
static VkRenderPass    s_rpass;           /* color (hr) + depth/stencil */
static VkFramebuffer   s_fbo;

/* Native R16_UINT raw VRAM mirror: the canonical 1555 bits, sampled in the
 * textured fragment shader (CLUT decode needs the exact index bits, which the
 * lossy RGBA8 image cannot provide) and read back to the CPU mirror. Kept
 * coherent with the hr render target by the PACK compute pass. */
static VkImage         s_raw_img;
static VkDeviceMemory  s_raw_mem;
static VkImageView     s_raw_view;
static VkImageLayout   s_raw_layout = VK_IMAGE_LAYOUT_UNDEFINED;

/* Depth/stencil attachment: stencil bit0 mirrors VRAM bit15 (mask). */
static VkImage         s_ds_img;
static VkDeviceMemory  s_ds_mem;
static VkImageView     s_ds_view;
static VkFormat        s_ds_format;
/* Both candidate formats (D24S8 / D32S8) are COMBINED depth+stencil: views,
 * barriers and image clears must name BOTH aspects unless
 * separateDepthStencilLayouts is enabled (it is not). Stencil-only leaves the
 * depth half in UNDEFINED; on AMD (no D24S8 -> D32S8) depth and stencil share
 * compression metadata. */
#define DS_ASPECT (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)

/* Scratch hr image for VRAM->VRAM copies (resolves overlap). */
static VkImage         s_scratch_img;
static VkDeviceMemory  s_scratch_mem;
static VkImageView     s_scratch_view;
static VkImageLayout   s_scratch_layout = VK_IMAGE_LAYOUT_UNDEFINED;

/* Native-res RGBA8 upload staging image (CPU->VRAM blit source). */
static VkImage         s_up_img;
static VkDeviceMemory  s_up_mem;
static VkImageView     s_up_view;
static VkImageLayout   s_up_layout = VK_IMAGE_LAYOUT_UNDEFINED;

/* Samplers + descriptor sets. One nearest sampler serves every fetch. */
/* ---- native-wide compositor surfaces (mirrors the GL backend) -----------
 * Canonical VRAM (the hr image) stays 100% faithful; framebuffer-targeting
 * batches are ALSO drawn into a per-base_x wide surface, x-translated in the
 * vertex shader via the existing u_xoff/u_xhalf push constants. Each surface
 * carries its OWN depth-stencil image (PSX mask-bit mirror; Part-A lesson:
 * never render stencil-enabled passes into a stencil-less target) and its own
 * VkFramebuffer on the SHARED render pass, so every existing pipeline works
 * unchanged. The mirror is appended to the SAME one-shot command buffer as the
 * canonical pass — one extra render pass per flushed batch, no extra submits. */
#define VK_WIDE_MAX_SURF 4
static VkImage        s_wide_img[VK_WIDE_MAX_SURF];
static VkDeviceMemory s_wide_mem[VK_WIDE_MAX_SURF];
static VkImageView    s_wide_view[VK_WIDE_MAX_SURF];
static VkImage        s_wide_ds_img[VK_WIDE_MAX_SURF];
static VkDeviceMemory s_wide_ds_mem[VK_WIDE_MAX_SURF];
static VkImageView    s_wide_ds_view[VK_WIDE_MAX_SURF];
static VkFramebuffer  s_wide_fb[VK_WIDE_MAX_SURF];
static VkImageLayout  s_wide_layout[VK_WIDE_MAX_SURF];
static int            s_wide_base[VK_WIDE_MAX_SURF] = { -1, -1, -1, -1 };
static int            s_wide_w = 0;        /* wide width (native px); 0 = disabled */
static int            s_wide_offset = 0;   /* centering OFFSET (native px) */
static int            s_wide_cur = -1;     /* active mirror surface index, -1 = none */
static int            s_wide_cur_base = 0;
static void wide_free_all(void);           /* defined with the wide helpers below */

static VkSampler       s_samp;
static VkDescriptorPool s_dpool;
static VkDescriptorSetLayout s_dsl_tex;   /* binding0: raw usampler2D (frag) */
static VkDescriptorSetLayout s_dsl_pack;  /* binding0: hr sampler, binding1: raw storage (compute) */
static VkDescriptorSetLayout s_dsl_blit;  /* binding0: src sampler (frag) */
static VkDescriptorSet s_ds_tex;
static VkDescriptorSet s_ds_pack;
/* Blit src image is rebound per blit; a ring of sets avoids updating a set still
 * in flight (work is no longer waited per-op). Cycled within a frame; the index
 * resets at gpu_sync (which waits the queue idle). */
#define BLIT_DESC_RING 64
static VkDescriptorSet s_ds_blit_ring[BLIT_DESC_RING];
static int s_ds_blit_idx;

/* ---- runtime HD texture atlas (Vulkan) --------------------------------- */
/* Decoded pack replacements live in up to four lazily allocated 4096x4096
 * RGBA8 atlas pages, sampled with texelFetch from bindings 1..4 of s_ds_tex.
 * The per-vertex hd_mode selects the page (alpha_mode + 16*slot) and
 * hd_atlas carries the entry rectangle, so one batch can mix entries from all
 * pages and native-VRAM fallbacks without descriptor rebinds. */
#define VK_HD_PAGES 4
#define VK_HD_PAGE_DIM 4096
#define VK_HD_HASH_BUCKETS 16384
#define VK_HD_ENTRY_CAP 8192
typedef struct VkHdPage {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkImageLayout layout;
    uint32_t shelf_x, shelf_y, shelf_h;
    uint64_t last_use;
    unsigned entries;
    int allocated;
} VkHdPage;
typedef struct VkHdEntry {
    uint64_t generation, key, last_use;
    uint32_t width, height, atlas_x, atlas_y;
    int32_t page;
    int32_t hash_next;
    uint8_t live;
} VkHdEntry;
static VkHdPage s_hd_pages[VK_HD_PAGES];
static VkHdEntry s_hd_entries[VK_HD_ENTRY_CAP];
static int32_t s_hd_hash[VK_HD_HASH_BUCKETS];
static VkImage s_hd_dummy_img;
static VkDeviceMemory s_hd_dummy_mem;
static VkImageView s_hd_dummy_view;
static VkImageLayout s_hd_dummy_layout = VK_IMAGE_LAYOUT_UNDEFINED;
static uint64_t s_hd_clock;
static int s_hd_cpu_ready;
/* While replacements are enabled, CPU VRAM stays the authoritative native
 * copy (software mirror draws every primitive); GPU draws present HD/native
 * pixels into the VRAM image and never pack HD pixels back into raw/native. */
static int s_hd_native_authority;

/* ---- lightweight HD-submission and present-interval stats ---------------
 * Aggregated in fixed counters; no per-frame heap allocation. A one-shot
 * summary is logged automatically once successful presentations span 120 s
 * (monotonic elapsed since the first present), with or without a capture
 * marker; marker capture still logs its own pre-capture summary. */
typedef struct {
    uint64_t acquire_calls, acquire_ok, acquire_fail;
    uint64_t authority_off_tris;
    uint64_t native_acquire_fail_tris, native_unsupported_tris;
    uint64_t f_no_session, f_no_replacements, f_semi_no_st, f_bad_query;
    uint64_t f_alloc, f_no_match, f_decode_not_ready, f_compose_not_ready;
    uint64_t f_compose_failed, f_exception, f_other;
    uint64_t atlas_tris, native_tris, bank_tris;
    uint64_t atlas_verts, native_verts, bank_verts;
    uint64_t batches_atlas, batches_native, batches_mixed, batches_bank;
    uint64_t tex_batches, vk_draws, wide_batches;
    uint64_t pending_atlas_tris, pending_native_tris, pending_bank_tris;
    uint64_t cache_fastpath_hits, cache_hits, cache_misses;
    uint64_t cache_clear_calls, cache_clear_entries;
    uint64_t uploads, upload_bytes;
    uint64_t pages_alloc_events, page_resets, evictions;
    uint64_t fail_size, fail_not_ready, fail_slot, fail_staging, fail_page;
} VkHdStats;
static VkHdStats s_hdstat;

#define VK_PRES_HIST_N 4096
#define VK_PRES_HIST_NS 100000ULL        /* 0.1 ms histogram bucket */
#define VK_PRES_WARMUP_NS 60000000000ULL /* 60 s warmup */
#define VK_PRES_AUTO_STATS_NS 120000000000ULL /* one-shot auto summary */
/* Post-warmup and whole-active histograms; startup uses exact min/max too. */
static uint64_t s_pres_hist[VK_PRES_HIST_N];
static uint64_t s_pres_hist_overflow;
static uint64_t s_pres_all_hist[VK_PRES_HIST_N];
static uint64_t s_pres_all_hist_overflow;
static uint64_t s_pres_first_ns, s_pres_prev_ns, s_pres_last_ns;
static uint64_t s_pres_total, s_pres_intervals_all, s_pres_all_sum_ns;
static uint64_t s_pres_all_min_ns, s_pres_all_max_ns;
static uint64_t s_pres_all_over33, s_pres_all_over100;
static uint64_t s_pres_startup_intervals, s_pres_startup_sum_ns;
static uint64_t s_pres_startup_min_ns, s_pres_startup_max_ns;
static uint64_t s_pres_startup_over33, s_pres_startup_over100;
static uint64_t s_pres_startup_end_ns;   /* elapsed since first, last startup interval */
static uint64_t s_pres_post_start_ns, s_pres_post_end_ns;
static uint64_t s_pres_post_intervals, s_pres_post_sum_ns;
static uint64_t s_pres_post_min_ns, s_pres_post_max_ns;
static uint64_t s_pres_post_over33, s_pres_post_over100;
static int s_pres_auto_logged;
static int s_tel_stage;
static uint64_t s_tel_slow_logged;

static void vk_stats_log(const char *stage);
static void vk_tel_emit_present(const char *trigger);

static void vk_stats_reset(void) {
    memset(&s_hdstat, 0, sizeof s_hdstat);
    memset(s_pres_hist, 0, sizeof s_pres_hist);
    memset(s_pres_all_hist, 0, sizeof s_pres_all_hist);
    s_pres_hist_overflow = 0;
    s_pres_all_hist_overflow = 0;
    s_pres_first_ns = s_pres_prev_ns = s_pres_last_ns = 0;
    s_pres_total = s_pres_intervals_all = s_pres_all_sum_ns = 0;
    s_pres_all_min_ns = s_pres_all_max_ns = 0;
    s_pres_all_over33 = s_pres_all_over100 = 0;
    s_pres_startup_intervals = s_pres_startup_sum_ns = 0;
    s_pres_startup_min_ns = s_pres_startup_max_ns = 0;
    s_pres_startup_over33 = s_pres_startup_over100 = 0;
    s_pres_startup_end_ns = 0;
    s_pres_post_start_ns = s_pres_post_end_ns = 0;
    s_pres_post_intervals = s_pres_post_sum_ns = 0;
    s_pres_post_min_ns = s_pres_post_max_ns = 0;
    s_pres_post_over33 = s_pres_post_over100 = 0;
    s_pres_auto_logged = 0;
    s_tel_stage = 0;
    s_tel_slow_logged = 0;
}

static void vk_present_stats_note(void) {
    static uint64_t freq;
    if (!freq) { freq = SDL_GetPerformanceFrequency(); if (!freq) return; }
    uint64_t now = SDL_GetPerformanceCounter();
    uint64_t ns = (uint64_t)((long double)now * 1000000000.0L / (long double)freq);
    if (s_pres_total == 0) {
        s_pres_first_ns = s_pres_prev_ns = s_pres_last_ns = ns;
        s_pres_total = 1;
        herc_tel_event("present_first", "t_ns=%llu uptime_ms=%llu",
                       (unsigned long long)ns, (unsigned long long)herc_tel_now_ms());
        return;
    }
    uint64_t d = ns >= s_pres_prev_ns ? ns - s_pres_prev_ns : 0;
    s_pres_prev_ns = ns; s_pres_last_ns = ns;
    s_pres_total++; s_pres_intervals_all++; s_pres_all_sum_ns += d;
    if (s_pres_intervals_all == 1 || d < s_pres_all_min_ns) s_pres_all_min_ns = d;
    if (d > s_pres_all_max_ns) s_pres_all_max_ns = d;
    if (d > 33300000ULL) s_pres_all_over33++;
    if (d > 100000000ULL) s_pres_all_over100++;
    {
        uint64_t bucket = d / VK_PRES_HIST_NS;
        if (bucket < VK_PRES_HIST_N) s_pres_all_hist[bucket]++;
        else s_pres_all_hist_overflow++;
    }
    uint64_t elapsed = ns >= s_pres_first_ns ? ns - s_pres_first_ns : 0;
    if (elapsed >= VK_PRES_WARMUP_NS) {
        if (s_pres_post_intervals == 0) s_pres_post_start_ns = elapsed;
        s_pres_post_end_ns = elapsed;
        s_pres_post_intervals++;
        s_pres_post_sum_ns += d;
        if (s_pres_post_intervals == 1 || d < s_pres_post_min_ns) s_pres_post_min_ns = d;
        if (d > s_pres_post_max_ns) s_pres_post_max_ns = d;
        if (d > 33300000ULL) s_pres_post_over33++;
        if (d > 100000000ULL) s_pres_post_over100++;
        uint64_t bucket = d / VK_PRES_HIST_NS;
        if (bucket < VK_PRES_HIST_N) s_pres_hist[bucket]++; else s_pres_hist_overflow++;
    } else {
        s_pres_startup_intervals++;
        s_pres_startup_sum_ns += d;
        if (s_pres_startup_intervals == 1 || d < s_pres_startup_min_ns) s_pres_startup_min_ns = d;
        if (d > s_pres_startup_max_ns) s_pres_startup_max_ns = d;
        if (d > 33300000ULL) s_pres_startup_over33++;
        if (d > 100000000ULL) s_pres_startup_over100++;
        s_pres_startup_end_ns = elapsed;
    }
    if (d > 50000000ULL && s_tel_slow_logged < 64) {
        s_tel_slow_logged++;
        herc_tel_event("present_slow",
                       "n=%llu d_ms=%.1f presents=%llu warm_n=%llu uploads=%llu acquire=%llu ok=%llu fail=%llu no_match=%llu decode_wait=%llu atlas_tris=%llu native_tris=%llu",
                       (unsigned long long)s_tel_slow_logged, (double)d / 1e6,
                       (unsigned long long)s_pres_total,
                       (unsigned long long)s_pres_post_intervals,
                       (unsigned long long)s_hdstat.uploads,
                       (unsigned long long)s_hdstat.acquire_calls,
                       (unsigned long long)s_hdstat.acquire_ok,
                       (unsigned long long)s_hdstat.acquire_fail,
                       (unsigned long long)s_hdstat.f_no_match,
                       (unsigned long long)s_hdstat.f_decode_not_ready,
                       (unsigned long long)s_hdstat.atlas_tris,
                       (unsigned long long)s_hdstat.native_tris);
    }
    /* Direct file telemetry (stdout may be unavailable on a mounted title). */
    static const uint64_t tel_times_s[] = {5, 15, 30, 60, 90, 120, 150, 180, 240, 300, 600};
    const uint64_t tel_count = sizeof(tel_times_s) / sizeof(tel_times_s[0]);
    while ((uint64_t)s_tel_stage < tel_count &&
           elapsed >= tel_times_s[s_tel_stage] * 1000000000ULL) {
        vk_tel_emit_present("periodic");
        s_tel_stage++;
    }
    if (!s_pres_auto_logged && elapsed >= VK_PRES_AUTO_STATS_NS) {
        s_pres_auto_logged = 1;
        vk_stats_log("auto_120s");
    }
}

static double vk_hist_percentile(const uint64_t *hist, uint64_t count,
                                 uint64_t max_ns, double q) {
    if (!count) return 0.0;
    uint64_t target = (uint64_t)ceil(q * (double)count);
    if (target < 1) target = 1;
    if (target > count) target = count;
    uint64_t cum = 0;
    for (int i = 0; i < VK_PRES_HIST_N; ++i) {
        cum += hist[i];
        if (cum >= target)
            return (double)(i + 1) * (double)VK_PRES_HIST_NS / 1e6;
    }
    return (double)max_ns / 1e6;
}

static void vk_tel_emit_present(const char *trigger) {
    int pages_live = 0;
    for (int p = 0; p < VK_HD_PAGES; ++p) if (s_hd_pages[p].allocated) pages_live++;
    const double elapsed = (s_pres_first_ns && s_pres_last_ns >= s_pres_first_ns)
        ? (double)(s_pres_last_ns - s_pres_first_ns) / 1e9 : 0.0;
    const double avg_all = s_pres_all_sum_ns
        ? (double)s_pres_intervals_all * 1e9 / (double)s_pres_all_sum_ns : 0.0;
    const double avg_post = s_pres_post_sum_ns
        ? (double)s_pres_post_intervals * 1e9 / (double)s_pres_post_sum_ns : 0.0;
    const double all_p50 = vk_hist_percentile(s_pres_all_hist, s_pres_intervals_all, s_pres_all_max_ns, 0.50);
    const double all_p95 = vk_hist_percentile(s_pres_all_hist, s_pres_intervals_all, s_pres_all_max_ns, 0.95);
    const double all_p99 = vk_hist_percentile(s_pres_all_hist, s_pres_intervals_all, s_pres_all_max_ns, 0.99);
    const double p50 = vk_hist_percentile(s_pres_hist, s_pres_post_intervals, s_pres_post_max_ns, 0.50);
    const double p95 = vk_hist_percentile(s_pres_hist, s_pres_post_intervals, s_pres_post_max_ns, 0.95);
    const double p99 = vk_hist_percentile(s_pres_hist, s_pres_post_intervals, s_pres_post_max_ns, 0.99);
    herc_tel_event("present",
                   "trigger=%s presents=%llu elapsed_ms=%.0f all_n=%llu all_avg_fps=%.2f all_p50_ms=%.1f all_p95_ms=%.1f all_p99_ms=%.1f all_max_ms=%.1f over33=%llu over100=%llu warm_n=%llu warm_avg_fps=%.2f warm_p50_ms=%.1f warm_p95_ms=%.1f warm_p99_ms=%.1f warm_max_ms=%.1f warm_over33=%llu warm_over100=%llu",
                   trigger ? trigger : "",
                   (unsigned long long)s_pres_total, elapsed * 1000.0,
                   (unsigned long long)s_pres_intervals_all, avg_all,
                   all_p50, all_p95, all_p99,
                   s_pres_intervals_all ? (double)s_pres_all_max_ns / 1e6 : 0.0,
                   (unsigned long long)s_pres_all_over33,
                   (unsigned long long)s_pres_all_over100,
                   (unsigned long long)s_pres_post_intervals, avg_post,
                   p50, p95, p99,
                   s_pres_post_intervals ? (double)s_pres_post_max_ns / 1e6 : 0.0,
                   (unsigned long long)s_pres_post_over33,
                   (unsigned long long)s_pres_post_over100);
    herc_tel_event("hd_vk",
                   "authority=%d atlas_tris=%llu native_tris=%llu bank_tris=%llu atlas_batches=%llu native_batches=%llu mixed=%llu acquire=%llu ok=%llu fail=%llu cache_hits=%llu cache_misses=%llu uploads=%llu upload_bytes=%llu pages_live=%d no_session=%llu no_repl=%llu no_match=%llu decode_wait=%llu compose_wait=%llu compose_fail=%llu semi_no_st=%llu",
                   s_hd_native_authority ? 1 : 0,
                   (unsigned long long)s_hdstat.atlas_tris,
                   (unsigned long long)s_hdstat.native_tris,
                   (unsigned long long)s_hdstat.bank_tris,
                   (unsigned long long)s_hdstat.batches_atlas,
                   (unsigned long long)s_hdstat.batches_native,
                   (unsigned long long)s_hdstat.batches_mixed,
                   (unsigned long long)s_hdstat.acquire_calls,
                   (unsigned long long)s_hdstat.acquire_ok,
                   (unsigned long long)s_hdstat.acquire_fail,
                   (unsigned long long)s_hdstat.cache_hits,
                   (unsigned long long)s_hdstat.cache_misses,
                   (unsigned long long)s_hdstat.uploads,
                   (unsigned long long)s_hdstat.upload_bytes,
                   pages_live,
                   (unsigned long long)s_hdstat.f_no_session,
                   (unsigned long long)s_hdstat.f_no_replacements,
                   (unsigned long long)s_hdstat.f_no_match,
                   (unsigned long long)s_hdstat.f_decode_not_ready,
                   (unsigned long long)s_hdstat.f_compose_not_ready,
                   (unsigned long long)s_hdstat.f_compose_failed,
                   (unsigned long long)s_hdstat.f_semi_no_st);
}

static void vk_stats_commit_batch(void) {
    uint64_t a = s_hdstat.pending_atlas_tris;
    uint64_t n = s_hdstat.pending_native_tris;
    uint64_t b = s_hdstat.pending_bank_tris;
    if (!a && !n && !b) return;
    s_hdstat.atlas_tris += a; s_hdstat.native_tris += n; s_hdstat.bank_tris += b;
    s_hdstat.atlas_verts += a * 3; s_hdstat.native_verts += n * 3; s_hdstat.bank_verts += b * 3;
    if ((a ? 1 : 0) + (n ? 1 : 0) + (b ? 1 : 0) > 1) s_hdstat.batches_mixed++;
    else if (a) s_hdstat.batches_atlas++;
    else if (n) s_hdstat.batches_native++;
    else if (b) s_hdstat.batches_bank++;
    s_hdstat.tex_batches++;
    s_hdstat.vk_draws += (s_wide_cur >= 0 ? 4 : 2);
    if (s_wide_cur >= 0) s_hdstat.wide_batches++;
    s_hdstat.pending_atlas_tris = s_hdstat.pending_native_tris = s_hdstat.pending_bank_tris = 0;
}

static void vk_stats_note_acquire_fail(int reason) {
    switch (reason) {
    case GPU_HD_ACQUIRE_NO_SESSION: s_hdstat.f_no_session++; break;
    case GPU_HD_ACQUIRE_NO_REPLACEMENTS: s_hdstat.f_no_replacements++; break;
    case GPU_HD_ACQUIRE_SEMI_NO_ST: s_hdstat.f_semi_no_st++; break;
    case GPU_HD_ACQUIRE_BAD_QUERY: s_hdstat.f_bad_query++; break;
    case GPU_HD_ACQUIRE_ALLOC_FAILED: s_hdstat.f_alloc++; break;
    case GPU_HD_ACQUIRE_NO_MATCH: s_hdstat.f_no_match++; break;
    case GPU_HD_ACQUIRE_DECODE_NOT_READY: s_hdstat.f_decode_not_ready++; break;
    case GPU_HD_ACQUIRE_COMPOSE_NOT_READY: s_hdstat.f_compose_not_ready++; break;
    case GPU_HD_ACQUIRE_COMPOSE_FAILED: s_hdstat.f_compose_failed++; break;
    case GPU_HD_ACQUIRE_EXCEPTION: s_hdstat.f_exception++; break;
    default: s_hdstat.f_other++; break;
    }
}

static void vk_stats_log(const char *stage) {
    int pages_live = 0;
    for (int p = 0; p < VK_HD_PAGES; ++p) if (s_hd_pages[p].allocated) pages_live++;
    double elapsed = (s_pres_first_ns && s_pres_last_ns >= s_pres_first_ns)
        ? (double)(s_pres_last_ns - s_pres_first_ns) / 1e9 : 0.0;
    double span = (s_pres_first_ns && s_pres_last_ns > s_pres_first_ns)
        ? (double)(s_pres_last_ns - s_pres_first_ns) / 1e9 : 0.0;
    double avg_all = s_pres_all_sum_ns
        ? (double)s_pres_intervals_all * 1e9 / (double)s_pres_all_sum_ns : 0.0;
    double avg_startup = s_pres_startup_sum_ns
        ? (double)s_pres_startup_intervals * 1e9 / (double)s_pres_startup_sum_ns : 0.0;
    double avg_post = s_pres_post_sum_ns
        ? (double)s_pres_post_intervals * 1e9 / (double)s_pres_post_sum_ns : 0.0;
    double all_p50 = vk_hist_percentile(s_pres_all_hist, s_pres_intervals_all,
                                        s_pres_all_max_ns, 0.50);
    double all_p95 = vk_hist_percentile(s_pres_all_hist, s_pres_intervals_all,
                                        s_pres_all_max_ns, 0.95);
    double all_p99 = vk_hist_percentile(s_pres_all_hist, s_pres_intervals_all,
                                        s_pres_all_max_ns, 0.99);
    double p50 = vk_hist_percentile(s_pres_hist, s_pres_post_intervals,
                                    s_pres_post_max_ns, 0.50);
    double p95 = vk_hist_percentile(s_pres_hist, s_pres_post_intervals,
                                    s_pres_post_max_ns, 0.95);
    double p99 = vk_hist_percentile(s_pres_hist, s_pres_post_intervals,
                                    s_pres_post_max_ns, 0.99);
    fprintf(stdout,
        "psxrecomp: vulkan HD atlas stats stage=%s authority=%d "
        "draws_atlas_tris=%llu draws_native_tris=%llu draws_bank_tris=%llu "
        "draws_atlas_verts=%llu draws_native_verts=%llu draws_bank_verts=%llu "
        "batches_atlas=%llu batches_native=%llu batches_mixed=%llu batches_bank=%llu "
        "tex_batches=%llu vk_draws=%llu wide_batches=%llu bank_supported=0\n",
        stage, s_hd_native_authority ? 1 : 0,
        (unsigned long long)s_hdstat.atlas_tris,
        (unsigned long long)s_hdstat.native_tris,
        (unsigned long long)s_hdstat.bank_tris,
        (unsigned long long)s_hdstat.atlas_verts,
        (unsigned long long)s_hdstat.native_verts,
        (unsigned long long)s_hdstat.bank_verts,
        (unsigned long long)s_hdstat.batches_atlas,
        (unsigned long long)s_hdstat.batches_native,
        (unsigned long long)s_hdstat.batches_mixed,
        (unsigned long long)s_hdstat.batches_bank,
        (unsigned long long)s_hdstat.tex_batches,
        (unsigned long long)s_hdstat.vk_draws,
        (unsigned long long)s_hdstat.wide_batches);
    fprintf(stdout,
        "psxrecomp: vulkan HD atlas stats stage=%s acquire_calls=%llu acquire_ok=%llu "
        "acquire_fail=%llu authority_off_tris=%llu native_acquire_fail_tris=%llu "
        "native_unsupported_tris=%llu cache_fastpath_hits=%llu cache_hits=%llu "
        "cache_misses=%llu cache_clear_calls=%llu cache_clear_entries=%llu "
        "uploads=%llu upload_bytes=%llu pages_live=%d pages_alloc_events=%llu "
        "page_resets=%llu evictions=%llu vk_fail_size=%llu vk_fail_not_ready=%llu "
        "vk_fail_slot=%llu vk_fail_staging=%llu vk_fail_page=%llu\n",
        stage,
        (unsigned long long)s_hdstat.acquire_calls,
        (unsigned long long)s_hdstat.acquire_ok,
        (unsigned long long)s_hdstat.acquire_fail,
        (unsigned long long)s_hdstat.authority_off_tris,
        (unsigned long long)s_hdstat.native_acquire_fail_tris,
        (unsigned long long)s_hdstat.native_unsupported_tris,
        (unsigned long long)s_hdstat.cache_fastpath_hits,
        (unsigned long long)s_hdstat.cache_hits,
        (unsigned long long)s_hdstat.cache_misses,
        (unsigned long long)s_hdstat.cache_clear_calls,
        (unsigned long long)s_hdstat.cache_clear_entries,
        (unsigned long long)s_hdstat.uploads,
        (unsigned long long)s_hdstat.upload_bytes,
        pages_live,
        (unsigned long long)s_hdstat.pages_alloc_events,
        (unsigned long long)s_hdstat.page_resets,
        (unsigned long long)s_hdstat.evictions,
        (unsigned long long)s_hdstat.fail_size,
        (unsigned long long)s_hdstat.fail_not_ready,
        (unsigned long long)s_hdstat.fail_slot,
        (unsigned long long)s_hdstat.fail_staging,
        (unsigned long long)s_hdstat.fail_page);
    fprintf(stdout,
        "psxrecomp: vulkan HD fallback stats stage=%s acquire_fail=%llu "
        "no_session=%llu no_replacements=%llu semi_no_st=%llu bad_query=%llu "
        "alloc_failed=%llu no_match=%llu decode_not_ready=%llu "
        "compose_not_ready=%llu compose_failed=%llu exception=%llu other=%llu "
        "vk_atlas_fail=%llu\n",
        stage,
        (unsigned long long)s_hdstat.acquire_fail,
        (unsigned long long)s_hdstat.f_no_session,
        (unsigned long long)s_hdstat.f_no_replacements,
        (unsigned long long)s_hdstat.f_semi_no_st,
        (unsigned long long)s_hdstat.f_bad_query,
        (unsigned long long)s_hdstat.f_alloc,
        (unsigned long long)s_hdstat.f_no_match,
        (unsigned long long)s_hdstat.f_decode_not_ready,
        (unsigned long long)s_hdstat.f_compose_not_ready,
        (unsigned long long)s_hdstat.f_compose_failed,
        (unsigned long long)s_hdstat.f_exception,
        (unsigned long long)s_hdstat.f_other,
        (unsigned long long)s_hdstat.native_unsupported_tris);
    fprintf(stdout,
        "psxrecomp: vulkan present stats stage=%s successful_presents=%llu "
        "elapsed_since_first_s=%.3f auto_trigger_s=120.000 warmup_s=60.000 "
        "intervals_all=%llu all_span_s=%.3f all_avg_fps=%.2f all_min_ms=%.3f "
        "all_p50_ms=%.3f all_p95_ms=%.3f all_p99_ms=%.3f all_max_ms=%.3f "
        "all_over_33_3ms=%llu all_over_100ms=%llu all_hist_overflow=%llu "
        "hist_resolution_ms=0.100\n",
        stage,
        (unsigned long long)s_pres_total, elapsed,
        (unsigned long long)s_pres_intervals_all, span, avg_all,
        s_pres_intervals_all ? (double)s_pres_all_min_ns / 1e6 : 0.0,
        all_p50, all_p95, all_p99,
        s_pres_intervals_all ? (double)s_pres_all_max_ns / 1e6 : 0.0,
        (unsigned long long)s_pres_all_over33,
        (unsigned long long)s_pres_all_over100,
        (unsigned long long)s_pres_all_hist_overflow);
    fprintf(stdout,
        "psxrecomp: vulkan present window stats stage=%s elapsed_since_first_s=%.3f "
        "warmup_s=60.000 startup_start_s=0.000 startup_end_s=%.3f "
        "startup_intervals=%llu startup_avg_fps=%.2f startup_min_ms=%.3f "
        "startup_max_ms=%.3f startup_over_33_3ms=%llu startup_over_100ms=%llu "
        "post_start_s=%.3f post_end_s=%.3f post_intervals=%llu post_avg_fps=%.2f "
        "post_min_ms=%.3f post_p50_ms=%.3f post_p95_ms=%.3f post_p99_ms=%.3f "
        "post_max_ms=%.3f post_over_33_3ms=%llu post_over_100ms=%llu "
        "post_hist_overflow=%llu\n",
        stage, elapsed,
        (double)s_pres_startup_end_ns / 1e9,
        (unsigned long long)s_pres_startup_intervals, avg_startup,
        s_pres_startup_intervals ? (double)s_pres_startup_min_ns / 1e6 : 0.0,
        s_pres_startup_intervals ? (double)s_pres_startup_max_ns / 1e6 : 0.0,
        (unsigned long long)s_pres_startup_over33,
        (unsigned long long)s_pres_startup_over100,
        (double)s_pres_post_start_ns / 1e9,
        (double)s_pres_post_end_ns / 1e9,
        (unsigned long long)s_pres_post_intervals, avg_post,
        s_pres_post_intervals ? (double)s_pres_post_min_ns / 1e6 : 0.0,
        p50, p95, p99,
        s_pres_post_intervals ? (double)s_pres_post_max_ns / 1e6 : 0.0,
        (unsigned long long)s_pres_post_over33,
        (unsigned long long)s_pres_post_over100,
        (unsigned long long)s_pres_hist_overflow);
    fflush(stdout);
    vk_tel_emit_present(stage);
}

/* ---- always-on per-frame perf ring (transition-stall diagnosis) ----------
 * Per-op counters accumulate into s_perf_cur; each present() snapshots them into
 * the ring keyed by present index, then resets. Query via the debug-server
 * "vk_perf" command (vk_perf_json). Op COUNTS alone reveal the dominant
 * per-frame cost (e.g. make_staging vkAllocateMemory churn during transitions:
 * a frame that jumps from ~10 to ~2000 allocs is the smoking gun). Always on. */
typedef struct {
    uint32_t present_idx;
    uint64_t present_qpc;
    uint32_t wait_us, acquire_us, present_us;
    uint32_t allocs, alloc_kb, oneshots, submits, syncs, pack_flushes,
             blits, upload_blocks, copy_rects, geo_flushes, tex_flushes,
             wide_passes, wide_clears;
} VkPerf;
#define VK_PERF_RING 256
static VkPerf s_perf_ring[VK_PERF_RING];
static uint32_t s_perf_head;          /* number of frames recorded (monotonic) */
static VkPerf s_perf_cur;             /* current (in-progress) frame */
static uint32_t s_present_idx;

static uint32_t perf_elapsed_us(uint64_t start) {
    uint64_t frequency = SDL_GetPerformanceFrequency();
    uint64_t ticks = SDL_GetPerformanceCounter() - start;
    return frequency ? (uint32_t)(ticks * 1000000u / frequency) : 0;
}

static void perf_snapshot_present(void) {
    s_perf_cur.present_idx = s_present_idx++;
    s_perf_cur.present_qpc = SDL_GetPerformanceCounter();
    s_perf_ring[s_perf_head % VK_PERF_RING] = s_perf_cur;
    s_perf_head++;
    memset(&s_perf_cur, 0, sizeof s_perf_cur);
}

/* Pipeline layouts (one per program family). */
static VkPipelineLayout s_pl_geo;
static VkPipelineLayout s_pl_tex;
static VkPipelineLayout s_pl_blit;
static VkPipelineLayout s_pl_pack;
static VkPipeline       s_pipe_pack;      /* compute */

/* Lazy graphics-pipeline cache keyed by (program, topology, blend, stencil,
 * cmask). program: 0 GEO, 1 TEX, 2 BLIT. blend: 0 off, 1..4 = PS1 modes 0..3
 * (+1). stencil: 0 SET (always+replace, dyn ref), 1 CHECK keep, 2 CHECK
 * invert. cmask: 0 writes colour, 1 disables ALL colour writes (stencil-only
 * fixup pass of an opaque textured batch — mirrors GL's glColorMask off). */
#define PIPE_PROGS 3
#define PIPE_TOPOS 2   /* 0 TRIANGLE_LIST, 1 LINE_LIST */
#define PIPE_BLENDS 5
#define PIPE_STENCILS 3
#define PIPE_CMASKS 2
#define PIPE_CACHE_N (PIPE_PROGS * PIPE_TOPOS * PIPE_BLENDS * PIPE_STENCILS * PIPE_CMASKS)
static VkPipeline s_pipe_cache[PIPE_CACHE_N];
static VkShaderModule s_mod_geo_v, s_mod_geo_f, s_mod_tex_v, s_mod_tex_f, s_mod_blit_v, s_mod_blit_f;

/* Untextured batch (flat/gouraud triangles, lines-as-quads, flat rects). */
typedef struct { float x, y, r, g, b, a; } Vert;   /* GEO vertex, stride 24 */
#define VK_VBUF_VERTS 65536
static VkBuffer       s_vbuf;
static VkDeviceMemory s_vbuf_mem;
static Vert          *s_vmap;             /* persistently mapped host-visible */
static uint32_t       s_vcount;           /* verts accumulated this batch */
/* Draws are SUBMITTED without waiting (deferred-submit model), so a flushed
 * batch's vertices may still be read by the GPU when the next batch begins.
 * Rewriting the buffer from offset 0 per batch raced that read and shredded
 * whole batches on screen (terrain/mesh chunks missing or drawn with another
 * batch's vertices). Batches therefore SUB-ALLOCATE: each flush draws
 * [base, base+count) and bumps base; gpu_sync (queue idle) recycles to 0. */
static uint32_t       s_vbase;            /* first vertex of the open batch */
static int            s_geo_semi = -2;    /* open untextured batch keys */
static int            s_geo_mask = 0, s_geo_check = 0;
static int            s_geo_mirror_suppress = 0;   /* open batch: skip the wide mirror
                                                    * (full-screen overlay rect draws its
                                                    * own full-width wide pass instead) */

/* Sub-pixel vertex override + perspective UV weights for the next triangle
 * ([video] geometry_correction / perspective_texturing; see gpu_render.h).
 * gpu.c sets these immediately before the matching gr_draw_*_triangle and they
 * are consumed by it. All-zero == the faithful integer/affine path. */
static int   s_pc_valid = 0;           /* sub-pixel positions present */
static float s_pc_x[3], s_pc_y[3];     /* native VRAM px, fractional  */
static int   s_pq_valid = 0;           /* perspective weights present */
static float s_pq[3];

/* Textured batch: 28 floats/vert (pos,uv,col,tpage,clut,depth,raw,limits,q,
 * hd_source(4), hd_mode(1), hd_atlas(4)). q is the perspective weight
 * ([video] perspective_texturing); 0 = affine, which the vertex shader turns
 * into w == 1.0 — the faithful default. hd_mode == 0 samples native VRAM;
 * otherwise alpha_mode + 16*page selects an atlas page and hd_atlas carries
 * the entry rectangle (x,y,w,h) clamped inside that entry by texelFetch. */
#define TEXV 28
typedef struct { float v[TEXV]; } TexVert;
#define VK_TBUF_VERTS 24576               /* multiple of 3 */
static VkBuffer       s_tbuf;
static VkDeviceMemory s_tbuf_mem;
static TexVert       *s_tmap;
static uint32_t       s_tcount;
static uint32_t       s_tbase;            /* first vertex of the open batch */
static int            s_tb_semi = -2, s_tb_mask = 0, s_tb_check = 0, s_tb_filter = 0;
static int            s_tb_twin[4] = {0,0,0,0};

static void flush_geometry(void);         /* commit pending untextured batch */
static void flush_tex_batch(void);        /* commit pending textured batch */
static void flush_cpu_upload(void);       /* pending CPU writes -> GPU images */
static void pack_flush(void);             /* hr -> raw mirror (dirty rect) */
static void flush_pack_if_sampling(int tpx, int tpy, int depth, int clx, int cly);
static void vram_upload_block(int x, int y, int w, int h, const uint16_t *data);
static void gpu_copy_rect(int sx, int sy, int dx, int dy, int w, int h);
static void ensure_cpu(void);             /* GPU -> CPU mirror readback */
static int vkb_render_display(uint32_t *o, int p, int dx, int dy, int dw, int dh);
static int vkb_render_wide_display(uint32_t *out, int pitch, int base_x,
                                   int disp_y, int disp_h);
static void vk_hd_free_context(void);
static int  vk_hd_texture(const GpuHdTextureImage* image,
                          uint32_t* rect_x, uint32_t* rect_y,
                          uint32_t* rect_w, uint32_t* rect_h, int* page_out);


static int  make_staging(VkDeviceSize bytes, VkBuffer *buf, VkDeviceMemory *mem, void **map);
static void free_staging(VkBuffer buf, VkDeviceMemory mem);

/* draw area / offset / per-prim render state (set via the vtable setters) */
static int s_da_x1, s_da_y1, s_da_x2 = VRAM_W - 1, s_da_y2 = VRAM_H - 1;
static int s_off_x, s_off_y;
static int s_semi_en = 0, s_semi_mode = 0;
static int s_mask_set = 0, s_mask_check = 0;
static int s_tw_mask_x = 0, s_tw_mask_y = 0, s_tw_off_x = 0, s_tw_off_y = 0;
static int s_mod_r = 128, s_mod_g = 128, s_mod_b = 128, s_mod_raw = 0;

/* Coherency: regions rendered to the hr image but not yet packed to the raw
 * mirror, and whether the hr image diverges from the CPU mirror. */
typedef struct { int set, x0, y0, x1, y1; } DirtyRect;
static DirtyRect s_pack_dirty;
static int       s_gpu_dirty;
/* CPU-side VRAM writes (GP0 A0 transfers, DMA, fills, single pokes) land in
 * the CPU array immediately and accumulate here; ONE batched upload flushes
 * them before the next GPU op that could observe them (mirrors the GL
 * backend). Eager per-op uploads are the transition-stall:
 * each PIXEL cost 2 vkAllocateMemory + 2 vkQueueSubmit + a 2-draw blit pass,
 * so a single GP0 A0 texture upload wedged the main thread for minutes inside
 * the driver (freeze dump: 8/8 samples in D3DKMTCreateAllocation churn).
 *
 * EXACT rect list, NOT a single union (ported from the GL fix for the MMX6
 * black-frame flicker, ISSUES #7): a union of DISJOINT uploads covers the
 * framebuffers in between, and flushing paints that whole box from the CPU
 * VRAM array — STALE under VK once the hr image is authoritative (ensure_cpu
 * syncs on demand only) — stomping freshly rendered frames. Only pixels the
 * CPU actually wrote may ever be uploaded. See up_add()/up_add_transfer(). */
/* 64 (vs GL's 16): VK pays TWO queue submits per flush (copies + blit pass),
 * so overflow-triggered flushes must stay rare. MDEC/FMV macroblock streams
 * coalesce into one rect per block row via the row-band merge, so a whole
 * streamed frame fits comfortably. */
#define UP_RECTS_MAX 64
static DirtyRect s_up_rects[UP_RECTS_MAX];
static int       s_up_nrects = 0;

static void rect_clear(DirtyRect *r) { r->set = 0; }
static void rect_add(DirtyRect *r, int x0, int y0, int x1, int y1) {
    if (x0 > x1 || y0 > y1) return;
    if (!r->set) { r->x0=x0; r->y0=y0; r->x1=x1; r->y1=y1; r->set=1; return; }
    if (x0 < r->x0) r->x0 = x0; if (y0 < r->y0) r->y0 = y0;
    if (x1 > r->x1) r->x1 = x1; if (y1 > r->y1) r->y1 = y1;
}
static int rect_intersects(const DirtyRect *r, int x0, int y0, int x1, int y1) {
    if (!r->set) return 0;
    return !(x1 < r->x0 || x0 > r->x1 || y1 < r->y0 || y0 > r->y1);
}

/* Add an uploaded rect (see s_up_rects). Merges ONLY when the merge adds no
 * uncovered pixels: containment either way, or same row-band / column-band
 * extension. On overflow: flush the pending set (order-preserving) when the
 * device is up; pre-ready the CPU array is fully authoritative, so a union is
 * harmless there. Mirrors the GL backend's up_add (20k-randomized-rect
 * host-test-proven merge rule). */
static void up_add(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > VRAM_W - 1) x1 = VRAM_W - 1;
    if (y1 > VRAM_H - 1) y1 = VRAM_H - 1;
    if (x0 > x1 || y0 > y1) return;
    for (int i = 0; i < s_up_nrects; i++) {
        DirtyRect *r = &s_up_rects[i];
        if (x0 >= r->x0 && x1 <= r->x1 && y0 >= r->y0 && y1 <= r->y1)
            return;                                   /* contained */
        if (x0 <= r->x0 && x1 >= r->x1 && y0 <= r->y0 && y1 >= r->y1) {
            r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1;  /* contains */
            return;
        }
        if (y0 == r->y0 && y1 == r->y1 &&
            x0 <= r->x1 + 1 && x1 >= r->x0 - 1) {     /* same row-band extension */
            if (x0 < r->x0) r->x0 = x0;
            if (x1 > r->x1) r->x1 = x1;
            return;
        }
        if (x0 == r->x0 && x1 == r->x1 &&
            y0 <= r->y1 + 1 && y1 >= r->y0 - 1) {     /* same column-band extension */
            if (y0 < r->y0) r->y0 = y0;
            if (y1 > r->y1) r->y1 = y1;
            return;
        }
    }
    if (s_up_nrects >= UP_RECTS_MAX) {
        if (s_ready) {
            flush_cpu_upload();       /* order-preserving: land the old ones */
        } else {
            DirtyRect *r = &s_up_rects[0];
            for (int i = 1; i < s_up_nrects; i++) {
                if (s_up_rects[i].x0 < r->x0) r->x0 = s_up_rects[i].x0;
                if (s_up_rects[i].y0 < r->y0) r->y0 = s_up_rects[i].y0;
                if (s_up_rects[i].x1 > r->x1) r->x1 = s_up_rects[i].x1;
                if (s_up_rects[i].y1 > r->y1) r->y1 = s_up_rects[i].y1;
            }
            if (x0 < r->x0) r->x0 = x0;
            if (y0 < r->y0) r->y0 = y0;
            if (x1 > r->x1) r->x1 = x1;
            if (y1 > r->y1) r->y1 = y1;
            s_up_nrects = 1;
            return;
        }
    }
    DirtyRect *r = &s_up_rects[s_up_nrects++];
    r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1; r->set = 1;
}

/* GP0(A0) transfer: per-pixel wrap means a wrapping transfer touches up to
 * FOUR exact rects — never all of VRAM (the "wrapped: take all" union was the
 * same stale-stomp class). Mirrors the GL backend's up_add_transfer. */
static void up_add_transfer(int x, int y, int w, int h) {
    x &= VRAM_W - 1; y &= VRAM_H - 1;
    if (w > VRAM_W) w = VRAM_W;
    if (h > VRAM_H) h = VRAM_H;
    if (w <= 0 || h <= 0) return;
    int w1 = w, w2 = 0, h1 = h, h2 = 0;
    if (x + w > VRAM_W) { w1 = VRAM_W - x; w2 = w - w1; }
    if (y + h > VRAM_H) { h1 = VRAM_H - y; h2 = h - h1; }
    up_add(x, y, x + w1 - 1, y + h1 - 1);
    if (w2)       up_add(0, y, w2 - 1, y + h1 - 1);
    if (h2)       up_add(x, 0, x + w1 - 1, h2 - 1);
    if (w2 && h2) up_add(0, 0, w2 - 1, h2 - 1);
}

/* ---- helpers ----------------------------------------------------------- */
static void vk_log(const char *msg) { fprintf(stdout, "psxrecomp: vulkan: %s\n", msg); }

static int vk_die(const char *why) {
    herc_tel_event("renderer_vulkan_fail", "err=%s", why ? why : "");
    fprintf(stdout, "psxrecomp: vulkan: %s\n", why);
    return 0;
}

static uint32_t find_mem_type(uint32_t type_bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < s_memprops.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) &&
            (s_memprops.memoryTypes[i].propertyFlags & want) == want)
            return i;
    }
    return UINT32_MAX;
}

static void vk_gpu_sync_internal(void);   /* drain queue + reclaim work pool/staging */

/* Coalesce work operations into one command buffer per sync interval. This
 * preserves recording order while removing a queue submission per small GPU
 * operation. */
static VkCommandBuffer s_work_cb;
/* Fixed work-command ring: never allocate/reset a driver command pool in the
 * frame loop. Long RADV sessions otherwise grow without bound. */
#define WORK_CB_RING 256
static VkCommandBuffer s_work_cmds[WORK_CB_RING];
static uint32_t s_work_slot;

static VkCommandBuffer begin_oneshot(void) {
    s_perf_cur.oneshots++;
    if (s_work_cb) return s_work_cb;
    if (s_work_slot >= WORK_CB_RING)
        vk_gpu_sync_internal();   /* oldest slot is safe to reuse only when idle */
    VkCommandBuffer cb = s_work_cmds[s_work_slot++];
    p_vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    p_vkBeginCommandBuffer(cb, &bi);
    s_work_cb = cb;
    return cb;
}

/* Finish a logical operation but keep the shared command buffer open. */
static void end_oneshot(VkCommandBuffer cb) {
    (void)cb;
    s_work_pending = 1;
}

static void flush_work(void) {
    if (!s_work_cb) return;
    p_vkEndCommandBuffer(s_work_cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s_work_cb;
    p_vkQueueSubmit(s_queue, 1, &si, VK_NULL_HANDLE);
    s_perf_cur.submits++;
    s_work_cb = VK_NULL_HANDLE;
}

/* Defer a staging buffer's destruction until the queue is next idle (its
 * copy may still be in flight). */
static void defer_staging(VkBuffer buf, VkDeviceMemory mem) {
    if (s_pending_n >= PENDING_STAGING_MAX)
        vk_gpu_sync_internal();   /* ring full mid-frame: drain so we never leak */
    s_pending_buf[s_pending_n] = buf; s_pending_mem[s_pending_n] = mem; s_pending_n++;
}

/* Drain all submitted work, then reclaim the work-CB pool and deferred staging.
 * The single sync point for the deferred-submit model. */
static void vk_gpu_sync_internal(void) {
    s_perf_cur.syncs++;
    flush_work();
    if (s_work_pending) {
        uint64_t wait_start = SDL_GetPerformanceCounter();
        p_vkQueueWaitIdle(s_queue);
        s_perf_cur.wait_us += perf_elapsed_us(wait_start);
        /* Fixed work ring: all submitted slots are complete now. Reuse them;
         * do not reset the pool (RADV retained driver-side allocations here). */
        s_work_slot = 0;
        s_work_pending = 0;
    }
    for (int i = 0; i < s_pending_n; i++) {
        staging_release(s_pending_buf[i], s_pending_mem[i]);
    }
    s_pending_n = 0;
    s_ds_blit_idx = 0;
    /* Queue idle: every submitted draw has consumed its vertex-buffer region,
     * so recycle the sub-allocation cursors. An OPEN (unflushed) batch's
     * vertices move to offset 0 so its eventual draw stays contiguous. */
    if (s_vmap) {
        if (s_vcount && s_vbase)
            memmove(s_vmap, s_vmap + s_vbase, (size_t)s_vcount * sizeof(Vert));
        s_vbase = 0;
    }
    if (s_tmap) {
        if (s_tcount && s_tbase)
            memmove(s_tmap, s_tmap + s_tbase, (size_t)s_tcount * sizeof(TexVert));
        s_tbase = 0;
    }
}
#define gpu_sync() vk_gpu_sync_internal()

/* Image layout transition (full subresource, color aspect). */
static void img_barrier(VkCommandBuffer cb, VkImage img,
                        VkImageLayout from, VkImageLayout to,
                        VkAccessFlags src_access, VkAccessFlags dst_access,
                        VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    b.srcAccessMask = src_access; b.dstAccessMask = dst_access;
    p_vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

/* Map a layout to its (access mask, pipeline stage) for barriers. */
static void layout_access(VkImageLayout l, VkAccessFlags *acc, VkPipelineStageFlags *stage) {
    switch (l) {
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            *acc = VK_ACCESS_TRANSFER_READ_BIT;  *stage = VK_PIPELINE_STAGE_TRANSFER_BIT; break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            *acc = VK_ACCESS_TRANSFER_WRITE_BIT; *stage = VK_PIPELINE_STAGE_TRANSFER_BIT; break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            *acc = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            /* sampled in both the fragment (textured draw) and compute (pack)
             * stages, so cover all commands rather than guess a single stage. */
            *acc = VK_ACCESS_SHADER_READ_BIT; *stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; break;
        case VK_IMAGE_LAYOUT_GENERAL:
            *acc = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            *stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; break;
        default:
            *acc = 0; *stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT; break;
    }
}

/* Transition an arbitrary color-aspect image to `want` on cb, tracking layout
 * through *cur. */
static void img_to(VkCommandBuffer cb, VkImage img, VkImageLayout *cur, VkImageLayout want) {
    if (*cur == want) return;
    VkAccessFlags sa, da; VkPipelineStageFlags ss, ds;
    layout_access(*cur, &sa, &ss);
    layout_access(want, &da, &ds);
    img_barrier(cb, img, *cur, want, sa, da, ss, ds);
    *cur = want;
}

/* Transition the VRAM image to `want` on cb, tracking its current layout. */
static void vram_to(VkCommandBuffer cb, VkImageLayout want) {
    img_to(cb, s_vram_img, &s_vram_layout, want);
}

/* ---- loader bring-up --------------------------------------------------- */
static int load_global_funcs(void) {
#define LOAD(n) p_##n = (PFN_##n)p_vkGetInstanceProcAddr(NULL, #n); if (!p_##n) return vk_die("missing " #n);
    VK_GLOBAL_FUNCS(LOAD)
#undef LOAD
    return 1;
}
static int load_instance_funcs(void) {
#define LOAD(n) p_##n = (PFN_##n)p_vkGetInstanceProcAddr(s_instance, #n); if (!p_##n) return vk_die("missing " #n);
    VK_INSTANCE_FUNCS(LOAD)
#undef LOAD
    p_vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)
        p_vkGetInstanceProcAddr(s_instance, "vkGetDeviceProcAddr");
    return p_vkGetDeviceProcAddr ? 1 : vk_die("missing vkGetDeviceProcAddr");
}
static int load_device_funcs(void) {
#define LOAD(n) p_##n = (PFN_##n)p_vkGetDeviceProcAddr(s_dev, #n); if (!p_##n) return vk_die("missing " #n);
    VK_DEVICE_FUNCS(LOAD)
#undef LOAD
    return 1;
}

/* ---- instance / device / swapchain ------------------------------------- */
static int create_instance(void) {
    unsigned ext_count = 0;
#if defined(PSX_SDL3)
    const char *const *sdl_exts = SDL_Vulkan_GetInstanceExtensions(&ext_count);
    if (!sdl_exts)
        return vk_die("SDL_Vulkan_GetInstanceExtensions failed");
    const char *exts[16];
    if (ext_count > 16) ext_count = 16;
    for (unsigned i = 0; i < ext_count; ++i) exts[i] = sdl_exts[i];
#else
    if (!SDL_Vulkan_GetInstanceExtensions(s_win, &ext_count, NULL))
        return vk_die("SDL_Vulkan_GetInstanceExtensions(count) failed");
    const char *exts[16];
    if (ext_count > 16) ext_count = 16;
    if (!SDL_Vulkan_GetInstanceExtensions(s_win, &ext_count, exts))
        return vk_die("SDL_Vulkan_GetInstanceExtensions(list) failed");
#endif

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "psxrecomp";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = ext_count;
    ci.ppEnabledExtensionNames = exts;
    if (p_vkCreateInstance(&ci, NULL, &s_instance) != VK_SUCCESS)
        return vk_die("vkCreateInstance failed");
    return 1;
}

static int pick_device(void) {
    uint32_t n = 0;
    p_vkEnumeratePhysicalDevices(s_instance, &n, NULL);
    if (!n) return vk_die("no Vulkan physical devices");
    if (n > 8) n = 8;
    VkPhysicalDevice devs[8];
    p_vkEnumeratePhysicalDevices(s_instance, &n, devs);

    /* Prefer a discrete GPU with a graphics+present queue family. */
    VkPhysicalDevice best = VK_NULL_HANDLE; uint32_t best_fam = 0; int best_score = -1;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties pr; p_vkGetPhysicalDeviceProperties(devs[i], &pr);
        uint32_t qn = 0; p_vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, NULL);
        if (qn > 16) qn = 16;
        VkQueueFamilyProperties qf[16];
        p_vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, qf);
        for (uint32_t f = 0; f < qn; f++) {
            VkBool32 present = VK_FALSE;
            p_vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], f, s_surface, &present);
            if ((qf[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                int score = (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 2 : 1;
                if (score > best_score) { best_score = score; best = devs[i]; best_fam = f; }
                break;
            }
        }
    }
    if (best == VK_NULL_HANDLE) return vk_die("no graphics+present queue family");
    s_phys = best; s_qfam = best_fam;
    p_vkGetPhysicalDeviceMemoryProperties(s_phys, &s_memprops);
    VkPhysicalDeviceProperties pr; p_vkGetPhysicalDeviceProperties(s_phys, &pr);
    fprintf(stdout, "psxrecomp: vulkan: device = %s\n", pr.deviceName);
    return 1;
}

static int create_device(void) {
    float prio = 1.0f;
    VkDeviceQueueCreateInfo q = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    q.queueFamilyIndex = s_qfam; q.queueCount = 1; q.pQueuePriorities = &prio;
    const char *dev_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo ci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    ci.queueCreateInfoCount = 1; ci.pQueueCreateInfos = &q;
    ci.enabledExtensionCount = 1; ci.ppEnabledExtensionNames = dev_exts;
    if (p_vkCreateDevice(s_phys, &ci, NULL, &s_dev) != VK_SUCCESS)
        return vk_die("vkCreateDevice failed");
    if (!load_device_funcs()) return 0;
    p_vkGetDeviceQueue(s_dev, s_qfam, 0, &s_queue);
    return 1;
}

static VkPresentModeKHR choose_present_mode(void) {
    uint32_t n = 0;
    p_vkGetPhysicalDeviceSurfacePresentModesKHR(s_phys, s_surface, &n, NULL);
    if (n > 8) n = 8;
    VkPresentModeKHR modes[8];
    p_vkGetPhysicalDeviceSurfacePresentModesKHR(s_phys, s_surface, &n, modes);
    /* The frontend already owns frame cadence. Prefer MAILBOX for tear-free
     * delivery so FIFO does not introduce a second blocking pacer. */
    VkPresentModeKHR want = (s_present_mode_req == 0)
                          ? VK_PRESENT_MODE_IMMEDIATE_KHR
                          : VK_PRESENT_MODE_MAILBOX_KHR;
    for (uint32_t i = 0; i < n; i++) if (modes[i] == want) return want;
    return VK_PRESENT_MODE_FIFO_KHR;  /* always supported */
}

static int create_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_phys, s_surface, &caps);

    uint32_t fn = 0;
    p_vkGetPhysicalDeviceSurfaceFormatsKHR(s_phys, s_surface, &fn, NULL);
    if (fn > 16) fn = 16;
    VkSurfaceFormatKHR fmts[16];
    p_vkGetPhysicalDeviceSurfaceFormatsKHR(s_phys, s_surface, &fn, fmts);
    VkSurfaceFormatKHR chosen = fmts[0];
    for (uint32_t i = 0; i < fn; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM &&
            fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = fmts[i]; break; }
    }
    s_sc_format = chosen.format;

    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) {
        int w = 0, h = 0;
#if defined(PSX_SDL3)
        SDL_GetWindowSizeInPixels(s_win, &w, &h);
#else
        SDL_Vulkan_GetDrawableSize(s_win, &w, &h);
#endif
        ext.width = (uint32_t)w; ext.height = (uint32_t)h;
    }
    s_sc_extent = ext;

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount && img_count > caps.maxImageCount) img_count = caps.maxImageCount;

    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = s_surface;
    ci.minImageCount = img_count;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    const int capture_src = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    (capture_src ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = choose_present_mode();
    ci.clipped = VK_TRUE;
    if (p_vkCreateSwapchainKHR(s_dev, &ci, NULL, &s_swapchain) != VK_SUCCESS)
        return vk_die("vkCreateSwapchainKHR failed");
    s_sc_capture_supported = capture_src;
    if (!capture_src)
        fprintf(stdout, "psxrecomp: vulkan: swapchain lacks TRANSFER_SRC; final capture disabled\n");

    s_sc_count = 0;
    p_vkGetSwapchainImagesKHR(s_dev, s_swapchain, &s_sc_count, NULL);
    if (s_sc_count > 8) s_sc_count = 8;
    p_vkGetSwapchainImagesKHR(s_dev, s_swapchain, &s_sc_count, s_sc_images);
    return 1;
}

static void pp_release_swapchain(void);
static void pp_destroy_all(void);

static void destroy_swapchain(void) {
    pp_release_swapchain();   /* present-pass views/framebuffers/pipeline */
    if (s_swapchain) { p_vkDestroySwapchainKHR(s_dev, s_swapchain, NULL); s_swapchain = VK_NULL_HANDLE; }
    s_sc_capture_supported = 0;
}

static int create_sync(void) {
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = s_cmd_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = VK_FRAMES;
    if (p_vkAllocateCommandBuffers(s_dev, &ai, s_cmd) != VK_SUCCESS)
        return vk_die("vkAllocateCommandBuffers failed");
    VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (int i = 0; i < VK_FRAMES; i++) {
        if (p_vkCreateSemaphore(s_dev, &si, NULL, &s_sem_acquire[i]) != VK_SUCCESS ||
            p_vkCreateSemaphore(s_dev, &si, NULL, &s_sem_render[i]) != VK_SUCCESS ||
            p_vkCreateFence(s_dev, &fi, NULL, &s_fence[i]) != VK_SUCCESS)
            return vk_die("sync object creation failed");
    }
    return 1;
}

/* The VRAM image: RGBA8, transfer src+dst (fills via clear, copies, present
 * blit) + color attachment (geometry, Phase 2). Created in UNDEFINED, cleared
 * to black, left in TRANSFER_SRC_OPTIMAL between frames. */
static int create_vram_image(void) {
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent.width = VRAM_W * s_scale;
    ci.extent.height = VRAM_H * s_scale;
    ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (p_vkCreateImage(s_dev, &ci, NULL, &s_vram_img) != VK_SUCCESS)
        return vk_die("vram image create failed");

    VkMemoryRequirements req; p_vkGetImageMemoryRequirements(s_dev, s_vram_img, &req);
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX) return vk_die("no device-local memory");
    if (p_vkAllocateMemory(s_dev, &mi, NULL, &s_vram_mem) != VK_SUCCESS)
        return vk_die("vram memory alloc failed");
    p_vkBindImageMemory(s_dev, s_vram_img, s_vram_mem, 0);

    /* Clear to black and park in TRANSFER_SRC_OPTIMAL. */
    VkCommandBuffer cb = begin_oneshot();
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue black = {{0,0,0,0}};
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    p_vkCmdClearColorImage(cb, s_vram_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rng);
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    end_oneshot(cb);
    return 1;
}

/* ---- geometry pipeline (Phase 2) --------------------------------------- */
static VkShaderModule make_module(const uint32_t *code, uint32_t size) {
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = size; ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    p_vkCreateShaderModule(s_dev, &ci, NULL, &m);
    return m;
}

/* ---- push-constant blocks (must match the shaders' layouts) ------------- */
typedef struct { float shift, xoff, xhalf; } GeoPush;          /* 12 bytes */
typedef struct {
    float shift, xoff, xhalf;        /* 0,4,8 */
    int   semipass, maskset, filter; /* 12,16,20 */
    int   _pad[2];                   /* 24,28 -> ivec4 16-byte align */
    int   twin[4];                   /* 32..47 */
} TexPush;                           /* 48 bytes */
typedef struct {
    float shift;        /* 0 */
    int   stp_pass;     /* 4 */
    int   maskset;      /* 8 */
    int   src_div;      /* 12 */
    int   src_off[2];   /* 16,20 */
    int   _pad[2];      /* 24,28 -> ivec4 16-byte align */
    int   rect[4];      /* 32..47: x0,y0,x1,y1 native px */
} BlitPush;             /* 48 bytes */
typedef struct { int scale, off_x, off_y; } PackPush;          /* 12 bytes */

/* Create a device-local image + view (color aspect by default). */
static int make_image(VkFormat fmt, int w, int h, VkImageUsageFlags usage,
                      VkImageAspectFlags aspect,
                      VkImage *img, VkDeviceMemory *mem, VkImageView *view) {
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt;
    ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (p_vkCreateImage(s_dev, &ci, NULL, img) != VK_SUCCESS) return vk_die("image create failed");
    VkMemoryRequirements req; p_vkGetImageMemoryRequirements(s_dev, *img, &req);
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX || p_vkAllocateMemory(s_dev, &mi, NULL, mem) != VK_SUCCESS)
        return vk_die("image memory alloc failed");
    p_vkBindImageMemory(s_dev, *img, *mem, 0);
    if (view) {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = *img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt;
        vi.subresourceRange.aspectMask = aspect;
        vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
        if (p_vkCreateImageView(s_dev, &vi, NULL, view) != VK_SUCCESS)
            return vk_die("image view failed");
    }
    return 1;
}

static VkFormat choose_ds_format(void) {
    VkFormat cand[2] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT };
    for (int i = 0; i < 2; i++) {
        VkFormatProperties fp; p_vkGetPhysicalDeviceFormatProperties(s_phys, cand[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            return cand[i];
    }
    return VK_FORMAT_D24_UNORM_S8_UINT;
}

static int create_buffer_mapped(VkDeviceSize size, VkBuffer *buf, VkDeviceMemory *mem, void **map) {
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = size; bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (p_vkCreateBuffer(s_dev, &bci, NULL, buf) != VK_SUCCESS) return vk_die("vertex buffer failed");
    VkMemoryRequirements req; p_vkGetBufferMemoryRequirements(s_dev, *buf, &req);
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX || p_vkAllocateMemory(s_dev, &mi, NULL, mem) != VK_SUCCESS)
        return vk_die("vertex buffer memory failed");
    p_vkBindBufferMemory(s_dev, *buf, *mem, 0);
    p_vkMapMemory(s_dev, *mem, 0, size, 0, map);
    return 1;
}

/* Build all render targets, samplers, descriptors, pipeline layouts and the
 * pack compute pipeline. Graphics pipelines are built lazily by get_pipeline. */
static int create_render_targets(void) {
    vk_stats_reset();
    int S = s_scale;

    /* RGBA8 hr render-target view */
    VkImageViewCreateInfo vv = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vv.image = s_vram_img; vv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vv.format = VK_FORMAT_R8G8B8A8_UNORM;
    vv.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vv.subresourceRange.levelCount = 1; vv.subresourceRange.layerCount = 1;
    if (p_vkCreateImageView(s_dev, &vv, NULL, &s_vram_view) != VK_SUCCESS)
        return vk_die("vram image view failed");

    /* Native raw mirror (sampled + storage), depth/stencil, scratch, upload. */
    if (!make_image(VK_FORMAT_R16_UINT, VRAM_W, VRAM_H,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, &s_raw_img, &s_raw_mem, &s_raw_view)) return 0;
    s_ds_format = choose_ds_format();
    if (!make_image(s_ds_format, VRAM_W * S, VRAM_H * S,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, DS_ASPECT,
                    &s_ds_img, &s_ds_mem, &s_ds_view)) return 0;
    if (!make_image(VK_FORMAT_R8G8B8A8_UNORM, VRAM_W * S, VRAM_H * S,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, &s_scratch_img, &s_scratch_mem, &s_scratch_view)) return 0;
    if (!make_image(VK_FORMAT_R8G8B8A8_UNORM, VRAM_W, VRAM_H,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, &s_up_img, &s_up_mem, &s_up_view)) return 0;

    /* Clear raw mirror to 0 (park sampled) and stencil to 0 (park attachment). */
    {
        VkCommandBuffer cb = begin_oneshot();
        img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue zero = {{0,0,0,0}};
        VkImageSubresourceRange crng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        p_vkCmdClearColorImage(cb, s_raw_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &crng);
        img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        VkImageMemoryBarrier db = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        db.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; db.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        db.srcQueueFamilyIndex = db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        db.image = s_ds_img; db.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        db.subresourceRange.aspectMask = DS_ASPECT;
        db.subresourceRange.levelCount = 1; db.subresourceRange.layerCount = 1;
        p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, 0, NULL, 0, NULL, 1, &db);
        VkClearDepthStencilValue dsv = { 0.0f, 0 };
        VkImageSubresourceRange srng = { DS_ASPECT, 0, 1, 0, 1 };
        p_vkCmdClearDepthStencilImage(cb, s_ds_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dsv, 1, &srng);
        db.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        db.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        db.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        db.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, NULL, 0, NULL, 1, &db);
        end_oneshot(cb);
    }

    /* Render pass: color (hr, load/store) + depth-stencil (stencil load/store). */
    VkAttachmentDescription att[2] = {0};
    att[0].format = VK_FORMAT_R8G8B8A8_UNORM; att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att[1].format = s_ds_format; att[1].samples = VK_SAMPLE_COUNT_1_BIT;
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1; sub.pColorAttachments = &cref;
    sub.pDepthStencilAttachment = &dref;
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpi.attachmentCount = 2; rpi.pAttachments = att;
    rpi.subpassCount = 1; rpi.pSubpasses = &sub;
    if (p_vkCreateRenderPass(s_dev, &rpi, NULL, &s_rpass) != VK_SUCCESS)
        return vk_die("render pass failed");

    VkImageView fbviews[2] = { s_vram_view, s_ds_view };
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fi.renderPass = s_rpass; fi.attachmentCount = 2; fi.pAttachments = fbviews;
    fi.width = VRAM_W * S; fi.height = VRAM_H * S; fi.layers = 1;
    if (p_vkCreateFramebuffer(s_dev, &fi, NULL, &s_fbo) != VK_SUCCESS)
        return vk_die("framebuffer failed");

    /* Nearest sampler (texelFetch ignores filtering/addressing, but a combined
     * image sampler still needs one). */
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (p_vkCreateSampler(s_dev, &sci, NULL, &s_samp) != VK_SUCCESS) return vk_die("sampler failed");

    /* 1x1 RGBA8 dummy bound to unused HD atlas slots. */
    if (!make_image(VK_FORMAT_R8G8B8A8_UNORM, 1, 1,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, &s_hd_dummy_img, &s_hd_dummy_mem,
                    &s_hd_dummy_view)) return 0;
    {
        VkCommandBuffer cb = begin_oneshot();
        s_hd_dummy_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        img_to(cb, s_hd_dummy_img, &s_hd_dummy_layout, VK_IMAGE_LAYOUT_GENERAL);
        VkClearColorValue zero = {{0, 0, 0, 0}};
        VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        p_vkCmdClearColorImage(cb, s_hd_dummy_img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
        end_oneshot(cb);
    }

    /* Descriptor set layouts. ds_tex binds raw VRAM (0) plus four HD atlas
     * pages (1..4); ds_blit binds one sampled image. */
    {
        VkDescriptorSetLayoutBinding tb[5];
        for (int i = 0; i < 5; i++) {
            tb[i].binding = (uint32_t)i; tb[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            tb[i].descriptorCount = 1; tb[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            tb[i].pImmutableSamplers = NULL;
        }
        VkDescriptorSetLayoutCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        ci.bindingCount = 5; ci.pBindings = tb;
        if (p_vkCreateDescriptorSetLayout(s_dev, &ci, NULL, &s_dsl_tex) != VK_SUCCESS) return vk_die("dsl tex");
        ci.bindingCount = 1; ci.pBindings = tb;
        if (p_vkCreateDescriptorSetLayout(s_dev, &ci, NULL, &s_dsl_blit) != VK_SUCCESS) return vk_die("dsl blit");
        VkDescriptorSetLayoutBinding pb[2] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
        ci.bindingCount = 2; ci.pBindings = pb;
        if (p_vkCreateDescriptorSetLayout(s_dev, &ci, NULL, &s_dsl_pack) != VK_SUCCESS) return vk_die("dsl pack");
    }

    /* Descriptor pool + sets: ds_tex (1) + ds_pack (1) + blit ring (BLIT_DESC_RING). */
    {
        VkDescriptorPoolSize sizes[2] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, BLIT_DESC_RING + 6 },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          1 } };
        VkDescriptorPoolCreateInfo pci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pci.maxSets = BLIT_DESC_RING + 2; pci.poolSizeCount = 2; pci.pPoolSizes = sizes;
        if (p_vkCreateDescriptorPool(s_dev, &pci, NULL, &s_dpool) != VK_SUCCESS) return vk_die("desc pool");
        VkDescriptorSetLayout layouts[2] = { s_dsl_tex, s_dsl_pack };
        VkDescriptorSet *sets[2] = { &s_ds_tex, &s_ds_pack };
        for (int i = 0; i < 2; i++) {
            VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            ai.descriptorPool = s_dpool; ai.descriptorSetCount = 1; ai.pSetLayouts = &layouts[i];
            if (p_vkAllocateDescriptorSets(s_dev, &ai, sets[i]) != VK_SUCCESS) return vk_die("desc set alloc");
        }
        for (int i = 0; i < BLIT_DESC_RING; i++) {
            VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            ai.descriptorPool = s_dpool; ai.descriptorSetCount = 1; ai.pSetLayouts = &s_dsl_blit;
            if (p_vkAllocateDescriptorSets(s_dev, &ai, &s_ds_blit_ring[i]) != VK_SUCCESS) return vk_die("blit set alloc");
        }
        /* ds_tex: raw mirror + four HD atlas pages. ds_pack: hr sampled + raw storage. */
        VkDescriptorImageInfo raw_smp = { s_samp, s_raw_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo hd_smp[4];
        for (int i = 0; i < 4; i++) {
            hd_smp[i].sampler = s_samp; hd_smp[i].imageView = s_hd_dummy_view;
            hd_smp[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        VkDescriptorImageInfo hr_smp  = { s_samp, s_vram_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo raw_st  = { VK_NULL_HANDLE, s_raw_view, VK_IMAGE_LAYOUT_GENERAL };
        VkWriteDescriptorSet w[7] = {0};
        for (int i = 0; i < 7; i++) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        }
        w[0].dstSet = s_ds_tex; w[0].dstBinding = 0; w[0].pImageInfo = &raw_smp;
        for (int i = 0; i < 4; i++) {
            w[1 + i].dstSet = s_ds_tex; w[1 + i].dstBinding = (uint32_t)(1 + i);
            w[1 + i].pImageInfo = &hd_smp[i];
        }
        w[5].dstSet = s_ds_pack; w[5].dstBinding = 0; w[5].pImageInfo = &hr_smp;
        w[6].dstSet = s_ds_pack; w[6].dstBinding = 1; w[6].pImageInfo = &raw_st;
        w[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        p_vkUpdateDescriptorSets(s_dev, 7, w, 0, NULL);
    }

    /* Pipeline layouts. */
    {
        VkPushConstantRange pr;
        VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT; pr.offset = 0; pr.size = sizeof(GeoPush);
        li.pushConstantRangeCount = 1; li.pPushConstantRanges = &pr;
        if (p_vkCreatePipelineLayout(s_dev, &li, NULL, &s_pl_geo) != VK_SUCCESS) return vk_die("pl geo");
        pr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT; pr.size = sizeof(TexPush);
        li.setLayoutCount = 1; li.pSetLayouts = &s_dsl_tex;
        if (p_vkCreatePipelineLayout(s_dev, &li, NULL, &s_pl_tex) != VK_SUCCESS) return vk_die("pl tex");
        pr.size = sizeof(BlitPush); li.pSetLayouts = &s_dsl_blit;
        if (p_vkCreatePipelineLayout(s_dev, &li, NULL, &s_pl_blit) != VK_SUCCESS) return vk_die("pl blit");
        pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; pr.size = sizeof(PackPush); li.pSetLayouts = &s_dsl_pack;
        if (p_vkCreatePipelineLayout(s_dev, &li, NULL, &s_pl_pack) != VK_SUCCESS) return vk_die("pl pack");
    }

    /* Shader modules (kept for lazy graphics-pipeline creation). */
    s_mod_geo_v  = make_module(spv_geo_vert, spv_geo_vert_size);
    s_mod_geo_f  = make_module(spv_geo_frag, spv_geo_frag_size);
    s_mod_tex_v  = make_module(spv_geo_tex_vert, spv_geo_tex_vert_size);
    s_mod_tex_f  = make_module(spv_geo_tex_frag, spv_geo_tex_frag_size);
    s_mod_blit_v = make_module(spv_blit_vert, spv_blit_vert_size);
    s_mod_blit_f = make_module(spv_blit_frag, spv_blit_frag_size);
    if (!s_mod_geo_v || !s_mod_geo_f || !s_mod_tex_v || !s_mod_tex_f || !s_mod_blit_v || !s_mod_blit_f)
        return vk_die("shader module failed");

    /* Pack compute pipeline. */
    {
        VkShaderModule cm = make_module(spv_pack_comp, spv_pack_comp_size);
        if (!cm) return vk_die("pack module failed");
        VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = cm; ci.stage.pName = "main";
        ci.layout = s_pl_pack;
        VkResult r = p_vkCreateComputePipelines(s_dev, VK_NULL_HANDLE, 1, &ci, NULL, &s_pipe_pack);
        p_vkDestroyShaderModule(s_dev, cm, NULL);
        if (r != VK_SUCCESS) return vk_die("pack pipeline failed");
    }

    /* Vertex buffers (untextured + textured). */
    if (!create_buffer_mapped((VkDeviceSize)VK_VBUF_VERTS * sizeof(Vert),
                              &s_vbuf, &s_vbuf_mem, (void**)&s_vmap)) return 0;
    if (!create_buffer_mapped((VkDeviceSize)VK_TBUF_VERTS * sizeof(TexVert),
                              &s_tbuf, &s_tbuf_mem, (void**)&s_tmap)) return 0;
    gpu_sync();   /* complete the init clears (VRAM/raw/stencil) before any frame */
    s_ready = 1;
    /* CPU VRAM writes made before the context existed (facade routed to us
     * since gr_init, s_ready was 0) accumulated only in the CPU array — seed
     * a full-frame upload so the GPU images start coherent with it. */
    up_add(0, 0, VRAM_W - 1, VRAM_H - 1);
    flush_cpu_upload();
    return 1;
}

/* Lazily build + cache a graphics pipeline for (program, topology, blend,
 * stencil). prog 0 GEO / 1 TEX / 2 BLIT; topo 0 tri / 1 line; blend 0 off else
 * PS1 mode+1; stencil 0 SET / 1 CHECK-keep / 2 CHECK-invert. */
static VkPipeline get_pipeline(int prog, int topo, int blend, int stencil, int cmask) {
    int key = (((prog * PIPE_TOPOS + topo) * PIPE_BLENDS + blend) * PIPE_STENCILS + stencil)
              * PIPE_CMASKS + cmask;
    if (s_pipe_cache[key]) return s_pipe_cache[key];

    VkShaderModule vs, fs; VkPipelineLayout layout;
    VkVertexInputBindingDescription bind = {0};
    VkVertexInputAttributeDescription attrs[12]; uint32_t nattr;
    if (prog == 0) {            /* GEO */
        vs = s_mod_geo_v; fs = s_mod_geo_f; layout = s_pl_geo;
        bind = (VkVertexInputBindingDescription){ 0, sizeof(Vert), VK_VERTEX_INPUT_RATE_VERTEX };
        attrs[0] = (VkVertexInputAttributeDescription){ 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 };
        attrs[1] = (VkVertexInputAttributeDescription){ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 8 };
        nattr = 2;
    } else if (prog == 1) {     /* TEX */
        vs = s_mod_tex_v; fs = s_mod_tex_f; layout = s_pl_tex;
        bind = (VkVertexInputBindingDescription){ 0, sizeof(TexVert), VK_VERTEX_INPUT_RATE_VERTEX };
        attrs[0] = (VkVertexInputAttributeDescription){ 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 };
        attrs[1] = (VkVertexInputAttributeDescription){ 1, 0, VK_FORMAT_R32G32_SFLOAT, 8 };
        attrs[2] = (VkVertexInputAttributeDescription){ 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16 };
        attrs[3] = (VkVertexInputAttributeDescription){ 3, 0, VK_FORMAT_R32G32_SFLOAT, 32 };
        attrs[4] = (VkVertexInputAttributeDescription){ 4, 0, VK_FORMAT_R32G32_SFLOAT, 40 };
        attrs[5] = (VkVertexInputAttributeDescription){ 5, 0, VK_FORMAT_R32_SFLOAT, 48 };
        attrs[6] = (VkVertexInputAttributeDescription){ 6, 0, VK_FORMAT_R32_SFLOAT, 52 };
        attrs[7] = (VkVertexInputAttributeDescription){ 7, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 56 };
        attrs[8] = (VkVertexInputAttributeDescription){ 8, 0, VK_FORMAT_R32_SFLOAT, 72 };  /* a_q */
        attrs[9] = (VkVertexInputAttributeDescription){ 9, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 76 };  /* a_hd_source */
        attrs[10] = (VkVertexInputAttributeDescription){ 10, 0, VK_FORMAT_R32_SFLOAT, 92 };         /* a_hd_mode */
        attrs[11] = (VkVertexInputAttributeDescription){ 11, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 96 }; /* a_hd_atlas */
        nattr = 12;
    } else {                    /* BLIT (vertex-less: rect from push constant) */
        vs = s_mod_blit_v; fs = s_mod_blit_f; layout = s_pl_blit;
        nattr = 0;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   stages[0].module = vs; stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = fs; stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vin.vertexBindingDescriptionCount = nattr ? 1 : 0; vin.pVertexBindingDescriptions = nattr ? &bind : NULL;
    vin.vertexAttributeDescriptionCount = nattr; vin.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = topo == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    /* Blend (PS1 modes). Alpha always replaced so the colour-alpha mask mirror
     * is exact (src ONE / dst ZERO). */
    VkPipelineColorBlendAttachmentState cba = {0};
    cba.colorWriteMask = cmask ? 0 : 0xF;
    float bc[4] = {1,1,1,1};
    if (blend == 0) {
        cba.blendEnable = VK_FALSE;
    } else {
        cba.blendEnable = VK_TRUE;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        switch (blend - 1) {
        case 0: /* B/2 + F/2 */
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA;
            cba.colorBlendOp = VK_BLEND_OP_ADD; bc[0]=bc[1]=bc[2]=bc[3]=0.5f; break;
        case 1: /* B + F */
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE; cba.colorBlendOp = VK_BLEND_OP_ADD; break;
        case 2: /* B - F */
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT; break;
        case 3: /* B + F/4 */
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.colorBlendOp = VK_BLEND_OP_ADD; bc[0]=bc[1]=bc[2]=bc[3]=0.25f; break;
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    cb.blendConstants[0]=bc[0]; cb.blendConstants[1]=bc[1]; cb.blendConstants[2]=bc[2]; cb.blendConstants[3]=bc[3];

    /* Stencil = bit15 mirror (bit0). SET: always+replace, dyn ref. CHECK: test
     * stored==0; write 1 via INVERT (stencil 2) or leave (stencil 1). */
    VkStencilOpState st = {0};
    st.compareMask = 0x01; st.writeMask = 0x01; st.reference = 0;
    if (stencil == 0)      { st.compareOp = VK_COMPARE_OP_ALWAYS; st.failOp = VK_STENCIL_OP_KEEP; st.passOp = VK_STENCIL_OP_REPLACE; st.depthFailOp = VK_STENCIL_OP_KEEP; }
    else if (stencil == 1) { st.compareOp = VK_COMPARE_OP_EQUAL;  st.failOp = VK_STENCIL_OP_KEEP; st.passOp = VK_STENCIL_OP_KEEP;    st.depthFailOp = VK_STENCIL_OP_KEEP; }
    else                   { st.compareOp = VK_COMPARE_OP_EQUAL;  st.failOp = VK_STENCIL_OP_KEEP; st.passOp = VK_STENCIL_OP_INVERT;  st.depthFailOp = VK_STENCIL_OP_KEEP; }
    VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    dss.depthTestEnable = VK_FALSE; dss.depthWriteEnable = VK_FALSE;
    dss.stencilTestEnable = VK_TRUE; dss.front = st; dss.back = st;

    VkDynamicState dyn[3] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 3; dy.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pi.stageCount = 2; pi.pStages = stages;
    pi.pVertexInputState = &vin; pi.pInputAssemblyState = &ia;
    pi.pViewportState = &vp; pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms; pi.pDepthStencilState = &dss; pi.pColorBlendState = &cb;
    pi.pDynamicState = &dy; pi.layout = layout; pi.renderPass = s_rpass;
    VkPipeline p = VK_NULL_HANDLE;
    if (p_vkCreateGraphicsPipelines(s_dev, VK_NULL_HANDLE, 1, &pi, NULL, &p) != VK_SUCCESS) {
        vk_die("graphics pipeline create failed"); return VK_NULL_HANDLE;
    }
    s_pipe_cache[key] = p;
    return p;
}

/* PSX 1555 -> RGBA8 (bit15 mask -> alpha). */
static inline void rgb555_to_rgba8(uint16_t p, uint8_t out[4]) {
    out[0] = (uint8_t)(((p)        & 0x1F) << 3);
    out[1] = (uint8_t)(((p >> 5)   & 0x1F) << 3);
    out[2] = (uint8_t)(((p >> 10)  & 0x1F) << 3);
    out[3] = (uint8_t)((p & 0x8000) ? 0xFF : 0x00);
}
static inline uint16_t rgba8_to_rgb555(const uint8_t in[4]) {
    return (uint16_t)(((in[0] >> 3) & 0x1F) |
                      (((in[1] >> 3) & 0x1F) << 5) |
                      (((in[2] >> 3) & 0x1F) << 10) |
                      (in[3] >= 0x80 ? 0x8000 : 0));
}

int vk_renderer_init_context(SDL_Window *win) {
    s_win = win;
#if defined(PSX_SDL3)
    if (!SDL_Vulkan_LoadLibrary(NULL))
#else
    if (SDL_Vulkan_LoadLibrary(NULL) != 0)
#endif
        return vk_die("SDL_Vulkan_LoadLibrary failed (no Vulkan ICD?)");
    p_vkGetInstanceProcAddr =
        (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
    if (!p_vkGetInstanceProcAddr) return vk_die("no vkGetInstanceProcAddr from SDL");

    if (!load_global_funcs()) return 0;
    if (!create_instance()) return 0;
    if (!load_instance_funcs()) return 0;
#if defined(PSX_SDL3)
    if (!SDL_Vulkan_CreateSurface(s_win, s_instance, NULL, &s_surface))
#else
    if (!SDL_Vulkan_CreateSurface(s_win, s_instance, &s_surface))
#endif
        return vk_die("SDL_Vulkan_CreateSurface failed");
    if (!pick_device()) return 0;
    if (!create_device()) return 0;

    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = s_qfam;
    if (p_vkCreateCommandPool(s_dev, &pi, NULL, &s_cmd_pool) != VK_SUCCESS)
        return vk_die("vkCreateCommandPool failed");
    /* Work pool for one-shot ops, bulk-reset at gpu_sync (TRANSIENT: short-lived
     * CBs). */
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    if (p_vkCreateCommandPool(s_dev, &pi, NULL, &s_work_pool) != VK_SUCCESS)
        return vk_die("vkCreateCommandPool(work) failed");
    {
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = s_work_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = WORK_CB_RING;
        if (p_vkAllocateCommandBuffers(s_dev, &ai, s_work_cmds) != VK_SUCCESS)
            return vk_die("vkAllocateCommandBuffers(work ring) failed");
    }

    if (!create_swapchain()) return 0;
    if (!create_sync()) return 0;
    if (!create_vram_image()) return 0;
    if (!create_render_targets()) return 0;

    s_ctx_ok = 1;
    herc_tel_event("renderer_vulkan_ready",
                   "format=%u extent=%ux%d swapchain_images=%u capture_src=%d hd_authority=%d",
                   (unsigned)s_sc_format, (unsigned)s_sc_extent.width,
                   (unsigned)s_sc_extent.height, (unsigned)s_sc_count,
                   s_sc_capture_supported ? 1 : 0, s_hd_native_authority ? 1 : 0);
    vk_log("instance/device/swapchain/VRAM + raw mirror/pipelines ready");
    return 1;
}

static void cpres_cache_free(void);   /* fwd: CPU-present resource cache */
static void overlay_cache_free(void); /* fwd: in-game menu overlay image cache */
static void osd_staging_free(void);
void vk_renderer_shutdown(void) {
    if (!s_dev) return;
    p_vkDeviceWaitIdle(s_dev);
    pp_destroy_all();
    vk_gpu_sync_internal();   /* reclaim deferred staging before tearing down */
    cpres_cache_free();       /* FMV CPU-present cached image + staging */
    overlay_cache_free();     /* in-game menu overlay image + staging */
    osd_staging_free();       /* host toast OSD staging */
    for (int i = 0; i < STAGING_CACHE_MAX; ++i) {
        if (s_staging_cache[i].buf)
            staging_destroy(s_staging_cache[i].buf, s_staging_cache[i].mem);
    }
    wide_free_all();          /* native-wide surfaces (color + DS + framebuffers) */
    for (int i = 0; i < PIPE_CACHE_N; i++)
        if (s_pipe_cache[i]) p_vkDestroyPipeline(s_dev, s_pipe_cache[i], NULL);
    if (s_pipe_pack)   p_vkDestroyPipeline(s_dev, s_pipe_pack, NULL);
    if (s_mod_geo_v)   p_vkDestroyShaderModule(s_dev, s_mod_geo_v, NULL);
    if (s_mod_geo_f)   p_vkDestroyShaderModule(s_dev, s_mod_geo_f, NULL);
    if (s_mod_tex_v)   p_vkDestroyShaderModule(s_dev, s_mod_tex_v, NULL);
    if (s_mod_tex_f)   p_vkDestroyShaderModule(s_dev, s_mod_tex_f, NULL);
    if (s_mod_blit_v)  p_vkDestroyShaderModule(s_dev, s_mod_blit_v, NULL);
    if (s_mod_blit_f)  p_vkDestroyShaderModule(s_dev, s_mod_blit_f, NULL);
    if (s_pl_geo)  p_vkDestroyPipelineLayout(s_dev, s_pl_geo, NULL);
    if (s_pl_tex)  p_vkDestroyPipelineLayout(s_dev, s_pl_tex, NULL);
    if (s_pl_blit) p_vkDestroyPipelineLayout(s_dev, s_pl_blit, NULL);
    if (s_pl_pack) p_vkDestroyPipelineLayout(s_dev, s_pl_pack, NULL);
    if (s_dpool)    p_vkDestroyDescriptorPool(s_dev, s_dpool, NULL);
    if (s_dsl_tex)  p_vkDestroyDescriptorSetLayout(s_dev, s_dsl_tex, NULL);
    if (s_dsl_pack) p_vkDestroyDescriptorSetLayout(s_dev, s_dsl_pack, NULL);
    if (s_dsl_blit) p_vkDestroyDescriptorSetLayout(s_dev, s_dsl_blit, NULL);
    vk_hd_free_context();
    if (s_samp)     p_vkDestroySampler(s_dev, s_samp, NULL);
    if (s_fbo)         p_vkDestroyFramebuffer(s_dev, s_fbo, NULL);
    if (s_rpass)       p_vkDestroyRenderPass(s_dev, s_rpass, NULL);
    if (s_vram_view)   p_vkDestroyImageView(s_dev, s_vram_view, NULL);
    if (s_raw_view)    p_vkDestroyImageView(s_dev, s_raw_view, NULL);
    if (s_ds_view)     p_vkDestroyImageView(s_dev, s_ds_view, NULL);
    if (s_scratch_view)p_vkDestroyImageView(s_dev, s_scratch_view, NULL);
    if (s_up_view)     p_vkDestroyImageView(s_dev, s_up_view, NULL);
    if (s_vbuf)        p_vkDestroyBuffer(s_dev, s_vbuf, NULL);
    if (s_vbuf_mem)    p_vkFreeMemory(s_dev, s_vbuf_mem, NULL);
    if (s_tbuf)        p_vkDestroyBuffer(s_dev, s_tbuf, NULL);
    if (s_tbuf_mem)    p_vkFreeMemory(s_dev, s_tbuf_mem, NULL);
    if (s_vram_img) { p_vkDestroyImage(s_dev, s_vram_img, NULL); s_vram_img = VK_NULL_HANDLE; }
    if (s_vram_mem) { p_vkFreeMemory(s_dev, s_vram_mem, NULL); s_vram_mem = VK_NULL_HANDLE; }
    if (s_raw_img)     p_vkDestroyImage(s_dev, s_raw_img, NULL);
    if (s_raw_mem)     p_vkFreeMemory(s_dev, s_raw_mem, NULL);
    if (s_ds_img)      p_vkDestroyImage(s_dev, s_ds_img, NULL);
    if (s_ds_mem)      p_vkFreeMemory(s_dev, s_ds_mem, NULL);
    if (s_scratch_img) p_vkDestroyImage(s_dev, s_scratch_img, NULL);
    if (s_scratch_mem) p_vkFreeMemory(s_dev, s_scratch_mem, NULL);
    if (s_up_img)      p_vkDestroyImage(s_dev, s_up_img, NULL);
    if (s_up_mem)      p_vkFreeMemory(s_dev, s_up_mem, NULL);
    for (int i = 0; i < VK_FRAMES; i++) {
        if (s_sem_acquire[i]) p_vkDestroySemaphore(s_dev, s_sem_acquire[i], NULL);
        if (s_sem_render[i])  p_vkDestroySemaphore(s_dev, s_sem_render[i], NULL);
        if (s_fence[i])       p_vkDestroyFence(s_dev, s_fence[i], NULL);
    }
    destroy_swapchain();
    if (s_work_pool) p_vkDestroyCommandPool(s_dev, s_work_pool, NULL);
    if (s_cmd_pool) p_vkDestroyCommandPool(s_dev, s_cmd_pool, NULL);
    p_vkDestroyDevice(s_dev, NULL); s_dev = VK_NULL_HANDLE;
    if (s_surface) p_vkDestroySurfaceKHR(s_instance, s_surface, NULL);
    if (s_instance) p_vkDestroyInstance(s_instance, NULL);
    s_ctx_ok = 0;
}

void vk_renderer_set_present_mode(int mode) { s_present_mode_req = mode; }

/* ---- present ----------------------------------------------------------- */
/* Acquire a swapchain image, run `record` (which leaves it in
 * PRESENT_SRC_KHR-ready state), submit, present. record may be NULL for a
 * blank (the image is cleared to black). Returns 1 on success. */
static int acquire_present(VkImage *out_sc, VkCommandBuffer *out_cb,
                           uint32_t *out_idx, uint32_t *out_frame) {
    uint32_t fr = s_frame_idx % VK_FRAMES;
    p_vkWaitForFences(s_dev, 1, &s_fence[fr], VK_TRUE, UINT64_MAX);
    uint32_t img_idx = 0;
    uint64_t acquire_start = SDL_GetPerformanceCounter();
    VkResult r = p_vkAcquireNextImageKHR(s_dev, s_swapchain, UINT64_MAX,
                                         s_sem_acquire[fr], VK_NULL_HANDLE, &img_idx);
    s_perf_cur.acquire_us += perf_elapsed_us(acquire_start);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        p_vkDeviceWaitIdle(s_dev);
        destroy_swapchain();
        if (!create_swapchain()) return 0;
        return 0;  /* skip this frame; next one uses the new swapchain */
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return 0;
    p_vkResetFences(s_dev, 1, &s_fence[fr]);
    p_vkResetCommandBuffer(s_cmd[fr], 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    p_vkBeginCommandBuffer(s_cmd[fr], &bi);
    *out_sc = s_sc_images[img_idx];
    *out_cb = s_cmd[fr];
    *out_idx = img_idx;
    *out_frame = fr;
    return 1;
}

/* Copy host toast into the swapchain (must still be TRANSFER_DST). Opaque
 * overwrite — host_osd bakes an opaque panel so no blend pass is needed. */
static VkBuffer       s_osd_buf  = VK_NULL_HANDLE;
static VkDeviceMemory s_osd_mem  = VK_NULL_HANDLE;
static void          *s_osd_map  = NULL;
static VkDeviceSize   s_osd_cap  = 0;

static void osd_staging_free(void) {
    if (s_osd_buf) {
        staging_destroy(s_osd_buf, s_osd_mem);
        s_osd_buf = VK_NULL_HANDLE;
        s_osd_mem = VK_NULL_HANDLE;
    }
    s_osd_map = NULL;
    s_osd_cap = 0;
}

static void vk_osd_copy_rect(VkCommandBuffer cb, VkImage sc,
                             const uint32_t *px, int w, int h,
                             int x, int y, VkDeviceSize buf_off) {
    if (!px || w <= 0 || h <= 0) return;
    int dw = w, dh = h;
    if (x + dw > (int)s_sc_extent.width) dw = (int)s_sc_extent.width - x;
    if (y + dh > (int)s_sc_extent.height) dh = (int)s_sc_extent.height - y;
    if (dw < 1 || dh < 1) return;
    memcpy((uint8_t *)s_osd_map + (size_t)buf_off, px,
           (size_t)w * (size_t)h * 4u);
    VkBufferImageCopy bc = {0};
    bc.bufferOffset = buf_off;
    bc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bc.imageSubresource.layerCount = 1;
    bc.imageOffset.x = x;
    bc.imageOffset.y = y;
    bc.imageExtent.width = (uint32_t)dw;
    bc.imageExtent.height = (uint32_t)dh;
    bc.imageExtent.depth = 1;
    bc.bufferRowLength = (uint32_t)w;
    bc.bufferImageHeight = (uint32_t)h;
    p_vkCmdCopyBufferToImage(cb, s_osd_buf, sc,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bc);
}

static int vk_overlay_draw(VkCommandBuffer cb, uint32_t idx,
                           const uint32_t *px, int w, int h);
#if defined(PS5_HAVE_RADV)
static int vk_ps5_overlay_capture_begin(void);
static void vk_ps5_overlay_capture_record(VkCommandBuffer cb, VkImage sc);
static void vk_ps5_overlay_capture_finish(uint32_t fr);
static int vk_ps5_final_capture_begin(void);
static void vk_ps5_final_capture_record(VkCommandBuffer cb, VkImage sc);
static void vk_ps5_final_capture_finish(uint32_t fr);
#endif

static void vk_osd_blit(VkCommandBuffer cb, VkImage sc, uint32_t idx) {
    const uint32_t *text_px = NULL, *vol_px = NULL, *rw_px = NULL, *ssm_px = NULL;
    const uint32_t *menu_px = NULL;
    int tw = 0, th = 0, vw = 0, vh = 0, rw = 0, rh = 0, sw = 0, sh = 0, mw = 0, mh = 0;
    const int have_text = host_osd_image(&text_px, &tw, &th) && text_px;
    const int have_vol = host_osd_volume_image(&vol_px, &vw, &vh) && vol_px;
    const int have_rw = psx_rewind_overlay_image(&rw_px, &rw, &rh) && rw_px;
    const int have_ssm =
        psx_savestate_menu_overlay_image(&ssm_px, &sw, &sh) && ssm_px;
    /* Title in-game menu (launcher_native/hl_launcher.cpp): straight-alpha
     * full-window ARGB8888. GL composites it as a textured blend; Vulkan must
     * alpha-blend it over the presented frame, never opaque-copy it. */
    const int have_menu =
        psx_game_menu_overlay_image(&menu_px, &mw, &mh) && menu_px && mw > 0 && mh > 0;
    if (!have_text && !have_vol && !have_rw && !have_ssm && !have_menu) {
        host_osd_present_done();
        return;
    }
    /* Only BGRA swapchains match ARGB8888 LE packing used by host_osd. */
    if (s_sc_format != VK_FORMAT_B8G8R8A8_UNORM &&
        s_sc_format != VK_FORMAT_B8G8R8A8_SRGB) {
        host_osd_present_done();
        return;
    }
    /* Blend the menu over the held game frame first; opaque OSD panels/copies
     * go on top in TRANSFER_DST_OPTIMAL afterwards. */
    if (have_menu) {
        if (!vk_overlay_draw(cb, idx, menu_px, mw, mh)) {
            static int logged;
            if (!logged) {
                logged = 1;
                fprintf(stdout, "psxrecomp: vulkan: menu overlay pass failed\n");
            }
        }
    }
    VkDeviceSize text_bytes =
        have_text ? (VkDeviceSize)tw * (VkDeviceSize)th * 4u : 0;
    VkDeviceSize vol_bytes =
        have_vol ? (VkDeviceSize)vw * (VkDeviceSize)vh * 4u : 0;
    VkDeviceSize rw_bytes =
        have_rw ? (VkDeviceSize)rw * (VkDeviceSize)rh * 4u : 0;
    VkDeviceSize ssm_bytes =
        have_ssm ? (VkDeviceSize)sw * (VkDeviceSize)sh * 4u : 0;
    VkDeviceSize bytes = text_bytes + vol_bytes + rw_bytes + ssm_bytes;
    if (bytes > s_osd_cap) {
        p_vkQueueWaitIdle(s_queue);
        osd_staging_free();
        if (!make_staging(bytes, &s_osd_buf, &s_osd_mem, &s_osd_map)) {
            host_osd_present_done();
            return;
        }
        s_osd_cap = bytes;
    }
    const int margin = 8;
    VkDeviceSize off = 0;
    if (have_text) {
        vk_osd_copy_rect(cb, sc, text_px, tw, th, margin, margin, off);
        off += text_bytes;
    }
    if (have_vol) {
        int x = ((int)s_sc_extent.width > vw + margin)
                    ? ((int)s_sc_extent.width - vw - margin)
                    : margin;
        int y = ((int)s_sc_extent.height > vh)
                    ? (((int)s_sc_extent.height - vh) / 2)
                    : margin;
        vk_osd_copy_rect(cb, sc, vol_px, vw, vh, x, y, off);
        off += vol_bytes;
    }
    if (have_rw) {
        float slide = psx_rewind_slide();
        int x = ((int)s_sc_extent.width > rw)
                    ? (((int)s_sc_extent.width - rw) / 2)
                    : 0;
        int y = (int)s_sc_extent.height - (int)((float)rh * slide + 0.5f);
        vk_osd_copy_rect(cb, sc, rw_px, rw, rh, x, y, off);
        off += rw_bytes;
    }
    if (have_ssm) {
        int x = ((int)s_sc_extent.width > sw)
                    ? (((int)s_sc_extent.width - sw) / 2)
                    : 0;
        int y = ((int)s_sc_extent.height > sh)
                    ? (((int)s_sc_extent.height - sh) / 2)
                    : 0;
        vk_osd_copy_rect(cb, sc, ssm_px, sw, sh, x, y, off);
    }
    host_osd_present_done();
}

static void submit_present(VkCommandBuffer cb, uint32_t img_idx, uint32_t fr);

static void finish_present(VkCommandBuffer cb, VkImage sc,
                           uint32_t img_idx, uint32_t fr) {
    vk_osd_blit(cb, sc, img_idx);
#if defined(PS5_HAVE_RADV)
    /* Optional post-OSD verification capture (marker /app0/overlay_shot):
     * unlike the pre-OSD present_shot capture, this includes the menu. */
    const int ovcap = vk_ps5_overlay_capture_begin();
    if (ovcap) vk_ps5_overlay_capture_record(cb, sc);
    const int fcap = vk_ps5_final_capture_begin();
    if (fcap) vk_ps5_final_capture_record(cb, sc);
#endif
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    submit_present(cb, img_idx, fr);
#if defined(PS5_HAVE_RADV)
    if (fcap) vk_ps5_final_capture_finish(fr);
    if (ovcap) vk_ps5_overlay_capture_finish(fr);
#endif
}

static void submit_present(VkCommandBuffer cb, uint32_t img_idx, uint32_t fr) {
    p_vkEndCommandBuffer(cb);
    /* Present command buffers write the acquired swapchain image with
     * transfer barriers, clears, and blits. Waiting only at color attachment
     * output does not order those operations after presentation-engine
     * release on stricter drivers. */
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT |
                                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &s_sem_acquire[fr];
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s_sem_render[fr];
    p_vkQueueSubmit(s_queue, 1, &si, s_fence[fr]);

    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &s_sem_render[fr];
    pi.swapchainCount = 1; pi.pSwapchains = &s_swapchain;
    pi.pImageIndices = &img_idx;
    uint64_t present_start = SDL_GetPerformanceCounter();
    VkResult present_result = p_vkQueuePresentKHR(s_queue, &pi);
    if (present_result == VK_SUCCESS || present_result == VK_SUBOPTIMAL_KHR)
        vk_present_stats_note();
    s_perf_cur.present_us += perf_elapsed_us(present_start);
    s_frame_idx++;
}

/* Compute a letterbox rect for the swapchain given a source aspect. */
static void letterbox(int sw, int sh, int aw, int ah, VkOffset3D off[2]) {
    /* center-fit aw:ah inside sw x sh */
    int tw = sw, th = sw * ah / aw;
    if (th > sh) { th = sh; tw = sh * aw / ah; }
    int x = (sw - tw) / 2, y = (sh - th) / 2;
    off[0].x = x;       off[0].y = y;       off[0].z = 0;
    off[1].x = x + tw;  off[1].y = y + th;  off[1].z = 1;
}

/* ---- opaque swapchain present pass --------------------------------------- */
/* The plain present path blitted the VRAM image into the swapchain with
 * vkCmdBlitImage, which copies alpha too. VRAM alpha is the PSX mask/STP bit
 * (0 on most pixels), and AMD's compositor honours it despite
 * VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR: parts of the window turned transparent
 * (black/white blocks of whatever is behind it). This pass draws the displayed
 * rect with a fullscreen triangle whose fragment shader writes alpha = 1.
 * Everything is created lazily on first use; any failure sets s_pp_failed and
 * the callers fall back to the original blit. The render pass ends in
 * TRANSFER_DST_OPTIMAL so finish_present() (OSD blit + present barrier) runs
 * unchanged. Format-dependent objects are released with the swapchain. */
static VkRenderPass          s_pp_rp;
static VkImageView           s_pp_views[8];
static VkFramebuffer         s_pp_fbs[8];
static VkPipeline            s_pp_pipe;
static VkDescriptorSetLayout s_pp_dsl;
static VkPipelineLayout      s_pp_pl;
static VkDescriptorPool      s_pp_pool;
static VkDescriptorSet       s_pp_ds[VK_FRAMES];
static VkShaderModule        s_pp_vs, s_pp_fs;
static VkSampler             s_pp_near, s_pp_lin;
static int                   s_pp_failed;

typedef struct { float src_rect[4]; } PresentPush;

/* Swapchain-lifetime objects (the render pass depends on s_sc_format). */
static void ov_release_swapchain(void);
static void ov_destroy_all(void);

static void pp_release_swapchain(void) {
    for (int i = 0; i < 8; i++) {
        if (s_pp_fbs[i])   { p_vkDestroyFramebuffer(s_dev, s_pp_fbs[i], NULL); s_pp_fbs[i] = VK_NULL_HANDLE; }
        if (s_pp_views[i]) { p_vkDestroyImageView(s_dev, s_pp_views[i], NULL); s_pp_views[i] = VK_NULL_HANDLE; }
    }
    if (s_pp_pipe) { p_vkDestroyPipeline(s_dev, s_pp_pipe, NULL); s_pp_pipe = VK_NULL_HANDLE; }
    if (s_pp_rp)   { p_vkDestroyRenderPass(s_dev, s_pp_rp, NULL); s_pp_rp = VK_NULL_HANDLE; }
    ov_release_swapchain();
}

static void pp_destroy_all(void) {
    pp_release_swapchain();
    ov_destroy_all();
    if (s_pp_pool) { p_vkDestroyDescriptorPool(s_dev, s_pp_pool, NULL); s_pp_pool = VK_NULL_HANDLE; }
    if (s_pp_pl)   { p_vkDestroyPipelineLayout(s_dev, s_pp_pl, NULL); s_pp_pl = VK_NULL_HANDLE; }
    if (s_pp_dsl)  { p_vkDestroyDescriptorSetLayout(s_dev, s_pp_dsl, NULL); s_pp_dsl = VK_NULL_HANDLE; }
    if (s_pp_vs)   { p_vkDestroyShaderModule(s_dev, s_pp_vs, NULL); s_pp_vs = VK_NULL_HANDLE; }
    if (s_pp_fs)   { p_vkDestroyShaderModule(s_dev, s_pp_fs, NULL); s_pp_fs = VK_NULL_HANDLE; }
    if (s_pp_near) { p_vkDestroySampler(s_dev, s_pp_near, NULL); s_pp_near = VK_NULL_HANDLE; }
    if (s_pp_lin)  { p_vkDestroySampler(s_dev, s_pp_lin, NULL); s_pp_lin = VK_NULL_HANDLE; }
    s_pp_failed = 0;
}

/* Device-lifetime objects: shaders, samplers, set layout, pool, sets, layout. */
static int pp_init_device_objects(void) {
    if (s_pp_pl) return 1;
    s_pp_vs = make_module(spv_present_vert, spv_present_vert_size);
    s_pp_fs = make_module(spv_present_frag, spv_present_frag_size);
    if (!s_pp_vs || !s_pp_fs) return 0;

    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (p_vkCreateSampler(s_dev, &sci, NULL, &s_pp_near) != VK_SUCCESS) return 0;
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    if (p_vkCreateSampler(s_dev, &sci, NULL, &s_pp_lin) != VK_SUCCESS) return 0;

    VkDescriptorSetLayoutBinding b = {0};
    b.binding = 0; b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 1; b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 1; dci.pBindings = &b;
    if (p_vkCreateDescriptorSetLayout(s_dev, &dci, NULL, &s_pp_dsl) != VK_SUCCESS) return 0;

    /* One set per in-flight frame: acquire_present waits the frame fence, so
     * the set is idle when it is rewritten for the next present. */
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_FRAMES };
    VkDescriptorPoolCreateInfo pci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pci.maxSets = VK_FRAMES; pci.poolSizeCount = 1; pci.pPoolSizes = &ps;
    if (p_vkCreateDescriptorPool(s_dev, &pci, NULL, &s_pp_pool) != VK_SUCCESS) return 0;
    for (int i = 0; i < VK_FRAMES; i++) {
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = s_pp_pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &s_pp_dsl;
        if (p_vkAllocateDescriptorSets(s_dev, &ai, &s_pp_ds[i]) != VK_SUCCESS) return 0;
    }

    VkPushConstantRange pr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PresentPush) };
    VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    li.setLayoutCount = 1; li.pSetLayouts = &s_pp_dsl;
    li.pushConstantRangeCount = 1; li.pPushConstantRanges = &pr;
    return p_vkCreatePipelineLayout(s_dev, &li, NULL, &s_pp_pl) == VK_SUCCESS;
}

static int pp_init_swapchain_objects(void) {
    if (s_pp_pipe) return 1;
    VkAttachmentDescription att = {0};
    att.format = s_sc_format; att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;          /* black letterbox bars */
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;   /* finish_present */
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1; sub.pColorAttachments = &cref;
    VkSubpassDependency dep[2] = {0};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    /* The OSD blit in finish_present writes the image with transfer ops. */
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpi.attachmentCount = 1; rpi.pAttachments = &att;
    rpi.subpassCount = 1; rpi.pSubpasses = &sub;
    rpi.dependencyCount = 2; rpi.pDependencies = dep;
    if (p_vkCreateRenderPass(s_dev, &rpi, NULL, &s_pp_rp) != VK_SUCCESS) return 0;

    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   st[0].module = s_pp_vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = s_pp_fs; st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba = {0};
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = st;
    ci.pVertexInputState = &vin; ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp; ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms; ci.pColorBlendState = &cb; ci.pDynamicState = &dy;
    ci.layout = s_pp_pl; ci.renderPass = s_pp_rp;
    return p_vkCreateGraphicsPipelines(s_dev, VK_NULL_HANDLE, 1, &ci, NULL, &s_pp_pipe) == VK_SUCCESS;
}

/* Framebuffer for swapchain image idx, created on first use. */
static VkFramebuffer pp_framebuffer(uint32_t idx) {
    if (idx >= 8 || idx >= s_sc_count) return VK_NULL_HANDLE;
    if (s_pp_fbs[idx]) return s_pp_fbs[idx];
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = s_sc_images[idx]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = s_sc_format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
    if (p_vkCreateImageView(s_dev, &vi, NULL, &s_pp_views[idx]) != VK_SUCCESS) {
        s_pp_views[idx] = VK_NULL_HANDLE; return VK_NULL_HANDLE;
    }
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fi.renderPass = s_pp_rp; fi.attachmentCount = 1; fi.pAttachments = &s_pp_views[idx];
    fi.width = s_sc_extent.width; fi.height = s_sc_extent.height; fi.layers = 1;
    if (p_vkCreateFramebuffer(s_dev, &fi, NULL, &s_pp_fbs[idx]) != VK_SUCCESS)
        s_pp_fbs[idx] = VK_NULL_HANDLE;
    return s_pp_fbs[idx];
}

/* Record the opaque present of src_view (already SHADER_READ_ONLY_OPTIMAL,
 * normalized src rect u0..v1) into the letterbox rect dst of the acquired
 * swapchain image, leaving it in TRANSFER_DST_OPTIMAL. Returns 0 (and records
 * nothing) when the pass is unavailable: the caller then uses the blit. */
static int pp_draw(VkCommandBuffer cb, uint32_t idx, uint32_t fr, VkImageView src_view,
                   int linear, const VkOffset3D dst[2],
                   float u0, float v0, float u1, float v1) {
    if (s_pp_failed) return 0;
    if (!pp_init_device_objects() || !pp_init_swapchain_objects()) {
        s_pp_failed = 1;
        fprintf(stdout, "psxrecomp: vulkan: present pass unavailable, using blit\n");
        return 0;
    }
    VkFramebuffer fb = pp_framebuffer(idx);
    if (!fb) return 0;

    VkDescriptorImageInfo ii = { linear ? s_pp_lin : s_pp_near, src_view,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstSet = s_pp_ds[fr]; w.dstBinding = 0; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    p_vkUpdateDescriptorSets(s_dev, 1, &w, 0, NULL);

    VkClearValue clear = {0};
    clear.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = s_pp_rp; bi.framebuffer = fb;
    bi.renderArea.extent = s_sc_extent;
    bi.clearValueCount = 1; bi.pClearValues = &clear;
    p_vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport view = { (float)dst[0].x, (float)dst[0].y,
                        (float)(dst[1].x - dst[0].x), (float)(dst[1].y - dst[0].y), 0.0f, 1.0f };
    VkRect2D sci = { { dst[0].x, dst[0].y },
                     { (uint32_t)(dst[1].x - dst[0].x), (uint32_t)(dst[1].y - dst[0].y) } };
    p_vkCmdSetViewport(cb, 0, 1, &view);
    p_vkCmdSetScissor(cb, 0, 1, &sci);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pp_pipe);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pp_pl, 0, 1, &s_pp_ds[fr], 0, NULL);
    PresentPush pc = { { u0, v0, u1, v1 } };
    p_vkCmdPushConstants(cb, s_pp_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    p_vkCmdDraw(cb, 3, 1, 0, 0);
    p_vkCmdEndRenderPass(cb);
    return 1;
}

/* ---- title in-game menu overlay (alpha-blended full-window image) --------
 * The title menu (launcher_native/hl_launcher.cpp) hands over a straight-alpha
 * ARGB8888 image the size of the window. It must be blended over the presented
 * frame (pp_draw / blit / blank), not opaque-copied like the OSD toasts.
 * Render pass: LOAD_OP_LOAD, TRANSFER_DST_OPTIMAL -> COLOR_ATTACHMENT ->
 * TRANSFER_DST_OPTIMAL, so finish_present()'s OSD copies and barrier follow
 * unchanged. All objects are swapchain/device lifetime and destroyed with the
 * present pass. */
static VkRenderPass          s_ov_rp;
static VkImageView           s_ov_views[8];
static VkFramebuffer         s_ov_fbs[8];
static VkPipeline            s_ov_pipe;
static VkShaderModule        s_ov_fs;
static VkDescriptorSetLayout s_ov_dsl;
static VkPipelineLayout      s_ov_pl;
static VkDescriptorPool      s_ov_pool;
static VkDescriptorSet       s_ov_ds;
static int                   s_ov_failed;
/* Cached straight-alpha BGRA image + host-visible staging (menu pauses the
 * guest; one upload per composition frame at that cadence is negligible). */
static VkImage       s_ov_img  = VK_NULL_HANDLE;
static VkDeviceMemory s_ov_imem = VK_NULL_HANDLE;
static VkImageView   s_ov_iview = VK_NULL_HANDLE;
static VkImageLayout s_ov_layout = VK_IMAGE_LAYOUT_UNDEFINED;
static int           s_ov_w, s_ov_h;
static VkBuffer      s_ov_buf  = VK_NULL_HANDLE;
static VkDeviceMemory s_ov_bmem = VK_NULL_HANDLE;
static void         *s_ov_bmap = NULL;
static VkDeviceSize  s_ov_bcap;

static void overlay_cache_free(void) {
    if (s_ov_iview) { p_vkDestroyImageView(s_dev, s_ov_iview, NULL); s_ov_iview = VK_NULL_HANDLE; }
    if (s_ov_img)   { p_vkDestroyImage(s_dev, s_ov_img, NULL); s_ov_img = VK_NULL_HANDLE; }
    if (s_ov_imem)  { p_vkFreeMemory(s_dev, s_ov_imem, NULL); s_ov_imem = VK_NULL_HANDLE; }
    if (s_ov_buf)   { p_vkDestroyBuffer(s_dev, s_ov_buf, NULL); s_ov_buf = VK_NULL_HANDLE; }
    if (s_ov_bmem)  { p_vkFreeMemory(s_dev, s_ov_bmem, NULL); s_ov_bmem = VK_NULL_HANDLE; }
    s_ov_bmap = NULL; s_ov_bcap = 0; s_ov_w = s_ov_h = 0;
    s_ov_layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

static void ov_release_swapchain(void) {
    for (int i = 0; i < 8; i++) {
        if (s_ov_fbs[i])   { p_vkDestroyFramebuffer(s_dev, s_ov_fbs[i], NULL); s_ov_fbs[i] = VK_NULL_HANDLE; }
        if (s_ov_views[i]) { p_vkDestroyImageView(s_dev, s_ov_views[i], NULL); s_ov_views[i] = VK_NULL_HANDLE; }
    }
    if (s_ov_pipe) { p_vkDestroyPipeline(s_dev, s_ov_pipe, NULL); s_ov_pipe = VK_NULL_HANDLE; }
    if (s_ov_rp)   { p_vkDestroyRenderPass(s_dev, s_ov_rp, NULL); s_ov_rp = VK_NULL_HANDLE; }
}

static void ov_destroy_all(void) {
    ov_release_swapchain();
    if (s_ov_pool) { p_vkDestroyDescriptorPool(s_dev, s_ov_pool, NULL); s_ov_pool = VK_NULL_HANDLE; }
    if (s_ov_pl)   { p_vkDestroyPipelineLayout(s_dev, s_ov_pl, NULL); s_ov_pl = VK_NULL_HANDLE; }
    if (s_ov_dsl)  { p_vkDestroyDescriptorSetLayout(s_dev, s_ov_dsl, NULL); s_ov_dsl = VK_NULL_HANDLE; }
    if (s_ov_fs)   { p_vkDestroyShaderModule(s_dev, s_ov_fs, NULL); s_ov_fs = VK_NULL_HANDLE; }
    s_ov_failed = 0;
}

static int ov_init_device(void) {
    if (s_ov_pl) return 1;
    s_ov_fs = make_module(spv_overlay_frag, spv_overlay_frag_size);
    if (!s_ov_fs) return 0;
    VkDescriptorSetLayoutBinding b = {0};
    b.binding = 0; b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 1; b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 1; dci.pBindings = &b;
    if (p_vkCreateDescriptorSetLayout(s_dev, &dci, NULL, &s_ov_dsl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo pci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pci.maxSets = 1; pci.poolSizeCount = 1; pci.pPoolSizes = &ps;
    if (p_vkCreateDescriptorPool(s_dev, &pci, NULL, &s_ov_pool) != VK_SUCCESS) return 0;
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = s_ov_pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &s_ov_dsl;
    if (p_vkAllocateDescriptorSets(s_dev, &ai, &s_ov_ds) != VK_SUCCESS) return 0;
    VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    li.setLayoutCount = 1; li.pSetLayouts = &s_ov_dsl;
    return p_vkCreatePipelineLayout(s_dev, &li, NULL, &s_ov_pl) == VK_SUCCESS;
}

static int ov_init_swapchain(void) {
    if (s_ov_pipe) return 1;
    if (!s_pp_vs) return 0;
    VkAttachmentDescription att = {0};
    att.format = s_sc_format; att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;            /* keep the game frame */
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1; sub.pColorAttachments = &cref;
    VkSubpassDependency dep[2] = {0};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpi.attachmentCount = 1; rpi.pAttachments = &att;
    rpi.subpassCount = 1; rpi.pSubpasses = &sub;
    rpi.dependencyCount = 2; rpi.pDependencies = dep;
    if (p_vkCreateRenderPass(s_dev, &rpi, NULL, &s_ov_rp) != VK_SUCCESS) return 0;

    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   st[0].module = s_pp_vs;  st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = s_ov_fs;  st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba = {0};
    ba.blendEnable = VK_TRUE;                            /* straight-alpha blend */
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.colorBlendOp = VK_BLEND_OP_ADD;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.alphaBlendOp = VK_BLEND_OP_ADD;
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = st;
    ci.pVertexInputState = &vin; ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp; ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms; ci.pColorBlendState = &cb; ci.pDynamicState = &dy;
    ci.layout = s_ov_pl; ci.renderPass = s_ov_rp;
    return p_vkCreateGraphicsPipelines(s_dev, VK_NULL_HANDLE, 1, &ci, NULL, &s_ov_pipe) == VK_SUCCESS;
}

static VkFramebuffer ov_framebuffer(uint32_t idx) {
    if (idx >= 8 || idx >= s_sc_count) return VK_NULL_HANDLE;
    if (s_ov_fbs[idx]) return s_ov_fbs[idx];
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = s_sc_images[idx]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = s_sc_format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
    if (p_vkCreateImageView(s_dev, &vi, NULL, &s_ov_views[idx]) != VK_SUCCESS) {
        s_ov_views[idx] = VK_NULL_HANDLE; return VK_NULL_HANDLE;
    }
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fi.renderPass = s_ov_rp; fi.attachmentCount = 1; fi.pAttachments = &s_ov_views[idx];
    fi.width = s_sc_extent.width; fi.height = s_sc_extent.height; fi.layers = 1;
    if (p_vkCreateFramebuffer(s_dev, &fi, NULL, &s_ov_fbs[idx]) != VK_SUCCESS)
        s_ov_fbs[idx] = VK_NULL_HANDLE;
    return s_ov_fbs[idx];
}

/* Upload px (0xAARRGGBB, straight alpha) and blend it over the whole acquired
 * swapchain image. Called from vk_osd_blit while the image is TRANSFER_DST. */
static int vk_overlay_draw(VkCommandBuffer cb, uint32_t idx,
                           const uint32_t *px, int w, int h) {
    if (s_ov_failed || !px || w <= 0 || h <= 0) return 0;
    if (!pp_init_device_objects() || !pp_init_swapchain_objects()) { s_pp_failed = 1; return 0; }
    if (!ov_init_device() || !ov_init_swapchain()) { s_ov_failed = 1; return 0; }
    VkFramebuffer fb = ov_framebuffer(idx);
    if (!fb) return 0;
    const VkDeviceSize bytes = (VkDeviceSize)w * (VkDeviceSize)h * 4u;
    p_vkQueueWaitIdle(s_queue);      /* previous sampling/copy drained before rewrite */
    if (!s_ov_img || s_ov_w != w || s_ov_h != h || s_ov_bcap < bytes) {
        overlay_cache_free();
        if (!make_image(VK_FORMAT_B8G8R8A8_UNORM, w, h,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, &s_ov_img, &s_ov_imem, &s_ov_iview)) {
            overlay_cache_free(); return 0;
        }
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = bytes; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (p_vkCreateBuffer(s_dev, &bci, NULL, &s_ov_buf) != VK_SUCCESS) {
            overlay_cache_free(); return 0;
        }
        VkMemoryRequirements req; p_vkGetBufferMemoryRequirements(s_dev, s_ov_buf, &req);
        VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mi.allocationSize = req.size;
        mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mi.memoryTypeIndex == UINT32_MAX ||
            p_vkAllocateMemory(s_dev, &mi, NULL, &s_ov_bmem) != VK_SUCCESS) {
            overlay_cache_free(); return 0;
        }
        p_vkBindBufferMemory(s_dev, s_ov_buf, s_ov_bmem, 0);
        if (p_vkMapMemory(s_dev, s_ov_bmem, 0, bytes, 0, &s_ov_bmap) != VK_SUCCESS) {
            overlay_cache_free(); return 0;
        }
        s_ov_bcap = bytes; s_ov_w = w; s_ov_h = h;
        s_ov_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    memcpy(s_ov_bmap, px, (size_t)bytes);
    const VkImageLayout old = s_ov_layout;
    img_barrier(cb, s_ov_img, old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                old == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                old == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                                 : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy bc = {0};
    bc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bc.imageSubresource.layerCount = 1;
    bc.imageExtent.width = (uint32_t)w; bc.imageExtent.height = (uint32_t)h;
    bc.imageExtent.depth = 1;
    p_vkCmdCopyBufferToImage(cb, s_ov_buf, s_ov_img,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bc);
    img_barrier(cb, s_ov_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    s_ov_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    /* Queue idle above: previous submissions are complete, so rewriting the
     * single descriptor set cannot race an in-flight frame. */
    VkDescriptorImageInfo ii = { s_pp_near, s_ov_iview, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    wr.dstSet = s_ov_ds; wr.dstBinding = 0; wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
    p_vkUpdateDescriptorSets(s_dev, 1, &wr, 0, NULL);

    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = s_ov_rp; bi.framebuffer = fb;
    bi.renderArea.extent = s_sc_extent;
    p_vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport view = { 0.0f, 0.0f, (float)s_sc_extent.width, (float)s_sc_extent.height, 0.0f, 1.0f };
    VkRect2D sci = { { 0, 0 }, s_sc_extent };
    p_vkCmdSetViewport(cb, 0, 1, &view);
    p_vkCmdSetScissor(cb, 0, 1, &sci);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_ov_pipe);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_ov_pl, 0, 1, &s_ov_ds, 0, NULL);
    p_vkCmdDraw(cb, 3, 1, 0, 0);
    p_vkCmdEndRenderPass(cb);
    return 1;
}

#if defined(PS5_HAVE_RADV)
/* Marker-driven readback of the ACTUAL composed swapchain presentation image.
 * Called after pp_draw/blit have produced the final presentation image in the
 * acquired swapchain image (layout TRANSFER_DST_OPTIMAL), records a
 * TRANSFER_SRC copy to a host-visible staging buffer, restores the layout for
 * finish_present(), and waits the frame fence before writing the PPM. */
static VkBuffer s_cap_buf = VK_NULL_HANDLE;
static VkDeviceMemory s_cap_mem = VK_NULL_HANDLE;
static void *s_cap_map = NULL;
static int s_cap_w, s_cap_h, s_cap_active;

static int vk_ps5_capture_begin(void) {
    static unsigned tick;
    if ((++tick % 60u) != 0u) return 0;
    char marker_path[1024];
    if (!herc_data_path("present_shot", marker_path, sizeof marker_path)) return 0;
    FILE *marker = fopen(marker_path, "rb");
    if (!marker) {
        snprintf(marker_path, sizeof marker_path, "/app0/present_shot");
        marker = fopen(marker_path, "rb");
    }
    if (!marker) return 0;
    fclose(marker);
    vk_stats_log("pre_capture");
    remove(marker_path);   /* one-shot marker consumed */
    if (!s_sc_capture_supported) {
        herc_tel_event("capture", "kind=vk_present ok=0 err=swapchain_no_transfer_src");
        fprintf(stdout, "psxrecomp: vulkan one-shot capture unsupported: "
                "swapchain was not created with TRANSFER_SRC; no final artifact written\n");
        fflush(stdout);
        return 0;
    }
    if (s_sc_format != VK_FORMAT_B8G8R8A8_UNORM && s_sc_format != VK_FORMAT_B8G8R8A8_SRGB &&
        s_sc_format != VK_FORMAT_R8G8B8A8_UNORM && s_sc_format != VK_FORMAT_R8G8B8A8_SRGB) {
        fprintf(stdout, "psxrecomp: vulkan one-shot capture unsupported: swapchain format %u "
                "cannot be decoded to PPM; no final artifact written\n", (unsigned)s_sc_format);
        fflush(stdout);
        return 0;
    }
    int w = (int)s_sc_extent.width, h = (int)s_sc_extent.height;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        fprintf(stdout, "psxrecomp: vulkan one-shot capture skipped: invalid swapchain size %dx%d\n", w, h);
        fflush(stdout);
        return 0;
    }
    if (s_cap_active) {
        p_vkQueueWaitIdle(s_queue);
        free_staging(s_cap_buf, s_cap_mem);
        s_cap_buf = VK_NULL_HANDLE; s_cap_mem = VK_NULL_HANDLE; s_cap_map = NULL; s_cap_active = 0;
    }
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL;
    if (!make_staging((VkDeviceSize)w * (VkDeviceSize)h * 4u, &buf, &mem, &map)) {
        fprintf(stdout, "psxrecomp: vulkan one-shot capture failed: staging allocation\n");
        fflush(stdout);
        return 0;
    }
    s_cap_buf = buf; s_cap_mem = mem; s_cap_map = map;
    s_cap_w = w; s_cap_h = h; s_cap_active = 1;
    return 1;
}

static void vk_ps5_capture_record(VkCommandBuffer cb, VkImage sc) {
    if (!s_cap_active) return;
    /* pp_draw/blit left the swapchain image in TRANSFER_DST_OPTIMAL. Order the
     * composed attachment writes/transfer writes before the copy, then restore
     * TRANSFER_DST_OPTIMAL for finish_present()'s OSD/PRESENT barrier. */
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy rc = {0};
    rc.bufferOffset = 0; rc.bufferRowLength = 0; rc.bufferImageHeight = 0;
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    rc.imageSubresource.mipLevel = 0; rc.imageSubresource.baseArrayLayer = 0;
    rc.imageSubresource.layerCount = 1;
    rc.imageOffset.x = 0; rc.imageOffset.y = 0; rc.imageOffset.z = 0;
    rc.imageExtent.width = (uint32_t)s_cap_w;
    rc.imageExtent.height = (uint32_t)s_cap_h;
    rc.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             s_cap_buf, 1, &rc);
    VkBufferMemoryBarrier hb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = s_cap_buf; hb.offset = 0; hb.size = VK_WHOLE_SIZE;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

static void vk_ps5_capture_finish(uint32_t fr) {
    if (!s_cap_active) return;
    VkResult r = p_vkWaitForFences(s_dev, 1, &s_fence[fr], VK_TRUE, 2000000000ULL);
    if (r != VK_SUCCESS) {
        fprintf(stdout, "psxrecomp: vulkan one-shot capture fence wait %d; draining queue\n", (int)r);
        p_vkQueueWaitIdle(s_queue);
    }
    const uint8_t *px = (const uint8_t *)s_cap_map;
    int w = s_cap_w, h = s_cap_h, count = 0;
    const int bgra = (s_sc_format == VK_FORMAT_B8G8R8A8_UNORM ||
                      s_sc_format == VK_FORMAT_B8G8R8A8_SRGB);
    char out_path[1024];
    if (!herc_data_path("vk_present.ppm", out_path, sizeof out_path))
        snprintf(out_path, sizeof out_path, "/app0/vk_present.ppm");
    FILE *out = fopen(out_path, "wb");
    int ok = 0;
    if (out) {
        ok = fprintf(out, "P6\n%d %d\n255\n", w, h) > 0;
        for (int i = 0; i < w * h; ++i) {
            const uint8_t *q = px + (size_t)i * 4u;
            uint8_t rgb[3] = { bgra ? q[2] : q[0], q[1], bgra ? q[0] : q[2] };
            if (fwrite(rgb, 1, 3, out) == 3) count++;
        }
        if (fclose(out) != 0) ok = 0;
    }
    if (!out || count != w * h) ok = 0;
    herc_tel_event("capture", "kind=vk_present ok=%d path=%s w=%d h=%d pixels=%d source=swapchain_after_pp_draw",
                   ok, out_path, w, h, count);
    fprintf(stdout, "psxrecomp: vulkan one-shot capture %dx%d pixels=%d file=%s "
            "source=swapchain_after_pp_draw\n", w, h, count, out_path);
    fflush(stdout);
    free_staging(s_cap_buf, s_cap_mem);
    s_cap_buf = VK_NULL_HANDLE; s_cap_mem = VK_NULL_HANDLE; s_cap_map = NULL; s_cap_active = 0;
}

/* Post-OSD verification capture for the in-game menu overlay. The normal
 * present_shot capture above is recorded BEFORE finish_present()'s OSD/menu
 * pass, so it cannot prove the overlay rendered. Creating /app0/overlay_shot
 * writes /app0/vk_overlay.ppm from the swapchain AFTER vk_osd_blit (menu
 * alpha-blend + OSD copies), one-shot, and logs source=swapchain_after_osd_blit. */
static VkBuffer s_ovcap_buf = VK_NULL_HANDLE;
static VkDeviceMemory s_ovcap_mem = VK_NULL_HANDLE;
static void *s_ovcap_map = NULL;
static int s_ovcap_w, s_ovcap_h, s_ovcap_active;

static int vk_ps5_overlay_capture_begin(void) {
    static unsigned tick;
    if ((++tick % 30u) != 0u) return 0;
    char marker_path[1024];
    if (!herc_data_path("overlay_shot", marker_path, sizeof marker_path)) return 0;
    FILE *marker = fopen(marker_path, "rb");
    if (!marker) {
        snprintf(marker_path, sizeof marker_path, "/app0/overlay_shot");
        marker = fopen(marker_path, "rb");
    }
    if (!marker) return 0;
    fclose(marker);
    remove(marker_path);
    if (!s_sc_capture_supported) {
        fprintf(stdout, "psxrecomp: vulkan overlay capture unsupported: swapchain lacks TRANSFER_SRC\n");
        fflush(stdout);
        return 0;
    }
    if (s_sc_format != VK_FORMAT_B8G8R8A8_UNORM && s_sc_format != VK_FORMAT_B8G8R8A8_SRGB &&
        s_sc_format != VK_FORMAT_R8G8B8A8_UNORM && s_sc_format != VK_FORMAT_R8G8B8A8_SRGB) {
        fprintf(stdout, "psxrecomp: vulkan overlay capture unsupported: swapchain format %u\n",
                (unsigned)s_sc_format);
        fflush(stdout);
        return 0;
    }
    int w = (int)s_sc_extent.width, h = (int)s_sc_extent.height;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return 0;
    if (s_ovcap_active) {
        p_vkQueueWaitIdle(s_queue);
        free_staging(s_ovcap_buf, s_ovcap_mem);
        s_ovcap_buf = VK_NULL_HANDLE; s_ovcap_mem = VK_NULL_HANDLE; s_ovcap_map = NULL; s_ovcap_active = 0;
    }
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL;
    if (!make_staging((VkDeviceSize)w * (VkDeviceSize)h * 4u, &buf, &mem, &map)) {
        fprintf(stdout, "psxrecomp: vulkan overlay capture failed: staging allocation\n");
        fflush(stdout);
        return 0;
    }
    s_ovcap_buf = buf; s_ovcap_mem = mem; s_ovcap_map = map;
    s_ovcap_w = w; s_ovcap_h = h; s_ovcap_active = 1;
    return 1;
}

static void vk_ps5_overlay_capture_record(VkCommandBuffer cb, VkImage sc) {
    if (!s_ovcap_active) return;
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy rc = {0};
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    rc.imageSubresource.layerCount = 1;
    rc.imageExtent.width = (uint32_t)s_ovcap_w;
    rc.imageExtent.height = (uint32_t)s_ovcap_h;
    rc.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             s_ovcap_buf, 1, &rc);
    VkBufferMemoryBarrier hb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = s_ovcap_buf; hb.offset = 0; hb.size = VK_WHOLE_SIZE;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

static void vk_ps5_overlay_capture_finish(uint32_t fr) {
    if (!s_ovcap_active) return;
    VkResult r = p_vkWaitForFences(s_dev, 1, &s_fence[fr], VK_TRUE, 2000000000ULL);
    if (r != VK_SUCCESS) {
        fprintf(stdout, "psxrecomp: vulkan overlay capture fence wait %d; draining queue\n", (int)r);
        p_vkQueueWaitIdle(s_queue);
    }
    const uint8_t *px = (const uint8_t *)s_ovcap_map;
    int w = s_ovcap_w, h = s_ovcap_h, count = 0;
    const int bgra = (s_sc_format == VK_FORMAT_B8G8R8A8_UNORM ||
                      s_sc_format == VK_FORMAT_B8G8R8A8_SRGB);
    char out_path[1024];
    if (!herc_data_path("vk_overlay.ppm", out_path, sizeof out_path))
        snprintf(out_path, sizeof out_path, "/app0/vk_overlay.ppm");
    FILE *out = fopen(out_path, "wb");
    int ok = 0;
    if (out) {
        ok = fprintf(out, "P6\n%d %d\n255\n", w, h) > 0;
        for (int i = 0; i < w * h; ++i) {
            const uint8_t *q = px + (size_t)i * 4u;
            uint8_t rgb[3] = { bgra ? q[2] : q[0], q[1], bgra ? q[0] : q[2] };
            if (fwrite(rgb, 1, 3, out) == 3) count++;
        }
        if (fclose(out) != 0) ok = 0;
    }
    if (!out || count != w * h) ok = 0;
    herc_tel_event("capture", "kind=vk_overlay ok=%d path=%s w=%d h=%d pixels=%d source=swapchain_after_osd_blit menu=%d",
                   ok, out_path, w, h, count, psx_game_menu_visible() ? 1 : 0);
    fprintf(stdout, "psxrecomp: vulkan overlay capture %dx%d pixels=%d file=%s "
            "source=swapchain_after_osd_blit menu=%d\n", w, h, count, out_path,
            psx_game_menu_visible() ? 1 : 0);
    fflush(stdout);
    free_staging(s_ovcap_buf, s_ovcap_mem);
    s_ovcap_buf = VK_NULL_HANDLE; s_ovcap_mem = VK_NULL_HANDLE; s_ovcap_map = NULL; s_ovcap_active = 0;
}

/* One-shot final composed frame (after vk_osd_blit: game + OSD/menu), written
 * under writable PSX_DATA_DIR. Triggered once by the title after gameplay
 * level start or by a $PSX_DATA_DIR/herc_final_frame_shot marker. */
static int s_final_cap_req;
static char s_final_cap_path[1024];
static VkBuffer s_final_cap_buf = VK_NULL_HANDLE;
static VkDeviceMemory s_final_cap_mem = VK_NULL_HANDLE;
static void *s_final_cap_map = NULL;
static int s_final_cap_w, s_final_cap_h, s_final_cap_active;

void vk_renderer_request_final_frame_capture(const char *path) {
    if (!path || !path[0]) {
        if (!herc_data_path("herc_final_frame.ppm", s_final_cap_path, sizeof s_final_cap_path)) {
            herc_tel_event("capture_final", "ok=0 err=path_overflow");
            return;
        }
    } else if (path[0] == '/') {
        if (snprintf(s_final_cap_path, sizeof s_final_cap_path, "%s", path) >= (int)sizeof s_final_cap_path) {
            herc_tel_event("capture_final", "ok=0 err=path_overflow");
            return;
        }
    } else if (!herc_data_path(path, s_final_cap_path, sizeof s_final_cap_path)) {
        herc_tel_event("capture_final", "ok=0 err=path_overflow");
        return;
    }
    s_final_cap_req = 1;
}

static int vk_ps5_final_capture_begin(void) {
    if (!s_final_cap_req) {
        static unsigned tick;
        if ((++tick % 30u) != 0u) return 0;
        char marker_path[1024];
        if (!herc_data_path("herc_final_frame_shot", marker_path, sizeof marker_path)) return 0;
        FILE *marker = fopen(marker_path, "rb");
        if (!marker) return 0;
        fclose(marker);
        remove(marker_path);
        vk_renderer_request_final_frame_capture(NULL);
    }
    if (!s_final_cap_req) return 0;
    s_final_cap_req = 0;
    if (!s_sc_capture_supported) {
        herc_tel_event("capture_final", "ok=0 err=swapchain_no_transfer_src path=%s", s_final_cap_path);
        return 0;
    }
    if (s_sc_format != VK_FORMAT_B8G8R8A8_UNORM && s_sc_format != VK_FORMAT_B8G8R8A8_SRGB &&
        s_sc_format != VK_FORMAT_R8G8B8A8_UNORM && s_sc_format != VK_FORMAT_R8G8B8A8_SRGB) {
        herc_tel_event("capture_final", "ok=0 err=swapchain_format fmt=%u", (unsigned)s_sc_format);
        return 0;
    }
    int w = (int)s_sc_extent.width, h = (int)s_sc_extent.height;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        herc_tel_event("capture_final", "ok=0 err=bad_size w=%d h=%d", w, h);
        return 0;
    }
    if (s_final_cap_active) {
        p_vkQueueWaitIdle(s_queue);
        free_staging(s_final_cap_buf, s_final_cap_mem);
        s_final_cap_buf = VK_NULL_HANDLE; s_final_cap_mem = VK_NULL_HANDLE;
        s_final_cap_map = NULL; s_final_cap_active = 0;
    }
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL;
    if (!make_staging((VkDeviceSize)w * (VkDeviceSize)h * 4u, &buf, &mem, &map)) {
        herc_tel_event("capture_final", "ok=0 err=staging_alloc");
        return 0;
    }
    s_final_cap_buf = buf; s_final_cap_mem = mem; s_final_cap_map = map;
    s_final_cap_w = w; s_final_cap_h = h; s_final_cap_active = 1;
    return 1;
}

static void vk_ps5_final_capture_record(VkCommandBuffer cb, VkImage sc) {
    if (!s_final_cap_active) return;
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy rc = {0};
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    rc.imageSubresource.layerCount = 1;
    rc.imageExtent.width = (uint32_t)s_final_cap_w;
    rc.imageExtent.height = (uint32_t)s_final_cap_h;
    rc.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             s_final_cap_buf, 1, &rc);
    VkBufferMemoryBarrier hb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = s_final_cap_buf; hb.offset = 0; hb.size = VK_WHOLE_SIZE;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

static void vk_ps5_final_capture_finish(uint32_t fr) {
    if (!s_final_cap_active) return;
    VkResult r = p_vkWaitForFences(s_dev, 1, &s_fence[fr], VK_TRUE, 2000000000ULL);
    if (r != VK_SUCCESS) {
        p_vkQueueWaitIdle(s_queue);
        herc_tel_event("capture_final", "ok=0 err=fence_wait r=%d path=%s", (int)r, s_final_cap_path);
        free_staging(s_final_cap_buf, s_final_cap_mem);
        s_final_cap_buf = VK_NULL_HANDLE; s_final_cap_mem = VK_NULL_HANDLE;
        s_final_cap_map = NULL; s_final_cap_active = 0;
        return;
    }
    const uint8_t *px = (const uint8_t *)s_final_cap_map;
    const int w = s_final_cap_w, h = s_final_cap_h, menu = psx_game_menu_visible() ? 1 : 0;
    const int bgra = (s_sc_format == VK_FORMAT_B8G8R8A8_UNORM ||
                      s_sc_format == VK_FORMAT_B8G8R8A8_SRGB);
    int pixels = 0, ok = 0;
    uint64_t bytes = 0;
    FILE *out = fopen(s_final_cap_path, "wb");
    if (out) {
        ok = fprintf(out, "P6\n%d %d\n255\n", w, h) > 0;
        for (int i = 0; i < w * h; ++i) {
            const uint8_t *q = px + (size_t)i * 4u;
            uint8_t rgb[3] = { bgra ? q[2] : q[0], q[1], bgra ? q[0] : q[2] };
            if (fwrite(rgb, 1, 3, out) == 3) pixels++;
            else ok = 0;
        }
        const long sz = ftell(out);
        if (sz > 0) bytes = (uint64_t)sz;
        if (fclose(out) != 0) ok = 0;
    }
    if (!out || !ok || pixels != w * h || bytes == 0) ok = 0;
    herc_tel_event("capture_final",
                   "ok=%d path=%s w=%d h=%d pixels=%d bytes=%llu source=swapchain_after_osd_blit menu=%d",
                   ok, s_final_cap_path, w, h, pixels,
                   (unsigned long long)bytes, menu);
    free_staging(s_final_cap_buf, s_final_cap_mem);
    s_final_cap_buf = VK_NULL_HANDLE; s_final_cap_mem = VK_NULL_HANDLE;
    s_final_cap_map = NULL; s_final_cap_active = 0;
}
#else
void vk_renderer_request_final_frame_capture(const char *path) { (void)path; }
#endif

int vk_renderer_present_vram(int disp_x, int disp_y, int w, int h,
                             int linear, int force_4_3) {
    if (!s_ctx_ok) return 0;
    flush_cpu_upload();   /* displayed VRAM may include pending CPU writes */
    flush_tex_batch(); flush_geometry(); gpu_sync();   /* drain all draws; VRAM in TRANSFER_SRC */
    VkImage sc; VkCommandBuffer cb; uint32_t idx, fr;
    if (!acquire_present(&sc, &cb, &idx, &fr)) return 1; /* frame skipped/recreated */
#if defined(PS5_HAVE_RADV)
    int cap = vk_ps5_capture_begin();
#else
    int cap = 0;
#endif

    int S = s_scale;
    VkOffset3D dst[2];
    letterbox((int)s_sc_extent.width, (int)s_sc_extent.height,
              force_4_3 ? 4 : s_aspect_num, force_4_3 ? 3 : s_aspect_den, dst);

    /* Opaque shader present first (see pp_draw); blit only as the fallback. */
    vram_to(cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    int drawn = pp_draw(cb, idx, fr, s_vram_view, linear, dst,
                        disp_x / (float)VRAM_W, disp_y / (float)VRAM_H,
                        (disp_x + w) / (float)VRAM_W, (disp_y + h) / (float)VRAM_H);
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);   /* re-park */
    if (drawn) {
#if defined(PS5_HAVE_RADV)
        if (cap) vk_ps5_capture_record(cb, sc);
#endif
        finish_present(cb, sc, idx, fr);
#if defined(PS5_HAVE_RADV)
        if (cap) vk_ps5_capture_finish(fr);
#endif
        perf_snapshot_present();
        return 1;
    }

    img_barrier(cb, sc, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    /* clear the swapchain (letterbox bars) to black */
    VkClearColorValue black = {{0,0,0,1}};
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    p_vkCmdClearColorImage(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rng);

    VkImageBlit blit = {0};
    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.layerCount = 1;
    blit.srcOffsets[0].x = disp_x * S;        blit.srcOffsets[0].y = disp_y * S;
    blit.srcOffsets[1].x = (disp_x + w) * S;  blit.srcOffsets[1].y = (disp_y + h) * S;
    blit.srcOffsets[1].z = 1;
    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.dstSubresource.layerCount = 1;
    blit.dstOffsets[0] = dst[0]; blit.dstOffsets[1] = dst[1];

    /* VRAM image is parked in TRANSFER_SRC_OPTIMAL. */
    p_vkCmdBlitImage(cb, s_vram_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &blit, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);

#if defined(PS5_HAVE_RADV)
    if (cap) vk_ps5_capture_record(cb, sc);
#endif
    finish_present(cb, sc, idx, fr);
#if defined(PS5_HAVE_RADV)
    if (cap) vk_ps5_capture_finish(fr);
#endif
    perf_snapshot_present();
    return 1;
}

void vk_renderer_present_blank(void) {
    if (!s_ctx_ok) return;
    flush_tex_batch(); flush_geometry(); gpu_sync();
    VkImage sc; VkCommandBuffer cb; uint32_t idx, fr;
    if (!acquire_present(&sc, &cb, &idx, &fr)) return;
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue black = {{0,0,0,1}};
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    p_vkCmdClearColorImage(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rng);
    finish_present(cb, sc, idx, fr);
    perf_snapshot_present();
}

/* Present an ARGB8888 image (24-bit FMV / display-disabled clear) letterboxed.
 * The pixels are 0xAARRGGBB; little-endian byte order [B,G,R,A] matches a
 * B8G8R8A8_UNORM staging image, blitted straight to the swapchain. */
/* CPU-present resource cache (FMV path): the depth24 compose presents a new
 * frame 15-24x/s for minutes; creating + destroying a VkImage and a staging
 * buffer per frame is the same driver-allocation churn class the batched
 * upload fix killed. Cache both keyed by (w,h) — zero allocations at steady
 * state; the staging stays persistently mapped. Freed on resize + shutdown.
 * The per-frame vkQueueWaitIdle below also makes reuse race-free (the copy
 * from the staging has fully completed before the next frame rewrites it). */
static VkImage        s_cpres_img  = VK_NULL_HANDLE;
static VkDeviceMemory s_cpres_imem = VK_NULL_HANDLE;
static VkImageLayout  s_cpres_layout = VK_IMAGE_LAYOUT_UNDEFINED;
static VkBuffer       s_cpres_buf  = VK_NULL_HANDLE;
static VkDeviceMemory s_cpres_mem  = VK_NULL_HANDLE;
static void          *s_cpres_map  = NULL;
static int            s_cpres_w = 0, s_cpres_h = 0;

static void cpres_cache_free(void) {
    if (s_cpres_img)  { p_vkDestroyImage(s_dev, s_cpres_img, NULL);  s_cpres_img = VK_NULL_HANDLE; }
    if (s_cpres_imem) { p_vkFreeMemory(s_dev, s_cpres_imem, NULL);   s_cpres_imem = VK_NULL_HANDLE; }
    if (s_cpres_buf)  {
        staging_destroy(s_cpres_buf, s_cpres_mem);
        s_cpres_buf = VK_NULL_HANDLE;
        s_cpres_mem = VK_NULL_HANDLE;
    }
    s_cpres_map = NULL; s_cpres_w = s_cpres_h = 0;
    s_cpres_layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

void vk_renderer_present_cpu(const uint32_t *pixels, int src_w, int src_h,
                             int linear, int force_4_3) {
    (void)force_4_3;
    if (!s_ctx_ok || !pixels || src_w <= 0 || src_h <= 0) { vk_renderer_present_blank(); return; }
    flush_tex_batch(); flush_geometry(); gpu_sync();

    if (s_cpres_w != src_w || s_cpres_h != src_h) {
        p_vkQueueWaitIdle(s_queue);      /* old resources may be in flight */
        cpres_cache_free();
        if (!make_staging((VkDeviceSize)src_w * src_h * 4,
                          &s_cpres_buf, &s_cpres_mem, &s_cpres_map)) {
            vk_renderer_present_blank(); return;
        }
        if (!make_image(VK_FORMAT_B8G8R8A8_UNORM, src_w, src_h,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, &s_cpres_img, &s_cpres_imem, NULL)) {
            cpres_cache_free(); vk_renderer_present_blank(); return;
        }
        s_cpres_w = src_w; s_cpres_h = src_h;
        s_cpres_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    memcpy(s_cpres_map, pixels, (size_t)src_w * src_h * 4);
    VkBuffer buf = s_cpres_buf;
    VkImage img = s_cpres_img;

    VkImage sc; VkCommandBuffer cb; uint32_t idx, fr;
    if (!acquire_present(&sc, &cb, &idx, &fr)) return;
    img_to(cb, img, &s_cpres_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy bc = {0};
    bc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; bc.imageSubresource.layerCount = 1;
    bc.imageExtent.width = src_w; bc.imageExtent.height = src_h; bc.imageExtent.depth = 1;
    p_vkCmdCopyBufferToImage(cb, buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bc);
    img_to(cb, img, &s_cpres_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    img_barrier(cb, sc, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue black = {{0,0,0,1}};
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    p_vkCmdClearColorImage(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rng);

    VkOffset3D dst[2];
    letterbox((int)s_sc_extent.width, (int)s_sc_extent.height, force_4_3 ? 4 : s_aspect_num, force_4_3 ? 3 : s_aspect_den, dst);
    /* Short GP1(07h) bands: letterbox inside the 4:3 rect (see GL present). */
    if (src_h > 0 && src_h < 240) {
        int box_h = dst[1].y - dst[0].y;
        int content_h = (box_h * src_h) / 240;
        if (content_h < 1) content_h = 1;
        int y0 = dst[0].y + (box_h - content_h) / 2;
        dst[0].y = y0;
        dst[1].y = y0 + content_h;
    }
    VkImageBlit blit = {0};
    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; blit.srcSubresource.layerCount = 1;
    blit.srcOffsets[1].x = src_w; blit.srcOffsets[1].y = src_h; blit.srcOffsets[1].z = 1;
    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; blit.dstSubresource.layerCount = 1;
    blit.dstOffsets[0] = dst[0]; blit.dstOffsets[1] = dst[1];
    p_vkCmdBlitImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &blit, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    finish_present(cb, sc, idx, fr);

    /* Cached resources are rewritten next frame: wait for this frame's copy +
     * blit to complete first (FMV cadence is 15-24 fps; one idle-wait per
     * movie frame is cheap, and it is what makes the persistent staging safe). */
    p_vkQueueWaitIdle(s_queue);
    perf_snapshot_present();
}

/* GPU-direct native-wide present: blit the displayed buffer's wide surface
 * band straight to the swapchain (no readback), mirroring
 * gl_renderer_present_wide_fbo. Letterbox aspect generalises past 16:9:
 * the 4:3 native frame widened by EXTRA presents at (4*wide_w : 3*native_w).
 * Returns 0 when no wide surface exists for disp_x (caller falls back). */
int vk_renderer_present_wide(int disp_x, int disp_y, int disp_h, int linear) {
    if (!s_ctx_ok || !s_ready || s_wide_w <= 0) return 0;
    int i = -1;
    for (int k = 0; k < VK_WIDE_MAX_SURF; k++)
        if (s_wide_img[k] && s_wide_base[k] == disp_x) { i = k; break; }
    if (i < 0) return 0;
    flush_cpu_upload();
    flush_tex_batch(); flush_geometry(); gpu_sync();
    VkImage sc; VkCommandBuffer cb; uint32_t idx, fr;
    if (!acquire_present(&sc, &cb, &idx, &fr)) return 1;  /* frame skipped/recreated */
#if defined(PS5_HAVE_RADV)
    int cap = vk_ps5_capture_begin();
#else
    int cap = 0;
#endif

    int S = s_scale;
    int native_w = s_wide_w - 2 * s_wide_offset;
    if (native_w <= 0) native_w = s_wide_w;
    VkOffset3D dst[2];
    letterbox((int)s_sc_extent.width, (int)s_sc_extent.height,
              4 * s_wide_w, 3 * native_w, dst);

    /* Opaque shader present first (see pp_draw); blit only as the fallback. */
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    int drawn = pp_draw(cb, idx, fr, s_wide_view[i], linear, dst,
                        0.0f, disp_y / (float)VRAM_H,
                        1.0f, (disp_y + disp_h) / (float)VRAM_H);
    if (drawn) {
        img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
#if defined(PS5_HAVE_RADV)
        if (cap) vk_ps5_capture_record(cb, sc);
#endif
        finish_present(cb, sc, idx, fr);
#if defined(PS5_HAVE_RADV)
        if (cap) vk_ps5_capture_finish(fr);
#endif
        perf_snapshot_present();
        return 1;
    }

    img_barrier(cb, sc, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue black = {{0, 0, 0, 1}};
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    p_vkCmdClearColorImage(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rng);

    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    int sy0 = disp_y * S, sy1 = (disp_y + disp_h) * S;
    if (sy0 < 0) sy0 = 0;
    if (sy1 > VRAM_H * S) sy1 = VRAM_H * S;
    VkImageBlit blit = {0};
    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.layerCount = 1;
    blit.srcOffsets[0].x = 0;              blit.srcOffsets[0].y = sy0;
    blit.srcOffsets[1].x = s_wide_w * S;   blit.srcOffsets[1].y = sy1;
    blit.srcOffsets[1].z = 1;
    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.dstSubresource.layerCount = 1;
    blit.dstOffsets[0] = dst[0]; blit.dstOffsets[1] = dst[1];
    p_vkCmdBlitImage(cb, s_wide_img[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &blit, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

#if defined(PS5_HAVE_RADV)
    if (cap) vk_ps5_capture_record(cb, sc);
#endif
    finish_present(cb, sc, idx, fr);
#if defined(PS5_HAVE_RADV)
    if (cap) vk_ps5_capture_finish(fr);
#endif
    perf_snapshot_present();
    return 1;
}

void vk_renderer_sync_cpu(void) {
    if (!s_ctx_ok) return;
    ensure_cpu();   /* drain batches, pack hr->raw, copy raw->CPU mirror */
}

/* Dump the last `count` per-frame perf records as a JSON array (oldest..newest).
 * Always-on; the debug-server "vk_perf" command reads this to find which op
 * explodes during a transition stall (e.g. allocs jumping 10 -> thousands). */
int vk_perf_json(char *out, int cap, int count) {
    uint32_t total = s_perf_head;
    uint32_t n = ((uint32_t)count < total) ? (uint32_t)count : total;
    if (n > VK_PERF_RING) n = VK_PERF_RING;
    int o = snprintf(out, cap, "[");
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = total - n + i;          /* frame index, oldest..newest */
        VkPerf *p = &s_perf_ring[k % VK_PERF_RING];
        o += snprintf(out + o, cap - o,
            "%s{\"f\":%u,\"qpc\":%llu,\"wait_us\":%u,\"acquire_us\":%u,\"present_us\":%u,"
            "\"alloc\":%u,\"alloc_kb\":%u,\"oneshot\":%u,\"submit\":%u,"
            "\"sync\":%u,\"pack\":%u,\"blit\":%u,\"upload\":%u,\"copy\":%u,"
            "\"geo\":%u,\"tex\":%u,\"wide\":%u,\"wclr\":%u}",
            i ? "," : "",
            p->present_idx, (unsigned long long)p->present_qpc,
            p->wait_us, p->acquire_us, p->present_us,
            p->allocs, p->alloc_kb, p->oneshots, p->submits,
            p->syncs, p->pack_flushes, p->blits, p->upload_blocks, p->copy_rects,
            p->geo_flushes, p->tex_flushes, p->wide_passes, p->wide_clears);
        if (o >= cap - 256) break;
    }
    o += snprintf(out + o, cap - o, "]");
    return o;
}

/* ---- render-pass + coherency helpers ----------------------------------- */
/* Half an HR pixel in native units, minus 1/64 to keep exact-edge samples off
 * texel centres (see geo.vert / the GL backend's u_shift). */
static float px_shift(void) { return 0.5f / (float)s_scale - 1.0f / 64.0f; }

static void set_vp_full(VkCommandBuffer cb) {
    VkViewport vp = { 0.f, 0.f, (float)(VRAM_W * s_scale), (float)(VRAM_H * s_scale), 0.f, 1.f };
    p_vkCmdSetViewport(cb, 0, 1, &vp);
}
static void set_scissor_px(VkCommandBuffer cb, int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
    if (x + w > VRAM_W) w = VRAM_W - x; if (y + h > VRAM_H) h = VRAM_H - y;
    if (w < 0) w = 0; if (h < 0) h = 0;
    VkRect2D sc = { { x * s_scale, y * s_scale }, { (uint32_t)(w * s_scale), (uint32_t)(h * s_scale) } };
    p_vkCmdSetScissor(cb, 0, 1, &sc);
}

/* A same-layout transition is elided by img_to(), while the render pass has
 * no external dependency. Explicitly order a preceding pass's attachment
 * writes before a following LOAD/blend pass on the same color image. */
static void color_self_barrier(VkCommandBuffer cb, VkImage img) {
    VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = img;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
}

static void begin_geo_pass(VkCommandBuffer cb) {
    /* Explicit stencil ordering across one-shot submits: this pass both TESTS
     * and WRITES the stencil (PSX mask bits) that a PRIOR submit's pass wrote.
     * Cross-submit ordering previously rode on the COLOR image barriers'
     * execution dependencies alone — no memory dependency covered the DS
     * attachment, which is spec-fragile (worked on this NVIDIA driver, could
     * produce mask-bit flicker elsewhere). A self-barrier on the stencil
     * aspect (late-tests write -> early-tests read|write) makes prior stencil
     * writes visible before this pass's tests, per submission order. */
    VkImageMemoryBarrier db = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    db.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    db.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    db.srcQueueFamilyIndex = db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    db.image = s_ds_img;
    db.subresourceRange.aspectMask = DS_ASPECT;
    db.subresourceRange.levelCount = 1;
    db.subresourceRange.layerCount = 1;
    db.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    db.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb,
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        0, 0, NULL, 0, NULL, 1, &db);
    color_self_barrier(cb, s_vram_img);
    VkRenderPassBeginInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rp.renderPass = s_rpass; rp.framebuffer = s_fbo;
    rp.renderArea.extent.width = VRAM_W * s_scale;
    rp.renderArea.extent.height = VRAM_H * s_scale;
    p_vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
}
/* Bind a graphics pipeline implementing GL's mask_stencil: check==0 -> SET
 * (always+replace, ref=write_val); check!=0 -> test stored==0 and write 1 via
 * INVERT (write_val!=0) or leave (write_val==0), ref=0. */
static void bind_masked(VkCommandBuffer cb, int prog, int topo, int blend, int check, int write_val) {
    int stencil = !check ? 0 : (write_val ? 2 : 1);
    VkPipeline p = get_pipeline(prog, topo, blend, stencil, 0);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    p_vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, check ? 0u : (uint32_t)write_val);
}
/* Like bind_masked but with ALL colour writes disabled (stencil-only pass). */
static void bind_masked_stencil_only(VkCommandBuffer cb, int prog, int topo, int check, int write_val) {
    int stencil = !check ? 0 : (write_val ? 2 : 1);
    VkPipeline p = get_pipeline(prog, topo, 0, stencil, 1);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    p_vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, check ? 0u : (uint32_t)write_val);
}

/* Host-visible staging buffer (TRANSFER_SRC). */
static int make_staging(VkDeviceSize bytes, VkBuffer *buf, VkDeviceMemory *mem, void **map) {
    int best = -1;
    for (int i = 0; i < STAGING_CACHE_MAX; ++i) {
        StagingCacheEntry *entry = &s_staging_cache[i];
        if (!entry->busy && entry->buf && entry->size >= bytes &&
            (best < 0 || entry->size < s_staging_cache[best].size))
            best = i;
    }
    if (best >= 0) {
        StagingCacheEntry *entry = &s_staging_cache[best];
        entry->busy = 1;
        *buf = entry->buf;
        *mem = entry->mem;
        *map = entry->map;
        return 1;
    }

    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    /* Staging buffers serve uploads (copy source) AND readbacks via
     * vkCmdCopyImageToBuffer (copy destination). */
    bci.size = bytes; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (p_vkCreateBuffer(s_dev, &bci, NULL, buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements req; p_vkGetBufferMemoryRequirements(s_dev, *buf, &req);
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX || p_vkAllocateMemory(s_dev, &mi, NULL, mem) != VK_SUCCESS) {
        p_vkDestroyBuffer(s_dev, *buf, NULL); return 0;
    }
    p_vkBindBufferMemory(s_dev, *buf, *mem, 0);
    if (p_vkMapMemory(s_dev, *mem, 0, bytes, 0, map) != VK_SUCCESS) {
        p_vkDestroyBuffer(s_dev, *buf, NULL);
        p_vkFreeMemory(s_dev, *mem, NULL);
        return 0;
    }
    for (int i = 0; i < STAGING_CACHE_MAX; ++i) {
        if (!s_staging_cache[i].buf) {
            s_staging_cache[i].buf = *buf;
            s_staging_cache[i].mem = *mem;
            s_staging_cache[i].size = bytes;
            s_staging_cache[i].map = *map;
            s_staging_cache[i].busy = 1;
            break;
        }
    }
    s_perf_cur.allocs++;
    s_perf_cur.alloc_kb += (uint32_t)(bytes / 1024);
    return 1;
}
static void free_staging(VkBuffer buf, VkDeviceMemory mem) {
    staging_release(buf, mem);
}

/* hr -> raw mirror: pack the dirty rect via the compute pass (top-left sample of
 * each SxS block). Caller has already drained the batches that dirtied it. */
static void pack_flush(void) {
    if (!s_ready || !s_pack_dirty.set) return;
    s_perf_cur.pack_flushes++;
    int x = s_pack_dirty.x0, y = s_pack_dirty.y0;
    int w = s_pack_dirty.x1 - s_pack_dirty.x0 + 1;
    int h = s_pack_dirty.y1 - s_pack_dirty.y0 + 1;
    rect_clear(&s_pack_dirty);
    if (s_hd_native_authority) {
        /* All pending draws consumed the previous raw version before this
         * refresh. Never encode the HD presentation image into native words;
         * copy the authoritative native CPU VRAM rect into the raw mirror. */
        if (!s_vram || w <= 0 || h <= 0) return;
        VkBuffer nbuf; VkDeviceMemory nmem; void* nmap;
        if (!make_staging((VkDeviceSize)w * h * 2, &nbuf, &nmem, &nmap)) return;
        for (int row = 0; row < h; ++row)
            memcpy((uint8_t*)nmap + (size_t)row * w * 2,
                   s_vram + (size_t)(y + row) * VRAM_W + x, (size_t)w * 2);
        VkCommandBuffer ncb = begin_oneshot();
        img_to(ncb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy nrc = {0};
        nrc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        nrc.imageSubresource.layerCount = 1;
        nrc.imageOffset.x = x; nrc.imageOffset.y = y;
        nrc.imageExtent.width = (uint32_t)w; nrc.imageExtent.height = (uint32_t)h;
        nrc.imageExtent.depth = 1;
        p_vkCmdCopyBufferToImage(ncb, nbuf, s_raw_img,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &nrc);
        img_to(ncb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        end_oneshot(ncb);
        defer_staging(nbuf, nmem);
        return;
    }
    VkCommandBuffer cb = begin_oneshot();
    vram_to(cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);     /* hr sampled */
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_GENERAL); /* raw storage */
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s_pipe_pack);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s_pl_pack, 0, 1, &s_ds_pack, 0, NULL);
    PackPush pp = { s_scale, x, y };
    p_vkCmdPushConstants(cb, s_pl_pack, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pp, &pp);
    p_vkCmdDispatch(cb, (uint32_t)((w + 7) / 8), (uint32_t)((h + 7) / 8), 1);
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    end_oneshot(cb);
}

/* Ensure the raw mirror is current for a textured draw sampling the given page
 * / CLUT (mirrors the GL backend). */
static void flush_pack_if_sampling(int tpx, int tpy, int depth, int clx, int cly) {
    if (!s_pack_dirty.set) return;
    int page_w = depth == 0 ? 64 : depth == 1 ? 128 : 256;
    if (rect_intersects(&s_pack_dirty, tpx, tpy, tpx + page_w - 1, tpy + 255)) {
        flush_tex_batch(); pack_flush(); return;
    }
    if (depth <= 1) {
        int n = depth == 0 ? 16 : 256;
        if (rect_intersects(&s_pack_dirty, clx, cly, clx + n - 1, cly)) {
            flush_tex_batch(); pack_flush();
        }
    }
}

/* Blit a native [x,y,w,h] rect from src_img into the hr image (two STP passes,
 * bit15 -> stencil mirror). plain=1 (CPU upload: SET stencil, src already final)
 * or plain=0 (VRAM copy: honour mask set/check). src_div: 1 hr-res src, S native.
 * Marks the dest pack-dirty when mark_pack (copies re-derive raw from hr). */
static void blit_region(int x, int y, int w, int h, VkImageView src_view,
                        VkImage src_img, VkImageLayout *src_layout,
                        int src_div, int sox, int soy, int plain, int mark_pack) {
    if (w <= 0 || h <= 0) return;
    s_perf_cur.blits++;
    if (s_ds_blit_idx >= BLIT_DESC_RING) gpu_sync();   /* ring exhausted: drain, reset idx */
    VkDescriptorSet ds = s_ds_blit_ring[s_ds_blit_idx++];
    VkDescriptorImageInfo ii = { s_samp, src_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    wr.dstSet = ds; wr.dstBinding = 0; wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
    p_vkUpdateDescriptorSets(s_dev, 1, &wr, 0, NULL);

    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, src_img, src_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vram_to(cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_geo_pass(cb);
    set_vp_full(cb); set_scissor_px(cb, x, y, w, h);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pl_blit, 0, 1, &ds, 0, NULL);
    BlitPush bp = {0};
    bp.shift = px_shift(); bp.maskset = plain ? 0 : s_mask_set; bp.src_div = src_div;
    bp.src_off[0] = sox; bp.src_off[1] = soy;
    bp.rect[0] = x; bp.rect[1] = y; bp.rect[2] = x + w; bp.rect[3] = y + h;
    int chk = plain ? 0 : s_mask_check;
    /* pass 1: bit15=0 texels, write stencil 0 (or honour mask set) */
    bind_masked(cb, 2, 0, 0, chk, plain ? 0 : s_mask_set);
    bp.stp_pass = 1;
    p_vkCmdPushConstants(cb, s_pl_blit, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof bp, &bp);
    p_vkCmdDraw(cb, 6, 1, 0, 0);
    /* pass 2: bit15=1 texels, write stencil 1 */
    bind_masked(cb, 2, 0, 0, chk, 1);
    bp.stp_pass = 2;
    p_vkCmdPushConstants(cb, s_pl_blit, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof bp, &bp);
    p_vkCmdDraw(cb, 6, 1, 0, 0);
    p_vkCmdEndRenderPass(cb);
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    end_oneshot(cb);
    if (mark_pack) rect_add(&s_pack_dirty, x, y, x + w - 1, y + h - 1);
    s_gpu_dirty = 1;
}

/* ---- VRAM transfers (CPU <-> GPU image) -------------------------------- */
/* Upload a w x h block of 1555 pixels at (x,y). The raw mirror takes the exact
 * 1555 bits directly (CLUT indices must survive), and the hr render target is
 * updated via a blit so the stencil bit15 mirror stays exact. */
static void vram_upload_block(int x, int y, int w, int h, const uint16_t *data) {
    if (w <= 0 || h <= 0 || !s_ready) return;
    s_perf_cur.upload_blocks++;
    flush_tex_batch(); flush_geometry();

    /* 1) raw mirror: native 1555, exact. */
    VkBuffer rbuf; VkDeviceMemory rmem; void *rmap;
    if (make_staging((VkDeviceSize)w * h * 2, &rbuf, &rmem, &rmap)) {
        memcpy(rmap, data, (size_t)w * h * 2);
        VkCommandBuffer cb = begin_oneshot();
        img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy rc = {0};
        rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; rc.imageSubresource.layerCount = 1;
        rc.imageOffset.x = x; rc.imageOffset.y = y;
        rc.imageExtent.width = w; rc.imageExtent.height = h; rc.imageExtent.depth = 1;
        p_vkCmdCopyBufferToImage(cb, rbuf, s_raw_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
        img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        end_oneshot(cb);
        defer_staging(rbuf, rmem);   /* copy in flight; freed at next gpu_sync */
    }

    /* 2) native RGBA8 staging -> upload image. */
    VkBuffer ubuf; VkDeviceMemory umem; void *umap;
    if (make_staging((VkDeviceSize)w * h * 4, &ubuf, &umem, &umap)) {
        uint8_t *m = (uint8_t*)umap;
        for (int i = 0; i < w * h; i++) rgb555_to_rgba8(data[i], m + (size_t)i * 4);
        VkCommandBuffer cb = begin_oneshot();
        img_to(cb, s_up_img, &s_up_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy uc = {0};
        uc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; uc.imageSubresource.layerCount = 1;
        uc.imageOffset.x = x; uc.imageOffset.y = y;
        uc.imageExtent.width = w; uc.imageExtent.height = h; uc.imageExtent.depth = 1;
        p_vkCmdCopyBufferToImage(cb, ubuf, s_up_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &uc);
        end_oneshot(cb);
        defer_staging(ubuf, umem);   /* copy in flight; freed at next gpu_sync */
        /* 3) blit upload image -> hr (native src: src_div=S, off 0). */
        blit_region(x, y, w, h, s_up_view, s_up_img, &s_up_layout, s_scale, 0, 0, 1, 0);
    }
}

/* CPU -> GPU: flush accumulated CPU-side VRAM writes as ONE upload (see
 * s_up_rects). vram_upload_block drains the draw batches first, so PS1
 * submission order is preserved: every draw appended before these writes has
 * landed by the time the upload writes VRAM, and every GPU-op entry point
 * calls this before touching VRAM so the writes land before later ops. */
static void flush_cpu_upload(void) {
    if (s_up_nrects == 0 || !s_ready || !s_vram) return;
    /* Snapshot + clear first (re-entrancy safe: up_add overflow calls back). */
    DirtyRect rects[UP_RECTS_MAX];
    int nrects = s_up_nrects;
    memcpy(rects, s_up_rects, (size_t)nrects * sizeof(DirtyRect));
    s_up_nrects = 0;

    flush_tex_batch(); flush_geometry();   /* PS1 order: queued draws land first */
    s_perf_cur.upload_blocks++;

    /* COALESCED upload: exactly TWO queue submits per flush regardless of rect
     * count (one for the buffer->image copies, one render pass for the hr
     * blits). The naive per-rect vram_upload_block/blit_region loop paid
     * 2 staging allocs + 3 submits PER RECT — with the exact-rect list feeding
     * MDEC macroblock streams that re-created the boot-wedge submit churn the
     * batched-upload fix existed to kill (measured 0.7 fps at the Tomba2
     * Whoopee logo). Rect data is packed back-to-back in ONE 1555 staging +
     * ONE RGBA8 staging, addressed via VkBufferImageCopy bufferOffset. */
    size_t total = 0;
    for (int i = 0; i < nrects; i++)
        total += vk_upload_aligned_texels(
            (size_t)(rects[i].x1 - rects[i].x0 + 1) *
            (size_t)(rects[i].y1 - rects[i].y0 + 1));
    if (total == 0) return;

    VkBuffer rbuf; VkDeviceMemory rmem; void *rmap;
    if (!make_staging((VkDeviceSize)total * 2, &rbuf, &rmem, &rmap)) return;
    VkBuffer ubuf; VkDeviceMemory umem; void *umap;
    if (!make_staging((VkDeviceSize)total * 4, &ubuf, &umem, &umap)) {
        defer_staging(rbuf, rmem);
        return;
    }

    VkBufferImageCopy rcopies[UP_RECTS_MAX], ucopies[UP_RECTS_MAX];
    memset(rcopies, 0, sizeof rcopies); memset(ucopies, 0, sizeof ucopies);
    size_t texoff = 0;
    uint16_t *rdst = (uint16_t *)rmap;
    uint8_t  *udst = (uint8_t *)umap;
    for (int i = 0; i < nrects; i++) {
        int x = rects[i].x0, y = rects[i].y0;
        int w = rects[i].x1 - rects[i].x0 + 1;
        int h = rects[i].y1 - rects[i].y0 + 1;
        for (int row = 0; row < h; row++) {
            const uint16_t *src = s_vram + (size_t)(y + row) * VRAM_W + x;
            memcpy(rdst + texoff + (size_t)row * w, src, (size_t)w * 2);
            uint8_t *m = udst + (texoff + (size_t)row * w) * 4;
            for (int col = 0; col < w; col++)
                rgb555_to_rgba8(src[col], m + (size_t)col * 4);
        }
        rcopies[i].bufferOffset = (VkDeviceSize)texoff * 2;
        rcopies[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rcopies[i].imageSubresource.layerCount = 1;
        rcopies[i].imageOffset.x = x; rcopies[i].imageOffset.y = y;
        rcopies[i].imageExtent.width = w; rcopies[i].imageExtent.height = h;
        rcopies[i].imageExtent.depth = 1;
        ucopies[i] = rcopies[i];
        ucopies[i].bufferOffset = (VkDeviceSize)texoff * 4;
        /* Padding prevents an odd-sized R16 rect from leaving all following
         * VkBufferImageCopy offsets at two modulo four bytes. */
        texoff += vk_upload_aligned_texels((size_t)w * h);
    }

    /* Submit 1: both image copy sets. */
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    p_vkCmdCopyBufferToImage(cb, rbuf, s_raw_img,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             (uint32_t)nrects, rcopies);
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    img_to(cb, s_up_img, &s_up_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    p_vkCmdCopyBufferToImage(cb, ubuf, s_up_img,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             (uint32_t)nrects, ucopies);
    end_oneshot(cb);
    defer_staging(rbuf, rmem);
    defer_staging(ubuf, umem);

    /* Submit 2: one render pass, N scissored 2-draw blits upload-image -> hr
     * (plain blit semantics, matching vram_upload_block's blit_region call:
     * mask writes off, no pack mark — uploaded content IS the CPU data). */
    if (s_ds_blit_idx >= BLIT_DESC_RING) gpu_sync();
    VkDescriptorSet ds = s_ds_blit_ring[s_ds_blit_idx++];
    VkDescriptorImageInfo ii = { s_samp, s_up_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    wr.dstSet = ds; wr.dstBinding = 0; wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
    p_vkUpdateDescriptorSets(s_dev, 1, &wr, 0, NULL);
    cb = begin_oneshot();
    img_to(cb, s_up_img, &s_up_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vram_to(cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_geo_pass(cb);
    set_vp_full(cb);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pl_blit, 0, 1, &ds, 0, NULL);
    for (int i = 0; i < nrects; i++) {
        int x = rects[i].x0, y = rects[i].y0;
        int w = rects[i].x1 - rects[i].x0 + 1;
        int h = rects[i].y1 - rects[i].y0 + 1;
        set_scissor_px(cb, x, y, w, h);
        s_perf_cur.blits++;
        BlitPush bp = {0};
        bp.shift = px_shift(); bp.maskset = 0; bp.src_div = s_scale;
        bp.src_off[0] = 0; bp.src_off[1] = 0;
        bp.rect[0] = x; bp.rect[1] = y; bp.rect[2] = x + w; bp.rect[3] = y + h;
        bind_masked(cb, 2, 0, 0, 0, 0);
        bp.stp_pass = 1;
        p_vkCmdPushConstants(cb, s_pl_blit, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof bp, &bp);
        p_vkCmdDraw(cb, 6, 1, 0, 0);
        bind_masked(cb, 2, 0, 0, 0, 1);
        bp.stp_pass = 2;
        p_vkCmdPushConstants(cb, s_pl_blit, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof bp, &bp);
        p_vkCmdDraw(cb, 6, 1, 0, 0);
    }
    p_vkCmdEndRenderPass(cb);
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    end_oneshot(cb);
    s_gpu_dirty = 1;
}

/* GPU -> CPU mirror: drain batches, pack, copy the whole raw mirror down. */
static void ensure_cpu(void) {
    extern int psx_netplay_active(void);
    if (!s_ready || !s_gpu_dirty || !s_vram) return;
    /* Under HD native authority the CPU array is written by the SW mirror on
     * every primitive; reading the HD presentation image back would corrupt
     * the native words pack lookup and savestates depend on. */
    if (s_hd_native_authority) { s_gpu_dirty = 0; return; }
    if (psx_netplay_active()) {
        s_gpu_dirty = 0;
        return;
    }
    flush_cpu_upload();   /* readback overwrites s_vram: pending writes land first */
    flush_tex_batch(); flush_geometry();
    /* Readback must reflect ALL current hr content, not just the incremental
     * s_pack_dirty rect. pack_flush() packs only that rect and early-returns if
     * it is unset — so draws that updated hr (and present) but never marked the
     * pack rect (e.g. the BIOS shell after the logo) left the raw mirror stale,
     * and screenshots/guest VRAM reads returned an old frame (the logo) while
     * the live window showed the shell. Force a full-frame pack here; this path
     * is readback-only (NOT the per-frame present path), so the cost is paid
     * only on screenshots / guest VRAM reads, never every frame. */
    rect_add(&s_pack_dirty, 0, 0, VRAM_W - 1, VRAM_H - 1);
    pack_flush();
    VkBuffer buf; VkDeviceMemory mem; void *map;
    if (!make_staging((VkDeviceSize)VRAM_W * VRAM_H * 2, &buf, &mem, &map)) return;
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy rc = {0};
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; rc.imageSubresource.layerCount = 1;
    rc.imageExtent.width = VRAM_W; rc.imageExtent.height = VRAM_H; rc.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, s_raw_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &rc);
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    end_oneshot(cb);
    gpu_sync();   /* the readback result must be complete before we read it */
    memcpy(s_vram, map, (size_t)VRAM_W * VRAM_H * 2);
    free_staging(buf, mem);
    s_gpu_dirty = 0;
}

/* ---- runtime HD atlas cache -------------------------------------------- */
static void vk_hd_forget_entries(void) {
    memset(s_hd_entries, 0, sizeof(s_hd_entries));
    for (int i = 0; i < VK_HD_HASH_BUCKETS; ++i) s_hd_hash[i] = -1;
    for (int i = 0; i < VK_HD_ENTRY_CAP; ++i) s_hd_entries[i].page = -1;
    s_hd_cpu_ready = 1;
}
static void vk_hd_ensure_cpu(void) { if (!s_hd_cpu_ready) vk_hd_forget_entries(); }
static int vk_hd_hash(uint64_t key, uint64_t generation) {
    uint64_t h = key ^ (generation * UINT64_C(0x9E3779B97F4A7C15));
    h ^= h >> 33; h *= UINT64_C(0xFF51AFD7ED558CCD); h ^= h >> 33;
    h *= UINT64_C(0xC4CEB9FE1A85EC53); h ^= h >> 33;
    return (int)(h & (VK_HD_HASH_BUCKETS - 1));
}
static int vk_hd_lookup(uint64_t key, uint64_t generation) {
    vk_hd_ensure_cpu();
    for (int i = s_hd_hash[vk_hd_hash(key, generation)]; i >= 0;
         i = s_hd_entries[i].hash_next) {
        const VkHdEntry* e = &s_hd_entries[i];
        if (e->live && e->key == key && e->generation == generation) return i;
    }
    return -1;
}
static void vk_hd_hash_insert(int index) {
    VkHdEntry* e = &s_hd_entries[index];
    int bucket = vk_hd_hash(e->key, e->generation);
    e->hash_next = s_hd_hash[bucket];
    s_hd_hash[bucket] = index;
}
static void vk_hd_hash_remove(int index) {
    VkHdEntry* e = &s_hd_entries[index];
    int bucket = vk_hd_hash(e->key, e->generation);
    int* link = &s_hd_hash[bucket];
    while (*link >= 0) {
        if (*link == index) { *link = e->hash_next; break; }
        link = &s_hd_entries[*link].hash_next;
    }
    e->hash_next = -1;
}
static void vk_hd_drop_entry(int index) {
    VkHdEntry* e = &s_hd_entries[index];
    if (!e->live) return;
    vk_hd_hash_remove(index);
    if (e->page >= 0 && e->page < VK_HD_PAGES) s_hd_pages[e->page].entries--;
    memset(e, 0, sizeof(*e)); e->page = -1; e->hash_next = -1;
    s_hdstat.evictions++;
    gpu_hd_textures_note_gl_cache(1);
}
static int vk_hd_alloc_slot(void) {
    for (int i = 0; i < VK_HD_ENTRY_CAP; ++i)
        if (!s_hd_entries[i].live) return i;
    int oldest = -1;
    for (int i = 0; i < VK_HD_ENTRY_CAP; ++i)
        if (s_hd_entries[i].live && (oldest < 0 ||
            s_hd_entries[i].last_use < s_hd_entries[oldest].last_use)) oldest = i;
    if (oldest < 0) return -1;
    vk_hd_drop_entry(oldest);
    return oldest;
}
static int vk_hd_place(const VkHdPage* pg, uint32_t w, uint32_t h,
                       uint32_t* ox, uint32_t* oy,
                       uint32_t* nsx, uint32_t* nsy, uint32_t* nsh) {
    if (!pg->allocated || !w || !h || w > VK_HD_PAGE_DIM || h > VK_HD_PAGE_DIM) return 0;
    if (h <= pg->shelf_h && (uint64_t)pg->shelf_x + w <= VK_HD_PAGE_DIM) {
        *ox = pg->shelf_x; *oy = pg->shelf_y;
        *nsx = pg->shelf_x + w; *nsy = pg->shelf_y; *nsh = pg->shelf_h;
        return 1;
    }
    uint32_t ny = pg->shelf_y + pg->shelf_h;
    if ((uint64_t)ny + h <= VK_HD_PAGE_DIM) {
        *ox = 0; *oy = ny; *nsx = w; *nsy = ny; *nsh = h;
        return 1;
    }
    return 0;
}
static void vk_hd_reset_page(int p) {
    VkHdPage* pg = &s_hd_pages[p];
    /* Land every queued draw referencing this page before its pixels are
     * reused: flush CPU batches into the work CB, then wait for the queue so
     * no queued consumer can sample a recycled region. */
    flush_tex_batch(); flush_geometry();
    if (s_ctx_ok && s_ready) gpu_sync();
    for (int i = 0; i < VK_HD_ENTRY_CAP; ++i) {
        VkHdEntry* e = &s_hd_entries[i];
        if (!e->live || e->page != p) continue;
        vk_hd_hash_remove(i);
        memset(e, 0, sizeof(*e)); e->page = -1; e->hash_next = -1;
        s_hdstat.evictions++;
        gpu_hd_textures_note_gl_cache(1);
    }
    s_hdstat.page_resets++;
    pg->entries = 0; pg->shelf_x = pg->shelf_y = pg->shelf_h = 0;
    pg->last_use = ++s_hd_clock;
}
static int vk_hd_pick_victim(void) {
    int oldest = -1;
    for (int p = 0; p < VK_HD_PAGES; ++p) {
        if (!s_hd_pages[p].allocated) continue;
        if (oldest < 0 || s_hd_pages[p].last_use < s_hd_pages[oldest].last_use) oldest = p;
    }
    return oldest;
}
static int vk_hd_alloc_page(void) {
    int slot = -1;
    for (int p = 0; p < VK_HD_PAGES; ++p)
        if (!s_hd_pages[p].allocated) { slot = p; break; }
    if (slot < 0) return -1;
    VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent.width = VK_HD_PAGE_DIM; ci.extent.height = VK_HD_PAGE_DIM; ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (p_vkCreateImage(s_dev, &ci, NULL, &img) != VK_SUCCESS) return -1;
    VkMemoryRequirements req; p_vkGetImageMemoryRequirements(s_dev, img, &req);
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX ||
        p_vkAllocateMemory(s_dev, &mi, NULL, &mem) != VK_SUCCESS) {
        p_vkDestroyImage(s_dev, img, NULL); return -1;
    }
    if (p_vkBindImageMemory(s_dev, img, mem, 0) != VK_SUCCESS) {
        p_vkFreeMemory(s_dev, mem, NULL); p_vkDestroyImage(s_dev, img, NULL); return -1;
    }
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
    if (p_vkCreateImageView(s_dev, &vi, NULL, &view) != VK_SUCCESS) {
        p_vkFreeMemory(s_dev, mem, NULL); p_vkDestroyImage(s_dev, img, NULL); return -1;
    }
    /* Descriptor set updates require idle in-flight users. */
    gpu_sync();
    VkHdPage* pg = &s_hd_pages[slot];
    memset(pg, 0, sizeof(*pg));
    pg->image = img; pg->memory = mem; pg->view = view;
    s_hdstat.pages_alloc_events++;
    pg->layout = VK_IMAGE_LAYOUT_UNDEFINED; pg->allocated = 1;
    pg->last_use = ++s_hd_clock;
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, img, &pg->layout, VK_IMAGE_LAYOUT_GENERAL);
    end_oneshot(cb);
    VkDescriptorImageInfo ii = { s_samp, view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    wr.dstSet = s_ds_tex; wr.dstBinding = (uint32_t)(1 + slot); wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
    p_vkUpdateDescriptorSets(s_dev, 1, &wr, 0, NULL);
    return slot;
}
static void vk_hd_free_context(void) {
    for (int p = 0; p < VK_HD_PAGES; ++p) {
        VkHdPage* pg = &s_hd_pages[p];
        if (pg->view) p_vkDestroyImageView(s_dev, pg->view, NULL);
        if (pg->image) p_vkDestroyImage(s_dev, pg->image, NULL);
        if (pg->memory) p_vkFreeMemory(s_dev, pg->memory, NULL);
        memset(pg, 0, sizeof(*pg));
    }
    if (s_hd_dummy_view) p_vkDestroyImageView(s_dev, s_hd_dummy_view, NULL);
    if (s_hd_dummy_img) p_vkDestroyImage(s_dev, s_hd_dummy_img, NULL);
    if (s_hd_dummy_mem) p_vkFreeMemory(s_dev, s_hd_dummy_mem, NULL);
    s_hd_dummy_view = VK_NULL_HANDLE; s_hd_dummy_img = VK_NULL_HANDLE;
    s_hd_dummy_mem = VK_NULL_HANDLE; s_hd_dummy_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    vk_hd_forget_entries(); s_hd_cpu_ready = 0; s_hd_clock = 0;
}
static int vk_hd_texture(const GpuHdTextureImage* image,
                         uint32_t* rect_x, uint32_t* rect_y,
                         uint32_t* rect_w, uint32_t* rect_h, int* page_out) {
    static uint64_t tel_upload_logged, tel_upload_slow;
    *rect_x = *rect_y = *rect_w = *rect_h = 0; *page_out = 0;
    vk_hd_ensure_cpu();
    int hit = vk_hd_lookup(image->cache_key, image->generation);
    if (hit >= 0) {
        s_hdstat.cache_hits++;
        VkHdEntry* e = &s_hd_entries[hit];
        e->last_use = ++s_hd_clock;
        if (e->page >= 0 && e->page < VK_HD_PAGES) s_hd_pages[e->page].last_use = e->last_use;
        *rect_x = e->atlas_x; *rect_y = e->atlas_y;
        *rect_w = e->width; *rect_h = e->height; *page_out = e->page;
        return 1;
    }
    s_hdstat.cache_misses++;
    if (!image->rgba || !image->width || !image->height || !image->source_width ||
        !image->source_height || image->stride != (uint64_t)image->width * 4u) {
        s_hdstat.fail_not_ready++;
        return 0;
    }
    if (image->width > VK_HD_PAGE_DIM || image->height > VK_HD_PAGE_DIM) {
        s_hdstat.fail_size++;
        return 0;
    }
    if (!s_ctx_ok || !s_ready) {
        s_hdstat.fail_not_ready++;
        return 0;
    }
    int page = -1; uint32_t ox = 0, oy = 0, nsx = 0, nsy = 0, nsh = 0;
    for (int p = 0; p < VK_HD_PAGES; ++p) {
        if (vk_hd_place(&s_hd_pages[p], image->width, image->height,
                        &ox, &oy, &nsx, &nsy, &nsh)) { page = p; break; }
    }
    if (page < 0) {
        int fresh = vk_hd_alloc_page();
        if (fresh >= 0 && vk_hd_place(&s_hd_pages[fresh], image->width,
                image->height, &ox, &oy, &nsx, &nsy, &nsh)) page = fresh;
    }
    if (page < 0) {
        int victim = vk_hd_pick_victim();
        if (victim >= 0) {
            vk_hd_reset_page(victim);
            if (vk_hd_place(&s_hd_pages[victim], image->width, image->height,
                            &ox, &oy, &nsx, &nsy, &nsh)) page = victim;
        }
    }
    if (page < 0) { s_hdstat.fail_page++; return 0; }
    const uint64_t tel_t0 = herc_tel_now_ms();
    int slot = vk_hd_alloc_slot();
    if (slot < 0) { s_hdstat.fail_slot++; return 0; }
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* map = NULL;
    if (!make_staging((VkDeviceSize)image->width * image->height * 4u, &buf, &mem, &map)) {
        s_hdstat.fail_staging++;
        return 0;
    }
    uint8_t* dst = (uint8_t*)map;
    for (uint32_t y = 0; y < image->height; ++y)
        memcpy(dst + (size_t)y * image->width * 4u,
               image->rgba + (size_t)y * image->stride, (size_t)image->width * 4u);
    VkHdPage* pg = &s_hd_pages[page];
    VkCommandBuffer cb = begin_oneshot();
    VkImageMemoryBarrier bar = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    bar.srcQueueFamilyIndex = bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.image = pg->image;
    bar.oldLayout = VK_IMAGE_LAYOUT_GENERAL; bar.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    bar.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bar.subresourceRange.levelCount = 1; bar.subresourceRange.layerCount = 1;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &bar);
    VkBufferImageCopy rc = {0};
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    rc.imageSubresource.layerCount = 1;
    rc.imageOffset.x = (int32_t)ox; rc.imageOffset.y = (int32_t)oy;
    rc.imageExtent.width = image->width; rc.imageExtent.height = image->height;
    rc.imageExtent.depth = 1;
    p_vkCmdCopyBufferToImage(cb, buf, pg->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &bar);
    end_oneshot(cb);
    defer_staging(buf, mem);
    pg->shelf_x = nsx; pg->shelf_y = nsy; pg->shelf_h = nsh;
    pg->entries++; pg->last_use = ++s_hd_clock;
    VkHdEntry* e = &s_hd_entries[slot];
    memset(e, 0, sizeof(*e));
    e->live = 1; e->generation = image->generation; e->key = image->cache_key;
    e->last_use = ++s_hd_clock; e->width = image->width; e->height = image->height;
    e->atlas_x = ox; e->atlas_y = oy; e->page = page;
    vk_hd_hash_insert(slot);
    s_hdstat.uploads++;
    s_hdstat.upload_bytes += (uint64_t)image->width * (uint64_t)image->height * 4u;
    gpu_hd_textures_note_gl_cache(0);
    {
        const uint64_t up_ms = herc_tel_now_ms() - tel_t0;
        if (tel_upload_logged < 32 || (up_ms >= 20 && tel_upload_slow < 32)) {
            if (tel_upload_logged < 32) tel_upload_logged++;
            else tel_upload_slow++;
            herc_tel_event("hd_upload",
                           "seq=%llu key=%016llx w=%u h=%u page=%d atlas=%u,%u ms=%llu uploads=%llu upload_bytes=%llu alpha=%d",
                           (unsigned long long)(tel_upload_logged + tel_upload_slow),
                           (unsigned long long)image->cache_key,
                           image->width, image->height, page, ox, oy,
                           (unsigned long long)up_ms,
                           (unsigned long long)s_hdstat.uploads,
                           (unsigned long long)s_hdstat.upload_bytes,
                           image->alpha_mode);
        }
    }
    *rect_x = ox; *rect_y = oy; *rect_w = image->width; *rect_h = image->height;
    *page_out = page;
    return 1;
}
void vk_renderer_clear_hd_texture_cache(void) {
    if (s_ctx_ok && s_ready) { flush_tex_batch(); flush_geometry(); gpu_sync(); }
    for (int i = 0; i < VK_HD_ENTRY_CAP; ++i)
        if (s_hd_entries[i].live) s_hdstat.cache_clear_entries++;
    s_hdstat.cache_clear_calls++;
    vk_hd_forget_entries();
    for (int p = 0; p < VK_HD_PAGES; ++p) {
        s_hd_pages[p].shelf_x = s_hd_pages[p].shelf_y = s_hd_pages[p].shelf_h = 0;
        s_hd_pages[p].entries = 0; s_hd_pages[p].last_use = 0;
    }
    s_hd_clock = 0;
    if (s_ctx_ok && s_ready) fprintf(stdout,
        "psxrecomp: vulkan: HD atlas cache cleared (%d pages allocated, %dx%d)\n",
        (int)(s_hd_pages[0].allocated + s_hd_pages[1].allocated +
              s_hd_pages[2].allocated + s_hd_pages[3].allocated),
        VK_HD_PAGE_DIM, VK_HD_PAGE_DIM);
}
int vk_renderer_hd_texture_cached(uint64_t key, uint64_t generation,
                                  uint32_t* width, uint32_t* height) {
    int index = vk_hd_lookup(key, generation);
    if (index < 0) return 0;
    s_hdstat.cache_fastpath_hits++;
    *width = s_hd_entries[index].width; *height = s_hd_entries[index].height;
    return 1;
}
void vk_renderer_set_hd_texture_mode(int enabled) {
    enabled = enabled ? 1 : 0;
    if (enabled == s_hd_native_authority) return;
    if (!s_ctx_ok || !s_ready) { s_hd_native_authority = enabled; return; }
    flush_tex_batch(); flush_geometry();
    if (enabled) {
        ensure_cpu();                       /* capture native VRAM before HD */
        s_hd_native_authority = 1;
        fprintf(stdout, "psxrecomp: vulkan: HD native authority on\n");
    } else {
        gpu_sync();
        s_hd_native_authority = 0;
        vk_renderer_restage_vram_after_savestate();
        rect_clear(&s_pack_dirty);
        s_gpu_dirty = 0;
        fprintf(stdout, "psxrecomp: vulkan: HD native authority off (native VRAM restaged)\n");
    }
    herc_tel_event("hd_authority", "enabled=%d", s_hd_native_authority);
}

/* ---- backend vtable ---------------------------------------------------- */
/* Also initialize the software renderer on the SAME VRAM array so a failed
 * Vulkan context creation can fall back to software cleanly (mirrors how the GL
 * backend's init calls sw_renderer_init). When Vulkan is active the SW mirror
 * is just the CPU readback target. */
static int vk_native_draw_begin(void) {
    int previous = sw_faithful_authority();
    if (s_hd_native_authority) sw_set_faithful_authority(1);
    return previous;
}
static void vk_native_draw_end(int previous) { sw_set_faithful_authority(previous); }
static void vkb_init(uint16_t *vram) {
    s_vram = vram; s_cpu_dirty = 0;
    sw_renderer_init(vram);
    sw_renderer_set_scale(1);
    sw_set_texture_filter(s_texfilter);
    sw_set_semi_transparency(s_semi_en, s_semi_mode);
    sw_set_mask_bits(s_mask_set, s_mask_check);
    sw_set_texture_window((uint32_t)(s_tw_mask_x | (s_tw_mask_y << 5) |
                           (s_tw_off_x << 10) | (s_tw_off_y << 15)));
    sw_set_color_modulation(s_mod_r, s_mod_g, s_mod_b, s_mod_raw);
    sw_set_draw_area(s_da_x1, s_da_y1, s_da_x2, s_da_y2);
    sw_set_draw_offset(s_off_x, s_off_y);
}
static void vkb_set_scale(int scale) { if (scale >= 1 && scale <= 4) s_scale = scale; sw_renderer_set_scale(1); }
static int  vkb_scale(void) { return s_scale; }
static void vkb_set_texture_filter(int b) { s_texfilter = b ? 1 : 0; sw_set_texture_filter(b ? 1 : 0); }
static int  vkb_texture_filter(void) { return s_texfilter; }

static void vkb_set_draw_area(int x1, int y1, int x2, int y2) {
    /* Scissor is per-batch (one render pass uses one scissor), so drain both
     * independent geometry batches before the clip rect changes. Otherwise
     * earlier textured GP0 primitives render with the next draw area's scissor. */
    if (x1 != s_da_x1 || y1 != s_da_y1 || x2 != s_da_x2 || y2 != s_da_y2) {
        flush_tex_batch();
        flush_geometry();
    }
    s_da_x1 = x1; s_da_y1 = y1; s_da_x2 = x2; s_da_y2 = y2;
    sw_set_draw_area(x1, y1, x2, y2);
}
static void vkb_get_draw_area(int *x1, int *y1, int *x2, int *y2) {
    if (x1) *x1 = s_da_x1; if (y1) *y1 = s_da_y1; if (x2) *x2 = s_da_x2; if (y2) *y2 = s_da_y2;
}
static void vkb_set_draw_offset(int x, int y) { s_off_x = x; s_off_y = y; sw_set_draw_offset(x, y); }

/* GP0 02h fill: set a VRAM rect to a solid 1555 colour. The write lands in
 * the CPU array immediately (like every CPU-side VRAM write) and rides the
 * batched s_up_rects upload — the old per-fill staging upload was part of
 * the per-op alloc/submit churn. */
static void vkb_fill_rect(int x, int y, int w, int h, uint16_t color) {
    int faithful = vk_native_draw_begin();
    sw_fill_rect(x, y, w, h, color);
    vk_native_draw_end(faithful);
    if (!s_ctx_ok) return;
    if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
    if (x + w > VRAM_W) w = VRAM_W - x; if (y + h > VRAM_H) h = VRAM_H - y;
    if (w <= 0 || h <= 0) return;
    up_add(x, y, x + w - 1, y + h - 1);
}

/* Same policy as GL: skip framebuffer-sized depth24 (RGB888) transfers only;
 * still stage smaller texture A0s. On leave clear skipped FB union — never
 * restage packed RGB888 as 1555. */
static int s_depth24_skip_up = 0;
static DirtyRect s_d24_skip_fb;

static int depth24_is_fb_transfer(int x, int y, int w, int h) {
    if (!gpu_display_is_depth24() || w <= 0 || h <= 0) return 0;
    GpuDisplayInfo di;
    gpu_get_display_info(&di);
    int fb_w = (int)((di.width * 3u + 1u) / 2u);
    int fb_h = (int)di.height;
    if (fb_w < 8) fb_w = 8;
    if (fb_h < 1) fb_h = 1;
    /* See GL: 256×256 pages must not match the half-FB area heuristic. */
    if (w <= 256 && h <= 256) return 0;
    {
        int dx = (int)(di.display_x & 1023u);
        int dy = (int)(di.display_y & 511u);
        int x0 = x & (VRAM_W - 1), y0 = y & (VRAM_H - 1);
        if (x0 + w <= dx || x0 >= dx + fb_w || y0 + h <= dy || y0 >= dy + fb_h)
            return 0;
    }
    if (h >= fb_h - 8 && h <= fb_h + 16 && w >= (fb_w * 3) / 4) return 1;
    if ((int64_t)w * (int64_t)h >= ((int64_t)fb_w * fb_h) / 2) return 1;
    return 0;
}

static void depth24_mark_scanout_band(void) {
    GpuDisplayInfo di;
    int fb_w, fb_h, x0, y0, x1, y1;
    if (!gpu_display_is_depth24()) return;
    gpu_get_display_info(&di);
    fb_w = (int)((di.width * 3u + 1u) / 2u);
    fb_h = (int)di.height;
    if (fb_w < 8) fb_w = 8;
    if (fb_h < 1) fb_h = 1;
    x0 = (int)(di.display_x & 1023u);
    y0 = (int)(di.display_y & 511u);
    x1 = x0 + fb_w - 1;
    y1 = y0 + fb_h - 1;
    if (x1 > VRAM_W - 1) x1 = VRAM_W - 1;
    if (y1 > VRAM_H - 1) y1 = VRAM_H - 1;
    rect_add(&s_d24_skip_fb, x0, y0, x1, y1);
}

static void depth24_clear_skipped_fb(void) {
    /* GL scissor-clears the skipped FB union. VK keeps texture uploads that
     * landed during depth24; the FB bands are overwritten by the next 15-bit
     * draws. (A full-image ClearColorImage would wipe those textures.) */
    rect_clear(&s_d24_skip_fb);
}

static void depth24_upload_policy(void) {
    int d24 = gpu_display_is_depth24();
    if (d24 && !s_depth24_skip_up) {
        s_up_nrects = 0;
        rect_clear(&s_d24_skip_fb);
    } else if (!d24 && s_depth24_skip_up) {
        s_up_nrects = 0;
        depth24_clear_skipped_fb();
        gpu_depth24_upload_span_reset();
    }
    s_depth24_skip_up = d24;
}

static void vkb_vram_transfer_in(int x, int y, int w, int h, const uint16_t *data) {
    int faithful = vk_native_draw_begin();
    sw_vram_transfer_in(x, y, w, h, data);
    vk_native_draw_end(faithful);
    if (!s_ctx_ok) return;
    depth24_upload_policy();
    if (s_depth24_skip_up && depth24_is_fb_transfer(x, y, w, h)) {
        /* Full-VRAM savestate restore: stage FBO; mark scanout band only. */
        if (w >= VRAM_W && h >= VRAM_H) {
            up_add_transfer(x, y, w, h);
            rect_clear(&s_d24_skip_fb);
            depth24_mark_scanout_band();
            return;
        }
        depth24_mark_scanout_band();
        return;
    }
    up_add_transfer(x, y, w, h);   /* exact touched rects, incl. per-pixel wrap */
}

void vk_renderer_restage_vram_after_savestate(void) {
    if (!s_ctx_ok || !s_vram) return;
    s_up_nrects = 0;
    rect_clear(&s_d24_skip_fb);
    s_depth24_skip_up = 0;
    up_add_transfer(0, 0, VRAM_W, VRAM_H);
    flush_cpu_upload();
    if (gpu_display_is_depth24()) {
        s_depth24_skip_up = 1;
        depth24_mark_scanout_band();
    }
}
static void vkb_vram_transfer_out(int x, int y, int w, int h, uint16_t *data) {
    ensure_cpu();   /* sync GPU-rendered content down to the CPU mirror first */
    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++)
            data[row * w + col] = s_vram ? s_vram[(y + row) * VRAM_W + (x + col)] : 0;
}
static void vkb_vram_write(int x, int y, uint16_t pixel) {
    int faithful = vk_native_draw_begin();
    sw_vram_write(x, y, pixel);
    vk_native_draw_end(faithful);
    if (!s_ctx_ok) return;
    depth24_upload_policy();
    up_add(x & (VRAM_W - 1), y & (VRAM_H - 1),
           x & (VRAM_W - 1), y & (VRAM_H - 1));
}
static uint16_t vkb_vram_read(int x, int y) {
    ensure_cpu();   /* gated by s_gpu_dirty; cheap when nothing was drawn */
    return s_vram ? s_vram[y * VRAM_W + x] : 0;
}

/* render_display: CPU readout path (screenshots / debug server / the 24-bit
 * FMV present). Sync the GPU-authoritative VRAM down, then read out via the
 * software renderer on the shared array — mirrors the GL backend exactly. */
static int vkb_render_display(uint32_t *o, int p, int dx, int dy, int dw, int dh) {
    ensure_cpu();
    return sw_render_display(o, p, dx, dy, dw, dh);
}
static int vkb_render_display_hires(uint32_t *o, int p, int dx, int dy, int dw, int dh) {
    ensure_cpu();
    return sw_render_display_hires(o, p, dx, dy, dw, dh);
}

/* ---- geometry batch (Phase 2) ------------------------------------------ */
/* Set the full-image viewport and the draw-area scissor (in framebuffer px). */
static void set_vp_scissor(VkCommandBuffer cb) {
    int S = s_scale;
    VkViewport vp = { 0.f, 0.f, (float)(VRAM_W * S), (float)(VRAM_H * S), 0.f, 1.f };
    p_vkCmdSetViewport(cb, 0, 1, &vp);
    int x1 = s_da_x1 < 0 ? 0 : s_da_x1, y1 = s_da_y1 < 0 ? 0 : s_da_y1;
    int x2 = s_da_x2 >= VRAM_W ? VRAM_W - 1 : s_da_x2;
    int y2 = s_da_y2 >= VRAM_H ? VRAM_H - 1 : s_da_y2;
    int w = x2 - x1 + 1, h = y2 - y1 + 1;
    if (w < 0) w = 0; if (h < 0) h = 0;
    VkRect2D sc = { { x1 * S, y1 * S }, { (uint32_t)(w * S), (uint32_t)(h * S) } };
    p_vkCmdSetScissor(cb, 0, 1, &sc);
}

/* ---- native-wide compositor helpers ------------------------------------- */
/* X-translation (native px) from canonical VRAM space into the active wide
 * surface: local_x = vram_x - base_x + OFFSET. Same as GL/SW wide_dx(). */
static int view_enabled, view_shift, view_pad_left, view_pad_right;
static int wide_dx(void) { return s_wide_offset + view_shift - s_wide_cur_base; }

static void wide_free_all(void) {
    int any = 0;
    for (int i = 0; i < VK_WIDE_MAX_SURF; i++) any |= (s_wide_img[i] != VK_NULL_HANDLE);
    if (any) p_vkQueueWaitIdle(s_queue);   /* surfaces may be referenced in flight */
    for (int i = 0; i < VK_WIDE_MAX_SURF; i++) {
        if (s_wide_fb[i])      { p_vkDestroyFramebuffer(s_dev, s_wide_fb[i], NULL); s_wide_fb[i] = VK_NULL_HANDLE; }
        if (s_wide_view[i])    { p_vkDestroyImageView(s_dev, s_wide_view[i], NULL); s_wide_view[i] = VK_NULL_HANDLE; }
        if (s_wide_img[i])     { p_vkDestroyImage(s_dev, s_wide_img[i], NULL); s_wide_img[i] = VK_NULL_HANDLE; }
        if (s_wide_mem[i])     { p_vkFreeMemory(s_dev, s_wide_mem[i], NULL); s_wide_mem[i] = VK_NULL_HANDLE; }
        if (s_wide_ds_view[i]) { p_vkDestroyImageView(s_dev, s_wide_ds_view[i], NULL); s_wide_ds_view[i] = VK_NULL_HANDLE; }
        if (s_wide_ds_img[i])  { p_vkDestroyImage(s_dev, s_wide_ds_img[i], NULL); s_wide_ds_img[i] = VK_NULL_HANDLE; }
        if (s_wide_ds_mem[i])  { p_vkFreeMemory(s_dev, s_wide_ds_mem[i], NULL); s_wide_ds_mem[i] = VK_NULL_HANDLE; }
        s_wide_layout[i] = VK_IMAGE_LAYOUT_UNDEFINED;
        s_wide_base[i] = -1;
    }
    s_wide_cur = -1;
}

/* Find (or lazily create) the wide surface for base_x. Returns the surface
 * index or -1. A new surface = RGBA8 color image (attachment + blit src/dst)
 * + its own stencil image + a framebuffer on the SHARED render pass; color is
 * cleared black, stencil to 0, then both are parked in the layouts the render
 * pass expects (color/DS ATTACHMENT_OPTIMAL). */
static int wide_surf_for(int base_x) {
    if (s_wide_w <= 0 || !s_ready) return -1;
    for (int i = 0; i < VK_WIDE_MAX_SURF; i++)
        if (s_wide_img[i] && s_wide_base[i] == base_x) return i;
    for (int i = 0; i < VK_WIDE_MAX_SURF; i++) {
        if (s_wide_img[i]) continue;
        int S = s_scale, w = s_wide_w * S, h = VRAM_H * S;
        if (!make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, &s_wide_img[i], &s_wide_mem[i], &s_wide_view[i]))
            return -1;
        if (!make_image(s_ds_format, w, h,
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        DS_ASPECT, &s_wide_ds_img[i], &s_wide_ds_mem[i], &s_wide_ds_view[i]))
            return -1;
        VkImageView views[2] = { s_wide_view[i], s_wide_ds_view[i] };
        VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fi.renderPass = s_rpass; fi.attachmentCount = 2; fi.pAttachments = views;
        fi.width = (uint32_t)w; fi.height = (uint32_t)h; fi.layers = 1;
        if (p_vkCreateFramebuffer(s_dev, &fi, NULL, &s_wide_fb[i]) != VK_SUCCESS)
            return -1;
        /* Clear + park in attachment layouts (mirrors the s_ds init chain). */
        VkCommandBuffer cb = begin_oneshot();
        s_wide_layout[i] = VK_IMAGE_LAYOUT_UNDEFINED;
        img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue black = {{0, 0, 0, 0}};
        VkImageSubresourceRange crng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        p_vkCmdClearColorImage(cb, s_wide_img[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &crng);
        img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkImageMemoryBarrier db = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        db.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; db.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        db.srcQueueFamilyIndex = db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        db.image = s_wide_ds_img[i]; db.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        db.subresourceRange.aspectMask = DS_ASPECT;
        db.subresourceRange.levelCount = 1; db.subresourceRange.layerCount = 1;
        p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, 0, NULL, 0, NULL, 1, &db);
        VkClearDepthStencilValue dsv = { 0.0f, 0 };
        VkImageSubresourceRange srng = { DS_ASPECT, 0, 1, 0, 1 };
        p_vkCmdClearDepthStencilImage(cb, s_wide_ds_img[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dsv, 1, &srng);
        db.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        db.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        db.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        db.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, NULL, 0, NULL, 1, &db);
        end_oneshot(cb);
        s_wide_base[i] = base_x;
        return i;
    }
    return -1;  /* more distinct buffers than VK_WIDE_MAX_SURF — shouldn't happen */
}

/* Begin the mirror render pass on the active wide surface inside an already-
 * recording one-shot CB (canonical pass already ended). Sets the wide viewport
 * and the mirror scissor: FULL width X (the margins are the point) but the
 * DRAW-AREA Y band — native-wide only widens X; a full-height Y let draws bleed
 * across a vertical double-buffer band boundary (the GL band-flicker lesson). */
static void wide_pass_begin(VkCommandBuffer cb) {
    int i = s_wide_cur, S = s_scale;
    s_perf_cur.wide_passes++;
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    /* Stencil self-barrier for the WIDE DS image (same hazard class as
     * begin_geo_pass covers for the canonical DS across one-shot submits). */
    VkImageMemoryBarrier db = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    db.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    db.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    db.srcQueueFamilyIndex = db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    db.image = s_wide_ds_img[i];
    db.subresourceRange.aspectMask = DS_ASPECT;
    db.subresourceRange.levelCount = 1; db.subresourceRange.layerCount = 1;
    db.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    db.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb,
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        0, 0, NULL, 0, NULL, 1, &db);
    color_self_barrier(cb, s_wide_img[i]);
    VkRenderPassBeginInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rp.renderPass = s_rpass; rp.framebuffer = s_wide_fb[i];
    rp.renderArea.extent.width = (uint32_t)(s_wide_w * S);
    rp.renderArea.extent.height = (uint32_t)(VRAM_H * S);
    p_vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = { 0.f, 0.f, (float)(s_wide_w * S), (float)(VRAM_H * S), 0.f, 1.f };
    p_vkCmdSetViewport(cb, 0, 1, &vp);
    int y1 = s_da_y1 < 0 ? 0 : s_da_y1;
    int y2 = s_da_y2 >= VRAM_H ? VRAM_H - 1 : s_da_y2;
    int hh = y2 - y1 + 1; if (hh < 0) hh = 0;
    VkRect2D sc = { { view_pad_left * S, y1 * S },
        { (uint32_t)((s_wide_w - view_pad_left - view_pad_right) * S), (uint32_t)(hh * S) } };
    p_vkCmdSetScissor(cb, 0, 1, &sc);
}

/* Tight bbox of the open untextured batch (added to s_pack_dirty at flush). */
static DirtyRect s_geo_bbox;

/* Flush accumulated untextured geometry: one render pass draws the whole batch
 * (blend/mask per the batch keys), then the image returns to TRANSFER_SRC. */
static void flush_geometry(void) {
    if (s_vcount == 0 || !s_ready) return;
    s_perf_cur.geo_flushes++;
    uint32_t base = s_vbase, n = s_vcount;
    s_vbase += n; s_vcount = 0;   /* consumed region stays untouched until gpu_sync */
    int semi = s_geo_semi, blend = (semi < 0) ? 0 : (semi + 1);
    VkCommandBuffer cb = begin_oneshot();
    vram_to(cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_geo_pass(cb);
    set_vp_scissor(cb);
    bind_masked(cb, 0, 0, blend, s_geo_check, s_geo_mask);
    GeoPush gp = { px_shift(), 0.0f, 512.0f };
    p_vkCmdPushConstants(cb, s_pl_geo, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof gp, &gp);
    VkDeviceSize off = 0;
    p_vkCmdBindVertexBuffers(cb, 0, 1, &s_vbuf, &off);
    p_vkCmdDraw(cb, n, 1, base, 0);
    p_vkCmdEndRenderPass(cb);
    if (s_wide_cur >= 0 && !s_geo_mirror_suppress) {   /* native-wide mirror pass (same CB) */
        wide_pass_begin(cb);
        bind_masked(cb, 0, 0, blend, s_geo_check, s_geo_mask);
        GeoPush wgp = { px_shift(), (float)wide_dx(), (float)s_wide_w / 2.0f };
        p_vkCmdPushConstants(cb, s_pl_geo, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof wgp, &wgp);
        p_vkCmdDraw(cb, n, 1, base, 0);
        p_vkCmdEndRenderPass(cb);
    }
    s_geo_mirror_suppress = 0;
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    end_oneshot(cb);
    if (s_geo_bbox.set) {
        int x0 = s_geo_bbox.x0 < s_da_x1 ? s_da_x1 : s_geo_bbox.x0;
        int y0 = s_geo_bbox.y0 < s_da_y1 ? s_da_y1 : s_geo_bbox.y0;
        int x1 = s_geo_bbox.x1 > s_da_x2 ? s_da_x2 : s_geo_bbox.x1;
        int y1 = s_geo_bbox.y1 > s_da_y2 ? s_da_y2 : s_geo_bbox.y1;
        rect_add(&s_pack_dirty, x0, y0, x1, y1);
        rect_clear(&s_geo_bbox);
    }
    s_gpu_dirty = 1;
}

static inline void col555(uint16_t c, float out[3]) {
    out[0] = ((c)       & 0x1F) / 31.0f;
    out[1] = ((c >> 5)  & 0x1F) / 31.0f;
    out[2] = ((c >> 10) & 0x1F) / 31.0f;
}
static inline void col888(uint32_t c, float out[3]) {
    out[0] = ( c        & 0xFF) / 255.0f;
    out[1] = ((c >> 8)  & 0xFF) / 255.0f;
    out[2] = ((c >> 16) & 0xFF) / 255.0f;
}
static inline void push_vert(float x, float y, const float rgb[3]) {
    Vert *v = &s_vmap[s_vbase + s_vcount++];
    v->x = x; v->y = y; v->r = rgb[0]; v->g = rgb[1]; v->b = rgb[2];
    v->a = (float)s_geo_mask;
    rect_add(&s_geo_bbox, (int)floorf(x), (int)floorf(y), (int)ceilf(x), (int)ceilf(y));
}
/* Ensure room for `need` verts (flush mid-batch only between primitives). */
static void ensure_room(uint32_t need) {
    if (s_vbase + s_vcount + need > VK_VBUF_VERTS) {
        flush_geometry();
        if (s_vbase + need > VK_VBUF_VERTS)
            gpu_sync();   /* buffer exhausted: wait idle, cursors recycle to 0 */
    }
}
/* Open / continue an untextured batch with the current blend/mask state; drains
 * the textured batch and any differently-keyed untextured batch first (PS1
 * submission order). */
static void geo_prim_begin(void) {
    flush_cpu_upload();   /* pending CPU writes precede this prim (PS1 order) */
    flush_tex_batch();
    int semi = s_semi_en ? s_semi_mode : -1;
    if (s_vcount > 0 && (semi != s_geo_semi || s_mask_set != s_geo_mask || s_mask_check != s_geo_check))
        flush_geometry();
    if (s_vcount == 0) { s_geo_semi = semi; s_geo_mask = s_mask_set; s_geo_check = s_mask_check; }
}

static void tri3(float ax,float ay,const float ca[3],
                 float bx,float by,const float cb_[3],
                 float cx,float cy,const float cc[3]) {
    if (!s_ready) return;
    ensure_room(3);
    push_vert(ax, ay, ca); push_vert(bx, by, cb_); push_vert(cx, cy, cc);
}
static void quad(float x0,float y0,float x1,float y1,float x2,float y2,float x3,float y3,
                 const float c[3]) {
    /* (x0,y0)-(x1,y1)-(x2,y2)-(x3,y3) as two tris */
    tri3(x0,y0,c, x1,y1,c, x2,y2,c);
    tri3(x0,y0,c, x2,y2,c, x3,y3,c);
}

/* Per-prim render state. Batch keys are compared at draw-append time (the draw
 * funcs flush when they change), so the setters only record state. */
static void vkb_set_semi_transparency(int e, int m) { s_semi_en = e ? 1 : 0; s_semi_mode = m & 3; sw_set_semi_transparency(e, m); }
static void vkb_set_mask_bits(int s, int c) { s_mask_set = s ? 1 : 0; s_mask_check = c ? 1 : 0; sw_set_mask_bits(s, c); }
static void vkb_set_texture_window(uint32_t raw) {
    s_tw_mask_x = (int)(raw & 0x1F);        s_tw_mask_y = (int)((raw >> 5) & 0x1F);
    s_tw_off_x  = (int)((raw >> 10) & 0x1F); s_tw_off_y  = (int)((raw >> 15) & 0x1F);
    sw_set_texture_window(raw);
}
static void vkb_set_color_modulation(int r, int g, int b, int raw) {
    s_mod_r = r; s_mod_g = g; s_mod_b = b; s_mod_raw = raw ? 1 : 0;
    sw_set_color_modulation(r, g, b, raw);
}

/* Sub-pixel / perspective overrides for the next triangle. */
static void vkb_set_precise_triangle(int enabled,
                                     int32_t x0,int32_t y0, int32_t x1,int32_t y1,
                                     int32_t x2,int32_t y2) {
    s_pc_valid = enabled ? 1 : 0;
    if (s_pc_valid) {
        /* 16.16 native VRAM px -> float; the VK pipeline is float end-to-end. */
        s_pc_x[0] = (float)x0 / 65536.0f;  s_pc_y[0] = (float)y0 / 65536.0f;
        s_pc_x[1] = (float)x1 / 65536.0f;  s_pc_y[1] = (float)y1 / 65536.0f;
        s_pc_x[2] = (float)x2 / 65536.0f;  s_pc_y[2] = (float)y2 / 65536.0f;
    }
    sw_set_precise_triangle(enabled, x0, y0, x1, y1, x2, y2);
}
static void vkb_set_perspective_triangle(int enabled, float q0, float q1, float q2) {
    s_pq_valid = (enabled && q0 > 0.0f && q1 > 0.0f && q2 > 0.0f) ? 1 : 0;
    s_pq[0] = q0; s_pq[1] = q1; s_pq[2] = q2;
    /* The corrected-triangle tally lives in the software rasterizer and backs
     * gpu_texture_correction_hits() — the "is this doing anything on this
     * title" counter. Forward so it reads the same on every backend. */
    sw_set_perspective_triangle(enabled, q0, q1, q2);
}
/* The override describes exactly one triangle; drop it once submitted so a
 * later prim can never inherit it. */
static inline void precise_consumed(void) { s_pc_valid = 0; s_pq_valid = 0; }

/* Position a vertex: the sub-pixel value when geometry_correction supplied one
 * for this triangle, else the integer GP0 position. */
#define PCX(i, v) (s_pc_valid ? s_pc_x[i] : (float)(v))
#define PCY(i, v) (s_pc_valid ? s_pc_y[i] : (float)(v))

static void vkb_draw_flat_triangle(int x0,int y0,int x1,int y1,int x2,int y2,uint16_t c){
    geo_prim_begin();
    float col[3]; col555(c, col);
    tri3(PCX(0,x0),PCY(0,y0),col, PCX(1,x1),PCY(1,y1),col, PCX(2,x2),PCY(2,y2),col);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_flat_triangle(x0,y0,x1,y1,x2,y2,c);
        vk_native_draw_end(faithful);
    }
    precise_consumed();
}
static void vkb_draw_gouraud_triangle(int x0,int y0,uint16_t c0,int x1,int y1,uint16_t c1,int x2,int y2,uint16_t c2){
    geo_prim_begin();
    float a[3],b[3],cc[3]; col555(c0,a); col555(c1,b); col555(c2,cc);
    tri3(PCX(0,x0),PCY(0,y0),a, PCX(1,x1),PCY(1,y1),b, PCX(2,x2),PCY(2,y2),cc);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_gouraud_triangle(x0,y0,c0,x1,y1,c1,x2,y2,c2);
        vk_native_draw_end(faithful);
    }
    precise_consumed();
}
/* Full-screen-overlay wide pass (pause gray-filter / load fade): draw a flat
 * rect covering the FULL wide width [0, wide_w) x [y, y+h) directly into the
 * active wide surface (positions already wide-space, u_xoff = 0). Mirrors GL's
 * wide_flat_rect_direct: full wide width (the overlay must dim the revealed
 * margins too) but only the draw-area rows, like SW rt_wide() — a full-height
 * scissor let a rect that canonically clips at a vertical double-buffer band
 * boundary paint the OTHER band's rows. The 6 verts are consumed privately (s_vbase bumped)
 * so they never join a canonical batch. */
static void wide_overlay_rect(int y, int h, uint16_t c, int semi) {
    if (s_wide_cur < 0 || !s_ready) return;
    ensure_room(6);
    float col[3]; col555(c, col);
    uint32_t base = s_vbase + s_vcount;   /* == s_vbase (batches drained) */
    float x0 = 0.0f, x1 = (float)s_wide_w, fy0 = (float)y, fy1 = (float)(y + h);
    push_vert(x0, fy0, col); push_vert(x1, fy0, col); push_vert(x1, fy1, col);
    push_vert(x0, fy0, col); push_vert(x1, fy1, col); push_vert(x0, fy1, col);
    s_vbase += s_vcount; s_vcount = 0;    /* consume privately */
    int blend = (semi < 0) ? 0 : (semi + 1);
    VkCommandBuffer cb = begin_oneshot();
    wide_pass_begin(cb);   /* band scissor: full wide width, draw-area rows */
    bind_masked(cb, 0, 0, blend, s_mask_check, s_mask_set);
    GeoPush gp = { px_shift(), 0.0f, (float)s_wide_w / 2.0f };
    p_vkCmdPushConstants(cb, s_pl_geo, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof gp, &gp);
    VkDeviceSize off = 0;
    p_vkCmdBindVertexBuffers(cb, 0, 1, &s_vbuf, &off);
    p_vkCmdDraw(cb, 6, 1, base, 0);
    p_vkCmdEndRenderPass(cb);
    end_oneshot(cb);
}

static void vkb_draw_flat_rect(int x,int y,int w,int h,uint16_t c){
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_flat_rect(x,y,w,h,c);
        vk_native_draw_end(faithful);
    }
    /* Full-screen 2D overlay under native-wide: the canonical rect must NOT
     * mirror 1:1 (it would cover only the translated 4:3 span) — suppress the
     * batch mirror and emit one full-wide-width rect instead, so the revealed
     * margins are dimmed/faded too. Same detection as GL/SW. */
    int overlay = 0;
    if (s_wide_cur >= 0) {
        int native_w = s_wide_w - 2 * s_wide_offset;
        int lx = x - s_wide_cur_base, rx = x + w - s_wide_cur_base;
        overlay = (native_w > 0 && lx <= 0 && rx >= native_w);
    }
    if (overlay) { flush_tex_batch(); flush_geometry(); }
    geo_prim_begin();
    float col[3]; col555(c, col);
    if (overlay) s_geo_mirror_suppress = 1;
    quad((float)x,(float)y,(float)(x+w),(float)y,(float)(x+w),(float)(y+h),(float)x,(float)(y+h),col);
    if (overlay) {
        int semi = s_semi_en ? s_semi_mode : -1;
        flush_geometry();                  /* canonical only (mirror suppressed) */
        wide_overlay_rect(y, h, c, semi);
    }
}
/* 1px line as a thin quad along the segment. */
static void line_quad(int x0,int y0,int x1,int y1,const float ca[3],const float cb_[3]){
    float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    float len = dx*dx + dy*dy;
    float nx = 0.5f, ny = 0.5f;
    if (len > 0.0001f) { float il = 0.5f / (float)sqrt(len); nx = -dy * il; ny = dx * il; }
    ensure_room(6);
    float ax0 = x0 + nx, ay0 = y0 + ny, bx0 = x0 - nx, by0 = y0 - ny;
    float ax1 = x1 + nx, ay1 = y1 + ny, bx1 = x1 - nx, by1 = y1 - ny;
    tri3(ax0,ay0,ca, ax1,ay1,cb_, bx1,by1,cb_);
    tri3(ax0,ay0,ca, bx1,by1,cb_, bx0,by0,ca);
}
static void vkb_draw_line(int x0,int y0,int x1,int y1,uint16_t c){
    geo_prim_begin();
    float col[3]; col555(c, col); line_quad(x0,y0,x1,y1,col,col);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_line(x0,y0,x1,y1,c);
        vk_native_draw_end(faithful);
    }
}
static void vkb_draw_shaded_line(int x0,int y0,uint16_t c0,int x1,int y1,uint16_t c1){
    geo_prim_begin();
    float a[3],b[3]; col555(c0,a); col555(c1,b); line_quad(x0,y0,x1,y1,a,b);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_shaded_line(x0,y0,c0,x1,y1,c1);
        vk_native_draw_end(faithful);
    }
}

/* ---- textured primitives + VRAM->VRAM copy (Phase 3) ------------------- */
/* Flush the textured batch: two STP-split passes (pass 1 opaque texels, pass 2
 * semi-transparent texels with PS1 blending). Per-prim texture state rode in the
 * vertex; the batch keys (semi/mask/twin/filter) drive the push constants and
 * pipeline. The raw mirror was made coherent at append time (flush_pack_if_sampling). */
static void flush_tex_batch(void) {
    if (s_tcount == 0 || !s_ready) return;
    vk_stats_commit_batch();
    s_perf_cur.tex_flushes++;
    uint32_t base = s_tbase, n = s_tcount;
    s_tbase += n; s_tcount = 0;   /* consumed region stays untouched until gpu_sync */
    int semi = s_tb_semi, blend = (semi < 0) ? 0 : (semi + 1);
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vram_to(cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_geo_pass(cb);
    set_vp_scissor(cb);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pl_tex, 0, 1, &s_ds_tex, 0, NULL);
    VkDeviceSize off = 0;
    p_vkCmdBindVertexBuffers(cb, 0, 1, &s_tbuf, &off);
    TexPush tp = {0};
    tp.shift = px_shift(); tp.xoff = 0.0f; tp.xhalf = 512.0f;
    tp.maskset = s_tb_mask; tp.filter = s_tb_filter;
    tp.twin[0] = s_tb_twin[0]; tp.twin[1] = s_tb_twin[1]; tp.twin[2] = s_tb_twin[2]; tp.twin[3] = s_tb_twin[3];
    if (semi < 0) {
        /* OPAQUE batch: the STP bit does not gate COLOUR (every texel is
         * opaque), so colour draws in ONE ordered pass over all texels —
         * painter's order across the batch is exact — followed by a
         * COLOUR-MASKED pass that only fixes the STENCIL for STP=1 texels.
         * (The old whole-batch STP-split let a behind prim's STP=1 texels
         * paint OVER a front prim's STP=0 colour — the water-sparkle field
         * speckled every hill in the Tomba2 attract demo. Mirrors GL's
         * tex_batch_draw_passes.) */
        bind_masked(cb, 1, 0, 0, s_tb_check, s_tb_mask);
        tp.semipass = 0;
        p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
        p_vkCmdDraw(cb, n, 1, base, 0);
        bind_masked_stencil_only(cb, 1, 0, s_tb_check, 1);
        tp.semipass = 2;
        p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
        p_vkCmdDraw(cb, n, 1, base, 0);
    } else {
        /* SEMI batch: genuine two-pass — STP=0 texels opaque, STP=1 texels
         * blended per the PSX mode. Cross-prim order is kept by isolating
         * semi prims to one per batch (gpu_textured_triangle), so the two
         * passes never straddle overlapping prims. */
        bind_masked(cb, 1, 0, 0, s_tb_check, s_tb_mask);
        tp.semipass = 1;
        p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
        p_vkCmdDraw(cb, n, 1, base, 0);
        bind_masked(cb, 1, 0, blend, s_tb_check, 1);
        tp.semipass = 2;
        p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
        p_vkCmdDraw(cb, n, 1, base, 0);
    }
    p_vkCmdEndRenderPass(cb);
    if (s_wide_cur >= 0) {                 /* native-wide mirror pass (same CB) */
        wide_pass_begin(cb);
        tp.xoff = (float)wide_dx(); tp.xhalf = (float)s_wide_w / 2.0f;
        if (semi < 0) {
            bind_masked(cb, 1, 0, 0, s_tb_check, s_tb_mask);
            tp.semipass = 0;
            p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
            p_vkCmdDraw(cb, n, 1, base, 0);
            bind_masked_stencil_only(cb, 1, 0, s_tb_check, 1);
            tp.semipass = 2;
            p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
            p_vkCmdDraw(cb, n, 1, base, 0);
        } else {
            bind_masked(cb, 1, 0, 0, s_tb_check, s_tb_mask);
            tp.semipass = 1;
            p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
            p_vkCmdDraw(cb, n, 1, base, 0);
            bind_masked(cb, 1, 0, blend, s_tb_check, 1);
            tp.semipass = 2;
            p_vkCmdPushConstants(cb, s_pl_tex, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof tp, &tp);
            p_vkCmdDraw(cb, n, 1, base, 0);
        }
        p_vkCmdEndRenderPass(cb);
    }
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    end_oneshot(cb);
    s_gpu_dirty = 1;
}

/* Shared PS1 uv-sampling model (limits + mirrored-2D compensation) — one
 * implementation for GL/VK/SW, see gpu_uv.h. */
#include "gpu_uv.h"

/* Append a textured triangle to the batch (per-prim state in the vertex; flush
 * first if the batch keys differ or the raw mirror needs packing). col = 3x RGB
 * modulation per vertex; lim = uv bounds (NULL -> derive). */
static void gpu_textured_triangle(const int *xs, const int *ys, const int *us, const int *vs,
                                  const float *col, uint16_t texpage,
                                  uint16_t clut_x, uint16_t clut_y, int rawtex,
                                  int semi, const int *lim) {
    if (!s_ready) return;
    int lim_buf[4];
    int uv_buf[6];
    if (!lim) {
        /* Poly path: exact sampled bounds from the ORIGINAL uvs, then the
         * center-sampling mirror compensation (rect prims arrive with their
         * own precomputed lim and pre-bumped uvs). */
        int *mu = uv_buf, *mv = uv_buf + 3;
        for (int i = 0; i < 3; i++) { mu[i] = us[i]; mv[i] = vs[i]; }
        psx_uv_tri_center_sample(xs, ys, mu, mv, s_pq_valid, lim_buf);
        us = mu; vs = mv;
        lim = lim_buf;
    }
    int base_x = (texpage & 0xF) * 64;
    int base_y = ((texpage >> 4) & 1) * 256;
    int depth  = (texpage >> 7) & 3; if (depth > 2) depth = 2;

    flush_geometry();   /* drain untextured (PS1 order) */
    flush_cpu_upload(); /* uploaded texels/CLUTs must be sampleable + order */
    flush_pack_if_sampling(base_x, base_y, depth, clut_x, clut_y);

    /* HD replacement lookup uses the same native pack query as GL. A cached
     * immutable entry returns its atlas rectangle without decoding again;
     * unsupported/large/not-ready draws leave hd_mode 0 (native VRAM path). */
    GpuHdTextureImage hd = {0};
    uint32_t hd_rx = 0, hd_ry = 0, hd_rw = 0, hd_rh = 0;
    int hd_page = 0;
    int hd_src = 0;   /* 0 native VRAM shader path, 1 atlas page */
    if (s_hd_native_authority) {
        uint32_t window = (uint32_t)(s_tw_mask_x | (s_tw_mask_y << 5) |
                                     (s_tw_off_x << 10) | (s_tw_off_y << 15));
        int acquire_reason = GPU_HD_ACQUIRE_OK;
        s_hdstat.acquire_calls++;
        if (gpu_hd_textures_acquire_vk_draw(texpage, clut_x, clut_y, lim, window,
                                            semi >= 0, &hd, &acquire_reason)) {
            s_hdstat.acquire_ok++;
            if (vk_hd_texture(&hd, &hd_rx, &hd_ry, &hd_rw, &hd_rh, &hd_page)) {
                hd_src = 1;
                gpu_hd_textures_note_applied();
            } else {
                s_hdstat.native_unsupported_tris++;
                hd.alpha_mode = 0; hd_page = 0;
                hd_rx = hd_ry = hd_rw = hd_rh = 0;
            }
        } else {
            s_hdstat.acquire_fail++;
            s_hdstat.native_acquire_fail_tris++;
            vk_stats_note_acquire_fail(acquire_reason);
        }
    } else {
        s_hdstat.authority_off_tris++;
    }

    int twx = s_tw_mask_x, twy = s_tw_mask_y, tox = s_tw_off_x, toy = s_tw_off_y;
    /* A semi-transparent prim must NOT coalesce with its neighbours (its two
     * STP passes would straddle overlapping prims — painter's-order violation;
     * see flush_tex_batch). It drains the open batch and draws alone; the next
     * append flushes it out again. Opaque prims keep batching. */
    int isolate = (semi >= 0);
    if (s_tcount > 0 &&
        (isolate || semi != s_tb_semi || s_mask_set != s_tb_mask || s_mask_check != s_tb_check ||
         s_texfilter != s_tb_filter ||
         twx != s_tb_twin[0] || twy != s_tb_twin[1] || tox != s_tb_twin[2] || toy != s_tb_twin[3]))
        flush_tex_batch();
    if (s_tbase + s_tcount + 3 > VK_TBUF_VERTS) {
        flush_tex_batch();
        if (s_tbase + 3 > VK_TBUF_VERTS)
            gpu_sync();   /* buffer exhausted: wait idle, cursors recycle to 0 */
    }
    if (s_tcount == 0) {
        s_tb_semi = semi; s_tb_mask = s_mask_set; s_tb_check = s_mask_check; s_tb_filter = s_texfilter;
        s_tb_twin[0] = twx; s_tb_twin[1] = twy; s_tb_twin[2] = tox; s_tb_twin[3] = toy;
    }
    int bx0 = xs[0], bx1 = xs[0], by0 = ys[0], by1 = ys[0];
    for (int i = 0; i < 3; i++) {
        float *vp = s_tmap[s_tbase + s_tcount + i].v;
        vp[0] = s_pc_valid ? s_pc_x[i] : (float)xs[i];
        vp[1] = s_pc_valid ? s_pc_y[i] : (float)ys[i];
        vp[2] = (float)us[i];   vp[3] = (float)vs[i];
        vp[4] = col[i*3+0];     vp[5] = col[i*3+1];     vp[6] = col[i*3+2]; vp[7] = 1.0f;
        vp[8]  = (float)base_x;  vp[9]  = (float)base_y;
        vp[10] = (float)clut_x;  vp[11] = (float)clut_y;
        vp[12] = (float)depth;   vp[13] = (float)rawtex;
        vp[14] = (float)lim[0];  vp[15] = (float)lim[1];
        vp[16] = (float)lim[2];  vp[17] = (float)lim[3];
        vp[18] = s_pq_valid ? s_pq[i] : 0.0f;   /* a_q; 0 = affine */
        vp[19] = (float)hd.origin_u; vp[20] = (float)hd.origin_v;
        vp[21] = (float)hd.source_width; vp[22] = (float)hd.source_height;
        vp[23] = (float)(hd.alpha_mode + 16 * hd_page);
        vp[24] = (float)hd_rx; vp[25] = (float)hd_ry;
        vp[26] = (float)hd_rw; vp[27] = (float)hd_rh;
        if (xs[i] < bx0) bx0 = xs[i]; if (xs[i] > bx1) bx1 = xs[i];
        if (ys[i] < by0) by0 = ys[i]; if (ys[i] > by1) by1 = ys[i];
    }
    gpu_hd_textures_release_image(&hd);
    if (hd_src == 1) s_hdstat.pending_atlas_tris++;
    else s_hdstat.pending_native_tris++;
    s_tcount += 3;
    /* A sub-pixel-corrected vertex lies in [int, int+1) of the integer position
     * it was rounded from, so widen the readback rect by one pixel. */
    if (s_pc_valid) { bx1 += 1; by1 += 1; }
    /* mark dirty for later readback/pack (clamped to draw area) */
    if (bx0 < s_da_x1) bx0 = s_da_x1; if (by0 < s_da_y1) by0 = s_da_y1;
    if (bx1 > s_da_x2) bx1 = s_da_x2; if (by1 > s_da_y2) by1 = s_da_y2;
    rect_add(&s_pack_dirty, bx0, by0, bx1, by1);
    s_gpu_dirty = 1;
}

static void gpu_textured_rect(int x,int y,int w,int h, int u0,int v0,int u1,int v1,
                              uint16_t clut_x,uint16_t clut_y,uint16_t tp,int semi) {
    if (w <= 0 || h <= 0) return;
    float mr = s_mod_r/255.0f, mg = s_mod_g/255.0f, mb = s_mod_b/255.0f;
    float col[9] = { mr,mg,mb, mr,mg,mb, mr,mg,mb };
    /* Mirrored quads arrive here as scaled rects with u0>u1 / v0>v1 (see
     * the GL backend): exact bounds from the original corners, then the
     * mirror bump (gpu_uv.h). */
    int lim[4];
    psx_uv_rect_limits(u0, v0, u1, v1, lim);
    psx_uv_rect_mirror_offset(&u0, &v0, &u1, &v1);
    int xs1[3]={x, x+w, x},    ys1[3]={y, y, y+h};
    int us1[3]={u0,u1,u0},     vs1[3]={v0,v0,v1};
    gpu_textured_triangle(xs1,ys1,us1,vs1,col,tp,clut_x,clut_y,s_mod_raw,semi,lim);
    int xs2[3]={x+w, x, x+w},  ys2[3]={y, y+h, y+h};
    int us2[3]={u1,u0,u1},     vs2[3]={v0,v1,v1};
    gpu_textured_triangle(xs2,ys2,us2,vs2,col,tp,clut_x,clut_y,s_mod_raw,semi,lim);
}

static void vkb_draw_textured_triangle(int x0,int y0,int u0,int v0,int x1,int y1,int u1,int v1,
                                       int x2,int y2,int u2,int v2,uint16_t cx,uint16_t cy,uint16_t tp){
    int xs[3]={x0,x1,x2}, ys[3]={y0,y1,y2}, us[3]={u0,u1,u2}, vs[3]={v0,v1,v2};
    float mr=s_mod_r/255.0f, mg=s_mod_g/255.0f, mb=s_mod_b/255.0f;
    float col[9]={mr,mg,mb, mr,mg,mb, mr,mg,mb};
    gpu_textured_triangle(xs,ys,us,vs,col,tp,cx,cy,s_mod_raw, s_semi_en?s_semi_mode:-1, NULL);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_textured_triangle(x0,y0,u0,v0,x1,y1,u1,v1,x2,y2,u2,v2,cx,cy,tp);
        vk_native_draw_end(faithful);
    }
    precise_consumed();
}
static void vkb_draw_shaded_textured_triangle(int x0,int y0,int u0,int v0,uint32_t c0,
                                              int x1,int y1,int u1,int v1,uint32_t c1,
                                              int x2,int y2,int u2,int v2,uint32_t c2,
                                              uint16_t cx,uint16_t cy,uint16_t tp,int raw){
    int xs[3]={x0,x1,x2}, ys[3]={y0,y1,y2}, us[3]={u0,u1,u2}, vs[3]={v0,v1,v2};
    /* shaded-textured: per-vertex 24-bit colour modulates the texel (PS1 *2). */
    float col[9];
    col888(c0, &col[0]); col888(c1, &col[3]); col888(c2, &col[6]);
    gpu_textured_triangle(xs,ys,us,vs,col,tp,cx,cy,raw, s_semi_en?s_semi_mode:-1, NULL);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_shaded_textured_triangle(x0,y0,u0,v0,c0,x1,y1,u1,v1,c1,x2,y2,u2,v2,c2,cx,cy,tp,raw);
        vk_native_draw_end(faithful);
    }
    precise_consumed();
}
static void vkb_draw_textured_rect(int x,int y,int w,int h,int u,int v,uint16_t cx,uint16_t cy,uint16_t tp){
    gpu_textured_rect(x,y,w,h, u,v, u+w,v+h, cx,cy,tp, s_semi_en?s_semi_mode:-1);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_textured_rect(x,y,w,h,u,v,cx,cy,tp);
        vk_native_draw_end(faithful);
    }
}
static void vkb_draw_textured_rect_scaled(int x,int y,int w,int h,int u0,int v0,int u1,int v1,uint16_t cx,uint16_t cy,uint16_t tp){
    gpu_textured_rect(x,y,w,h, u0,v0, u1,v1, cx,cy,tp, s_semi_en?s_semi_mode:-1);
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_draw_textured_rect_scaled(x,y,w,h,u0,v0,u1,v1,cx,cy,tp);
        vk_native_draw_end(faithful);
    }
}

/* VRAM->VRAM copy: blit the source hr region to scratch (resolves overlap),
 * then blit scratch -> dest with STP/mask split. Mirrors the GL backend. */
static void vkb_copy_rect(int sx,int sy,int dx,int dy,int w,int h){
    if (!s_ctx_ok || w <= 0 || h <= 0) return;
    if (s_hd_native_authority) {
        int faithful = vk_native_draw_begin();
        sw_copy_rect(sx,sy,dx,dy,w,h);
        vk_native_draw_end(faithful);
    }
    flush_cpu_upload();   /* the copy source may include pending CPU writes */
    flush_tex_batch(); flush_geometry();
    if (sx + w > VRAM_W) w = VRAM_W - sx;
    if (dx + w > VRAM_W) w = VRAM_W - dx;
    if (sy + h > VRAM_H) h = VRAM_H - sy;
    if (dy + h > VRAM_H) h = VRAM_H - dy;
    if (w <= 0 || h <= 0) return;
    s_perf_cur.copy_rects++;
    int S = s_scale;

    /* stage 1: copy source hr region into scratch at the same coords */
    VkCommandBuffer cb = begin_oneshot();
    vram_to(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    img_to(cb, s_scratch_img, &s_scratch_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy ic = {0};
    ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ic.srcSubresource.layerCount = 1;
    ic.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ic.dstSubresource.layerCount = 1;
    ic.srcOffset.x = sx * S; ic.srcOffset.y = sy * S;
    ic.dstOffset.x = sx * S; ic.dstOffset.y = sy * S;
    ic.extent.width = w * S; ic.extent.height = h * S; ic.extent.depth = 1;
    p_vkCmdCopyImage(cb, s_vram_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     s_scratch_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    end_oneshot(cb);

    /* stage 2: blit scratch -> dest (hr-res source: src_div=1, offset (sx-dx)*S). */
    blit_region(dx, dy, w, h, s_scratch_view, s_scratch_img, &s_scratch_layout,
                1, (sx - dx) * S, (sy - dy) * S, 0, 1);

    if (s_vram && !s_hd_native_authority) {   /* keep CPU mirror coherent for non-GPU readers */
        for (int row = 0; row < h; row++)
            for (int col = 0; col < w; col++)
                s_vram[(dy + row) * VRAM_W + (dx + col)] = s_vram[(sy + row) * VRAM_W + (sx + col)];
    }
}

/* ---- native-wide vtable entry points ------------------------------------ */
/* Enable native-wide with a wide width + centering offset (native px), or
 * disable (wide_w <= 0). No-ops when nothing changed (gpu.c calls this on
 * every draw-area set via ws_nw_sync_target — Part-A lesson: the wide entry
 * points sit inside guest emulation, keep the common path free). */
static void vkb_wide_set_view(int enabled, int shift, int pad_left, int pad_right) {
    if (!enabled) shift = pad_left = pad_right = 0;
    if (view_enabled == enabled && view_shift == shift &&
        view_pad_left == pad_left && view_pad_right == pad_right) return;
    flush_tex_batch(); flush_geometry();
    view_enabled = enabled;
    view_shift = shift;
    view_pad_left = pad_left;
    view_pad_right = pad_right;
}

static void vkb_wide_configure(int wide_w, int offset) {
    if (!s_ready) return;
    if (wide_w == s_wide_w && offset == s_wide_offset) return;
    flush_tex_batch(); flush_geometry();
    if (wide_w <= 0) { wide_free_all(); s_wide_w = 0; s_wide_offset = 0; return; }
    if (wide_w != s_wide_w) wide_free_all();
    s_wide_w = wide_w;
    s_wide_offset = offset;
}

/* Select the wide surface to mirror into for the back buffer at base_x. */
static void vkb_wide_set_target(int base_x) {
    if (!s_ready) { s_wide_cur = -1; return; }
    if (s_wide_cur >= 0 && s_wide_base[s_wide_cur] == base_x) { s_wide_cur_base = base_x; return; }
    flush_tex_batch(); flush_geometry();   /* drain into the OLD target first */
    s_wide_cur = wide_surf_for(base_x);
    s_wide_cur_base = base_x;
}

/* Stop mirroring (offscreen draws that don't target a framebuffer). */
static void vkb_wide_disable_target(void) {
    if (s_wide_cur < 0) return;
    flush_tex_batch(); flush_geometry();
    s_wide_cur = -1;
}

/* Mirror a framebuffer clear: fill the full wide width over [y, y+h) of the
 * surface for base_x (revealed margins stay clean). Stencil clears to bit15,
 * like the canonical fill path. */
static void vkb_wide_clear(int base_x, int y, int h, uint16_t color) {
    if (!s_ready || s_wide_w <= 0) return;
    flush_tex_batch(); flush_geometry();
    int i = wide_surf_for(base_x);
    if (i < 0) return;
    s_perf_cur.wide_clears++;
    int S = s_scale, H = VRAM_H * S;
    int y0 = y * S, y1 = (y + h) * S;
    if (y0 < 0) y0 = 0;
    if (y1 > H) y1 = H;
    if (y1 <= y0) return;
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    color_self_barrier(cb, s_wide_img[i]);
    VkRenderPassBeginInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rp.renderPass = s_rpass; rp.framebuffer = s_wide_fb[i];
    rp.renderArea.extent.width = (uint32_t)(s_wide_w * S);
    rp.renderArea.extent.height = (uint32_t)H;
    p_vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment ca[2] = {0};
    ca[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ca[0].colorAttachment = 0;
    ca[0].clearValue.color.float32[0] = (float)((color)       & 0x1F) / 31.0f;
    ca[0].clearValue.color.float32[1] = (float)((color >> 5)  & 0x1F) / 31.0f;
    ca[0].clearValue.color.float32[2] = (float)((color >> 10) & 0x1F) / 31.0f;
    ca[0].clearValue.color.float32[3] = (color >> 15) & 1 ? 1.0f : 0.0f;
    ca[1].aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    ca[1].clearValue.depthStencil.depth = 0.0f;
    ca[1].clearValue.depthStencil.stencil = (color >> 15) & 1;
    VkClearRect cr = { { { 0, y0 }, { (uint32_t)(s_wide_w * S), (uint32_t)(y1 - y0) } }, 0, 1 };
    p_vkCmdClearAttachments(cb, 2, ca, 1, &cr);
    p_vkCmdEndRenderPass(cb);
    end_oneshot(cb);
}

/* Clear only the two synthetic reveal strips, leaving the guest-owned centre
 * intact. Mirrors the software/OpenGL opt-in transition cleanup. */
static void vkb_wide_clear_margins(int base_x, int y, int h, uint16_t color, int sides) {
    if (!s_ready || s_wide_w <= 0 || s_wide_offset <= 0) return;
    flush_tex_batch(); flush_geometry();
    int i = wide_surf_for(base_x);
    if (i < 0) return;
    s_perf_cur.wide_clears++;
    int S = s_scale, H = VRAM_H * S;
    int W = s_wide_w * S, margin = s_wide_offset * S;
    int y0 = y * S, y1 = (y + h) * S;
    if (y0 < 0) y0 = 0;
    if (y1 > H) y1 = H;
    if (y1 <= y0 || margin * 2 >= W) return;
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    color_self_barrier(cb, s_wide_img[i]);
    VkRenderPassBeginInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rp.renderPass = s_rpass; rp.framebuffer = s_wide_fb[i];
    rp.renderArea.extent.width = (uint32_t)W;
    rp.renderArea.extent.height = (uint32_t)H;
    p_vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment ca[2] = {0};
    ca[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ca[0].colorAttachment = 0;
    ca[0].clearValue.color.float32[0] = (float)((color)       & 0x1F) / 31.0f;
    ca[0].clearValue.color.float32[1] = (float)((color >> 5)  & 0x1F) / 31.0f;
    ca[0].clearValue.color.float32[2] = (float)((color >> 10) & 0x1F) / 31.0f;
    ca[0].clearValue.color.float32[3] = (color >> 15) & 1 ? 1.0f : 0.0f;
    ca[1].aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    ca[1].clearValue.depthStencil.depth = 0.0f;
    ca[1].clearValue.depthStencil.stencil = (color >> 15) & 1;
    VkClearRect cr[2];
    uint32_t ncr = 0;
    if (sides & 1)
        cr[ncr++] = (VkClearRect){ { { 0, y0 }, { (uint32_t)margin, (uint32_t)(y1 - y0) } }, 0, 1 };
    if (sides & 2)
        cr[ncr++] = (VkClearRect){ { { W - margin, y0 }, { (uint32_t)margin, (uint32_t)(y1 - y0) } }, 0, 1 };
    if (ncr) p_vkCmdClearAttachments(cb, 2, ca, ncr, cr);
    p_vkCmdEndRenderPass(cb);
    end_oneshot(cb);
}

/* Present source (CPU): read the wide surface band for the displayed buffer
 * into an ARGB8888 buffer, byte-compatible with sw_render_wide_display — used
 * by the shared CPU present fallback and the ws debug dump. The GPU-direct
 * vk_renderer_present_wide is the per-frame path; this readback is cold. */
static int vkb_render_wide_display(uint32_t *out, int pitch, int base_x,
                                   int disp_y, int disp_h) {
    if (!s_ready || s_wide_w <= 0) return 0;
    int i = -1;
    for (int k = 0; k < VK_WIDE_MAX_SURF; k++)
        if (s_wide_img[k] && s_wide_base[k] == base_x) { i = k; break; }
    if (i < 0) return 0;
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    int S = s_scale, W = s_wide_w * S, H = VRAM_H * S;
    int out_h = disp_h * S, ry0 = disp_y * S;
    if (ry0 < 0) ry0 = 0;
    if (ry0 + out_h > H) out_h = H - ry0;
    if (out_h <= 0) return 0;
    VkBuffer buf; VkDeviceMemory mem; void *map;
    if (!make_staging((VkDeviceSize)W * out_h * 4, &buf, &mem, &map)) return 0;
    VkCommandBuffer cb = begin_oneshot();
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy rc = {0};
    rc.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    rc.imageSubresource.layerCount = 1;
    rc.imageOffset.y = ry0;
    rc.imageExtent.width = (uint32_t)W; rc.imageExtent.height = (uint32_t)out_h;
    rc.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, s_wide_img[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &rc);
    img_to(cb, s_wide_img[i], &s_wide_layout[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    end_oneshot(cb);
    gpu_sync();   /* readback must be complete before the CPU reads it */
    const uint8_t *src = (const uint8_t *)map;
    int count = 0;
    for (int row = 0; row < out_h; row++) {
        uint32_t *dst = (uint32_t *)((uint8_t *)out + (size_t)row * pitch);
        const uint8_t *s8 = src + (size_t)row * W * 4;
        for (int col = 0; col < W; col++) {   /* RGBA8 -> 0xAARRGGBB, alpha forced */
            dst[col] = 0xFF000000u | ((uint32_t)s8[col * 4 + 0] << 16)
                     | ((uint32_t)s8[col * 4 + 1] << 8) | s8[col * 4 + 2];
            count++;
        }
    }
    free_staging(buf, mem);
    return count;
}

static const GpuRenderBackend VK_BACKEND = {
    .name                          = "vulkan",
    .init                          = vkb_init,
    .set_scale                     = vkb_set_scale,
    .scale                         = vkb_scale,
    .set_texture_filter            = vkb_set_texture_filter,
    .texture_filter                = vkb_texture_filter,
    .set_semi_transparency         = vkb_set_semi_transparency,
    .set_mask_bits                 = vkb_set_mask_bits,
    .set_texture_window            = vkb_set_texture_window,
    .set_color_modulation          = vkb_set_color_modulation,
    .set_precise_triangle          = vkb_set_precise_triangle,
    .set_perspective_triangle      = vkb_set_perspective_triangle,
    .fill_rect                     = vkb_fill_rect,
    .copy_rect                     = vkb_copy_rect,
    .draw_flat_triangle            = vkb_draw_flat_triangle,
    .draw_gouraud_triangle         = vkb_draw_gouraud_triangle,
    .draw_textured_triangle        = vkb_draw_textured_triangle,
    .draw_shaded_textured_triangle = vkb_draw_shaded_textured_triangle,
    .draw_flat_rect                = vkb_draw_flat_rect,
    .draw_textured_rect            = vkb_draw_textured_rect,
    .draw_textured_rect_scaled     = vkb_draw_textured_rect_scaled,
    .draw_line                     = vkb_draw_line,
    .draw_shaded_line              = vkb_draw_shaded_line,
    .render_display                = vkb_render_display,
    .render_display_hires          = vkb_render_display_hires,
    .vram_write                    = vkb_vram_write,
    .vram_read                     = vkb_vram_read,
    .vram_transfer_in              = vkb_vram_transfer_in,
    .vram_transfer_out             = vkb_vram_transfer_out,
    .set_draw_area                 = vkb_set_draw_area,
    .get_draw_area                 = vkb_get_draw_area,
    .set_draw_offset               = vkb_set_draw_offset,
    .wide_configure                = vkb_wide_configure,
    .wide_set_view = vkb_wide_set_view,
    .wide_set_target               = vkb_wide_set_target,
    .wide_disable_target           = vkb_wide_disable_target,
    .wide_clear                    = vkb_wide_clear,
    .wide_clear_margins            = vkb_wide_clear_margins,
    .render_wide_display           = vkb_render_wide_display,
};

/* Returned unconditionally (like gl_backend_get): the table is selected before
 * the context exists; vk_renderer_init_context creates the device, and on
 * failure main.cpp switches the facade back to software. */
const GpuRenderBackend *vk_backend_get(void) { return &VK_BACKEND; }

#endif /* PSX_HAVE_VULKAN */
