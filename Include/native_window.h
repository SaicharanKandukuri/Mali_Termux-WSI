/*
 * native_window.h - private symbols of libnativewindow.so (header only, link with -ldl)
 *
 * Public NDK functions are not repeated here: include the NDK headers and link -lnativewindow.
 * Private symbols can change between Android versions and may be blocked for regular apps.
 * Signatures follow AOSP (nm does not show them) and may differ on vendor builds.
 * A missing symbol never crashes: the wrapper returns the fallback value.
 */
#ifndef NATIVE_WINDOW_H
#define NATIVE_WINDOW_H

#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nw_WindowBuffer nw_WindowBuffer;     /* ANativeWindowBuffer */
typedef struct nw_GraphicBuffer nw_GraphicBuffer;   /* android::GraphicBuffer */
typedef struct { int version, numFds, numInts; int data[]; } nw_Handle;   /* native_handle_t */

static inline void *nw_sym(const char *name) {
    static void *lib;
    if (!lib) lib = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    return lib ? dlsym(lib, name) : NULL;
}

#define NW_FN(ret, name, sym, fail, params, args)          \
    static inline ret name params {                        \
        static ret (*fn) params;                           \
        if (!fn) *(void **)&fn = nw_sym(sym);              \
        return fn ? fn args : (fail);                      \
    }

/* ---- AHardwareBuffer ---- */

/* The handle is owned by the buffer: do not close its fds, dup them. */
NW_FN(const nw_Handle *, nw_AHardwareBuffer_getNativeHandle,
      "AHardwareBuffer_getNativeHandle", NULL,
      (const AHardwareBuffer *b), (b))
/* Returns 0 on success. method: register or clone, see AOSP vndk/hardware_buffer.h. */
NW_FN(int, nw_AHardwareBuffer_createFromHandle,
      "AHardwareBuffer_createFromHandle", -1,
      (const AHardwareBuffer_Desc *desc, const nw_Handle *h, int32_t method, AHardwareBuffer **out), (desc, h, method, out))
NW_FN(int32_t, nw_AHardwareBuffer_getDataSpace,
      "_ZN7android28AHardwareBuffer_getDataSpaceEP15AHardwareBuffer", -1,
      (AHardwareBuffer *b), (b))
NW_FN(uint32_t, nw_AHardwareBuffer_convertToPixelFormat,
      "_ZN7android36AHardwareBuffer_convertToPixelFormatEj", 0,
      (uint32_t ahbFormat), (ahbFormat))
NW_FN(uint32_t, nw_AHardwareBuffer_convertFromPixelFormat,
      "_ZN7android38AHardwareBuffer_convertFromPixelFormatEj", 0,
      (uint32_t halFormat), (halFormat))
NW_FN(bool, nw_AHardwareBuffer_isValidPixelFormat,
      "_ZN7android34AHardwareBuffer_isValidPixelFormatEj", false,
      (uint32_t format), (format))
NW_FN(uint64_t, nw_AHardwareBuffer_convertToGrallocUsageBits,
      "_ZN7android41AHardwareBuffer_convertToGrallocUsageBitsEm", 0,
      (uint64_t usage), (usage))
NW_FN(uint64_t, nw_AHardwareBuffer_convertFromGrallocUsageBits,
      "_ZN7android43AHardwareBuffer_convertFromGrallocUsageBitsEm", 0,
      (uint64_t usage), (usage))
NW_FN(nw_GraphicBuffer *, nw_AHardwareBuffer_to_GraphicBuffer,
      "_ZN7android32AHardwareBuffer_to_GraphicBufferEP15AHardwareBuffer", NULL,
      (AHardwareBuffer *b), (b))
NW_FN(AHardwareBuffer *, nw_AHardwareBuffer_from_GraphicBuffer,
      "_ZN7android34AHardwareBuffer_from_GraphicBufferEPNS_13GraphicBufferE", NULL,
      (nw_GraphicBuffer *g), (g))
NW_FN(nw_WindowBuffer *, nw_AHardwareBuffer_to_ANativeWindowBuffer,
      "_ZN7android38AHardwareBuffer_to_ANativeWindowBufferEP15AHardwareBuffer", NULL,
      (AHardwareBuffer *b), (b))

/* ---- ANativeWindow ---- */
/* int results: 0 on success, negative on error. */

NW_FN(AHardwareBuffer *, nw_ANativeWindowBuffer_getHardwareBuffer,
      "ANativeWindowBuffer_getHardwareBuffer", NULL,
      (nw_WindowBuffer *b), (b))
NW_FN(int, nw_ANativeWindow_dequeueBuffer,
      "ANativeWindow_dequeueBuffer", -1,
      (ANativeWindow *w, nw_WindowBuffer **buf, int *fenceFd), (w, buf, fenceFd))
NW_FN(int, nw_ANativeWindow_queueBuffer,
      "ANativeWindow_queueBuffer", -1,
      (ANativeWindow *w, nw_WindowBuffer *buf, int fenceFd), (w, buf, fenceFd))
NW_FN(int, nw_ANativeWindow_cancelBuffer,
      "ANativeWindow_cancelBuffer", -1,
      (ANativeWindow *w, nw_WindowBuffer *buf, int fenceFd), (w, buf, fenceFd))
NW_FN(int, nw_ANativeWindow_query,
      "ANativeWindow_query", -1,
      (const ANativeWindow *w, int what, int *value), (w, what, value))
NW_FN(int, nw_ANativeWindow_setUsage,
      "ANativeWindow_setUsage", -1,
      (ANativeWindow *w, uint64_t usage), (w, usage))
NW_FN(int, nw_ANativeWindow_setBufferCount,
      "ANativeWindow_setBufferCount", -1,
      (ANativeWindow *w, size_t count), (w, count))
NW_FN(int, nw_ANativeWindow_setBuffersFormat,
      "ANativeWindow_setBuffersFormat", -1,
      (ANativeWindow *w, int format), (w, format))
NW_FN(int, nw_ANativeWindow_setBuffersTimestamp,
      "ANativeWindow_setBuffersTimestamp", -1,
      (ANativeWindow *w, int64_t timestamp), (w, timestamp))
NW_FN(int, nw_ANativeWindow_setSwapInterval,
      "ANativeWindow_setSwapInterval", -1,
      (ANativeWindow *w, int interval), (w, interval))
NW_FN(int, nw_ANativeWindow_setDequeueTimeout,
      "ANativeWindow_setDequeueTimeout", -1,
      (ANativeWindow *w, int64_t timeoutNanos), (w, timeoutNanos))
NW_FN(int, nw_ANativeWindow_setSharedBufferMode,
      "ANativeWindow_setSharedBufferMode", -1,
      (ANativeWindow *w, bool enable), (w, enable))
NW_FN(int, nw_ANativeWindow_setAutoRefresh,
      "ANativeWindow_setAutoRefresh", -1,
      (ANativeWindow *w, bool enable), (w, enable))
NW_FN(int, nw_ANativeWindow_setAutoPrerotation,
      "ANativeWindow_setAutoPrerotation", -1,
      (ANativeWindow *w, bool enable), (w, enable))
NW_FN(int, nw_ANativeWindow_setBuffersDimensions,
      "ANativeWindow_setBuffersDimensions", -1,
      (ANativeWindow *w, uint32_t width, uint32_t height), (w, width, height))
NW_FN(int64_t, nw_ANativeWindow_getLastDequeueStartTime,
      "ANativeWindow_getLastDequeueStartTime", -1,
      (ANativeWindow *w), (w))
NW_FN(int64_t, nw_ANativeWindow_getLastDequeueDuration,
      "ANativeWindow_getLastDequeueDuration", -1,
      (ANativeWindow *w), (w))
NW_FN(int64_t, nw_ANativeWindow_getLastQueueDuration,
      "ANativeWindow_getLastQueueDuration", -1,
      (ANativeWindow *w), (w))

#undef NW_FN

#ifdef __cplusplus
}
#endif
#endif /* NATIVE_WINDOW_H */
