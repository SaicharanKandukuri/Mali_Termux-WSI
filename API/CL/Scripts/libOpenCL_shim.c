/*
 * libOpenCL_shim.c - libOpenCL.so.1 for Mali: AArch64 trampolines to cl* in libGLES_mali.so (SPHAL).
 * Regular OpenCL apps (clinfo, pyopencl, ffmpeg...) see the driver without an ICD loader.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mali_sphal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dlfcn.h>

#if !defined(__aarch64__) && !defined(CL_SHIM_ANY_ARCH)
#error "Trampolines are written for AArch64"
#endif

#define EXPORT __attribute__((visibility("default")))
#define HIDDEN __attribute__((visibility("hidden")))

#define X(n) HIDDEN void* p_##n;
#include "../Include/cl_list.h"
#undef X

#ifndef CL_SHIM_TEST
#define X(n)                                              \
    EXPORT __attribute__((naked)) void n(void) {          \
        __asm__ volatile(                                 \
            "adrp x16, p_" #n "\n\t"                      \
            "ldr  x16, [x16, #:lo12:p_" #n "]\n\t"        \
            "br   x16\n");                                \
    }
#include "../Include/cl_list.h"
#undef X
#endif

typedef void* (*cl_resolve_fn)(void*, const char*);

static const char* cl_provider_path(void) {
#ifdef SHIM_GLIBC
    const char* path = getenv("HYBRIS_TLS_PRELOAD");
    if (!path || !*path) return NULL;
    if (strncmp(path, "/vendor/", 8) && strncmp(path, "/odm/", 5)) return NULL;
    return path;
#else
    return MALI_SPHAL_DEFAULT;
#endif
}

static const char* cl_resolve_all(void* handle, cl_resolve_fn resolve) {
#define X(n) do { p_##n = resolve(handle, #n); if (!p_##n) return #n; } while (0);
#include "../Include/cl_list.h"
#undef X
    return NULL;
}

#ifdef CL_SHIM_TEST
EXPORT const char* cl_shim_test_resolve(void* handle, cl_resolve_fn resolve) {
    return cl_resolve_all(handle, resolve);
}
EXPORT const char* cl_shim_test_provider(void) {
    return cl_provider_path();
}
#else

__attribute__((noreturn))
static void cl_shim_fatal(const char* provider, const char* detail) {
    fprintf(stderr, "[cl-shim] provider %s: %s\n",
            provider ? provider : "<unset>", detail);
    abort();
}

__attribute__((constructor))
static void cl_shim_init(void) {
    const char* provider = cl_provider_path();
    if (!provider)
        cl_shim_fatal(NULL, "HYBRIS_TLS_PRELOAD must name an absolute /vendor or /odm provider");
    void* h = mali_sphal_load(provider);
    if (!h) {
        char message[512];
        snprintf(message, sizeof message, "load failed: %s", shim_dlerror());
        cl_shim_fatal(provider, message);
    }
    const char* missing = cl_resolve_all(h, shim_dlsym);
    if (missing) {
        char message[512];
        snprintf(message, sizeof message, "missing required OpenCL 1.0 symbol %s: %s",
                 missing, shim_dlerror());
        cl_shim_fatal(provider, message);
    }
}
#endif
