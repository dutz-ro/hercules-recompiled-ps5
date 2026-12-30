/* Vulkan/RADV support for the PS5 SDL3 shim.
 * RADV is linked into the title; VK_KHR_display presents through VideoOut.
 * Surface creation follows Longshot Oberon's host/ps5/hos_sdl_ps5.c. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);

bool SDLCALL SDL_Vulkan_LoadLibrary(const char *path)
{
    (void)path;
    static bool logged;
    if (!logged) {
        logged = true;
        PS5_LOG("Vulkan: using statically linked PS5 RADV");
        herc_tel_event("renderer_vulkan", "step=load_library ok=1 icd=static_radv");
    }
    return true;
}
void SDLCALL SDL_Vulkan_UnloadLibrary(void) { }

SDL_FunctionPointer SDLCALL SDL_Vulkan_GetVkGetInstanceProcAddr(void)
{
    return (SDL_FunctionPointer)vk_icdGetInstanceProcAddr;
}

const char * const * SDLCALL SDL_Vulkan_GetInstanceExtensions(Uint32 *count)
{
    static const char *const extensions[] = { "VK_KHR_surface", "VK_KHR_display" };
    if (count) *count = 2;
    return extensions;
}

bool SDLCALL SDL_Vulkan_CreateSurface(SDL_Window *w, void *instance_v, void *alloc, Uint64 *surface_out)
{
    (void)w; (void)alloc;
    VkInstance instance = (VkInstance)instance_v;
    if (!instance || !surface_out) return SDL_SetError("Vulkan surface: invalid arguments");
#define VK_GET(name) PFN_##name name = (PFN_##name)vk_icdGetInstanceProcAddr(instance, #name)
    VK_GET(vkEnumeratePhysicalDevices);
    VK_GET(vkGetPhysicalDeviceDisplayPropertiesKHR);
    VK_GET(vkGetDisplayModePropertiesKHR);
    VK_GET(vkCreateDisplayPlaneSurfaceKHR);
#undef VK_GET
    if (!vkEnumeratePhysicalDevices || !vkGetPhysicalDeviceDisplayPropertiesKHR ||
        !vkGetDisplayModePropertiesKHR || !vkCreateDisplayPlaneSurfaceKHR) {
        herc_tel_event("renderer_vulkan", "step=create_surface ok=0 err=missing_display_entrypoints");
        return SDL_SetError("Vulkan: VK_KHR_display entry points are missing");
    }

    uint32_t n = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    if (vkEnumeratePhysicalDevices(instance, &n, &gpu) != VK_SUCCESS || !n) {
        herc_tel_event("renderer_vulkan", "step=create_surface ok=0 err=no_physical_device");
        return SDL_SetError("Vulkan: no physical device");
    }
    VkDisplayPropertiesKHR display;
    n = 1;
    if (vkGetPhysicalDeviceDisplayPropertiesKHR(gpu, &n, &display) != VK_SUCCESS || !n) {
        herc_tel_event("renderer_vulkan", "step=create_surface ok=0 err=no_display");
        return SDL_SetError("Vulkan: no PS5 display");
    }
    VkDisplayModePropertiesKHR modes[32];
    n = 32;
    if (vkGetDisplayModePropertiesKHR(gpu, display.display, &n, modes) != VK_SUCCESS || !n) {
        herc_tel_event("renderer_vulkan", "step=create_surface ok=0 err=no_display_modes");
        return SDL_SetError("Vulkan: no display modes");
    }
    if (n > 32) n = 32;
    int pick = -1;
    for (uint32_t i = 0; i < n; i++) {
        const VkDisplayModeParametersKHR *p = &modes[i].parameters;
        PS5_LOG("Vulkan display mode %ux%u @ %u mHz", p->visibleRegion.width,
                p->visibleRegion.height, p->refreshRate);
        if (p->visibleRegion.width != 1920 || p->visibleRegion.height != 1080) continue;
        /* Prefer the ordinary ~60 Hz mode for the PAL wall-clock pacer. */
        if (pick < 0 || (p->refreshRate < 61000 && modes[pick].parameters.refreshRate >= 61000))
            pick = (int)i;
    }
    if (pick < 0) pick = 0; /* largest/fastest advertised fallback */
    const VkDisplayModeParametersKHR *p = &modes[pick].parameters;
    VkDisplaySurfaceCreateInfoKHR ci = { VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR };
    ci.displayMode = modes[pick].displayMode;
    ci.planeIndex = 0;
    ci.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    ci.globalAlpha = 1.0f;
    ci.imageExtent = p->visibleRegion;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkResult vr = vkCreateDisplayPlaneSurfaceKHR(instance, &ci, NULL, &surface);
    if (vr != VK_SUCCESS) {
        herc_tel_event("renderer_vulkan", "step=create_surface ok=0 err=create_display_plane vr=%d", (int)vr);
        return SDL_SetError("vkCreateDisplayPlaneSurfaceKHR failed: %d", (int)vr);
    }
    *surface_out = (Uint64)surface;
    if (w) {
        w->draw_w = (int)p->visibleRegion.width;
        w->draw_h = (int)p->visibleRegion.height;
        w->w = w->draw_w; w->h = w->draw_h;
    }
    PS5_LOG("Vulkan display %ux%u @ %u mHz: surface ready",
            p->visibleRegion.width, p->visibleRegion.height, p->refreshRate);
    herc_tel_event("renderer_vulkan",
                   "step=create_surface ok=1 w=%u h=%u refresh_mhz=%u modes=%u pick=%d",
                   p->visibleRegion.width, p->visibleRegion.height,
                   p->refreshRate, n, pick);
    sceSystemServiceHideSplashScreen();
    return true;
}

void SDLCALL SDL_Vulkan_DestroySurface(void *instance_v, Uint64 surface, void *alloc)
{
    (void)alloc;
    VkInstance instance = (VkInstance)instance_v;
    if (!instance || !surface) return;
    PFN_vkDestroySurfaceKHR destroy = (PFN_vkDestroySurfaceKHR)
        vk_icdGetInstanceProcAddr(instance, "vkDestroySurfaceKHR");
    if (destroy) destroy(instance, (VkSurfaceKHR)surface, NULL);
}

bool SDLCALL SDL_Vulkan_GetDrawableSize(SDL_Window *w, int *width, int *height)
{
    if (!w) return false;
    if (width) *width = w->draw_w > 0 ? w->draw_w : 1920;
    if (height) *height = w->draw_h > 0 ? w->draw_h : 1080;
    return true;
}

bool SDLCALL SDL_Vulkan_GetPresentationSupport(void *instance, void *phys, Uint32 idx)
{
    (void)instance; (void)phys; (void)idx;
    return true; /* the single PS5 display queue is graphics+present */
}
