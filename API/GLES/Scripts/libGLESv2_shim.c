/*
 * libGLESv2_shim.c - OpenGL ES 1.x / 2.0 / 3.x shim over Mali SPHAL
 * with zero-copy X11 WSI via AHardwareBuffer (linear dma-buf), DRI3, and Present.
 *
 * Render path: app -> offscreen FBO -> Y-flip/swizzle pass -> AHB -> DRI3 pixmap -> Present
 * Initialized lazily on first default framebuffer bind or GLES3 swap when not delegated to EGL shim.
 *
 * Link: -ldl -lxcb -lxcb-dri3 -lxcb-present
 * Env:  GL_DEBUG=1 | SHIM_DMABUF=0 | SHIM_SYNC=flush | SHIM_PRESENT_COPY=1 | SHIM_FORMAT=1|5
 *       SHIM_W / SHIM_H (default 1280x720) | SHIM_REAL_SWAP=1 | SHIM_NORM16=0|1|2
 *       SHIM_NORM16_FMT=auto|half|float | GLX_LASTFN=1
 */
#define _GNU_SOURCE
#include "../Include/mali_sphal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <poll.h>
#include "shim_dl.h"
#include "../Include/shim_bcn.h"   /* BCn -> ASTC transcoding (shim_bcn.cpp) */

typedef unsigned int EGLBoolean;
typedef void* EGLDisplay;
typedef void* EGLSurface;
#ifndef EGL_TRUE
#define EGL_TRUE 1
#endif

#include <xcb/xcb.h>
#include <xcb/dri3.h>
#include <xcb/present.h>

#if !defined(__aarch64__) && !defined(GLES_SHIM_ANY_ARCH)
#error "Trampolines are written exclusively for AArch64 (ARM64) architecture"
#endif

#define EXPORT __attribute__((visibility("default")))
#define HIDDEN __attribute__((visibility("hidden")))

#define NUM_BUF 3

/* OpenGL ES constants */
#define C_TEXTURE_2D        0x0DE1
#define C_FRAMEBUFFER       0x8D40
#define C_RENDERBUFFER      0x8D41
#define C_READ_FB           0x8CA8
#define C_DRAW_FB           0x8CA9
#define C_DRAW_FB_BINDING   0x8CA6
#define C_READ_FB_BINDING   0x8CAA
#define C_RB_BINDING        0x8CA7
#define C_COLOR_ATT0        0x8CE0
#define C_DEPTH_STENCIL_ATT 0x821A
#define C_FB_COMPLETE       0x8CD5
#define C_DEPTH24_STENCIL8  0x88F0
#define C_RGBA8             0x8058
#define C_RGBA              0x1908
#define C_UBYTE             0x1401
#define C_FLOAT             0x1406
#define C_HALF_FLOAT        0x140B
#define C_NEAREST           0x2600
#define C_MIN_FILTER        0x2801
#define C_MAG_FILTER        0x2800
#define C_WRAP_S            0x2802
#define C_WRAP_T            0x2803
#define C_CLAMP_EDGE        0x812F
#define C_TEXTURE0          0x84C0
#define C_ACTIVE_TEXTURE    0x84E0
#define C_TEX_BINDING_2D    0x8069
#define C_SAMPLER_BINDING   0x8919
#define C_CURRENT_PROGRAM   0x8B8D
#define C_VAO_BINDING       0x85B5
#define C_ARRAY_BUFFER      0x8892
#define C_ARRAY_BUF_BINDING 0x8894
#define C_STATIC_DRAW       0x88E4
#define C_VIEWPORT          0x0BA2
#define C_COLOR_WRITEMASK   0x0C23
#define C_SCISSOR_TEST      0x0C11
#define C_DEPTH_TEST        0x0B71
#define C_STENCIL_TEST      0x0B90
#define C_BLEND             0x0BE2
#define C_CULL_FACE         0x0B44
#define C_TRI_STRIP         0x0005
#define C_VERTEX_SHADER     0x8B31
#define C_FRAGMENT_SHADER   0x8B30
#define C_COMPILE_STATUS    0x8B81
#define C_LINK_STATUS       0x8B82
#define C_VERSION           0x1F02

static inline int gles_debug_enabled(void) {
    const char* env_gl = getenv("GL_DEBUG");
    const char* env_mali = getenv("MALI_DEBUG");
    const char* env_egl = getenv("EGL_DEBUG");
    return (env_gl && env_gl[0] != '0') ||
           (env_mali && env_mali[0] != '0') ||
           (env_egl && env_egl[0] != '0');
}

/* AHardwareBuffer declarations (loaded dynamically from libnativewindow.so) */
typedef struct {
    uint32_t width, height, layers, format;
    uint64_t usage;
    uint32_t stride, rfu0;
    uint64_t rfu1;
} AHBDesc;
typedef struct { int version, numFds, numInts; int data[]; } native_handle_t;

/* CPU_READ_RARELY avoids AFBC compression so DRI3 can import a linear buffer */
#define AHB_USAGE_CPU_READ_RARELY 0x2ULL
#define AHB_USAGE_GPU_SAMPLED     0x100ULL
#define AHB_USAGE_GPU_COLOR_OUT   0x200ULL

static int  (*ahb_alloc)(const AHBDesc*, void**);
static void (*ahb_desc)(const void*, AHBDesc*);
static const native_handle_t* (*ahb_handle)(const void*);
static void (*ahb_release)(void*);
static int (*ahb_send_handle)(const void*, int);
static int ahb_state;
static void* ahb_lib;

static int ahb_init(void) {
    if (ahb_state) return ahb_state > 0 ? 0 : -1;
    void* h = shim_dlopen("libnativewindow.so", RTLD_NOW);
    if (!h) h = shim_dlopen("/system/lib64/libnativewindow.so", RTLD_NOW);
    if (h) {
        ahb_lib = h;
        *(void**)&ahb_alloc       = shim_dlsym(h, "AHardwareBuffer_allocate");
        *(void**)&ahb_desc        = shim_dlsym(h, "AHardwareBuffer_describe");
        *(void**)&ahb_handle      = shim_dlsym(h, "AHardwareBuffer_getNativeHandle");
        *(void**)&ahb_release     = shim_dlsym(h, "AHardwareBuffer_release");
        *(void**)&ahb_send_handle = shim_dlsym(h, "AHardwareBuffer_sendHandleToUnixSocket");
    }
    ahb_state = (ahb_alloc && ahb_desc && ahb_handle && ahb_release) ? 1 : -1;
    if (ahb_state < 0 && gles_debug_enabled()) {
        fprintf(stderr, "[gles-shim] AHardwareBuffer unavailable\n");
    }
    return ahb_state > 0 ? 0 : -1;
}

typedef struct {
    void* ab;
    xcb_pixmap_t pixmap;
    void* image;
    unsigned tex, fbo;
    int busy;
} Slot;

static void* G_mali;
static void* (*real_gpa)(const char*);
static void* (*m_eglGetCurrentContext)(void);
static void* (*m_eglGetCurrentDisplay)(void);
static void* (*m_eglCreateImageKHR)(void*, void*, unsigned, void*, const int*);
static unsigned (*m_eglDestroyImageKHR)(void*, void*);

static Slot g_slots[NUM_BUF];
static int g_current_slot, g_inited, g_failed, g_no_idle, g_swz, g_fmt;
static int g_w = 1280, g_h = 720;
static uint32_t g_serial, g_eid;
static unsigned g_app_tex, g_app_fbo, g_app_rbo, g_prog, g_vao, g_vbo;
static void* g_ctx;
static void* g_dpy;
static xcb_connection_t* g_conn;
static xcb_window_t g_win;
static xcb_special_event_t* g_se;

/* Resolved pointers to underlying Mali driver entry points */
#define X(n) HIDDEN void* p_##n;
#include "../Include/gles_list.h"
#undef X

HIDDEN const char* gl_last_fn;
HIDDEN int gl_trace_flag;

/* Fallback when an exported GL entry point is missing in the Mali driver */
HIDDEN long gl_null_call(const char* n) {
    static int cnt;
    if (cnt < 64) {
        cnt++;
        fprintf(stderr, "[gles-shim] MISSING driver function called: %s (ignored, returns 0)\n", n);
    }
    return 0;
}

static long gl_rp_dummy(void) { return 0; }
HIDDEN void* gl_rp_missing(const char* n) {
    static int cnt;
    if (cnt < 64) {
        cnt++;
        fprintf(stderr, "[gles-shim] MISSING driver function (wrapper): %s (ignored, returns 0)\n", n);
    }
    return (void*)gl_rp_dummy;
}

#include "gl_essl_ext.c"

/* Rename intercepted entry points during trampoline generation so custom wrappers can export them */
#ifndef GLX_SHIM_BUILD
#undef glGetString
#undef glGetStringi
#undef glGetIntegerv
#undef glTexImage2D
#undef glTexSubImage2D
#undef glTexImage3D
#undef glTexSubImage3D
#undef glTexStorage2D
#undef glTexStorage3D
#undef glRenderbufferStorage
#undef glReadPixels
#undef glCompressedTexImage2D
#undef glCompressedTexSubImage2D
#undef glGenTextures
#undef glDeleteTextures
#undef glBindTexture
#undef glActiveTexture
#undef glTexParameteri
#undef glTexParameterf
#undef glGetTexParameteriv
#undef glFramebufferTexture2D
#undef glFramebufferTextureLayer
#undef glBindImageTexture
#undef glGetError
#define glGetString           shim_tramp_glGetString
#define glGetStringi          shim_tramp_glGetStringi
#define glGetIntegerv         shim_tramp_glGetIntegerv
#define glGenTextures         shim_tramp_glGenTextures
#define glDeleteTextures      shim_tramp_glDeleteTextures
#define glBindTexture         shim_tramp_glBindTexture
#define glActiveTexture       shim_tramp_glActiveTexture
#define glTexParameteri       shim_tramp_glTexParameteri
#define glTexParameterf       shim_tramp_glTexParameterf
#define glGetTexParameteriv   shim_tramp_glGetTexParameteriv
#define glFramebufferTexture2D shim_tramp_glFramebufferTexture2D
#define glFramebufferTextureLayer shim_tramp_glFramebufferTextureLayer
#define glBindImageTexture    shim_tramp_glBindImageTexture
#define glGetError            shim_tramp_glGetError
#define glTexImage2D          shim_tramp_glTexImage2D
#define glTexSubImage2D       shim_tramp_glTexSubImage2D
#define glTexImage3D          shim_tramp_glTexImage3D
#define glTexSubImage3D       shim_tramp_glTexSubImage3D
#define glTexStorage2D        shim_tramp_glTexStorage2D
#define glTexStorage3D        shim_tramp_glTexStorage3D
#define glRenderbufferStorage shim_tramp_glRenderbufferStorage
#define glReadPixels          shim_tramp_glReadPixels
#define glCompressedTexImage2D    shim_tramp_glCompressedTexImage2D
#define glCompressedTexSubImage2D shim_tramp_glCompressedTexSubImage2D
#undef glQueryCounterEXT
#undef glGetQueryObjectuiv
#undef glGetQueryObjectuivEXT
#undef glGetQueryObjectivEXT
#undef glGetQueryObjecti64vEXT
#undef glGetQueryObjectui64vEXT
#undef glDeleteQueries
#undef glDeleteQueriesEXT
#undef glGetInteger64v
#define glQueryCounterEXT shim_tramp_glQueryCounterEXT
#define glGetQueryObjectuiv shim_tramp_glGetQueryObjectuiv
#define glGetQueryObjectuivEXT shim_tramp_glGetQueryObjectuivEXT
#define glGetQueryObjectivEXT shim_tramp_glGetQueryObjectivEXT
#define glGetQueryObjecti64vEXT shim_tramp_glGetQueryObjecti64vEXT
#define glGetQueryObjectui64vEXT shim_tramp_glGetQueryObjectui64vEXT
#define glDeleteQueries shim_tramp_glDeleteQueries
#define glDeleteQueriesEXT shim_tramp_glDeleteQueriesEXT
#define glGetInteger64v shim_tramp_glGetInteger64v
#ifndef GLES_CM_SHIM
#undef glCompileShader
#undef glLinkProgram
#undef glProgramBinary
#undef glUseProgram
#undef glEnable
#undef glDisable
#undef glIsEnabled
#undef glBlendFunc
#undef glBlendFuncSeparate
#undef glBlendEquation
#undef glBlendEquationSeparate
#undef glBlendColor
#define glCompileShader shim_tramp_glCompileShader
#define glLinkProgram shim_tramp_glLinkProgram
#define glProgramBinary shim_tramp_glProgramBinary
#define glUseProgram shim_tramp_glUseProgram
#define glEnable shim_tramp_glEnable
#define glDisable shim_tramp_glDisable
#define glIsEnabled shim_tramp_glIsEnabled
#define glBlendFunc shim_tramp_glBlendFunc
#define glBlendFuncSeparate shim_tramp_glBlendFuncSeparate
#define glBlendEquation shim_tramp_glBlendEquation
#define glBlendEquationSeparate shim_tramp_glBlendEquationSeparate
#define glBlendColor shim_tramp_glBlendColor
#undef glFrontFace
#define glFrontFace shim_tramp_glFrontFace
#undef glClipControlEXT
#define glClipControlEXT shim_tramp_glClipControlEXT
#undef glBindSampler
#define glBindSampler shim_tramp_glBindSampler
#undef glSamplerParameteri
#define glSamplerParameteri shim_tramp_glSamplerParameteri
#undef glSamplerParameterf
#define glSamplerParameterf shim_tramp_glSamplerParameterf
#undef glSamplerParameteriv
#define glSamplerParameteriv shim_tramp_glSamplerParameteriv
#undef glSamplerParameterfv
#define glSamplerParameterfv shim_tramp_glSamplerParameterfv
#undef glDeleteSamplers
#define glDeleteSamplers shim_tramp_glDeleteSamplers
#undef glUniform1i
#define glUniform1i shim_tramp_glUniform1i
#undef glUniform1iv
#define glUniform1iv shim_tramp_glUniform1iv
#undef glDrawArrays
#define glDrawArrays shim_tramp_glDrawArrays
#undef glDrawElements
#define glDrawElements shim_tramp_glDrawElements
#undef glDrawArraysInstanced
#define glDrawArraysInstanced shim_tramp_glDrawArraysInstanced
#undef glDrawElementsInstanced
#define glDrawElementsInstanced shim_tramp_glDrawElementsInstanced
#undef glDrawRangeElements
#define glDrawRangeElements shim_tramp_glDrawRangeElements
#undef glDrawArraysIndirect
#define glDrawArraysIndirect shim_tramp_glDrawArraysIndirect
#undef glDrawElementsIndirect
#define glDrawElementsIndirect shim_tramp_glDrawElementsIndirect
#undef glDrawElementsBaseVertex
#define glDrawElementsBaseVertex shim_tramp_glDrawElementsBaseVertex
#undef glDrawRangeElementsBaseVertex
#define glDrawRangeElementsBaseVertex shim_tramp_glDrawRangeElementsBaseVertex
#undef glDrawElementsInstancedBaseVertex
#define glDrawElementsInstancedBaseVertex shim_tramp_glDrawElementsInstancedBaseVertex
#endif
#endif

/* AArch64 branch trampolines with optional call tracing and NULL-target guard */
#define X(n)                                                  \
    EXPORT __attribute__((naked)) void n(void) {              \
        __asm__ volatile(                                     \
            "adrp x16, gl_trace_flag\n\t"                     \
            "ldr  w17, [x16, #:lo12:gl_trace_flag]\n\t"       \
            "cbz  w17, 2f\n\t"                                \
            "adrp x17, .Lnm_" #n "\n\t"                       \
            "add  x17, x17, #:lo12:.Lnm_" #n "\n\t"           \
            "adrp x16, gl_last_fn\n\t"                        \
            "str  x17, [x16, #:lo12:gl_last_fn]\n"            \
            "2:\n\t"                                          \
            "adrp x16, p_" #n "\n\t"                          \
            "ldr  x16, [x16, #:lo12:p_" #n "]\n\t"            \
            "cbz  x16, 1f\n\t"                                \
            "br   x16\n"                                      \
            "1:\n\t"                                          \
            "adrp x0, .Lnm_" #n "\n\t"                        \
            "add  x0, x0, #:lo12:.Lnm_" #n "\n\t"             \
            "b    gl_null_call\n\t"                           \
            ".pushsection .rodata,\"a\"\n"                    \
            ".Lnm_" #n ": .asciz \"" #n "\"\n"                \
            ".popsection\n");                                 \
    }
#include "../Include/gles_list.h"
#undef X

#ifndef GLX_SHIM_BUILD
#undef glQueryCounterEXT
#undef glGetQueryObjectuiv
#undef glGetQueryObjectuivEXT
#undef glGetQueryObjectivEXT
#undef glGetQueryObjecti64vEXT
#undef glGetQueryObjectui64vEXT
#undef glDeleteQueries
#undef glDeleteQueriesEXT
#undef glGetInteger64v
#undef glGetString
#undef glGetStringi
#undef glGetIntegerv
#undef glTexImage2D
#undef glTexSubImage2D
#undef glTexImage3D
#undef glTexSubImage3D
#undef glTexStorage2D
#undef glTexStorage3D
#undef glRenderbufferStorage
#undef glReadPixels
#undef glCompressedTexImage2D
#undef glCompressedTexSubImage2D
#undef glGenTextures
#undef glDeleteTextures
#undef glBindTexture
#undef glActiveTexture
#undef glTexParameteri
#undef glTexParameterf
#undef glGetTexParameteriv
#undef glFramebufferTexture2D
#undef glFramebufferTextureLayer
#undef glBindImageTexture
#undef glGetError
#ifndef GLES_CM_SHIM
#undef glCompileShader
#undef glLinkProgram
#undef glProgramBinary
#undef glUseProgram
#undef glEnable
#undef glDisable
#undef glIsEnabled
#undef glBlendFunc
#undef glBlendFuncSeparate
#undef glBlendEquation
#undef glBlendEquationSeparate
#undef glBlendColor
#undef glFrontFace
#undef glClipControlEXT
#undef glBindSampler
#undef glSamplerParameteri
#undef glSamplerParameterf
#undef glSamplerParameteriv
#undef glSamplerParameterfv
#undef glDeleteSamplers
#undef glUniform1i
#undef glUniform1iv
#undef glDrawArrays
#undef glDrawElements
#undef glDrawArraysInstanced
#undef glDrawElementsInstanced
#undef glDrawRangeElements
#undef glDrawArraysIndirect
#undef glDrawElementsIndirect
#undef glDrawElementsBaseVertex
#undef glDrawRangeElementsBaseVertex
#undef glDrawElementsInstancedBaseVertex
#endif
#endif

static struct sigaction gl_old_sa[2];
static const int gl_crash_sigs[2] = { SIGSEGV, SIGBUS };

/* Log last traced GL call on fatal signal before chaining to previous handler */
static void gl_crash_h(int sig, siginfo_t* si, void* vuc) {
    ucontext_t* uc = (ucontext_t*)vuc;
    unsigned long pc = uc->uc_mcontext.pc, lr = uc->uc_mcontext.regs[30], sp = uc->uc_mcontext.sp;
    char buf[512];
    Dl_info di; const char* mod = "?"; unsigned long off = 0;
    if (dladdr((void*)lr, &di) && di.dli_fname) { mod = di.dli_fname; off = lr - (unsigned long)di.dli_fbase; }
    int n = snprintf(buf, sizeof buf,
        "\n[gles-shim] CRASH sig=%d tid=%ld fault_addr=%p\n"
        "[gles-shim]   pc=0x%lx lr=0x%lx sp=0x%lx\n"
        "[gles-shim]   lr in %s +0x%lx\n"
        "[gles-shim]   last GL call (any thread) = %s\n",
        sig, (long)syscall(SYS_gettid), si->si_addr, pc, lr, sp, mod, off,
        gl_last_fn ? gl_last_fn : "(none traced)");
    (void)!write(2, buf, (size_t)n);
    int i = (sig == SIGBUS);
    struct sigaction* o = &gl_old_sa[i];
    if ((o->sa_flags & SA_SIGINFO) && o->sa_sigaction) { o->sa_sigaction(sig, si, vuc); return; }
    if (o->sa_handler != SIG_DFL && o->sa_handler != SIG_IGN) { o->sa_handler(sig); return; }
    signal(sig, SIG_DFL);
    raise(sig);
}

/* Re-install signal handler if an application/host overwrites it after init */
HIDDEN void gl_crash_install(void) {
    if (!gl_trace_flag) return;
    for (int i = 0; i < 2; i++) {
        struct sigaction cur;
        sigaction(gl_crash_sigs[i], NULL, &cur);
        if ((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == gl_crash_h) continue;
        gl_old_sa[i] = cur;
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = gl_crash_h;
        sa.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigemptyset(&sa.sa_mask);
        sigaction(gl_crash_sigs[i], &sa, NULL);
    }
}

static void (*real_bind)(unsigned, unsigned);
static void (*real_bind_oes)(unsigned, unsigned);
static EGLBoolean (*real_swap_buffers)(EGLDisplay, EGLSurface);

static const unsigned char* (*real_glGetString)(unsigned);
static const unsigned char* (*real_glGetStringi)(unsigned, unsigned);
static void     (*real_glGetIntegerv)(unsigned, int*);
static unsigned (*real_glGetError)(void);
static void     (*real_glPixelStorei)(unsigned, int);
static void     (*real_glTexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
static void     (*real_glTexSubImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
static void     (*real_glCompressedTexImage2D)(unsigned, int, unsigned, int, int, int, int, const void*);
static void     (*real_glCompressedTexSubImage2D)(unsigned, int, int, int, int, int, unsigned, int, const void*);
static void     (*real_glTexImage3D)(unsigned, int, int, int, int, int, int, unsigned, unsigned, const void*);
static void     (*real_glTexSubImage3D)(unsigned, int, int, int, int, int, int, int, unsigned, unsigned, const void*);
static void     (*real_glTexStorage2D)(unsigned, int, unsigned, int, int);
static void     (*real_glTexStorage3D)(unsigned, int, unsigned, int, int, int);
static void     (*real_glRenderbufferStorage)(unsigned, unsigned, int, int);
static void     (*real_glReadPixels)(int, int, int, int, unsigned, unsigned, void*);

/* Direct GL function table used internally by WSI and probing without recursion */
typedef struct {
    void (*genTextures)(int, unsigned*);
    void (*deleteTextures)(int, const unsigned*);
    void (*bindTexture)(unsigned, unsigned);
    void (*texImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
    void (*texParameteri)(unsigned, unsigned, int);
    void (*genFramebuffers)(int, unsigned*);
    void (*deleteFramebuffers)(int, const unsigned*);
    void (*bindFramebuffer)(unsigned, unsigned);
    void (*framebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
    unsigned (*checkFramebufferStatus)(unsigned);
    void (*genRenderbuffers)(int, unsigned*);
    void (*deleteRenderbuffers)(int, const unsigned*);
    void (*bindRenderbuffer)(unsigned, unsigned);
    void (*renderbufferStorage)(unsigned, unsigned, int, int);
    void (*framebufferRenderbuffer)(unsigned, unsigned, unsigned, unsigned);
    unsigned (*createShader)(unsigned);
    void (*shaderSource)(unsigned, int, const char* const*, const int*);
    void (*compileShader)(unsigned);
    void (*getShaderiv)(unsigned, unsigned, int*);
    void (*getShaderInfoLog)(unsigned, int, int*, char*);
    void (*deleteShader)(unsigned);
    unsigned (*createProgram)(void);
    void (*attachShader)(unsigned, unsigned);
    void (*linkProgram)(unsigned);
    void (*getProgramiv)(unsigned, unsigned, int*);
    void (*getProgramInfoLog)(unsigned, int, int*, char*);
    void (*deleteProgram)(unsigned);
    void (*useProgram)(unsigned);
    void (*genVertexArrays)(int, unsigned*);
    void (*deleteVertexArrays)(int, const unsigned*);
    void (*bindVertexArray)(unsigned);
    void (*genBuffers)(int, unsigned*);
    void (*deleteBuffers)(int, const unsigned*);
    void (*bindBuffer)(unsigned, unsigned);
    void (*bufferData)(unsigned, long, const void*, unsigned);
    void (*enableVertexAttribArray)(unsigned);
    void (*vertexAttribPointer)(unsigned, int, unsigned, unsigned char, int, const void*);
    void (*drawArrays)(unsigned, int, int);
    void (*viewport)(int, int, int, int);
    void (*scissor)(int, int, int, int);
    void (*enable)(unsigned);
    void (*disable)(unsigned);
    unsigned char (*isEnabled)(unsigned);
    void (*getIntegerv)(unsigned, int*);
    void (*colorMask)(unsigned char, unsigned char, unsigned char, unsigned char);
    void (*activeTexture)(unsigned);
    void (*bindSampler)(unsigned, unsigned);
    const unsigned char* (*getString)(unsigned);
    void (*flush)(void);
    void (*finish)(void);
} gl_fns;
static gl_fns GL;
static int gl_loaded;

static void* glp(const char* n) {
    void* p = G_mali ? dlsym(G_mali, n) : NULL;
    if (!p && real_gpa) p = real_gpa(n);
    return p;
}

static int gl_load(void) {
    if (gl_loaded) return gl_loaded > 0 ? 0 : -1;
    int miss = 0;
#define L(f, sym) do { *(void**)&GL.f = glp(sym); if (!GL.f) { if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] Missing symbol: %s\n", sym); miss++; } } while (0)
    L(genTextures, "glGenTextures"); L(deleteTextures, "glDeleteTextures");
    L(bindTexture, "glBindTexture"); L(texImage2D, "glTexImage2D"); L(texParameteri, "glTexParameteri");
    L(genFramebuffers, "glGenFramebuffers"); L(deleteFramebuffers, "glDeleteFramebuffers");
    L(bindFramebuffer, "glBindFramebuffer"); L(framebufferTexture2D, "glFramebufferTexture2D");
    L(checkFramebufferStatus, "glCheckFramebufferStatus");
    L(genRenderbuffers, "glGenRenderbuffers"); L(deleteRenderbuffers, "glDeleteRenderbuffers");
    L(bindRenderbuffer, "glBindRenderbuffer"); L(renderbufferStorage, "glRenderbufferStorage");
    L(framebufferRenderbuffer, "glFramebufferRenderbuffer");
    L(createShader, "glCreateShader"); L(shaderSource, "glShaderSource"); L(compileShader, "glCompileShader");
    L(getShaderiv, "glGetShaderiv"); L(getShaderInfoLog, "glGetShaderInfoLog"); L(deleteShader, "glDeleteShader");
    L(createProgram, "glCreateProgram"); L(attachShader, "glAttachShader"); L(linkProgram, "glLinkProgram");
    L(getProgramiv, "glGetProgramiv"); L(getProgramInfoLog, "glGetProgramInfoLog");
    L(deleteProgram, "glDeleteProgram"); L(useProgram, "glUseProgram");
    L(genVertexArrays, "glGenVertexArrays"); L(deleteVertexArrays, "glDeleteVertexArrays");
    L(bindVertexArray, "glBindVertexArray");
    L(genBuffers, "glGenBuffers"); L(deleteBuffers, "glDeleteBuffers"); L(bindBuffer, "glBindBuffer");
    L(bufferData, "glBufferData"); L(enableVertexAttribArray, "glEnableVertexAttribArray");
    L(vertexAttribPointer, "glVertexAttribPointer"); L(drawArrays, "glDrawArrays");
    L(viewport, "glViewport"); L(scissor, "glScissor");
    L(enable, "glEnable"); L(disable, "glDisable"); L(isEnabled, "glIsEnabled");
    L(getIntegerv, "glGetIntegerv"); L(colorMask, "glColorMask"); L(activeTexture, "glActiveTexture");
    L(bindSampler, "glBindSampler"); L(getString, "glGetString");
    L(flush, "glFlush"); L(finish, "glFinish");
#undef L
    gl_loaded = miss ? -1 : 1;
    return miss ? -1 : 0;
}

__attribute__((unused)) static long now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void x_sync(void) {
    free(xcb_get_input_focus_reply(g_conn, xcb_get_input_focus(g_conn), NULL));
    xcb_generic_event_t* e;
    while ((e = xcb_poll_for_event(g_conn))) free(e);
}

/* Worker thread synchronizes GPU completion and submits X11 Present requests */
static pthread_t g_th;
static int g_th_started, g_stop, g_qhead, g_qcount, g_inflight;
static pthread_mutex_t g_mu;
static pthread_cond_t g_cv_job, g_cv_free;
static struct { int slot; void* sync; } g_q[NUM_BUF];

static void ms_deadline(struct timespec* ts, long ms) {
    clock_gettime(CLOCK_MONOTONIC, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}

static void drain_events(void) {
    xcb_generic_event_t* ev;
    while ((ev = xcb_poll_for_special_event(g_conn, g_se))) {
        xcb_present_generic_event_t* ge = (xcb_present_generic_event_t*)ev;
        if (ge->evtype == XCB_PRESENT_EVENT_IDLE_NOTIFY) {
            xcb_present_idle_notify_event_t* in = (xcb_present_idle_notify_event_t*)ev;
            pthread_mutex_lock(&g_mu);
            for (int i = 0; i < NUM_BUF; i++)
                if (g_slots[i].pixmap == in->pixmap && g_slots[i].busy) {
                    g_slots[i].busy = 0;
                    if (g_inflight > 0) g_inflight--;
                }
            pthread_cond_broadcast(&g_cv_free);
            pthread_mutex_unlock(&g_mu);
        }
        free(ev);
    }
}

static int first_free(void) {
    for (int i = 0; i < NUM_BUF; i++) {
        int k = (g_current_slot + i) % NUM_BUF;
        if (!g_slots[k].busy) return k;
    }
    return -1;
}

static void present_slot(int slot) {
    static int copy = -1;
    if (copy < 0) { const char* v = getenv("SHIM_PRESENT_COPY"); copy = v && atoi(v); }
    xcb_present_pixmap(g_conn, g_win, g_slots[slot].pixmap, ++g_serial,
                       XCB_NONE, XCB_NONE, 0, 0, XCB_NONE, XCB_NONE, XCB_NONE,
                       copy ? XCB_PRESENT_OPTION_COPY : 0, 0, 0, 0, 0, NULL);
    xcb_flush(g_conn);
}

static void* present_worker(void* arg) {
    (void)arg;
    int (*wait_sync)(void*, void*, int, uint64_t) = (int (*)(void*, void*, int, uint64_t))dlsym(G_mali, "eglClientWaitSyncKHR");
    unsigned (*destroy_sync)(void*, void*) = (unsigned (*)(void*, void*))dlsym(G_mali, "eglDestroySyncKHR");

    pthread_mutex_lock(&g_mu);
    while (!g_stop) {
        if (g_qcount > 0) {
            int slot = g_q[g_qhead].slot;
            void* sync = g_q[g_qhead].sync;
            g_qhead = (g_qhead + 1) % NUM_BUF;
            g_qcount--;
            pthread_mutex_unlock(&g_mu);

            if (sync && wait_sync) wait_sync(g_dpy, sync, 0, 1000000000ULL);
            if (sync && destroy_sync) destroy_sync(g_dpy, sync);
            present_slot(slot);

            pthread_mutex_lock(&g_mu);
            if (g_no_idle) { g_slots[slot].busy = 0; pthread_cond_broadcast(&g_cv_free); }
            else g_inflight++;
            continue;
        }
        /* Poll idle notifications periodically while frames are in flight */
        if (g_inflight > 0 && !g_no_idle) {
            struct timespec ts; ms_deadline(&ts, 1);
            pthread_cond_timedwait(&g_cv_job, &g_mu, &ts);
            if (g_qcount > 0 || g_stop) continue;
            pthread_mutex_unlock(&g_mu);
            x_sync();
            drain_events();
            pthread_mutex_lock(&g_mu);
            continue;
        }
        pthread_cond_wait(&g_cv_job, &g_mu);
    }
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

static int worker_start(void) {
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_mutex_init(&g_mu, NULL);
    pthread_cond_init(&g_cv_job, &ca);
    pthread_cond_init(&g_cv_free, &ca);
    pthread_condattr_destroy(&ca);
    g_stop = g_qhead = g_qcount = g_inflight = 0;
    if (pthread_create(&g_th, NULL, present_worker, NULL)) return -1;
    g_th_started = 1;
    return 0;
}

static void worker_stop(void) {
    if (!g_th_started) return;
    pthread_mutex_lock(&g_mu);
    g_stop = 1;
    pthread_cond_broadcast(&g_cv_job);
    pthread_cond_broadcast(&g_cv_free);
    pthread_mutex_unlock(&g_mu);
    pthread_join(g_th, NULL);
    unsigned (*destroy_sync)(void*, void*) = (unsigned (*)(void*, void*))dlsym(G_mali, "eglDestroySyncKHR");
    while (g_qcount > 0) {
        if (g_q[g_qhead].sync && destroy_sync) destroy_sync(g_dpy, g_q[g_qhead].sync);
        g_qhead = (g_qhead + 1) % NUM_BUF; g_qcount--;
    }
    pthread_mutex_destroy(&g_mu);
    pthread_cond_destroy(&g_cv_job);
    pthread_cond_destroy(&g_cv_free);
    g_th_started = 0;
}

static int acquire_slot(void) {
    pthread_mutex_lock(&g_mu);
    int k = first_free();
    if (k < 0 && !g_no_idle) {
        struct timespec ts; ms_deadline(&ts, 300);
        while ((k = first_free()) < 0) {
            if (pthread_cond_timedwait(&g_cv_free, &g_mu, &ts) == ETIMEDOUT) {
                /* Fall back to unthrottled reuse if X server never emits IDLE_NOTIFY */
                if (gles_debug_enabled()) {
                    fprintf(stderr, "[gles-shim] Present: Server not sending IDLE_NOTIFY, continuing without wait\n");
                }
                g_no_idle = 1;
                g_inflight = 0;
                for (int i = 0; i < NUM_BUF; i++) g_slots[i].busy = 0;
                k = g_current_slot;
                break;
            }
        }
    }
    if (k < 0) k = g_current_slot;
    pthread_mutex_unlock(&g_mu);
    return k;
}

static int x_setup(void) {
    g_conn = xcb_connect(NULL, NULL);
    if (!g_conn || xcb_connection_has_error(g_conn)) {
        if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] No X11 connection\n");
        g_conn = NULL; return -1;
    }
    const xcb_query_extension_reply_t* e3 = xcb_get_extension_data(g_conn, &xcb_dri3_id);
    const xcb_query_extension_reply_t* ep = xcb_get_extension_data(g_conn, &xcb_present_id);
    if (!e3 || !e3->present || !ep || !ep->present) {
        if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] DRI3/Present extension missing\n");
        return -1;
    }
    xcb_dri3_query_version_reply_t* r3 =
        xcb_dri3_query_version_reply(g_conn, xcb_dri3_query_version(g_conn, 1, 0), NULL);
    if (!r3) return -1;
    free(r3);
    xcb_present_query_version_reply_t* rp =
        xcb_present_query_version_reply(g_conn, xcb_present_query_version(g_conn, 1, 0), NULL);
    if (!rp) return -1;
    free(rp);

    xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(g_conn)).data;
    g_win = xcb_generate_id(g_conn);
    uint32_t vals[2] = { screen->black_pixel, XCB_EVENT_MASK_EXPOSURE };
    xcb_create_window(g_conn, XCB_COPY_FROM_PARENT, g_win, screen->root, 0, 0, g_w, g_h, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, vals);
    xcb_map_window(g_conn, g_win);

    g_eid = xcb_generate_id(g_conn);
    g_se = xcb_register_for_special_xge(g_conn, &xcb_present_id, g_eid, NULL);
    xcb_void_cookie_t ck = xcb_present_select_input_checked(
        g_conn, g_eid, g_win, XCB_PRESENT_EVENT_MASK_IDLE_NOTIFY);
    xcb_generic_error_t* err = xcb_request_check(g_conn, ck);
    if (err || !g_se) {
        free(err);
        if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] present_select_input failed\n");
        return -1;
    }
    return 0;
}

typedef struct {
    int act, tex0, samp, draw_fb, read_fb, rb, arr, vao, prog, vp[4], cm[4];
    int en[5];
} gl_saved;
static const unsigned EN_CAPS[5] = { C_SCISSOR_TEST, C_DEPTH_TEST, C_STENCIL_TEST, C_BLEND, C_CULL_FACE };

/* Preserve caller GL state across internal FBO blit passes */
static void gl_save(gl_saved* st) {
    GL.getIntegerv(C_ACTIVE_TEXTURE, &st->act);
    GL.activeTexture(C_TEXTURE0);
    GL.getIntegerv(C_TEX_BINDING_2D, &st->tex0);
    GL.getIntegerv(C_SAMPLER_BINDING, &st->samp);
    GL.getIntegerv(C_DRAW_FB_BINDING, &st->draw_fb);
    GL.getIntegerv(C_READ_FB_BINDING, &st->read_fb);
    GL.getIntegerv(C_RB_BINDING, &st->rb);
    GL.getIntegerv(C_ARRAY_BUF_BINDING, &st->arr);
    GL.getIntegerv(C_VAO_BINDING, &st->vao);
    GL.getIntegerv(C_CURRENT_PROGRAM, &st->prog);
    GL.getIntegerv(C_VIEWPORT, st->vp);
    GL.getIntegerv(C_COLOR_WRITEMASK, st->cm);
    for (int i = 0; i < 5; i++) st->en[i] = GL.isEnabled(EN_CAPS[i]);
}

static void gl_restore(const gl_saved* st) {
    for (int i = 0; i < 5; i++) { if (st->en[i]) GL.enable(EN_CAPS[i]); else GL.disable(EN_CAPS[i]); }
    GL.colorMask(st->cm[0], st->cm[1], st->cm[2], st->cm[3]);
    GL.viewport(st->vp[0], st->vp[1], st->vp[2], st->vp[3]);
    GL.useProgram(st->prog);
    GL.bindVertexArray(st->vao);
    GL.bindBuffer(C_ARRAY_BUFFER, st->arr);
    GL.bindRenderbuffer(C_RENDERBUFFER, st->rb);
    GL.bindFramebuffer(C_DRAW_FB, st->draw_fb);
    GL.bindFramebuffer(C_READ_FB, st->read_fb);
    GL.activeTexture(C_TEXTURE0);
    GL.bindSampler(0, st->samp);
    GL.bindTexture(C_TEXTURE_2D, st->tex0);
    GL.activeTexture(st->act);
}

static unsigned compile_sh(unsigned type, const char* src) {
    unsigned sh = GL.createShader(type);
    GL.shaderSource(sh, 1, &src, NULL);
    GL.compileShader(sh);
    int ok = 0; GL.getShaderiv(sh, C_COMPILE_STATUS, &ok);
    if (!ok) {
        if (gles_debug_enabled()) {
            char log[512]; GL.getShaderInfoLog(sh, sizeof log, NULL, log);
            fprintf(stderr, "[gles-shim] Shader compilation failed: %s\n", log);
        }
        GL.deleteShader(sh); return 0;
    }
    return sh;
}

/* Fullscreen blit shader flipping Y for X11 top-left coordinates and optional RGB/BGR swizzle */
static unsigned build_blit_program(int swz) {
    static const char* vs =
        "#version 300 es\n"
        "layout(location=0) in vec2 p;\n"
        "void main(){ gl_Position = vec4(p, 0.0, 1.0); }\n";
    char fs[512];
    snprintf(fs, sizeof fs,
        "#version 300 es\n"
        "precision highp float;\n"
        "uniform sampler2D t;\n"
        "out vec4 c;\n"
        "void main(){\n"
        "  ivec2 sz = textureSize(t, 0);\n"
        "  vec4 v = texelFetch(t, ivec2(int(gl_FragCoord.x), sz.y - 1 - int(gl_FragCoord.y)), 0);\n"
        "  c = vec4(v.%s, 1.0);\n"
        "}\n", swz ? "bgr" : "rgb");
    unsigned v = compile_sh(C_VERTEX_SHADER, vs);
    unsigned f = compile_sh(C_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    unsigned p = GL.createProgram();
    GL.attachShader(p, v); GL.attachShader(p, f);
    GL.linkProgram(p);
    GL.deleteShader(v); GL.deleteShader(f);
    int ok = 0; GL.getProgramiv(p, C_LINK_STATUS, &ok);
    if (!ok) {
        if (gles_debug_enabled()) {
            char log[512]; GL.getProgramInfoLog(p, sizeof log, NULL, log);
            fprintf(stderr, "[gles-shim] Program linking failed: %s\n", log);
        }
        GL.deleteProgram(p); return 0;
    }
    return p;
}

static void* alloc_ahb(int fmt, AHBDesc* out) {
    AHBDesc d = { .width = g_w, .height = g_h, .layers = 1, .format = fmt,
                  .usage = AHB_USAGE_GPU_COLOR_OUT | AHB_USAGE_GPU_SAMPLED | AHB_USAGE_CPU_READ_RARELY };
    void* ab = NULL;
    if (ahb_alloc(&d, &ab) || !ab) return NULL;
    memset(out, 0, sizeof *out);
    ahb_desc(ab, out);
    return ab;
}

static int pick_dmabuf_fd(const native_handle_t* nh) {
    for (int i = 0; i < nh->numFds; i++) {
        char link[64], path[256] = {0};
        snprintf(link, sizeof link, "/proc/self/fd/%d", nh->data[i]);
        ssize_t n = readlink(link, path, sizeof path - 1);
        if (n > 0 && strstr(path, "dmabuf")) return nh->data[i];
    }
    return nh->numFds > 1 ? nh->data[1] : -1;
}

static void wsi_teardown(int with_gl) {
    worker_stop();
    if (with_gl && gl_loaded > 0) {
        for (int i = 0; i < NUM_BUF; i++) {
            if (g_slots[i].fbo) GL.deleteFramebuffers(1, &g_slots[i].fbo);
            if (g_slots[i].tex) GL.deleteTextures(1, &g_slots[i].tex);
        }
        if (g_app_fbo) GL.deleteFramebuffers(1, &g_app_fbo);
        if (g_app_tex) GL.deleteTextures(1, &g_app_tex);
        if (g_app_rbo) GL.deleteRenderbuffers(1, &g_app_rbo);
        if (g_prog) GL.deleteProgram(g_prog);
        if (g_vao) GL.deleteVertexArrays(1, &g_vao);
        if (g_vbo) GL.deleteBuffers(1, &g_vbo);
    }
    for (int i = 0; i < NUM_BUF; i++) {
        Slot* sl = &g_slots[i];
        if (sl->image && m_eglDestroyImageKHR) m_eglDestroyImageKHR(g_dpy, sl->image);
        if (sl->pixmap && g_conn) xcb_free_pixmap(g_conn, sl->pixmap);
        if (sl->ab && ahb_release) ahb_release(sl->ab);
        memset(sl, 0, sizeof *sl);
    }
    if (g_se && g_conn) { xcb_unregister_for_special_event(g_conn, g_se); g_se = NULL; }
    if (g_conn) {
        if (g_win) xcb_destroy_window(g_conn, g_win);
        xcb_flush(g_conn);
        xcb_disconnect(g_conn);
        g_conn = NULL; g_win = 0;
    }
    g_app_fbo = g_app_tex = g_app_rbo = g_prog = g_vao = g_vbo = 0;
    g_inited = 0;
}

/* Try Android native buffer import variants first, then Linux dma-buf import */
static void* make_egl_image(void* ab, void* (*get_cb)(void*), int fd, int w, int h,
                            uint32_t stride, int fmt, int verbose) {
    int (*get_err)(void) = (int (*)(void))dlsym(G_mali, "eglGetError");
    if (verbose && gles_debug_enabled()) {
        const char* (*qs)(void*, int) = (const char* (*)(void*, int))dlsym(G_mali, "eglQueryString");
        const char* ex = qs ? qs(g_dpy, 0x3055) : NULL;
        fprintf(stderr, "[gles-shim] EGL ext: native_buffer=%d dma_buf_import=%d\n",
                ex && strstr(ex, "EGL_ANDROID_image_native_buffer") != NULL,
                ex && strstr(ex, "EGL_EXT_image_dma_buf_import") != NULL);
    }
    void* (*to_anwb)(void*) = ahb_lib ? (void* (*)(void*))dlsym(ahb_lib, "AHardwareBuffer_to_ANativeWindowBuffer") : NULL;
    void* cbs[3]; const char* names[3]; int n = 0;
    if (get_cb)  { cbs[n] = get_cb(ab);  names[n++] = "eglGetNativeClientBufferANDROID"; }
    if (to_anwb) { cbs[n] = to_anwb(ab); names[n++] = "AHardwareBuffer_to_ANativeWindowBuffer"; }
    cbs[n] = ab; names[n++] = "raw AHB pointer";

    static const int attr_pres[] = { 0x30D2 /* EGL_IMAGE_PRESERVED_KHR */, 1, 0x3038 };
    static const int attr_none[] = { 0x3038 };
    for (int i = 0; i < n; i++) {
        if (!cbs[i]) continue;
        for (int a = 0; a < 2; a++) {
            void* img = m_eglCreateImageKHR(g_dpy, NULL, 0x3140 /* EGL_NATIVE_BUFFER_ANDROID */, cbs[i],
                                            a ? attr_none : attr_pres);
            if (img) {
                if (verbose && gles_debug_enabled()) {
                    fprintf(stderr, "[gles-shim] EGLImage via native_buffer (%s)\n", names[i]);
                }
                return img;
            }
            if (verbose && gles_debug_enabled()) {
                fprintf(stderr, "[gles-shim] native_buffer (%s, attr=%d) failed: eglError=0x%x\n",
                        names[i], a, get_err ? get_err() : 0);
            }
        }
    }
    int fourcc = (fmt == 5) ? 0x34325241 : 0x34324241;
    int da[] = { 0x3057, w, 0x3056, h, 0x3271, fourcc, 0x3272, fd,
                 0x3273, 0, 0x3274, (int)stride, 0x30D2 /* EGL_IMAGE_PRESERVED_KHR */, 1, 0x3038 };
    void* img = m_eglCreateImageKHR(g_dpy, NULL, 0x3270 /* EGL_LINUX_DMA_BUF_EXT */, NULL, da);
    if (img) {
        if (verbose && gles_debug_enabled()) fprintf(stderr, "[gles-shim] EGLImage via dma_buf_import\n");
        return img;
    }
    if (verbose && gles_debug_enabled()) {
        fprintf(stderr, "[gles-shim] dma_buf_import failed: eglError=0x%x\n", get_err ? get_err() : 0);
    }
    return NULL;
}

/* Allocate offscreen render target, blit shader, and per-slot AHB/DRI3/FBO resources */
static int wsi_build(void) {
    void* (*get_cb)(void*) = real_gpa ? (void* (*)(void*))real_gpa("eglGetNativeClientBufferANDROID") : NULL;
    void (*img_target)(unsigned, void*) = (void (*)(unsigned, void*))glp("glEGLImageTargetTexture2DOES");
    if (!m_eglCreateImageKHR || !img_target) {
        if (gles_debug_enabled()) {
            fprintf(stderr, "[gles-shim] Missing eglCreateImageKHR / glEGLImageTargetTexture2DOES\n");
        }
        return -1;
    }

    GL.genTextures(1, &g_app_tex);
    GL.bindTexture(C_TEXTURE_2D, g_app_tex);
    GL.texImage2D(C_TEXTURE_2D, 0, C_RGBA8, g_w, g_h, 0, C_RGBA, C_UBYTE, NULL);
    GL.texParameteri(C_TEXTURE_2D, C_MIN_FILTER, C_NEAREST);
    GL.texParameteri(C_TEXTURE_2D, C_MAG_FILTER, C_NEAREST);
    GL.texParameteri(C_TEXTURE_2D, C_WRAP_S, C_CLAMP_EDGE);
    GL.texParameteri(C_TEXTURE_2D, C_WRAP_T, C_CLAMP_EDGE);
    GL.genRenderbuffers(1, &g_app_rbo);
    GL.bindRenderbuffer(C_RENDERBUFFER, g_app_rbo);
    GL.renderbufferStorage(C_RENDERBUFFER, C_DEPTH24_STENCIL8, g_w, g_h);
    GL.genFramebuffers(1, &g_app_fbo);
    GL.bindFramebuffer(C_FRAMEBUFFER, g_app_fbo);
    GL.framebufferTexture2D(C_FRAMEBUFFER, C_COLOR_ATT0, C_TEXTURE_2D, g_app_tex, 0);
    GL.framebufferRenderbuffer(C_FRAMEBUFFER, C_DEPTH_STENCIL_ATT, C_RENDERBUFFER, g_app_rbo);
    if (GL.checkFramebufferStatus(C_FRAMEBUFFER) != C_FB_COMPLETE) {
        if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] Application FBO incomplete\n");
        return -1;
    }

    static const float quad[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    GL.genVertexArrays(1, &g_vao);
    GL.bindVertexArray(g_vao);
    GL.genBuffers(1, &g_vbo);
    GL.bindBuffer(C_ARRAY_BUFFER, g_vbo);
    GL.bufferData(C_ARRAY_BUFFER, sizeof quad, quad, C_STATIC_DRAW);
    GL.enableVertexAttribArray(0);
    GL.vertexAttribPointer(0, 2, C_FLOAT, 0, 0, NULL);

    const char* fe = getenv("SHIM_FORMAT");
    int try_fmt[2] = { fe ? atoi(fe) : 5, 1 }; /* 5 = BGRA, 1 = RGBA */
    int nfmt = fe ? 1 : 2;

    for (int i = 0; i < NUM_BUF; i++) {
        Slot* sl = &g_slots[i];
        AHBDesc d;
        if (i == 0) {
            for (int f = 0; f < nfmt && !sl->ab; f++) {
                sl->ab = alloc_ahb(try_fmt[f], &d);
                if (sl->ab) g_fmt = try_fmt[f];
            }
        } else sl->ab = alloc_ahb(g_fmt, &d);
        if (!sl->ab) {
            if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] AHB allocation failed (slot %d)\n", i);
            return -1;
        }
        g_swz = (g_fmt != 5);
        if (i == 0 && gles_debug_enabled()) {
            fprintf(stderr, "[gles-shim] AHB format %d (%s), stride %u px\n",
                    g_fmt, g_swz ? "RGBA + swizzle" : "native BGRA", d.stride);
        }

        const native_handle_t* nh = ahb_handle(sl->ab);
        if (!nh) return -1;
        int fd = pick_dmabuf_fd(nh);
        if (fd < 0) {
            if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] Cannot find dma-buf fd\n");
            return -1;
        }

        uint32_t stride = d.stride * 4;
        uint32_t size = stride * g_h;
        int imported = 0;
        int sockets[2];
        const char* ahb_socket = getenv("SHIM_AHB_SOCKET");
        if (ahb_socket && strcmp(ahb_socket, "1") == 0 && ahb_send_handle &&
            socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0) {
            sl->pixmap = xcb_generate_id(g_conn);
            int32_t buffer_fd = sockets[1];
            xcb_void_cookie_t ck = xcb_dri3_pixmap_from_buffers_checked(
                g_conn, sl->pixmap, g_win, 1, g_w, g_h, stride,
                0, 0, 0, 0, 0, 0, 0, 24, 32, 1255, &buffer_fd);
            xcb_flush(g_conn);
            struct pollfd ready = { .fd = sockets[0], .events = POLLIN };
            int polled;
            do { polled = poll(&ready, 1, 3000); } while (polled < 0 && errno == EINTR);
            uint8_t request = 0;
            int sent = polled == 1 && (ready.revents & POLLIN) &&
                       read(sockets[0], &request, 1) == 1 && request == 1 &&
                       ahb_send_handle(sl->ab, sockets[0]) == 0;
            close(sockets[0]);
            xcb_generic_error_t* err = xcb_request_check(g_conn, ck);
            imported = sent && !err;
            free(err);
        }
        if (!imported) {
            sl->pixmap = xcb_generate_id(g_conn);
            xcb_void_cookie_t ck = xcb_dri3_pixmap_from_buffer_checked(
                g_conn, sl->pixmap, g_win, size, g_w, g_h, (uint16_t)stride, 24, 32, dup(fd));
            xcb_generic_error_t* err = xcb_request_check(g_conn, ck);
            if (err) {
                if (gles_debug_enabled()) {
                    fprintf(stderr, "[gles-shim] DRI3 pixmap_from_buffer rejected (error %d)\n", err->error_code);
                }
                free(err); sl->pixmap = 0; return -1;
            }
        }

        sl->image = make_egl_image(sl->ab, get_cb, fd, g_w, g_h, stride, g_fmt, i == 0);
        if (!sl->image) {
            if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] All EGLImage variants failed\n");
            return -1;
        }

        GL.genTextures(1, &sl->tex);
        GL.bindTexture(C_TEXTURE_2D, sl->tex);
        GL.texParameteri(C_TEXTURE_2D, C_MIN_FILTER, C_NEAREST);
        GL.texParameteri(C_TEXTURE_2D, C_MAG_FILTER, C_NEAREST);
        img_target(C_TEXTURE_2D, sl->image);
        GL.genFramebuffers(1, &sl->fbo);
        GL.bindFramebuffer(C_FRAMEBUFFER, sl->fbo);
        GL.framebufferTexture2D(C_FRAMEBUFFER, C_COLOR_ATT0, C_TEXTURE_2D, sl->tex, 0);
        if (GL.checkFramebufferStatus(C_FRAMEBUFFER) != C_FB_COMPLETE) {
            if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] FBO slot %d incomplete\n", i);
            return -1;
        }
    }

    g_prog = build_blit_program(g_swz);
    return g_prog ? 0 : -1;
}

/* Lazy initialization: returns 1 if zero-copy path is active for the current GLES3 context */
static int ensure_init(void) {
    if (g_inited) return m_eglGetCurrentContext && m_eglGetCurrentContext() == g_ctx;
    if (g_failed) return 0;

    const char* e = getenv("SHIM_DMABUF");
    if (e && !atoi(e)) { g_failed = 1; return 0; }
    if (!G_mali || !m_eglGetCurrentContext || !m_eglGetCurrentDisplay) { g_failed = 1; return 0; }

    void* ctx = m_eglGetCurrentContext();
    if (!ctx) return 0;

    if (gl_load() || ahb_init()) { g_failed = 1; return 0; }
    const char* ver = (const char*)GL.getString(C_VERSION);
    if (!ver || !strstr(ver, "OpenGL ES 3")) {
        if (gles_debug_enabled()) {
            fprintf(stderr, "[gles-shim] Requires GLES3 context (got '%s'), using original path\n", ver ? ver : "?");
        }
        g_failed = 1; return 0;
    }

    const char* sw = getenv("SHIM_W"); if (sw && atoi(sw) > 0) g_w = atoi(sw);
    const char* sh = getenv("SHIM_H"); if (sh && atoi(sh) > 0) g_h = atoi(sh);

    g_dpy = m_eglGetCurrentDisplay();
    g_ctx = ctx;

    if (x_setup()) { wsi_teardown(0); g_failed = 1; return 0; }

    gl_saved st;
    gl_save(&st);
    int r = wsi_build();
    gl_restore(&st);
    if (r) {
        if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] Init failed, using original path\n");
        wsi_teardown(1); g_failed = 1; return 0;
    }

    GL.bindFramebuffer(C_FRAMEBUFFER, g_app_fbo);
    GL.viewport(0, 0, g_w, g_h);
    GL.scissor(0, 0, g_w, g_h);
    if (worker_start()) {
        if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] Failed to start worker thread\n");
        wsi_teardown(1); g_failed = 1; return 0;
    }
    g_inited = 1;
    if (gles_debug_enabled()) {
        fprintf(stderr, "[gles-shim] ZERO-COPY PATH ACTIVE (%dx%d, %d buffers)\n", g_w, g_h, NUM_BUF);
    }
    return 1;
}

/* Composite offscreen FBO into next slot, synchronize GPU work, and enqueue Present */
static void wsi_swap(void) {
    static int mode = -1;
    static void* (*create_sync)(void*, unsigned, const int*);
    if (mode < 0) {
        const char* v = getenv("SHIM_SYNC");
        mode = (v && !strcmp(v, "finish")) ? 1 : (v && !strcmp(v, "flush")) ? 2 :
               (v && !strcmp(v, "implicit")) ? 3 : 0;
        create_sync = (void* (*)(void*, unsigned, const int*))dlsym(G_mali, "eglCreateSyncKHR");
        if ((mode == 0 || mode == 3) && (!create_sync || !dlsym(G_mali, "eglClientWaitSyncKHR"))) mode = 1;
        if (gles_debug_enabled()) {
            fprintf(stderr, "[gles-shim] sync: %s, Present on worker thread\n",
                    mode == 0 ? "EGL fence (full)" : mode == 1 ? "glFinish" : mode == 2 ? "glFlush"
                                     : "ARM implicit_external_sync fence");
        }
    }

    int k = acquire_slot();
    Slot* sl = &g_slots[k];

    gl_saved st;
    gl_save(&st);
    GL.bindFramebuffer(C_DRAW_FB, sl->fbo);
    GL.viewport(0, 0, g_w, g_h);
    for (int i = 0; i < 5; i++) GL.disable(EN_CAPS[i]);
    GL.colorMask(1, 1, 1, 1);
    GL.activeTexture(C_TEXTURE0);
    GL.bindSampler(0, 0);
    GL.bindTexture(C_TEXTURE_2D, g_app_tex);
    GL.useProgram(g_prog);
    GL.bindVertexArray(g_vao);
    GL.drawArrays(C_TRI_STRIP, 0, 4);
    gl_restore(&st);

    void* sync = NULL;
    if (mode == 0 || mode == 3) {
        static const int impl[] = { 0x30F8 /* EGL_SYNC_CONDITION_KHR */, 0x328A /* ..._IMPLICIT_EXTERNAL_ARM */, 0x3038 };
        sync = create_sync(g_dpy, 0x30F9 /* EGL_SYNC_FENCE_KHR */, mode == 3 ? impl : NULL);
        if (!sync && mode == 3) sync = create_sync(g_dpy, 0x30F9, NULL);
        GL.flush();
        if (!sync) GL.finish();
    } else if (mode == 1) GL.finish();
    else GL.flush();

    int dropped = 0;
    pthread_mutex_lock(&g_mu);
    if (g_qcount >= NUM_BUF) dropped = 1;
    else {
        sl->busy = 1;
        int t = (g_qhead + g_qcount) % NUM_BUF;
        g_q[t].slot = k; g_q[t].sync = sync;
        g_qcount++;
        pthread_cond_signal(&g_cv_job);
    }
    pthread_mutex_unlock(&g_mu);
    if (dropped) {
        unsigned (*ds)(void*, void*) = (unsigned (*)(void*, void*))dlsym(G_mali, "eglDestroySyncKHR");
        if (sync && ds) ds(g_dpy, sync);
        return;
    }

    g_current_slot = (k + 1) % NUM_BUF;
}

#ifdef GLX_SHIM_BUILD
void glx_bind_image_texture_hook(unsigned, unsigned, int, unsigned char, int, unsigned, unsigned);
#endif

__attribute__((constructor))
static void gles_shim_init(void) {
    G_mali = mali_sphal_load(MALI_SPHAL_DEFAULT);
    if (!G_mali) return;

#define X(n) p_##n = dlsym(G_mali, #n);
#include "../Include/gles_list.h"
#undef X
#ifdef GLX_SHIM_BUILD
    p_glBindImageTexture = (void*)glx_bind_image_texture_hook;
#endif
    essl_install_hooks();

    *(void**)&real_bind                  = dlsym(G_mali, "glBindFramebuffer");
    *(void**)&real_bind_oes              = dlsym(G_mali, "glBindFramebufferOES");
    *(void**)&real_swap_buffers          = dlsym(G_mali, "eglSwapBuffers");
    *(void**)&real_gpa                   = dlsym(G_mali, "eglGetProcAddress");
    *(void**)&m_eglGetCurrentContext     = dlsym(G_mali, "eglGetCurrentContext");
    *(void**)&m_eglGetCurrentDisplay     = dlsym(G_mali, "eglGetCurrentDisplay");
    *(void**)&m_eglCreateImageKHR        = dlsym(G_mali, "eglCreateImageKHR");
    *(void**)&m_eglDestroyImageKHR       = dlsym(G_mali, "eglDestroyImageKHR");
    *(void**)&real_glGetString           = dlsym(G_mali, "glGetString");
    *(void**)&real_glGetStringi          = dlsym(G_mali, "glGetStringi");
    *(void**)&real_glGetIntegerv         = dlsym(G_mali, "glGetIntegerv");
    *(void**)&real_glGetError            = dlsym(G_mali, "glGetError");
    *(void**)&real_glPixelStorei         = dlsym(G_mali, "glPixelStorei");
    *(void**)&real_glTexImage2D          = dlsym(G_mali, "glTexImage2D");
    *(void**)&real_glTexSubImage2D       = dlsym(G_mali, "glTexSubImage2D");
    *(void**)&real_glCompressedTexImage2D    = dlsym(G_mali, "glCompressedTexImage2D");
    *(void**)&real_glCompressedTexSubImage2D = dlsym(G_mali, "glCompressedTexSubImage2D");
    *(void**)&real_glTexImage3D          = dlsym(G_mali, "glTexImage3D");
    *(void**)&real_glTexSubImage3D       = dlsym(G_mali, "glTexSubImage3D");
    *(void**)&real_glTexStorage2D        = dlsym(G_mali, "glTexStorage2D");
    *(void**)&real_glTexStorage3D        = dlsym(G_mali, "glTexStorage3D");
    *(void**)&real_glRenderbufferStorage = dlsym(G_mali, "glRenderbufferStorage");
    *(void**)&real_glReadPixels          = dlsym(G_mali, "glReadPixels");
    { const char* t = getenv("GLX_LASTFN"); gl_trace_flag = t && atoi(t); gl_crash_install(); }
}

static unsigned own_default_fbo(void) {
    return ensure_init() ? g_app_fbo : 0;
}

static unsigned (*egl_fbo_fn)(void);
static EGLBoolean (*egl_swap_fn)(EGLDisplay, EGLSurface);
static int deleg = -1;

/* Check if an active EGL shim owns default FBO and swap handling */
static int delegated(void) {
    if (deleg > 0) return 1;
    if (g_inited) return 0;
    void* fn = dlsym(RTLD_DEFAULT, "shim_x11_default_fbo");
    if (!fn) {
        /* Probe already-loaded EGL handles without triggering a new dlopen */
        void* h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_NOLOAD);
        if (!h) h = dlopen("libEGL.so", RTLD_NOW | RTLD_NOLOAD);
        if (h) fn = dlsym(h, "shim_x11_default_fbo");
        if (h && fn) {
            *(void**)&egl_fbo_fn = fn;
            *(void**)&egl_swap_fn = dlsym(h, "eglSwapBuffers");
            deleg = 1;
            if (gles_debug_enabled())
                fprintf(stderr, "[gles-shim] EGL shim detected: WSI inside GLES shim disabled\n");
            return 1;
        }
        return 0;
    }
    *(void**)&egl_fbo_fn = fn;
    Dl_info di;
    if (dladdr(fn, &di) && di.dli_fname) {
        void* h = dlopen(di.dli_fname, RTLD_NOW | RTLD_NOLOAD);
        if (h) *(void**)&egl_swap_fn = dlsym(h, "eglSwapBuffers");
    }
    deleg = 1;
    if (gles_debug_enabled())
        fprintf(stderr, "[gles-shim] EGL shim detected: WSI inside GLES shim disabled\n");
    return 1;
}

static unsigned map_fb0(unsigned fb) {
    if (fb) return fb;
    if (delegated()) return egl_fbo_fn();
    return own_default_fbo();
}

EXPORT void glBindFramebuffer(unsigned target, unsigned fb) {
    if (real_bind) real_bind(target, map_fb0(fb));
}

EXPORT void glBindFramebufferOES(unsigned target, unsigned fb) {
    if (real_bind_oes) real_bind_oes(target, map_fb0(fb));
}

EXPORT EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    static int real_too = -1;
    if (real_too < 0) { const char* v = getenv("SHIM_REAL_SWAP"); real_too = v && atoi(v); }

    if (delegated()) {
        static EGLBoolean (*nxt)(EGLDisplay, EGLSurface);
        if (!nxt) {
            nxt = egl_swap_fn;
            if (!nxt || nxt == eglSwapBuffers) *(void**)&nxt = dlsym(RTLD_NEXT, "eglSwapBuffers");
        }
        if (nxt && nxt != eglSwapBuffers) return nxt(dpy, surface);
        return real_swap_buffers ? real_swap_buffers(dpy, surface) : EGL_TRUE;
    }

    int first = !g_inited;
    if (ensure_init()) {
        if (first) {
            real_bind(C_FRAMEBUFFER, g_app_fbo);
        } else {
            wsi_swap();
        }
        if (real_too && real_swap_buffers) return real_swap_buffers(dpy, surface);
        return EGL_TRUE;
    }
    if (real_swap_buffers) return real_swap_buffers(dpy, surface);
    return EGL_TRUE;
}

#ifndef GLX_SHIM_BUILD
/* GL_EXT_texture_norm16 capability probing, extension string injection, and half/float emulation */
#define C_GL_EXTENSIONS       0x1F03
#define C_NUM_EXTENSIONS      0x821D
#define C_RED                 0x1903
#define C_RG                  0x8227
#define C_RGB                 0x1907
#define C_SHORT               0x1402
#define C_USHORT              0x1403
#define C_R16                 0x822A
#define C_RG16                0x822C
#define C_RGB16               0x8054
#define C_RGBA16              0x805B
#define C_R16_SN              0x8F98
#define C_RG16_SN             0x8F99
#define C_RGB16_SN            0x8F9A
#define C_RGBA16_SN           0x8F9B
#define C_R16F                0x822D
#define C_RG16F               0x822F
#define C_RGB16F              0x881B
#define C_RGBA16F             0x881A
#define C_R32F                0x822E
#define C_RG32F               0x8230
#define C_RGB32F              0x8815
#define C_RGBA32F             0x8814
#define C_UNPACK_ROW_LENGTH   0x0CF2
#define C_UNPACK_SKIP_ROWS    0x0CF3
#define C_UNPACK_SKIP_PIXELS  0x0CF4
#define C_UNPACK_ALIGNMENT    0x0CF5
#define C_PIXEL_UNPACK_BUFFER 0x88EF
#define C_PIXEL_PACK_BUFFER   0x88ED
#define C_READ_FB_BINDING_EXT 0x8CAA
#define C_COLOR_ATT0_EXT      0x8CE0
#define C_FB_ATT_OBJ_TYPE     0x8CD0
#define C_FB_ATT_OBJ_NAME     0x8CD1
#define C_TEXTURE_CONST       0x1702
#define C_RENDERBUFFER_CONST  0x8D41
#define C_TEX_INT_FMT         0x1003
#define C_RB_INT_FMT          0x8D42

static const char* NORM16_EXT = "GL_EXT_texture_norm16";
/* Marker listed only when norm16 is EMULATED (R16F/R32F storage), so applications can tell it from native
 * support: emulated targets do not clamp to [0,1] / [-1,1] on write or blend. */
static const char* NORM16_EMU_EXT = "GL_ZENFOX_texture_norm16_emulated";
static const char* EXT_COLOR_BUFFER_FLOAT = "GL_EXT_color_buffer_float";
static const char* EXT_FLOAT_LINEAR = "GL_OES_texture_float_linear";
static const char* EXT_FLOAT_BLEND = "GL_EXT_float_blend";

typedef struct {
    int align, row_len, skip_px, skip_rows;
} unpack_state;

static int has_ext_name(const char* name);

/* Storage format of the emulation. SHIM_NORM16_FMT=half|float forces one; default (auto):
 *   float (R32F/RGBA32F): exact for every 16-bit value; used when the GPU can also filter and blend 32F
 *                         (GL_OES_texture_float_linear + GL_EXT_float_blend).
 *   half  (R16F/RGBA16F): 11-bit precision (UNORM16 values near 1.0 are off by up to 16/65535).
 * Decided once, with a current GL context. */
static int norm16_use_half(void) {
    static int half_mode = -1;
    if (half_mode >= 0) return half_mode;
    const char* f = getenv("SHIM_NORM16_FMT");
    if (f && strcasecmp(f, "float") == 0) return half_mode = 0;
    if (f && strcasecmp(f, "half") == 0)  return half_mode = 1;
    if (!real_glGetStringi || !real_glGetIntegerv) return 1;   /* too early: do not cache */
    return half_mode = (has_ext_name(EXT_FLOAT_LINEAR) && has_ext_name(EXT_FLOAT_BLEND)) ? 0 : 1;
}

static int has_ext_name(const char* name) {
    if (!real_glGetStringi || !real_glGetIntegerv) return 0;
    int n = 0;
    real_glGetIntegerv(C_NUM_EXTENSIONS, &n);
    for (int i = 0; i < n; i++) {
        const char* s = (const char*)real_glGetStringi(C_GL_EXTENSIONS, (unsigned)i);
        if (s && strcmp(s, name) == 0) return 1;
    }
    return 0;
}

static int probe_fmt(unsigned ifmt, unsigned fmt, unsigned type, int renderable) {
    unsigned t = 0, f = 0, err = 0;
    int ok = 0, prev_tex = 0, prev_fb = 0;

    while (real_glGetError()) {}
    real_glGetIntegerv(C_TEX_BINDING_2D, &prev_tex);

    GL.genTextures(1, &t);
    GL.bindTexture(C_TEXTURE_2D, t);
    GL.texImage2D(C_TEXTURE_2D, 0, ifmt, 4, 4, 0, fmt, type, NULL);
    err = real_glGetError();
    ok = (err == 0);

    if (ok && renderable) {
        real_glGetIntegerv(C_DRAW_FB_BINDING, &prev_fb);
        GL.genFramebuffers(1, &f);
        GL.bindFramebuffer(C_DRAW_FB, f);
        GL.framebufferTexture2D(C_DRAW_FB, C_COLOR_ATT0, C_TEXTURE_2D, t, 0);
        err = real_glGetError();
        ok = (err == 0) && (GL.checkFramebufferStatus(C_DRAW_FB) == C_FB_COMPLETE);
        if (!err) err = real_glGetError();
        GL.bindFramebuffer(C_DRAW_FB, prev_fb);
        GL.deleteFramebuffers(1, &f);
    }

    GL.bindTexture(C_TEXTURE_2D, prev_tex);
    GL.deleteTextures(1, &t);
    while (real_glGetError()) {}

    if (!ok && gles_debug_enabled())
        fprintf(stderr, "[gles-shim] norm16 probe failed: ifmt=0x%x err=0x%x\n", ifmt, err);

    return ok;
}

/* State: -1 = uninitialized, 0 = disabled, 1 = native driver support, 2 = emulated (16F or 32F) */
static int norm16_state(void) {
    static int st = -1;
    if (st >= 0) return st;
    if (!real_glGetStringi || !real_glGetIntegerv || !real_glGetError || !real_glGetString) return st = 0;
    if (!m_eglGetCurrentContext || !m_eglGetCurrentContext()) return 0;

    const char* env = getenv("SHIM_NORM16");
    if (env && !atoi(env)) return st = 0;

    const char* ver = (const char*)real_glGetString(C_VERSION);
    if (!ver || !strstr(ver, "OpenGL ES 3")) return st = 0;

    if (has_ext_name(NORM16_EXT)) return st = 0;

    /* Emulation requires GL_EXT_color_buffer_float for renderable norm16 targets */
    if (!has_ext_name(EXT_COLOR_BUFFER_FLOAT)) {
        if (gles_debug_enabled())
            fprintf(stderr, "[gles-shim] EXT_texture_norm16 skipped: missing %s\n", EXT_COLOR_BUFFER_FLOAT);
        return st = 0;
    }

    (void)norm16_use_half();   /* decide the storage format now, while the context is current */

    if (env && atoi(env) == 2) {
        if (gles_debug_enabled())
            fprintf(stderr, "[gles-shim] EXT_texture_norm16 FORCED (%s emulation)\n",
                    norm16_use_half() ? "R16F/RGBA16F" : "R32F/RGBA32F");
        return st = 2;
    }

    if (gl_load()) return st = 0;
    int ok =
        probe_fmt(C_R16,       C_RED,  C_USHORT, 1) &&
        probe_fmt(C_RG16,      C_RG,   C_USHORT, 1) &&
        probe_fmt(C_RGBA16,    C_RGBA, C_USHORT, 1) &&
        probe_fmt(C_RGB16,     C_RGB,  C_USHORT, 0) &&
        probe_fmt(C_R16_SN,    C_RED,  C_SHORT,  0) &&
        probe_fmt(C_RG16_SN,   C_RG,   C_SHORT,  0) &&
        probe_fmt(C_RGB16_SN,  C_RGB,  C_SHORT,  0) &&
        probe_fmt(C_RGBA16_SN, C_RGBA, C_SHORT,  0);
    if (ok) {
        if (gles_debug_enabled())
            fprintf(stderr, "[gles-shim] EXT_texture_norm16 ADVERTISED (probed ok)\n");
        return st = 1;
    }

    unsigned emu_color = norm16_use_half() ? C_R16F       : C_R32F;
    unsigned emu_rgba  = norm16_use_half() ? C_RGBA16F    : C_RGBA32F;
    unsigned emu_type  = norm16_use_half() ? C_HALF_FLOAT : C_FLOAT;
    int emu_ok = probe_fmt(emu_color, C_RED,  emu_type, 1) &&
                 probe_fmt(emu_rgba,  C_RGBA, emu_type, 1);

    if (gles_debug_enabled()) {
        fprintf(stderr, "[gles-shim] norm16 emulation probe (%s): %s\n",
                norm16_use_half() ? "half/16F" : "float/32F",
                emu_ok ? "PASS" : "FAIL");
    }
    if (!emu_ok) {
        if (gles_debug_enabled())
            fprintf(stderr, "[gles-shim] EXT_texture_norm16 emulation failed, disabling extension\n");
        return st = 0;
    }

    if (gles_debug_enabled())
        fprintf(stderr, "[gles-shim] EXT_texture_norm16 not native, enabling %s emulation\n",
                norm16_use_half() ? "R16F/RGBA16F" : "R32F/RGBA32F");
    return st = 2;
}

static inline int norm16_needed(void)   { return norm16_state() > 0; }
static inline int norm16_emulated(void) { return norm16_state() == 2; }

static unsigned emu_ifmt(unsigned f) {
    int use_half = norm16_use_half();
    switch (f) {
        case C_R16:    case C_R16_SN:    return use_half ? C_R16F    : C_R32F;
        case C_RG16:   case C_RG16_SN:   return use_half ? C_RG16F   : C_RG32F;
        case C_RGB16:  case C_RGB16_SN:  return use_half ? C_RGB16F  : C_RGB32F;
        case C_RGBA16: case C_RGBA16_SN: return use_half ? C_RGBA16F : C_RGBA32F;
    }
    return 0;
}

static uint16_t float_to_half_bits(float val) {
    uint32_t bits = 0;
    memcpy(&bits, &val, sizeof bits);
    uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t exp = (int32_t)((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;

    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant |= 0x00800000u;
        int32_t rshift = 14 - exp;
        uint32_t h = mant >> rshift;
        uint32_t rem = mant & ((1u << rshift) - 1u);
        uint32_t half_way = 1u << (rshift - 1);
        if (rem > half_way || (rem == half_way && (h & 1u))) h++;
        return (uint16_t)(sign | h);
    }
    if (exp >= 31) {
        return (uint16_t)(sign | 0x7C00u);
    }
    uint32_t h = ((uint32_t)exp << 10) | (mant >> 13);
    if ((mant & 0x00001FFFu) > 0x00001000u || ((mant & 0x00001FFFu) == 0x00001000u && (h & 1u))) {
        h++;
    }
    return (uint16_t)(sign | h);
}

__attribute__((unused)) static float half_to_float_bits(uint16_t h) {
    uint32_t sign = ((uint32_t)(h & 0x8000u)) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;

    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            exp = 1;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                exp--;
            }
            mant &= 0x03FFu;
            bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    }
    float out = 0.0f;
    memcpy(&out, &bits, sizeof out);
    return out;
}

static int fmt_channels(unsigned fmt) {
    switch (fmt) {
        case C_RED:  return 1;
        case C_RG:   return 2;
        case C_RGB:  return 3;
        case C_RGBA: return 4;
    }
    return 4;
}

static float sample_norm16_val(const unsigned char* p, unsigned type) {
    if (type == C_USHORT) {
        uint16_t u = 0;
        memcpy(&u, p, sizeof u);
        return (float)u / 65535.0f;
    }
    int16_t s = 0;
    memcpy(&s, p, sizeof s);
    float v = (float)s / 32767.0f;
    return v < -1.0f ? -1.0f : v;
}

/* Convert 2D or 3D norm16 pixel data respecting UNPACK_* parameters; returns NULL if PBO is bound */
static void* convert_unpack_pixels(const void* src, int w, int h, int d,
                                  unsigned fmt, unsigned type, unsigned* out_type,
                                  unpack_state* saved_st) {
    int pbo = 0;
    real_glGetIntegerv(C_PIXEL_UNPACK_BUFFER, &pbo);
    if (pbo) {
        if (gles_debug_enabled())
            fprintf(stderr, "[gles-shim] norm16 PBO active (id=%d), skipping CPU conversion\n", pbo);
        return NULL;
    }

    int al = 4, rl = 0, sp = 0, sr = 0;
    real_glGetIntegerv(C_UNPACK_ALIGNMENT, &al);
    real_glGetIntegerv(C_UNPACK_ROW_LENGTH, &rl);
    real_glGetIntegerv(C_UNPACK_SKIP_PIXELS, &sp);
    real_glGetIntegerv(C_UNPACK_SKIP_ROWS, &sr);
    if (al <= 0) al = 4;

    if (saved_st) {
        saved_st->align = al;
        saved_st->row_len = rl;
        saved_st->skip_px = sp;
        saved_st->skip_rows = sr;
    }

    if (!src || w <= 0 || h <= 0 || d <= 0) return NULL;

    int ch = fmt_channels(fmt);
    size_t elem_sz = 2;
    size_t row_px = (size_t)(rl > 0 ? rl : w);
    size_t row_bytes = (row_px * (size_t)ch * elem_sz + (size_t)al - 1u) / (size_t)al * (size_t)al;
    /* base already skips sr rows, so each 2D slice is row_bytes * h */
    size_t slice_bytes = row_bytes * (size_t)h;
    const unsigned char* base = (const unsigned char*)src + (size_t)sr * row_bytes + (size_t)sp * (size_t)ch * elem_sz;

    size_t total_elems = (size_t)w * (size_t)h * (size_t)d * (size_t)ch;
    int use_half = norm16_use_half();

    if (use_half) {
        uint16_t* out = malloc(total_elems * sizeof(uint16_t));
        if (!out) return NULL;
        for (int z = 0; z < d; z++) {
            const unsigned char* z_ptr = base + (size_t)z * slice_bytes;
            for (int y = 0; y < h; y++) {
                const unsigned char* r_ptr = z_ptr + (size_t)y * row_bytes;
                for (int x = 0; x < w * ch; x++) {
                    float f = sample_norm16_val(r_ptr + (size_t)x * elem_sz, type);
                    out[((size_t)z * (size_t)h + (size_t)y) * (size_t)w * (size_t)ch + (size_t)x] =
                        float_to_half_bits(f);
                }
            }
        }
        *out_type = C_HALF_FLOAT;
        return out;
    }

    float* out = malloc(total_elems * sizeof(float));
    if (!out) return NULL;
    for (int z = 0; z < d; z++) {
        const unsigned char* z_ptr = base + (size_t)z * slice_bytes;
        for (int y = 0; y < h; y++) {
            const unsigned char* r_ptr = z_ptr + (size_t)y * row_bytes;
            for (int x = 0; x < w * ch; x++) {
                out[((size_t)z * (size_t)h + (size_t)y) * (size_t)w * (size_t)ch + (size_t)x] =
                    sample_norm16_val(r_ptr + (size_t)x * elem_sz, type);
            }
        }
    }
    *out_type = C_FLOAT;
    return out;
}

static void set_tight_unpack(void) {
    if (!real_glPixelStorei) return;
    real_glPixelStorei(C_UNPACK_ROW_LENGTH, 0);
    real_glPixelStorei(C_UNPACK_SKIP_PIXELS, 0);
    real_glPixelStorei(C_UNPACK_SKIP_ROWS, 0);
    real_glPixelStorei(C_UNPACK_ALIGNMENT, 4);
}

static void restore_unpack(const unpack_state* st) {
    if (!real_glPixelStorei || !st) return;
    real_glPixelStorei(C_UNPACK_ROW_LENGTH, st->row_len);
    real_glPixelStorei(C_UNPACK_SKIP_PIXELS, st->skip_px);
    real_glPixelStorei(C_UNPACK_SKIP_ROWS, st->skip_rows);
    real_glPixelStorei(C_UNPACK_ALIGNMENT, st->align);
}

/* ---- BCn emulation: BC1-BC5 / BC7 -> ASTC 4x4, transcoded on the GPU (shim_bcn.cpp) ------------
 * Env: SHIM_BCN=0 disables it; SHIM_BCN_BPTC=0 hides BC7 / GL_EXT_texture_compression_bptc.
 * Needs GLES >= 3.1 (compute) and GL_KHR_texture_compression_astc_ldr. Skipped if the driver
 * already exposes S3TC. 0 = off, 1 = active; undecided (no context yet) is not cached. */
#define C_NUM_COMPRESSED_FMTS 0x86A2
#define C_COMPRESSED_FMTS     0x86A3

static int bcn_state(void) {
    static int st = -1;
    if (st >= 0) return st;
    if (!real_glGetStringi || !real_glGetIntegerv || !real_glGetString) return 0;
    if (!m_eglGetCurrentContext || !m_eglGetCurrentContext()) return 0;   /* too early: do not cache */

    const char* env = getenv("SHIM_BCN");
    if (env && env[0] == '0') return st = 0;

    int maj = 0, min = 0;
    const char* ver = (const char*)real_glGetString(C_VERSION);
    const char* p = ver ? strstr(ver, "OpenGL ES ") : NULL;
    if (!p || sscanf(p + 10, "%d.%d", &maj, &min) != 2 || maj * 10 + min < 31) return st = 0;
    if (!has_ext_name("GL_KHR_texture_compression_astc_ldr")) return st = 0;
    if (has_ext_name("GL_EXT_texture_compression_s3tc")) return st = 0;   /* native support */

    if (bcn_init(glp) != 0) return st = 0;
    if (gles_debug_enabled()) fprintf(stderr, "[gles-shim] BCn -> ASTC transcoding enabled\n");
    return st = 1;
}
static int bcn_active(void) { return bcn_state() == 1; }

static unsigned remap_norm16_ifmt(unsigned f);

/* GL_OES_texture_view / GL_EXT_texture_view emulation (compiled into this libGLESv2 shim). */
/* GL_OES_texture_float_linear emulation hooks, defined in zf_flin.inc */
static int  zf_fl_param(unsigned tgt, unsigned pn, int v);
static void zf_fl_bind(void);
static void zf_fl_delete(int n, const unsigned *names);
static void zf_fl_format(unsigned tgt, unsigned ifmt);
#include "shim_texture_view.inc"

static unsigned remap_norm16_ifmt(unsigned f) {
    unsigned e = emu_ifmt(f);
    return (e && norm16_emulated()) ? e : f;
}

EXPORT void glTexStorage2D(unsigned tgt, int levels, unsigned ifmt, int w, int h) {
    if (real_glTexStorage2D) {
        unsigned bc_ifmt = ifmt;
        if (bcn_active() && bcn_supported_ifmt(ifmt)) ifmt = bcn_astc_ifmt(ifmt);   /* BC -> ASTC 4x4 */
        real_glTexStorage2D(tgt, levels, remap_norm16_ifmt(ifmt), w, h);
        if (ifmt != bc_ifmt) bcn_apply_swizzle(tgt, bc_ifmt);
        tv_after_storage(tgt, ifmt, levels, w, h, 1);
        zf_fl_format(tgt, bc_ifmt);
    }
}

EXPORT void glTexStorage3D(unsigned tgt, int levels, unsigned ifmt, int w, int h, int d) {
    if (real_glTexStorage3D) {
        real_glTexStorage3D(tgt, levels, remap_norm16_ifmt(ifmt), w, h, d);
        tv_after_storage(tgt, ifmt, levels, w, h, d);
    }
}

EXPORT void glRenderbufferStorage(unsigned tgt, unsigned ifmt, int w, int h) {
    if (real_glRenderbufferStorage) real_glRenderbufferStorage(tgt, remap_norm16_ifmt(ifmt), w, h);
}

EXPORT void glTexImage2D(unsigned tgt, int lvl, int ifmt, int w, int h,
                         int b, unsigned fmt, unsigned type, const void* px) {
    if (!real_glTexImage2D) return;
    if (lvl == 0) zf_fl_format(tgt, (unsigned)ifmt);
    unsigned e = emu_ifmt((unsigned)ifmt);
    if (e && norm16_emulated()) {
        int pbo = 0;
        real_glGetIntegerv(C_PIXEL_UNPACK_BUFFER, &pbo);
        if (pbo) {
            if (gles_debug_enabled())
                fprintf(stderr, "[gles-shim] glTexImage2D norm16 with PBO (id=%d) passed with NULL data\n", pbo);
            real_glTexImage2D(tgt, lvl, (int)e, w, h, b, fmt, norm16_use_half() ? C_HALF_FLOAT : C_FLOAT, NULL);
            return;
        }
        unpack_state st = { 4, 0, 0, 0 };
        unsigned out_type = C_FLOAT;
        void* conv = px ? convert_unpack_pixels(px, w, h, 1, fmt, type, &out_type, &st) : NULL;
        /* Only touch UNPACK_* state when a converted buffer was actually produced */
        if (conv) set_tight_unpack();
        real_glTexImage2D(tgt, lvl, (int)e, w, h, b, fmt, conv ? out_type : C_FLOAT, conv);
        if (conv) restore_unpack(&st);
        free(conv);
        return;
    }
    real_glTexImage2D(tgt, lvl, ifmt, w, h, b, fmt, type, px);
}

EXPORT void glTexSubImage2D(unsigned tgt, int lvl, int xoff, int yoff, int w, int h,
                            unsigned fmt, unsigned type, const void* px) {
    if (!real_glTexSubImage2D) return;
    tv_map_write(tgt, &lvl, NULL);
    if ((type == C_USHORT || type == C_SHORT) &&
        (fmt == C_RED || fmt == C_RG || fmt == C_RGB || fmt == C_RGBA) &&
        norm16_emulated()) {
        int pbo = 0;
        real_glGetIntegerv(C_PIXEL_UNPACK_BUFFER, &pbo);
        if (pbo) {
            if (gles_debug_enabled())
                fprintf(stderr, "[gles-shim] glTexSubImage2D norm16 with PBO (id=%d) skipped\n", pbo);
            return;
        }
        unpack_state st = { 4, 0, 0, 0 };
        unsigned out_type = C_FLOAT;
        void* conv = px ? convert_unpack_pixels(px, w, h, 1, fmt, type, &out_type, &st) : NULL;
        if (conv) set_tight_unpack();
        real_glTexSubImage2D(tgt, lvl, xoff, yoff, w, h, fmt, conv ? out_type : C_FLOAT, conv);
        if (conv) restore_unpack(&st);
        free(conv);
        return;
    }
    real_glTexSubImage2D(tgt, lvl, xoff, yoff, w, h, fmt, type, px);
}

EXPORT void glCompressedTexImage2D(unsigned tgt, int lvl, unsigned ifmt, int w, int h, int b,
                                   int size, const void* data) {
    if (bcn_active() && bcn_supported_ifmt(ifmt)) {
        tv_map_write(tgt, &lvl, NULL);
        if (bcn_compressed_tex_image2d(tgt, lvl, ifmt, w, h, b, size, data)) return;
    }
    if (real_glCompressedTexImage2D) real_glCompressedTexImage2D(tgt, lvl, ifmt, w, h, b, size, data);
}

EXPORT void glCompressedTexSubImage2D(unsigned tgt, int lvl, int x, int y, int w, int h,
                                      unsigned ifmt, int size, const void* data) {
    if (bcn_active() && bcn_supported_ifmt(ifmt)) {
        tv_map_write(tgt, &lvl, NULL);
        if (bcn_compressed_tex_subimage2d(tgt, lvl, x, y, w, h, ifmt, size, data)) return;
    }
    if (real_glCompressedTexSubImage2D) real_glCompressedTexSubImage2D(tgt, lvl, x, y, w, h, ifmt, size, data);
}

EXPORT void glTexImage3D(unsigned tgt, int lvl, int ifmt, int w, int h, int d,
                         int b, unsigned fmt, unsigned type, const void* px) {
    if (!real_glTexImage3D) return;
    unsigned e = emu_ifmt((unsigned)ifmt);
    if (e && norm16_emulated()) {
        int pbo = 0;
        real_glGetIntegerv(C_PIXEL_UNPACK_BUFFER, &pbo);
        if (pbo) {
            if (gles_debug_enabled())
                fprintf(stderr, "[gles-shim] glTexImage3D norm16 with PBO (id=%d) passed with NULL data\n", pbo);
            real_glTexImage3D(tgt, lvl, (int)e, w, h, d, b, fmt, norm16_use_half() ? C_HALF_FLOAT : C_FLOAT, NULL);
            return;
        }
        unpack_state st = { 4, 0, 0, 0 };
        unsigned out_type = C_FLOAT;
        void* conv = px ? convert_unpack_pixels(px, w, h, d, fmt, type, &out_type, &st) : NULL;
        if (conv) set_tight_unpack();
        real_glTexImage3D(tgt, lvl, (int)e, w, h, d, b, fmt, conv ? out_type : C_FLOAT, conv);
        if (conv) restore_unpack(&st);
        free(conv);
        return;
    }
    real_glTexImage3D(tgt, lvl, ifmt, w, h, d, b, fmt, type, px);
}

EXPORT void glTexSubImage3D(unsigned tgt, int lvl, int xoff, int yoff, int zoff,
                            int w, int h, int d, unsigned fmt, unsigned type, const void* px) {
    if (!real_glTexSubImage3D) return;
    tv_map_write(tgt, &lvl, &zoff);
    if ((type == C_USHORT || type == C_SHORT) &&
        (fmt == C_RED || fmt == C_RG || fmt == C_RGB || fmt == C_RGBA) &&
        norm16_emulated()) {
        int pbo = 0;
        real_glGetIntegerv(C_PIXEL_UNPACK_BUFFER, &pbo);
        if (pbo) {
            if (gles_debug_enabled())
                fprintf(stderr, "[gles-shim] glTexSubImage3D norm16 with PBO (id=%d) skipped\n", pbo);
            return;
        }
        unpack_state st = { 4, 0, 0, 0 };
        unsigned out_type = C_FLOAT;
        void* conv = px ? convert_unpack_pixels(px, w, h, d, fmt, type, &out_type, &st) : NULL;
        if (conv) set_tight_unpack();
        real_glTexSubImage3D(tgt, lvl, xoff, yoff, zoff, w, h, d, fmt, conv ? out_type : C_FLOAT, conv);
        if (conv) restore_unpack(&st);
        free(conv);
        return;
    }
    real_glTexSubImage3D(tgt, lvl, xoff, yoff, zoff, w, h, d, fmt, type, px);
}

/* Check whether current read framebuffer color attachment 0 uses a half/float internal format */
static int read_fb_is_fp(void) {
    typedef void (*PFN_GET_FB_ATT_IV)(unsigned, unsigned, unsigned, int*);
    typedef void (*PFN_GET_TEX_LVL_IV)(unsigned, int, unsigned, int*);
    typedef void (*PFN_GET_RB_IV)(unsigned, unsigned, int*);
    static PFN_GET_FB_ATT_IV p_get_fb_att = NULL;
    static PFN_GET_TEX_LVL_IV p_get_tex_lvl = NULL;
    static PFN_GET_RB_IV p_get_rb = NULL;
    if (!p_get_fb_att) p_get_fb_att = (PFN_GET_FB_ATT_IV)glp("glGetFramebufferAttachmentParameteriv");
    if (!p_get_tex_lvl) p_get_tex_lvl = (PFN_GET_TEX_LVL_IV)glp("glGetTexLevelParameteriv");
    if (!p_get_rb) p_get_rb = (PFN_GET_RB_IV)glp("glGetRenderbufferParameteriv");
    if (!p_get_fb_att) return 0;

    int fb = 0;
    real_glGetIntegerv(C_READ_FB_BINDING_EXT, &fb);
    if (fb == 0) return 0; /* Default framebuffer is not a float/half emulated FBO */

    int obj_type = 0, obj_name = 0, ifmt = 0;
    p_get_fb_att(C_READ_FB, C_COLOR_ATT0_EXT, C_FB_ATT_OBJ_TYPE, &obj_type);
    p_get_fb_att(C_READ_FB, C_COLOR_ATT0_EXT, C_FB_ATT_OBJ_NAME, &obj_name);

    if (obj_type == C_TEXTURE_CONST && obj_name > 0 && p_get_tex_lvl) {
        int prev_tex = 0;
        real_glGetIntegerv(C_TEX_BINDING_2D, &prev_tex);
        GL.bindTexture(C_TEXTURE_2D, (unsigned)obj_name);
        p_get_tex_lvl(C_TEXTURE_2D, 0, C_TEX_INT_FMT, &ifmt);
        GL.bindTexture(C_TEXTURE_2D, prev_tex);
    } else if (obj_type == C_RENDERBUFFER_CONST && obj_name > 0 && p_get_rb) {
        int prev_rb = 0;
        real_glGetIntegerv(C_RB_BINDING, &prev_rb);
        GL.bindRenderbuffer(C_RENDERBUFFER, (unsigned)obj_name);
        p_get_rb(C_RENDERBUFFER, C_RB_INT_FMT, &ifmt);
        GL.bindRenderbuffer(C_RENDERBUFFER, prev_rb);
    }

    return (ifmt == (int)C_R16F || ifmt == (int)C_RG16F || ifmt == (int)C_RGB16F || ifmt == (int)C_RGBA16F ||
            ifmt == (int)C_R32F || ifmt == (int)C_RG32F || ifmt == (int)C_RGB32F || ifmt == (int)C_RGBA32F);
}

EXPORT void glReadPixels(int x, int y, int w, int h, unsigned fmt, unsigned type, void* data) {
    if (!real_glReadPixels) return;
    if ((type == C_USHORT || type == C_SHORT) && norm16_emulated() && data && w > 0 && h > 0) {
        int pbo = 0;
        real_glGetIntegerv(C_PIXEL_PACK_BUFFER, &pbo);
        if (!pbo && read_fb_is_fp()) {
            int ch = fmt_channels(fmt);
            size_t count = (size_t)w * (size_t)h * (size_t)ch;
            float* tmp = malloc(count * sizeof(float));
            if (tmp) {
                real_glReadPixels(x, y, w, h, fmt, C_FLOAT, tmp);
                if (type == C_USHORT) {
                    uint16_t* dst = (uint16_t*)data;
                    for (size_t i = 0; i < count; i++) {
                        float v = tmp[i];
                        if (v <= 0.0f) dst[i] = 0;
                        else if (v >= 1.0f) dst[i] = 65535;
                        else dst[i] = (uint16_t)(v * 65535.0f + 0.5f);
                    }
                } else {
                    int16_t* dst = (int16_t*)data;
                    for (size_t i = 0; i < count; i++) {
                        float v = tmp[i];
                        if (v <= -1.0f) dst[i] = -32767;
                        else if (v >= 1.0f) dst[i] = 32767;
                        else dst[i] = (int16_t)(v * 32767.0f + (v >= 0.0f ? 0.5f : -0.5f));
                    }
                }
                free(tmp);
                return;
            }
        }
    }
    real_glReadPixels(x, y, w, h, fmt, type, data);
}

static int tv_advertise_exts(void) {
    if (!tv_ready()) return 0;
    return real_glCopyImageSubData && real_glCopyImageSubData != tv_no_copy;
}

#include "zf_blend.inc"
#include "zf_glue.inc"

EXPORT const unsigned char* glGetString(unsigned name) {
    if (!real_glGetString) return NULL;
  if (name == C_GL_EXTENSIONS && gles_debug_enabled()) {
#define T(x) do { long a = now_ms(); (void)(x); \
    fprintf(stderr, "[t] %s: %ld ms\n", #x, now_ms() - a); } while (0)
    T(norm16_needed());
    T(tv_advertise_exts());
    T(bcn_active());
    T(zf_count());
    T(zf_count()); 
#undef T
  }
    if (name == C_GL_EXTENSIONS && (norm16_needed() || tv_advertise_exts() || bcn_active() || zf_count())) {
        static char* buf;
        if (!buf) {
            const char* base = (const char*)real_glGetString(name);
            int n16 = norm16_needed();
            const char* marker = (n16 && norm16_emulated()) ? NORM16_EMU_EXT : NULL;
            int tv = tv_advertise_exts();
            size_t len = (base ? strlen(base) : 0) + 1;
            if (n16) len += 1 + strlen(NORM16_EXT);
            if (marker) len += 1 + strlen(marker);
            for (int i = 0; i < TV_NEXTS; i++)
                if (tv) len += 1 + strlen(TV_EXTS[i]);
            int bcn = bcn_active();
            if (bcn) for (int i = 0; i < bcn_ext_count(); i++) len += 1 + strlen(bcn_ext_name(i));
            const int nzf = zf_count();
for (int i = 0; i < nzf; i++) len += 1 + strlen(zf_name(i));
            buf = malloc(len);
            if (!buf) return real_glGetString(name);
            buf[0] = '\0';
            if (base && *base) strcpy(buf, base);
            if (n16) { strcat(buf, base && *base ? " " : ""); strcat(buf, NORM16_EXT); }
            if (marker) { strcat(buf, " "); strcat(buf, marker); }
            if (tv) for (int i = 0; i < TV_NEXTS; i++) { strcat(buf, " "); strcat(buf, TV_EXTS[i]); }
            if (bcn) for (int i = 0; i < bcn_ext_count(); i++) { strcat(buf, " "); strcat(buf, bcn_ext_name(i)); }
            for (int i = 0; i < zf_count(); i++) { strcat(buf, " "); strcat(buf, zf_name(i)); }
          for (int i = 0; i < nzf; i++) { strcat(buf, " "); strcat(buf, zf_name(i)); }
        }
        return (const unsigned char*)buf;
    }
    return real_glGetString(name);
}

EXPORT const unsigned char* glGetStringi(unsigned name, unsigned idx) {
    if (!real_glGetStringi) return NULL;
    if (name == C_GL_EXTENSIONS) {
        int n = 0; real_glGetIntegerv(C_NUM_EXTENSIONS, &n);
        unsigned pos = (unsigned)n;
        if (norm16_needed()) {
            if (idx == pos) return (const unsigned char*)NORM16_EXT;
            pos++;
            if (norm16_emulated()) {
                if (idx == pos) return (const unsigned char*)NORM16_EMU_EXT;
                pos++;
            }
        }
        if (tv_advertise_exts()) {
            if (idx >= pos && idx < pos + TV_NEXTS) return (const unsigned char*)TV_EXTS[idx - pos];
            pos += TV_NEXTS;
        }
        if (bcn_active()) {
            if (idx >= pos && idx < pos + (unsigned)bcn_ext_count())
                return (const unsigned char*)bcn_ext_name((int)(idx - pos));
            pos += (unsigned)bcn_ext_count();
        }
        if (idx >= pos && idx < pos + (unsigned)zf_count())
            return (const unsigned char*)zf_name((int)(idx - pos));
    }
    return real_glGetStringi(name, idx);
}

#include "../Include/shim_timer.inc"

EXPORT void glGetIntegerv(unsigned pname, int* v) {
    if (!real_glGetIntegerv) return;
    if (pname == 0x88FC /* MAX_DUAL_SOURCE_DRAW_BUFFERS */ && v && zf_blend_ok()) { *v = 1; return; }
    if (v && zf_get(pname, v)) return;
    real_glGetIntegerv(pname, v);
    if (pname == C_NUM_EXTENSIONS && v) {
        if (norm16_needed()) *v += norm16_emulated() ? 2 : 1;
        if (tv_advertise_exts()) *v += TV_NEXTS;
        if (bcn_active()) *v += bcn_ext_count();
        *v += zf_count();
    } else if (pname == C_NUM_COMPRESSED_FMTS && v && bcn_active()) {
        *v += bcn_formats(NULL, 0);
    } else if (pname == C_COMPRESSED_FMTS && v && bcn_active()) {
        int n = 0;
        real_glGetIntegerv(C_NUM_COMPRESSED_FMTS, &n);      /* driver's own formats are already in v[0..n) */
        bcn_formats((unsigned*)v + n, 64);
    }
}

/* Lets egl_x11_shim.c's eglGetProcAddress return THESE wrappers (extension strings + norm16 emulation)
 * instead of the raw driver entry points. Exporting a dedicated symbol also proves the loaded libGLESv2
 * is this shim and not some unrelated libGLESv2. */
EXPORT void* shim_gles_get_hook(const char* name) {
    static const struct { const char* n; void* f; } hooks[] = {
        { "glGetString",           (void*)glGetString },
        { "glGetStringi",          (void*)glGetStringi },
        { "glGetIntegerv",         (void*)glGetIntegerv },
        { "glGenTextures",         (void*)glGenTextures },
        { "glDeleteTextures",      (void*)glDeleteTextures },
        { "glBindTexture",         (void*)glBindTexture },
        { "glActiveTexture",       (void*)glActiveTexture },
        { "glTexParameteri",       (void*)glTexParameteri },
        { "glTexParameterf",       (void*)glTexParameterf },
        { "glGetTexParameteriv",   (void*)glGetTexParameteriv },
        { "glFramebufferTexture2D", (void*)glFramebufferTexture2D },
        { "glFramebufferTextureLayer", (void*)glFramebufferTextureLayer },
        { "glBindImageTexture",    (void*)glBindImageTexture },
        { "glGetError",            (void*)glGetError },
        { "glTexImage2D",          (void*)glTexImage2D },
        { "glTexSubImage2D",       (void*)glTexSubImage2D },
        { "glCompressedTexImage2D",    (void*)glCompressedTexImage2D },
        { "glCompressedTexSubImage2D", (void*)glCompressedTexSubImage2D },
        { "glTexImage3D",          (void*)glTexImage3D },
        { "glTexSubImage3D",       (void*)glTexSubImage3D },
        { "glTexStorage2D",        (void*)glTexStorage2D },
        { "glTexStorage2DEXT",     (void*)glTexStorage2D },
        { "glTexStorage3D",        (void*)glTexStorage3D },
        { "glTexStorage3DEXT",     (void*)glTexStorage3D },
        { "glRenderbufferStorage", (void*)glRenderbufferStorage },
        { "glReadPixels",          (void*)glReadPixels },
        { "glQueryCounterEXT", (void*)glQueryCounterEXT },
        { "glGetQueryObjectuiv", (void*)glGetQueryObjectuiv },
        { "glGetQueryObjectuivEXT", (void*)glGetQueryObjectuivEXT },
        { "glGetQueryObjectivEXT", (void*)glGetQueryObjectivEXT },
        { "glGetQueryObjecti64vEXT", (void*)glGetQueryObjecti64vEXT },
        { "glGetQueryObjectui64vEXT", (void*)glGetQueryObjectui64vEXT },
        { "glDeleteQueries", (void*)glDeleteQueries },
        { "glDeleteQueriesEXT", (void*)glDeleteQueriesEXT },
        { "glGetInteger64v", (void*)glGetInteger64v },
        { "glGetInteger64vEXT",    (void*)glGetInteger64v },
        { "glTextureViewOES",      (void*)glTextureViewOES },
        { "glTextureViewEXT",      (void*)glTextureViewEXT },
    };
    if (!name) return NULL;
    for (unsigned i = 0; i < sizeof hooks / sizeof hooks[0]; i++)
        if (!strcmp(name, hooks[i].n)) return hooks[i].f;
    return zf_hook(name);
}
#endif /* GLX_SHIM_BUILD */
