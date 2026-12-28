/* dxgi_so.h - minimal DXGI-style swap chain over libd3dc10.so (flat C API, NOT the COM dxgi.dll ABI).
 * Return values are the real HRESULT codes, DXGI formats are the DXGI_FORMAT numbers.
 * Same threading rules as d3dc_so.h. Destroy every swap chain before its device. */
#ifndef DXGI_SO_H
#define DXGI_SO_H
#include "d3dc_so.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef void* dxgi_swapchain;

#define DXGI_SO_OK                    0
#define DXGI_SO_STATUS_OCCLUDED       ((int32_t)0x087A0001)
#define DXGI_SO_E_INVALIDARG          ((int32_t)0x80070057)
#define DXGI_SO_ERROR_INVALID_CALL    ((int32_t)0x887A0001)
#define DXGI_SO_ERROR_UNSUPPORTED     ((int32_t)0x887A0004)
#define DXGI_SO_ERROR_DEVICE_REMOVED  ((int32_t)0x887A0005)

#define DXGI_SO_PRESENT_TEST 0x1u

enum {
    DXGI_SO_WINDOW_NONE    = 0,  /* headless: Present only flushes */
    DXGI_SO_WINDOW_ANDROID = 1,  /* window = ANativeWindow*; needs a context owned by d3dc */
    DXGI_SO_WINDOW_X11     = 2   /* display = Display*, window = XID; CPU copy (XPutImage) */
};

typedef struct dxgi_swapchain_desc {
    uint32_t width, height;     /* 0 = take the window size */
    uint32_t format;            /* R8G8B8A8 (28, 29) or B8G8R8A8 (87, 91), UNORM / UNORM_SRGB */
    uint32_t window_type;       /* DXGI_SO_WINDOW_* */
    void*    display;           /* X11 only */
    uintptr_t window;
} dxgi_swapchain_desc;

int32_t     dxgi_create_swapchain(d3dc_device, const dxgi_swapchain_desc*, dxgi_swapchain* out);
void        dxgi_release_swapchain(dxgi_swapchain);
/* Texture handle owned by the swap chain (only buffer 0, as with DXGI_SWAP_EFFECT_DISCARD). */
int32_t     dxgi_get_buffer(dxgi_swapchain, uint32_t index, d3dc_handle* texture);
int32_t     dxgi_present(dxgi_swapchain, uint32_t sync_interval /* 0..4; ignored for X11 */, uint32_t flags);
/* 0 = keep the format / take the window size. All views of the back buffer must be destroyed first. */
int32_t     dxgi_resize_buffers(dxgi_swapchain, uint32_t width, uint32_t height, uint32_t format);
int32_t     dxgi_get_desc(dxgi_swapchain, dxgi_swapchain_desc* out);

#ifdef __cplusplus
}
#endif
#endif
