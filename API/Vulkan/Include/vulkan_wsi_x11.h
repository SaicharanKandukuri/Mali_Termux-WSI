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

static pthread_mutex_t g_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static volatile unsigned g_dbg_draw_cnt, g_dbg_drawi_cnt, g_dbg_bind_cnt, g_dbg_present_cnt;
static unsigned long long g_dbg_last_pipe;
static float g_dbg_vp[4]; static int g_dbg_sc[4];
static int g_dbg_beginrp_cnt, g_dbg_vp_cnt, g_dbg_sc_cnt, g_dbg_ds_cnt, g_dbg_drawi_dbg_cnt;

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

static int wsi_d3d11_compat(void) {
    static int v = -1;
    if (v < 0) v = getenv("WSI_D3D11_COMPAT") ? 1 : 0;
    return v;
}

/* D3D11/DXVK requires several optional Vulkan features that Mali does not
 * expose.  fillModeNonSolid, shaderClipDistance and dualSrcBlend are now
 * advertised by their own emulation layers (clip/fill enabled by default,
 * dualSrcBlend opt-in via VK_EMU_DUALSRC=1).  Only the remaining features
 * D3D11 probing asks for are advertised here; wsi_clamp_features removes any
 * unsupported ones before vkCreateDevice, and WSI_STRIP_CLIP strips emitted
 * Clip/CullDistance variables when needed. */
static void wsi_forge_d3d11_core_features(VkPhysicalDeviceFeatures* f) {
    if (!wsi_d3d11_compat()) return;
    f->shaderCullDistance = VK_TRUE;
    f->multiViewport = VK_TRUE;
}

static void wsi_forge_d3d11_pnext_features(void* head) {
    if (!wsi_d3d11_compat()) return;
    for (VkBaseOutStructure* p = (VkBaseOutStructure*)head; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT)
            ((VkPhysicalDeviceTransformFeedbackFeaturesEXT*)p)->geometryStreams = VK_TRUE;
    }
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
    pthread_mutex_lock(&g_queue_mutex); w.DeviceWaitIdle(d); pthread_mutex_unlock(&g_queue_mutex);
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
    if (getenv("WSI_BC_DEBUG")) {
#ifndef _WIN32
        fprintf(stderr, "wsi_swap_create pid=%d dev=%llx sc=%llx mode=%d %ux%u n=%u kind=%d win=%u\n",
                (int)getpid(), (unsigned long long)dev, (unsigned long long)*out, (int)s->mode,
                s->ext.width, s->ext.height, s->n, (int)s->surf->kind, (unsigned)s->surf->win);
#else
        fprintf(stderr, "wsi_swap_create dev=%llx sc=%llx mode=%d %ux%u n=%u\n",
                (unsigned long long)dev, (unsigned long long)*out, (int)s->mode,
                s->ext.width, s->ext.height, s->n);
#endif
    }
    return VK_SUCCESS;
}

static void VKAPI_CALL wsi_DestroySwapchainKHR(VkDevice d, VkSwapchainKHR sc,
        const VkAllocationCallbacks* a) {
    (void)d; (void)a;
    if (getenv("WSI_BC_DEBUG"))
        fprintf(stderr, "wsi_swap_destroy dev=%llx sc=%llx\n", (unsigned long long)d, (unsigned long long)sc);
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
        pthread_mutex_lock(&g_queue_mutex);
        VkResult rq = w.QueueSubmit(g_c->queue, 1, &si, fence);
        pthread_mutex_unlock(&g_queue_mutex);
        return rq;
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
    pthread_mutex_lock(&g_queue_mutex); w.QueueSubmit(q, 1, &si, f); pthread_mutex_unlock(&g_queue_mutex);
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
    static int wsi_present_dbg_count;
    if (getenv("WSI_BC_DEBUG") && wsi_present_dbg_count < 12) {
        wsi_present_dbg_count++;
        for (uint32_t i = 0; i < pi->swapchainCount && i < 2; i++) {
            wsi_swapchain* ds = (wsi_swapchain*)WSI_H2P(pi->pSwapchains[i]);
            fprintf(stderr, "wsi_present dev=%llx sc=%llx idx=%u q=%llx\n",
                    (unsigned long long)(ds ? ds->dev : 0),
                    (unsigned long long)pi->pSwapchains[i], pi->pImageIndices[i],
                    (unsigned long long)q);
        }
    }
    if (getenv("WSI_BC_DEBUG")) {
        unsigned pc = __atomic_add_fetch(&g_dbg_present_cnt, 1, __ATOMIC_RELAXED);
        if (pc % 120 == 1) {
            unsigned dr = __atomic_exchange_n(&g_dbg_draw_cnt, 0, __ATOMIC_RELAXED);
            unsigned di = __atomic_exchange_n(&g_dbg_drawi_cnt, 0, __ATOMIC_RELAXED);
            unsigned bp = __atomic_exchange_n(&g_dbg_bind_cnt, 0, __ATOMIC_RELAXED);
            fprintf(stderr, "wsi_frame_stats presents=%u draws=%u drawIndexed=%u bindpipe=%u\n",
                    pc, dr, di, bp);
        }
    }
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
            pthread_mutex_lock(&g_queue_mutex); r = w.QueueSubmit(q, 1, &si, sf); pthread_mutex_unlock(&g_queue_mutex);
            s->sfd[idx] = -2;
            if (!r) {
                VkSemaphoreGetFdInfoKHR gi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                    .semaphore = s->isemaphore[idx],
                    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
                int fd = -2;
                if (!w.GetSemaphoreFdKHR(s->dev, &gi, &fd)) s->sfd[idx] = fd;
                if (s->sfd[idx] == -2) { pthread_mutex_lock(&g_queue_mutex); w.DeviceWaitIdle(s->dev); pthread_mutex_unlock(&g_queue_mutex); }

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
        pthread_mutex_lock(&g_queue_mutex); r = w.QueueSubmit(q, 1, &si, s->fence); pthread_mutex_unlock(&g_queue_mutex);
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
    int astc_ldr = f.textureCompressionASTC_LDR;
    int astc_hdr = h.textureCompressionASTC_HDR;
    /* The CPU BC upload path writes decoded RGBA8 texels into the image, so
     * keep the image RGBA8 and do not let the GPU ASTC transcode path claim it. */
    if (getenv("WSI_BC_CPU_DECODE")) astc_ldr = astc_hdr = 0;
    vkdtc_set_caps(astc_ldr, astc_hdr);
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
    wsi_forge_d3d11_core_features(f);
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
    VkResult r = wbc.CreateBuffer(d, &c, a, out);
    if (r == VK_SUCCESS && getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_createbuf buf=%llx size=%llu usage=0x%x\n",
                (unsigned long long)*out, (unsigned long long)ci->size, ci->usage);
    return r;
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
    if (getenv("WSI_SHADER_DEBUG") && vkdtc_is_bc(ci->format)) {
        uint32_t fvn = 0; int hasfl = 0;
        for (const VkBaseInStructure* p = (const VkBaseInStructure*)c.pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR) {
                hasfl = 1; fvn = ((const VkImageFormatListCreateInfoKHR*)p)->viewFormatCount;
            }
        fprintf(stderr, "wsi_bc_image pid=%d dev=%llx fmt=%d %ux%u depth=%u layers=%u mip=%u samples=%u flags=0x%x usage=0x%x fl=%d/%u\n",
                (int)getpid(), (unsigned long long)d,
                (int)ci->format, ci->extent.width, ci->extent.height, ci->extent.depth,
                ci->arrayLayers, ci->mipLevels, (unsigned)ci->samples, ci->flags, ci->usage, hasfl, fvn);
    }
    VkResult r = wbc.CreateImage(d, &c, a, out);
    if (getenv("WSI_SHADER_DEBUG") && vkdtc_is_bc(ci->format))
        fprintf(stderr, "wsi_bc_image_done img=%llx r=%d\n", (unsigned long long)(r == VK_SUCCESS ? *out : 0), r);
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
    int patched = vkdtc_patch_view_ci(ci, &c, &u);
    VkResult r = patched ? wbc.CreateImageView(d, &c, a, out) : wbc.CreateImageView(d, ci, a, out);
    if (getenv("WSI_BC_DEBUG"))
        fprintf(stderr, "wsi_bc_view pid=%d dev=%llx img=%llx vfmt=%d patched=%d r=%d out=%llx\n",
                (int)getpid(), (unsigned long long)d, (unsigned long long)ci->image,
                (int)ci->format, patched, r, (unsigned long long)(r == VK_SUCCESS && out ? *out : 0));
    return r;
}

/* ---- BC CPU decode path (D3D11 workaround) ---- */
#define WSI_BUF_TRACK_MAX 16384
typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize off; } wsi_buf_bind_t;
static wsi_buf_bind_t g_buf_binds[WSI_BUF_TRACK_MAX];
static int g_buf_bind_n;
#define WSI_MEM_MAP_MAX 512
typedef struct { VkDeviceMemory mem; void* ptr; VkDeviceSize off, size; } wsi_mem_map_t;
static wsi_mem_map_t g_mem_maps[WSI_MEM_MAP_MAX];
static int g_mem_map_n;
static pthread_mutex_t g_map_mu = PTHREAD_MUTEX_INITIALIZER;

#define WSI_CB_TRACK_MAX 8192
typedef struct { VkCommandBuffer cb; VkDevice dev; } wsi_cb_dev_t;
static wsi_cb_dev_t g_cb_devs[WSI_CB_TRACK_MAX];
static int g_cb_dev_n;
static pthread_mutex_t g_cb_mu = PTHREAD_MUTEX_INITIALIZER;

#ifndef WSI_NO_BC


#define WSI_SPV_OP_NAME 5
#define WSI_SPV_OP_MEMBER_NAME 6
#define WSI_SPV_OP_ENTRY_POINT 15
#define WSI_SPV_OP_TYPE_IMAGE 25
#define WSI_SPV_OP_TYPE_SAMPLER 26
#define WSI_SPV_OP_TYPE_SAMPLED_IMAGE 27
#define WSI_SPV_OP_TYPE_POINTER 32
#define WSI_SPV_OP_FUNCTION 54
#define WSI_SPV_OP_VARIABLE 59
#define WSI_SPV_OP_LOAD 61
#define WSI_SPV_OP_DECORATE 71
#define WSI_SPV_OP_COPY_OBJECT 83
#define WSI_SPV_OP_SAMPLED_IMAGE 86
#define WSI_SPV_OP_IMAGE 100

typedef struct {
    uint32_t id;
    uint32_t binding;
    uint32_t ptr_type;
    uint32_t img_type;
    uint32_t sampler_bind; /* chosen sampler binding, or 0xffffffff */
    int converted;
} wsi_spv_var_info;

typedef struct {
    uint32_t load_id;
    uint32_t var_id;
    uint32_t img_type;
    uint32_t sampled_type;
    uint32_t extract_id;
} wsi_spv_load_info;

typedef struct {
    uint32_t result_id;
    uint32_t image_op;
    uint32_t sampler_op;
    uint32_t image_var;
    uint32_t sampler_var;
} wsi_spv_si_info;

typedef struct {
    uint32_t binding;
    uint32_t sampler_binding;
} wsi_pair_info;

static int wsi_spv_is_debug_op(uint32_t op) {
    switch (op) {
        case 2: /* OpSourceContinued */
        case 3: /* OpSource */
        case 4: /* OpSourceExtension */
        case 5: /* OpName */
        case 6: /* OpMemberName */
        case 7: /* OpString */
        case 8: /* OpLine */
        case 15: /* OpEntryPoint */
        case 16: /* OpExecutionMode */
        case 17: /* OpCapability */
        case 71: /* OpDecorate */
        case 72: /* OpMemberDecorate */
        case 73: /* OpDecorationGroup */
        case 74: /* OpGroupDecorate */
        case 75: /* OpGroupMemberDecorate */
            return 1;
    }
    return 0;
}


/* Rewrite separate sampled-image + sampler variables into combined-image-sampler
 * variables at the same binding (descriptor set layout must be converted to
 * VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER for those bindings). */
int wsi_spv_combine_rewrite(const uint32_t* in, size_t nwords, uint32_t** out,
        size_t* out_words, wsi_pair_info* pairs, int* npairs) {
    if (nwords < 5) return 0;
    uint32_t original_bound = in[3];
    uint32_t next_id = original_bound;

    /* instruction index */
    size_t nins = 0;
    for (size_t off = 5; off < nwords; ) {
        uint32_t wc = in[off] >> 16;
        if (!wc || off + wc > nwords) return 0;
        nins++; off += wc;
    }
    size_t* ioff = malloc(nins * sizeof *ioff);
    uint32_t* iwc = malloc(nins * sizeof *iwc);
    uint32_t* iop = malloc(nins * sizeof *iop);
    if (!ioff || !iwc || !iop) return 0;
    {
        size_t k = 0;
        for (size_t off = 5; off < nwords; ) {
            uint32_t wc = in[off] >> 16;
            ioff[k] = off; iwc[k] = wc; iop[k] = in[off] & 0xffffu; k++;
            off += wc;
        }
    }

    uint32_t* bindings = calloc(nins, sizeof *bindings);
    uint32_t* ptr_to = calloc(nins, sizeof *ptr_to);       /* indexed by id? id max bound */
    uint32_t* ptr_storage = calloc(nins, sizeof *ptr_storage);
    uint32_t* var_type = calloc(nins, sizeof *var_type);   /* var id -> ptr type id */
    uint32_t* var_storage = calloc(nins, sizeof *var_storage);
    uint32_t* type_op = calloc(nins, sizeof *type_op);     /* id -> opcode of type instruction */
    uint32_t* image_type_sampled = calloc(nins, sizeof *image_type_sampled);
    uint32_t* load_ptr = calloc(nins, sizeof *load_ptr);   /* load result id -> pointer id */
    uint32_t* load_type = calloc(nins, sizeof *load_type); /* load result id -> result type id */
    if (!bindings || !ptr_to || !ptr_storage || !var_type || !var_storage ||
        !type_op || !image_type_sampled || !load_ptr || !load_type) return 0;

    /* pass 1: collect types, decorations, variables, loads */
    uint32_t first_global_pos = nins;
    for (size_t k = 0; k < nins; k++) {
        const uint32_t* w = in + ioff[k];
        uint32_t wc = iwc[k], op = iop[k];
        if (op == WSI_SPV_OP_VARIABLE) {
            if (wc >= 4 && first_global_pos == nins && w[3] != 7 /* Function */)
                first_global_pos = k;
            if (wc >= 4 && w[2] < nins) {
                var_type[w[2]] = w[1];
                var_storage[w[2]] = w[3];
            }
        } else if (op == WSI_SPV_OP_DECORATE) {
            if (wc >= 4 && w[1] < nins && w[2] == 33 /* Binding */)
                bindings[w[1]] = w[3];
        } else if (op == WSI_SPV_OP_TYPE_POINTER) {
            if (wc >= 4 && w[1] < nins) {
                ptr_to[w[1]] = w[3];
                ptr_storage[w[1]] = w[2];
                type_op[w[1]] = op;
            }
        } else if (op == WSI_SPV_OP_TYPE_IMAGE) {
            if (wc >= 9 && w[1] < nins) {
                type_op[w[1]] = op;
                image_type_sampled[w[1]] = w[7];
            }
        } else if (op == WSI_SPV_OP_TYPE_SAMPLER || op == WSI_SPV_OP_TYPE_SAMPLED_IMAGE) {
            if (wc >= 2 && w[1] < nins) type_op[w[1]] = op;
        } else if (op == WSI_SPV_OP_LOAD) {
            if (wc >= 4 && w[2] < nins) {
                load_ptr[w[2]] = w[3];
                load_type[w[2]] = w[1];
            }
        }
    }
    if (first_global_pos == nins) {
        for (size_t k = 0; k < nins; k++) if (iop[k] == WSI_SPV_OP_FUNCTION) { first_global_pos = k; break; }
    }

    /* identify image vars and sampler vars */
    wsi_spv_var_info* vars = calloc(nins, sizeof *vars);
    int nconv = 0;
    if (!vars) return 0;
    for (size_t k = 0; k < nins; k++) {
        const uint32_t* w = in + ioff[k];
        if (iop[k] != WSI_SPV_OP_VARIABLE || iwc[k] < 4 || w[3] != 0 || w[2] >= nins) continue;
        uint32_t vid = w[2];
        uint32_t ptype = w[1];
        if (ptype >= nins || ptr_to[ptype] >= nins) continue;
        uint32_t base = ptr_to[ptype];
        uint32_t bop = type_op[base];
        if (bop == WSI_SPV_OP_TYPE_IMAGE && image_type_sampled[base] == 1) {
            vars[vid].id = vid;
            vars[vid].binding = bindings[vid];
            vars[vid].ptr_type = ptype;
            vars[vid].img_type = base;
            vars[vid].sampler_bind = 0xffffffffu;
            vars[vid].converted = 1;
            nconv++;
        }
    }
    if (!nconv) {
        free(bindings); free(ptr_to); free(ptr_storage); free(var_type); free(var_storage);
        free(type_op); free(image_type_sampled); free(load_ptr); free(load_type); free(vars);
        free(ioff); free(iwc); free(iop);
        return 0;
    }

    /* collect OpSampledImage pairings */
    int nsi = 0;
    for (size_t k = 0; k < nins; k++) if (iop[k] == WSI_SPV_OP_SAMPLED_IMAGE) nsi++;
    wsi_spv_si_info* sis = calloc(nsi ? nsi : 1, sizeof *sis);
    int si_n = 0;
    if (!sis) return 0;
    for (size_t k = 0; k < nins; k++) {
        if (iop[k] != WSI_SPV_OP_SAMPLED_IMAGE) continue;
        const uint32_t* w = in + ioff[k];
        if (iwc[k] < 5) continue;
        uint32_t res = w[2], iopnd = w[3], sopnd = w[4];
        uint32_t iv = (iopnd < nins) ? load_ptr[iopnd] : 0;
        uint32_t sv = (sopnd < nins) ? load_ptr[sopnd] : 0;
        if (iv >= nins || !vars[iv].converted) continue;
        uint32_t sb = bindings[sv];
        if (vars[iv].sampler_bind == 0xffffffffu)
            vars[iv].sampler_bind = sb;
        else if (vars[iv].sampler_bind != sb) {
            /* multiple samplers for one image: keep first; log? */
            fprintf(stderr, "[spvcomb] warning: image var %u binding %u paired with multiple samplers (%u, %u)\n",
                    iv, vars[iv].binding, vars[iv].sampler_bind, sb);
        }
        sis[si_n].result_id = res;
        sis[si_n].image_op = iopnd;
        sis[si_n].sampler_op = sopnd;
        sis[si_n].image_var = iv;
        sis[si_n].sampler_var = sv;
        si_n++;
    }

    /* collect converted loads */
    int nloads = 0;
    for (size_t k = 0; k < nins; k++) {
        if (iop[k] != WSI_SPV_OP_LOAD || iwc[k] < 4) continue;
        uint32_t lid = in[ioff[k] + 2];
        uint32_t ptr = in[ioff[k] + 3];
        if (lid < nins && ptr < nins && vars[ptr].converted) nloads++;
    }
    wsi_spv_load_info* loads = calloc(nloads ? nloads : 1, sizeof *loads);
    int nl = 0;
    if (!loads) return 0;
    uint32_t* load_to_extract = calloc(nins, sizeof *load_to_extract);
    if (!load_to_extract) return 0;
    uint32_t* samp_to_combined = calloc(nins, sizeof *samp_to_combined); /* si result id -> sampled load id */
    if (!samp_to_combined) return 0;
    for (size_t k = 0; k < nins; k++) {
        if (iop[k] != WSI_SPV_OP_LOAD || iwc[k] < 4) continue;
        const uint32_t* w = in + ioff[k];
        uint32_t lid = w[2], ptr = w[3];
        if (lid >= nins || ptr >= nins || !vars[ptr].converted) continue;
        loads[nl].load_id = lid;
        loads[nl].var_id = ptr;
        loads[nl].img_type = vars[ptr].img_type;
        loads[nl].sampled_type = 0;
        loads[nl].extract_id = 0;
        nl++;
    }
    /* map OpSampledImage results -> converted load id */
    for (int i = 0; i < si_n; i++) {
        uint32_t op = sis[i].image_op;
        /* find load with load_id == op */
        for (int j = 0; j < nl; j++) if (loads[j].load_id == op) {
            if (sis[i].result_id < nins) samp_to_combined[sis[i].result_id] = op;
            break;
        }
    }
    /* find which loads have non-OpSampledImage uses */
    uint32_t* load_has_img_use = calloc(nins, sizeof *load_has_img_use);
    for (size_t k = 0; k < nins; k++) {
        uint32_t op = iop[k];
        if (wsi_spv_is_debug_op(op) || op == WSI_SPV_OP_SAMPLED_IMAGE || op == WSI_SPV_OP_LOAD) continue;
        const uint32_t* w = in + ioff[k];
        uint32_t q0 = (op == 62 || op == 99) ? 1u : 3u;
        for (uint32_t q = q0; q < iwc[k]; q++) {
            for (int j = 0; j < nl; j++) if (w[q] == loads[j].load_id) {
                load_has_img_use[j] = 1;
            }
        }
    }
    for (int j = 0; j < nl; j++) if (load_has_img_use[j]) loads[j].extract_id = next_id++;

    /* allocate sampled-image types and pointer types per distinct image type */
    typedef struct { uint32_t img_type, sampled_type, ptr_type; int new_ptr; int src_idx; } wsi_spv_tmap;
    wsi_spv_tmap tmap[64]; int ntmap = 0;
    for (int j = 0; j < nl; j++) {
        uint32_t it = loads[j].img_type;
        int found = -1;
        for (int q = 0; q < ntmap; q++) if (tmap[q].img_type == it) { found = q; break; }
        if (found < 0) {
            if (ntmap >= 64) return 0;
            uint32_t st = 0xffffffffu; int src_idx = -1;
            for (size_t k = 0; k < nins; k++) {
                if (iop[k] == WSI_SPV_OP_TYPE_SAMPLED_IMAGE && iwc[k] >= 3 && in[ioff[k] + 2] == it) {
                    st = in[ioff[k] + 1]; src_idx = (int)k; break;
                }
            }
            if (st == 0xffffffffu) st = next_id++;
            uint32_t newptr = 0xffffffffu; int new_ptr = 0;
            for (size_t k = 0; k < nins; k++) {
                if (iop[k] == WSI_SPV_OP_TYPE_POINTER && iwc[k] >= 4 &&
                    in[ioff[k] + 2] == 0 && in[ioff[k] + 3] == st) {
                    newptr = in[ioff[k] + 1]; break;
                }
            }
            if (newptr == 0xffffffffu) { newptr = next_id++; new_ptr = 1; }
            tmap[ntmap].img_type = it;
            tmap[ntmap].sampled_type = st;
            tmap[ntmap].ptr_type = newptr;
            tmap[ntmap].new_ptr = new_ptr;
            tmap[ntmap].src_idx = src_idx;
            ntmap++;
            found = ntmap - 1;
        }
        loads[j].sampled_type = tmap[found].sampled_type;
    }
    /* map var -> sampled ptr type */
    uint32_t* var_new_ptr = calloc(nins, sizeof *var_new_ptr);
    for (int j = 0; j < nl; j++) {
        uint32_t vid = loads[j].var_id;
        uint32_t it = loads[j].img_type;
        for (int q = 0; q < ntmap; q++) if (tmap[q].img_type == it) var_new_ptr[vid] = tmap[q].ptr_type;
    }
    /* map var -> sampled type */
    uint32_t* var_sampled_type = calloc(nins, sizeof *var_sampled_type);
    for (int j = 0; j < nl; j++) var_sampled_type[loads[j].var_id] = loads[j].sampled_type;
    uint32_t* load_sampled_type = calloc(nins, sizeof *load_sampled_type);
    uint32_t* load_extract = calloc(nins, sizeof *load_extract);
    for (int j = 0; j < nl; j++) {
        load_sampled_type[loads[j].load_id] = loads[j].sampled_type;
        load_extract[loads[j].load_id] = loads[j].extract_id;
    }

    /* output buffer max size: input + new instructions */
    size_t cap = nwords + 8 * (nl + 64) + 1024;
    uint32_t* o = malloc(cap * sizeof *o);
    if (!o) return 0;
    size_t ow = 0;
    for (int i = 0; i < 5; i++) o[ow++] = in[i];
    o[3] = next_id;
    for (size_t k = 0; k < nins; k++) {
        const uint32_t* w = in + ioff[k];
        uint32_t wc = iwc[k], op = iop[k];
        if (op == WSI_SPV_OP_TYPE_IMAGE && wc >= 2) {
            if (ow + wc + 8 >= cap) return 0;
            for (uint32_t q = 0; q < wc; q++) o[ow++] = w[q];
            for (int tq = 0; tq < ntmap; tq++) {
                if (tmap[tq].img_type != w[1]) continue;
                o[ow++] = (3u << 16) | WSI_SPV_OP_TYPE_SAMPLED_IMAGE;
                o[ow++] = tmap[tq].sampled_type;
                o[ow++] = tmap[tq].img_type;
                if (tmap[tq].new_ptr) {
                    o[ow++] = (4u << 16) | WSI_SPV_OP_TYPE_POINTER;
                    o[ow++] = tmap[tq].ptr_type;
                    o[ow++] = 0;
                    o[ow++] = tmap[tq].sampled_type;
                }
            }
            continue;
        }
        /* suppress original OpTypeSampledImage definitions that were moved (or synthesized) */
        if (op == WSI_SPV_OP_TYPE_SAMPLED_IMAGE) {
            int suppress = 0;
            for (int tq = 0; tq < ntmap; tq++) {
                if (tmap[tq].src_idx >= 0 && (size_t)tmap[tq].src_idx == k) { suppress = 1; break; }
                if (tmap[tq].img_type == w[2] && tmap[tq].sampled_type != w[1]) { suppress = 1; break; }
            }
            if (suppress) continue;
        }
        if (op == WSI_SPV_OP_VARIABLE && wc >= 4 && w[2] < nins && var_new_ptr[w[2]]) {
            if (ow + wc >= cap) return 0;
            o[ow++] = w[0];
            o[ow++] = var_new_ptr[w[2]];
            for (uint32_t q = 2; q < wc; q++) o[ow++] = w[q];
            continue;
        }
        if (op == WSI_SPV_OP_LOAD && wc >= 4 && w[2] < nins && load_sampled_type[w[2]]) {
            if (ow + wc + 5 >= cap) return 0;
            o[ow++] = w[0];
            o[ow++] = load_sampled_type[w[2]];
            for (uint32_t q = 2; q < wc; q++) o[ow++] = w[q];
            if (load_extract[w[2]]) {
                o[ow++] = (4u << 16) | WSI_SPV_OP_IMAGE;
                o[ow++] = load_type[w[2]]; /* original image type */
                o[ow++] = load_extract[w[2]];
                o[ow++] = w[2];
            }
            continue;
        }
        if (op == WSI_SPV_OP_SAMPLED_IMAGE && wc >= 5 && w[2] < nins && samp_to_combined[w[2]]) {
            /* sampled image now comes directly from the combined descriptor load */
            continue;
        }
        /* replace operands matching converted load with extract id, and OpSampledImage results */
        if (!wsi_spv_is_debug_op(op) && op != WSI_SPV_OP_LOAD) {
            if (ow + wc >= cap) return 0;
            size_t base = ow;
            for (uint32_t q = 0; q < wc; q++) o[ow++] = w[q];
            uint32_t q0 = (op == 62 || op == 99) ? 1u : 3u;
            for (uint32_t q = q0; q < wc; q++) {
                uint32_t v = w[q];
                if (v < nins && samp_to_combined[v])
                    o[base + q] = samp_to_combined[v];
                else if (v < nins && load_extract[v])
                    o[base + q] = load_extract[v];
            }
            continue;
        }
        if (ow + wc >= cap) return 0;
        for (uint32_t q = 0; q < wc; q++) o[ow++] = w[q];
    }
    /* produce pairs */
    int pc = 0;
    for (size_t k = 0; k < nins; k++) {
        if (k < nins && 0) {}
    }
    for (int v = 0; v < (int)nins; v++) {
        if (!vars[v].converted) continue;
        int dup = 0;
        for (int q = 0; q < pc; q++)
            if (pairs[q].binding == vars[v].binding) { dup = 1; break; }
        if (dup) continue;
        if (pc < 32) {
            pairs[pc].binding = vars[v].binding;
            pairs[pc].sampler_binding = vars[v].sampler_bind;
            pc++;
        }
    }
    *npairs = pc;
    *out = o;
    *out_words = ow;

    free(ioff); free(iwc); free(iop); free(bindings); free(ptr_to); free(ptr_storage);
    free(var_type); free(var_storage); free(type_op); free(image_type_sampled);
    free(load_ptr); free(load_type); free(vars); free(sis); free(loads);
    free(load_to_extract); free(samp_to_combined); free(load_has_img_use);
    free(var_new_ptr); free(var_sampled_type); free(load_sampled_type); free(load_extract);
    return 1;
}

#endif

/* ---- Combined image sampler workaround: Mali graphics pipelines sample black
 * from separate VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE descriptors. Rewrite SPIR-V and
 * descriptor set layouts/templates to use COMBINED_IMAGE_SAMPLER instead. ---- */
static int wsi_combined_sampler_enabled(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("WSI_COMBINED_SAMPLER");
        v = (e && *e && *e != '0') ? 1 : 0;
    }
    return v;
}

#define WSI_COMB_SHADER_MAX 512
static struct {
    VkShaderModule mod;
    int n;
    wsi_pair_info pairs[48];
} g_comb_shaders[WSI_COMB_SHADER_MAX];
static int g_comb_shader_n;
#define WSI_COMB_LAYOUT_MAX 512
static struct {
    VkPipelineLayout layout;
    int n;
    wsi_pair_info pairs[64];
} g_comb_layouts[WSI_COMB_LAYOUT_MAX];
static int g_comb_layout_n;
static pthread_mutex_t g_comb_mu = PTHREAD_MUTEX_INITIALIZER;
#define WSI_COMB_SAMPLER_MAX 8
static struct { VkDevice dev; VkSampler samp; } g_comb_samplers[WSI_COMB_SAMPLER_MAX];
static int g_comb_sampler_n;

static void wsi_comb_add_shader_pairs(VkShaderModule mod, const wsi_pair_info* pairs, int n) {
    if (!mod || n <= 0) return;
    pthread_mutex_lock(&g_comb_mu);
    int slot = -1;
    for (int i = 0; i < g_comb_shader_n; i++)
        if (g_comb_shaders[i].mod == mod) { slot = i; break; }
    if (slot < 0 && g_comb_shader_n < WSI_COMB_SHADER_MAX) slot = g_comb_shader_n++;
    if (slot >= 0) {
        g_comb_shaders[slot].mod = mod;
        int cnt = n < 48 ? n : 48;
        g_comb_shaders[slot].n = cnt;
        for (int i = 0; i < cnt; i++) g_comb_shaders[slot].pairs[i] = pairs[i];
    }
    pthread_mutex_unlock(&g_comb_mu);
}

static int wsi_comb_get_shader_pairs(VkShaderModule mod, wsi_pair_info* out, int maxn) {
    int n = 0;
    pthread_mutex_lock(&g_comb_mu);
    for (int i = 0; i < g_comb_shader_n; i++) {
        if (g_comb_shaders[i].mod != mod) continue;
        n = g_comb_shaders[i].n < maxn ? g_comb_shaders[i].n : maxn;
        for (int j = 0; j < n; j++) out[j] = g_comb_shaders[i].pairs[j];
        break;
    }
    pthread_mutex_unlock(&g_comb_mu);
    return n;
}

static void wsi_comb_record_layout_pairs(VkPipelineLayout layout, const wsi_pair_info* pairs, int n) {
    if (!layout || n <= 0) return;
    pthread_mutex_lock(&g_comb_mu);
    int slot = -1;
    for (int i = 0; i < g_comb_layout_n; i++)
        if (g_comb_layouts[i].layout == layout) { slot = i; break; }
    if (slot < 0 && g_comb_layout_n < WSI_COMB_LAYOUT_MAX) {
        slot = g_comb_layout_n++;
        g_comb_layouts[slot].layout = layout;
        g_comb_layouts[slot].n = 0;
    }
    if (slot >= 0) {
        for (int i = 0; i < n; i++) {
            int dup = 0;
            for (int j = 0; j < g_comb_layouts[slot].n; j++) {
                if (g_comb_layouts[slot].pairs[j].binding == pairs[i].binding &&
                    g_comb_layouts[slot].pairs[j].sampler_binding == pairs[i].sampler_binding) { dup = 1; break; }
            }
            if (!dup && g_comb_layouts[slot].n < 64)
                g_comb_layouts[slot].pairs[g_comb_layouts[slot].n++] = pairs[i];
        }
    }
    pthread_mutex_unlock(&g_comb_mu);
}

static uint32_t wsi_comb_find_sampler_binding(VkPipelineLayout layout, uint32_t img_binding) {
    uint32_t res = 0xffffffffu;
    pthread_mutex_lock(&g_comb_mu);
    for (int i = 0; i < g_comb_layout_n; i++) {
        if (g_comb_layouts[i].layout != layout) continue;
        for (int j = 0; j < g_comb_layouts[i].n; j++)
            if (g_comb_layouts[i].pairs[j].binding == img_binding) {
                res = g_comb_layouts[i].pairs[j].sampler_binding; break;
            }
        break;
    }
    if (res == 0xffffffffu) {
        for (int i = 0; i < g_comb_shader_n && res == 0xffffffffu; i++)
            for (int j = 0; j < g_comb_shaders[i].n; j++)
                if (g_comb_shaders[i].pairs[j].binding == img_binding) {
                    res = g_comb_shaders[i].pairs[j].sampler_binding; break;
                }
    }
    pthread_mutex_unlock(&g_comb_mu);
    return res;
}

static VkSampler wsi_comb_default_sampler(VkDevice dev) {
    pthread_mutex_lock(&g_comb_mu);
    for (int i = 0; i < g_comb_sampler_n; i++)
        if (g_comb_samplers[i].dev == dev) {
            VkSampler s = g_comb_samplers[i].samp;
            pthread_mutex_unlock(&g_comb_mu);
            return s;
        }
    VkSampler samp = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkCreateSampler cs = gd ? (PFN_vkCreateSampler)gd(dev, "vkCreateSampler") : NULL;
    if (cs) {
        VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sci.magFilter = VK_FILTER_NEAREST;
        sci.minFilter = VK_FILTER_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxAnisotropy = 1.0f;
        if (cs(dev, &sci, NULL, &samp) != VK_SUCCESS) samp = VK_NULL_HANDLE;
    }
    if (g_comb_sampler_n < WSI_COMB_SAMPLER_MAX) {
        g_comb_samplers[g_comb_sampler_n].dev = dev;
        g_comb_samplers[g_comb_sampler_n].samp = samp;
        g_comb_sampler_n++;
    }
    pthread_mutex_unlock(&g_comb_mu);
    return samp;
}

#define WSI_COMB_GREEN_MAX 4
static struct { VkDevice dev; VkImage img; VkDeviceMemory mem; VkImageView view; } g_comb_green[WSI_COMB_GREEN_MAX];
static int g_comb_green_n;

static VkImageView wsi_comb_green_view(VkDevice dev) {
    pthread_mutex_lock(&g_comb_mu);
    for (int i = 0; i < g_comb_green_n; i++)
        if (g_comb_green[i].dev == dev) {
            VkImageView v = g_comb_green[i].view;
            pthread_mutex_unlock(&g_comb_mu);
            return v;
        }
    VkImageView view = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    if (!gd || !g_c || !g_c->inst || !g_c->pd) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    PFN_vkCreateImage ci = (PFN_vkCreateImage)gd(dev, "vkCreateImage");
    PFN_vkGetImageMemoryRequirements gimr = (PFN_vkGetImageMemoryRequirements)gd(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory am = (PFN_vkAllocateMemory)gd(dev, "vkAllocateMemory");
    PFN_vkBindImageMemory bim = (PFN_vkBindImageMemory)gd(dev, "vkBindImageMemory");
    PFN_vkCreateImageView civ = (PFN_vkCreateImageView)gd(dev, "vkCreateImageView");
    PFN_vkGetPhysicalDeviceMemoryProperties gmp = (PFN_vkGetPhysicalDeviceMemoryProperties)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetDeviceQueue gdq = (PFN_vkGetDeviceQueue)gd(dev, "vkGetDeviceQueue");
    PFN_vkCreateCommandPool ccp = (PFN_vkCreateCommandPool)gd(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers acb = (PFN_vkAllocateCommandBuffers)gd(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer bcb = (PFN_vkBeginCommandBuffer)gd(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer ecb = (PFN_vkEndCommandBuffer)gd(dev, "vkEndCommandBuffer");
    PFN_vkCmdPipelineBarrier cpb = (PFN_vkCmdPipelineBarrier)gd(dev, "vkCmdPipelineBarrier");
    PFN_vkCmdClearColorImage ccci = (PFN_vkCmdClearColorImage)gd(dev, "vkCmdClearColorImage");
    PFN_vkCreateFence cf = (PFN_vkCreateFence)gd(dev, "vkCreateFence");
    PFN_vkQueueSubmit qs = (PFN_vkQueueSubmit)gd(dev, "vkQueueSubmit");
    PFN_vkWaitForFences wf = (PFN_vkWaitForFences)gd(dev, "vkWaitForFences");
    PFN_vkDestroyFence df = (PFN_vkDestroyFence)gd(dev, "vkDestroyFence");
    PFN_vkDestroyCommandPool dcp = (PFN_vkDestroyCommandPool)gd(dev, "vkDestroyCommandPool");
    PFN_vkCreateBuffer cbuf = (PFN_vkCreateBuffer)gd(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements gbmr = (PFN_vkGetBufferMemoryRequirements)gd(dev, "vkGetBufferMemoryRequirements");
    PFN_vkBindBufferMemory bbm = (PFN_vkBindBufferMemory)gd(dev, "vkBindBufferMemory");
    PFN_vkMapMemory mm = (PFN_vkMapMemory)gd(dev, "vkMapMemory");
    PFN_vkUnmapMemory umm = (PFN_vkUnmapMemory)gd(dev, "vkUnmapMemory");
    PFN_vkCmdCopyImageToBuffer citb = (PFN_vkCmdCopyImageToBuffer)gd(dev, "vkCmdCopyImageToBuffer");
    PFN_vkDestroyBuffer dbuf = (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fmem = (PFN_vkFreeMemory)gd(dev, "vkFreeMemory");
    if (!ci || !gimr || !am || !bim || !civ || !gmp || !gdq || !ccp || !acb || !bcb || !ecb ||
        !cpb || !ccci || !cf || !qs || !wf || !df || !dcp || !cbuf || !gbmr || !bbm || !mm || !umm ||
        !citb || !dbuf || !fmem) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = (VkExtent3D){ 2, 2, 1 };
    ici.mipLevels = 1; ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img = VK_NULL_HANDLE;
    if (ci(dev, &ici, NULL, &img) != VK_SUCCESS) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    VkMemoryRequirements mr;
    gimr(dev, img, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    gmp(g_c->pd, &mp);
    uint32_t ti = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { ti = i; break; }
    if (ti == ~0u) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size; mai.memoryTypeIndex = ti;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (am(dev, &mai, NULL, &mem) != VK_SUCCESS) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    if (bim(dev, img, mem, 0) != VK_SUCCESS) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    if (civ(dev, &vci, NULL, &view) != VK_SUCCESS) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.queueFamilyIndex = g_c->qfi;
    if (ccp(dev, &pci, NULL, &pool) != VK_SUCCESS) { pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.commandPool = pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (acb(dev, &cai, &cb) != VK_SUCCESS) { dcp(dev, pool, NULL); pthread_mutex_unlock(&g_comb_mu); return VK_NULL_HANDLE; }
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    bcb(cb, &bi);
    VkImageSubresourceRange rr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = img; ib.subresourceRange = rr;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    cpb(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkClearColorValue cv; memset(&cv, 0, sizeof cv);
    cv.float32[0] = 0.0f; cv.float32[1] = 1.0f; cv.float32[2] = 0.0f; cv.float32[3] = 1.0f;
    ccci(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rr);
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    cpb(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = 16; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer rbuf = VK_NULL_HANDLE;
    VkDeviceMemory rmem = VK_NULL_HANDLE;
    void* rptr = NULL;
    if (cbuf(dev, &bci, NULL, &rbuf) == VK_SUCCESS) {
        VkMemoryRequirements bmr; gbmr(dev, rbuf, &bmr);
        uint32_t bti = ~0u;
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((bmr.memoryTypeBits & (1u << i)) &&
                (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { bti = i; break; }
        if (bti != ~0u) {
            VkMemoryAllocateInfo bai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            bai.allocationSize = bmr.size; bai.memoryTypeIndex = bti;
            if (am(dev, &bai, NULL, &rmem) == VK_SUCCESS && bbm(dev, rbuf, rmem, 0) == VK_SUCCESS) {
                VkBufferImageCopy bic = { };
                bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                bic.imageSubresource.layerCount = 1;
                bic.imageExtent = (VkExtent3D){ 2, 2, 1 };
                citb(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbuf, 1, &bic);
            }
        }
    }
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    ib.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    cpb(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    ecb(cb);
    VkQueue q = VK_NULL_HANDLE;
    gdq(dev, g_c->qfi, 0, &q);
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    VkResult sr = VK_ERROR_UNKNOWN;
    if (q && cf(dev, &fci, NULL, &fence) == VK_SUCCESS) {
        pthread_mutex_lock(&g_queue_mutex);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1; si.pCommandBuffers = &cb;
        sr = qs(q, 1, &si, fence);
        if (sr == VK_SUCCESS) wf(dev, 1, &fence, VK_TRUE, 1000000000ull);
        pthread_mutex_unlock(&g_queue_mutex);
        df(dev, fence, NULL);
    }
    dcp(dev, pool, NULL);
    unsigned char px[4] = {0,0,0,0};
    if (rmem) {
        if (mm(dev, rmem, 0, 16, 0, &rptr) == VK_SUCCESS && rptr) {
            memcpy(px, rptr, 4);
            umm(dev, rmem);
        }
        fmem(dev, rmem, NULL);
    }
    if (rbuf) dbuf(dev, rbuf, NULL);
    if (getenv("WSI_COMB_DEBUG"))
        fprintf(stderr, "wsi_comb_green_px %u %u %u %u\n", px[0], px[1], px[2], px[3]);
    if (sr == VK_SUCCESS && g_comb_green_n < WSI_COMB_GREEN_MAX) {
        g_comb_green[g_comb_green_n].dev = dev;
        g_comb_green[g_comb_green_n].img = img;
        g_comb_green[g_comb_green_n].mem = mem;
        g_comb_green[g_comb_green_n].view = view;
        g_comb_green_n++;
    } else view = VK_NULL_HANDLE;
    if (getenv("WSI_COMB_DEBUG"))
        fprintf(stderr, "wsi_comb_green dev=%llx view=%llx sr=%d\n",
                (unsigned long long)dev, (unsigned long long)view, (int)sr);
    pthread_mutex_unlock(&g_comb_mu);
    return view;
}

#define WSI_DUT_MAX 128
#define WSI_DUT_ENTRIES 64

static struct {
    VkDescriptorUpdateTemplate tmpl;
    VkPipelineLayout layout;
    VkDescriptorSetLayout dsl;
    uint32_t n;
    struct { uint32_t binding, type, off; } e[WSI_DUT_ENTRIES];
} g_duts[WSI_DUT_MAX];
static int g_dut_n;
static int g_dut_updates;
static int g_comb_updates;

#define WSI_OVR_SETS 256
static VkDescriptorSet g_ovr_sets[WSI_OVR_SETS];
static int g_ovr_set_n;
static struct { VkDevice dev; VkDescriptorSetLayout dsl; VkDescriptorSet set; } g_ovr_cache[8];
static int g_ovr_cache_n;

static VkDescriptorSet wsi_comb_override_set(VkDevice dev, VkDescriptorSetLayout dsl) {
    for (int i = 0; i < g_ovr_cache_n; i++)
        if (g_ovr_cache[i].dev == dev && g_ovr_cache[i].dsl == dsl)
            return g_ovr_cache[i].set;
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    if (!gd || !dsl) return VK_NULL_HANDLE;
    PFN_vkCreateDescriptorPool cdp = (PFN_vkCreateDescriptorPool)gd(dev, "vkCreateDescriptorPool");
    PFN_vkAllocateDescriptorSets ads = (PFN_vkAllocateDescriptorSets)gd(dev, "vkAllocateDescriptorSets");
    PFN_vkUpdateDescriptorSets uds = (PFN_vkUpdateDescriptorSets)gd(dev, "vkUpdateDescriptorSets");
    if (!cdp || !ads || !uds) return VK_NULL_HANDLE;
    VkDescriptorPoolSize ps[2] = {
        { VK_DESCRIPTOR_TYPE_SAMPLER, 1 },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
    };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpci.maxSets = 1;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (cdp(dev, &dpci, NULL, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    dsai.descriptorPool = pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (ads(dev, &dsai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkSampler s = wsi_comb_default_sampler(dev);
    VkImageView gv = wsi_comb_green_view(dev);
    VkDescriptorImageInfo si = { };
    si.sampler = s;
    VkDescriptorImageInfo ci = { };
    ci.sampler = s;
    ci.imageView = gv;
    ci.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet w[2] = { };
    w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[0].dstSet = set; w[0].dstBinding = 0; w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; w[0].pImageInfo = &si;
    w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[1].dstSet = set; w[1].dstBinding = 1; w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].pImageInfo = &ci;
    uds(dev, 2, w, 0, NULL);
    if (g_ovr_cache_n < 8) {
        g_ovr_cache[g_ovr_cache_n].dev = dev;
        g_ovr_cache[g_ovr_cache_n].dsl = dsl;
        g_ovr_cache[g_ovr_cache_n].set = set;
        g_ovr_cache_n++;
    }
    if (getenv("WSI_COMB_DEBUG"))
        fprintf(stderr, "wsi_comb_ovrset dev=%llx dsl=%llx set=%llx gv=%llx s=%llx\n",
                (unsigned long long)dev, (unsigned long long)dsl, (unsigned long long)set,
                (unsigned long long)gv, (unsigned long long)s);
    return set;
}

static VkResult VKAPI_CALL wsi_track_CreateDescriptorUpdateTemplate(VkDevice dev,
        const VkDescriptorUpdateTemplateCreateInfo* ci, const VkAllocationCallbacks* a,
        VkDescriptorUpdateTemplate* out) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkCreateDescriptorUpdateTemplate real = gd ? (PFN_vkCreateDescriptorUpdateTemplate)gd(dev, "vkCreateDescriptorUpdateTemplate") : NULL;
    if (!real) real = gd ? (PFN_vkCreateDescriptorUpdateTemplate)gd(dev, "vkCreateDescriptorUpdateTemplateKHR") : NULL;
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    VkDescriptorUpdateTemplateEntry* mod = NULL;
    VkDescriptorUpdateTemplateCreateInfo ci2;
    const VkDescriptorUpdateTemplateCreateInfo* use_ci = ci;
    if (ci && wsi_combined_sampler_enabled() && !getenv("WSI_COMB_NO_TMPL") && ci->descriptorUpdateEntryCount) {
        mod = calloc(ci->descriptorUpdateEntryCount, sizeof *mod);
        if (mod) {
            for (uint32_t i = 0; i < ci->descriptorUpdateEntryCount; i++) {
                mod[i] = ci->pDescriptorUpdateEntries[i];
                if (mod[i].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
                    mod[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            }
            ci2 = *ci;
            ci2.pDescriptorUpdateEntries = mod;
            use_ci = &ci2;
        }
    }
    VkResult r = real(dev, use_ci, a, out);
    if (mod) {
        if (getenv("WSI_COMB_DEBUG")) {
            fprintf(stderr, "wsi_comb_tmpl dev=%llx layout=%llx r=%d", (unsigned long long)dev,
                    (unsigned long long)ci->pipelineLayout, r);
            for (uint32_t i = 0; i < ci->descriptorUpdateEntryCount && i < 16; i++)
                fprintf(stderr, " b%u:%d->%d", mod[i].dstBinding, (int)ci->pDescriptorUpdateEntries[i].descriptorType,
                        (int)mod[i].descriptorType);
            fprintf(stderr, "\n");
        }
        free(mod);
    }
    if (r == VK_SUCCESS && out && ci) {
        int slot = (g_dut_n < WSI_DUT_MAX) ? g_dut_n++ : -1;
        if (slot >= 0) {
            g_duts[slot].tmpl = *out;
            g_duts[slot].layout = ci->pipelineLayout;
            g_duts[slot].dsl = ci->descriptorSetLayout;
            uint32_t nc = ci->descriptorUpdateEntryCount < WSI_DUT_ENTRIES ? ci->descriptorUpdateEntryCount : WSI_DUT_ENTRIES;
            g_duts[slot].n = nc;
            for (uint32_t i = 0; i < nc; i++) {
                g_duts[slot].e[i].binding = ci->pDescriptorUpdateEntries[i].dstBinding;
                g_duts[slot].e[i].type = (uint32_t)ci->pDescriptorUpdateEntries[i].descriptorType;
                g_duts[slot].e[i].off = (uint32_t)ci->pDescriptorUpdateEntries[i].offset;
            }
        }
    }
    return r;
}

static void VKAPI_CALL wsi_track_UpdateDescriptorSetWithTemplate(VkDevice dev,
        VkDescriptorSet set, VkDescriptorUpdateTemplate tmpl, const void* data) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkUpdateDescriptorSetWithTemplate real = gd ? (PFN_vkUpdateDescriptorSetWithTemplate)gd(dev, "vkUpdateDescriptorSetWithTemplate") : NULL;
    if (!real) real = gd ? (PFN_vkUpdateDescriptorSetWithTemplate)gd(dev, "vkUpdateDescriptorSetWithTemplateKHR") : NULL;
    if (!real) return;
    int rec_idx = -1;
    for (int i = 0; i < g_dut_n; i++) if (g_duts[i].tmpl == tmpl) { rec_idx = i; break; }
    if (rec_idx >= 0 && data && wsi_combined_sampler_enabled()) {
        int has_sampled = 0;
        for (uint32_t j = 0; j < g_duts[rec_idx].n; j++)
            if (g_duts[rec_idx].e[j].type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) has_sampled = 1;
        if (has_sampled && getenv("WSI_COMB_OVERRIDE_SET") && g_ovr_set_n < WSI_OVR_SETS) {
            int found = 0;
            for (int k = 0; k < g_ovr_set_n; k++) if (g_ovr_sets[k] == set) { found = 1; break; }
            if (!found) g_ovr_sets[g_ovr_set_n++] = set;
        }
        char* pdata = (char*)data;
        for (uint32_t j = 0; j < g_duts[rec_idx].n; j++) {
            if (g_duts[rec_idx].e[j].type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) continue;
            uint32_t img_binding = g_duts[rec_idx].e[j].binding;
            uint32_t smp_binding = wsi_comb_find_sampler_binding(g_duts[rec_idx].layout, img_binding);
            VkSampler samp = VK_NULL_HANDLE;
            if (smp_binding != 0xffffffffu) {
                for (uint32_t k = 0; k < g_duts[rec_idx].n; k++)
                    if (g_duts[rec_idx].e[k].binding == smp_binding &&
                        g_duts[rec_idx].e[k].type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                        samp = *(const VkSampler*)(pdata + g_duts[rec_idx].e[k].off);
                        break;
                    }
            }
            if (samp == VK_NULL_HANDLE) {
                for (uint32_t k = 0; k < g_duts[rec_idx].n; k++)
                    if (g_duts[rec_idx].e[k].type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                        VkSampler s = *(const VkSampler*)(pdata + g_duts[rec_idx].e[k].off);
                        if (s != VK_NULL_HANDLE) { samp = s; break; }
                    }
            }
            if (samp == VK_NULL_HANDLE) samp = wsi_comb_default_sampler(dev);
            VkDescriptorImageInfo* ii = (VkDescriptorImageInfo*)(pdata + g_duts[rec_idx].e[j].off);
            ii->sampler = samp;
            if ((getenv("WSI_BC_DEBUG") || getenv("WSI_COMB_DEBUG")) && g_comb_updates < 12) {
                g_comb_updates++;
                fprintf(stderr, "wsi_comb_upd dev=%llx set=%llx b%u<-s%u smp=%llx img=%llx\n",
                        (unsigned long long)dev, (unsigned long long)set, img_binding, smp_binding,
                        (unsigned long long)samp, (unsigned long long)ii->imageView);
            }
        }
    }
    if (getenv("WSI_BC_DEBUG") && g_dut_updates < 40 && rec_idx >= 0) {
        g_dut_updates++;
        fprintf(stderr, "wsi_updtmpl dev=%llx set=%llx tmpl=%llx data=%p", (unsigned long long)dev,
                (unsigned long long)set, (unsigned long long)tmpl, data);
        for (uint32_t j = 0; j < g_duts[rec_idx].n; j++) {
            uint32_t t = g_duts[rec_idx].e[j].type;
            const char* p = (const char*)data + g_duts[rec_idx].e[j].off;
            if (t == VK_DESCRIPTOR_TYPE_SAMPLER) {
                VkSampler s = *(const VkSampler*)p;
                fprintf(stderr, " [b%u S %llx]", g_duts[rec_idx].e[j].binding, (unsigned long long)s);
            } else if (t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                       t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
                const VkDescriptorImageInfo* ii = (const VkDescriptorImageInfo*)p;
                fprintf(stderr, " [b%u I t%d s=%llx v=%llx l=%d]", g_duts[rec_idx].e[j].binding, t,
                        (unsigned long long)ii->sampler, (unsigned long long)ii->imageView, (int)ii->imageLayout);
            } else {
                fprintf(stderr, " [b%u t%d]", g_duts[rec_idx].e[j].binding, t);
            }
        }
        fprintf(stderr, "\n");
    }
    if (rec_idx >= 0 && data && wsi_combined_sampler_enabled() && getenv("WSI_COMB_DIRECT_UPDATE")) {
        uint32_t n = g_duts[rec_idx].n;
        VkWriteDescriptorSet* writes = calloc(n, sizeof *writes);
        VkDescriptorImageInfo* infos = calloc(n, sizeof *infos);
        VkDescriptorBufferInfo* bufs = calloc(n, sizeof *bufs);
        if (writes && infos && bufs) {
            uint32_t nw = 0;
            for (uint32_t j = 0; j < n; j++) {
                uint32_t ot = g_duts[rec_idx].e[j].type;
                uint32_t nt = ot == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : ot;
                const char* p = (const char*)data + g_duts[rec_idx].e[j].off;
                VkWriteDescriptorSet* w = &writes[nw];
                w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                w->dstSet = set;
                w->dstBinding = g_duts[rec_idx].e[j].binding;
                w->dstArrayElement = 0;
                w->descriptorCount = 1;
                w->descriptorType = (VkDescriptorType)nt;
                if (nt == VK_DESCRIPTOR_TYPE_SAMPLER || nt == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                    nt == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || nt == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
                    infos[nw] = *(const VkDescriptorImageInfo*)p;
                    if (ot == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                        uint32_t sb = wsi_comb_find_sampler_binding(g_duts[rec_idx].layout,
                                g_duts[rec_idx].e[j].binding);
                        VkSampler s = VK_NULL_HANDLE;
                        if (sb != 0xffffffffu) {
                            for (uint32_t k = 0; k < n; k++)
                                if (g_duts[rec_idx].e[k].binding == sb &&
                                    g_duts[rec_idx].e[k].type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                                    s = *(const VkSampler*)((const char*)data + g_duts[rec_idx].e[k].off);
                                    break;
                                }
                        }
                        if (s == VK_NULL_HANDLE) {
                            for (uint32_t k = 0; k < n; k++)
                                if (g_duts[rec_idx].e[k].type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                                    VkSampler s2 = *(const VkSampler*)((const char*)data + g_duts[rec_idx].e[k].off);
                                    if (s2 != VK_NULL_HANDLE) { s = s2; break; }
                                }
                        }
                        if (s == VK_NULL_HANDLE || getenv("WSI_COMB_FORCE_DEFAULT_SAMPLER"))
                            s = wsi_comb_default_sampler(dev);
                        infos[nw].sampler = s;
                        if (getenv("WSI_COMB_DUMMY_GREEN")) {
                            VkImageView gv = wsi_comb_green_view(dev);
                            if (gv) {
                                infos[nw].imageView = gv;
                                infos[nw].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            }
                        }
                        if (getenv("WSI_COMB_DEBUG"))
                            fprintf(stderr, "wsi_comb_direct dev=%llx set=%llx b%u<-s%u smp=%llx img=%llx l=%d\n",
                                    (unsigned long long)dev, (unsigned long long)set,
                                    g_duts[rec_idx].e[j].binding, sb,
                                    (unsigned long long)s, (unsigned long long)infos[nw].imageView,
                                    (int)infos[nw].imageLayout);
                    }
                    w->pImageInfo = &infos[nw];
                } else if (nt == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || nt == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
                           nt == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                           nt == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
                    bufs[nw] = *(const VkDescriptorBufferInfo*)p;
                    w->pBufferInfo = &bufs[nw];
                }
                nw++;
            }
            PFN_vkGetDeviceProcAddr gd2 = wsi_real_gdpa_get();
            PFN_vkUpdateDescriptorSets ur = gd2 ? (PFN_vkUpdateDescriptorSets)gd2(dev, "vkUpdateDescriptorSets") : NULL;
            if (getenv("WSI_COMB_DEBUG"))
                fprintf(stderr, "wsi_comb_direct_call dev=%llx nw=%u ur=%p\n",
                        (unsigned long long)dev, nw, (void*)ur);
            if (ur) ur(dev, nw, writes, 0, NULL);
        }
        free(writes); free(infos); free(bufs);
        return;
    }
    real(dev, set, tmpl, data);
}

static VkResult VKAPI_CALL wsi_track_CreateRenderPass(VkDevice dev,
        const VkRenderPassCreateInfo* ci, const VkAllocationCallbacks* a, VkRenderPass* out) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkCreateRenderPass real = gd ? (PFN_vkCreateRenderPass)gd(dev, "vkCreateRenderPass") : NULL;
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = real(dev, ci, a, out);
    if (getenv("WSI_COMB_DEBUG") && ci) {
        fprintf(stderr, "wsi_renderpass rp=%llx r=%d attN=%u subN=%u", (unsigned long long)(out ? *out : 0), r,
                ci->attachmentCount, ci->subpassCount);
        for (uint32_t i = 0; i < ci->attachmentCount && i < 4; i++)
            fprintf(stderr, " [a%u fmt=%d load=%d store=%d il=%d fl=%d]", i,
                    (int)ci->pAttachments[i].format, (int)ci->pAttachments[i].loadOp,
                    (int)ci->pAttachments[i].storeOp, (int)ci->pAttachments[i].initialLayout,
                    (int)ci->pAttachments[i].finalLayout);
        if (ci->subpassCount && ci->pSubpasses)
            fprintf(stderr, " sub0color=%u", ci->pSubpasses[0].colorAttachmentCount);
        fprintf(stderr, "\n");
    }
    return r;
}

static VkResult VKAPI_CALL wsi_track_CreateDescriptorSetLayout(VkDevice dev,
        const VkDescriptorSetLayoutCreateInfo* ci, const VkAllocationCallbacks* a,
        VkDescriptorSetLayout* out) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkCreateDescriptorSetLayout real = gd ? (PFN_vkCreateDescriptorSetLayout)gd(dev, "vkCreateDescriptorSetLayout") : NULL;
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    VkDescriptorSetLayoutBinding* mod = NULL;
    const VkDescriptorSetLayoutBinding* use_b = ci ? ci->pBindings : NULL;
    if (ci && ci->bindingCount && wsi_combined_sampler_enabled() && !getenv("WSI_COMB_NO_LAYOUT")) {
        mod = calloc(ci->bindingCount, sizeof *mod);
        if (mod) {
            for (uint32_t i = 0; i < ci->bindingCount; i++) {
                mod[i] = ci->pBindings[i];
                if (mod[i].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
                    mod[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            }
            use_b = mod;
        }
    }
    VkDescriptorSetLayoutCreateInfo ci2;
    const VkDescriptorSetLayoutCreateInfo* use_ci = ci;
    if (ci && mod) { ci2 = *ci; ci2.pBindings = use_b; use_ci = &ci2; }
    VkResult r = real(dev, use_ci, a, out);
    if (mod) {
        if (getenv("WSI_COMB_DEBUG")) {
            fprintf(stderr, "wsi_comb_layout dev=%llx", (unsigned long long)dev);
            for (uint32_t i = 0; i < ci->bindingCount && i < 8; i++)
                fprintf(stderr, " b%u:%d->%d", mod[i].binding,
                        (int)ci->pBindings[i].descriptorType, (int)mod[i].descriptorType);
            fprintf(stderr, " r=%d\n", r);
        }
        free(mod);
    }
    if (getenv("WSI_BC_DEBUG") && ci) {
        fprintf(stderr, "wsi_dslayout dev=%llx n=%u", (unsigned long long)dev, ci->bindingCount);
        for (uint32_t i = 0; i < ci->bindingCount && i < 8; i++)
            fprintf(stderr, " [b%u t=%d c=%u s=0x%x]", ci->pBindings[i].binding,
                    (int)ci->pBindings[i].descriptorType, ci->pBindings[i].descriptorCount,
                    ci->pBindings[i].stageFlags);
        fprintf(stderr, "\n");
    }
    return r;
}

static VkResult VKAPI_CALL wsi_track_CreateDescriptorPool(VkDevice dev,
        const VkDescriptorPoolCreateInfo* ci, const VkAllocationCallbacks* a, VkDescriptorPool* out) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkCreateDescriptorPool real = gd ? (PFN_vkCreateDescriptorPool)gd(dev, "vkCreateDescriptorPool") : NULL;
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    if (!ci || !wsi_combined_sampler_enabled() || getenv("WSI_COMB_NO_POOL") || !ci->poolSizeCount)
        return real(dev, ci, a, out);
    uint32_t n = ci->poolSizeCount;
    VkDescriptorPoolSize* sizes = calloc(n + 1, sizeof *sizes);
    if (!sizes) return real(dev, ci, a, out);
    uint32_t outn = 0, sampled = 0; int has_comb = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ci->pPoolSizes[i].type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
            sampled += ci->pPoolSizes[i].descriptorCount;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        if (ci->pPoolSizes[i].type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) continue;
        sizes[outn] = ci->pPoolSizes[i];
        if (sizes[outn].type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
            sizes[outn].descriptorCount += sampled;
            has_comb = 1;
        }
        outn++;
    }
    if (!has_comb && sampled) {
        sizes[outn].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sizes[outn].descriptorCount = sampled;
        outn++;
    }
    VkDescriptorPoolCreateInfo ci2 = *ci;
    ci2.pPoolSizes = sizes; ci2.poolSizeCount = outn;
    VkResult r = real(dev, &ci2, a, out);
    free(sizes);
    return r;
}

static void VKAPI_CALL wsi_track_UpdateDescriptorSets(VkDevice dev, uint32_t nw,
        const VkWriteDescriptorSet* pw, uint32_t nc, const VkCopyDescriptorSet* pc) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkUpdateDescriptorSets real = gd ? (PFN_vkUpdateDescriptorSets)gd(dev, "vkUpdateDescriptorSets") : NULL;
    if (!real) return;
    if (getenv("WSI_BC_DEBUG")) {
        for (uint32_t i = 0; i < nw && i < 8; i++) {
            const VkWriteDescriptorSet* w = &pw[i];
            unsigned long long img = 0, smp = 0;
            if (w->pImageInfo && w->descriptorCount) {
                if (w->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) smp = (unsigned long long)w->pImageInfo[0].sampler;
                else { img = (unsigned long long)w->pImageInfo[0].imageView; smp = (unsigned long long)w->pImageInfo[0].sampler; }
            }
            fprintf(stderr, "wsi_updds dev=%llx set=%llx bind=%u type=%d n=%u img=%llx smp=%llx\n",
                    (unsigned long long)dev, (unsigned long long)w->dstSet, w->dstBinding,
                    (int)w->descriptorType, w->descriptorCount, img, smp);
        }
    }
    real(dev, nw, pw, nc, pc);
}

static VkResult VKAPI_CALL wsi_track_AllocateCommandBuffers(VkDevice dev,
        const VkCommandBufferAllocateInfo* ai, VkCommandBuffer* cbs) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkAllocateCommandBuffers real = gd ? (PFN_vkAllocateCommandBuffers)gd(dev, "vkAllocateCommandBuffers") : NULL;
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = real(dev, ai, cbs);
    if (r == VK_SUCCESS && cbs) {
        pthread_mutex_lock(&g_cb_mu);
        for (uint32_t i = 0; i < ai->commandBufferCount; i++) {
            VkCommandBuffer cb = cbs[i];
            int found = -1;
            for (int j = 0; j < g_cb_dev_n; j++) if (g_cb_devs[j].cb == cb) { found = j; break; }
            if (found < 0 && g_cb_dev_n < WSI_CB_TRACK_MAX) found = g_cb_dev_n++;
            if (found >= 0) { g_cb_devs[found].cb = cb; g_cb_devs[found].dev = dev; }
        }
        pthread_mutex_unlock(&g_cb_mu);
    }
    return r;
}

static VkDevice wsi_cb_device(VkCommandBuffer cb) {
    VkDevice d = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_cb_mu);
    for (int i = 0; i < g_cb_dev_n; i++) if (g_cb_devs[i].cb == cb) { d = g_cb_devs[i].dev; break; }
    pthread_mutex_unlock(&g_cb_mu);
    return d ? d : (g_c ? g_c->dev : VK_NULL_HANDLE);
}

static void VKAPI_CALL wsi_track_BindBufferMemory(VkDevice dev, VkBuffer buf, VkDeviceMemory mem,
        VkDeviceSize off) {
    PFN_vkBindBufferMemory real = (PFN_vkBindBufferMemory)wsi_real_gdpa_get()(dev, "vkBindBufferMemory");
    if (!real) return;
    real(dev, buf, mem, off);
    pthread_mutex_lock(&g_map_mu);
    int found = -1;
    for (int i = 0; i < g_buf_bind_n; i++)
        if (g_buf_binds[i].buf == buf) { found = i; break; }
    if (found < 0 && g_buf_bind_n < WSI_BUF_TRACK_MAX) found = g_buf_bind_n++;
    if (found >= 0) {
        g_buf_binds[found].buf = buf;
        g_buf_binds[found].mem = mem;
        g_buf_binds[found].off = off;
    }
    pthread_mutex_unlock(&g_map_mu);
}

static VkResult VKAPI_CALL wsi_track_MapMemory(VkDevice dev, VkDeviceMemory mem, VkDeviceSize off,
        VkDeviceSize size, VkMemoryMapFlags flags, void** pp) {
    PFN_vkMapMemory real = (PFN_vkMapMemory)wsi_real_gdpa_get()(dev, "vkMapMemory");
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = real(dev, mem, off, size, flags, pp);
    if (r == VK_SUCCESS && pp) {
        pthread_mutex_lock(&g_map_mu);
        int found = -1;
        for (int i = 0; i < g_mem_map_n; i++)
            if (g_mem_maps[i].mem == mem) { found = i; break; }
        if (found < 0 && g_mem_map_n < WSI_MEM_MAP_MAX) found = g_mem_map_n++;
        if (found >= 0) {
            g_mem_maps[found].mem = mem;
            g_mem_maps[found].ptr = *pp;
            g_mem_maps[found].off = off;
            g_mem_maps[found].size = size;
        }
        pthread_mutex_unlock(&g_map_mu);
    }
    return r;
}

static void VKAPI_CALL wsi_track_UnmapMemory(VkDevice dev, VkDeviceMemory mem) {
    PFN_vkUnmapMemory real = (PFN_vkUnmapMemory)wsi_real_gdpa_get()(dev, "vkUnmapMemory");
    pthread_mutex_lock(&g_map_mu);
    for (int i = 0; i < g_mem_map_n; i++)
        if (g_mem_maps[i].mem == mem) {
            g_mem_maps[i] = g_mem_maps[--g_mem_map_n];
            break;
        }
    pthread_mutex_unlock(&g_map_mu);
    if (real) real(dev, mem);
}

static void* wsi_get_mapped_ptr(VkBuffer buf, VkDeviceSize offset) {
    void* res = NULL;
    pthread_mutex_lock(&g_map_mu);
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize base = 0;
    for (int i = 0; i < g_buf_bind_n; i++)
        if (g_buf_binds[i].buf == buf) {
            mem = g_buf_binds[i].mem;
            base = g_buf_binds[i].off + offset;
            break;
        }
    if (mem != VK_NULL_HANDLE) {
        for (int i = 0; i < g_mem_map_n; i++)
            if (g_mem_maps[i].mem == mem && g_mem_maps[i].ptr && base >= g_mem_maps[i].off &&
                (g_mem_maps[i].size == VK_WHOLE_SIZE ||
                 base < g_mem_maps[i].off + g_mem_maps[i].size)) {
                res = (char*)g_mem_maps[i].ptr + (base - g_mem_maps[i].off);
                break;
            }
    }
    pthread_mutex_unlock(&g_map_mu);
    return res;
}

#define WSI_CPU_STAGE_MAX 4096
typedef struct { VkCommandBuffer cb; VkDevice dev; VkBuffer buf; VkDeviceMemory mem; } wsi_cpu_stage_t;
static wsi_cpu_stage_t g_cpu_stages[WSI_CPU_STAGE_MAX];
static int g_cpu_stage_n;
static pthread_mutex_t g_stage_mu = PTHREAD_MUTEX_INITIALIZER;

static void wsi_cpu_cleanup_cb(VkCommandBuffer cb, int all) {
    if (getenv("WSI_BC_KEEP_STAGE")) return;
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    if (!gd || !g_c) return;
    PFN_vkDestroyBuffer db = (PFN_vkDestroyBuffer)gd(g_c->dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fm = (PFN_vkFreeMemory)gd(g_c->dev, "vkFreeMemory");
    if (!db || !fm) return;
    pthread_mutex_lock(&g_stage_mu);
    for (int i = 0; i < g_cpu_stage_n; ) {
        if (all || g_cpu_stages[i].cb == cb) {
            VkDevice sd = g_cpu_stages[i].dev ? g_cpu_stages[i].dev : g_c->dev;
            db(sd, g_cpu_stages[i].buf, NULL);
            fm(sd, g_cpu_stages[i].mem, NULL);
            g_cpu_stages[i] = g_cpu_stages[--g_cpu_stage_n];
        } else i++;
    }
    pthread_mutex_unlock(&g_stage_mu);
}

static int wsi_cpu_alloc_stage(VkCommandBuffer cb, size_t size, VkBuffer* out_buf,
        VkDeviceMemory* out_mem, void** out_ptr) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    if (!gd || !g_c) return 0;
    VkDevice dev = wsi_cb_device(cb);
    if (!dev) return 0;
    PFN_vkCreateBuffer cb_fn = (PFN_vkCreateBuffer)gd(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements req_fn = (PFN_vkGetBufferMemoryRequirements)gd(dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory am = (PFN_vkAllocateMemory)gd(dev, "vkAllocateMemory");
    PFN_vkBindBufferMemory bbm = (PFN_vkBindBufferMemory)gd(dev, "vkBindBufferMemory");
    PFN_vkMapMemory mm = (PFN_vkMapMemory)gd(dev, "vkMapMemory");
    PFN_vkGetPhysicalDeviceMemoryProperties gmp = (PFN_vkGetPhysicalDeviceMemoryProperties)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceMemoryProperties");
    if (!cb_fn || !req_fn || !am || !bbm || !mm || !gmp) return 0;
    VkPhysicalDeviceMemoryProperties mp;
    gmp(g_c->pd, &mp);
    uint32_t ti = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            ti = i; break;
        }
    if (ti == ~0u) return 0;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size < 4096 ? 4096 : size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buf = VK_NULL_HANDLE;
    if (cb_fn(dev, &bi, NULL, &buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    req_fn(dev, buf, &mr);
    if (!(mr.memoryTypeBits & (1u << ti))) {
        ti = ~0u;
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((mr.memoryTypeBits & (1u << i)) &&
                (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { ti = i; break; }
    }
    if (ti == ~0u) {
        PFN_vkDestroyBuffer db = (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer");
        if (db) db(dev, buf, NULL);
        return 0;
    }
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = ti;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (am(dev, &ai, NULL, &mem) != VK_SUCCESS) {
        PFN_vkDestroyBuffer db = (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer");
        if (db) db(dev, buf, NULL);
        return 0;
    }
    if (bbm(dev, buf, mem, 0) != VK_SUCCESS) {
        PFN_vkDestroyBuffer db = (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer");
        PFN_vkFreeMemory fm = (PFN_vkFreeMemory)gd(dev, "vkFreeMemory");
        if (db) db(dev, buf, NULL);
        if (fm) fm(dev, mem, NULL);
        return 0;
    }
    void* ptr = NULL;
    if (mm(dev, mem, 0, mr.size, 0, &ptr) != VK_SUCCESS) {
        PFN_vkDestroyBuffer db = (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer");
        PFN_vkFreeMemory fm = (PFN_vkFreeMemory)gd(dev, "vkFreeMemory");
        if (db) db(dev, buf, NULL);
        if (fm) fm(dev, mem, NULL);
        return 0;
    }
    pthread_mutex_lock(&g_stage_mu);
    int slot = (g_cpu_stage_n < WSI_CPU_STAGE_MAX) ? g_cpu_stage_n++ : -1;
    if (slot >= 0) {
        g_cpu_stages[slot].cb = cb;
        g_cpu_stages[slot].dev = dev;
        g_cpu_stages[slot].buf = buf;
        g_cpu_stages[slot].mem = mem;
    }
    pthread_mutex_unlock(&g_stage_mu);
    if (slot < 0) {
        PFN_vkDestroyBuffer db = (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer");
        PFN_vkFreeMemory fm = (PFN_vkFreeMemory)gd(dev, "vkFreeMemory");
        if (db) db(dev, buf, NULL);
        if (fm) fm(dev, mem, NULL);
        return 0;
    }
    *out_buf = buf; *out_mem = mem; *out_ptr = ptr;
    if (getenv("WSI_SHADER_DEBUG") || getenv("WSI_BC_DEBUG"))
        fprintf(stderr, "wsi_cpu_stage pid=%d dev=%llx buf=%llx mem=%llx size=%zu req=%llu ti=%u\n",
                (int)getpid(), (unsigned long long)dev, (unsigned long long)buf, (unsigned long long)mem,
                size, (unsigned long long)mr.size, ti);
    return 1;
}

static int wsi_bc_cpu_copy(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout layout,
        uint32_t n, const VkBufferImageCopy* r) {
    if (!getenv("WSI_BC_CPU_DECODE") || n != 1 || !r) return 0;
    if (!vkdtc_cpu_supported(dst)) return 0;
    const VkBufferImageCopy* reg = &r[0];
    uint32_t w = reg->imageExtent.width, h = reg->imageExtent.height;
    uint32_t layers = reg->imageSubresource.layerCount;
    if (!w || !h || !layers || reg->imageExtent.depth != 1) return 0;
    if (reg->imageOffset.x || reg->imageOffset.y || reg->imageOffset.z) return 0;
    uint32_t src_row = reg->bufferRowLength ? reg->bufferRowLength : w;
    uint32_t src_img = reg->bufferImageHeight ? reg->bufferImageHeight : h;
    const void* srcp = (const void*)wsi_get_mapped_ptr(src, reg->bufferOffset);
    if (!srcp) return 0;
    if (getenv("WSI_BC_CPU_RAWCOPY_TEST")) {
        wbc.CmdCopyBufferToImage(cb, src, dst, layout, 1, reg);
        return 1;
    }
    if (getenv("WSI_BC_CPU_MINCOPY_TEST")) {
        VkBufferImageCopy cr; memset(&cr, 0, sizeof cr);
        cr.imageSubresource = reg->imageSubresource;
        cr.imageExtent = (VkExtent3D){1, 1, 1};
        wbc.CmdCopyBufferToImage(cb, src, dst, layout, 1, &cr);
        return 1;
    }
    if (getenv("WSI_SHADER_DEBUG") || getenv("WSI_BC_DEBUG"))
        fprintf(stderr, "wsi_cpu_bc pid=%d cb=%llx dev=%llx dst=%llx %ux%u layers=%u\n",
                (int)getpid(), (unsigned long long)cb, (unsigned long long)wsi_cb_device(cb),
                (unsigned long long)dst, w, h, layers);
    size_t size = (size_t)w * h * layers * 4u;
    VkBuffer sbuf; VkDeviceMemory smem; void* sptr = NULL;
    if (!wsi_cpu_alloc_stage(cb, size, &sbuf, &smem, &sptr)) return 0;
    if (!vkdtc_cpu_decode_region(dst, reg, srcp, src_row, src_img, sptr, w, w * h * 4u)) {
        PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
        VkDevice dev = wsi_cb_device(cb);
        PFN_vkDestroyBuffer db = gd ? (PFN_vkDestroyBuffer)gd(dev, "vkDestroyBuffer") : NULL;
        PFN_vkFreeMemory fm = gd ? (PFN_vkFreeMemory)gd(dev, "vkFreeMemory") : NULL;
        pthread_mutex_lock(&g_stage_mu);
        for (int i = 0; i < g_cpu_stage_n; i++) if (g_cpu_stages[i].buf == sbuf) {
            g_cpu_stages[i] = g_cpu_stages[--g_cpu_stage_n]; break;
        }
        pthread_mutex_unlock(&g_stage_mu);
        if (db) db(dev, sbuf, NULL);
        if (fm) fm(dev, smem, NULL);
        return 0;
    }
    if (getenv("WSI_BC_CPU_ALLOC_ONLY")) return 1;
    if (getenv("WSI_BC_CPU_STAGE_MINCOPY")) {
        VkBufferImageCopy cr; memset(&cr, 0, sizeof cr);
        cr.imageSubresource = reg->imageSubresource;
        cr.imageExtent = (VkExtent3D){1, 1, 1};
        wbc.CmdCopyBufferToImage(cb, sbuf, dst, layout, 1, &cr);
        return 1;
    }
    if (getenv("WSI_BC_CPU_CLEAR_TEST")) {
        PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
        VkDevice cdev = wsi_cb_device(cb);
        PFN_vkCmdClearColorImage cci = gd ? (PFN_vkCmdClearColorImage)gd(cdev, "vkCmdClearColorImage") : NULL;
        if (getenv("WSI_BC_DEBUG"))
            fprintf(stderr, "wsi_clear_img pid=%d dev=%llx cb=%llx img=%llx mip=%u cci=%p\n",
                    (int)getpid(), (unsigned long long)cdev, (unsigned long long)cb,
                    (unsigned long long)dst, reg->imageSubresource.mipLevel, (void*)cci);
        if (cci) {
            VkClearColorValue cv;
            if (getenv("WSI_BC_CLEAR_MAGENTA")) {
                cv.float32[0] = 1.0f; cv.float32[1] = 0.0f; cv.float32[2] = 1.0f; cv.float32[3] = 1.0f;
            } else {
                memset(&cv, 0, sizeof cv);
            }
            VkImageSubresourceRange rr = { VK_IMAGE_ASPECT_COLOR_BIT,
                reg->imageSubresource.mipLevel, 1,
                reg->imageSubresource.baseArrayLayer, reg->imageSubresource.layerCount };
            cci(cb, dst, layout, &cv, 1, &rr);
        }
        return 1;
    }
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    PFN_vkCmdPipelineBarrier pb = gd ? (PFN_vkCmdPipelineBarrier)gd(wsi_cb_device(cb), "vkCmdPipelineBarrier") : NULL;
    if (pb && !getenv("WSI_BC_CPU_NO_BARRIER")) {
        VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        mb.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        pb(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
           0, 1, &mb, 0, NULL, 0, NULL);
    }
    VkBufferImageCopy cr = r[0];
    cr.bufferOffset = 0;
    cr.bufferRowLength = 0;
    cr.bufferImageHeight = 0;
    wbc.CmdCopyBufferToImage(cb, sbuf, dst, layout, 1, &cr);
    return 1;
}

static pthread_mutex_t g_bc_sync_mu = PTHREAD_MUTEX_INITIALIZER;
static VkCommandPool g_bc_sync_pool;
static VkCommandBuffer g_bc_sync_cmd;
static VkFence g_bc_sync_fence;

static int wsi_bc_sync_copy(VkBuffer src, VkImage dst, VkImageLayout layout,
        uint32_t n, const VkBufferImageCopy* r) {
    PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
    if (!gd || !g_c || !g_c->queue) return -1;
    PFN_vkCreateCommandPool ccp = (PFN_vkCreateCommandPool)gd(g_c->dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers acb = (PFN_vkAllocateCommandBuffers)gd(g_c->dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer bcb = (PFN_vkBeginCommandBuffer)gd(g_c->dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer ecb = (PFN_vkEndCommandBuffer)gd(g_c->dev, "vkEndCommandBuffer");
    PFN_vkResetCommandBuffer rcb = (PFN_vkResetCommandBuffer)gd(g_c->dev, "vkResetCommandBuffer");
    PFN_vkCreateFence cf = (PFN_vkCreateFence)gd(g_c->dev, "vkCreateFence");
    PFN_vkResetFences rf = (PFN_vkResetFences)gd(g_c->dev, "vkResetFences");
    PFN_vkQueueSubmit qs = (PFN_vkQueueSubmit)gd(g_c->dev, "vkQueueSubmit");
    PFN_vkWaitForFences wf = (PFN_vkWaitForFences)gd(g_c->dev, "vkWaitForFences");
    PFN_vkQueueWaitIdle qwi = (PFN_vkQueueWaitIdle)gd(g_c->dev, "vkQueueWaitIdle");
    PFN_vkCmdPipelineBarrier cpb = (PFN_vkCmdPipelineBarrier)gd(g_c->dev, "vkCmdPipelineBarrier");
    if (!ccp || !acb || !bcb || !ecb || !rcb || !cf || !rf || !qs || !wf || !qwi || !cpb) return -1;
    pthread_mutex_lock(&g_bc_sync_mu);
    if (!g_bc_sync_cmd) {
        VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pci.queueFamilyIndex = g_c->qfi;
        if (ccp(g_c->dev, &pci, NULL, &g_bc_sync_pool) != VK_SUCCESS) { pthread_mutex_unlock(&g_bc_sync_mu); return -1; }
        VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cai.commandPool = g_bc_sync_pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        if (acb(g_c->dev, &cai, &g_bc_sync_cmd) != VK_SUCCESS) { pthread_mutex_unlock(&g_bc_sync_mu); return -1; }
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (cf(g_c->dev, &fci, NULL, &g_bc_sync_fence) != VK_SUCCESS) { pthread_mutex_unlock(&g_bc_sync_mu); return -1; }
    }
    vkdtc_cmd_reset(g_bc_sync_cmd);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (bcb(g_bc_sync_cmd, &bi) != VK_SUCCESS) { pthread_mutex_unlock(&g_bc_sync_mu); return -1; }
    {
        VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = layout;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = dst;
        ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ib.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
        ib.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
        ib.srcAccessMask = 0;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        cpb(g_bc_sync_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, NULL, 0, NULL, 1, &ib);
    }
    int handled = vkdtc_copy_buffer_to_image(g_bc_sync_cmd, src, dst, layout, n, r);
    if (!handled) {
        ecb(g_bc_sync_cmd);
        rcb(g_bc_sync_cmd, 0);
        pthread_mutex_unlock(&g_bc_sync_mu);
        return 0;
    }
    VkResult er = ecb(g_bc_sync_cmd);
    if (er == VK_SUCCESS) {
        rf(g_c->dev, 1, &g_bc_sync_fence);
        VkTimelineSemaphoreSubmitInfoKHR tl = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO_KHR };
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.pNext = &tl;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &g_bc_sync_cmd;
        pthread_mutex_lock(&g_queue_mutex);
        VkResult sr = qs(g_c->queue, 1, &si, VK_NULL_HANDLE);
        VkResult wr = sr;
        if (sr == VK_SUCCESS) wr = qwi(g_c->queue);
        pthread_mutex_unlock(&g_queue_mutex);
        if (getenv("WSI_SHADER_DEBUG"))
            fprintf(stderr, "wsi_sync_bc submit=%d wait=%d\n", sr, wr);
    }
    rcb(g_bc_sync_cmd, 0);
    pthread_mutex_unlock(&g_bc_sync_mu);
    return 1;
}

static void VKAPI_CALL wsi_bc_CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage dst,
        VkImageLayout layout, uint32_t n, const VkBufferImageCopy* r) {
    if (wsi_bc_cpu_copy(cb, src, dst, layout, n, r)) return;
    if (getenv("WSI_BC_SYNC_DECODE") && vkdtc_has_image(dst)) {
        if (getenv("WSI_SHADER_DEBUG"))
            fprintf(stderr, "wsi_sync_info src=%llx dst=%llx layout=%d n=%u off0=%llu rl=%u ih=%u ext=%ux%u\n",
                    (unsigned long long)src, (unsigned long long)dst, (int)layout, n,
                    n ? (unsigned long long)r[0].bufferOffset : 0ull,
                    n ? r[0].bufferRowLength : 0u, n ? r[0].bufferImageHeight : 0u,
                    n ? r[0].imageExtent.width : 0u, n ? r[0].imageExtent.height : 0u);
        if (wsi_bc_sync_copy(src, dst, layout, n, r) > 0) return;
    }
    int bc = vkdtc_copy_buffer_to_image(cb, src, dst, layout, n, r);
    if (getenv("WSI_SHADER_DEBUG")) {
        fprintf(stderr, "wsi_bcbuf2img pid=%d cb=%llx handled=%d n=%u layout=%d src=%llx dst=%llx\n",
                (int)getpid(), (unsigned long long)cb, bc, n, (int)layout,
                (unsigned long long)src, (unsigned long long)dst);
        if (bc) {
            for (uint32_t i = 0; i < n && i < 8; i++)
                fprintf(stderr, "  r%u off=%llu rl=%u ih=%u mip=%u layer=%u/%u io=%u,%u,%u ie=%u,%u,%u\n",
                        i, (unsigned long long)r[i].bufferOffset, r[i].bufferRowLength,
                        r[i].bufferImageHeight, r[i].imageSubresource.mipLevel,
                        r[i].imageSubresource.baseArrayLayer, r[i].imageSubresource.layerCount,
                        r[i].imageOffset.x, r[i].imageOffset.y, r[i].imageOffset.z,
                        r[i].imageExtent.width, r[i].imageExtent.height, r[i].imageExtent.depth);
        }
    }
    if (bc) return;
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
    wsi_cpu_cleanup_cb(cb, 0);
    if (!getenv("WSI_BC_NO_RESET")) vkdtc_cmd_reset(cb);
    return wbc.BeginCommandBuffer(cb, bi);
}

static VkResult VKAPI_CALL wsi_bc_ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags fl) {
    wsi_cpu_cleanup_cb(cb, 0);
    if (!getenv("WSI_BC_NO_RESET")) vkdtc_cmd_reset(cb);
    return wbc.ResetCommandBuffer(cb, fl);
}

static void VKAPI_CALL wsi_bc_FreeCommandBuffers(VkDevice d, VkCommandPool pool, uint32_t n,
        const VkCommandBuffer* cbs) {
    for (uint32_t i = 0; i < n; i++) { wsi_cpu_cleanup_cb(cbs[i], 0); vkdtc_cmd_free(cbs[i]); }
    wbc.FreeCommandBuffers(d, pool, n, cbs);
}

static void VKAPI_CALL wsi_bc_DestroyDevice(VkDevice d, const VkAllocationCallbacks* a) {
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_device_destroy pid=%d dev=%llx\n", (int)getpid(), (unsigned long long)d);
    wsi_cpu_cleanup_cb(VK_NULL_HANDLE, 1);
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
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_device_created pid=%d dev=%llx\n", (int)getpid(), (unsigned long long)dev);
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

    if (wsi_d3d11_compat()) {
        for (const VkBaseInStructure* p = (const VkBaseInStructure*)c2.pNext; p; p = p->pNext) {
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT)
                ((VkPhysicalDeviceTransformFeedbackFeaturesEXT*)(uintptr_t)p)->geometryStreams = VK_FALSE;
        }
    }

    if (c2.pEnabledFeatures) {
        f1 = *c2.pEnabledFeatures;
        if (getenv("WSI_NO_CLAMP")) c2.pEnabledFeatures = &f1;
        else if (wsi_clamp_features(&f1, &hw)) c2.pEnabledFeatures = &f1;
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
    if (!fn) return VK_ERROR_FEATURE_NOT_PRESENT;
    /* Mali returns VK_ERROR_DEVICE_LOST instead of VK_TIMEOUT for an
     * unsignaled timeline semaphore when timeout > 0.  Poll with timeout 0. */
    VkResult r = fn(d, pWaitInfo, 0);
    if (r != VK_TIMEOUT || timeout == 0) return r;
    uint64_t start = wsi_now_ns();
    for (;;) {
        if (timeout != UINT64_MAX && wsi_now_ns() - start >= timeout) return VK_TIMEOUT;
        struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
        r = fn(d, pWaitInfo, 0);
        if (r != VK_TIMEOUT) return r;
    }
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
    wsi_forge_d3d11_core_features(&f->features);
    wsi_forge_d3d11_pnext_features(f->pNext);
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




static int wsi_has_u32(const uint32_t* a, int n, uint32_t v) {
    for (int i = 0; i < n; i++) if (a[i] == v) return 1;
    return 0;
}
static uint32_t* wsi_strip_clip_spv(const uint32_t* in, size_t nwords, size_t* out_words) {
    if (nwords < 5) return NULL;
    uint32_t clipvars[16]; int ncv = 0;
    size_t off = 5;
    while (off < nwords) {
        uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
        if (!wc || off + wc > nwords) break;
        if (op == 71 && wc >= 4 && in[off+2] == 11 && (in[off+3] == 3 || in[off+3] == 4)) {
            uint32_t t = in[off+1];
            if (!wsi_has_u32(clipvars, ncv, t) && ncv < 16) clipvars[ncv++] = t;
        }
        off += wc;
    }
    if (!ncv) {
        if (getenv("WSI_BC_DEBUG")) fprintf(stderr, "wsi_clipstrip caponly words=%zu\n", nwords);
        int found = 0;
        off = 5;
        while (off < nwords) {
            uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
            if (!wc || off + wc > nwords) break;
            if (op == 17 && wc >= 2 && (in[off+1] == 32 || in[off+1] == 33)) { found = 1; break; }
            off += wc;
        }
        if (!found) return NULL;
        uint32_t* out = (uint32_t*)malloc(nwords * sizeof(uint32_t));
        if (!out) return NULL;
        size_t o = 0; off = 5;
        for (size_t k = 0; k < 5 && k < nwords; k++) out[o++] = in[k];
        while (off < nwords) {
            uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
            if (!wc || off + wc > nwords) break;
            if (!(op == 17 && wc >= 2 && (in[off+1] == 32 || in[off+1] == 33))) {
                for (uint32_t q = 0; q < wc; q++) out[o++] = in[off+q];
            }
            off += wc;
        }
        *out_words = o;
        return out;
    }
    if (getenv("WSI_BC_DEBUG")) fprintf(stderr, "wsi_clipstrip vars=%d words=%zu\n", ncv, nwords);
    uint32_t dead[64]; int nd = 0;
    for (int i = 0; i < ncv; i++) dead[nd++] = clipvars[i];
    int changed = 1;
    while (changed) {
        changed = 0; off = 5;
        while (off < nwords) {
            uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
            if (!wc || off + wc > nwords) break;
            if ((op == 65 || op == 66) && wc >= 4) {
                uint32_t base = in[off+3], res = in[off+2];
                if (wsi_has_u32(dead, nd, base) && !wsi_has_u32(dead, nd, res) && nd < 64) {
                    dead[nd++] = res; changed = 1;
                }
            }
            off += wc;
        }
    }
    uint32_t* out = (uint32_t*)malloc(nwords * sizeof(uint32_t));
    if (!out) return NULL;
    size_t o = 0; off = 5;
    for (size_t k = 0; k < 5 && k < nwords; k++) out[o++] = in[k];
    while (off < nwords) {
        uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
        if (!wc || off + wc > nwords) break;
        const uint32_t* ins = in + off;
        int skip = 0;
        if (op == 17 && wc >= 2 && (ins[1] == 32 || ins[1] == 33)) skip = 1;
        else if (op == 71 && wc >= 2 && wsi_has_u32(clipvars, ncv, ins[1])) skip = 1;
        else if (op == 5 && wc >= 2 && wsi_has_u32(clipvars, ncv, ins[1])) skip = 1;
        else if (op == 59 && wc >= 3 && wsi_has_u32(clipvars, ncv, ins[2])) skip = 1;
        else if (op == 65 || op == 66) { if (wc >= 3 && wsi_has_u32(dead, nd, ins[2])) skip = 1; }
        else if (op == 62 && wc >= 2 && wsi_has_u32(dead, nd, ins[1])) skip = 1;
        if (skip) { off += wc; continue; }
        if (op == 15) {
            /* OpEntryPoint: op, exec model, id, null-terminated name, interface ids */
            if (wc >= 4) {
                size_t p = 3;
                while (p < wc) { uint32_t x = ins[p]; p++; if ((x & 0xff) == 0 || (x & 0xff00) == 0 || (x & 0xff0000) == 0 || (x >> 24) == 0) break; }
                for (size_t q = 0; q < p; q++) out[o++] = ins[q];
                for (size_t q = p; q < wc; q++) if (!wsi_has_u32(clipvars, ncv, ins[q])) out[o++] = ins[q];
                int removed = 0;
                for (size_t q = p; q < wc; q++) if (wsi_has_u32(clipvars, ncv, ins[q])) removed++;
                size_t st = o - (p + (wc - p - removed));
                out[st] = ((uint32_t)(o - st) << 16) | op;
                off += wc; continue;
            }
        }
        int bad = 0;
        for (uint32_t q = 1; q < wc; q++) {
            if (op == 71 || op == 5 || op == 14 || op == 15) break;
            if (wsi_has_u32(dead, nd, ins[q])) { bad = 1; break; }
        }
        if (bad) { off += wc; continue; }
        for (uint32_t q = 0; q < wc; q++) out[o++] = ins[q];
        off += wc;
    }
    *out_words = o;
    return out;
}

/* DXVK emits OpConstantComposite with OpSpecConstantTrue/... constituents for
 * its resource-bound masks (e.g. %44 = OpConstantComposite %v4bool %t0_bound...).
 * That is invalid SPIR-V; Mali's compiler folds the vector to false, so
 * OpSelect picks zero and every sampled texture is black.  Replace only the
 * operands inside OpConstantComposite with legal constant defaults while
 * leaving the actual specialization constants intact for other uses. */
static uint32_t* wsi_spv_fix_const_composite(const uint32_t* in, size_t nwords, size_t* out_words) {
    if (nwords < 5) return NULL;
    size_t nspec = 0, off = 5;
    while (off < nwords) {
        uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
        if (!wc || off + wc > nwords) return NULL;
        if (op == 48 || op == 49 || op == 50) nspec++;
        off += wc;
    }
    if (!nspec) return NULL;
    size_t cap = nwords + nspec * 4 + 16;
    uint32_t* out = (uint32_t*)malloc(cap * sizeof(uint32_t));
    uint32_t* map = (uint32_t*)calloc(in[3] ? in[3] : 1, sizeof(uint32_t));
    if (!out || !map) { free(out); free(map); return NULL; }
    for (int i = 0; i < 5; i++) out[i] = in[i];
    size_t o = 5;
    uint32_t next_id = in[3];
    int changed = 0;
    off = 5;
    while (off < nwords) {
        uint32_t wc = in[off] >> 16, op = in[off] & 0xffff;
        if (!wc || off + wc > nwords) { free(out); free(map); return NULL; }
        const uint32_t* w = in + off;
        if (op == 44 && wc > 3) { /* OpConstantComposite */
            size_t base = o;
            for (uint32_t q = 0; q < wc; q++) out[o++] = w[q];
            for (uint32_t q = 3; q < wc; q++) {
                if (w[q] < in[3] && map[w[q]]) {
                    out[base + q] = map[w[q]];
                    changed = 1;
                }
            }
            off += wc;
            continue;
        }
        for (uint32_t q = 0; q < wc; q++) out[o++] = w[q];
        if (op == 48 || op == 49 || op == 50) {
            uint32_t resid = w[2];
            uint32_t newid = next_id++;
            if (resid < in[3]) map[resid] = newid;
            if (op == 48 || op == 49) {
                out[o++] = (3u << 16) | (op == 48 ? 41u : 42u);
                out[o++] = w[1];
                out[o++] = newid;
            } else {
                out[o++] = (wc << 16) | 43u; /* OpConstant, same literals */
                out[o++] = w[1];
                out[o++] = newid;
                for (uint32_t q = 3; q < wc; q++) out[o++] = w[q];
            }
        }
        off += wc;
    }
    free(map);
    if (!changed) { free(out); return NULL; }
    out[3] = next_id;
    *out_words = o;
    return out;
}

/* Run our SPIR-V transforms above the extension wrappers so their shader
 * recorders see the final, valid module code. */
static PFN_vkVoidFunction wsi_after_spv_lookup(VkDevice d, const char* n) {
    PFN_vkVoidFunction f = wsi_ds_lookup(n);
    if (!f) f = wsi_lo_lookup(n);
    if (!f) f = wsi_fm_lookup(n);
    if (!f) f = wsi_cd_lookup(n);
    if (!f) f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    if (!f) f = wsi_s2_lookup(n);
    if (!f) {
        PFN_vkGetDeviceProcAddr gd = wsi_real_gdpa_get();
        if (gd) f = gd(d, n);
        if (!f && g_c && g_c->inst) f = g_real_gipa(g_c->inst, n);
    }
    return f;
}

static VKAPI_ATTR VkResult VKAPI_CALL wsi_CreateShaderModule(VkDevice d,
        const VkShaderModuleCreateInfo* ci, const VkAllocationCallbacks* a, VkShaderModule* out) {
    PFN_vkCreateShaderModule real = (PFN_vkCreateShaderModule)wsi_after_spv_lookup(d, "vkCreateShaderModule");
    if (!real) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci && ci->pCode && getenv("WSI_DUMP_SPV")) {
        static int dump_idx;
        char path[512];
        snprintf(path, sizeof path, "%s_%d_%zu.spv", getenv("WSI_DUMP_SPV"), dump_idx++, ci->codeSize);
        FILE* fp = fopen(path, "wb");
        if (fp) { fwrite(ci->pCode, 1, ci->codeSize, fp); fclose(fp); }
    }
    const uint32_t* code = (ci && ci->pCode) ? ci->pCode : NULL;
    size_t nwords = (ci && ci->pCode) ? ci->codeSize / 4 : 0;
    size_t code_bytes = code ? nwords * 4 : 0;
    uint32_t* stripped = NULL;
    if (code && code_bytes >= 20 && getenv("WSI_STRIP_CLIP")) {
        size_t ow = 0;
        uint32_t* sc = wsi_strip_clip_spv(code, nwords, &ow);
        if (sc) { stripped = sc; code = sc; nwords = ow; code_bytes = ow * 4; }
    }
    uint32_t* fixed = NULL;
    if (code && code_bytes >= 20 && !getenv("WSI_NO_SPEC_CONST_FIX")) {
        size_t fw = 0;
        uint32_t* fx = wsi_spv_fix_const_composite(code, nwords, &fw);
        if (fx) { fixed = fx; code = fx; nwords = fw; code_bytes = fw * 4; }
    }
    uint32_t* comb = NULL;
    size_t comb_words = 0;
    wsi_pair_info pairs[32];
    int npairs = 0;
    if (code && code_bytes >= 20 && wsi_combined_sampler_enabled() && !getenv("WSI_COMB_NO_SHADER")) {
        if (wsi_spv_combine_rewrite(code, nwords, &comb, &comb_words, pairs, &npairs)) {
            code = comb;
            nwords = comb_words;
            code_bytes = comb_words * 4;
        }
    }
    VkResult r;
    if (ci && code) {
        VkShaderModuleCreateInfo c = *ci;
        c.pCode = code;
        c.codeSize = code_bytes;
        r = real(d, &c, a, out);
        if ((comb || fixed) && getenv("WSI_DUMP_FINAL_SPV")) {
            static int cidx;
            char path[512];
            snprintf(path, sizeof path, "%s_%d.spv", getenv("WSI_DUMP_FINAL_SPV"), cidx++);
            FILE* fp = fopen(path, "wb");
            if (fp) { fwrite(code, 1, code_bytes, fp); fclose(fp); }
        }
    } else {
        r = real(d, ci, a, out);
    }
    if (r == VK_SUCCESS && out && *out != VK_NULL_HANDLE && comb && npairs > 0 && wsi_combined_sampler_enabled()) {
        wsi_comb_add_shader_pairs(*out, pairs, npairs);
    }
    if (getenv("WSI_COMB_DEBUG") && r == VK_SUCCESS && out)
        fprintf(stderr, "wsi_shader_created mod=%llx combined=%d pairs=%d\n",
                (unsigned long long)*out, (comb && npairs > 0) ? 1 : 0, npairs);
    if (getenv("WSI_SHADER_DEBUG") || getenv("WSI_BC_DEBUG")) {
        if (stripped)
            fprintf(stderr, "wsi_shader stripped pid=%d dev=%llx %zu->%zu bytes result=%d\n",
                    (int)getpid(), (unsigned long long)d, ci ? ci->codeSize : 0, code_bytes, r);
        else if (comb && npairs > 0)
            fprintf(stderr, "wsi_shader combined pid=%d dev=%llx %zu->%zu bytes pairs=%d result=%d\n",
                    (int)getpid(), (unsigned long long)d, ci ? ci->codeSize : 0, code_bytes, npairs, r);
        else if (getenv("WSI_SHADER_DEBUG"))
            fprintf(stderr, "wsi_shader unstripped %zu bytes result=%d\n", ci ? ci->codeSize : 0, r);
    }
    if (stripped) free(stripped);
    if (fixed) free(fixed);
    if (comb) free(comb);
    return r;
}

static VkResult VKAPI_CALL wsi_CreateGraphicsPipelines(VkDevice d, VkPipelineCache pc, uint32_t n,
        const VkGraphicsPipelineCreateInfo* ci, const VkAllocationCallbacks* a, VkPipeline* out) {
    if (getenv("WSI_LOG_VINPUT") && ci) {
        static int cnt;
        for (uint32_t k = 0; k < n && cnt < 30; k++) {
            const VkPipelineVertexInputStateCreateInfo* vi = ci[k].pVertexInputState;
            if (!vi || (!vi->vertexBindingDescriptionCount && !vi->vertexAttributeDescriptionCount)) continue;
            fprintf(stderr, "VPIPE %d bindings=%u attrs=%u\n", cnt,
                    vi->vertexBindingDescriptionCount, vi->vertexAttributeDescriptionCount);
            for (uint32_t i = 0; i < vi->vertexBindingDescriptionCount; i++)
                fprintf(stderr, " VIN b%u stride=%u rate=%u\n", i,
                        vi->pVertexBindingDescriptions[i].stride, vi->pVertexBindingDescriptions[i].inputRate);
            for (uint32_t i = 0; i < vi->vertexAttributeDescriptionCount; i++)
                fprintf(stderr, " VIA a%u loc=%u bind=%u fmt=0x%x off=%u\n", i,
                        vi->pVertexAttributeDescriptions[i].location,
                        vi->pVertexAttributeDescriptions[i].binding,
                        (unsigned)vi->pVertexAttributeDescriptions[i].format,
                        vi->pVertexAttributeDescriptions[i].offset);
            cnt++;
        }
    }
    if (getenv("WSI_BC_DEBUG") && ci) {
        static int dbg_pipe_cnt;
        if (dbg_pipe_cnt < 6) {
            dbg_pipe_cnt++;
            fprintf(stderr, "wsi_gpipes_info #%d n=%u", dbg_pipe_cnt, n);
            for (uint32_t k = 0; k < n && k < 1; k++) {
                for (uint32_t s = 0; s < ci[k].stageCount && s < 5; s++) {
                    const VkPipelineShaderStageCreateInfo* st = &ci[k].pStages[s];
                    const VkSpecializationInfo* si = st->pSpecializationInfo;
                    fprintf(stderr, " stg%u si=%d specN=%u", (unsigned)st->stage,
                            si != NULL, si ? si->mapEntryCount : 0);
                    if (si) {
                        for (uint32_t m = 0; m < si->mapEntryCount && m < 5; m++) {
                            uint32_t val = 0;
                            if (si->pData && si->pMapEntries[m].offset + 4 <= si->dataSize)
                                val = *(const uint32_t*)((const char*)si->pData + si->pMapEntries[m].offset);
                            fprintf(stderr, " [id%u=%u@%u/%zu]", si->pMapEntries[m].constantID, val,
                                    si->pMapEntries[m].offset, si->pMapEntries[m].size);
                        }
                    }
                }
            }
            fprintf(stderr, "\n");
        }
    }
    if (getenv("WSI_COMB_DEBUG"))
        fprintf(stderr, "wsi_gpipes_before dev=%llx n=%u ci=%p", (unsigned long long)d, n, (const void*)ci);
    if (getenv("WSI_COMB_DEBUG") && ci) {
        for (uint32_t k = 0; k < n && k < 2; k++)
            for (uint32_t s = 0; s < ci[k].stageCount && s < 5; s++) {
                const VkSpecializationInfo* si = ci[k].pStages[s].pSpecializationInfo;
                fprintf(stderr, " k%u.s%u=%llx", k, s, (unsigned long long)ci[k].pStages[s].module);
                if (si) {
                    fprintf(stderr, "/specN=%u", si->mapEntryCount);
                    for (uint32_t m = 0; m < si->mapEntryCount && m < 5; m++) {
                        uint32_t val = 0;
                        if (si->pData && si->pMapEntries[m].offset + 4 <= si->dataSize)
                            val = *(const uint32_t*)((const char*)si->pData + si->pMapEntries[m].offset);
                        fprintf(stderr, "(%u=%u)", si->pMapEntries[m].constantID, val);
                    }
                }
            }
        if (n) fprintf(stderr, " lay=%llx rp=%llx", (unsigned long long)ci[0].layout,
                       (unsigned long long)ci[0].renderPass);
    }
    if (getenv("WSI_COMB_DEBUG") && ci) {
        const VkGraphicsPipelineCreateInfo* c0 = &ci[0];
        fprintf(stderr, "wsi_pipe_state stages=%u topo=%d viB=%u viA=%u blendN=%u",
                c0->stageCount,
                c0->pInputAssemblyState ? (int)c0->pInputAssemblyState->topology : -1,
                c0->pVertexInputState ? c0->pVertexInputState->vertexBindingDescriptionCount : 0,
                c0->pVertexInputState ? c0->pVertexInputState->vertexAttributeDescriptionCount : 0,
                c0->pColorBlendState ? c0->pColorBlendState->attachmentCount : 0);
        if (c0->pRasterizationState)
            fprintf(stderr, " ras poly=%d cull=%d ff=%d disc=%d",
                    (int)c0->pRasterizationState->polygonMode, (int)c0->pRasterizationState->cullMode,
                    (int)c0->pRasterizationState->frontFace, (int)c0->pRasterizationState->rasterizerDiscardEnable);
        if (c0->pDepthStencilState)
            fprintf(stderr, " ds test=%d write=%d cmp=%d",
                    c0->pDepthStencilState->depthTestEnable, c0->pDepthStencilState->depthWriteEnable,
                    (int)c0->pDepthStencilState->depthCompareOp);
        if (c0->pMultisampleState)
            fprintf(stderr, " ms samples=%d",
                    (int)c0->pMultisampleState->rasterizationSamples);
        if (c0->pColorBlendState && c0->pColorBlendState->pAttachments)
            fprintf(stderr, " att0 blend=%d cmask=0x%x",
                    c0->pColorBlendState->pAttachments[0].blendEnable,
                    c0->pColorBlendState->pAttachments[0].colorWriteMask);
        if (c0->pDynamicState)
            fprintf(stderr, " dynN=%u", c0->pDynamicState->dynamicStateCount);
        if (c0->pVertexInputState)
            for (uint32_t a = 0; a < c0->pVertexInputState->vertexAttributeDescriptionCount && a < 4; a++)
                fprintf(stderr, " attr%u(loc%u fmt%d off%u)", a,
                        c0->pVertexInputState->pVertexAttributeDescriptions[a].location,
                        (int)c0->pVertexInputState->pVertexAttributeDescriptions[a].format,
                        c0->pVertexInputState->pVertexAttributeDescriptions[a].offset);
        fprintf(stderr, " lay=%llx rp=%llx sub=%u\n", (unsigned long long)c0->layout,
                (unsigned long long)c0->renderPass, c0->subpass);
    }
    if (getenv("WSI_COMB_DEBUG")) fprintf(stderr, "\n");
    PFN_vkCreateGraphicsPipelines real = (PFN_vkCreateGraphicsPipelines)wsi_after_spv_lookup(d, "vkCreateGraphicsPipelines");
    VkResult pr = real ? real(d, pc, n, ci, a, out) : VK_ERROR_INITIALIZATION_FAILED;
    if (getenv("WSI_COMB_DEBUG"))
        fprintf(stderr, "wsi_gpipes_after ci=%p pr=%d enable=%d out0=%llx\n", (const void*)ci, pr,
                wsi_combined_sampler_enabled(),
                (unsigned long long)(pr == VK_SUCCESS && out ? out[0] : 0));
    if (pr == VK_SUCCESS && ci && wsi_combined_sampler_enabled()) {
        for (uint32_t k = 0; k < n; k++) {
            wsi_pair_info lp[64];
            int ln = 0;
            for (uint32_t s = 0; s < ci[k].stageCount; s++) {
                wsi_pair_info sp[48];
                int sn = wsi_comb_get_shader_pairs(ci[k].pStages[s].module, sp, 48);
                for (int i = 0; i < sn && ln < 64; i++) {
                    int dup = 0;
                    for (int j = 0; j < ln; j++)
                        if (lp[j].binding == sp[i].binding &&
                            lp[j].sampler_binding == sp[i].sampler_binding) { dup = 1; break; }
                    if (!dup) lp[ln++] = sp[i];
                }
            }
            if (ln > 0) wsi_comb_record_layout_pairs(ci[k].layout, lp, ln);
        }
    }
    if (getenv("WSI_COMB_DEBUG"))
        fprintf(stderr, "wsi_gpipes_end\n");
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_gpipes n=%u result=%d\n", n, pr);
    return pr;
}

static VkResult VKAPI_CALL wsi_WaitForFences(VkDevice d, uint32_t n, const VkFence* pFences,
        VkBool32 waitAll, uint64_t timeout) {
    PFN_vkWaitForFences real = (PFN_vkWaitForFences)wsi_real_gdpa_get()(d, "vkWaitForFences");
    VkResult r = real ? real(d, n, pFences, waitAll, timeout) : VK_ERROR_UNKNOWN;
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_waitfence n=%u fence0=%p timeout=%llu result=%d\n",
                n, n ? (void*)pFences[0] : NULL, (unsigned long long)timeout, r);
    return r;
}

static VkResult VKAPI_CALL wsi_QueueSubmit(VkQueue q, uint32_t submitCount,
        const VkSubmitInfo* pSubmits, VkFence fence) {
    pthread_mutex_lock(&g_queue_mutex);
    VkResult r = w.QueueSubmit(q, submitCount, pSubmits, fence);
    pthread_mutex_unlock(&g_queue_mutex);
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_submit n=%u cmd=%u wait=%u sig=%u fence=%p result=%d\n",
                submitCount, submitCount ? pSubmits[0].commandBufferCount : 0,
                submitCount ? pSubmits[0].waitSemaphoreCount : 0,
                submitCount ? pSubmits[0].signalSemaphoreCount : 0,
                (void*)fence, r);
    return r;
}
static void VKAPI_CALL wsi_DbgCmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags srcStage,
        VkPipelineStageFlags dstStage, VkDependencyFlags dep, uint32_t mb, const VkMemoryBarrier* pmb,
        uint32_t bb, const VkBufferMemoryBarrier* pbb, uint32_t ib, const VkImageMemoryBarrier* pib) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags,
        VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*,
        uint32_t, const VkImageMemoryBarrier*);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdPipelineBarrier");
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_pbarrier stage=%x->%x mb=%u bb=%u ib=%u\n",
                srcStage, dstStage, mb, bb, ib);
    if (getenv("WSI_BC_DEBUG") && pib) {
        for (uint32_t j = 0; j < ib && j < 8; j++)
            fprintf(stderr, "wsi_pbar_img img=%llx old=%d new=%d mip=%u n=%u layer=%u nl=%u\n",
                    (unsigned long long)pib[j].image, (int)pib[j].oldLayout,
                    (int)pib[j].newLayout, pib[j].subresourceRange.baseMipLevel,
                    pib[j].subresourceRange.levelCount, pib[j].subresourceRange.baseArrayLayer,
                    pib[j].subresourceRange.layerCount);
    }
    VkImageMemoryBarrier tmp[32];
    const VkImageMemoryBarrier* useib = pib;
    if (getenv("WSI_BC_SYNC_DECODE") && pib && ib && ib <= 32 && vkdtc_available()) {
        for (uint32_t i = 0; i < ib; i++) {
            tmp[i] = pib[i];
            if (pib[i].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
                pib[i].newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
                vkdtc_has_image(pib[i].image))
                tmp[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        }
        useib = tmp;
    }
    if (f) f(cb, srcStage, dstStage, dep, mb, pmb, bb, pbb, ib, useib);
}
static void VKAPI_CALL wsi_DbgCmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst,
        uint32_t n, const VkBufferCopy* r) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdCopyBuffer");
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_cmdcopybuf n=%u src=%llx dst=%llx r0=%llu->%llu size=%llu\n", n,
                (unsigned long long)src, (unsigned long long)dst,
                n ? (unsigned long long)r[0].srcOffset : 0ull,
                n ? (unsigned long long)r[0].dstOffset : 0ull,
                n ? (unsigned long long)r[0].size : 0ull);
    if (f) f(cb, src, dst, n, r);
}
static void VKAPI_CALL wsi_DbgCmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl,
        VkImage dst, VkImageLayout dl, uint32_t n, const VkImageCopy* r) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t, const VkImageCopy*);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdCopyImage");
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_cmdcopyimg n=%u src=%llx dst=%llx lay=%d->%d\n", n,
                (unsigned long long)src, (unsigned long long)dst, (int)sl, (int)dl);
    if (f) f(cb, src, sl, dst, dl, n, r);
}
static void VKAPI_CALL wsi_DbgCmdClearColorImage(VkCommandBuffer cb, VkImage img, VkImageLayout lay,
        const VkClearColorValue* c, uint32_t n, const VkImageSubresourceRange* r) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkImage, VkImageLayout, const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdClearColorImage");
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_cmdclearimg img=%llx lay=%d n=%u\n",
                (unsigned long long)img, (int)lay, n);
    if (f) f(cb, img, lay, c, n, r);
}
static void VKAPI_CALL wsi_DbgCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkPipelineBindPoint, VkPipeline);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdBindPipeline");
    __atomic_fetch_add(&g_dbg_bind_cnt, 1, __ATOMIC_RELAXED);
    g_dbg_last_pipe = (unsigned long long)p;
    if (getenv("WSI_SHADER_DEBUG") ||
        (getenv("WSI_COMB_DEBUG") && g_dbg_bind_cnt <= 12))
        fprintf(stderr, "wsi_bindpipe #%d bp=%d pipe=%llx\n", g_dbg_bind_cnt, (int)bp, (unsigned long long)p);
    if (f) f(cb, bp, p);
}
static void VKAPI_CALL wsi_DbgCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, uint32_t, uint32_t, uint32_t);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdDispatch");
    if (getenv("WSI_SHADER_DEBUG"))
        fprintf(stderr, "wsi_dispatch %u %u %u\n", x, y, z);
    if (f) f(cb, x, y, z);
}
static void VKAPI_CALL wsi_DbgCmdDraw(VkCommandBuffer cb, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t);
    __atomic_fetch_add(&g_dbg_draw_cnt, 1, __ATOMIC_RELAXED);
    if (getenv("WSI_COMB_DEBUG") && g_dbg_draw_cnt <= 12)
        fprintf(stderr, "wsi_draw #%d v=%u pipe=%llx\n", g_dbg_draw_cnt, v, g_dbg_last_pipe);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdDraw");
    if (f) f(cb, v, i, fv, fi);
}
static void VKAPI_CALL wsi_DbgCmdDrawIndexed(VkCommandBuffer cb, uint32_t ic, uint32_t inst, uint32_t fi, int32_t vo, uint32_t finst) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);
    __atomic_fetch_add(&g_dbg_drawi_cnt, 1, __ATOMIC_RELAXED);
    if (getenv("WSI_SKIP_IC") && ic == (uint32_t)atoi(getenv("WSI_SKIP_IC"))) return;
    if (getenv("WSI_BC_DEBUG") && g_dbg_drawi_dbg_cnt < 40) {
        g_dbg_drawi_dbg_cnt++;
        fprintf(stderr, "wsi_drawidx #%d ic=%u inst=%u fi=%u vo=%d pipe=%llx vp=%.0f,%.0f,%.0fx%.0f sc=%d,%d,%d,%d\n",
                g_dbg_drawi_dbg_cnt, ic, inst, fi, (int)vo, g_dbg_last_pipe,
                g_dbg_vp[0], g_dbg_vp[1], g_dbg_vp[2], g_dbg_vp[3],
                g_dbg_sc[0], g_dbg_sc[1], g_dbg_sc[2], g_dbg_sc[3]);
    }
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdDrawIndexed");
    if (f) f(cb, ic, inst, fi, vo, finst);
}
static void VKAPI_CALL wsi_DbgCmdDrawIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t c, uint32_t s) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkBuffer, VkDeviceSize, uint32_t, uint32_t);
    __atomic_fetch_add(&g_dbg_draw_cnt, 1, __ATOMIC_RELAXED);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdDrawIndirect");
    if (f) f(cb, b, o, c, s);
}
static void VKAPI_CALL wsi_DbgCmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t c, uint32_t s) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkBuffer, VkDeviceSize, uint32_t, uint32_t);
    __atomic_fetch_add(&g_dbg_drawi_cnt, 1, __ATOMIC_RELAXED);
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdDrawIndexedIndirect");
    if (f) f(cb, b, o, c, s);
}
static void VKAPI_CALL wsi_DbgCmdSetViewport(VkCommandBuffer cb, uint32_t first, uint32_t count, const VkViewport* vp) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*);
    if (vp && count) { g_dbg_vp[0]=vp[0].x; g_dbg_vp[1]=vp[0].y; g_dbg_vp[2]=vp[0].width; g_dbg_vp[3]=vp[0].height; }
    if (getenv("WSI_BC_DEBUG") && g_dbg_vp_cnt < 4 && vp && count) {
        g_dbg_vp_cnt++;
        fprintf(stderr, "wsi_viewport first=%u n=%u vp=%.0f,%.0f %.0fx%.0f z=%.2f..%.2f\n",
                first, count, vp[0].x, vp[0].y, vp[0].width, vp[0].height, vp[0].minDepth, vp[0].maxDepth);
    }
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdSetViewport");
    if (f) f(cb, first, count, vp);
}
static void VKAPI_CALL wsi_DbgCmdSetScissor(VkCommandBuffer cb, uint32_t first, uint32_t count, const VkRect2D* sc) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*);
    if (sc && count) { g_dbg_sc[0]=sc[0].offset.x; g_dbg_sc[1]=sc[0].offset.y; g_dbg_sc[2]=sc[0].extent.width; g_dbg_sc[3]=sc[0].extent.height; }
    if (getenv("WSI_BC_DEBUG") && g_dbg_sc_cnt < 4 && sc && count) {
        g_dbg_sc_cnt++;
        fprintf(stderr, "wsi_scissor first=%u n=%u rect=%d,%d %dx%d\n",
                first, count, sc[0].offset.x, sc[0].offset.y, sc[0].extent.width, sc[0].extent.height);
    }
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdSetScissor");
    if (f) f(cb, first, count, sc);
}
static void VKAPI_CALL wsi_DbgCmdBeginRenderPass(VkCommandBuffer cb, const VkRenderPassBeginInfo* bi, VkSubpassContents c) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, const VkRenderPassBeginInfo*, VkSubpassContents);
    if (getenv("WSI_BC_DEBUG") && g_dbg_beginrp_cnt < 8 && bi) {
        g_dbg_beginrp_cnt++;
        fprintf(stderr, "wsi_beginrp #%d area=%d,%d %ux%u clearN=%u", g_dbg_beginrp_cnt,
                bi->renderArea.offset.x, bi->renderArea.offset.y,
                bi->renderArea.extent.width, bi->renderArea.extent.height, bi->clearValueCount);
        for (uint32_t i = 0; i < bi->clearValueCount && i < 3; i++)
            fprintf(stderr, " cv%u=%.2f,%.2f,%.2f,%.2f", i,
                    bi->pClearValues[i].color.float32[0], bi->pClearValues[i].color.float32[1],
                    bi->pClearValues[i].color.float32[2], bi->pClearValues[i].color.float32[3]);
        fprintf(stderr, "\n");
    }
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdBeginRenderPass");
    if (f) f(cb, bi, c);
}
static void VKAPI_CALL wsi_DbgCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp,
        VkPipelineLayout lay, uint32_t first, uint32_t count, const VkDescriptorSet* sets,
        uint32_t dynN, const uint32_t* dynO) {
    typedef void (VKAPI_PTR *Fn)(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
        uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*);
    VkDescriptorSet ovr = VK_NULL_HANDLE;
    if (getenv("WSI_COMB_OVERRIDE_SET") && count == 1 && sets && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        int match = 0;
        for (int k = 0; k < g_ovr_set_n; k++) if (g_ovr_sets[k] == sets[0]) { match = 1; break; }
        if (match) {
            for (int i = 0; i < g_dut_n; i++) {
                int has_sampled = 0;
                for (uint32_t j = 0; j < g_duts[i].n; j++)
                    if (g_duts[i].e[j].type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) has_sampled = 1;
                if (has_sampled && g_duts[i].layout == lay) {
                    VkDevice dev = g_c ? g_c->dev : VK_NULL_HANDLE;
                    ovr = wsi_comb_override_set(dev, g_duts[i].dsl);
                    break;
                }
            }
            if (ovr) sets = &ovr;
        }
    }
    if ((getenv("WSI_BC_DEBUG") || getenv("WSI_COMB_DEBUG")) && g_dbg_ds_cnt < 12) {
        g_dbg_ds_cnt++;
        fprintf(stderr, "wsi_bindds #%d bp=%d first=%u n=%u set0=%llx lay=%llx%s\n", g_dbg_ds_cnt, (int)bp,
                first, count, (unsigned long long)(count && sets ? sets[0] : 0),
                (unsigned long long)lay, ovr ? " OVR" : "");
    }
    Fn f = (Fn)wsi_real_gdpa_get()(g_c->dev, "vkCmdBindDescriptorSets");
    if (f) f(cb, bp, lay, first, count, sets, dynN, dynO);
}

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
    OV("vkQueueSubmit",           wsi_QueueSubmit),
    OV("vkAllocateCommandBuffers",wsi_track_AllocateCommandBuffers),
    OV("vkCreateDescriptorSetLayout", wsi_track_CreateDescriptorSetLayout),
    OV("vkCreateRenderPass",      wsi_track_CreateRenderPass),
    OV("vkCreateDescriptorPool",  wsi_track_CreateDescriptorPool),
    OV("vkUpdateDescriptorSets",   wsi_track_UpdateDescriptorSets),
    OV("vkCreateDescriptorUpdateTemplate", wsi_track_CreateDescriptorUpdateTemplate),
    OV("vkUpdateDescriptorSetWithTemplate", wsi_track_UpdateDescriptorSetWithTemplate),
    OV("vkBindBufferMemory",      wsi_track_BindBufferMemory),
    OV("vkMapMemory",             wsi_track_MapMemory),
    OV("vkUnmapMemory",           wsi_track_UnmapMemory),
    OV("vkCmdPipelineBarrier",    wsi_DbgCmdPipelineBarrier),
    OV("vkCmdCopyBuffer",         wsi_DbgCmdCopyBuffer),
    OV("vkCmdCopyImage",          wsi_DbgCmdCopyImage),
    OV("vkCmdClearColorImage",    wsi_DbgCmdClearColorImage),
    OV("vkCmdBindPipeline",       wsi_DbgCmdBindPipeline),
    OV("vkCmdDispatch",           wsi_DbgCmdDispatch),
    OV("vkCmdDraw",               wsi_DbgCmdDraw),
    OV("vkCmdDrawIndexed",        wsi_DbgCmdDrawIndexed),
    OV("vkCmdDrawIndirect",       wsi_DbgCmdDrawIndirect),
    OV("vkCmdDrawIndexedIndirect", wsi_DbgCmdDrawIndexedIndirect),
    OV("vkCmdSetViewport",        wsi_DbgCmdSetViewport),
    OV("vkCmdSetScissor",         wsi_DbgCmdSetScissor),
    OV("vkCmdBeginRenderPass",    wsi_DbgCmdBeginRenderPass),
    OV("vkCmdBindDescriptorSets", wsi_DbgCmdBindDescriptorSets),
    OV("vkWaitForFences",         wsi_WaitForFences),
    OV("vkCreateGraphicsPipelines", wsi_CreateGraphicsPipelines),
    OV("vkCreateShaderModule", wsi_CreateShaderModule),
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


static VKAPI_ATTR void VKAPI_CALL wsi_fake_GetPhysicalDeviceMemoryProperties(
        VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties* mp) {
    if (!mp) return;
    memset(mp, 0, sizeof(*mp));
    PFN_vkGetPhysicalDeviceMemoryProperties real = NULL;
    if (g_real_gipa && g_c && g_c->inst)
        real = (PFN_vkGetPhysicalDeviceMemoryProperties)
            g_real_gipa(g_c->inst, "vkGetPhysicalDeviceMemoryProperties");
    if (real) real(pd, mp);
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = mp->memoryTypes[i].propertyFlags;
        if ((f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
            mp->memoryTypes[i].propertyFlags = f &
                ~(VkMemoryPropertyFlags)(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }
}

static PFN_vkVoidFunction wsi_spv_lookup(const char* n) {
    if (!strcmp(n, "vkCreateShaderModule"))     return (PFN_vkVoidFunction)wsi_CreateShaderModule;
    if (!strcmp(n, "vkCreateGraphicsPipelines")) return (PFN_vkVoidFunction)wsi_CreateGraphicsPipelines;
    return NULL;
}

static PFN_vkVoidFunction VKAPI_CALL wsi_core_gipa(VkInstance i, const char* n) {
    if (!n) return NULL;
    { PFN_vkVoidFunction s = wsi_spv_lookup(n); if (s) return s; }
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

static int wsi_debug_hooks_enabled(void) {
    static int v = -1;
    if (v < 0) {
        v = (getenv("WSI_SHADER_DEBUG") || getenv("WSI_BC_DEBUG") ||
             getenv("WSI_COMB_DEBUG") || getenv("WSI_SKIP_IC") ||
             getenv("WSI_BC_SYNC_DECODE") || getenv("WSI_LOG_VINPUT")) ? 1 : 0;
    }
    return v;
}

static int wsi_name_in(const char* n, const char* const* names) {
    for (; *names; names++) if (!strcmp(n, *names)) return 1;
    return 0;
}

static PFN_vkVoidFunction VKAPI_CALL wsi_core_gdpa(VkDevice d, const char* n) {
    if (!n) return NULL;
    { PFN_vkVoidFunction s = wsi_spv_lookup(n); if (s) return s; }

    PFN_vkVoidFunction f = wsi_ds_lookup(n);
    if (!f) f = wsi_lo_lookup(n);
    if (!f) f = wsi_fm_lookup(n);
    if (!f) f = wsi_cd_lookup(n);
    if (!f) f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    if (!f) f = wsi_s2_lookup(n);
    if (f) return f;

    /* Skip pure-debug wrappers on the hot path unless a debug env is active.
     * Wrappers that also implement the combined-sampler workaround must stay
     * installed while WSI_COMBINED_SAMPLER is enabled. */
    if (!wsi_debug_hooks_enabled()) {
        static const char* const dbg_only[] = {
            "vkCmdPipelineBarrier", "vkCmdCopyBuffer", "vkCmdCopyImage",
            "vkCmdClearColorImage", "vkCmdBindPipeline", "vkCmdDispatch",
            "vkCmdDraw", "vkCmdDrawIndexed", "vkCmdDrawIndirect",
            "vkCmdDrawIndexedIndirect", "vkCmdSetViewport", "vkCmdSetScissor",
            "vkCmdBeginRenderPass", "vkCmdBindDescriptorSets",
            "vkWaitForFences", NULL
        };
        static const char* const comb_dbg[] = {
            "vkUpdateDescriptorSets", "vkUpdateDescriptorSetWithTemplate",
            "vkCreateDescriptorSetLayout", "vkCreateRenderPass",
            "vkCreateDescriptorPool", "vkCreateDescriptorUpdateTemplate",
            "vkCreateGraphicsPipelines", NULL
        };
        int bypass = wsi_name_in(n, dbg_only) ||
                     (!wsi_combined_sampler_enabled() && wsi_name_in(n, comb_dbg));
        if (!bypass) {
            f = wsi_lookup(wsi_dev_ov, n);
            if (f) return f;
        }
    } else {
        f = wsi_lookup(wsi_dev_ov, n);
        if (f) return f;
    }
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
    { PFN_vkVoidFunction s = wsi_spv_lookup(n); if (s) return s; }
    if (getenv("WSI_HIDE_NONCOHERENT") && !strcmp(n, "vkGetPhysicalDeviceMemoryProperties"))
        return (PFN_vkVoidFunction)wsi_fake_GetPhysicalDeviceMemoryProperties;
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
    { PFN_vkVoidFunction s = wsi_spv_lookup(n); if (s) return s; }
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