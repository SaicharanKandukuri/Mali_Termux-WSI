/*
 * native_display.h - plain C names for libnativedisplay.so (header only, link with -ldl)
 *
 * These are private platform symbols: they can change or vanish between Android
 * versions, and regular apps are usually not allowed to dlopen the library.
 * Signatures are not visible in `nm`; they follow AOSP and may differ on vendor builds.
 *
 * A missing symbol never crashes: the wrapper returns the fallback value
 * (-1, 0 or NULL). Call nd_available() to check that the library loaded.
 */
#ifndef NATIVE_DISPLAY_H
#define NATIVE_DISPLAY_H

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nd_Display nd_Display;                 /* ADisplay */
typedef struct nd_DisplayConfig nd_DisplayConfig;     /* ADisplayConfig */
typedef struct nd_Choreographer nd_Choreographer;     /* AChoreographer */
typedef struct nd_FrameData nd_FrameData;             /* AChoreographerFrameCallbackData */

typedef void (*nd_FrameCallback)(int64_t frameTimeNanos, void *data);
typedef void (*nd_VsyncCallback)(const nd_FrameData *frame, void *data);
typedef void (*nd_RefreshRateCallback)(int64_t vsyncPeriodNanos, void *data);

static inline void *nd_lib(void) {
    static void *lib;
    if (!lib) lib = dlopen("libnativedisplay.so", RTLD_NOW | RTLD_LOCAL);
    return lib;
}
static inline int nd_available(void) { return nd_lib() != NULL; }
static inline void *nd_sym(const char *name) {
    void *lib = nd_lib();
    return lib ? dlsym(lib, name) : NULL;
}

/* wrapper generators: return type, name, symbol, fallback, parameters, arguments */
#define ND_FN(ret, name, sym, fail, params, args)          \
    static inline ret name params {                        \
        static ret (*fn) params;                           \
        if (!fn) *(void **)&fn = nd_sym(sym);              \
        return fn ? fn args : (fail);                      \
    }
#define ND_VOID(name, sym, params, args)                   \
    static inline void name params {                       \
        static void (*fn) params;                          \
        if (!fn) *(void **)&fn = nd_sym(sym);              \
        if (fn) fn args;                                   \
    }

/* ---- Displays ---- */

/* Returns the number of displays (<= 0 on failure). Free with nd_ADisplay_release(). */
ND_FN(int, nd_ADisplay_acquirePhysicalDisplays,
      "_ZN7android32ADisplay_acquirePhysicalDisplaysEPPPNS_8ADisplayE", -1,
      (nd_Display ***outDisplays), (outDisplays))
ND_VOID(nd_ADisplay_release, "_ZN7android16ADisplay_releaseEPPNS_8ADisplayE",
        (nd_Display **displays), (displays))
ND_FN(float, nd_ADisplay_getMaxSupportedFps,
      "_ZN7android27ADisplay_getMaxSupportedFpsEPNS_8ADisplayE", 0.0f,
      (nd_Display *display), (display))
ND_FN(int, nd_ADisplay_getDisplayType,
      "_ZN7android23ADisplay_getDisplayTypeEPNS_8ADisplayE", -1,
      (nd_Display *display), (display))
ND_VOID(nd_ADisplay_getPreferredWideColorFormat,
        "_ZN7android36ADisplay_getPreferredWideColorFormatEPNS_8ADisplayEP10ADataSpaceP22AHardwareBuffer_Format",
        (nd_Display *display, int32_t *outDataSpace, uint32_t *outFormat),
        (display, outDataSpace, outFormat))
/* Returns 0 on success. The config is owned by the display: do not free it. */
ND_FN(int, nd_ADisplay_getCurrentConfig,
      "_ZN7android25ADisplay_getCurrentConfigEPNS_8ADisplayEPPNS_14ADisplayConfigE", -1,
      (nd_Display *display, nd_DisplayConfig **outConfig), (display, outConfig))

/* ---- Display config ---- */

ND_FN(int32_t, nd_ADisplayConfig_getWidth,
      "_ZN7android23ADisplayConfig_getWidthEPNS_14ADisplayConfigE", 0,
      (nd_DisplayConfig *config), (config))
ND_FN(int32_t, nd_ADisplayConfig_getHeight,
      "_ZN7android24ADisplayConfig_getHeightEPNS_14ADisplayConfigE", 0,
      (nd_DisplayConfig *config), (config))
ND_FN(float, nd_ADisplayConfig_getFps,
      "_ZN7android21ADisplayConfig_getFpsEPNS_14ADisplayConfigE", 0.0f,
      (nd_DisplayConfig *config), (config))
ND_FN(int64_t, nd_ADisplayConfig_getAppVsyncOffsetNanos,
      "_ZN7android37ADisplayConfig_getAppVsyncOffsetNanosEPNS_14ADisplayConfigE", 0,
      (nd_DisplayConfig *config), (config))
ND_FN(int64_t, nd_ADisplayConfig_getCompositorOffsetNanos,
      "_ZN7android39ADisplayConfig_getCompositorOffsetNanosEPNS_14ADisplayConfigE", 0,
      (nd_DisplayConfig *config), (config))

/* ---- Choreographer (vsync) ---- */

ND_FN(nd_Choreographer *, nd_AChoreographer_create, "AChoreographer_create", NULL,
      (void), ())
ND_VOID(nd_AChoreographer_destroy, "AChoreographer_destroy",
        (nd_Choreographer *c), (c))
/* poll() this fd for POLLIN, then call nd_AChoreographer_handlePendingEvents(). */
ND_FN(int, nd_AChoreographer_getFd, "AChoreographer_getFd", -1,
      (const nd_Choreographer *c), (c))
ND_VOID(nd_AChoreographer_handlePendingEvents, "AChoreographer_handlePendingEvents",
        (nd_Choreographer *c, void *data), (c, data))
/* One-shot: post again from inside the callback to keep receiving frames. */
ND_VOID(nd_AChoreographer_postFrameCallback64, "AChoreographer_postFrameCallback64",
        (nd_Choreographer *c, nd_FrameCallback cb, void *data), (c, cb, data))
ND_VOID(nd_AChoreographer_postVsyncCallback, "AChoreographer_postVsyncCallback",
        (nd_Choreographer *c, nd_VsyncCallback cb, void *data), (c, cb, data))
ND_VOID(nd_AChoreographer_registerRefreshRateCallback,
        "AChoreographer_registerRefreshRateCallback",
        (nd_Choreographer *c, nd_RefreshRateCallback cb, void *data), (c, cb, data))
ND_VOID(nd_AChoreographer_unregisterRefreshRateCallback,
        "AChoreographer_unregisterRefreshRateCallback",
        (nd_Choreographer *c, nd_RefreshRateCallback cb, void *data), (c, cb, data))
ND_FN(int64_t, nd_AChoreographer_getFrameInterval,
      "_ZN7android31AChoreographer_getFrameIntervalEPK14AChoreographer", 0,
      (const nd_Choreographer *c), (c))

/* ---- Frame data: valid only inside a vsync callback (Android 13+) ---- */

ND_FN(int64_t, nd_FrameData_getFrameTimeNanos,
      "AChoreographerFrameCallbackData_getFrameTimeNanos", 0,
      (const nd_FrameData *f), (f))
ND_FN(size_t, nd_FrameData_getFrameTimelinesLength,
      "AChoreographerFrameCallbackData_getFrameTimelinesLength", 0,
      (const nd_FrameData *f), (f))
ND_FN(size_t, nd_FrameData_getPreferredFrameTimelineIndex,
      "AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex", 0,
      (const nd_FrameData *f), (f))
ND_FN(int64_t, nd_FrameData_getFrameTimelineVsyncId,
      "AChoreographerFrameCallbackData_getFrameTimelineVsyncId", -1,
      (const nd_FrameData *f, size_t i), (f, i))
ND_FN(int64_t, nd_FrameData_getFrameTimelineExpectedPresentationTimeNanos,
      "AChoreographerFrameCallbackData_getFrameTimelineExpectedPresentationTimeNanos", 0,
      (const nd_FrameData *f, size_t i), (f, i))
ND_FN(int64_t, nd_FrameData_getFrameTimelineDeadlineNanos,
      "AChoreographerFrameCallbackData_getFrameTimelineDeadlineNanos", 0,
      (const nd_FrameData *f, size_t i), (f, i))

#undef ND_FN
#undef ND_VOID

#ifdef __cplusplus
}
#endif
#endif /* NATIVE_DISPLAY_H */
