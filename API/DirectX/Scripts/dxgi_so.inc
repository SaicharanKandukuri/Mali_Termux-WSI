// DXGI-style swap chain (dxgi_so.h). Included at the end of d3dc_so.cpp: it needs DeviceBox.
#include "dxgi_so.h"
#if __has_include(<X11/Xlib.h>)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#define DXGI_SO_HAS_X11 1
#endif

namespace {

struct SwapChain {
    DeviceBox* box = nullptr;
    dxgi_swapchain_desc desc{};
    d3dc_handle back = 0;
    EGLSurface surf = EGL_NO_SURFACE;      // Android window
#ifdef DXGI_SO_HAS_X11
    GC gc = nullptr;
    std::vector<uint8_t> pixels;
#endif
};

template <class F> F eglfn(const char* n) { return reinterpret_cast<F>(d3dc_mali::getproc(n)); }
#define EGLFN(name) static auto name = eglfn<decltype(&::name)>(#name)

bool swapFormatOk(uint32_t f) { return f == 28 || f == 29 || f == 87 || f == 91; }
bool swapFormatSrgb(uint32_t f) { return f == 29 || f == 91; }

#ifdef DXGI_SO_HAS_X11
struct X11 {
    decltype(&::XGetWindowAttributes) GetWindowAttributes = nullptr;
    decltype(&::XCreateGC) CreateGC = nullptr;
    decltype(&::XFreeGC) FreeGC = nullptr;
    decltype(&::XCreateImage) CreateImage = nullptr;
    decltype(&::XPutImage) PutImage = nullptr;
    decltype(&::XSync) Sync = nullptr;
    bool ok = false;
};
const X11& x11() {
    static const X11 x = [] {
        X11 r;
        void* h = dlopen("libX11.so", RTLD_NOW);
        if (!h) h = dlopen("libX11.so.6", RTLD_NOW);
        if (!h) return r;
#define L(n) r.n = reinterpret_cast<decltype(r.n)>(dlsym(h, "X" #n));
        L(GetWindowAttributes) L(CreateGC) L(FreeGC) L(CreateImage) L(PutImage) L(Sync)
#undef L
        r.ok = r.GetWindowAttributes && r.CreateGC && r.FreeGC && r.CreateImage && r.PutImage && r.Sync;
        return r;
    }();
    return x;
}
#endif

bool windowSize(const SwapChain& s, uint32_t& w, uint32_t& h) {
    if (s.desc.window_type == DXGI_SO_WINDOW_ANDROID) {
        EGLFN(eglQuerySurface);
        EGLint ww = 0, hh = 0;
        EGLDisplay d = s.box->mctx.dpy;
        if (!eglQuerySurface(d, s.surf, EGL_WIDTH, &ww) || !eglQuerySurface(d, s.surf, EGL_HEIGHT, &hh)) return false;
        w = uint32_t(ww); h = uint32_t(hh);
        return w && h;
    }
#ifdef DXGI_SO_HAS_X11
    if (s.desc.window_type == DXGI_SO_WINDOW_X11) {
        XWindowAttributes a;
        if (!x11().GetWindowAttributes(static_cast<Display*>(s.desc.display), Window(s.desc.window), &a)) return false;
        w = uint32_t(a.width); h = uint32_t(a.height);
        return w && h;
    }
#endif
    return false;
}

// The window surface must use the config of the context.
bool createWindowSurface(SwapChain& s) {
    EGLFN(eglQueryContext); EGLFN(eglChooseConfig); EGLFN(eglCreateWindowSurface);
    const d3dc_mali::Context& c = s.box->mctx;
    EGLint id = 0, n = 0;
    EGLConfig cfg = nullptr;
    if (!eglQueryContext(c.dpy, c.ctx, EGL_CONFIG_ID, &id)) return false;
    const EGLint want[] = { EGL_CONFIG_ID, id, EGL_NONE };
    if (!eglChooseConfig(c.dpy, want, &cfg, 1, &n) || n < 1) return false;
    const EGLint srgb[] = { 0x309D /* EGL_GL_COLORSPACE */, 0x3089 /* SRGB */, EGL_NONE };
    s.surf = eglCreateWindowSurface(c.dpy, cfg, reinterpret_cast<EGLNativeWindowType>(s.desc.window),
                                    swapFormatSrgb(s.desc.format) ? srgb : nullptr);
    return s.surf != EGL_NO_SURFACE;
}

d3dc_handle createBackBuffer(const SwapChain& s, uint32_t w, uint32_t h, uint32_t format) {
    d3dc_texture2d_desc t{};
    t.width = w; t.height = h; t.mip_levels = 1; t.array_size = 1; t.sample_count = 1;
    t.format = format;
    t.bind_flags = D3DC_BIND_RENDER_TARGET | D3DC_BIND_SHADER_RESOURCE;
    return d3dc_create_texture2d(s.box, &t, nullptr);
}

}  // namespace

D3DC_API int32_t dxgi_create_swapchain(d3dc_device dv, const dxgi_swapchain_desc* desc, dxgi_swapchain* out) {
    if (!dv || !desc || !out) return DXGI_SO_E_INVALIDARG;
    *out = nullptr;
    if (!swapFormatOk(desc->format) || desc->window_type > DXGI_SO_WINDOW_X11) return DXGI_SO_ERROR_UNSUPPORTED;
    if (desc->window_type != DXGI_SO_WINDOW_NONE && !desc->window) return DXGI_SO_E_INVALIDARG;
    SwapChain* s = new (std::nothrow) SwapChain();
    if (!s) return DXGI_SO_ERROR_DEVICE_REMOVED;
    s->box = box_of(dv);
    s->desc = *desc;
    if (desc->window_type == DXGI_SO_WINDOW_ANDROID) {
        if (!s->box->mctx.owned || !createWindowSurface(*s)) { delete s; return DXGI_SO_ERROR_UNSUPPORTED; }
    } else if (desc->window_type == DXGI_SO_WINDOW_X11) {
#ifdef DXGI_SO_HAS_X11
        if (!desc->display || !x11().ok) { delete s; return DXGI_SO_ERROR_UNSUPPORTED; }
        s->gc = x11().CreateGC(static_cast<Display*>(desc->display), Window(desc->window), 0, nullptr);
#else
        delete s; return DXGI_SO_ERROR_UNSUPPORTED;
#endif
    }
    uint32_t w = desc->width, h = desc->height, ww = 0, hh = 0;
    if ((!w || !h) && windowSize(*s, ww, hh)) { if (!w) w = ww; if (!h) h = hh; }
    if (w && h) s->back = createBackBuffer(*s, w, h, desc->format);
    if (!s->back) { dxgi_release_swapchain(s); return DXGI_SO_E_INVALIDARG; }
    s->desc.width = w; s->desc.height = h;
    *out = s;
    return DXGI_SO_OK;
}

D3DC_API void dxgi_release_swapchain(dxgi_swapchain sc) {
    SwapChain* s = static_cast<SwapChain*>(sc);
    if (!s) return;
    if (s->back) s->box->dev.DestroyTexture2D(s->back, true);
    if (s->surf != EGL_NO_SURFACE) { EGLFN(eglDestroySurface); eglDestroySurface(s->box->mctx.dpy, s->surf); }
#ifdef DXGI_SO_HAS_X11
    if (s->gc) x11().FreeGC(static_cast<Display*>(s->desc.display), s->gc);
#endif
    delete s;
}

D3DC_API int32_t dxgi_get_buffer(dxgi_swapchain sc, uint32_t index, d3dc_handle* texture) {
    if (!sc || !texture || index) return DXGI_SO_ERROR_INVALID_CALL;
    *texture = static_cast<SwapChain*>(sc)->back;
    return DXGI_SO_OK;
}

D3DC_API int32_t dxgi_present(dxgi_swapchain sc, uint32_t sync, uint32_t flags) {
    SwapChain* s = static_cast<SwapChain*>(sc);
    if (!s || sync > 4 || (flags & ~DXGI_SO_PRESENT_TEST) || !s->back) return DXGI_SO_ERROR_INVALID_CALL;
    if (flags & DXGI_SO_PRESENT_TEST) return DXGI_SO_OK;
    Device& dev = s->box->dev;

    if (s->desc.window_type == DXGI_SO_WINDOW_NONE) { dev.gl.Flush(); return DXGI_SO_OK; }

    if (s->desc.window_type == DXGI_SO_WINDOW_ANDROID) {
        EGLFN(eglMakeCurrent); EGLFN(eglSwapBuffers); EGLFN(eglSwapInterval);
        const d3dc_mali::Context& c = s->box->mctx;
        if (!eglMakeCurrent(c.dpy, s->surf, s->surf, c.ctx)) return DXGI_SO_ERROR_DEVICE_REMOVED;
        eglSwapInterval(c.dpy, EGLint(sync));
        uint32_t w = 0, h = 0;
        const bool ok = windowSize(*s, w, h) && dev.PresentToDefaultFramebuffer(s->back, w, h) && eglSwapBuffers(c.dpy, s->surf);
        d3dc_mali::makeCurrent(c);                          // back to the pbuffer
        return ok ? DXGI_SO_OK : DXGI_SO_ERROR_DEVICE_REMOVED;
    }

#ifdef DXGI_SO_HAS_X11
    Display* d = static_cast<Display*>(s->desc.display);
    XWindowAttributes a;
    if (!x11().GetWindowAttributes(d, Window(s->desc.window), &a)) return DXGI_SO_ERROR_DEVICE_REMOVED;
    if (a.map_state != IsViewable) return DXGI_SO_STATUS_OCCLUDED;
    uint32_t w = 0, h = 0;
    if (!dev.ReadbackTexture(s->back, 0, s->pixels, &w, &h)) return DXGI_SO_ERROR_DEVICE_REMOVED;
    if (s->desc.format == 28 || s->desc.format == 29)       // RGBA -> BGRA (little-endian X visual)
        for (size_t i = 0; i + 3 < s->pixels.size(); i += 4) std::swap(s->pixels[i], s->pixels[i + 2]);
    XImage* img = x11().CreateImage(d, a.visual, unsigned(a.depth), ZPixmap, 0,
                                    reinterpret_cast<char*>(s->pixels.data()), w, h, 32, int(w * 4));
    if (!img) return DXGI_SO_ERROR_UNSUPPORTED;
    x11().PutImage(d, Window(s->desc.window), s->gc, img, 0, 0, 0, 0, w, h);    // no scaling
    img->data = nullptr;                                    // owned by the vector
    XDestroyImage(img);
    x11().Sync(d, False);
    return DXGI_SO_OK;
#else
    return DXGI_SO_ERROR_UNSUPPORTED;
#endif
}

D3DC_API int32_t dxgi_resize_buffers(dxgi_swapchain sc, uint32_t w, uint32_t h, uint32_t format) {
    SwapChain* s = static_cast<SwapChain*>(sc);
    if (!s) return DXGI_SO_ERROR_INVALID_CALL;
    if (!format) format = s->desc.format;
    if (!swapFormatOk(format)) return DXGI_SO_ERROR_UNSUPPORTED;
    uint32_t ww = 0, hh = 0;
    if ((!w || !h) && windowSize(*s, ww, hh)) { if (!w) w = ww; if (!h) h = hh; }
    if (!w || !h) return DXGI_SO_E_INVALIDARG;
    if (s->box->dev.HasViews(s->back)) return DXGI_SO_ERROR_INVALID_CALL;
    const d3dc_handle next = createBackBuffer(*s, w, h, format);
    if (!next) return DXGI_SO_ERROR_DEVICE_REMOVED;
    s->box->dev.DestroyTexture2D(s->back, false);
    s->back = next;
    const bool srgbChanged = swapFormatSrgb(format) != swapFormatSrgb(s->desc.format);
    s->desc.width = w; s->desc.height = h; s->desc.format = format;
    if (srgbChanged && s->desc.window_type == DXGI_SO_WINDOW_ANDROID) {
        EGLFN(eglDestroySurface);
        eglDestroySurface(s->box->mctx.dpy, s->surf);
        if (!createWindowSurface(*s)) return DXGI_SO_ERROR_DEVICE_REMOVED;
    }
    return DXGI_SO_OK;
}

D3DC_API int32_t dxgi_get_desc(dxgi_swapchain sc, dxgi_swapchain_desc* out) {
    if (!sc || !out) return DXGI_SO_E_INVALIDARG;
    *out = static_cast<SwapChain*>(sc)->desc;
    return DXGI_SO_OK;
}
#undef EGLFN
