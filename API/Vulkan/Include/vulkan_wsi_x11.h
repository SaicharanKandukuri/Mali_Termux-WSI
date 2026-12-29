#ifndef VULKAN_WSI_X11_H
#define VULKAN_WSI_X11_H

/* Env vars (Debug & Override):
     VULKAN_DEBUG=1             enables verbose informational logging
     VULKAN_CPU=1               forces CPU copy mode
     VULKAN_SYNC=1              synchronous zero-copy (no presentation thread)
     VULKAN_NOVSYNC=1           ignores requested present mode: always presents ASYNC (like IMMEDIATE)
     VULKAN_DMABUF=1            zero-copy using "system" dma-buf heap (libdmabufheap.so), without AHB
     VULKAN_DMABUF=name         same, using another heap (e.g. system-uncached)
     VULKAN_NOSHM=1             disables MIT-SHM for CPU copy
     VULKAN_HEADLESS_DUMP=dir   dumps rendered frames as PPM files in headless mode               */

#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif

#ifndef _WIN32
#ifndef VK_USE_PLATFORM_XCB_KHR
#define VK_USE_PLATFORM_XCB_KHR
#endif

#ifndef VK_USE_PLATFORM_WAYLAND_KHR
#define VK_USE_PLATFORM_WAYLAND_KHR
#endif
#else
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

#ifdef WSI_XLIB
#define VK_USE_PLATFORM_XLIB_KHR
#include <X11/Xlib.h>
#include <X11/Xlib-xcb.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#ifndef _WIN32
#include <xcb/xcb.h>
#include <xcb/dri3.h>
#include <xcb/present.h>
#include <xcb/shm.h>
#include <wayland-client.h>
#include "linux-dmabuf-client.h"
#define WSI_DRM_XRGB8888 0x34325258u
#include <sys/mman.h>
#include <sys/syscall.h>
#include <android/hardware_buffer.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <dirent.h>
#include <strings.h>
#else
#ifdef _MSC_VER
#define strcasecmp _stricmp
#define strtok_r   strtok_s
#endif
#endif
#include <vulkan/vk_layer.h>
#include <stddef.h>
#ifndef WSI_NO_BC
#include "vk_desktop_texture_c.h"
#else
#define vkdtc_available() 0
#define vkdtc_patch_features(f) ((void)(f))
#endif

#ifdef _WIN32
#include "mali_loader_stub.h"
#else
#include "mali_loader.h"
#endif

#ifndef shim_dlclose
#define shim_dlclose dlclose
#endif

#define WSI_MAX_IMG 8

#ifndef AHARDWAREBUFFER_FORMAT_B8G8R8A8_UNORM
#define AHARDWAREBUFFER_FORMAT_B8G8R8A8_UNORM 5
#endif

static const char* const wsi_dev_exts[] = {
    "VK_ANDROID_external_memory_android_hardware_buffer", "VK_KHR_external_memory",
    "VK_KHR_dedicated_allocation", "VK_KHR_get_memory_requirements2",
    "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_maintenance1", "VK_KHR_bind_memory2",
    "VK_EXT_queue_family_foreign", "VK_KHR_image_format_list",
    "VK_KHR_external_semaphore", "VK_KHR_external_semaphore_fd",
    "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf" };
#define WSI_N_DEV_EXTS (sizeof wsi_dev_exts / sizeof *wsi_dev_exts)

static inline int wsi_dbg_enabled(void) {
    static int v = -1;
    if (v < 0) v = (getenv("VULKAN_DEBUG") != NULL || getenv("VULKAN_LAYER_DEBUG") != NULL) ? 1 : 0;
    return v;
}

static mali_ctx*                        g_c;
static PFN_vkGetInstanceProcAddr        g_real_gipa;
static PFN_vkGetDeviceProcAddr          g_real_gdpa;
static VkPhysicalDeviceMemoryProperties g_mp;
static int                              g_zc_ok;

#ifndef _WIN32
xcb_special_event_t *xcb_register_for_special_event(xcb_connection_t *c,
                                                    uint8_t extension_major_opcode,
                                                    uint32_t stamp,
                                                    uint32_t *gcontext);

typedef struct { int version, numFds, numInts; int data[]; } wsi_nh_t;
static struct {
    int  (*alloc)(const AHardwareBuffer_Desc*, AHardwareBuffer**);
    void (*release)(AHardwareBuffer*);
    void (*describe)(const AHardwareBuffer*, AHardwareBuffer_Desc*);
    const wsi_nh_t* (*nh)(const AHardwareBuffer*);
} g_ahb;
#endif

static struct {
    PFN_vkCreateImage CreateImage;
    PFN_vkDestroyImage DestroyImage;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkGetImageSubresourceLayout GetImageSubresourceLayout;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkCreateBuffer CreateBuffer;
    PFN_vkDestroyBuffer DestroyBuffer;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkInvalidateMappedMemoryRanges InvalidateMappedMemoryRanges;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkCreateFence CreateFence;
    PFN_vkDestroyFence DestroyFence;
    PFN_vkResetFences ResetFences;
    PFN_vkWaitForFences WaitForFences;
    PFN_vkCreateSemaphore CreateSemaphore;
    PFN_vkDestroySemaphore DestroySemaphore;
    PFN_vkGetSemaphoreFdKHR GetSemaphoreFdKHR;
    PFN_vkGetMemoryFdPropertiesKHR GetMemoryFdPropertiesKHR;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkDeviceWaitIdle DeviceWaitIdle;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID GetAndroidHardwareBufferPropertiesANDROID;
} w;

#ifndef _WIN32
static struct {
    void*       (*create)(void);
    int         (*alloc)(void*, const char*, size_t, unsigned, size_t);
    int         (*alloc_sys)(void*, int, size_t, unsigned, size_t);
    bool        (*check_ion)(void*);
    int         (*map_ion)(void*, const char*, const char*, unsigned, unsigned, unsigned);
    void*       a;
    const char* heap;
    int         on;
} g_dh;
#endif

#define WSI_SURF_MAGIC 0x57534958u

typedef enum { WSI_XCB = 0, WSI_HEADLESS = 1, WSI_WAYLAND = 2, WSI_WIN32 = 3, WSI_DISPLAY = 4 } wsi_kind;

typedef struct {
    uint32_t          magic;
    wsi_kind          kind;
#ifndef _WIN32
    xcb_connection_t* conn;
    xcb_window_t      win;
    xcb_gcontext_t    gc;
    struct wl_display*          wl_dpy;
    struct wl_surface*          wl_surf;
    struct wl_surface*          wl_sw;
    struct wl_event_queue*      wl_q;
    struct wl_registry*         wl_reg;
    struct wl_shm*              shm;
    struct zwp_linux_dmabuf_v1* dmabuf;
    struct zwp_linux_dmabuf_feedback_v1* feedback;
    uint32_t  dmabuf_ver;
    int       dmabuf_ok, have_linear, feedback_done;
    uint32_t  disp_w, disp_h;
    uint32_t  mod_hi, mod_lo;
    struct wl_callback*         frame_cb;
    int       frame_pending;
#else
    HINSTANCE hinst;
    HWND      hwnd;
#endif
} wsi_surface;

#ifndef _WIN32
static void wsi_wl_surface_free(wsi_surface* s);
#endif

static wsi_surface* wsi_surf(VkSurfaceKHR h) {
    wsi_surface* s = (wsi_surface*)(uintptr_t)h;
    if (!s || s->magic != WSI_SURF_MAGIC) {
        fprintf(stderr, "vulkan_error:: unknown surface (not created by us)\n");
        return NULL;
    }
    return s;
}

#ifndef _WIN32
typedef struct { void* s; uint32_t idx; } wsi_wl_bd;
#endif

typedef struct {
    VkDevice        dev;
    wsi_surface*    surf;
    VkFormat        fmt;
    VkExtent2D      ext;
    uint32_t        n, next;
    int             zc, coherent;
    VkImage         img[WSI_MAX_IMG];
    VkDeviceMemory  imem[WSI_MAX_IMG];
#ifndef _WIN32
    AHardwareBuffer* ahb[WSI_MAX_IMG];
    xcb_pixmap_t    pm[WSI_MAX_IMG];
#endif
    VkBuffer        buf[WSI_MAX_IMG];
    VkDeviceMemory  bmem[WSI_MAX_IMG];
    uint8_t*        map[WSI_MAX_IMG];
    VkCommandBuffer cmd[WSI_MAX_IMG];
    VkCommandPool   pool;
    VkFence         fence;
#ifndef _WIN32
    xcb_shm_seg_t   shm_seg;
    uint8_t*        shm_ptr;
    size_t          shm_size;
    int             async, quit;
    pthread_t       th;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    int             state[WSI_MAX_IMG];
    uint32_t        q[WSI_MAX_IMG], qh, qn;
    VkSemaphore     isemaphore[WSI_MAX_IMG];
    int             sfd[WSI_MAX_IMG];
    int             wfd;
    int             gck_pending;
    xcb_get_geometry_cookie_t gck;
    uint64_t        gck_t;
#endif
    VkPresentModeKHR mode;
    VkExtent2D      base;
    int             stale;
    uint32_t        dump_n;
#ifndef _WIN32
    struct wl_buffer* wl_buf[WSI_MAX_IMG];
    wsi_wl_bd       wl_bd[WSI_MAX_IMG];
    int             wl_state[WSI_MAX_IMG];
    uint8_t*        wl_map;
    size_t          wl_map_size, wl_bsize;
#endif
} wsi_swapchain;

#define WSI_H2P(h) ((void*)(uintptr_t)(h))
#ifndef _WIN32
#define WSI_HAS_BUF(s, i) ((s)->pm[i] || (s)->wl_buf[i])
static void wsi_wl_release(wsi_swapchain* s);
#endif

static VkResult VKAPI_CALL wsi_GetPDSurfaceSupportKHR(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32*);

static uint32_t wsi_find_mem(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (g_mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return UINT32_MAX;
}

static PFN_vkVoidFunction VKAPI_CALL wsi_core_gipa(VkInstance i, const char* n);
static PFN_vkVoidFunction VKAPI_CALL wsi_core_gdpa(VkDevice d, const char* n);

static PFN_vkGetDeviceProcAddr wsi_real_gdpa_get(void) {
    if (!g_real_gdpa && g_c && g_c->inst && g_real_gipa)
        g_real_gdpa = (PFN_vkGetDeviceProcAddr)g_real_gipa(g_c->inst, "vkGetDeviceProcAddr");
    return g_real_gdpa;
}

static const char* const wsi_feat_names[] = {
    "robustBufferAccess","fullDrawIndexUint32","imageCubeArray","independentBlend",
    "geometryShader","tessellationShader","sampleRateShading","dualSrcBlend","logicOp",
    "multiDrawIndirect","drawIndirectFirstInstance","depthClamp","depthBiasClamp",
    "fillModeNonSolid","depthBounds","wideLines","largePoints","alphaToOne","multiViewport",
    "samplerAnisotropy","textureCompressionETC2","textureCompressionASTC_LDR",
    "textureCompressionBC","occlusionQueryPrecise","pipelineStatisticsQuery",
    "vertexPipelineStoresAndAtomics","fragmentStoresAndAtomics",
    "shaderTessellationAndGeometryPointSize","shaderImageGatherExtended",
    "shaderStorageImageExtendedFormats","shaderStorageImageMultisample",
    "shaderStorageImageReadWithoutFormat","shaderStorageImageWriteWithoutFormat",
    "shaderUniformBufferArrayDynamicIndexing","shaderSampledImageArrayDynamicIndexing",
    "shaderStorageBufferArrayDynamicIndexing","shaderStorageImageArrayDynamicIndexing",
    "shaderClipDistance","shaderCullDistance","shaderFloat64","shaderInt64","shaderInt16",
    "shaderResourceResidency","shaderResourceMinLod","sparseBinding","sparseResidencyBuffer",
    "sparseResidencyImage2D","sparseResidencyImage3D","sparseResidency2Samples",
    "sparseResidency4Samples","sparseResidency8Samples","sparseResidency16Samples",
    "sparseResidencyAliased","variableMultisampleRate","inheritedQueries" };
#define WSI_N_FEATS (sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32))

static void wsi_hw_features(VkPhysicalDevice pd, VkPhysicalDeviceFeatures* out) {
    memset(out, 0, sizeof *out);
    PFN_vkGetPhysicalDeviceFeatures f = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    if (f) f(pd, out);
}

static int wsi_clamp_features(VkPhysicalDeviceFeatures* req, const VkPhysicalDeviceFeatures* hw) {
    VkBool32* r = (VkBool32*)req;
    const VkBool32* h = (const VkBool32*)hw;
    int removed = 0;
    for (size_t i = 0; i < WSI_N_FEATS; i++) {
        if (r[i] && !h[i]) {
            r[i] = VK_FALSE;
            removed++;
            /* textureCompressionBC is advertised by the BC emulation, the driver itself lacks it */
            if (i == offsetof(VkPhysicalDeviceFeatures, textureCompressionBC) / sizeof(VkBool32) &&
                vkdtc_available())
                continue;
            if (wsi_dbg_enabled())
                fprintf(stderr, "vulkan_debug: feature '%s' requested but not supported, disabled\n",
                        i < sizeof wsi_feat_names / sizeof *wsi_feat_names ? wsi_feat_names[i] : "?");
        }
    }
    return removed;
}

#define WSI_MAX_LY 16
#define WSI_DEFAULT_LAYER_DIR "/data/data/com.termux/files/home/Mali_Desktop/Vulkan/Debug"

static struct {
    void* h; char name[VK_MAX_EXTENSION_NAME_SIZE];
    PFN_vkGetInstanceProcAddr gipa; PFN_vkGetDeviceProcAddr gdpa;
} g_ly[WSI_MAX_LY];
static int g_nly;
static VkInstance g_ly_inst;

static VkResult VKAPI_CALL wsi_set_inst_data(VkInstance i, void* o) { (void)i; (void)o; return VK_SUCCESS; }
static VkResult VKAPI_CALL wsi_set_dev_data(VkDevice d, void* o)    { (void)d; (void)o; return VK_SUCCESS; }

typedef VkResult (VKAPI_PTR *PFN_wsiNegotiate)(VkNegotiateLayerInterface*);

static int wsi_ly_try(const char* dir, const char* want) {
#ifdef _WIN32
    (void)dir; (void)want;
    return 0;
#else
    if (g_nly >= WSI_MAX_LY) return 0;
    for (int i = 0; i < g_nly; i++) if (!strcmp(g_ly[i].name, want)) return 1;

    int dbg = wsi_dbg_enabled();

    if (dbg) {
        fprintf(stderr, "vulkan_debug: searching for layers in '%s'\n", dir);
    }

    DIR* d = opendir(dir);
    if (!d) {
        if (dbg) {
            fprintf(stderr, "vulkan_debug: failed to open layer directory '%s': %s\n", dir, strerror(errno));
        }
        return 0;
    }

    struct dirent* e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n <= 3 || strcmp(e->d_name + n - 3, ".so")) continue;
        if (strncmp(e->d_name, "libVkLayer", 10) && strncmp(e->d_name, "libvk", 5)) continue;

        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        void* h = shim_dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            if (dbg) {
                fprintf(stderr, "vulkan_debug: failed to load layer library '%s': %s\n", path, shim_dlerror());
            }
            continue;
        }

        PFN_vkGetInstanceProcAddr gipa = NULL; PFN_vkGetDeviceProcAddr gdpa = NULL;
        PFN_wsiNegotiate neg = (PFN_wsiNegotiate)shim_dlsym(h, "vkNegotiateLoaderLayerInterfaceVersion");
        if (neg) {
            VkNegotiateLayerInterface ni; memset(&ni, 0, sizeof ni);
            ni.sType = LAYER_NEGOTIATE_INTERFACE_STRUCT;
            ni.loaderLayerInterfaceVersion = 2;
            if (neg(&ni) == VK_SUCCESS) { gipa = ni.pfnGetInstanceProcAddr; gdpa = ni.pfnGetDeviceProcAddr; }
        }
        if (!gipa) gipa = (PFN_vkGetInstanceProcAddr)shim_dlsym(h, "vkGetInstanceProcAddr");
        if (!gipa) {
            if (dbg) {
                fprintf(stderr, "vulkan_debug: Failed to locate vkGetInstanceProcAddr in layer %s\n", path);
            }
            shim_dlclose(h);
            continue;
        }

        int ok = 0;
        PFN_vkEnumerateInstanceLayerProperties en =
            (PFN_vkEnumerateInstanceLayerProperties)shim_dlsym(h, "vkEnumerateInstanceLayerProperties");
        uint32_t pc = 0;
        if (en && en(&pc, NULL) == VK_SUCCESS && pc) {
            VkLayerProperties* pr = calloc(pc, sizeof *pr);
            if (pr && en(&pc, pr) == VK_SUCCESS)
                for (uint32_t k = 0; k < pc; k++)
                    if (!strcasecmp(pr[k].layerName, want)) ok = 1;
            free(pr);
        }
        if (!ok) {
            const char* s = strncmp(e->d_name, "lib", 3) ? e->d_name : e->d_name + 3;
            size_t bl = strlen(s) - 3;
            ok = strlen(want) == bl && !strncasecmp(s, want, bl);
        }
        if (!ok) {
            shim_dlclose(h);
            continue;
        }

        g_ly[g_nly].h = h; g_ly[g_nly].gipa = gipa; g_ly[g_nly].gdpa = gdpa;
        snprintf(g_ly[g_nly].name, sizeof g_ly[g_nly].name, "%s", want);
        g_nly++;
        if (dbg) {
            fprintf(stderr, "vulkan_debug: added layer [%d] '%s' from library '%s'\n", g_nly, want, path);
        }
        closedir(d);
        return 1;
    }
    closedir(d);
    if (dbg) {
        fprintf(stderr, "vulkan_debug: Failed to find layer %s in %s\n", want, dir);
    }
    return 0;
#endif
}

static void wsi_ly_add(const char* name) {
    const char* paths = getenv("VK_LAYER_PATH");
    if (!paths || !*paths) paths = WSI_DEFAULT_LAYER_DIR;

    char* cp = strdup(paths);
    if (!cp) return;
    char* sp = NULL;
    for (char* t = strtok_r(cp, ":", &sp); t; t = strtok_r(NULL, ":", &sp)) {
        if (wsi_ly_try(t, name)) break;
    }
    free(cp);
}

static void wsi_ly_load(const VkInstanceCreateInfo* ci) {
    g_nly = 0;
    for (uint32_t i = 0; i < ci->enabledLayerCount; i++) wsi_ly_add(ci->ppEnabledLayerNames[i]);
    const char* env = getenv("VK_INSTANCE_LAYERS");
    if (env && *env) {
        char* cp = strdup(env);
        if (cp) {
            char* sp = NULL;
            for (char* t = strtok_r(cp, ":,", &sp); t; t = strtok_r(NULL, ":,", &sp)) {
                while (*t == ' ') t++;
                if (*t) wsi_ly_add(t);
            }
            free(cp);
        }
    }
}

#ifndef _WIN32
static VkResult VKAPI_CALL wsi_CreateXcbSurfaceKHR(VkInstance i,
        const VkXcbSurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    (void)i; (void)a;
    wsi_surface* s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->magic = WSI_SURF_MAGIC;
    s->kind  = WSI_XCB;
    s->conn  = ci->connection;
    s->win   = ci->window;
    s->gc    = xcb_generate_id(s->conn);
    xcb_create_gc(s->conn, s->gc, s->win, 0, NULL);
    xcb_flush(s->conn);
    *out = (VkSurfaceKHR)(uintptr_t)s;
    return VK_SUCCESS;
}
#endif

static VkResult VKAPI_CALL wsi_CreateHeadlessSurfaceEXT(VkInstance i,
        const VkHeadlessSurfaceCreateInfoEXT* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    (void)i; (void)ci; (void)a;
    wsi_surface* s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->magic = WSI_SURF_MAGIC;
    s->kind  = WSI_HEADLESS;
    *out = (VkSurfaceKHR)(uintptr_t)s;
    return VK_SUCCESS;
}

#ifdef _WIN32
static VkResult VKAPI_CALL wsi_CreateWin32SurfaceKHR(VkInstance i,
        const VkWin32SurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    (void)i; (void)a;
    wsi_surface* s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->magic = WSI_SURF_MAGIC;
    s->kind  = WSI_WIN32;
    s->hinst = ci->hinstance;
    s->hwnd  = ci->hwnd;
    *out = (VkSurfaceKHR)(uintptr_t)s;
    return VK_SUCCESS;
}

static VkBool32 VKAPI_CALL wsi_GetWin32PresentationSupportKHR(VkPhysicalDevice pd, uint32_t qf) {
    VkBool32 sup = VK_FALSE;
    wsi_GetPDSurfaceSupportKHR(pd, qf, VK_NULL_HANDLE, &sup);
    return sup;
}
#endif

static void VKAPI_CALL wsi_DestroySurfaceKHR(VkInstance i, VkSurfaceKHR surf,
        const VkAllocationCallbacks* a) {
    (void)i; (void)a;
    wsi_surface* s = wsi_surf(surf);
    if (!s) return;
#ifndef _WIN32
    if (s->kind == WSI_XCB) {
        xcb_free_gc(s->conn, s->gc);
        xcb_flush(s->conn);
    } else if (s->kind == WSI_WAYLAND) {
        wsi_wl_surface_free(s);
    }
#endif
    s->magic = 0;
    free(s);
}

#ifndef _WIN32
static VkBool32 VKAPI_CALL wsi_GetXcbPresentationSupportKHR(VkPhysicalDevice pd,
        uint32_t qf, xcb_connection_t* c, xcb_visualid_t v) {
    (void)pd; (void)qf; (void)c; (void)v;
    return VK_TRUE;
}
#endif

static VkResult VKAPI_CALL wsi_GetPDSurfaceSupportKHR(VkPhysicalDevice pd, uint32_t qf,
        VkSurfaceKHR surf, VkBool32* sup) {
    (void)surf;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties qfp = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    uint32_t n = 0; qfp(pd, &n, NULL);
    VkQueueFamilyProperties q[16]; if (n > 16) n = 16;
    qfp(pd, &n, q);
    *sup = (qf < n && (q[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ? VK_TRUE : VK_FALSE;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_GetPDSurfaceCapabilitiesKHR(VkPhysicalDevice pd,
        VkSurfaceKHR surf, VkSurfaceCapabilitiesKHR* caps) {
    (void)pd;
    wsi_surface* s = wsi_surf(surf);
    if (!s) return VK_ERROR_SURFACE_LOST_KHR;

    VkExtent2D e;
    if (s->kind == WSI_DISPLAY) {
        e = (VkExtent2D){ s->disp_w, s->disp_h };
    } else if (s->kind == WSI_HEADLESS || s->kind == WSI_WAYLAND) {
        e = (VkExtent2D){ 0xFFFFFFFFu, 0xFFFFFFFFu };
#ifndef _WIN32
    } else if (s->kind == WSI_XCB) {
        xcb_get_geometry_reply_t* g =
            xcb_get_geometry_reply(s->conn, xcb_get_geometry(s->conn, s->win), NULL);
        if (!g) return VK_ERROR_SURFACE_LOST_KHR;
        e = (VkExtent2D){ g->width, g->height };
        free(g);
#else
    } else if (s->kind == WSI_WIN32) {
        RECT r;
        if (!GetClientRect(s->hwnd, &r)) return VK_ERROR_SURFACE_LOST_KHR;
        e = (VkExtent2D){ (uint32_t)(r.right - r.left), (uint32_t)(r.bottom - r.top) };
#endif
    } else {
        return VK_ERROR_SURFACE_LOST_KHR;
    }

    memset(caps, 0, sizeof *caps);
    caps->minImageCount = 3;
    caps->maxImageCount = WSI_MAX_IMG;
    caps->currentExtent = e;
    caps->minImageExtent = (VkExtent2D){ 1, 1 };
    caps->maxImageExtent = (VkExtent2D){ 4096, 4096 };
    caps->maxImageArrayLayers = 1;
    caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    caps->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT;
    return VK_SUCCESS;
}

static const VkSurfaceFormatKHR wsi_surf_fmts[] = {
    { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
    { VK_FORMAT_B8G8R8A8_SRGB,  VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
};

#define WSI_N_SURF_FMTS (sizeof wsi_surf_fmts / sizeof wsi_surf_fmts[0])

static VkResult VKAPI_CALL wsi_GetPDSurfaceFormatsKHR(VkPhysicalDevice pd,
        VkSurfaceKHR surf, uint32_t* n, VkSurfaceFormatKHR* f) {
    (void)pd; (void)surf;
    if (!f) { *n = (uint32_t)WSI_N_SURF_FMTS; return VK_SUCCESS; }
    uint32_t k = *n < WSI_N_SURF_FMTS ? *n : (uint32_t)WSI_N_SURF_FMTS;
    for (uint32_t i = 0; i < k; i++) f[i] = wsi_surf_fmts[i];
    *n = k;
    return k < WSI_N_SURF_FMTS ? VK_INCOMPLETE : VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_GetPDSurfacePresentModesKHR(VkPhysicalDevice pd,
        VkSurfaceKHR surf, uint32_t* n, VkPresentModeKHR* m) {
    (void)pd; (void)surf;
    static const VkPresentModeKHR modes[3] = {
        VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR };
    if (!m) { *n = 3; return VK_SUCCESS; }
    uint32_t k = *n < 3 ? *n : 3;
    for (uint32_t i = 0; i < k; i++) m[i] = modes[i];
    VkResult r = k < 3 ? VK_INCOMPLETE : VK_SUCCESS;
    *n = k;
    return r;
}

#ifndef _WIN32
static VkResult wsi_wl_shm_setup(wsi_swapchain* s);
static int wsi_import_fd(wsi_swapchain* s, uint32_t i, int fd, size_t len, uint32_t stride);
static VkResult wsi_wl_acquire(wsi_swapchain* s, uint64_t timeout, uint32_t* out);
static void wsi_wl_present(wsi_swapchain* s, uint32_t idx);
#endif

static void wsi_setup(wsi_swapchain* s, VkDevice dev, const VkSwapchainCreateInfoKHR* ci) {
    memset(s, 0, sizeof *s);
    s->dev  = dev;
    s->surf = wsi_surf(ci->surface);
    s->fmt  = ci->imageFormat;
    s->ext  = ci->imageExtent;
    s->n    = ci->minImageCount < 3 ? 3 : ci->minImageCount;
    if (s->n > WSI_MAX_IMG) s->n = WSI_MAX_IMG;

    s->mode = getenv("VULKAN_NOVSYNC") ? VK_PRESENT_MODE_IMMEDIATE_KHR : ci->presentMode;
    s->base = s->ext;
    if (s->surf && s->surf->kind == WSI_DISPLAY)
        s->base = (VkExtent2D){ s->surf->disp_w, s->surf->disp_h };
#ifndef _WIN32
    s->wfd  = -1;
    if (s->surf && s->surf->kind == WSI_XCB) {
        xcb_connection_t* cn = s->surf->conn;
        xcb_get_geometry_reply_t* g =
            xcb_get_geometry_reply(cn, xcb_get_geometry(cn, s->surf->win), NULL);
        if (g) { s->base = (VkExtent2D){ g->width, g->height }; free(g); }
    }
#else
    if (s->surf && s->surf->kind == WSI_WIN32) {
        RECT r;
        if (GetClientRect(s->surf->hwnd, &r))
            s->base = (VkExtent2D){ (uint32_t)(r.right - r.left), (uint32_t)(r.bottom - r.top) };
    }
#endif
}

#ifndef _WIN32
static int wsi_memfd(size_t len) {
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, "wsi-shm", 1u);
#endif
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)len) < 0) { close(fd); return -1; }
    return fd;
}

static void wsi_shm_setup(wsi_swapchain* s) {
    xcb_connection_t* cn = s->surf->conn;
    if (getenv("VULKAN_NOSHM")) return;

    xcb_shm_query_version_reply_t* v =
        xcb_shm_query_version_reply(cn, xcb_shm_query_version(cn), NULL);
    if (!v) return;
    int ok = v->major_version > 1 || (v->major_version == 1 && v->minor_version >= 2);
    free(v);
    if (!ok) {
        if (wsi_dbg_enabled())
            fprintf(stderr, "vulkan_debug: MIT-SHM < 1.2 (no fd passing), using put_image\n");
        return;
    }

    size_t len = (size_t)s->ext.width * s->ext.height * 4;
    int fd = wsi_memfd(len);
    if (fd < 0) return;

    void* p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return; }

    int sfd = dup(fd);
    close(fd);
    if (sfd < 0) { munmap(p, len); return; }

    xcb_shm_seg_t seg = xcb_generate_id(cn);
    xcb_generic_error_t* err = xcb_request_check(cn,
        xcb_shm_attach_fd_checked(cn, seg, sfd, 0));
    if (err) {
        if (wsi_dbg_enabled())
            fprintf(stderr, "vulkan_debug: shm attach_fd rejected (X error %d), using put_image\n",
                    err->error_code);
        free(err);
        munmap(p, len);
        return;
    }
    s->shm_seg = seg;
    s->shm_ptr = (uint8_t*)p;
    s->shm_size = len;
    if (wsi_dbg_enabled()) fprintf(stderr, "vulkan_debug: CPU copy via MIT-SHM\n");
}

static void wsi_shm_free(wsi_swapchain* s) {
    if (!s->shm_ptr) return;
    xcb_shm_detach(s->surf->conn, s->shm_seg);
    xcb_flush(s->surf->conn);
    munmap(s->shm_ptr, s->shm_size);
    s->shm_ptr = NULL;
    s->shm_seg = 0;
}
#endif

static void wsi_display_release(wsi_swapchain* s);

static void wsi_release(wsi_swapchain* s) {
    VkDevice d = s->dev;
    w.DeviceWaitIdle(d);
    if (s->surf && s->surf->kind == WSI_DISPLAY) wsi_display_release(s);
#ifndef _WIN32
    wsi_shm_free(s);
    if (s->gck_pending) {
        xcb_discard_reply(s->surf->conn, s->gck.sequence);
        s->gck_pending = 0;
    }
#endif
    if (s->fence) w.DestroyFence(d, s->fence, NULL);
    if (s->pool)  w.DestroyCommandPool(d, s->pool, NULL);
#ifndef _WIN32
    int freed_pm = 0;
#endif
    for (uint32_t i = 0; i < s->n; i++) {
#ifndef _WIN32
        if (s->isemaphore[i]) w.DestroySemaphore(d, s->isemaphore[i], NULL);
#endif
        if (s->map[i])  w.UnmapMemory(d, s->bmem[i]);
        if (s->buf[i])  w.DestroyBuffer(d, s->buf[i], NULL);
        if (s->bmem[i]) w.FreeMemory(d, s->bmem[i], NULL);
        if (s->img[i])  w.DestroyImage(d, s->img[i], NULL);
        if (s->imem[i]) w.FreeMemory(d, s->imem[i], NULL);
#ifndef _WIN32
        if (s->pm[i])   { xcb_free_pixmap(s->surf->conn, s->pm[i]); freed_pm = 1; }
        if (s->ahb[i])  g_ahb.release(s->ahb[i]);
#endif
    }
#ifndef _WIN32
    if (freed_pm) xcb_flush(s->surf->conn);
    wsi_wl_release(s);
#endif
}

static void wsi_stop_worker(wsi_swapchain* s) {
#ifndef _WIN32
    if (!s->async) return;
    pthread_mutex_lock(&s->mu);
    s->quit = 1;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    uint64_t one = 1;
    if (s->wfd >= 0 && write(s->wfd, &one, sizeof one) < 0) { }
    pthread_join(s->th, NULL);
    if (s->wfd >= 0) { close(s->wfd); s->wfd = -1; }
    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);
    s->async = 0;
#else
    (void)s;
#endif
}

static void wsi_free_swapchain(wsi_swapchain* s) {
    wsi_stop_worker(s);
    wsi_release(s);
    free(s);
}

#ifndef _WIN32
static VkResult wsi_wait_fd(int fd) {
    struct pollfd p = { fd, POLLIN, 0 };
    int pr;
    do { pr = poll(&p, 1, 5000); } while (pr < 0 && errno == EINTR);
    return pr > 0 ? VK_SUCCESS : VK_TIMEOUT;
}

#define WSI_MAX_INFLIGHT 2
#define WSI_COMP_TIMEOUT_NS 250000000ull
#define WSI_QUIT_SERIAL 0xFFFFFFF0u

typedef struct {
    wsi_swapchain*       s;
    xcb_special_event_t* se;
    uint32_t             eid;
    int                  use_comp;
    int                  inflight;
    uint64_t             last_msc;
    uint64_t             t_pres;
    pthread_t            th;
    int                  th_on;
} wsi_comp;

static uint64_t wsi_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void wsi_comp_close(wsi_swapchain* s, wsi_comp* id) {
    if (!id->se) return;
    xcb_connection_t* cn = s->surf->conn;
    xcb_generic_error_t* err = xcb_request_check(cn,
        xcb_present_select_input_checked(cn, id->eid, s->surf->win, XCB_PRESENT_EVENT_MASK_NO_EVENT));
    free(err);
    xcb_unregister_for_special_event(cn, id->se);
    id->se = NULL;
}

static void* wsi_ev_thread(void* arg) {
    wsi_comp* id = (wsi_comp*)arg;
    wsi_swapchain* s = id->s;
    xcb_generic_event_t* e;

    while ((e = xcb_wait_for_special_event(s->surf->conn, id->se))) {
        xcb_present_generic_event_t* g = (xcb_present_generic_event_t*)e;
        if (g->evtype == XCB_PRESENT_EVENT_COMPLETE_NOTIFY) {
            xcb_present_complete_notify_event_t* c =
                (xcb_present_complete_notify_event_t*)e;
            if (c->kind == XCB_PRESENT_COMPLETE_KIND_NOTIFY_MSC &&
                c->serial == WSI_QUIT_SERIAL) {
                free(e);
                break;
            }
            if (c->kind == XCB_PRESENT_COMPLETE_KIND_PIXMAP) {
                pthread_mutex_lock(&s->mu);
                if (id->inflight > 0) id->inflight--;
                id->last_msc = c->msc;
                if (c->serial < s->n && s->state[c->serial] == 3)
                    s->state[c->serial] = 0;
                pthread_cond_broadcast(&s->cv);
                pthread_mutex_unlock(&s->mu);
            }
        }
        free(e);
    }
    return NULL;
}

static void wsi_ev_thread_stop(wsi_swapchain* s, wsi_comp* id) {
    if (!id->th_on) return;
    xcb_connection_t* cn = s->surf->conn;
    xcb_present_notify_msc(cn, s->surf->win, WSI_QUIT_SERIAL, 0, 0, 0);
    xcb_flush(cn);
    pthread_join(id->th, NULL);
    id->th_on = 0;
}

static void* wsi_worker(void* arg) {
    wsi_swapchain* s = (wsi_swapchain*)arg;
    xcb_connection_t* cn = s->surf->conn;
    int use_present = 1;
    int vsync = s->mode != VK_PRESENT_MODE_IMMEDIATE_KHR;
    wsi_comp id;
    memset(&id, 0, sizeof id);

    xcb_present_query_version_reply_t* pv =
        xcb_present_query_version_reply(cn, xcb_present_query_version(cn, 1, 0), NULL);
    const xcb_query_extension_reply_t* ext = pv ? xcb_get_extension_data(cn, &xcb_present_id) : NULL;
    if (!pv || !ext || !ext->present) {
        if (wsi_dbg_enabled()) {
            fprintf(stderr, "vulkan_debug: Present extension not available, using copy_area (no vsync)\n");
        }
        use_present = 0;
    } else {
        if (vsync) {
            id.eid = xcb_generate_id(cn);
            id.se = xcb_register_for_special_xge(cn, (xcb_extension_t*)&xcb_present_id, id.eid, NULL);
            if (id.se) {
                xcb_generic_error_t* err = xcb_request_check(cn,
                    xcb_present_select_input_checked(cn, id.eid, s->surf->win,
                                                     XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY));
                if (err) { free(err); xcb_unregister_for_special_event(cn, id.se); id.se = NULL; }
            }
            id.use_comp = id.se != NULL;
        }
        if (wsi_dbg_enabled()) {
            fprintf(stderr, "vulkan_debug: vsync gating (present mode %d) = %d\n", (int)s->mode, id.use_comp);
        }
    }
    free(pv);

    id.s = s;
    if (id.use_comp) {
        if (pthread_create(&id.th, NULL, wsi_ev_thread, &id)) {
            id.use_comp = 0;
            wsi_comp_close(s, &id);
        } else {
            id.th_on = 1;
        }
    }

    for (;;) {
        uint64_t tnow = wsi_now_ns();
        if (s->gck_pending) {
            xcb_get_geometry_reply_t* g = xcb_get_geometry_reply(cn, s->gck, NULL);
            s->gck_pending = 0;
            if (g) {
                if (g->width != s->base.width || g->height != s->base.height)
                    __atomic_store_n(&s->stale, 1, __ATOMIC_RELAXED);
                free(g);
            }
        } else if (tnow - s->gck_t >= 100000000ull) {
            s->gck = xcb_get_geometry(cn, s->surf->win);
            s->gck_pending = 1;
            s->gck_t = tnow;
        }

        pthread_mutex_lock(&s->mu);
        for (;;) {
            if (s->quit) break;
            int gated = id.use_comp && id.inflight >= WSI_MAX_INFLIGHT;
            if (s->qn > 0 && !gated) break;

            if (id.use_comp && id.inflight > 0) {
                uint64_t el = wsi_now_ns() - id.t_pres;
                if (el >= WSI_COMP_TIMEOUT_NS) {
                    id.inflight = 0;
                    id.use_comp = 0;
                    if (wsi_dbg_enabled())
                        fprintf(stderr, "vulkan_debug: no PresentCompleteNotify "
                                        "within 250 ms, vsync gating disabled\n");
                    for (uint32_t i = 0; i < s->n; i++)
                        if (s->state[i] == 3) s->state[i] = 0;
                    pthread_cond_broadcast(&s->cv);
                    continue;
                }
                uint64_t dl_ns = id.t_pres + WSI_COMP_TIMEOUT_NS;
                struct timespec dl = { (time_t)(dl_ns / 1000000000ull),
                                       (long)(dl_ns % 1000000000ull) };
                pthread_cond_timedwait(&s->cv, &s->mu, &dl);
            } else {
                pthread_cond_wait(&s->cv, &s->mu);
            }
        }
        if (s->quit) { pthread_mutex_unlock(&s->mu); break; }

        uint32_t drop[WSI_MAX_IMG]; int nd = 0;
        if (s->mode == VK_PRESENT_MODE_MAILBOX_KHR)
            while (s->qn > 1) {
                drop[nd++] = s->q[s->qh];
                s->qh = (s->qh + 1) % WSI_MAX_IMG;
                s->qn--;
            }
        uint32_t idx = s->q[s->qh];
        s->qh = (s->qh + 1) % WSI_MAX_IMG;
        s->qn--;
        pthread_mutex_unlock(&s->mu);

        if (nd) {
            for (int k = 0; k < nd; k++) {
                int dfd = s->sfd[drop[k]];
                if (dfd >= 0) { wsi_wait_fd(dfd); close(dfd); }
            }
            pthread_mutex_lock(&s->mu);
            for (int k = 0; k < nd; k++) s->state[drop[k]] = 0;
            pthread_cond_broadcast(&s->cv);
            pthread_mutex_unlock(&s->mu);
        }

        int fd = s->sfd[idx];
        VkResult r = VK_SUCCESS;
        if (fd >= 0) { r = wsi_wait_fd(fd); close(fd); }

        if (!r) {
            if (use_present) {
                uint32_t opt = XCB_PRESENT_OPTION_COPY;
                uint64_t target = 0;
                if (!vsync) opt |= XCB_PRESENT_OPTION_ASYNC;
                else {
                    pthread_mutex_lock(&s->mu);
                    if (id.use_comp) target = id.last_msc + id.inflight + 1;
                    pthread_mutex_unlock(&s->mu);
                }

                xcb_present_pixmap(cn, s->surf->win, s->pm[idx], (uint32_t)idx,
                                   XCB_NONE, XCB_NONE, 0, 0,
                                   XCB_NONE, XCB_NONE, XCB_NONE,
                                   opt, target, 0, 0, 0, NULL);
                xcb_flush(cn);
            } else {
                xcb_copy_area(cn, s->pm[idx], s->surf->win, s->surf->gc,
                              0, 0, 0, 0, s->ext.width, s->ext.height);
                xcb_flush(cn);
            }
        }

        pthread_mutex_lock(&s->mu);
        s->state[idx] = (!r && use_present && id.use_comp) ? 3 : 0;
        if (!r && use_present && id.use_comp) { id.inflight++; id.t_pres = wsi_now_ns(); }
        pthread_cond_broadcast(&s->cv);
        pthread_mutex_unlock(&s->mu);
    }

    pthread_mutex_lock(&s->mu);
    while (s->qn) {
        int fd = s->sfd[s->q[s->qh]];
        if (fd >= 0) close(fd);
        s->qh = (s->qh + 1) % WSI_MAX_IMG;
        s->qn--;
    }
    pthread_mutex_unlock(&s->mu);

    wsi_ev_thread_stop(s, &id);
    wsi_comp_close(s, &id);
    return NULL;
}

static void wsi_wl_dmabuf_format(void* d, struct zwp_linux_dmabuf_v1* z, uint32_t fmt) {
    (void)z;
    wsi_surface* sf = d;
    if (sf->dmabuf_ver < 3 && fmt == WSI_DRM_XRGB8888 && !sf->dmabuf_ok) {
        sf->dmabuf_ok = 1; sf->mod_hi = 0x00ffffffu; sf->mod_lo = 0xffffffffu;
    }
}

static void wsi_wl_dmabuf_modifier(void* d, struct zwp_linux_dmabuf_v1* z,
        uint32_t fmt, uint32_t hi, uint32_t lo) {
    (void)z;
    wsi_surface* sf = d;
    if (fmt != WSI_DRM_XRGB8888) return;
    if (hi == 0 && lo == 0) {
        sf->dmabuf_ok = 1; sf->have_linear = 1; sf->mod_hi = 0; sf->mod_lo = 0;
    } else if (hi == 0x00ffffffu && lo == 0xffffffffu && !sf->have_linear) {
        sf->dmabuf_ok = 1; sf->mod_hi = hi; sf->mod_lo = lo;
    }
}

static const struct zwp_linux_dmabuf_v1_listener wsi_wl_dmabuf_lst = {
    wsi_wl_dmabuf_format, wsi_wl_dmabuf_modifier };

struct wsi_fb_ent { uint32_t format, pad; uint64_t mod; };

static void wsi_wl_fb_table(void* d, struct zwp_linux_dmabuf_feedback_v1* fb,
                            int32_t fd, uint32_t size) {
    (void)fb;
    wsi_surface* sf = d;
    if (size % sizeof(struct wsi_fb_ent)) { close(fd); return; }
    void* map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    const struct wsi_fb_ent* e = map;
    for (uint32_t i = 0; i < size / sizeof *e; i++) {
        if (e[i].format != WSI_DRM_XRGB8888) continue;
        if (e[i].mod == 0) {
            sf->have_linear = 1; sf->dmabuf_ok = 1;
            sf->mod_hi = 0; sf->mod_lo = 0;
        }
    }
    munmap(map, size);
}
static void wsi_wl_fb_done(void* d, struct zwp_linux_dmabuf_feedback_v1* fb) {
    wsi_surface* sf = d;
    sf->feedback_done = 1;
    if (!sf->have_linear) sf->dmabuf_ok = 0;   /* we allocate linear only */
    if (sf->feedback == fb) sf->feedback = NULL;
    zwp_linux_dmabuf_feedback_v1_destroy(fb);
}
static void wsi_wl_fb_main(void* d, struct zwp_linux_dmabuf_feedback_v1* f, struct wl_array* a) {
    (void)d; (void)f; (void)a;
}
static void wsi_wl_fb_tdone(void* d, struct zwp_linux_dmabuf_feedback_v1* f) { (void)d; (void)f; }
static void wsi_wl_fb_tdev(void* d, struct zwp_linux_dmabuf_feedback_v1* f, struct wl_array* a) {
    (void)d; (void)f; (void)a;
}
static void wsi_wl_fb_tfmt(void* d, struct zwp_linux_dmabuf_feedback_v1* f, struct wl_array* a) {
    (void)d; (void)f; (void)a;
}
static void wsi_wl_fb_tflags(void* d, struct zwp_linux_dmabuf_feedback_v1* f, uint32_t v) {
    (void)d; (void)f; (void)v;
}
static const struct zwp_linux_dmabuf_feedback_v1_listener wsi_wl_fb_lst = {
    wsi_wl_fb_done, wsi_wl_fb_table, wsi_wl_fb_main, wsi_wl_fb_tdone,
    wsi_wl_fb_tdev, wsi_wl_fb_tfmt, wsi_wl_fb_tflags };

static void wsi_wl_reg_global(void* d, struct wl_registry* r, uint32_t name,
        const char* iface, uint32_t ver) {
    wsi_surface* sf = d;
    if (!strcmp(iface, "wl_shm")) {
        sf->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, "zwp_linux_dmabuf_v1") && ver >= 2) {
        sf->dmabuf_ver = ver < 4 ? ver : 4;
        sf->dmabuf = wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, sf->dmabuf_ver);
        zwp_linux_dmabuf_v1_add_listener(sf->dmabuf, &wsi_wl_dmabuf_lst, sf);
        if (sf->dmabuf_ver >= 4) {
            sf->feedback = zwp_linux_dmabuf_v1_get_default_feedback(sf->dmabuf);
            if (sf->feedback)
                zwp_linux_dmabuf_feedback_v1_add_listener(sf->feedback, &wsi_wl_fb_lst, sf);
        }
    }
}

static void wsi_wl_reg_remove(void* d, struct wl_registry* r, uint32_t name) {
    (void)d; (void)r; (void)name;
}

static const struct wl_registry_listener wsi_wl_reg_lst = {
    wsi_wl_reg_global, wsi_wl_reg_remove };

static void wsi_wl_surface_free(wsi_surface* s) {
    if (s->frame_cb) { wl_callback_destroy(s->frame_cb); s->frame_cb = NULL; }
    if (s->feedback) zwp_linux_dmabuf_feedback_v1_destroy(s->feedback);
    if (s->dmabuf)   zwp_linux_dmabuf_v1_destroy(s->dmabuf);
    if (s->shm)      wl_shm_destroy(s->shm);
    if (s->wl_sw)    wl_proxy_wrapper_destroy(s->wl_sw);
    if (s->wl_reg)   wl_registry_destroy(s->wl_reg);
    if (s->wl_q)     wl_event_queue_destroy(s->wl_q);
    s->dmabuf = NULL; s->shm = NULL; s->wl_sw = NULL; s->wl_reg = NULL; s->wl_q = NULL;
}

static VkResult VKAPI_CALL wsi_CreateAndroidSurfaceKHR(VkInstance i,
        const VkAndroidSurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    (void)ci;
    return wsi_CreateHeadlessSurfaceEXT(i, NULL, a, out);
}

static VkResult VKAPI_CALL wsi_CreateWaylandSurfaceKHR(VkInstance i,
        const VkWaylandSurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    (void)i; (void)a;
    wsi_surface* s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->magic = WSI_SURF_MAGIC;
    s->kind = WSI_WAYLAND;
    s->wl_dpy = ci->display;
    s->wl_surf = ci->surface;

    s->wl_q = wl_display_create_queue(s->wl_dpy);
    if (!s->wl_q) { free(s); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    struct wl_display* dw = wl_proxy_create_wrapper(s->wl_dpy);
    wl_proxy_set_queue((struct wl_proxy*)dw, s->wl_q);
    s->wl_reg = wl_display_get_registry(dw);
    wl_proxy_wrapper_destroy(dw);
    wl_registry_add_listener(s->wl_reg, &wsi_wl_reg_lst, s);
    wl_display_roundtrip_queue(s->wl_dpy, s->wl_q);
    wl_display_roundtrip_queue(s->wl_dpy, s->wl_q);
    if (s->feedback && !s->feedback_done)
        wl_display_roundtrip_queue(s->wl_dpy, s->wl_q);

    if (!s->shm && !s->dmabuf_ok) {
        fprintf(stderr, "vulkan_error:: Wayland: no wl_shm and no usable linux-dmabuf\n");
        wsi_wl_surface_free(s);
        free(s);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    s->wl_sw = wl_proxy_create_wrapper(s->wl_surf);
    wl_proxy_set_queue((struct wl_proxy*)s->wl_sw, s->wl_q);

    if (wsi_dbg_enabled())
        fprintf(stderr, "vulkan_debug: wayland surface: shm=%d dmabuf_ver=%u ok=%d mod=%x:%x\n",
                s->shm != NULL, s->dmabuf_ver, s->dmabuf_ok, s->mod_hi, s->mod_lo);
    *out = (VkSurfaceKHR)(uintptr_t)s;
    return VK_SUCCESS;
}

static VkBool32 VKAPI_CALL wsi_GetWaylandPresentationSupportKHR(VkPhysicalDevice pd,
        uint32_t qf, struct wl_display* d) {
    (void)d;
    VkBool32 sup = VK_FALSE;
    wsi_GetPDSurfaceSupportKHR(pd, qf, VK_NULL_HANDLE, &sup);
    if (wsi_dbg_enabled())
        fprintf(stderr, "vulkan_debug: WaylandPresentationSupport qf=%u -> %d\n", qf, (int)sup);
    return sup;
}

static int wsi_wl_pump(wsi_surface* sf, int ms) {
    struct wl_display* d = sf->wl_dpy;
    if (wl_display_prepare_read_queue(d, sf->wl_q) != 0)
        return wl_display_dispatch_queue_pending(d, sf->wl_q) >= 0 ? 1 : -1;
    wl_display_flush(d);
    struct pollfd p = { wl_display_get_fd(d), POLLIN, 0 };
    int pr;
    do { pr = poll(&p, 1, ms); } while (pr < 0 && errno == EINTR);
    if (pr > 0) { if (wl_display_read_events(d) < 0) return -1; }
    else wl_display_cancel_read(d);
    if (wl_display_dispatch_queue_pending(d, sf->wl_q) < 0) return -1;
    return pr > 0 ? 1 : (pr == 0 ? 0 : -1);
}

static void wsi_wl_buf_release(void* d, struct wl_buffer* b) {
    (void)b;
    wsi_wl_bd* bd = d;
    wsi_swapchain* s = bd->s;
    __atomic_store_n(&s->wl_state[bd->idx], 0, __ATOMIC_RELEASE);
}

static const struct wl_buffer_listener wsi_wl_buf_lst = { wsi_wl_buf_release };

static void wsi_wl_frame_done(void* d, struct wl_callback* cb, uint32_t t) {
    (void)t;
    wsi_surface* sf = d;
    if (cb == sf->frame_cb) {
        sf->frame_cb = NULL;
        __atomic_store_n(&sf->frame_pending, 0, __ATOMIC_RELEASE);
    }
    wl_callback_destroy(cb);
}

static const struct wl_callback_listener wsi_wl_frame_lst = { wsi_wl_frame_done };

static void wsi_wl_track(wsi_swapchain* s, uint32_t i, struct wl_buffer* b) {
    s->wl_bd[i].s = s;
    s->wl_bd[i].idx = i;
    s->wl_buf[i] = b;
    wl_buffer_add_listener(b, &wsi_wl_buf_lst, &s->wl_bd[i]);
}

static VkResult wsi_wl_shm_setup(wsi_swapchain* s) {
    wsi_surface* sf = s->surf;
    if (!sf->shm) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t stride = s->ext.width * 4;
    s->wl_bsize = (size_t)stride * s->ext.height;
    size_t total = s->wl_bsize * s->n;
    int fd = wsi_memfd(total);
    if (fd < 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    void* p = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    s->wl_map = p;
    s->wl_map_size = total;
    struct wl_shm_pool* pool = wl_shm_create_pool(sf->shm, fd, (int32_t)total);
    close(fd);
    for (uint32_t i = 0; i < s->n; i++) {
        struct wl_buffer* b = wl_shm_pool_create_buffer(pool, (int32_t)(i * s->wl_bsize),
            s->ext.width, s->ext.height, stride, WL_SHM_FORMAT_XRGB8888);
        wsi_wl_track(s, i, b);
    }
    wl_shm_pool_destroy(pool);
    wl_display_flush(sf->wl_dpy);
    if (wsi_dbg_enabled()) fprintf(stderr, "vulkan_debug: CPU copy via wl_shm\n");
    return VK_SUCCESS;
}

static int wsi_wl_import(wsi_swapchain* s, uint32_t i, int fd, uint32_t stride) {
    wsi_surface* sf = s->surf;
    if (!sf->dmabuf || !sf->dmabuf_ok) { close(fd); return -1; }
    struct zwp_linux_buffer_params_v1* pr = zwp_linux_dmabuf_v1_create_params(sf->dmabuf);
    zwp_linux_buffer_params_v1_add(pr, fd, 0, 0, stride, sf->mod_hi, sf->mod_lo);
    struct wl_buffer* b = zwp_linux_buffer_params_v1_create_immed(pr,
        s->ext.width, s->ext.height, WSI_DRM_XRGB8888, 0);
    zwp_linux_buffer_params_v1_destroy(pr);
    close(fd);
    if (!b) return -1;
    wsi_wl_track(s, i, b);
    return 0;
}

static int wsi_import_fd(wsi_swapchain* s, uint32_t i, int fd, size_t len, uint32_t stride) {
    wsi_surface* sf = s->surf;
    if (sf->kind == WSI_WAYLAND) return wsi_wl_import(s, i, fd, stride);
    xcb_connection_t* cn = sf->conn;
    xcb_pixmap_t pm = xcb_generate_id(cn);
    xcb_void_cookie_t ck = xcb_dri3_pixmap_from_buffer_checked(cn, pm, sf->win,
        (uint32_t)len, s->ext.width, s->ext.height, (uint16_t)stride, 24, 32, fd);
    xcb_generic_error_t* err = xcb_request_check(cn, ck);
    if (err) { free(err); return -1; }
    s->pm[i] = pm;
    return 0;
}

static int wsi_wl_presented(wsi_swapchain* s) {
    int n = 0;
    for (uint32_t i = 0; i < s->n; i++)
        if (s->wl_buf[i] && __atomic_load_n(&s->wl_state[i], __ATOMIC_ACQUIRE) == 2)
            n++;
    return n;
}

static void wsi_wl_release(wsi_swapchain* s) {
    if (!s->surf || s->surf->kind != WSI_WAYLAND) return;
    /* A compositor may still hold a buffer from the last commit. Freeing its
     * backing memory here would corrupt the frame it is reading. */
    uint64_t deadline = wsi_now_ns() + 250000000ull;
    int held = wsi_wl_presented(s);
    /* Do not detach the old buffer here. A NULL attach+commit makes the
     * compositor reset the xdg-surface configure state; the next swapchain's
     * first buffer then arrives before a new configure and the connection is
     * killed with XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER. Leave the last buffer
     * attached until the new swapchain replaces it. */
    while (held && wsi_now_ns() < deadline) {
        if (wsi_wl_pump(s->surf, 10) < 0) break;
        held = wsi_wl_presented(s);
    }
    if (held && wsi_dbg_enabled())
        fprintf(stderr, "vulkan_debug: Wayland: %d buffer(s) still held at swapchain destroy\n", held);
    for (uint32_t i = 0; i < s->n; i++)
        if (s->wl_buf[i]) { wl_buffer_destroy(s->wl_buf[i]); s->wl_buf[i] = NULL; }
    if (s->wl_map) { munmap(s->wl_map, s->wl_map_size); s->wl_map = NULL; }
    wl_display_flush(s->surf->wl_dpy);
}

static VkResult wsi_wl_acquire(wsi_swapchain* s, uint64_t timeout, uint32_t* out) {
    wsi_surface* sf = s->surf;
    uint64_t t0 = wsi_now_ns();
    for (;;) {
        wl_display_dispatch_queue_pending(sf->wl_dpy, sf->wl_q);
        for (uint32_t j = 0; j < s->n; j++) {
            uint32_t k = (s->next + j) % s->n;
            if (__atomic_load_n(&s->wl_state[k], __ATOMIC_ACQUIRE) == 0) {
                __atomic_store_n(&s->wl_state[k], 1, __ATOMIC_RELEASE);
                s->next = (k + 1) % s->n;
                *out = k;
                return VK_SUCCESS;
            }
        }
        if (timeout == 0) return VK_NOT_READY;
        int ms = 1000;
        if (timeout != UINT64_MAX) {
            uint64_t el = wsi_now_ns() - t0;
            if (el >= timeout) return VK_TIMEOUT;
            uint64_t rem = (timeout - el) / 1000000ull + 1;
            if (rem < 1000) ms = (int)rem;
        }
        if (wsi_wl_pump(sf, ms) < 0) return VK_ERROR_SURFACE_LOST_KHR;
    }
}

static void wsi_wl_present(wsi_swapchain* s, uint32_t idx) {
    wsi_surface* sf = s->surf;

    if (!s->zc) {
        if (!s->coherent) {
            VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                .memory = s->bmem[idx], .offset = 0, .size = VK_WHOLE_SIZE };
            w.InvalidateMappedMemoryRanges(s->dev, 1, &mr);
        }
        memcpy(s->wl_map + (size_t)idx * s->wl_bsize, s->map[idx], s->wl_bsize);
    }

    int vsync = s->mode == VK_PRESENT_MODE_FIFO_KHR;
    wl_display_dispatch_queue_pending(sf->wl_dpy, sf->wl_q);
    if (vsync) {
        uint64_t t0 = wsi_now_ns();
        while (__atomic_load_n(&sf->frame_pending, __ATOMIC_ACQUIRE) &&
               wsi_now_ns() - t0 < 100000000ull)
            if (wsi_wl_pump(sf, 20) < 0) break;
    }

    struct wl_surface* sw = sf->wl_sw;
    __atomic_store_n(&s->wl_state[idx], 2, __ATOMIC_RELEASE);
    if (vsync) {
        sf->frame_cb = wl_surface_frame(sw);
        __atomic_store_n(&sf->frame_pending, 1, __ATOMIC_RELEASE);
        wl_callback_add_listener(sf->frame_cb, &wsi_wl_frame_lst, sf);
    }
    wl_surface_attach(sw, s->wl_buf[idx], 0, 0);
    if (wl_proxy_get_version((struct wl_proxy*)sf->wl_surf) >= 4)
        wl_surface_damage_buffer(sw, 0, 0, INT32_MAX, INT32_MAX);
    else
        wl_surface_damage(sw, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(sw);
    wl_display_flush(sf->wl_dpy);
}

static void wsi_dh_init(void) {
    const char* e = getenv("VULKAN_DMABUF");
    if (!e || !*e || !strcmp(e, "0") || g_dh.on) return;
    if (!w.GetImageSubresourceLayout) return;

    void* l = shim_dlopen("libdmabufheap.so", RTLD_NOW);
    if (!l) l = shim_dlopen("/system/lib64/libdmabufheap.so", RTLD_NOW);
    if (l) {
        g_dh.create    = (void* (*)(void))shim_dlsym(l, "CreateDmabufHeapBufferAllocator");
        g_dh.alloc     = (int (*)(void*, const char*, size_t, unsigned, size_t))
                             shim_dlsym(l, "DmabufHeapAlloc");
        g_dh.alloc_sys = (int (*)(void*, int, size_t, unsigned, size_t))
                             shim_dlsym(l, "DmabufHeapAllocSystem");
        g_dh.check_ion = (bool (*)(void*))shim_dlsym(l, "CheckIonSupport");
        g_dh.map_ion   = (int (*)(void*, const char*, const char*, unsigned, unsigned, unsigned))
                             shim_dlsym(l, "MapDmabufHeapNameToIonHeap");
    }

    if (g_dh.create && g_dh.alloc) {
        g_dh.a = g_dh.create();
        if (g_dh.a) {
            g_dh.heap = strcmp(e, "1") ? e : "system";
            g_dh.on = 1;

            int has_ion = g_dh.check_ion ? g_dh.check_ion(g_dh.a) : 0;
            if (has_ion && g_dh.map_ion) {
                g_dh.map_ion(g_dh.a, "mtk_mm", "ion_mm_heap", 0, 1u << 10, 0);
                g_dh.map_ion(g_dh.a, "mtk_mm", "ion_mm", 0, 1u << 10, 0);

                g_dh.map_ion(g_dh.a, "system", "ion_system_heap", 0, 0, 0);
                g_dh.map_ion(g_dh.a, "system", "system", 0, 0, 0);
                g_dh.map_ion(g_dh.a, "system", "ion_system", 0, 0, 0);

                g_dh.map_ion(g_dh.a, "system-uncached", "system", 0, 0, 0);
                g_dh.map_ion(g_dh.a, "system-uncached", "ion_system", 0, 0, 0);

                if (!strcmp(g_dh.heap, "ion_mm") || !strcmp(g_dh.heap, "mtk_mm")) {
                    g_dh.heap = "mtk_mm";
                }
            }
        }
    }
}

static int wsi_dh_alloc(size_t len) {
    if (!g_dh.on) return -1;

    int fd = -1;

    fd = g_dh.alloc(g_dh.a, g_dh.heap, len, 0, 0);
    if (fd >= 0) return fd;

    if (strcmp(g_dh.heap, "mtk_mm")) {
        fd = g_dh.alloc(g_dh.a, "mtk_mm", len, 0, 0);
        if (fd >= 0) return fd;
    }

    if (g_dh.alloc_sys) {
        fd = g_dh.alloc_sys(g_dh.a, 0, len, 0, 0);
        if (fd >= 0) return fd;
    }

    return fd;
}

static VkResult wsi_zc_image_dh(wsi_swapchain* s, const VkSwapchainCreateInfoKHR* ci, uint32_t i) {
    VkDevice dev = s->dev;
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;

    uint32_t pitch = (s->ext.width * 4 + 63u) & ~63u;
    VkSubresourceLayout pl = { .offset = 0, .size = 0, .rowPitch = pitch };
    VkImageDrmFormatModifierExplicitCreateInfoEXT mod = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
        .drmFormatModifier = 0,
        .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &pl };
    VkExternalMemoryImageCreateInfo emi = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };

    VkFormat vf[] = {
        VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB
    };
    VkImageFormatListCreateInfo fl = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
        .pNext = &emi, .viewFormatCount = sizeof(vf)/sizeof(vf[0]), .pViewFormats = vf };
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = s->fmt,
        .extent = { s->ext.width, s->ext.height, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = ci->imageUsage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };

    int got_mod = 0;
    for (int att = 0; att < 4; att++) {
        int mod_on = att < 2, mut = !(att & 1);
        const void* tail = mut ? (const void*)&fl : (const void*)&emi;
        mod.pNext = tail;
        ici.pNext = mod_on ? (const void*)&mod : tail;
        ici.flags = mut ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
        ici.tiling = mod_on ? VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT : VK_IMAGE_TILING_LINEAR;
        s->img[i] = VK_NULL_HANDLE;
        r = w.CreateImage(dev, &ici, NULL, &s->img[i]);
        if (!r) { got_mod = mod_on; break; }
        if (wsi_dbg_enabled()) {
            fprintf(stderr, "vulkan_debug: dma-buf CreateImage (%s, mutable=%d) failed (%d)\n",
                    mod_on ? "drm-modifier linear" : "tiling linear", mut, r);
        }
        s->img[i] = VK_NULL_HANDLE;
    }
    if (r) return r;

    VkMemoryRequirements mr;
    w.GetImageMemoryRequirements(dev, s->img[i], &mr);
    VkDeviceSize rowPitch = pitch;
    if (!got_mod) {
        VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
        VkSubresourceLayout lay;
        w.GetImageSubresourceLayout(dev, s->img[i], &sub, &lay);
        if (lay.offset != 0) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        rowPitch = lay.rowPitch;
    }
    if (rowPitch < (VkDeviceSize)s->ext.width * 4 || rowPitch > 0xffff)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;

    size_t need = (size_t)rowPitch * s->ext.height;
    size_t len = (size_t)mr.size > need ? (size_t)mr.size : need;
    len = (len + 4095) & ~(size_t)4095;
    int fd = wsi_dh_alloc(len);
    if (fd < 0) { fprintf(stderr, "vulkan_error:: dma-buf alloc of %zu bytes failed\n", len); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    int vfd = dup(fd);
    if (vfd < 0) { close(fd); return VK_ERROR_OUT_OF_HOST_MEMORY; }

    uint32_t bits = mr.memoryTypeBits;
    if (w.GetMemoryFdPropertiesKHR) {
        VkMemoryFdPropertiesKHR fp = { .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
        if (!w.GetMemoryFdPropertiesKHR(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, vfd, &fp))
            bits &= fp.memoryTypeBits;
    }
    if (!bits) { close(fd); close(vfd); return VK_ERROR_FORMAT_NOT_SUPPORTED; }

    VkImportMemoryFdInfoKHR imp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = vfd };
    VkMemoryDedicatedAllocateInfo ded = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = &imp, .image = s->img[i] };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ded,
        .allocationSize = len, .memoryTypeIndex = (uint32_t)__builtin_ctz(bits) };
    if ((r = w.AllocateMemory(dev, &mai, NULL, &s->imem[i]))) {
        fprintf(stderr, "vulkan_error:: dma-buf import (AllocateMemory) failed (%d)\n", r);
        s->imem[i] = VK_NULL_HANDLE;
        close(fd); close(vfd);
        return r;
    }
    if ((r = w.BindImageMemory(dev, s->img[i], s->imem[i], 0))) { close(fd); return r; }

    if (wsi_import_fd(s, i, fd, len, (uint32_t)rowPitch)) {
        fprintf(stderr, "vulkan_error:: dma-buf import into display server rejected\n");
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    return VK_SUCCESS;
}

static VkResult wsi_build_zc(wsi_swapchain* s, const VkSwapchainCreateInfoKHR* ci) {
    if (!g_zc_ok) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (s->surf->kind == WSI_WAYLAND) {
        if (!s->surf->dmabuf_ok) return VK_ERROR_FEATURE_NOT_PRESENT;
    } else if (s->surf->kind != WSI_DISPLAY) {
        xcb_connection_t* cn = s->surf->conn;
        xcb_dri3_query_version_reply_t* dv =
            xcb_dri3_query_version_reply(cn, xcb_dri3_query_version(cn, 1, 0), NULL);
        if (!dv) return VK_ERROR_FEATURE_NOT_PRESENT;
        free(dv);
    }

    VkDevice dev = s->dev;
    VkResult r;
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if ((r = w.CreateFence(dev, &fci, NULL, &s->fence))) return r;

    uint64_t ahb_usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                         AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
    const char* lm = getenv("VULKAN_AHB_LINEAR");
    if (lm && !strcmp(lm, "vendor3"))
        ahb_usage |= AHARDWAREBUFFER_USAGE_VENDOR_3;
    else if (lm && !strcmp(lm, "none"))
        ;
    else
        ahb_usage |= AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;

    for (uint32_t i = 0; i < s->n; i++) {
        if (g_dh.on) {
            if ((r = wsi_zc_image_dh(s, ci, i))) return r;
            continue;
        }

        uint32_t ahb_fmt = (s->fmt == VK_FORMAT_B8G8R8A8_UNORM || s->fmt == VK_FORMAT_B8G8R8A8_SRGB)
                           ? AHARDWAREBUFFER_FORMAT_B8G8R8A8_UNORM
                           : AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;

        AHardwareBuffer_Desc d = {
            .width  = s->ext.width,
            .height = s->ext.height,
            .layers = 1,
            .format = ahb_fmt,
            .usage  = ahb_usage
        };

        if (g_ahb.alloc(&d, &s->ahb[i]) || !s->ahb[i]) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        AHardwareBuffer_Desc got; g_ahb.describe(s->ahb[i], &got);
        const wsi_nh_t* nh = g_ahb.nh(s->ahb[i]);
        if (!nh) return VK_ERROR_INITIALIZATION_FAILED;

        if (s->surf->kind != WSI_DISPLAY) {
            for (int k = 0; k < nh->numFds && !WSI_HAS_BUF(s, i); k++) {
                off_t real = lseek(nh->data[k], 0, SEEK_END);
                lseek(nh->data[k], 0, SEEK_SET);
                if (wsi_dbg_enabled())
                    fprintf(stderr, "vulkan_debug: ahb fd[%d] size=%lld linear_need=%llu\n",
                            k, (long long)real,
                            (unsigned long long)got.stride * 4 * got.height);
                if (real <= 0) continue;
                int fd = dup(nh->data[k]);
                if (fd < 0) continue;
                wsi_import_fd(s, i, fd, (size_t)real, got.stride * 4);
            }
            if (!WSI_HAS_BUF(s, i)) return VK_ERROR_INITIALIZATION_FAILED;
        }

        VkAndroidHardwareBufferFormatPropertiesANDROID fp = {
            .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID };
        VkAndroidHardwareBufferPropertiesANDROID ap = {
            .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, .pNext = &fp };
        if ((r = w.GetAndroidHardwareBufferPropertiesANDROID(dev, s->ahb[i], &ap))) return r;
        if (!ap.memoryTypeBits)
            return VK_ERROR_FORMAT_NOT_SUPPORTED;

        VkExternalMemoryImageCreateInfo emi = {
            .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID };

        VkFormat vf[] = {
            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB
        };
        VkImageFormatListCreateInfo fl = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
            .pNext = &emi, .viewFormatCount = sizeof(vf)/sizeof(vf[0]), .pViewFormats = vf };
        VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &fl,
            .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
            .imageType = VK_IMAGE_TYPE_2D, .format = s->fmt,
            .extent = { s->ext.width, s->ext.height, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = ci->imageUsage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
        if ((r = w.CreateImage(dev, &ici, NULL, &s->img[i]))) return r;

        VkImportAndroidHardwareBufferInfoANDROID imp = {
            .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
            .buffer = s->ahb[i] };
        VkMemoryDedicatedAllocateInfo ded = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
            .pNext = &imp, .image = s->img[i] };
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ded,
            .allocationSize = ap.allocationSize,
            .memoryTypeIndex = (uint32_t)__builtin_ctz(ap.memoryTypeBits) };
        if ((r = w.AllocateMemory(dev, &mai, NULL, &s->imem[i]))) return r;
        if ((r = w.BindImageMemory(dev, s->img[i], s->imem[i], 0))) return r;
    }
    s->zc = 1;

    if (!getenv("VULKAN_SYNC") && w.GetSemaphoreFdKHR && s->surf->kind == WSI_XCB) {
        VkExportSemaphoreCreateInfo esi = {
            .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
        VkSemaphoreCreateInfo xsci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = &esi };
        for (uint32_t i = 0; i < s->n; i++)
            if ((r = w.CreateSemaphore(dev, &xsci, NULL, &s->isemaphore[i]))) return r;
        pthread_mutex_init(&s->mu, NULL);
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&s->cv, &ca);
        pthread_condattr_destroy(&ca);
        s->wfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (pthread_create(&s->th, NULL, wsi_worker, s)) {
            if (s->wfd >= 0) { close(s->wfd); s->wfd = -1; }
            pthread_mutex_destroy(&s->mu);
            pthread_cond_destroy(&s->cv);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        s->async = 1;
    }
    return VK_SUCCESS;
}
#endif

static VkResult wsi_build_cpu(wsi_swapchain* s, const VkSwapchainCreateInfoKHR* ci) {
    VkDevice dev = s->dev;
    VkResult r;
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = g_c->qfi };
    if ((r = w.CreateCommandPool(dev, &pci, NULL, &s->pool))) return r;
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if ((r = w.CreateFence(dev, &fci, NULL, &s->fence))) return r;

    VkDeviceSize bsize = (VkDeviceSize)s->ext.width * s->ext.height * 4;
    s->coherent = 1;

    int mut = (ci->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0;
    VkImageFormatListCreateInfo mfl; int have_mfl = 0;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)ci->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
            mfl = *(const VkImageFormatListCreateInfo*)p;
            mfl.pNext = NULL;
            have_mfl = 1;
            break;
        }

    for (uint32_t i = 0; i < s->n; i++) {
        VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = (mut && have_mfl) ? &mfl : NULL,
            .flags = mut ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
            .imageType = VK_IMAGE_TYPE_2D, .format = s->fmt,
            .extent = { s->ext.width, s->ext.height, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = ci->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
        if ((r = w.CreateImage(dev, &ici, NULL, &s->img[i]))) return r;
        VkMemoryRequirements ir; w.GetImageMemoryRequirements(dev, s->img[i], &ir);
        uint32_t it = wsi_find_mem(ir.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (it == UINT32_MAX) it = wsi_find_mem(ir.memoryTypeBits, 0);
        if (it == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkMemoryAllocateInfo iai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = ir.size, .memoryTypeIndex = it };
        if ((r = w.AllocateMemory(dev, &iai, NULL, &s->imem[i]))) return r;
        if ((r = w.BindImageMemory(dev, s->img[i], s->imem[i], 0))) return r;

        VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = bsize, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
        if ((r = w.CreateBuffer(dev, &bci, NULL, &s->buf[i]))) return r;
        VkMemoryRequirements br; w.GetBufferMemoryRequirements(dev, s->buf[i], &br);
        uint32_t bt = wsi_find_mem(br.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (bt == UINT32_MAX) {
            s->coherent = 0;
            bt = wsi_find_mem(br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        }
        if (bt == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkMemoryAllocateInfo bai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = br.size, .memoryTypeIndex = bt };
        if ((r = w.AllocateMemory(dev, &bai, NULL, &s->bmem[i]))) return r;
        if ((r = w.BindBufferMemory(dev, s->buf[i], s->bmem[i], 0))) return r;
        void* m = NULL;
        if ((r = w.MapMemory(dev, s->bmem[i], 0, VK_WHOLE_SIZE, 0, &m))) return r;
        s->map[i] = (uint8_t*)m;

        VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = s->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        if ((r = w.AllocateCommandBuffers(dev, &cai, &s->cmd[i]))) return r;
        VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        if ((r = w.BeginCommandBuffer(s->cmd[i], &cbi))) return r;

        VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageMemoryBarrier b1 = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->img[i], .subresourceRange = rng };
        w.CmdPipelineBarrier(s->cmd[i], VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
        VkBufferImageCopy reg = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageExtent = { s->ext.width, s->ext.height, 1 } };
        w.CmdCopyImageToBuffer(s->cmd[i], s->img[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            s->buf[i], 1, &reg);
        VkImageMemoryBarrier b2 = b1;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b2.dstAccessMask = 0;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkBufferMemoryBarrier bb = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = s->buf[i], .offset = 0, .size = VK_WHOLE_SIZE };
        w.CmdPipelineBarrier(s->cmd[i], VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, NULL, 1, &bb, 1, &b2);
        if ((r = w.EndCommandBuffer(s->cmd[i]))) return r;
    }
    s->zc = 0;
#ifndef _WIN32
    if (s->surf->kind == WSI_XCB) wsi_shm_setup(s);
    else if (s->surf->kind == WSI_WAYLAND && (r = wsi_wl_shm_setup(s))) return r;
#endif
    return VK_SUCCESS;
}

static VkResult wsi_build_headless(wsi_swapchain* s, const VkSwapchainCreateInfoKHR* ci) {
    VkDevice dev = s->dev;
    VkResult r;
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if ((r = w.CreateFence(dev, &fci, NULL, &s->fence))) return r;

    int mut = (ci->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0;
    VkImageFormatListCreateInfo mfl; int have_mfl = 0;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)ci->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
            mfl = *(const VkImageFormatListCreateInfo*)p;
            mfl.pNext = NULL;
            have_mfl = 1;
            break;
        }

    for (uint32_t i = 0; i < s->n; i++) {
        VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = (mut && have_mfl) ? &mfl : NULL,
            .flags = mut ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
            .imageType = VK_IMAGE_TYPE_2D, .format = s->fmt,
            .extent = { s->ext.width, s->ext.height, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = ci->imageUsage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
        if ((r = w.CreateImage(dev, &ici, NULL, &s->img[i]))) return r;
        VkMemoryRequirements ir; w.GetImageMemoryRequirements(dev, s->img[i], &ir);
        uint32_t it = wsi_find_mem(ir.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (it == UINT32_MAX) it = wsi_find_mem(ir.memoryTypeBits, 0);
        if (it == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkMemoryAllocateInfo iai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = ir.size, .memoryTypeIndex = it };
        if ((r = w.AllocateMemory(dev, &iai, NULL, &s->imem[i]))) return r;
        if ((r = w.BindImageMemory(dev, s->img[i], s->imem[i], 0))) return r;
    }
    s->zc = 0;
    return VK_SUCCESS;
}

static void wsi_dump_ppm(wsi_swapchain* s, uint32_t idx) {
    const char* dir = getenv("VULKAN_HEADLESS_DUMP");
    if (!dir || !*dir || !s->map[idx]) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/frame_%06u.ppm", dir, s->dump_n++);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    uint32_t W = s->ext.width, H = s->ext.height;
    int bgr = s->fmt == VK_FORMAT_B8G8R8A8_UNORM || s->fmt == VK_FORMAT_B8G8R8A8_SRGB;
    uint8_t* row = malloc((size_t)W * 3);
    if (row) {
        fprintf(f, "P6\n%u %u\n255\n", W, H);
        for (uint32_t y = 0; y < H; y++) {
            const uint8_t* src = s->map[idx] + (size_t)y * W * 4;
            for (uint32_t x = 0; x < W; x++) {
                row[x * 3 + 0] = src[x * 4 + (bgr ? 2 : 0)];
                row[x * 3 + 1] = src[x * 4 + 1];
                row[x * 3 + 2] = src[x * 4 + (bgr ? 0 : 2)];
            }
            fwrite(row, 1, (size_t)W * 3, f);
        }
        free(row);
    }
    fclose(f);
}

#ifdef _WIN32
static void wsi_win32_present(wsi_swapchain* s, uint32_t idx) {
    /* Top-down 32-bit DIB matches BGRA swapchain memory directly */
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = (LONG)s->ext.width;
    bi.bmiHeader.biHeight = -(LONG)s->ext.height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(s->surf->hwnd);
    SetDIBitsToDevice(dc, 0, 0, s->ext.width, s->ext.height, 0, 0, 0,
                      s->ext.height, s->map[idx], &bi, DIB_RGB_COLORS);
    ReleaseDC(s->surf->hwnd, dc);
    if (s->mode == VK_PRESENT_MODE_FIFO_KHR) DwmFlush();
}
#endif

static VkResult VKAPI_CALL wsi_CreateSwapchainKHR(VkDevice dev,
        const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSwapchainKHR* out) {
    (void)a;
    if (ci->oldSwapchain != VK_NULL_HANDLE) {
        wsi_swapchain* old_s = (wsi_swapchain*)WSI_H2P(ci->oldSwapchain);
        if (old_s) {
            wsi_stop_worker(old_s);
        }
    }

    wsi_swapchain* s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    wsi_setup(s, dev, ci);
    if (!s->surf) { free(s); return VK_ERROR_SURFACE_LOST_KHR; }

    int headless = s->surf->kind == WSI_HEADLESS;
    const char* hd = getenv("VULKAN_HEADLESS_DUMP");
    int dump = headless && hd && *hd;
    int force_cpu = headless || s->surf->kind == WSI_WIN32 || getenv("VULKAN_CPU") != NULL;
    VkResult r = VK_ERROR_FEATURE_NOT_PRESENT;
#ifndef _WIN32
    if (!force_cpu) r = wsi_build_zc(s, ci);
#endif
    if (r) {
        if (!force_cpu && wsi_dbg_enabled()) {
            fprintf(stderr, "vulkan_debug: zero-copy unavailable (%d), falling back to CPU copy\n", r);
        }
        wsi_stop_worker(s);
        wsi_release(s);
        wsi_setup(s, dev, ci);
        r = (headless && !dump) ? wsi_build_headless(s, ci) : wsi_build_cpu(s, ci);
    }
    if (r) {
        fprintf(stderr, "vulkan_error:: CreateSwapchain failed (%d)\n", r);
        wsi_free_swapchain(s);
        return r;
    }
    if (wsi_dbg_enabled()) {
        char mode[64];
        if (headless) snprintf(mode, sizeof mode, "HEADLESS%s", dump ? " (PPM dump)" : "");
#ifndef _WIN32
        else if (s->zc) {
            const char* src = g_dh.on ? "dma-buf" : "AHB";
            const char* disp = s->surf->kind == WSI_WAYLAND ? "linux-dmabuf" : "DRI3";
            snprintf(mode, sizeof mode, "ZERO-COPY %s (%s + %s)",
                     s->async ? "async" : "sync", src, disp);
        } else {
            snprintf(mode, sizeof mode, "CPU copy%s", s->shm_ptr ? " (MIT-SHM)" : "");
        }
#else
        else snprintf(mode, sizeof mode, "CPU copy (Win32 DIB)");
#endif
        fprintf(stderr, "vulkan_debug: mode %s, %u images %ux%u\n", mode, s->n, s->ext.width, s->ext.height);
    }
    *out = (VkSwapchainKHR)(uintptr_t)s;
    return VK_SUCCESS;
}

static void VKAPI_CALL wsi_DestroySwapchainKHR(VkDevice d, VkSwapchainKHR sc,
        const VkAllocationCallbacks* a) {
    (void)d; (void)a;
    wsi_swapchain* s = (wsi_swapchain*)WSI_H2P(sc);
    if (s) wsi_free_swapchain(s);
}

static VkResult VKAPI_CALL wsi_GetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR sc,
        uint32_t* n, VkImage* imgs) {
    (void)d;
    wsi_swapchain* s = (wsi_swapchain*)WSI_H2P(sc);
    if (!imgs) { *n = s->n; return VK_SUCCESS; }
    uint32_t k = *n < s->n ? *n : s->n;
    for (uint32_t i = 0; i < k; i++) imgs[i] = s->img[i];
    VkResult r = k < s->n ? VK_INCOMPLETE : VK_SUCCESS;
    *n = k;
    return r;
}

#ifndef _WIN32
static int wsi_pick_free(wsi_swapchain* s) {
    for (uint32_t j = 0; j < s->n; j++) {
        uint32_t k = (s->next + j) % s->n;
        if (s->state[k] == 0) return (int)k;
    }
    return -1;
}
#endif

static VkResult VKAPI_CALL wsi_AcquireNextImageKHR(VkDevice d, VkSwapchainKHR sc,
        uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t* idx) {
    (void)d; (void)timeout;
    wsi_swapchain* s = (wsi_swapchain*)WSI_H2P(sc);
    if (__atomic_load_n(&s->stale, __ATOMIC_RELAXED)) return VK_ERROR_OUT_OF_DATE_KHR;

#ifndef _WIN32
    if (s->async) {
        pthread_mutex_lock(&s->mu);
        int k = wsi_pick_free(s);
        if (k < 0) {
            if (timeout == 0) { pthread_mutex_unlock(&s->mu); return VK_NOT_READY; }
            struct timespec dl = { 0, 0 };
            if (timeout != UINT64_MAX) {
                uint64_t ns = timeout > 60000000000ull ? 60000000000ull : timeout;
                clock_gettime(CLOCK_MONOTONIC, &dl);
                dl.tv_sec  += (time_t)(ns / 1000000000ull);
                dl.tv_nsec += (long)(ns % 1000000000ull);
                if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
            }
            while ((k = wsi_pick_free(s)) < 0) {
                int e = timeout == UINT64_MAX ? pthread_cond_wait(&s->cv, &s->mu)
                                              : pthread_cond_timedwait(&s->cv, &s->mu, &dl);
                if (e == ETIMEDOUT) { pthread_mutex_unlock(&s->mu); return VK_TIMEOUT; }
            }
        }
        s->state[k] = 1;
        s->next = ((uint32_t)k + 1) % s->n;
        pthread_mutex_unlock(&s->mu);
        *idx = (uint32_t)k;
    } else if (s->surf->kind == WSI_WAYLAND) {
        VkResult wr = wsi_wl_acquire(s, timeout, idx);
        if (wr) return wr;
    } else
#endif
    {
        *idx = s->next;
        s->next = (s->next + 1) % s->n;
    }
    if (sem || fence) {
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .signalSemaphoreCount = sem ? 1 : 0, .pSignalSemaphores = &sem };
        return w.QueueSubmit(g_c->queue, 1, &si, fence);
    }
    return VK_SUCCESS;
}

#ifndef _WIN32
static void wsi_put(wsi_swapchain* s, const uint8_t* px) {
    wsi_surface* sf = s->surf;

    if (s->shm_ptr) {
        memcpy(s->shm_ptr, px, s->shm_size);
        xcb_shm_put_image(sf->conn, sf->win, sf->gc,
                          s->ext.width, s->ext.height,
                          0, 0, s->ext.width, s->ext.height,
                          0, 0, 24, XCB_IMAGE_FORMAT_Z_PIXMAP,
                          0, s->shm_seg, 0);
        xcb_flush(sf->conn);
        free(xcb_get_input_focus_reply(sf->conn, xcb_get_input_focus(sf->conn), NULL));
        return;
    }

    uint32_t stride = s->ext.width * 4;
    uint32_t maxb = xcb_get_maximum_request_length(sf->conn) * 4;
    maxb = maxb > 64 ? maxb - 64 : maxb;
    uint32_t rows = maxb / stride;
    if (rows < 1) rows = 1;
    for (uint32_t y = 0; y < s->ext.height; y += rows) {
        uint32_t n = s->ext.height - y < rows ? s->ext.height - y : rows;
        xcb_put_image(sf->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, sf->win, sf->gc,
                      s->ext.width, n, 0, y, 0, 24, n * stride, px + (size_t)y * stride);
    }
    xcb_flush(sf->conn);
}
#endif

static void wsi_signal_present_fence(VkQueue q, VkFence f) {
    if (!f) return;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    w.QueueSubmit(q, 1, &si, f);
}

typedef int (*wsi_drm_present_fn)(AHardwareBuffer*, uint32_t, uint32_t, uint32_t);
static wsi_drm_present_fn wsi_drm_present_sym(void) {
    static int tried;
    static wsi_drm_present_fn fn;
    if (tried) return fn;
    tried = 1;
    void* h = shim_dlopen("libdrm.so.2", RTLD_NOW);
    if (!h) h = shim_dlopen("libdrm.so", RTLD_NOW);
    if (h) fn = (wsi_drm_present_fn)shim_dlsym(h, "drm_ahb_present");
    if (!fn && wsi_dbg_enabled())
        fprintf(stderr, "vulkan_debug: display present needs libdrm_ahb (drm_ahb_present)\n");
    return fn;
}
static void wsi_display_release(wsi_swapchain* s) {
    void* h = shim_dlopen("libdrm.so.2", RTLD_NOW);
    if (!h) h = shim_dlopen("libdrm.so", RTLD_NOW);
    void (*un)(AHardwareBuffer*) = h ? (void (*)(AHardwareBuffer*))
        shim_dlsym(h, "drm_ahb_unregister") : NULL;
    if (!un) return;
    for (uint32_t i = 0; i < s->n; i++) if (s->ahb[i]) un(s->ahb[i]);
}
static void wsi_display_present(wsi_swapchain* s, uint32_t idx) {
    wsi_drm_present_fn fn = wsi_drm_present_sym();
    if (!fn || !s->ahb[idx]) return;
    /* ARGB8888: the AHB is B,G,R,A in memory (opaque alpha is fine). */
    fn(s->ahb[idx], s->ext.width, s->ext.height, 0x34325241u);
}

static VkResult VKAPI_CALL wsi_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR* pi) {
    VkResult worst = VK_SUCCESS;
    VkPipelineStageFlags stages[16];
    for (int i = 0; i < 16; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    uint32_t nw = pi->waitSemaphoreCount > 16 ? 16 : pi->waitSemaphoreCount;

    const VkSwapchainPresentFenceInfoKHR* pfi = NULL;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)pi->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR)
            pfi = (const VkSwapchainPresentFenceInfoKHR*)p;

    for (uint32_t i = 0; i < pi->swapchainCount; i++) {
        wsi_swapchain* s = (wsi_swapchain*)WSI_H2P(pi->pSwapchains[i]);
        uint32_t idx = pi->pImageIndices[i];
        VkFence pf = (pfi && pfi->pFences) ? pfi->pFences[i] : VK_NULL_HANDLE;

#ifdef _WIN32
        /* Detect client resize directly since Win32 has no background worker */
        if (s->surf && s->surf->kind == WSI_WIN32) {
            RECT wr;
            if (GetClientRect(s->surf->hwnd, &wr)) {
                uint32_t cw = (uint32_t)(wr.right - wr.left);
                uint32_t ch = (uint32_t)(wr.bottom - wr.top);
                if (cw != s->base.width || ch != s->base.height)
                    __atomic_store_n(&s->stale, 1, __ATOMIC_RELAXED);
            }
        }
#endif

        if (__atomic_load_n(&s->stale, __ATOMIC_RELAXED)) {
            wsi_signal_present_fence(q, pf);
            if (pi->pResults) pi->pResults[i] = VK_SUBOPTIMAL_KHR;
            if (worst == VK_SUCCESS) worst = VK_SUBOPTIMAL_KHR;
            continue;
        }

        VkResult r;
#ifndef _WIN32
        int is_async = s->async;
#else
        int is_async = 0;
#endif
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = i == 0 ? nw : 0,
            .pWaitSemaphores = pi->pWaitSemaphores, .pWaitDstStageMask = stages,
#ifndef _WIN32
            .signalSemaphoreCount = is_async ? 1 : 0,
            .pSignalSemaphores = is_async ? &s->isemaphore[idx] : NULL,
#endif
            .commandBufferCount = s->cmd[idx] ? 1 : 0,
            .pCommandBuffers = s->cmd[idx] ? &s->cmd[idx] : NULL };

#ifndef _WIN32
        if (is_async) {
            VkFence sf = (pi->swapchainCount == 1) ? pf : VK_NULL_HANDLE;
            r = w.QueueSubmit(q, 1, &si, sf);
            s->sfd[idx] = -2;
            if (!r) {
                VkSemaphoreGetFdInfoKHR gi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                    .semaphore = s->isemaphore[idx],
                    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
                int fd = -2;
                if (!w.GetSemaphoreFdKHR(s->dev, &gi, &fd)) s->sfd[idx] = fd;
                if (s->sfd[idx] == -2) w.DeviceWaitIdle(s->dev);

                pthread_mutex_lock(&s->mu);
                s->state[idx] = 2;
                s->q[(s->qh + s->qn) % WSI_MAX_IMG] = idx;
                s->qn++;
                pthread_cond_broadcast(&s->cv);
                pthread_mutex_unlock(&s->mu);
                uint64_t one = 1;
                if (s->wfd >= 0 && write(s->wfd, &one, sizeof one) < 0) { }
            } else {
                pthread_mutex_lock(&s->mu);
                s->state[idx] = 0;
                pthread_cond_broadcast(&s->cv);
                pthread_mutex_unlock(&s->mu);
            }

            if (!sf || r) wsi_signal_present_fence(q, pf);
            if (pi->pResults) pi->pResults[i] = r;
            if (r && (!worst || (r < 0 && worst > 0))) worst = r;
            continue;
        }
#endif

        w.ResetFences(s->dev, 1, &s->fence);
        r = w.QueueSubmit(q, 1, &si, s->fence);
        if (!r) r = w.WaitForFences(s->dev, 1, &s->fence, VK_TRUE, 5000000000ull);
        if (!r) {
            if (s->surf->kind == WSI_DISPLAY) {
                wsi_display_present(s, idx);
            } else if (s->surf->kind == WSI_HEADLESS) {
                if (s->map[idx]) {
                    if (!s->coherent) {
                        VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                            .memory = s->bmem[idx], .offset = 0, .size = VK_WHOLE_SIZE };
                        w.InvalidateMappedMemoryRanges(s->dev, 1, &mr);
                    }
                    wsi_dump_ppm(s, idx);
                }
#ifndef _WIN32
            } else if (s->surf->kind == WSI_WAYLAND) {
                wsi_wl_present(s, idx);
            } else if (s->zc) {
                xcb_copy_area(s->surf->conn, s->pm[idx], s->surf->win, s->surf->gc,
                              0, 0, 0, 0, s->ext.width, s->ext.height);
                xcb_flush(s->surf->conn);
            } else {
                if (!s->coherent) {
                    VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                        .memory = s->bmem[idx], .offset = 0, .size = VK_WHOLE_SIZE };
                    w.InvalidateMappedMemoryRanges(s->dev, 1, &mr);
                }
                wsi_put(s, s->map[idx]);
            }
#else
            } else if (s->surf->kind == WSI_WIN32) {
                if (!s->coherent) {
                    VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                        .memory = s->bmem[idx], .offset = 0, .size = VK_WHOLE_SIZE };
                    w.InvalidateMappedMemoryRanges(s->dev, 1, &mr);
                }
                wsi_win32_present(s, idx);
            }
#endif
        }
#ifndef _WIN32
        if (r && s->surf->kind == WSI_WAYLAND)
            __atomic_store_n(&s->wl_state[idx], 0, __ATOMIC_RELEASE);
#endif
        wsi_signal_present_fence(q, pf);
        if (pi->pResults) pi->pResults[i] = r;
        if (r && (!worst || (r < 0 && worst > 0))) worst = r;
    }
    return worst;
}

static int wsi_load(mali_ctx* c);

#ifdef WSI_XLIB
static VkResult VKAPI_CALL wsi_CreateXlibSurfaceKHR(VkInstance i,
        const VkXlibSurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    VkXcbSurfaceCreateInfoKHR x = { .sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
        .connection = XGetXCBConnection(ci->dpy), .window = (xcb_window_t)ci->window };
    return wsi_CreateXcbSurfaceKHR(i, &x, a, out);
}
static VkBool32 VKAPI_CALL wsi_GetXlibPresentationSupportKHR(VkPhysicalDevice pd,
        uint32_t qf, Display* d, VisualID v) {
    (void)pd; (void)qf; (void)d; (void)v;
    return VK_TRUE;
}
#endif

static VkResult VKAPI_CALL wsi_GetDeviceGroupPresentCapabilitiesKHR(VkDevice d,
        VkDeviceGroupPresentCapabilitiesKHR* c) {
    (void)d;
    memset(c->presentMask, 0, sizeof c->presentMask);
    c->presentMask[0] = 1;
    c->modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_GetDeviceGroupSurfacePresentModesKHR(VkDevice d, VkSurfaceKHR s,
        VkDeviceGroupPresentModeFlagsKHR* modes) {
    (void)d; (void)s;
    *modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_GetPhysicalDevicePresentRectanglesKHR(VkPhysicalDevice pd,
        VkSurfaceKHR s, uint32_t* n, VkRect2D* rects) {
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = wsi_GetPDSurfaceCapabilitiesKHR(pd, s, &caps);
    if (r) return r;
    if (!rects) { *n = 1; return VK_SUCCESS; }
    if (*n < 1) return VK_INCOMPLETE;
    rects[0].offset.x = 0;
    rects[0].offset.y = 0;
    rects[0].extent = caps.currentExtent;
    *n = 1;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_GetPDSurfaceCapabilities2KHR(VkPhysicalDevice pd,
        const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* caps) {
    VkResult r = wsi_GetPDSurfaceCapabilitiesKHR(pd, info->surface, &caps->surfaceCapabilities);
    if (r) return r;

    VkPresentModeKHR qm = VK_PRESENT_MODE_FIFO_KHR;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)info->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR)
            qm = ((const VkSurfacePresentModeKHR*)p)->presentMode;

    VkResult res = VK_SUCCESS;
    for (VkBaseOutStructure* p = (VkBaseOutStructure*)caps->pNext; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR) {
            VkSurfacePresentScalingCapabilitiesKHR* sc = (VkSurfacePresentScalingCapabilitiesKHR*)p;
            sc->supportedPresentScaling  = VK_PRESENT_SCALING_ONE_TO_ONE_BIT_KHR;
            sc->supportedPresentGravityX = VK_PRESENT_GRAVITY_MIN_BIT_KHR;
            sc->supportedPresentGravityY = VK_PRESENT_GRAVITY_MIN_BIT_KHR;
            sc->minScaledImageExtent = (VkExtent2D){ 1, 1 };
            sc->maxScaledImageExtent = (VkExtent2D){ 4096, 4096 };
        } else if (p->sType == VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR) {
            VkSurfacePresentModeCompatibilityKHR* pc = (VkSurfacePresentModeCompatibilityKHR*)p;
            static const VkPresentModeKHR all[3] = {
                VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR };
            VkPresentModeKHR list[3]; uint32_t tot = 0;
            list[tot++] = qm;
            for (int k = 0; k < 3; k++) if (all[k] != qm) list[tot++] = all[k];
            if (!pc->pPresentModes) pc->presentModeCount = tot;
            else {
                uint32_t k = pc->presentModeCount < tot ? pc->presentModeCount : tot;
                for (uint32_t i = 0; i < k; i++) pc->pPresentModes[i] = list[i];
                if (k < tot) res = VK_INCOMPLETE;
                pc->presentModeCount = k;
            }
        }
    }
    return res;
}

static VkResult VKAPI_CALL wsi_GetPDSurfaceFormats2KHR(VkPhysicalDevice pd,
        const VkPhysicalDeviceSurfaceInfo2KHR* info, uint32_t* n, VkSurfaceFormat2KHR* f) {
    if (!f) return wsi_GetPDSurfaceFormatsKHR(pd, info->surface, n, NULL);
    VkSurfaceFormatKHR tmp[WSI_N_SURF_FMTS];
    uint32_t k = *n < WSI_N_SURF_FMTS ? *n : (uint32_t)WSI_N_SURF_FMTS;
    VkResult r = wsi_GetPDSurfaceFormatsKHR(pd, info->surface, &k, tmp);
    for (uint32_t i = 0; i < k; i++) f[i].surfaceFormat = tmp[i];
    *n = k;
    return r;
}

static VkResult VKAPI_CALL wsi_AcquireNextImage2KHR(VkDevice d,
        const VkAcquireNextImageInfoKHR* info, uint32_t* idx) {
    return wsi_AcquireNextImageKHR(d, info->swapchain, info->timeout,
                                   info->semaphore, info->fence, idx);
}

#define WSI_DISPLAY_HANDLE ((VkDisplayKHR)(uintptr_t)0x41)
#define WSI_DISPLAY_MODE   ((VkDisplayModeKHR)(uintptr_t)0x42)

static void wsi_disp_mode(uint32_t* w, uint32_t* h, uint32_t* r) {
    uint32_t W = 1280, H = 720, R = 60;
    const char* e = getenv("VK_DISPLAY_MODE");
    if (e && *e) sscanf(e, "%ux%u@%u", &W, &H, &R);
    if (w) *w = W; if (h) *h = H; if (r) *r = R;
}

static VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice pd,
        uint32_t* n, VkDisplayPropertiesKHR* p) {
    (void)pd;
    uint32_t W, H, R; wsi_disp_mode(&W, &H, &R);
    if (!p) { *n = 1; return VK_SUCCESS; }
    if (*n < 1) { *n = 1; return VK_INCOMPLETE; }
    p[0].display = WSI_DISPLAY_HANDLE;
    p[0].displayName = "AHB Display";
    p[0].physicalDimensions.width = (uint32_t)(W * 254 / 4200);
    p[0].physicalDimensions.height = (uint32_t)(H * 254 / 4200);
    p[0].physicalResolution.width = W;
    p[0].physicalResolution.height = H;
    p[0].supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    p[0].planeReorderPossible = VK_FALSE;
    p[0].persistentContent = VK_FALSE;
    *n = 1;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice pd,
        uint32_t* n, VkDisplayPlanePropertiesKHR* p) {
    (void)pd;
    if (!p) { *n = 1; return VK_SUCCESS; }
    if (*n < 1) { *n = 1; return VK_INCOMPLETE; }
    p[0].currentDisplay = WSI_DISPLAY_HANDLE;
    p[0].currentStackIndex = 0;
    *n = 1;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_GetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice pd,
        uint32_t plane, uint32_t* n, VkDisplayKHR* d) {
    (void)pd;
    if (plane != 0) { *n = 0; return VK_SUCCESS; }
    if (!d) { *n = 1; return VK_SUCCESS; }
    if (*n < 1) { *n = 1; return VK_INCOMPLETE; }
    d[0] = WSI_DISPLAY_HANDLE;
    *n = 1;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_GetDisplayModePropertiesKHR(VkPhysicalDevice pd, VkDisplayKHR d,
        uint32_t* n, VkDisplayModePropertiesKHR* p) {
    (void)pd;
    if (d != WSI_DISPLAY_HANDLE) { *n = 0; return VK_SUCCESS; }
    uint32_t W, H, R; wsi_disp_mode(&W, &H, &R);
    if (!p) { *n = 1; return VK_SUCCESS; }
    if (*n < 1) { *n = 1; return VK_INCOMPLETE; }
    p[0].displayMode = WSI_DISPLAY_MODE;
    p[0].parameters.visibleRegion.width = W;
    p[0].parameters.visibleRegion.height = H;
    p[0].parameters.refreshRate = R * 1000;
    *n = 1;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_CreateDisplayModeKHR(VkPhysicalDevice pd, VkDisplayKHR d,
        const VkDisplayModeCreateInfoKHR* ci, const VkAllocationCallbacks* a,
        VkDisplayModeKHR* out) {
    (void)pd; (void)ci; (void)a;
    if (d != WSI_DISPLAY_HANDLE || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = WSI_DISPLAY_MODE;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_GetDisplayPlaneCapabilitiesKHR(VkPhysicalDevice pd, VkDisplayModeKHR m,
        uint32_t plane, VkDisplayPlaneCapabilitiesKHR* c) {
    (void)pd;
    if (m != WSI_DISPLAY_MODE || plane != 0 || !c) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t W, H, R; wsi_disp_mode(&W, &H, &R);
    memset(c, 0, sizeof *c);
    c->supportedAlpha = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR |
                        VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR;
    c->minSrcPosition = (VkOffset2D){ 0, 0 };
    c->maxSrcPosition = (VkOffset2D){ 0, 0 };
    c->minSrcExtent = (VkExtent2D){ 1, 1 };
    c->maxSrcExtent = (VkExtent2D){ W, H };
    c->minDstPosition = (VkOffset2D){ 0, 0 };
    c->maxDstPosition = (VkOffset2D){ 0, 0 };
    c->minDstExtent = (VkExtent2D){ 1, 1 };
    c->maxDstExtent = (VkExtent2D){ W, H };
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_CreateDisplayPlaneSurfaceKHR(VkInstance i,
        const VkDisplaySurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSurfaceKHR* out) {
    (void)i; (void)a;
    if (!ci || !out || ci->displayMode != WSI_DISPLAY_MODE) return VK_ERROR_INITIALIZATION_FAILED;
    wsi_surface* s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->magic = WSI_SURF_MAGIC;
    s->kind = WSI_DISPLAY;
    wsi_disp_mode(&s->disp_w, &s->disp_h, NULL);
    if (ci->imageExtent.width && ci->imageExtent.height) {
        s->disp_w = ci->imageExtent.width;
        s->disp_h = ci->imageExtent.height;
    }
    *out = (VkSurfaceKHR)(uintptr_t)s;
    return VK_SUCCESS;
}

/* ---- VK_KHR_get_display_properties2 ---- */
static VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayProperties2KHR(VkPhysicalDevice pd,
        uint32_t* n, VkDisplayProperties2KHR* p) {
    return wsi_GetPhysicalDeviceDisplayPropertiesKHR(pd, n, p ? &p->displayProperties : NULL);
}
static VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayPlaneProperties2KHR(VkPhysicalDevice pd,
        uint32_t* n, VkDisplayPlaneProperties2KHR* p) {
    return wsi_GetPhysicalDeviceDisplayPlanePropertiesKHR(pd, n, p ? &p->displayPlaneProperties : NULL);
}
static VkResult VKAPI_CALL wsi_GetDisplayModeProperties2KHR(VkPhysicalDevice pd, VkDisplayKHR d,
        uint32_t* n, VkDisplayModeProperties2KHR* p) {
    return wsi_GetDisplayModePropertiesKHR(pd, d, n, p ? &p->displayModeProperties : NULL);
}
static VkResult VKAPI_CALL wsi_GetDisplayPlaneCapabilities2KHR(VkPhysicalDevice pd,
        const VkDisplayPlaneInfo2KHR* info, VkDisplayPlaneCapabilities2KHR* c) {
    return wsi_GetDisplayPlaneCapabilitiesKHR(pd, info->mode, info->planeIndex, &c->capabilities);
}

/* ---- VK_EXT_acquire_drm_display / VK_EXT_direct_mode_display ----
 * There is one emulated VkDisplayKHR; it maps to the first DRM connector. */
static uint32_t wsi_drm_connector(int fd) {
    static uint32_t (*fn)(int);
    if (!fn) {
        void* h = shim_dlopen("libdrm.so.2", RTLD_NOW);
        if (!h) h = shim_dlopen("libdrm.so", RTLD_NOW);
        if (h) fn = (uint32_t (*)(int))shim_dlsym(h, "drm_ahb_first_connector");
    }
    return fn ? fn(fd) : 0;
}
static VkResult VKAPI_CALL wsi_GetDrmDisplayEXT(VkPhysicalDevice pd, int32_t fd,
        uint32_t connector, VkDisplayKHR* d) {
    (void)pd;
    if (!connector || connector != wsi_drm_connector(fd)) {
        *d = VK_NULL_HANDLE;
        return VK_ERROR_UNKNOWN;
    }
    *d = WSI_DISPLAY_HANDLE;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_AcquireDrmDisplayEXT(VkPhysicalDevice pd, int32_t fd,
        VkDisplayKHR d) {
    (void)pd;
    if (d != WSI_DISPLAY_HANDLE || !wsi_drm_connector(fd)) return VK_ERROR_INITIALIZATION_FAILED;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL wsi_ReleaseDisplayEXT(VkPhysicalDevice pd, VkDisplayKHR d) {
    (void)pd; (void)d;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_CreateDebugReportCallbackEXT(VkInstance i,
        const VkDebugReportCallbackCreateInfoEXT* ci, const VkAllocationCallbacks* a,
        VkDebugReportCallbackEXT* out) {
    (void)i; (void)ci; (void)a;
    *out = (VkDebugReportCallbackEXT)(uintptr_t)1;
    return VK_SUCCESS;
}
static void VKAPI_CALL wsi_DestroyDebugReportCallbackEXT(VkInstance i,
        VkDebugReportCallbackEXT cb, const VkAllocationCallbacks* a) {
    (void)i; (void)cb; (void)a;
}
static void VKAPI_CALL wsi_DebugReportMessageEXT(VkInstance i, VkDebugReportFlagsEXT f,
        VkDebugReportObjectTypeEXT t, uint64_t o, size_t l, int32_t c, const char* p, const char* m) {
    (void)i; (void)f; (void)t; (void)o; (void)l; (void)c; (void)p; (void)m;
}
static VkResult VKAPI_CALL wsi_CreateDebugUtilsMessengerEXT(VkInstance i,
        const VkDebugUtilsMessengerCreateInfoEXT* ci, const VkAllocationCallbacks* a,
        VkDebugUtilsMessengerEXT* out) {
    (void)i; (void)ci; (void)a;
    *out = (VkDebugUtilsMessengerEXT)(uintptr_t)1;
    return VK_SUCCESS;
}
static void VKAPI_CALL wsi_DestroyDebugUtilsMessengerEXT(VkInstance i,
        VkDebugUtilsMessengerEXT m, const VkAllocationCallbacks* a) {
    (void)i; (void)m; (void)a;
}
static void VKAPI_CALL wsi_SubmitDebugUtilsMessageEXT(VkInstance i,
        VkDebugUtilsMessageSeverityFlagBitsEXT s, VkDebugUtilsMessageTypeFlagsEXT t,
        const VkDebugUtilsMessengerCallbackDataEXT* d) {
    (void)i; (void)s; (void)t; (void)d;
}
static VkResult VKAPI_CALL wsi_SetDebugUtilsObjectNameEXT(VkDevice d,
        const VkDebugUtilsObjectNameInfoEXT* n) { (void)d; (void)n; return VK_SUCCESS; }
static VkResult VKAPI_CALL wsi_SetDebugUtilsObjectTagEXT(VkDevice d,
        const VkDebugUtilsObjectTagInfoEXT* n) { (void)d; (void)n; return VK_SUCCESS; }
static void VKAPI_CALL wsi_QueueBeginDebugUtilsLabelEXT(VkQueue q, const VkDebugUtilsLabelEXT* l) { (void)q; (void)l; }
static void VKAPI_CALL wsi_QueueEndDebugUtilsLabelEXT(VkQueue q) { (void)q; }
static void VKAPI_CALL wsi_QueueInsertDebugUtilsLabelEXT(VkQueue q, const VkDebugUtilsLabelEXT* l) { (void)q; (void)l; }
static void VKAPI_CALL wsi_CmdBeginDebugUtilsLabelEXT(VkCommandBuffer c, const VkDebugUtilsLabelEXT* l) { (void)c; (void)l; }
static void VKAPI_CALL wsi_CmdEndDebugUtilsLabelEXT(VkCommandBuffer c) { (void)c; }
static void VKAPI_CALL wsi_CmdInsertDebugUtilsLabelEXT(VkCommandBuffer c, const VkDebugUtilsLabelEXT* l) { (void)c; (void)l; }

/* VK_EXT_physical_device_drm, backed by the fake nodes of libdrm_ahb */
typedef int (*wsi_drm_ids_fn)(int, int64_t*, int64_t*);
static wsi_drm_ids_fn wsi_drm_ids_sym(void) {
    static int tried;
    static wsi_drm_ids_fn fn;
    if (tried) return fn;
    void* h = shim_dlopen("libdrm.so.2", RTLD_NOW);
    if (!h) h = shim_dlopen("libdrm.so", RTLD_NOW);
    if (h) fn = (wsi_drm_ids_fn)shim_dlsym(h, "drm_ahb_node_ids");
    tried = 1;
    return fn;
}

#include "../Extensions/Scripts/vk_synchronization2.h"
#include "../Extensions/Scripts/vk_maintenance4.h"
#include "../Extensions/Scripts/vk_dynamic_rendering.h"
#include "../Extensions/Scripts/vk_clip_distance.h"
#include "../Extensions/Scripts/vk_fill_mode_non_solid.h"
#include "../Extensions/Scripts/vk_logicop.h"
#include "../Extensions/Scripts/vk_dual_src_blend.h"

static const VkExtensionProperties wsi_adv_inst[] = {
    { "VK_KHR_get_display_properties2", 1 },
    { "VK_EXT_direct_mode_display", 1 },
    { "VK_EXT_acquire_drm_display", 1 },
    { "VK_KHR_surface_maintenance1", 1 },
    { "VK_EXT_surface_maintenance1", 1 },
    { "VK_KHR_surface", 25 }, { "VK_KHR_xcb_surface", 6 },
    { "VK_KHR_wayland_surface", 6 },
    { "VK_KHR_android_surface", 6 },
    { "VK_EXT_headless_surface", 1 },
    { "VK_KHR_display", 23 },
#ifdef _WIN32
    { "VK_KHR_win32_surface", 6 },
#endif
    { "VK_KHR_get_surface_capabilities2", 1 },
    { "VK_EXT_debug_report", 10 }, { "VK_EXT_debug_utils", 2 },
    { "VK_EXT_tooling_info", 1 },
#ifdef WSI_XLIB
    { "VK_KHR_xlib_surface", 6 },
#endif
};

static const VkExtensionProperties wsi_adv_dev[] = {
    { "VK_KHR_swapchain_maintenance1", 1 },
    { "VK_EXT_swapchain_maintenance1", 1 },
    { "VK_KHR_swapchain", 70 },
    { "VK_KHR_swapchain_mutable_format", 1 },
};
#define WSI_N(a) (sizeof(a) / sizeof((a)[0]))

static int wsi_is_adv(const VkExtensionProperties* adv, size_t n, const char* name) {
    for (size_t i = 0; i < n; i++) if (!strcmp(adv[i].extensionName, name)) return 1;
    return 0;
}

static VkResult wsi_merge_exts(const VkExtensionProperties* real, uint32_t nreal,
        const VkExtensionProperties* adv, size_t nadv, uint32_t* n, VkExtensionProperties* out) {
    VkExtensionProperties* all = malloc((nreal + nadv + 1) * sizeof *all);
    if (!all) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t total = 0;
    for (uint32_t i = 0; i < nreal; i++) all[total++] = real[i];
    for (size_t k = 0; k < nadv; k++) {
        int have = 0;
        for (uint32_t i = 0; i < nreal; i++)
            if (!strcmp(real[i].extensionName, adv[k].extensionName)) have = 1;
        if (!have) all[total++] = adv[k];
    }
    VkResult r = VK_SUCCESS;
    if (!out) { *n = total; }
    else {
        uint32_t k = *n < total ? *n : total;
        for (uint32_t i = 0; i < k; i++) out[i] = all[i];
        if (k < total) r = VK_INCOMPLETE;
        *n = k;
    }
    free(all);
    return r;
}

static VkResult VKAPI_CALL wsi_EnumerateInstanceExtensionProperties(const char* layer,
        uint32_t* n, VkExtensionProperties* out) {
    PFN_vkEnumerateInstanceExtensionProperties real = g_c->hal->EnumerateInstanceExtensionProperties;
    if (layer) return real(layer, n, out);
    uint32_t nr = 0;
    VkResult r = real(NULL, &nr, NULL);
    if (r) return r;
    VkExtensionProperties* rl = malloc((nr + 1) * sizeof *rl);
    if (!rl) return VK_ERROR_OUT_OF_HOST_MEMORY;
    r = real(NULL, &nr, rl);
    if (!r) r = wsi_merge_exts(rl, nr, wsi_adv_inst, WSI_N(wsi_adv_inst), n, out);
    free(rl);
    return r;
}

/* VK_EXT_depth_clip_enable for drivers without it (and without depthClamp). Advertise only:
 * the driver ignores the unknown pNext structs, so depth clipping is ALWAYS on, also when the
 * app asks to disable it. No shader or pipeline changes. VK_EMU_DEPTHCLIP=0 turns it off. */
static int wsi_zc_can(VkPhysicalDevice pd) {
    const char* off = getenv("VK_EMU_DEPTHCLIP");
    if (off && off[0] == '0') return 0;
    PFN_vkEnumerateDeviceExtensionProperties real = (PFN_vkEnumerateDeviceExtensionProperties)
        g_real_gipa(g_c->inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!real || real(pd, NULL, &n, NULL)) return 0;
    VkExtensionProperties* x = malloc((n + 1) * sizeof *x);
    if (!x) return 0;
    int have = 0;
    real(pd, NULL, &n, x);
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(x[i].extensionName, "VK_EXT_depth_clip_enable")) have = 1;
    free(x);
    return !have;
}

static VkResult VKAPI_CALL wsi_EnumerateDeviceExtensionProperties(VkPhysicalDevice pd,
        const char* layer, uint32_t* n, VkExtensionProperties* out) {
    PFN_vkEnumerateDeviceExtensionProperties real = (PFN_vkEnumerateDeviceExtensionProperties)
        g_real_gipa(g_c->inst, "vkEnumerateDeviceExtensionProperties");
    if (layer) return real(pd, layer, n, out);
    uint32_t nr = 0;
    VkResult r = real(pd, NULL, &nr, NULL);
    if (r) return r;
    VkExtensionProperties* rl = malloc((nr + 1) * sizeof *rl);
    if (!rl) return VK_ERROR_OUT_OF_HOST_MEMORY;
    r = real(pd, NULL, &nr, rl);
    if (!r) {
        VkExtensionProperties adv[WSI_N(wsi_adv_dev) + 5];
        size_t na = WSI_N(wsi_adv_dev);
        memcpy(adv, wsi_adv_dev, sizeof wsi_adv_dev);
        if (wsi_drm_ids_sym()) {
            VkExtensionProperties drm = { VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME,
                                          VK_EXT_PHYSICAL_DEVICE_DRM_SPEC_VERSION };
            adv[na++] = drm;
        }
        if (wsi_s2_probe(pd)) {
            VkExtensionProperties s2 = { "VK_KHR_synchronization2", 1 };
            adv[na++] = s2;
        }
        if (wsi_dr_probe(pd)) {
            VkExtensionProperties dr = { "VK_KHR_dynamic_rendering", 1 };
            adv[na++] = dr;
        }
        if (wsi_zc_can(pd)) {
            VkExtensionProperties zc = { "VK_EXT_depth_clip_enable", 1 };
            adv[na++] = zc;
        }
        if (wsi_m4_can(pd)) {
            VkExtensionProperties m4 = { "VK_KHR_maintenance4", 2 };
            adv[na++] = m4;
        }
        r = wsi_merge_exts(rl, nr, adv, na, n, out);
    }
    free(rl);
    return r;
}

static PFN_vkVoidFunction VKAPI_CALL wsi_real_driver_gipa(VkInstance instance, const char* pName) {
    if (!pName) return NULL;

    if (!strcmp(pName, "vkCreateInstance")) {
        return (PFN_vkVoidFunction)g_c->hal->CreateInstance;
    }

    if (!strcmp(pName, "vkCreateDevice")) {
        VkInstance inst = instance ? instance : (g_c ? g_c->inst : VK_NULL_HANDLE);
        return g_real_gipa ? g_real_gipa(inst, "vkCreateDevice") : NULL;
    }

    VkInstance inst = instance ? instance : (g_c ? g_c->inst : VK_NULL_HANDLE);
    return g_real_gipa ? g_real_gipa(inst, pName) : NULL;
}

static PFN_vkVoidFunction VKAPI_CALL wsi_real_driver_gdpa(VkDevice device, const char* pName) {
    if (!pName) return NULL;
    PFN_vkGetDeviceProcAddr real_gdpa = wsi_real_gdpa_get();

    if (!strcmp(pName, "vkCreateDevice")) {
        return real_gdpa ? real_gdpa(device, "vkCreateDevice")
                         : g_real_gipa(g_c->inst, "vkCreateDevice");
    }

    return real_gdpa ? real_gdpa(device, pName)
                     : (g_c ? g_real_gipa(g_c->inst, pName) : NULL);
}

static VkResult VKAPI_CALL wsi_CreateInstance(const VkInstanceCreateInfo* ci,
        const VkAllocationCallbacks* a, VkInstance* out) {
    if (!ci) return VK_ERROR_INITIALIZATION_FAILED;

    if (wsi_dbg_enabled()) {
        fprintf(stderr, "vulkan_debug: entering wsi_CreateInstance...\n");
    }

    if (ci->pApplicationInfo) {
        const char* app_name = ci->pApplicationInfo->pApplicationName;
        const char* eng_name = ci->pApplicationInfo->pEngineName;

        int is_zink = (app_name && strstr(app_name, "zink")) ||
                      (eng_name && strstr(eng_name, "zink"));

        if (is_zink) {
            fprintf(stderr,
                "\n"
                "=========================================================================================\n"
                "[NOTICE] Zink (OpenGL over Vulkan) detected on Mali GPU.\n"
                "         For optimal stability and performance, using native Vulkan or direct GLES\n"
                "         is highly recommended on this hardware.\n"
                "=========================================================================================\n\n"
            );
        }
    }

    wsi_ly_load(ci);

    const char* keep[128]; uint32_t nk = 0;
    for (uint32_t i = 0; i < ci->enabledExtensionCount && nk < 128; i++)
        if (!wsi_is_adv(wsi_adv_inst, WSI_N(wsi_adv_inst), ci->ppEnabledExtensionNames[i]))
            keep[nk++] = ci->ppEnabledExtensionNames[i];

    VkInstanceCreateInfo c2 = *ci;
    c2.enabledExtensionCount = nk;
    c2.ppEnabledExtensionNames = nk ? keep : NULL;
    c2.enabledLayerCount = 0;
    c2.ppEnabledLayerNames = NULL;

    VkApplicationInfo app2;
    if (c2.pApplicationInfo) {
        app2 = *c2.pApplicationInfo;
        if (app2.apiVersion > VK_API_VERSION_1_1) app2.apiVersion = VK_API_VERSION_1_1;
        c2.pApplicationInfo = &app2;
    }

    if (!g_nly) {
        VkResult r = g_c->hal->CreateInstance(&c2, a, out);
        if (r) return r;
        g_c->inst = *out;
        g_real_gdpa = wsi_real_gdpa_get();
        return g_real_gdpa ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
    }

#ifndef _WIN32
    VkLayerInstanceLink lk[WSI_MAX_LY];
    for (int i = 0; i < g_nly; i++) {
        lk[i].pfnNextGetInstanceProcAddr = (i + 1 < g_nly) ? g_ly[i + 1].gipa : wsi_real_driver_gipa;
        lk[i].pfnNextGetPhysicalDeviceProcAddr = NULL;
        lk[i].pNext = (i + 1 < g_nly) ? &lk[i + 1] : NULL;
    }

    VkLayerInstanceCreateInfo li; memset(&li, 0, sizeof li);
    li.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    li.pNext = c2.pNext;
    li.function = VK_LAYER_LINK_INFO;
    li.u.pLayerInfo = &lk[0];

    VkLayerInstanceCreateInfo cb = li;
    cb.pNext = &li;
    cb.function = VK_LOADER_DATA_CALLBACK;
    cb.u.pfnSetInstanceLoaderData = wsi_set_inst_data;
    c2.pNext = &cb;

    PFN_vkCreateInstance head = (PFN_vkCreateInstance)g_ly[0].gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!head) return VK_ERROR_INITIALIZATION_FAILED;

    VkResult r = head(&c2, a, out);
    if (!r) {
        g_c->inst = *out;
        g_ly_inst = *out;
        g_real_gdpa = wsi_real_gdpa_get();
    }
    return r;
#else
    return VK_ERROR_INITIALIZATION_FAILED;
#endif
}

/* ======================================================================
 * BCn texture emulation (vk_desktop_texture): hooks
 * Mali has no textureCompressionBC. BC images are created as RGBA8/RGBA16F and
 * vkCmdCopyBufferToImage / vkCmdCopyImageToBuffer run compute decoders/encoders.
 * Build vkdt_impl.cpp into the same library. Define WSI_NO_BC to compile this out.
 * Env: VKDT_SHADER_DIR (SPIR-V dir), VKDT_DISABLE=1 (turn emulation off).
 * ====================================================================== */
#ifndef WSI_NO_BC

static struct {
    PFN_vkCreateBuffer        CreateBuffer;
    PFN_vkCreateImage         CreateImage;
    PFN_vkDestroyImage        DestroyImage;
    PFN_vkCreateImageView     CreateImageView;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkBeginCommandBuffer  BeginCommandBuffer;
    PFN_vkResetCommandBuffer  ResetCommandBuffer;
    PFN_vkFreeCommandBuffers  FreeCommandBuffers;
    PFN_vkDestroyDevice       DestroyDevice;
} wbc;
static int wsi_bc_ready;

/* Next device-level function below our hooks: the layer chain if present, else the driver. */
static PFN_vkVoidFunction VKAPI_CALL wsi_bc_gdpa(VkDevice d, const char* n) {
#ifndef _WIN32
    if (g_nly && g_ly[0].gdpa) {
        PFN_vkVoidFunction f = g_ly[0].gdpa(d, n);
        if (f) return f;
    }
#endif
    PFN_vkGetDeviceProcAddr g = wsi_real_gdpa_get();
    return g ? g(d, n) : NULL;
}

/* ---- instance level ---- */
#ifndef WSI_NO_BC
/* tell the BC emulation which ASTC profiles the driver has */
static void wsi_bc_caps(VkPhysicalDevice pd) {
    static VkPhysicalDevice seen;
    if (seen == pd) return;
    PFN_vkGetPhysicalDeviceFeatures get = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    PFN_vkGetPhysicalDeviceFeatures2 get2 = (PFN_vkGetPhysicalDeviceFeatures2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures2");
    if (!get2) get2 = (PFN_vkGetPhysicalDeviceFeatures2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures2KHR");
    VkPhysicalDeviceFeatures f = {0};
    if (get) get(pd, &f);
    VkPhysicalDeviceTextureCompressionASTCHDRFeaturesEXT h = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES_EXT };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &h };
    if (get2) get2(pd, &f2);
    vkdtc_set_caps(f.textureCompressionASTC_LDR, h.textureCompressionASTC_HDR);
    seen = pd;
}
#else
#define wsi_bc_caps(pd) ((void)(pd))
#endif

static void VKAPI_CALL wsi_GetPhysicalDeviceFeatures(VkPhysicalDevice pd, VkPhysicalDeviceFeatures* f) {
    PFN_vkGetPhysicalDeviceFeatures real = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    if (real) real(pd, f); else memset(f, 0, sizeof *f);
    if (vkdtc_available()) vkdtc_patch_features(f);
    if (wsi_fm_can(pd)) f->fillModeNonSolid = VK_TRUE;
    if (wsi_lo_can(pd)) f->logicOp = VK_TRUE;
    if (wsi_ds_can(pd)) f->dualSrcBlend = VK_TRUE;
    if (wsi_cd_can(pd)) f->shaderClipDistance = VK_TRUE;
}

static void VKAPI_CALL wsi_GetPhysicalDeviceFormatProperties(VkPhysicalDevice pd, VkFormat fmt,
        VkFormatProperties* p) {
    wsi_bc_caps(pd);
    PFN_vkGetPhysicalDeviceFormatProperties real = (PFN_vkGetPhysicalDeviceFormatProperties)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFormatProperties");
    if (real) real(pd, fmt, p); else memset(p, 0, sizeof *p);
    if (vkdtc_available() && vkdtc_is_bc(fmt)) vkdtc_patch_format_props(fmt, p);
}

static void VKAPI_CALL wsi_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice pd, VkFormat fmt,
        VkFormatProperties2* p) {
    wsi_bc_caps(pd);
    PFN_vkGetPhysicalDeviceFormatProperties2 real = (PFN_vkGetPhysicalDeviceFormatProperties2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFormatProperties2");
    if (!real) real = (PFN_vkGetPhysicalDeviceFormatProperties2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFormatProperties2KHR");
    if (real) real(pd, fmt, p); else memset(&p->formatProperties, 0, sizeof p->formatProperties);
    if (vkdtc_available() && vkdtc_is_bc(fmt)) vkdtc_patch_format_props(fmt, &p->formatProperties);
}

static VkResult VKAPI_CALL wsi_GetPhysicalDeviceImageFormatProperties(VkPhysicalDevice pd, VkFormat fmt,
        VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
        VkImageFormatProperties* props) {
    wsi_bc_caps(pd);
    PFN_vkGetPhysicalDeviceImageFormatProperties real = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceImageFormatProperties");
    if (!real) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (vkdtc_available() && vkdtc_is_bc(fmt)) {
        VkFormat st = vkdtc_storage_format(fmt);
        if (st == VK_FORMAT_UNDEFINED || tiling == VK_IMAGE_TILING_LINEAR || type != VK_IMAGE_TYPE_2D) {
            memset(props, 0, sizeof *props);
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        }
        fmt = st;
        if (!vkdtc_is_astc(st)) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        flags &= ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
        if (st == VK_FORMAT_R8G8B8A8_UNORM || st == VK_FORMAT_ASTC_4x4_UNORM_BLOCK) flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    return real(pd, fmt, type, tiling, usage, flags, props);
}

static VkResult VKAPI_CALL wsi_GetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice pd,
        const VkPhysicalDeviceImageFormatInfo2* in, VkImageFormatProperties2* out) {
    wsi_bc_caps(pd);
    PFN_vkGetPhysicalDeviceImageFormatProperties2 real = (PFN_vkGetPhysicalDeviceImageFormatProperties2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceImageFormatProperties2");
    if (!real) real = (PFN_vkGetPhysicalDeviceImageFormatProperties2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceImageFormatProperties2KHR");
    if (!real) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (vkdtc_available() && vkdtc_is_bc(in->format)) {
        VkFormat st = vkdtc_storage_format(in->format);
        if (st == VK_FORMAT_UNDEFINED || in->tiling == VK_IMAGE_TILING_LINEAR || in->type != VK_IMAGE_TYPE_2D) {
            memset(&out->imageFormatProperties, 0, sizeof out->imageFormatProperties);
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        }
        VkPhysicalDeviceImageFormatInfo2 c = *in;
        c.format = st;
        if (!vkdtc_is_astc(st)) c.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        c.flags &= ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
        if (st == VK_FORMAT_R8G8B8A8_UNORM || st == VK_FORMAT_ASTC_4x4_UNORM_BLOCK) c.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        return real(pd, &c, out);
    }
    return real(pd, in, out);
}

/* ---- device level ---- */
static VkResult VKAPI_CALL wsi_bc_CreateBuffer(VkDevice d, const VkBufferCreateInfo* ci,
        const VkAllocationCallbacks* a, VkBuffer* out) {
    VkBufferCreateInfo c = *ci;
    vkdtc_patch_buffer_ci(&c);
    return wbc.CreateBuffer(d, &c, a, out);
}

static VkResult VKAPI_CALL wsi_bc_CreateImage(VkDevice d, const VkImageCreateInfo* ci,
        const VkAllocationCallbacks* a, VkImage* out) {
    if (!vkdtc_is_bc(ci->format)) return wbc.CreateImage(d, ci, a, out);

    VkImageCreateInfo c;
    if (!vkdtc_patch_image_ci(ci, &c)) return VK_ERROR_FORMAT_NOT_SUPPORTED;

    /* A VkImageFormatListCreateInfo may list BC formats: swap them for the real view formats for
     * the duration of the call (the list is app memory, restored below). */
    VkImageFormatListCreateInfoKHR* fl = NULL;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)c.pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR) {
            fl = (VkImageFormatListCreateInfoKHR*)p;
            break;
        }
    VkFormat lst[10];
    const VkFormat* old_p = NULL;
    uint32_t old_n = 0;
    if (fl && fl->viewFormatCount > 0 && fl->viewFormatCount <= 8) {
        uint32_t n = 0;
        lst[n++] = c.format;
        for (uint32_t i = 0; i < fl->viewFormatCount; i++) {
            VkFormat f = fl->pViewFormats[i];
            if (vkdtc_is_bc(f)) f = vkdtc_native_format(f);
            if (f == VK_FORMAT_UNDEFINED) continue;
            uint32_t j = 0;
            while (j < n && lst[j] != f) j++;
            if (j == n) lst[n++] = f;
        }
        old_p = fl->pViewFormats; old_n = fl->viewFormatCount;
        fl->pViewFormats = lst; fl->viewFormatCount = n;
    }
    VkResult r = wbc.CreateImage(d, &c, a, out);
    if (old_p) { fl->pViewFormats = old_p; fl->viewFormatCount = old_n; }
    if (r == VK_SUCCESS) vkdtc_track_image(*out, ci);
    return r;
}

static void VKAPI_CALL wsi_bc_DestroyImage(VkDevice d, VkImage img, const VkAllocationCallbacks* a) {
    vkdtc_untrack_image(img);
    wbc.DestroyImage(d, img, a);
}

static VkResult VKAPI_CALL wsi_bc_CreateImageView(VkDevice d, const VkImageViewCreateInfo* ci,
        const VkAllocationCallbacks* a, VkImageView* out) {
    VkImageViewCreateInfo c;
    VkImageViewUsageCreateInfo u;
    if (vkdtc_patch_view_ci(ci, &c, &u)) return wbc.CreateImageView(d, &c, a, out);
    return wbc.CreateImageView(d, ci, a, out);
}

static void VKAPI_CALL wsi_bc_CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage dst,
        VkImageLayout layout, uint32_t n, const VkBufferImageCopy* r) {
    if (vkdtc_copy_buffer_to_image(cb, src, dst, layout, n, r)) return;
    wbc.CmdCopyBufferToImage(cb, src, dst, layout, n, r);
}

static void VKAPI_CALL wsi_bc_CmdCopyImageToBuffer(VkCommandBuffer cb, VkImage src, VkImageLayout layout,
        VkBuffer dst, uint32_t n, const VkBufferImageCopy* r) {
    if (vkdtc_copy_image_to_buffer(cb, src, layout, dst, n, r)) return;
    wbc.CmdCopyImageToBuffer(cb, src, layout, dst, n, r);
}

#ifdef VK_VERSION_1_3
/* copy_commands2 variants are converted to the v1 calls (pNext extensions on regions are ignored). */
static VkBufferImageCopy* wsi_bc_conv(const VkBufferImageCopy2* in, uint32_t n, VkBufferImageCopy* stack, uint32_t cap) {
    VkBufferImageCopy* o = n <= cap ? stack : (VkBufferImageCopy*)malloc(n * sizeof *o);
    if (!o) return NULL;
    for (uint32_t i = 0; i < n; i++) {
        o[i].bufferOffset = in[i].bufferOffset;
        o[i].bufferRowLength = in[i].bufferRowLength;
        o[i].bufferImageHeight = in[i].bufferImageHeight;
        o[i].imageSubresource = in[i].imageSubresource;
        o[i].imageOffset = in[i].imageOffset;
        o[i].imageExtent = in[i].imageExtent;
    }
    return o;
}

static void VKAPI_CALL wsi_bc_CmdCopyBufferToImage2(VkCommandBuffer cb, const VkCopyBufferToImageInfo2* in) {
    VkBufferImageCopy stack[16];
    VkBufferImageCopy* r = wsi_bc_conv(in->pRegions, in->regionCount, stack, 16);
    if (!r) return;
    wsi_bc_CmdCopyBufferToImage(cb, in->srcBuffer, in->dstImage, in->dstImageLayout, in->regionCount, r);
    if (r != stack) free(r);
}

static void VKAPI_CALL wsi_bc_CmdCopyImageToBuffer2(VkCommandBuffer cb, const VkCopyImageToBufferInfo2* in) {
    VkBufferImageCopy stack[16];
    VkBufferImageCopy* r = wsi_bc_conv(in->pRegions, in->regionCount, stack, 16);
    if (!r) return;
    wsi_bc_CmdCopyImageToBuffer(cb, in->srcImage, in->srcImageLayout, in->dstBuffer, in->regionCount, r);
    if (r != stack) free(r);
}
#endif

static VkResult VKAPI_CALL wsi_bc_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) {
    vkdtc_cmd_reset(cb);
    return wbc.BeginCommandBuffer(cb, bi);
}

static VkResult VKAPI_CALL wsi_bc_ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags fl) {
    vkdtc_cmd_reset(cb);
    return wbc.ResetCommandBuffer(cb, fl);
}

static void VKAPI_CALL wsi_bc_FreeCommandBuffers(VkDevice d, VkCommandPool pool, uint32_t n,
        const VkCommandBuffer* cbs) {
    for (uint32_t i = 0; i < n; i++) vkdtc_cmd_free(cbs[i]);
    wbc.FreeCommandBuffers(d, pool, n, cbs);
}

static void VKAPI_CALL wsi_bc_DestroyDevice(VkDevice d, const VkAllocationCallbacks* a) {
    vkdtc_device_destroy();
    wsi_bc_ready = 0;
    if (wbc.DestroyDevice) wbc.DestroyDevice(d, a);
}

#define WBC_LD(n) do { wbc.n = (PFN_vk##n)wsi_bc_gdpa(dev, "vk" #n); if (!wbc.n) ok = 0; } while (0)

/* Called after the driver device exists. Leaves emulation off (and hooks inactive) on any failure. */
static void wsi_bc_device_created(VkDevice dev) {
    wsi_bc_ready = 0;
    if (!vkdtc_available()) return;
    int ok = 1;
    WBC_LD(CreateBuffer); WBC_LD(CreateImage); WBC_LD(DestroyImage); WBC_LD(CreateImageView);
    WBC_LD(CmdCopyBufferToImage); WBC_LD(CmdCopyImageToBuffer);
    WBC_LD(BeginCommandBuffer); WBC_LD(ResetCommandBuffer); WBC_LD(FreeCommandBuffers);
    WBC_LD(DestroyDevice);
    if (!ok) { fprintf(stderr, "vulkan_error:: BC emulation: missing driver entry points\n"); return; }
    if (vkdtc_device_create(dev, wsi_bc_gdpa) != VK_SUCCESS) {
        fprintf(stderr, "vulkan_error:: BC emulation: device setup failed\n");
        return;
    }
    wsi_bc_ready = 1;
}

#else  /* WSI_NO_BC */
static void wsi_bc_device_created(VkDevice dev) { (void)dev; }
#endif /* WSI_NO_BC */

static VkResult wsi_device_created(VkPhysicalDevice pd, const VkDeviceCreateInfo* ci, VkDevice dev) {
    g_c->pd  = pd;
    g_c->dev = dev;
    g_c->qfi = ci->queueCreateInfoCount ? ci->pQueueCreateInfos[0].queueFamilyIndex : 0;
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkGetDeviceQueue gq = gd ? (PFN_vkGetDeviceQueue)gd(dev, "vkGetDeviceQueue") : NULL;
    if (!gq) return VK_ERROR_INITIALIZATION_FAILED;
    gq(dev, g_c->qfi, 0, &g_c->queue);
    if (wsi_load(g_c)) return VK_ERROR_INITIALIZATION_FAILED;
    wsi_bc_device_created(dev);
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wsi_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo* ci,
        const VkAllocationCallbacks* a, VkDevice* out) {
    PFN_vkEnumerateDeviceExtensionProperties edep = (PFN_vkEnumerateDeviceExtensionProperties)
        g_real_gipa(g_c->inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t nd = 0; edep(pd, NULL, &nd, NULL);
    VkExtensionProperties* dx = malloc((nd + 1) * sizeof *dx);
    if (!dx) return VK_ERROR_OUT_OF_HOST_MEMORY;
    edep(pd, NULL, &nd, dx);

    const char* ext[160]; uint32_t ne = 0;
    for (uint32_t i = 0; i < ci->enabledExtensionCount && ne < 128; i++)
    {
        const char* name = ci->ppEnabledExtensionNames[i];
        if (wsi_is_adv(wsi_adv_dev, WSI_N(wsi_adv_dev), name)) continue;
        if (!strcmp(name, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME) &&
            !wsi_is_adv(dx, nd, name)) continue;
        if (!strcmp(name, "VK_KHR_timeline_semaphore")) wsi_s2_timeline = 1;
        if (!strcmp(name, "VK_KHR_maintenance4") && wsi_m4_can(pd)) {
            wsi_m4_on = 1;
            continue;
        }
        if (!strcmp(name, "VK_EXT_depth_clip_enable") && wsi_zc_can(pd)) {
            fprintf(stderr, "vulkan_warning:: VK_EXT_depth_clip_enable is faked: depth clipping stays on\n");
            continue;
        }
        if (!strcmp(name, "VK_KHR_synchronization2") && wsi_s2_probe(pd)) continue;
        if (!strcmp(name, "VK_KHR_dynamic_rendering") && wsi_dr_probe(pd)) {
            wsi_dr_on = 1;
            continue;
        }
        ext[ne++] = name;
    }
    wsi_s2_probe(pd);
    for (size_t k = 0; k < WSI_N_DEV_EXTS && ne < 160; k++) {
        int have = 0, sup = 0;
        for (uint32_t i = 0; i < ne; i++) if (!strcmp(ext[i], wsi_dev_exts[k])) have = 1;
        for (uint32_t j = 0; j < nd; j++) if (!strcmp(dx[j].extensionName, wsi_dev_exts[k])) sup = 1;
        if (!have && sup) ext[ne++] = wsi_dev_exts[k];
    }
    wsi_bc_caps(pd);
#ifndef WSI_NO_BC
    if (vkdtc_astc_hdr() && ne < 160 && wsi_is_adv(dx, nd, "VK_EXT_texture_compression_astc_hdr")) {
        int have = 0;
        for (uint32_t i = 0; i < ne; i++) if (!strcmp(ext[i], "VK_EXT_texture_compression_astc_hdr")) have = 1;
        if (!have) ext[ne++] = "VK_EXT_texture_compression_astc_hdr";
    }
#endif
    free(dx);

    VkDeviceCreateInfo c2 = *ci;
    c2.enabledExtensionCount = ne;
    c2.ppEnabledExtensionNames = ext;

    VkPhysicalDeviceFeatures  hw, f1;
    VkPhysicalDeviceFeatures2 f2;
    wsi_hw_features(pd, &hw);

    if (c2.pEnabledFeatures) {
        f1 = *c2.pEnabledFeatures;
        if (wsi_clamp_features(&f1, &hw)) c2.pEnabledFeatures = &f1;
    }

    const VkBaseInStructure* head = (const VkBaseInStructure*)c2.pNext;
    if (head && head->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
        f2 = *(const VkPhysicalDeviceFeatures2*)head;
        if (wsi_clamp_features(&f2.features, &hw)) c2.pNext = &f2;
    } else if (wsi_dbg_enabled()) {
        for (const VkBaseInStructure* p = head; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
                fprintf(stderr, "vulkan_debug: VkPhysicalDeviceFeatures2 is not first in pNext, not clamped\n");
                break;
            }
    }

    /* emulated fillModeNonSolid needs geometryShader on the device */
    {
        const VkBaseInStructure* h = (const VkBaseInStructure*)ci->pNext;
        int want = ci->pEnabledFeatures && ci->pEnabledFeatures->fillModeNonSolid;
        for (const VkBaseInStructure* p = h; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
                ((const VkPhysicalDeviceFeatures2*)p)->features.fillModeNonSolid) want = 1;
        if (want && wsi_fm_can(pd)) {
            wsi_fm_on = 1;
            if (c2.pEnabledFeatures) {
                if (c2.pEnabledFeatures != &f1) f1 = *c2.pEnabledFeatures;
                f1.geometryShader = VK_TRUE;
                f1.fillModeNonSolid = VK_FALSE;
                c2.pEnabledFeatures = &f1;
            } else if (head && head->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
                if (c2.pNext != &f2) f2 = *(const VkPhysicalDeviceFeatures2*)head;
                f2.features.geometryShader = VK_TRUE;
                f2.features.fillModeNonSolid = VK_FALSE;
                c2.pNext = &f2;
            }
        }
    }

    /* emulated logicOp: note that the app wants it, hide it from the driver */
    {
        int want = ci->pEnabledFeatures && ci->pEnabledFeatures->logicOp;
        for (const VkBaseInStructure* p = (const void*)ci->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
                ((const VkPhysicalDeviceFeatures2*)p)->features.logicOp) want = 1;
        if (want && wsi_lo_can(pd)) {
            wsi_lo_on = 1;
            if (c2.pEnabledFeatures) {
                if (c2.pEnabledFeatures != &f1) f1 = *c2.pEnabledFeatures;
                f1.logicOp = VK_FALSE;
                c2.pEnabledFeatures = &f1;
            } else if (head && head->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
                if (c2.pNext != &f2) f2 = *(const VkPhysicalDeviceFeatures2*)c2.pNext;
                f2.features.logicOp = VK_FALSE;
                c2.pNext = &f2;
            }
        }
    }

    /* emulated dualSrcBlend: wsi_clamp_features above already hides it from the driver */
    {
        int want = ci->pEnabledFeatures && ci->pEnabledFeatures->dualSrcBlend;
        for (const VkBaseInStructure* p = (const void*)ci->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
                ((const VkPhysicalDeviceFeatures2*)p)->features.dualSrcBlend) want = 1;
        if (want && wsi_ds_can(pd)) wsi_ds_on = 1;
    }

    /* emulated shaderClipDistance: wsi_clamp_features above already hides it from the driver */
    {
        int want = ci->pEnabledFeatures && ci->pEnabledFeatures->shaderClipDistance;
        for (const VkBaseInStructure* p = (const void*)ci->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
                ((const VkPhysicalDeviceFeatures2*)p)->features.shaderClipDistance) want = 1;
        if (want && wsi_cd_can(pd)) wsi_cd_on = 1;
    }

#ifndef WSI_NO_BC
    /* BC -> ASTC: the device needs the ASTC features even if the app never asked for them.
     * Bits are set in the app's own pNext structs where they exist. */
    VkPhysicalDeviceTextureCompressionASTCHDRFeaturesEXT astc_hdr = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES_EXT };
    if (vkdtc_available() && vkdtc_astc_ldr()) {
        int has_f2 = 0, has_hdr = 0;
        for (VkBaseOutStructure* p = (VkBaseOutStructure*)c2.pNext; p; p = p->pNext) {
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
                ((VkPhysicalDeviceFeatures2*)p)->features.textureCompressionASTC_LDR = VK_TRUE;
                has_f2 = 1;
            } else if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
                if (vkdtc_astc_hdr())
                    ((VkPhysicalDeviceVulkan13Features*)p)->textureCompressionASTC_HDR = VK_TRUE;
                has_hdr = 1;
            } else if (p->sType == astc_hdr.sType) {
                if (vkdtc_astc_hdr())
                    ((VkPhysicalDeviceTextureCompressionASTCHDRFeaturesEXT*)p)->textureCompressionASTC_HDR = VK_TRUE;
                has_hdr = 1;
            }
        }
        if (!has_f2) {
            if (c2.pEnabledFeatures) { if (c2.pEnabledFeatures != &f1) f1 = *c2.pEnabledFeatures; }
            else memset(&f1, 0, sizeof f1);
            f1.textureCompressionASTC_LDR = VK_TRUE;
            c2.pEnabledFeatures = &f1;
        }
        if (vkdtc_astc_hdr() && !has_hdr) {
            astc_hdr.textureCompressionASTC_HDR = VK_TRUE;
            astc_hdr.pNext = (void*)c2.pNext;
            c2.pNext = &astc_hdr;
        }
    }
#endif

    if (!g_nly) {
        PFN_vkCreateDevice real = (PFN_vkCreateDevice)g_real_gipa(g_c->inst, "vkCreateDevice");
        VkResult r = real(pd, &c2, a, out);
        if (r) {
            fprintf(stderr, "vulkan_error:: vkCreateDevice failed (%d)\n", r);
            return r;
        }
        return wsi_device_created(pd, ci, *out);
    }

#ifndef _WIN32
    for (int i = 0; i < g_nly; i++) {
        PFN_vkGetDeviceProcAddr g = (PFN_vkGetDeviceProcAddr)g_ly[i].gipa(g_ly_inst, "vkGetDeviceProcAddr");
        if (g) g_ly[i].gdpa = g;
    }

    VkLayerDeviceLink lk[WSI_MAX_LY];
    for (int i = 0; i < g_nly; i++) {
        lk[i].pfnNextGetInstanceProcAddr = (i + 1 < g_nly) ? g_ly[i + 1].gipa : wsi_real_driver_gipa;
        lk[i].pfnNextGetDeviceProcAddr   = (i + 1 < g_nly) ? g_ly[i + 1].gdpa : wsi_real_driver_gdpa;
        lk[i].pNext = (i + 1 < g_nly) ? &lk[i + 1] : NULL;
    }

    VkLayerDeviceCreateInfo ld; memset(&ld, 0, sizeof ld);
    ld.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    ld.pNext = c2.pNext;
    ld.function = VK_LAYER_LINK_INFO;
    ld.u.pLayerInfo = &lk[0];

    VkLayerDeviceCreateInfo cb = ld;
    cb.pNext = &ld;
    cb.function = VK_LOADER_DATA_CALLBACK;
    cb.u.pfnSetDeviceLoaderData = wsi_set_dev_data;
    c2.pNext = &cb;

    PFN_vkCreateDevice headfn = (PFN_vkCreateDevice)g_ly[0].gipa(g_ly_inst, "vkCreateDevice");
    if (!headfn) return VK_ERROR_INITIALIZATION_FAILED;

    VkResult r = headfn(pd, &c2, a, out);
    if (r) {
        fprintf(stderr, "vulkan_error:: vkCreateDevice failed (%d)\n", r);
        return r;
    }
    return wsi_device_created(pd, ci, *out);
#else
    return VK_ERROR_INITIALIZATION_FAILED;
#endif
}

static VkResult VKAPI_CALL wsi_GetPhysicalDeviceToolPropertiesEXT(
        VkPhysicalDevice pd, uint32_t* pToolCount, VkPhysicalDeviceToolPropertiesEXT* pToolProperties) {
    (void)pd; (void)pToolProperties;
    if (pToolCount) *pToolCount = 0;
    return VK_SUCCESS;
}

typedef VkResult (VKAPI_PTR *PFN_vkWaitSemaphoresKHR)(VkDevice device, const VkSemaphoreWaitInfo* pWaitInfo, uint64_t timeout);
typedef VkResult (VKAPI_PTR *PFN_vkSignalSemaphoreKHR)(VkDevice device, const VkSemaphoreSignalInfo* pSignalInfo);
typedef VkResult (VKAPI_PTR *PFN_vkGetSemaphoreCounterValueKHR)(VkDevice device, VkSemaphore semaphore, uint64_t* pValue);

static PFN_vkVoidFunction wsi_real_dev_fn(VkDevice d, const char* core, const char* khr) {
    PFN_vkGetDeviceProcAddr real_gdpa = wsi_real_gdpa_get();
    PFN_vkVoidFunction f = real_gdpa ? real_gdpa(d, core) : NULL;
    if (!f && real_gdpa) f = real_gdpa(d, khr);
    if (!f && g_c && g_c->inst) f = g_real_gipa(g_c->inst, khr);
    return f;
}

static VkResult VKAPI_CALL wsi_WaitSemaphores(VkDevice d, const VkSemaphoreWaitInfo* pWaitInfo, uint64_t timeout) {
    PFN_vkWaitSemaphoresKHR fn = (PFN_vkWaitSemaphoresKHR)
        wsi_real_dev_fn(d, "vkWaitSemaphores", "vkWaitSemaphoresKHR");
    return fn ? fn(d, pWaitInfo, timeout) : VK_ERROR_FEATURE_NOT_PRESENT;
}

static VkResult VKAPI_CALL wsi_SignalSemaphore(VkDevice d, const VkSemaphoreSignalInfo* pSignalInfo) {
    PFN_vkSignalSemaphoreKHR fn = (PFN_vkSignalSemaphoreKHR)
        wsi_real_dev_fn(d, "vkSignalSemaphore", "vkSignalSemaphoreKHR");
    return fn ? fn(d, pSignalInfo) : VK_ERROR_FEATURE_NOT_PRESENT;
}

static VkResult VKAPI_CALL wsi_GetSemaphoreCounterValue(VkDevice d, VkSemaphore sem, uint64_t* pVal) {
    PFN_vkGetSemaphoreCounterValueKHR fn = (PFN_vkGetSemaphoreCounterValueKHR)
        wsi_real_dev_fn(d, "vkGetSemaphoreCounterValue", "vkGetSemaphoreCounterValueKHR");
    return fn ? fn(d, sem, pVal) : VK_ERROR_FEATURE_NOT_PRESENT;
}

static void VKAPI_CALL wsi_GetPhysicalDeviceFeatures2(VkPhysicalDevice pd,
        VkPhysicalDeviceFeatures2* f) {
    PFN_vkGetPhysicalDeviceFeatures2 real = (PFN_vkGetPhysicalDeviceFeatures2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures2");
    if (!real) real = (PFN_vkGetPhysicalDeviceFeatures2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures2KHR");
    if (real) real(pd, f); else memset(&f->features, 0, sizeof f->features);
    if (vkdtc_available()) vkdtc_patch_features(&f->features);
    if (wsi_fm_can(pd)) f->features.fillModeNonSolid = VK_TRUE;
    if (wsi_lo_can(pd)) f->features.logicOp = VK_TRUE;
    if (wsi_ds_can(pd)) f->features.dualSrcBlend = VK_TRUE;
    if (wsi_cd_can(pd)) f->features.shaderClipDistance = VK_TRUE;
    if (wsi_zc_can(pd))
        for (VkBaseOutStructure* p = (VkBaseOutStructure*)f->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT)
                ((VkPhysicalDeviceDepthClipEnableFeaturesEXT*)p)->depthClipEnable = VK_TRUE;
    if (wsi_m4_can(pd))
        for (VkBaseOutStructure* p = (VkBaseOutStructure*)f->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES_KHR)
                ((VkPhysicalDeviceMaintenance4FeaturesKHR*)p)->maintenance4 = VK_TRUE;
    if (wsi_dr_probe(pd))
        for (VkBaseOutStructure* p = (VkBaseOutStructure*)f->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR)
                ((VkPhysicalDeviceDynamicRenderingFeaturesKHR*)p)->dynamicRendering = VK_TRUE;
    if (wsi_s2_probe(pd))
        for (VkBaseOutStructure* p = (VkBaseOutStructure*)f->pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR)
                ((VkPhysicalDeviceSynchronization2FeaturesKHR*)p)->synchronization2 = VK_TRUE;
    for (VkBaseOutStructure* p = (VkBaseOutStructure*)f->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR)
            ((VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*)p)->swapchainMaintenance1 = VK_TRUE;
}

static VkResult VKAPI_CALL wsi_ReleaseSwapchainImagesKHR(VkDevice d,
        const VkReleaseSwapchainImagesInfoKHR* ri) {
    (void)d;
    wsi_swapchain* s = (wsi_swapchain*)WSI_H2P(ri->swapchain);
    if (!s) return VK_SUCCESS;
#ifndef _WIN32
    if (s->surf && s->surf->kind == WSI_WAYLAND) {
        for (uint32_t i = 0; i < ri->imageIndexCount; i++) {
            uint32_t idx = ri->pImageIndices[i];
            int exp = 1;
            if (idx < s->n)
                __atomic_compare_exchange_n(&s->wl_state[idx], &exp, 0, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        }
        return VK_SUCCESS;
    }
    if (!s->async) return VK_SUCCESS;
    pthread_mutex_lock(&s->mu);
    for (uint32_t i = 0; i < ri->imageIndexCount; i++) {
        uint32_t idx = ri->pImageIndices[i];
        if (idx < s->n && s->state[idx] == 1) s->state[idx] = 0;
    }
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
#else
    (void)ri;
#endif
    return VK_SUCCESS;
}

static void VKAPI_CALL wsi_GetPhysicalDeviceProperties2(VkPhysicalDevice pd,
        VkPhysicalDeviceProperties2* p) {
    PFN_vkGetPhysicalDeviceProperties2 real = (PFN_vkGetPhysicalDeviceProperties2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceProperties2");
    if (!real) real = (PFN_vkGetPhysicalDeviceProperties2)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceProperties2KHR");
    if (!real) return;
    real(pd, p);
    wsi_cd_limits(pd, &p->properties.limits);
    wsi_ds_limits(pd, &p->properties.limits);
    if (wsi_m4_can(pd))
        for (VkBaseOutStructure* q = (VkBaseOutStructure*)p->pNext; q; q = q->pNext)
            if (q->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES_KHR)
                ((VkPhysicalDeviceMaintenance4PropertiesKHR*)q)->maxBufferSize = 1u << 30;

    wsi_drm_ids_fn ids = wsi_drm_ids_sym();
    if (!ids) return;
    for (VkBaseOutStructure* s = (VkBaseOutStructure*)p->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT) continue;
        VkPhysicalDeviceDrmPropertiesEXT* d = (VkPhysicalDeviceDrmPropertiesEXT*)s;
        d->primaryMajor = d->primaryMinor = d->renderMajor = d->renderMinor = 0;
        d->hasPrimary = ids(0 /* DRM_NODE_PRIMARY */, &d->primaryMajor, &d->primaryMinor);
        d->hasRender  = ids(2 /* DRM_NODE_RENDER */,  &d->renderMajor,  &d->renderMinor);
    }
}

static void VKAPI_CALL wsi_GetPhysicalDeviceProperties(VkPhysicalDevice pd,
        VkPhysicalDeviceProperties* p) {
    PFN_vkGetPhysicalDeviceProperties real = (PFN_vkGetPhysicalDeviceProperties)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceProperties");
    if (!real) return;
    real(pd, p);
    wsi_cd_limits(pd, &p->limits);
    wsi_ds_limits(pd, &p->limits);
}

typedef struct { const char* n; PFN_vkVoidFunction f; } wsi_ov;

#define OV(name, fn) { name, (PFN_vkVoidFunction)(fn) }

static const wsi_ov wsi_inst_ov[] = {
    OV("vkGetInstanceProcAddr",                      wsi_core_gipa),
    OV("vkGetDeviceProcAddr",                        wsi_core_gdpa),
#ifndef _WIN32
    OV("vkCreateXcbSurfaceKHR",                      wsi_CreateXcbSurfaceKHR),
    OV("vkCreateWaylandSurfaceKHR",                       wsi_CreateWaylandSurfaceKHR),
    OV("vkGetPhysicalDeviceWaylandPresentationSupportKHR", wsi_GetWaylandPresentationSupportKHR),
#endif
    OV("vkCreateHeadlessSurfaceEXT",                 wsi_CreateHeadlessSurfaceEXT),
#ifdef _WIN32
    OV("vkCreateWin32SurfaceKHR",                    wsi_CreateWin32SurfaceKHR),
    OV("vkGetPhysicalDeviceWin32PresentationSupportKHR", wsi_GetWin32PresentationSupportKHR),
#endif
    OV("vkCreateInstance",                           wsi_CreateInstance),
    OV("vkGetPhysicalDeviceToolPropertiesEXT",       wsi_GetPhysicalDeviceToolPropertiesEXT),
    OV("vkGetPhysicalDeviceToolProperties",          wsi_GetPhysicalDeviceToolPropertiesEXT),
    OV("vkGetPhysicalDevicePresentRectanglesKHR",    wsi_GetPhysicalDevicePresentRectanglesKHR),
    OV("vkGetPhysicalDeviceDisplayProperties2KHR",      wsi_GetPhysicalDeviceDisplayProperties2KHR),
    OV("vkGetPhysicalDeviceDisplayPlaneProperties2KHR", wsi_GetPhysicalDeviceDisplayPlaneProperties2KHR),
    OV("vkGetDisplayModeProperties2KHR",                wsi_GetDisplayModeProperties2KHR),
    OV("vkGetDisplayPlaneCapabilities2KHR",             wsi_GetDisplayPlaneCapabilities2KHR),
    OV("vkGetDrmDisplayEXT",                            wsi_GetDrmDisplayEXT),
    OV("vkAcquireDrmDisplayEXT",                        wsi_AcquireDrmDisplayEXT),
    OV("vkReleaseDisplayEXT",                           wsi_ReleaseDisplayEXT),
    OV("vkCreateDisplayModeKHR",                        wsi_CreateDisplayModeKHR),
    OV("vkCreateDisplayPlaneSurfaceKHR",                wsi_CreateDisplayPlaneSurfaceKHR),
    OV("vkGetPhysicalDeviceDisplayPropertiesKHR",       wsi_GetPhysicalDeviceDisplayPropertiesKHR),
    OV("vkGetPhysicalDeviceDisplayPlanePropertiesKHR",  wsi_GetPhysicalDeviceDisplayPlanePropertiesKHR),
    OV("vkGetDisplayPlaneSupportedDisplaysKHR",         wsi_GetDisplayPlaneSupportedDisplaysKHR),
    OV("vkGetDisplayModePropertiesKHR",                 wsi_GetDisplayModePropertiesKHR),
    OV("vkGetDisplayPlaneCapabilitiesKHR",              wsi_GetDisplayPlaneCapabilitiesKHR),
    OV("vkCreateDebugReportCallbackEXT",             wsi_CreateDebugReportCallbackEXT),
    OV("vkDestroyDebugReportCallbackEXT",            wsi_DestroyDebugReportCallbackEXT),
    OV("vkDebugReportMessageEXT",                    wsi_DebugReportMessageEXT),
    OV("vkCreateDebugUtilsMessengerEXT",             wsi_CreateDebugUtilsMessengerEXT),
    OV("vkDestroyDebugUtilsMessengerEXT",            wsi_DestroyDebugUtilsMessengerEXT),
    OV("vkSubmitDebugUtilsMessageEXT",               wsi_SubmitDebugUtilsMessageEXT),
    OV("vkCreateDevice",                             wsi_CreateDevice),
    OV("vkEnumerateInstanceExtensionProperties",     wsi_EnumerateInstanceExtensionProperties),
    OV("vkEnumerateDeviceExtensionProperties",       wsi_EnumerateDeviceExtensionProperties),
#ifdef WSI_XLIB
    OV("vkCreateXlibSurfaceKHR",                     wsi_CreateXlibSurfaceKHR),
    OV("vkGetPhysicalDeviceXlibPresentationSupportKHR", wsi_GetXlibPresentationSupportKHR),
#endif
    OV("vkDestroySurfaceKHR",                        wsi_DestroySurfaceKHR),
#ifndef _WIN32
    OV("vkGetPhysicalDeviceXcbPresentationSupportKHR", wsi_GetXcbPresentationSupportKHR),
#endif
    OV("vkGetPhysicalDeviceSurfaceSupportKHR",       wsi_GetPDSurfaceSupportKHR),
    OV("vkGetPhysicalDeviceSurfaceCapabilitiesKHR",  wsi_GetPDSurfaceCapabilitiesKHR),
    OV("vkGetPhysicalDeviceSurfaceFormatsKHR",       wsi_GetPDSurfaceFormatsKHR),
    OV("vkGetPhysicalDeviceSurfacePresentModesKHR",  wsi_GetPDSurfacePresentModesKHR),
    OV("vkGetPhysicalDeviceSurfaceCapabilities2KHR", wsi_GetPDSurfaceCapabilities2KHR),
    OV("vkGetPhysicalDeviceSurfaceFormats2KHR",      wsi_GetPDSurfaceFormats2KHR),
    OV("vkGetPhysicalDeviceProperties",     wsi_GetPhysicalDeviceProperties),
    OV("vkGetPhysicalDeviceProperties2",    wsi_GetPhysicalDeviceProperties2),
    OV("vkGetPhysicalDeviceProperties2KHR", wsi_GetPhysicalDeviceProperties2),
    OV("vkGetPhysicalDeviceFeatures2",    wsi_GetPhysicalDeviceFeatures2),
    OV("vkGetPhysicalDeviceFeatures2KHR", wsi_GetPhysicalDeviceFeatures2),
#ifndef WSI_NO_BC
    OV("vkGetPhysicalDeviceFeatures",                   wsi_GetPhysicalDeviceFeatures),
    OV("vkGetPhysicalDeviceFormatProperties",           wsi_GetPhysicalDeviceFormatProperties),
    OV("vkGetPhysicalDeviceFormatProperties2",          wsi_GetPhysicalDeviceFormatProperties2),
    OV("vkGetPhysicalDeviceFormatProperties2KHR",       wsi_GetPhysicalDeviceFormatProperties2),
    OV("vkGetPhysicalDeviceImageFormatProperties",      wsi_GetPhysicalDeviceImageFormatProperties),
    OV("vkGetPhysicalDeviceImageFormatProperties2",     wsi_GetPhysicalDeviceImageFormatProperties2),
    OV("vkGetPhysicalDeviceImageFormatProperties2KHR",  wsi_GetPhysicalDeviceImageFormatProperties2),
#endif
  #ifndef _WIN32
  OV("vkCreateAndroidSurfaceKHR", wsi_CreateAndroidSurfaceKHR),
#endif
    { NULL, NULL }
};

static const wsi_ov wsi_dev_ov[] = {
    OV("vkCreateSwapchainKHR",    wsi_CreateSwapchainKHR),
    OV("vkDestroySwapchainKHR",   wsi_DestroySwapchainKHR),
    OV("vkGetSwapchainImagesKHR", wsi_GetSwapchainImagesKHR),
    OV("vkAcquireNextImageKHR",   wsi_AcquireNextImageKHR),
    OV("vkQueuePresentKHR",       wsi_QueuePresentKHR),
    OV("vkGetDeviceProcAddr",     wsi_core_gdpa),
    OV("vkAcquireNextImage2KHR",                 wsi_AcquireNextImage2KHR),
    OV("vkGetDeviceGroupPresentCapabilitiesKHR", wsi_GetDeviceGroupPresentCapabilitiesKHR),
    OV("vkGetDeviceGroupSurfacePresentModesKHR", wsi_GetDeviceGroupSurfacePresentModesKHR),
    OV("vkSetDebugUtilsObjectNameEXT",    wsi_SetDebugUtilsObjectNameEXT),
    OV("vkSetDebugUtilsObjectTagEXT",     wsi_SetDebugUtilsObjectTagEXT),
    OV("vkQueueBeginDebugUtilsLabelEXT",  wsi_QueueBeginDebugUtilsLabelEXT),
    OV("vkQueueEndDebugUtilsLabelEXT",    wsi_QueueEndDebugUtilsLabelEXT),
    OV("vkQueueInsertDebugUtilsLabelEXT", wsi_QueueInsertDebugUtilsLabelEXT),
    OV("vkCmdBeginDebugUtilsLabelEXT",    wsi_CmdBeginDebugUtilsLabelEXT),
    OV("vkCmdEndDebugUtilsLabelEXT",      wsi_CmdEndDebugUtilsLabelEXT),
    OV("vkCmdInsertDebugUtilsLabelEXT",   wsi_CmdInsertDebugUtilsLabelEXT),
    OV("vkWaitSemaphores",             wsi_WaitSemaphores),
    OV("vkWaitSemaphoresKHR",          wsi_WaitSemaphores),
    OV("vkSignalSemaphore",            wsi_SignalSemaphore),
    OV("vkSignalSemaphoreKHR",         wsi_SignalSemaphore),
    OV("vkGetSemaphoreCounterValue",   wsi_GetSemaphoreCounterValue),
    OV("vkGetSemaphoreCounterValueKHR",wsi_GetSemaphoreCounterValue),
    OV("vkReleaseSwapchainImagesKHR", wsi_ReleaseSwapchainImagesKHR),
    OV("vkReleaseSwapchainImagesEXT", wsi_ReleaseSwapchainImagesKHR),
    { NULL, NULL }
};

static PFN_vkVoidFunction wsi_lookup(const wsi_ov* t, const char* n) {
    for (; t->n; t++) if (!strcmp(t->n, n)) return t->f;
    return NULL;
}

#ifndef WSI_NO_BC
/* Device-level BC hooks. Looked up BEFORE the layer chain (see wsi_gdpa/wsi_gipa) and only
 * handed out while the emulation is active on a created device. */
static const wsi_ov wsi_bc_ov[] = {
    OV("vkCreateBuffer",           wsi_bc_CreateBuffer),
    OV("vkCreateImage",            wsi_bc_CreateImage),
    OV("vkDestroyImage",           wsi_bc_DestroyImage),
    OV("vkCreateImageView",        wsi_bc_CreateImageView),
    OV("vkCmdCopyBufferToImage",   wsi_bc_CmdCopyBufferToImage),
    OV("vkCmdCopyImageToBuffer",   wsi_bc_CmdCopyImageToBuffer),
#ifdef VK_VERSION_1_3
    OV("vkCmdCopyBufferToImage2",    wsi_bc_CmdCopyBufferToImage2),
    OV("vkCmdCopyBufferToImage2KHR", wsi_bc_CmdCopyBufferToImage2),
    OV("vkCmdCopyImageToBuffer2",    wsi_bc_CmdCopyImageToBuffer2),
    OV("vkCmdCopyImageToBuffer2KHR", wsi_bc_CmdCopyImageToBuffer2),
#endif
    OV("vkBeginCommandBuffer",     wsi_bc_BeginCommandBuffer),
    OV("vkResetCommandBuffer",     wsi_bc_ResetCommandBuffer),
    OV("vkFreeCommandBuffers",     wsi_bc_FreeCommandBuffers),
    OV("vkDestroyDevice",          wsi_bc_DestroyDevice),
    { NULL, NULL }
};

static PFN_vkVoidFunction wsi_bc_lookup(const char* n) {
    if (!wsi_bc_ready) return NULL;
    return wsi_lookup(wsi_bc_ov, n);
}
#else
static PFN_vkVoidFunction wsi_bc_lookup(const char* n) { (void)n; return NULL; }
#endif


static PFN_vkVoidFunction VKAPI_CALL wsi_core_gipa(VkInstance i, const char* n) {
    if (!n) return NULL;
    PFN_vkVoidFunction f = wsi_ds_lookup(n);
    if (!f) f = wsi_lo_lookup(n);
    if (!f) f = wsi_fm_lookup(n);
    if (!f) f = wsi_cd_lookup(n);
    if (!f) f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    if (!f) f = wsi_s2_lookup(n);
    if (!f) f = wsi_lookup(wsi_inst_ov, n);
    if (!f) f = wsi_lookup(wsi_dev_ov, n);
    return f ? f : g_real_gipa(i, n);
}

static int wsi_has_suffix(const char* n, const char* suf) {
    size_t ln = strlen(n), ls = strlen(suf);
    return ln >= ls && !strcmp(n + ln - ls, suf);
}

static PFN_vkVoidFunction VKAPI_CALL wsi_core_gdpa(VkDevice d, const char* n) {
    if (!n) return NULL;

    PFN_vkVoidFunction f = wsi_ds_lookup(n);
    if (!f) f = wsi_lo_lookup(n);
    if (!f) f = wsi_fm_lookup(n);
    if (!f) f = wsi_cd_lookup(n);
    if (!f) f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    if (!f) f = wsi_s2_lookup(n);
    if (f) return f;
    f = wsi_lookup(wsi_dev_ov, n);
    if (f) return f;
    f = wsi_lookup(wsi_inst_ov, n);
    if (f) return f;

    if (!d) {
        if (g_c && g_c->inst) return g_real_gipa(g_c->inst, n);
        return NULL;
    }

    PFN_vkGetDeviceProcAddr real_gdpa = wsi_real_gdpa_get();
    if (!real_gdpa) return NULL;

    f = real_gdpa(d, n);

    if (!f && !wsi_has_suffix(n, "KHR") && !wsi_has_suffix(n, "EXT")) {
        char khr_name[128];
        snprintf(khr_name, sizeof(khr_name), "%sKHR", n);
        f = real_gdpa(d, khr_name);
        if (!f && g_c && g_c->inst) f = g_real_gipa(g_c->inst, khr_name);
    }

    if (!f && g_c && g_c->inst) f = g_real_gipa(g_c->inst, n);
    return f;
}

static PFN_vkVoidFunction VKAPI_CALL wsi_gipa(VkInstance i, const char* n) {
    if (!n) return NULL;
    if (!strcmp(n, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)wsi_gipa;
    if (!strcmp(n, "vkCreateInstance"))      return (PFN_vkVoidFunction)wsi_CreateInstance;
    if (!strcmp(n, "vkCreateDevice"))        return (PFN_vkVoidFunction)wsi_CreateDevice;

    PFN_vkVoidFunction own = wsi_ds_lookup(n);
    if (!own) own = wsi_lo_lookup(n);
    if (!own) own = wsi_fm_lookup(n);
    if (!own) own = wsi_cd_lookup(n);
    if (!own) own = wsi_dr_lookup(n);
    if (!own) own = wsi_bc_lookup(n);   /* before layers: BC hooks sit above the layer chain */
    if (!own) own = wsi_s2_lookup(n);
    if (own) return own;
    own = wsi_lookup(wsi_inst_ov, n);
    if (own) return own;

    if (g_nly && i) { PFN_vkVoidFunction f = g_ly[0].gipa(i, n); if (f) return f; }
    return wsi_core_gipa(i, n);
}

static PFN_vkVoidFunction VKAPI_CALL wsi_gdpa(VkDevice d, const char* n) {
    if (!n) return NULL;
    { PFN_vkVoidFunction b = wsi_ds_lookup(n); if (b) return b; }
    { PFN_vkVoidFunction b = wsi_lo_lookup(n); if (b) return b; }
    { PFN_vkVoidFunction b = wsi_fm_lookup(n); if (b) return b; }
    { PFN_vkVoidFunction b = wsi_cd_lookup(n); if (b) return b; }
    { PFN_vkVoidFunction b = wsi_dr_lookup(n); if (b) return b; }
    { PFN_vkVoidFunction b = wsi_bc_lookup(n); if (b) return b; }   /* BC hooks sit above the layers */
    { PFN_vkVoidFunction b = wsi_s2_lookup(n); if (b) return b; }
    if (g_nly && d && g_ly[0].gdpa) { PFN_vkVoidFunction f = g_ly[0].gdpa(d, n); if (f) return f; }
    return wsi_core_gdpa(d, n);
}

#define WSI_LD(n) do { PFN_vkGetDeviceProcAddr real_gdpa = wsi_real_gdpa_get(); \
    w.n = (PFN_vk##n)(real_gdpa ? real_gdpa(c->dev, "vk" #n) : NULL); \
    if (!w.n) { fprintf(stderr, "vulkan_error:: missing vk%s\n", #n); return 1; } } while (0)

static int wsi_load(mali_ctx* c) {
    MI(c, vkGetPhysicalDeviceMemoryProperties)(c->pd, &g_mp);
    WSI_LD(CreateImage); WSI_LD(DestroyImage); WSI_LD(GetImageMemoryRequirements);
    WSI_LD(GetImageSubresourceLayout);
    WSI_LD(AllocateMemory); WSI_LD(FreeMemory); WSI_LD(BindImageMemory);
    WSI_LD(CreateBuffer); WSI_LD(DestroyBuffer); WSI_LD(GetBufferMemoryRequirements);
    WSI_LD(BindBufferMemory); WSI_LD(MapMemory); WSI_LD(UnmapMemory);
    WSI_LD(InvalidateMappedMemoryRanges);
    WSI_LD(CreateCommandPool); WSI_LD(DestroyCommandPool); WSI_LD(AllocateCommandBuffers);
    WSI_LD(BeginCommandBuffer); WSI_LD(EndCommandBuffer);
    WSI_LD(CmdPipelineBarrier); WSI_LD(CmdCopyImageToBuffer);
    WSI_LD(CreateFence); WSI_LD(DestroyFence); WSI_LD(ResetFences); WSI_LD(WaitForFences);
    WSI_LD(CreateSemaphore); WSI_LD(DestroySemaphore);
    WSI_LD(QueueSubmit); WSI_LD(DeviceWaitIdle);

    PFN_vkGetDeviceProcAddr real_gdpa = wsi_real_gdpa_get();
    w.GetAndroidHardwareBufferPropertiesANDROID = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)
        (real_gdpa ? real_gdpa(c->dev, "vkGetAndroidHardwareBufferPropertiesANDROID") : NULL);
    w.GetMemoryFdPropertiesKHR = (PFN_vkGetMemoryFdPropertiesKHR)
        (real_gdpa ? real_gdpa(c->dev, "vkGetMemoryFdPropertiesKHR") : NULL);

    w.GetSemaphoreFdKHR = (PFN_vkGetSemaphoreFdKHR)
        (real_gdpa ? real_gdpa(c->dev, "vkGetSemaphoreFdKHR") : NULL);
    if (wsi_dbg_enabled()) {
        fprintf(stderr, "vulkan_debug: semaphore fd export = %d\n", w.GetSemaphoreFdKHR != NULL);
    }

#ifndef _WIN32
    const char* ahb_lib = getenv("HYBRIS_AHB_LIBRARY");
    void* l = shim_dlopen(ahb_lib && *ahb_lib ? ahb_lib : "libnativewindow.so", RTLD_NOW);
    if (l) {
        g_ahb.alloc    = (int (*)(const AHardwareBuffer_Desc*, AHardwareBuffer**))
                            shim_dlsym(l, "AHardwareBuffer_allocate");
        g_ahb.release  = (void (*)(AHardwareBuffer*))shim_dlsym(l, "AHardwareBuffer_release");
        g_ahb.describe = (void (*)(const AHardwareBuffer*, AHardwareBuffer_Desc*))
                            shim_dlsym(l, "AHardwareBuffer_describe");
        g_ahb.nh       = (const wsi_nh_t* (*)(const AHardwareBuffer*))
                            shim_dlsym(l, "AHardwareBuffer_getNativeHandle");
    }
    g_zc_ok = g_ahb.alloc && g_ahb.release && g_ahb.describe && g_ahb.nh &&
              w.GetAndroidHardwareBufferPropertiesANDROID;

    wsi_dh_init();
    if (g_dh.on) g_zc_ok = 1;
#else
    g_zc_ok = 0;
#endif
    if (wsi_dbg_enabled()) {
        fprintf(stderr, "vulkan_debug: zero-copy available = %d\n", g_zc_ok);
    }
    return 0;
}


static void wsi_attach(mali_ctx* c) {
    g_c = c;
    g_real_gipa = c->gipa;
    c->gipa = wsi_gipa;
    c->gdpa = wsi_gdpa;
}

#endif