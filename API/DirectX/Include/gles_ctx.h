// gles_ctx.h - minimal EGL + GLES 3.1 context for tests (1x1 pbuffer).
// If you already create the context through your own loader (e.g. mali_sphal.h), skip this
// file: the codec only needs a current GLES 3.1 context and a getProc(const char*) -> void*.
#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <cstdio>
#ifdef D3DC_MALI_DIRECT                 // libd3dc10.so: functions come straight from the Mali driver (SPHAL)
#include "d3dc_mali_driver.h"
#endif

#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x00000040
#endif
#ifndef EGL_CONTEXT_MINOR_VERSION_KHR
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#endif

struct GlesCtx {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface surf = EGL_NO_SURFACE;

    // eglGetProcAddress first, then dlsym on the GLES library as a fallback.
    static void* getProc(const char* name) {
#ifdef D3DC_MALI_DIRECT
        return d3dc_mali::getproc(name);
#else
        void* p = reinterpret_cast<void*>(eglGetProcAddress(name));
        if (p) return p;
        static void* lib = nullptr;
        if (!lib) lib = dlopen("libGLESv3.so", RTLD_NOW | RTLD_GLOBAL);
        if (!lib) lib = dlopen("libGLESv3.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (!lib) lib = dlopen("libGLESv2.so", RTLD_NOW | RTLD_GLOBAL);
        if (!lib) lib = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
        return lib ? dlsym(lib, name) : nullptr;
#endif
    }

    bool create(int minor = 1, int pbufferW = 1, int pbufferH = 1) {   // pbuffer size = default framebuffer size
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (dpy == EGL_NO_DISPLAY) { std::fprintf(stderr, "[egl] no display\n"); return false; }
        EGLint maj = 0, min = 0;
        if (!eglInitialize(dpy, &maj, &min)) { std::fprintf(stderr, "[egl] init failed 0x%X\n", eglGetError()); return false; }
        std::printf("[egl] EGL %d.%d  vendor=%s\n", maj, min, eglQueryString(dpy, EGL_VENDOR));

        if (!eglBindAPI(EGL_OPENGL_ES_API)) { std::fprintf(stderr, "[egl] bindAPI failed\n"); return false; }

        const EGLint cfgAttr[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_NONE };
        EGLConfig cfg = nullptr; EGLint n = 0;
        if (!eglChooseConfig(dpy, cfgAttr, &cfg, 1, &n) || n < 1) {
            std::fprintf(stderr, "[egl] no ES3 pbuffer config\n"); return false;
        }
        const EGLint pbAttr[] = { EGL_WIDTH, pbufferW, EGL_HEIGHT, pbufferH, EGL_NONE };
        surf = eglCreatePbufferSurface(dpy, cfg, pbAttr);
        if (surf == EGL_NO_SURFACE) { std::fprintf(stderr, "[egl] pbuffer failed 0x%X\n", eglGetError()); return false; }

        const EGLint ctxAttr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_MINOR_VERSION_KHR, minor, EGL_NONE };
        ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
        if (ctx == EGL_NO_CONTEXT) { std::fprintf(stderr, "[egl] context failed 0x%X\n", eglGetError()); return false; }
        if (!eglMakeCurrent(dpy, surf, surf, ctx)) { std::fprintf(stderr, "[egl] makeCurrent failed 0x%X\n", eglGetError()); return false; }
        return true;
    }

    void destroy() {
        if (dpy == EGL_NO_DISPLAY) return;
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
        eglTerminate(dpy);
        dpy = EGL_NO_DISPLAY; ctx = EGL_NO_CONTEXT; surf = EGL_NO_SURFACE;
    }
};
