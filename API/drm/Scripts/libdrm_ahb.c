// libdrm_ahb.c : kernel-less libdrm, buffers are backed by AHardwareBuffer
//
// Env: DRM_AHB_MODE=WxH@R overrides detection (order: DRM_AHB_MODE, Android panel, X11, 1080x2400@60)
//      DRM_AHB_ANDROID=0 skips the Android panel detection
//      DRM_AHB_DRIVER=ahb (default driver name)
//      DRM_AHB_OUTPUTS=3 (number of virtual outputs: CRTC+encoder+connector+primary plane each, 1..8)
//      DRM_AHB_MODE=1920x1080@60,1280x720@60,...  (one entry per output; missing entries repeat the last one)
//
// Cross-process PRIME: drmPrimeHandleToFD() on an AHB-backed bo starts a small server thread that listens on the
//   abstract unix socket "\0drm_ahb_<dev>_<ino>" (dev/ino of the dmabuf). drmPrimeFDToHandle() on a dmabuf this
//   process does not know connects to that name and receives the original AHardwareBuffer with
//   AHardwareBuffer_recvHandleFromUnixSocket(). Only peers with the same uid are served.
//
// Sink API (what actually displays the frames):
//   multi-output:  void drm_ahb_sink2(AHardwareBuffer*, uint32_t w, uint32_t h, uint32_t output, void* ud)
//   legacy:        void drm_ahb_sink (AHardwareBuffer*, uint32_t w, uint32_t h, void* ud)   -> output 0 only
//   helpers for sinks: drm_ahb_output_count(), drm_ahb_output_mode(i,&w,&h,&r), drm_ahb_output_format(i)
// mmap() on dumb buffers requires LD_PRELOAD=./libdrm.so.2 (otherwise libc wins symbol resolution)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* bionic: keep only the plain ioctl(int, int, ...) prototype so it can be defined here */
#define BIONIC_IOCTL_NO_SIGNEDNESS_OVERLOAD
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <stdarg.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <poll.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <drm.h>
#include <drm_mode.h>
#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <inttypes.h>

/* ---- Helper macro pentru dlsym ---- */
#define REAL(ret, name, args) \
    static ret (*real) args; \
    if (!real) real = (ret (*) args)dlsym(RTLD_NEXT, #name)

/* ---- AHB native handle (not exposed in NDK) ---- */
typedef struct { int version, numFds, numInts; int data[]; } nh_t;
const void* AHardwareBuffer_getNativeHandle(const AHardwareBuffer* b);

static int ahb_dmabuf_fd(AHardwareBuffer* ahb) {
    const nh_t* h = AHardwareBuffer_getNativeHandle(ahb);
    if (!h || h->numFds <= 1) return -1;
    /* Syscall direct pentru a evita deadlock/hook-uri la dup/fcntl */
    return (int)syscall(SYS_fcntl, h->data[1], F_DUPFD_CLOEXEC, 0);   /* data[1] = dmabuf on mobile GPUs */
}

/* ---- global state ---- */
#define MAX_BO  1024
#define MAX_FB  64
#define MAX_DEV 64
#define MAX_PIPE   8       /* one pipe = CRTC + encoder + connector + primary plane */
#define CRTC_BASE  1       /* CRTC      1..8  */
#define ENC_BASE   11      /* encoder  11..18 */
#define CONN_BASE  21      /* connector 21..28 */
#define PLANE_BASE 31      /* plane    31..38 */
#define BLOB_MAX   64
#define FB_BASE 100
#define MAP_SHIFT 24

typedef struct {
    AHardwareBuffer* ahb;
    uint32_t w, h, bpp, pitch;
    int dmafd; dev_t dev; ino_t ino;
    void* map;
    uint32_t key; int foreign;   /* foreign: registered from libgbm, key = gbm_bo_get_handle().u32 */
} bo_t;
typedef struct { uint32_t id, w, h, fmt, pitch, handle; AHardwareBuffer* ahb; uint32_t bw, bh; } fb_t;   /* ahb: reference held while the fb exists */
typedef struct { uint64_t user; uint32_t crtc, seq; uint64_t ns; uint32_t lease; } ev_t;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static bo_t bos[MAX_BO + 1];
static fb_t fbs[MAX_FB];
static int devs[MAX_DEV];
static uint8_t devtype[MAX_DEV];   /* DRM_NODE_PRIMARY / DRM_NODE_RENDER */
static uint32_t devlease[MAX_DEV]; /* 0 = owner, otherwise lessee id */
/* a lease is a set of pipes; a slot is free when pipes == 0 or no fd refers to it */
static struct { uint32_t id; unsigned pipes; } leases[MAX_PIPE];

/* true while inside AHardwareBuffer_lock/unlock/release: internal mmap/munmap go directly to libc */
static __thread int in_ahb;
static ev_t evq[32]; static int ev_head, ev_cnt;
static uint32_t crtc_fb[MAX_PIPE], vseq[MAX_PIPE];
static drmModeModeInfo g_mode[MAX_PIPE]; static int mode_ok;
static int g_npipe = 3;            /* active pipes, DRM_AHB_OUTPUTS (default 3) */
static pthread_mutex_t mode_mu = PTHREAD_MUTEX_INITIALIZER;

typedef void (*drm_ahb_sink_fn)(AHardwareBuffer*, uint32_t w, uint32_t h, void*);
typedef void (*drm_ahb_sink2_fn)(AHardwareBuffer*, uint32_t w, uint32_t h, uint32_t output, void*);
static drm_ahb_sink_fn g_sink; static void* g_sink_ud;
static drm_ahb_sink2_fn g_sink2; static void* g_sink2_ud;
static uint32_t g_last_fmt[MAX_PIPE], g_last_fmt_any;

/* Forward declarations */
static uint32_t fd_lease(int fd);
static unsigned fd_pipes(int fd);
static int pipe_ok(int fd, int p);
static int crtc_index(int fd, int p);
static int is_kms(int fd);
static int is_ours(int fd);
/* connector properties (drmModeObjectGetProperties / drmModeGetProperty) */
enum { PL_TYPE = 10, PL_FB, PL_CRTC, PL_SX, PL_SY, PL_SW, PL_SH, PL_CX, PL_CY, PL_CW, PL_CH,
       PL_IN_FORMATS, PL_ZPOS, PL_ALPHA, PL_ROTATION, PL_BLEND,
       CR_ACTIVE, CR_MODE, CN_CRTC, CN_EDID, CN_DPMS, CN_LINK };

static int node_for(const char* prefix, const char* dflt, char* out, size_t n);
static void mode_init(void);
static uint32_t edid_blob_id(int pipe);
static void conn_fill_props(int pipe, drmModeConnectorPtr c);
static int fake_stat(const char* p, struct stat* st);
int open(const char* p, int fl, ...);
int openat(int dfd, const char* p, int fl, ...);
int stat(const char* p, struct stat* st);
int lstat(const char* p, struct stat* st);
int fstatat(int dfd, const char* p, struct stat* st, int fl);

/* Who actually displays the framebuffer: set your sink callback here */
void drm_ahb_set_sink(drm_ahb_sink_fn fn, void* ud) { g_sink = fn; g_sink_ud = ud; }
void drm_ahb_set_sink2(drm_ahb_sink2_fn fn, void* ud) { g_sink2 = fn; g_sink2_ud = ud; }

/* DRM_AHB_SINK=x11 => loads libdrm_ahb_x11.so (or DRM_AHB_SINK_LIB=/full/path.so).
 * Looks for drm_ahb_sink2 (per-output) first, then the legacy drm_ahb_sink (output 0 only). */
static void sink_autoload(void) {
    static int tried;
    if (tried || g_sink || g_sink2) return;
    tried = 1;
    const char* n = getenv("DRM_AHB_SINK");
    if (!n || !*n) return;
    char lib[512]; const char* l = getenv("DRM_AHB_SINK_LIB");
    if (l && *l) snprintf(lib, sizeof lib, "%s", l); else snprintf(lib, sizeof lib, "libdrm_ahb_%s.so", n);
    void* h = dlopen(lib, RTLD_NOW);
    if (!h) { fprintf(stderr, "[drm-ahb] sink %s: %s\n", lib, dlerror()); return; }
    drm_ahb_sink2_fn fn2 = (drm_ahb_sink2_fn)dlsym(h, "drm_ahb_sink2");
    if (fn2) { g_sink2 = fn2; return; }
    drm_ahb_sink_fn fn = (drm_ahb_sink_fn)dlsym(h, "drm_ahb_sink");
    if (fn) {
        g_sink = fn;
        mode_init();
        if (g_npipe > 1)
            fprintf(stderr, "[drm-ahb] %s has no drm_ahb_sink2: only output 0 of %d is displayed\n", lib, g_npipe);
    } else fprintf(stderr, "[drm-ahb] %s: missing drm_ahb_sink/drm_ahb_sink2\n", lib);
}
/* helpers for sinks: DRM format of the last fb and CPU pointer if bo is mapped by application */
uint32_t drm_ahb_cur_format(void) { return g_last_fmt_any ? g_last_fmt_any : DRM_FORMAT_XRGB8888; }
uint32_t drm_ahb_output_format(uint32_t i) {
    return (i < MAX_PIPE && g_last_fmt[i]) ? g_last_fmt[i] : DRM_FORMAT_XRGB8888;
}
uint32_t drm_ahb_output_count(void) { mode_init(); return (uint32_t)g_npipe; }
int drm_ahb_output_mode(uint32_t i, uint32_t* w, uint32_t* h, uint32_t* r) {
    mode_init();
    if (i >= (uint32_t)g_npipe) return -1;
    if (w) *w = g_mode[i].hdisplay;
    if (h) *h = g_mode[i].vdisplay;
    if (r) *r = g_mode[i].vrefresh;
    return 0;
}
void* drm_ahb_cpu_ptr(AHardwareBuffer* ahb) {
    void* r = NULL;
    pthread_mutex_lock(&mu);
    for (int i = 1; i <= MAX_BO; i++) if (bos[i].ahb == ahb) { r = bos[i].map; break; }
    pthread_mutex_unlock(&mu);
    return r;
}

/* size + refresh from X server (Termux:X11). Without X headers: dlopen. */
static int detect_x_mode(unsigned* w, unsigned* h, unsigned* r) {
    if (!getenv("DISPLAY")) return 0;
    void* x = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!x) return 0;
    void* (*XOpenDisplay_)(const char*) = dlsym(x, "XOpenDisplay");
    int   (*XCloseDisplay_)(void*)      = dlsym(x, "XCloseDisplay");
    int   (*XDefaultScreen_)(void*)     = dlsym(x, "XDefaultScreen");
    unsigned long (*XRootWindow_)(void*, int) = dlsym(x, "XRootWindow");
    int   (*XDisplayWidth_)(void*, int)  = dlsym(x, "XDisplayWidth");
    int   (*XDisplayHeight_)(void*, int) = dlsym(x, "XDisplayHeight");
    if (!XOpenDisplay_ || !XCloseDisplay_ || !XDefaultScreen_ || !XRootWindow_ ||
        !XDisplayWidth_ || !XDisplayHeight_) return 0;

    void* d = XOpenDisplay_(NULL);
    if (!d) return 0;
    int s = XDefaultScreen_(d);
    int W = XDisplayWidth_(d, s), H = XDisplayHeight_(d, s);
    int R = 0;

    void* xr = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
    if (xr) {
        void* (*GetCfg)(void*, unsigned long) = dlsym(xr, "XRRGetScreenInfo");
        short (*CurRate)(void*)               = dlsym(xr, "XRRConfigCurrentRate");
        void  (*FreeCfg)(void*)               = dlsym(xr, "XRRFreeScreenConfigInfo");
        if (GetCfg && CurRate) {
            void* cfg = GetCfg(d, XRootWindow_(d, s));
            if (cfg) { R = CurRate(cfg); if (FreeCfg) FreeCfg(cfg); }
        }
    }
    XCloseDisplay_(d);
    if (W <= 0 || H <= 0) return 0;
    *w = (unsigned)W; *h = (unsigned)H;
    if (R > 0) *r = (unsigned)R;
    return 1;
}

/* real panel size + refresh from libnativedisplay (internal C++ API, mangled names).
 * Overrides the X11 values; on any failure they are left untouched. DRM_AHB_ANDROID=0 disables it. */
static int detect_android_mode(unsigned* w, unsigned* h, unsigned* r) {
    const char* e = getenv("DRM_AHB_ANDROID");
    if (e && !strcmp(e, "0")) return 0;
    void* lib = dlopen("libnativedisplay.so", RTLD_NOW | RTLD_LOCAL);   /* kept loaded */
    if (!lib) return 0;
    int (*acquire)(void***) =
        dlsym(lib, "_ZN7android32ADisplay_acquirePhysicalDisplaysEPPPNS_8ADisplayE");
    void (*release)(void**) =
        dlsym(lib, "_ZN7android16ADisplay_releaseEPPNS_8ADisplayE");
    int (*current)(void*, void**) =
        dlsym(lib, "_ZN7android25ADisplay_getCurrentConfigEPNS_8ADisplayEPPNS_14ADisplayConfigE");
    int32_t (*width)(void*) =
        dlsym(lib, "_ZN7android23ADisplayConfig_getWidthEPNS_14ADisplayConfigE");
    int32_t (*height)(void*) =
        dlsym(lib, "_ZN7android24ADisplayConfig_getHeightEPNS_14ADisplayConfigE");
    float (*fps)(void*) =
        dlsym(lib, "_ZN7android21ADisplayConfig_getFpsEPNS_14ADisplayConfigE");
    if (!acquire || !release || !current || !width || !height || !fps) return 0;

    void** d = NULL;
    int n = acquire(&d);
    if (n <= 0 || !d) return 0;
    int ok = 0;
    void* cfg = NULL;
    if (current(d[0], &cfg) == 0 && cfg) {        /* display 0 = first physical display */
        int32_t W = width(cfg), H = height(cfg);
        float R = fps(cfg);
        if (W > 0 && H > 0) {
            *w = (unsigned)W; *h = (unsigned)H;
            if (R >= 1.0f) *r = (unsigned)(R + 0.5f);
            ok = 1;
        }
    }
    release(d);
    return ok;
}

static void make_mode(drmModeModeInfo* m, unsigned w, unsigned h, unsigned r) {
    memset(m, 0, sizeof *m);
    m->hdisplay = w; m->hsync_start = w + 16; m->hsync_end = w + 32; m->htotal = w + 48;
    m->vdisplay = h; m->vsync_start = h + 8;  m->vsync_end = h + 16; m->vtotal = h + 24;
    m->vrefresh = r;
    m->clock = (uint32_t)((uint64_t)m->htotal * m->vtotal * r / 1000);
    m->type = DRM_MODE_TYPE_PREFERRED | DRM_MODE_TYPE_DRIVER;
    snprintf(m->name, sizeof m->name, "%ux%u", w, h);
}

static void mode_init(void) {
    if (__atomic_load_n(&mode_ok, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&mode_mu);
    if (!mode_ok) {
        unsigned w = 1080, h = 2400, r = 60;
        const char* src = "default";                    /* Android first, X11 only if it fails */
        if (detect_android_mode(&w, &h, &r))  src = "libnativedisplay.so";
        else if (detect_x_mode(&w, &h, &r))   src = "libX11.so.6 (Hz: libXrandr.so.2 or default 60)";
        if (getenv("DRM_AHB_DEBUG"))
            fprintf(stderr, "[drm-ahb] detected %ux%u@%u from %s\n", w, h, r, src);
        unsigned mw[MAX_PIPE], mh[MAX_PIPE], mr[MAX_PIPE];
        unsigned cw = w, ch = h, cr = r; int k = 0;
        const char* e = getenv("DRM_AHB_MODE");          /* manual override: WxH@R[,WxH@R...] */
        if (e && *e) {
            for (const char* p = e; k < MAX_PIPE; ) {
                char tok[64]; const char* c = strchr(p, ',');
                size_t tl = c ? (size_t)(c - p) : strlen(p);
                if (tl && tl < sizeof tok) { memcpy(tok, p, tl); tok[tl] = 0; sscanf(tok, "%ux%u@%u", &cw, &ch, &cr); }
                mw[k] = cw; mh[k] = ch; mr[k] = cr; k++;
                if (!c) break;
                p = c + 1;
            }
        }
        if (k && getenv("DRM_AHB_DEBUG"))
            fprintf(stderr, "[drm-ahb] DRM_AHB_MODE=%s overrides detected mode\n", e);
        for (; k < MAX_PIPE; k++) { mw[k] = cw; mh[k] = ch; mr[k] = cr; }
        int n = 3;
        const char* eo = getenv("DRM_AHB_OUTPUTS");
        if (eo && *eo) n = atoi(eo);
        if (n < 1) n = 1;
        if (n > MAX_PIPE) n = MAX_PIPE;
        for (int i = 0; i < MAX_PIPE; i++) {
            if (!mw[i] || !mh[i]) { mw[i] = 1080; mh[i] = 2400; }
            if (!mr[i]) mr[i] = 60;
            make_mode(&g_mode[i], mw[i], mh[i], mr[i]);
        }
        g_npipe = n;
        if (getenv("DRM_AHB_DEBUG"))
            for (int i = 0; i < n; i++) fprintf(stderr, "[drm-ahb] output %d: mode %ux%u@%u\n", i, mw[i], mh[i], mr[i]);
        __atomic_store_n(&mode_ok, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&mode_mu);
}

/* object id -> pipe index (or -1) */
static int obj_idx(uint32_t id, uint32_t base) {
    mode_init();
    return (id >= base && id < base + (uint32_t)g_npipe) ? (int)(id - base) : -1;
}
#define CRTC_IDX(id)  obj_idx((id), CRTC_BASE)
#define ENC_IDX(id)   obj_idx((id), ENC_BASE)
#define CONN_IDX(id)  obj_idx((id), CONN_BASE)
#define PLANE_IDX(id) obj_idx((id), PLANE_BASE)
static int obj_pipe(uint32_t id) {
    int p;
    if ((p = CRTC_IDX(id))  >= 0) return p;
    if ((p = ENC_IDX(id))   >= 0) return p;
    if ((p = CONN_IDX(id))  >= 0) return p;
    return PLANE_IDX(id);
}
static uint32_t next_seq(int p) { return __atomic_add_fetch(&vseq[p], 1, __ATOMIC_RELAXED); }
/* DRM_IOCTL_WAIT_VBLANK request type -> pipe (same rules as the kernel) */
static int fd_pipes_nth(int fd, int n);
static int vblank_pipe(int fd, unsigned type) {
    mode_init();
    unsigned hi = type & _DRM_VBLANK_HIGH_CRTC_MASK;
    int p = hi ? (int)(hi >> _DRM_VBLANK_HIGH_CRTC_SHIFT) : ((type & _DRM_VBLANK_SECONDARY) ? 1 : 0);
    return fd_pipes_nth(fd, p);
}

static int node_type(int fd) {
    int r = -1;
    if (fd < 0) return -1;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_DEV; i++) if (devs[i] == fd) { r = devtype[i]; break; }
    pthread_mutex_unlock(&mu);
    return r;
}

static int is_ours(int fd) {
    return node_type(fd) >= 0;
}

static int is_kms(int fd) {
    return node_type(fd) == DRM_NODE_PRIMARY;
}

/* ---- A. Macro + registrare fd ---- */
static void dev_register_l(int fd, int type, uint32_t lease) {
    if (fd < 0) return;
    int done = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_DEV; i++)          /* întâi o intrare existentă */
        if (devs[i] == fd) { devtype[i] = (uint8_t)type; devlease[i] = lease; done = 1; break; }
    for (int i = 0; i < MAX_DEV && !done; i++) /* apoi un slot gol */
        if (!devs[i]) { devs[i] = fd; devtype[i] = (uint8_t)type; devlease[i] = lease; done = 1; }
    pthread_mutex_unlock(&mu);
    if (!done && getenv("DRM_AHB_DEBUG"))
        fprintf(stderr, "[drm-ahb] dev table full, fd %d not tracked\n", fd);
}

static void dev_register(int fd, int type) { dev_register_l(fd, type, 0); }

static uint32_t fd_lease(int fd) {
    uint32_t r = 0;
    if (fd < 0) return 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_DEV; i++) if (devs[i] == fd) { r = devlease[i]; break; }
    pthread_mutex_unlock(&mu);
    return r;
}
/* pipes (bit = pipe index) this fd may use; a revoked lease has none */
static unsigned fd_pipes(int fd) {
    mode_init();
    uint32_t l = fd_lease(fd);
    if (!l) return (1u << g_npipe) - 1;
    unsigned r = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_PIPE; i++) if (leases[i].id == l) r = leases[i].pipes;
    pthread_mutex_unlock(&mu);
    return r;
}
static int pipe_ok(int fd, int p) { return p >= 0 && ((fd_pipes(fd) >> p) & 1u); }
/* index of pipe p in this fd's CRTC list (possible_crtcs is relative to it) */
static int crtc_index(int fd, int p) { return __builtin_popcount(fd_pipes(fd) & ((1u << p) - 1)); }

static int fd_pipes_nth(int fd, int n) {
    unsigned m = fd_pipes(fd);
    for (int p = 0; p < g_npipe; p++) if (((m >> p) & 1u) && !n--) return p;
    return -1;
}

static void dev_unregister(int fd) {
    if (fd < 0) return;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_DEV; i++) if (devs[i] == fd) { devs[i] = 0; devtype[i] = 0; devlease[i] = 0; }
    pthread_mutex_unlock(&mu);
}

/* nume de nod sigur, fără buffer neinițializat */
static void node_name(int type, char* out, size_t n) {
    const char* pre = type == DRM_NODE_RENDER ? "renderD" : "card";
    const char* def = type == DRM_NODE_RENDER ? "renderD128" : "card0";
    out[0] = 0;
    if (!node_for(pre, def, out, n) || !out[0]) snprintf(out, n, "%s", def);
}

static char* dev_name_t(int t) {
    char nm[64], *r = malloc(80);
    if (!r) return NULL;
    node_name(t, nm, sizeof nm);
    snprintf(r, 80, "/dev/dri/%s", nm);
    return r;
}

static int bo_used(const bo_t* b) { return b->ahb != NULL || b->dmafd > 0; }
static bo_t* bo_get(uint32_t h) { return (h >= 1 && h <= MAX_BO && bo_used(&bos[h])) ? &bos[h] : NULL; }
/* own GEM handle or GBM key; called under mutex */
static bo_t* bo_lookup(uint32_t h) {
    bo_t* b = bo_get(h);
    if (b) return b;
    for (int i = 1; i <= MAX_BO; i++)
        if (bo_used(&bos[i]) && bos[i].foreign && bos[i].key == h) return &bos[i];
    return NULL;
}
static fb_t* fb_get(uint32_t id) {
    for (int i = 0; i < MAX_FB; i++) if (fbs[i].id == id) return &fbs[i];
    return NULL;
}
static uint64_t now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}

/* ---- GEM / bo ---- */
static int bo_create(uint32_t w, uint32_t h, uint32_t bpp, uint32_t* out, uint64_t* size) {
    uint32_t fmt;
    switch (bpp) {
    case 32: fmt = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM; break;
    case 16: fmt = AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM; break;
    case 8:  fmt = AHARDWAREBUFFER_FORMAT_R8_UNORM; break;
    default: errno = EINVAL; return -1;
    }
    AHardwareBuffer_Desc d = { .width = w, .height = h, .layers = 1, .format = fmt,
        .usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
                 AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT };
    AHardwareBuffer* ahb = NULL;
    if (AHardwareBuffer_allocate(&d, &ahb) || !ahb) { errno = ENOMEM; return -1; }
    AHardwareBuffer_describe(ahb, &d);
    int fd = ahb_dmabuf_fd(ahb);
    struct stat st; memset(&st, 0, sizeof st);
    if (fd >= 0) fstat(fd, &st);

    pthread_mutex_lock(&mu);
    uint32_t h_ = 0;
    for (uint32_t i = 1; i <= MAX_BO; i++) if (!bos[i].ahb) { h_ = i; break; }
    if (!h_) {
        pthread_mutex_unlock(&mu);
        if (fd >= 0) close(fd);
        AHardwareBuffer_release(ahb); errno = ENOMEM; return -1;
    }
    bo_t* b = &bos[h_];
    b->ahb = ahb; b->w = w; b->h = h; b->bpp = bpp; b->pitch = d.stride * (bpp / 8);
    b->dmafd = fd; b->dev = st.st_dev; b->ino = st.st_ino; b->map = NULL;
    if (size) *size = (uint64_t)b->pitch * h;
    pthread_mutex_unlock(&mu);
    *out = h_;
    return 0;
}
static void srv_release_bo(uint32_t h);
static int bo_close(uint32_t h) {
    pthread_mutex_lock(&mu);
    bo_t* b = bo_get(h);
    if (!b) { pthread_mutex_unlock(&mu); errno = EINVAL; return -1; }
    bo_t c = *b;
    memset(b, 0, sizeof *b);
    pthread_mutex_unlock(&mu);
    srv_release_bo(h);
    in_ahb = 1;
    if (c.map && c.ahb) AHardwareBuffer_unlock(c.ahb, NULL);
    if (c.ahb) AHardwareBuffer_release(c.ahb);
    in_ahb = 0;
    if (c.dmafd >= 0) close(c.dmafd);
    return 0;
}
static struct { AHardwareBuffer* ahb; uint32_t handle; } g_present_cache[16];

/* libgbm_ahb calls these (dlsym RTLD_DEFAULT) so AddFB finds the bo by gbm_bo_get_handle().u32 */
int drm_ahb_register(AHardwareBuffer* ahb, uint32_t key) {
    AHardwareBuffer_Desc d; AHardwareBuffer_describe(ahb, &d);
    AHardwareBuffer_acquire(ahb);
    int dfd = ahb_dmabuf_fd(ahb);            /* lets drmPrimeHandleToFD export this bo (and identifies it by dev/ino) */
    struct stat st; memset(&st, 0, sizeof st);
    if (dfd >= 0) fstat(dfd, &st);
    pthread_mutex_lock(&mu);
    for (uint32_t i = 1; i <= MAX_BO; i++) if (!bos[i].ahb) {
        bos[i].ahb = ahb; bos[i].w = d.width; bos[i].h = d.height; bos[i].bpp = 32;
        bos[i].pitch = d.stride * 4; bos[i].dmafd = dfd; bos[i].map = NULL;
        bos[i].dev = st.st_dev; bos[i].ino = st.st_ino;
        bos[i].key = key; bos[i].foreign = 1;
        pthread_mutex_unlock(&mu); return (int)i;
    }
    pthread_mutex_unlock(&mu);
    if (dfd >= 0) close(dfd);
    AHardwareBuffer_release(ahb); errno = ENOMEM; return -1;
}
/* Register an external dmabuf (GBM import path). The shim owns a dup of the
 * fd; the returned handle is used as the GEM handle for AddFB. */
int drm_ahb_register_fd(int fd, uint32_t w, uint32_t h, uint32_t stride, uint64_t modifier) {
    (void)modifier;
    if (fd < 0 || !w || !h || !stride) { errno = EINVAL; return -1; }
    int dfd = (int)syscall(SYS_fcntl, fd, F_DUPFD_CLOEXEC, 0);
    if (dfd < 0) return -1;
    struct stat st; memset(&st, 0, sizeof st);
    if (fstat(dfd, &st)) { close(dfd); return -1; }
    pthread_mutex_lock(&mu);
    for (uint32_t i = 1; i <= MAX_BO; i++)
        if (bo_used(&bos[i]) && bos[i].dmafd >= 0 && bos[i].dev == st.st_dev && bos[i].ino == st.st_ino) {
            pthread_mutex_unlock(&mu);
            close(dfd);
            return (int)i;
        }
    for (uint32_t i = 1; i <= MAX_BO; i++) if (!bos[i].ahb && bos[i].dmafd <= 0) {
        bos[i].ahb = NULL; bos[i].w = w; bos[i].h = h; bos[i].bpp = 32;
        bos[i].pitch = stride; bos[i].dmafd = dfd; bos[i].dev = st.st_dev;
        bos[i].ino = st.st_ino; bos[i].map = NULL; bos[i].key = i;
        bos[i].foreign = 1;
        pthread_mutex_unlock(&mu);
        return (int)i;
    }
    pthread_mutex_unlock(&mu);
    close(dfd);
    errno = ENOMEM;
    return -1;
}
void drm_ahb_unregister_fd(uint32_t handle) { bo_close(handle); }

void drm_ahb_unregister(AHardwareBuffer* ahb) {
    uint32_t h = 0;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 1; i <= MAX_BO; i++) if (bos[i].ahb == ahb && bos[i].foreign) { h = i; break; }
    pthread_mutex_unlock(&mu);
    if (h) bo_close(h);
    for (int i = 0; i < 16; i++)
        if (g_present_cache[i].ahb == ahb)
            g_present_cache[i].ahb = NULL, g_present_cache[i].handle = 0;
}

/* ---- cross-process PRIME over abstract unix sockets ----
 * Exporter: one listening socket "\0drm_ahb_<dev>_<ino>" per exported dmabuf, all served by one thread.
 * Importer: connect to that name, AHardwareBuffer_recvHandleFromUnixSocket() returns the original buffer.
 * The listening fds are owned (polled and closed) only by the server thread. */
typedef struct { int fd; dev_t dev; ino_t ino; uint32_t h; int dead; } srv_t;
static srv_t srvs[MAX_BO];              /* slot used when fd > 0; protected by mu */
static pthread_mutex_t srv_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_srv_wake = -1; static pid_t g_srv_pid;

static socklen_t srv_addr(struct sockaddr_un* a, dev_t dev, ino_t ino) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;                                   /* sun_path[0] == 0: abstract namespace */
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "drm_ahb_%llx_%llx",
                     (unsigned long long)dev, (unsigned long long)ino);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n);
}
static void srv_poke(void) {
    int w = g_srv_wake;
    if (w >= 0) { uint64_t one = 1; (void)!write(w, &one, 8); }
}
/* answer one importer: only the same uid gets the buffer */
static void srv_serve(int lfd, dev_t dev, ino_t ino) {
    int c = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
    if (c < 0) return;
    AHardwareBuffer* ahb = NULL;
    struct ucred cr; socklen_t cl = sizeof cr;
    if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0 && cr.uid == getuid()) {
        pthread_mutex_lock(&mu);
        for (uint32_t i = 1; i <= MAX_BO; i++)
            if (bos[i].ahb && bos[i].dev == dev && bos[i].ino == ino) {
                ahb = bos[i].ahb;
                AHardwareBuffer_acquire(ahb);     /* under the lock: bo_close cannot drop the last ref meanwhile */
                break;
            }
        pthread_mutex_unlock(&mu);
    }
    if (ahb) {
        struct timeval tv = { 2, 0 };
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        int rc = AHardwareBuffer_sendHandleToUnixSocket(ahb, c);
        if (rc && getenv("DRM_AHB_DEBUG")) fprintf(stderr, "[drm-ahb] sendHandleToUnixSocket: %d\n", rc);
        in_ahb = 1; AHardwareBuffer_release(ahb); in_ahb = 0;
    }
    close(c);
}
static void* srv_thread(void* arg) {
    int wake = (int)(intptr_t)arg;
    static struct pollfd pf[MAX_BO + 1];
    static int idx[MAX_BO + 1];
    for (;;) {
        int dead[MAX_BO], nd = 0, n = 0;
        pf[n].fd = wake; pf[n].events = POLLIN; pf[n].revents = 0; idx[n++] = -1;
        pthread_mutex_lock(&mu);
        for (int i = 0; i < MAX_BO; i++) {
            if (srvs[i].fd <= 0) continue;
            if (srvs[i].dead) { dead[nd++] = srvs[i].fd; srvs[i].fd = 0; srvs[i].dead = 0; continue; }
            pf[n].fd = srvs[i].fd; pf[n].events = POLLIN; pf[n].revents = 0; idx[n++] = i;
        }
        pthread_mutex_unlock(&mu);
        for (int i = 0; i < nd; i++) close(dead[i]);
        if (poll(pf, (nfds_t)n, -1) < 0) { if (errno != EINTR) usleep(10000); continue; }
        if (pf[0].revents & POLLIN) { uint64_t v; (void)!read(wake, &v, 8); }
        for (int k = 1; k < n; k++) {
            if (!(pf[k].revents & POLLIN)) continue;
            pthread_mutex_lock(&mu);
            dev_t dev = srvs[idx[k]].dev; ino_t ino = srvs[idx[k]].ino; int skip = srvs[idx[k]].dead;
            pthread_mutex_unlock(&mu);
            if (!skip) srv_serve(pf[k].fd, dev, ino);
        }
    }
    return NULL;
}
static int srv_start(void) {
    pthread_mutex_lock(&srv_mu);
    int ok = (g_srv_pid == getpid() && g_srv_wake >= 0);   /* a fork child has no thread: start its own */
    if (!ok) {
        int w = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (w >= 0) {
            pthread_t t; pthread_attr_t at;
            pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&t, &at, srv_thread, (void*)(intptr_t)w) == 0) {
                g_srv_wake = w; g_srv_pid = getpid(); ok = 1;
            } else close(w);
            pthread_attr_destroy(&at);
        }
    }
    pthread_mutex_unlock(&srv_mu);
    return ok ? 0 : -1;
}
/* start serving the dmabuf behind bo h (idempotent) */
static int srv_export(uint32_t h) {
    pthread_mutex_lock(&mu);
    bo_t* b = bo_get(h);
    if (!b || !b->ahb || b->dmafd < 0) { pthread_mutex_unlock(&mu); errno = EINVAL; return -1; }
    dev_t dev = b->dev; ino_t ino = b->ino;
    for (int i = 0; i < MAX_BO; i++)
        if (srvs[i].fd > 0 && !srvs[i].dead && srvs[i].dev == dev && srvs[i].ino == ino) {
            pthread_mutex_unlock(&mu); return 0;           /* already served */
        }
    pthread_mutex_unlock(&mu);

    if (srv_start()) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (fd < 3) {                                          /* never let a listener sit on fd 0..2 */
        int n = (int)syscall(SYS_fcntl, fd, F_DUPFD_CLOEXEC, 3);
        close(fd);
        if (n < 0) return -1;
        fd = n;
    }
    struct sockaddr_un a; socklen_t al = srv_addr(&a, dev, ino);
    if (bind(fd, (struct sockaddr*)&a, al) < 0) {
        int e = errno; close(fd);
        return e == EADDRINUSE ? 0 : -1;                   /* someone else in this netns already serves it */
    }
    if (listen(fd, 16) < 0) { close(fd); return -1; }

    int slot = -1;
    pthread_mutex_lock(&mu);
    b = bo_get(h);
    if (b && b->ahb && b->dev == dev && b->ino == ino)
        for (int i = 0; i < MAX_BO; i++) if (srvs[i].fd <= 0) { slot = i; break; }
    if (slot >= 0) srvs[slot] = (srv_t){ fd, dev, ino, h, 0 };
    pthread_mutex_unlock(&mu);
    if (slot < 0) { close(fd); errno = EINVAL; return -1; }
    srv_poke();
    return 0;
}
/* bo h is gone: hand its listener to another bo with the same dmabuf, else retire it */
static void srv_release_bo(uint32_t h) {
    int any = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_BO; i++) {
        if (srvs[i].fd <= 0 || srvs[i].dead || srvs[i].h != h) continue;
        uint32_t alt = 0;
        for (uint32_t j = 1; j <= MAX_BO; j++)
            if (j != h && bos[j].ahb && bos[j].dev == srvs[i].dev && bos[j].ino == srvs[i].ino) { alt = j; break; }
        if (alt) srvs[i].h = alt; else { srvs[i].dead = 1; any = 1; }
    }
    pthread_mutex_unlock(&mu);
    if (any) srv_poke();
}
/* importer side: ask whoever exported this dmabuf for the AHardwareBuffer behind it */
static AHardwareBuffer* srv_fetch(dev_t dev, ino_t ino) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return NULL;
    struct timeval tv = { 2, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_un a; socklen_t al = srv_addr(&a, dev, ino);
    AHardwareBuffer* ahb = NULL;
    int rc = connect(s, (struct sockaddr*)&a, al);
    if (rc == 0) rc = AHardwareBuffer_recvHandleFromUnixSocket(s, &ahb);
    int e = errno;
    close(s);
    if (rc != 0 || !ahb) {
        if (getenv("DRM_AHB_DEBUG")) fprintf(stderr, "[drm-ahb] prime import: no exporter for %llx_%llx (rc=%d errno=%d)\n",
                                             (unsigned long long)dev, (unsigned long long)ino, rc, e);
        return NULL;
    }
    return ahb;
}
static uint32_t fmt_bpp(uint32_t f) {
    switch (f) {
    case AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM: return 16;
    case AHARDWAREBUFFER_FORMAT_R8_UNORM:     return 8;
    default: return 32;
    }
}
/* take ownership of ahb (a reference from recvHandleFromUnixSocket) as a new bo identified by dev/ino */
static int bo_import_ahb(AHardwareBuffer* ahb, int pfd, dev_t dev, ino_t ino, uint32_t* out) {
    AHardwareBuffer_Desc d; AHardwareBuffer_describe(ahb, &d);
    int dfd = ahb_dmabuf_fd(ahb);
    if (dfd < 0) dfd = (int)syscall(SYS_fcntl, pfd, F_DUPFD_CLOEXEC, 0);
    uint32_t bpp = fmt_bpp(d.format), res = 0;
    int dup_found = 0;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 1; i <= MAX_BO; i++)                  /* lost a race with another importer */
        if (bo_used(&bos[i]) && bos[i].dev == dev && bos[i].ino == ino) { res = i; dup_found = 1; break; }
    if (!res)
        for (uint32_t i = 1; i <= MAX_BO; i++) if (!bos[i].ahb && bos[i].dmafd <= 0) {
            bos[i].ahb = ahb; bos[i].w = d.width; bos[i].h = d.height; bos[i].bpp = bpp;
            bos[i].pitch = d.stride * (bpp / 8); bos[i].dmafd = dfd; bos[i].dev = dev;
            bos[i].ino = ino; bos[i].map = NULL; bos[i].key = i; bos[i].foreign = 0;
            res = i; break;
        }
    pthread_mutex_unlock(&mu);
    if (!res || dup_found) {                                /* nothing was stored: give everything back */
        if (dfd >= 0) close(dfd);
        in_ahb = 1; AHardwareBuffer_release(ahb); in_ahb = 0;
        if (!res) { errno = ENOMEM; return -1; }
    }
    *out = res;
    return 0;
}

static int prime_to_fd(uint32_t h, uint32_t flags, int* out) {
    pthread_mutex_lock(&mu);
    bo_t* b = bo_get(h);
    int src = b ? b->dmafd : -1;
    int has_ahb = b && b->ahb;
    int r = -1;
    if (src >= 0) r = (int)syscall(SYS_fcntl, src, (flags & O_CLOEXEC) ? F_DUPFD_CLOEXEC : F_DUPFD, 0);
    pthread_mutex_unlock(&mu);
    if (r < 0) { errno = EINVAL; return -1; }
    if (has_ahb && srv_export(h) && getenv("DRM_AHB_DEBUG"))
        fprintf(stderr, "[drm-ahb] prime export: no socket server for bo %u (errno %d)\n", h, errno);
    *out = r; return 0;
}
static int prime_to_handle(int fd, uint32_t* out) {
    struct stat st;
    if (fstat(fd, &st)) return -1;
    int r = -1;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 1; i <= MAX_BO; i++)
        if (bo_used(&bos[i]) && bos[i].ino == st.st_ino && bos[i].dev == st.st_dev) { *out = i; r = 0; break; }
    pthread_mutex_unlock(&mu);
    if (!r) return 0;
    /* a dmabuf from another process: ask its exporter for the AHardwareBuffer */
    AHardwareBuffer* ahb = srv_fetch(st.st_dev, st.st_ino);
    if (ahb && bo_import_ahb(ahb, fd, st.st_dev, st.st_ino, out) == 0) return 0;
    errno = EINVAL;
    return -1;
}

/* ---- caps ---- */
static int get_cap(uint64_t cap, uint64_t* v) {
    switch (cap) {
    case DRM_CAP_DUMB_BUFFER: case DRM_CAP_TIMESTAMP_MONOTONIC:
    case DRM_CAP_ADDFB2_MODIFIERS:
#ifdef DRM_CAP_CRTC_IN_VBLANK_EVENT
    case DRM_CAP_CRTC_IN_VBLANK_EVENT:
#endif
        *v = 1; return 0;
    case DRM_CAP_PRIME: *v = DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT; return 0;
    case DRM_CAP_DUMB_PREFERRED_DEPTH: *v = 24; return 0;
    case DRM_CAP_CURSOR_WIDTH: case DRM_CAP_CURSOR_HEIGHT: *v = 64; return 0;
    default: *v = 0; return 0;
    }
}

/* ---- device / fd ---- */
static int dev_open(int type) {
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) return -1;
    dev_register(fd, type);
    return fd;
}

int drmOpen(const char* n, const char* b) { (void)n; (void)b; return dev_open(DRM_NODE_PRIMARY); }
int drmOpenWithType(const char* n, const char* b, int t) {
    (void)n; (void)b; return dev_open(t == DRM_NODE_RENDER ? DRM_NODE_RENDER : DRM_NODE_PRIMARY);
}
int drmOpenControl(int m) { (void)m; return dev_open(DRM_NODE_PRIMARY); }
int drmOpenRender(int m)  { (void)m; return dev_open(DRM_NODE_RENDER); }

int drmClose(int fd) {
    return close(fd);
}
int drmAvailable(void) { return 1; }
int drmSetMaster(int fd)  { if (!is_kms(fd)) { errno = EACCES; return -1; } return 0; }
int drmDropMaster(int fd) { if (!is_kms(fd)) { errno = EACCES; return -1; } return 0; }
int drmIsMaster(int fd)   { return is_kms(fd); }
void drmFree(void* p) { free(p); }

char* drmGetDeviceNameFromFd2(int fd) {
    int t = node_type(fd);
    return dev_name_t(t < 0 ? DRM_NODE_PRIMARY : t);
}
char* drmGetDeviceNameFromFd(int fd) { return drmGetDeviceNameFromFd2(fd); }

drmVersionPtr drmGetVersion(int fd) {
    (void)fd;
    drmVersionPtr v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->version_major = 1; v->version_minor = 0; v->version_patchlevel = 0;
    const char* dname = getenv("DRM_AHB_DRIVER");
    if (!dname || !*dname) dname = "ahb";
    v->name = strdup(dname);  v->name_len = (int)strlen(v->name);
    v->date = strdup("Nov 8, 2026"); v->date_len = (int)strlen(v->date);
    v->desc = strdup("AHardwareBuffer DRM (userspace)"); v->desc_len = (int)strlen(v->desc);
    return v;
}
void drmFreeVersion(drmVersionPtr v) {
    if (!v) return;
    free(v->name); free(v->date); free(v->desc); free(v);
}
int drmGetCap(int fd, uint64_t cap, uint64_t* v) { (void)fd; return get_cap(cap, v); }
int drmSetClientCap(int fd, uint64_t cap, uint64_t v) { (void)fd; (void)cap; (void)v; return 0; }

/* ---- PRIME ---- */
int drmPrimeHandleToFD(int fd, uint32_t h, uint32_t flags, int* out) { (void)fd; return prime_to_fd(h, flags, out); }
int drmPrimeFDToHandle(int fd, int pfd, uint32_t* h) { (void)fd; return prime_to_handle(pfd, h); }
int drmCloseBufferHandle(int fd, uint32_t h) { (void)fd; return bo_close(h); }

/* ---- ioctl ---- */
static int drm_ioctl_fake(int fd, unsigned long req, void* arg) {
    switch (req) {
    case DRM_IOCTL_MODE_CREATE_DUMB: {
        struct drm_mode_create_dumb* a = arg;
        uint64_t size;
        if (bo_create(a->width, a->height, a->bpp, &a->handle, &size)) return -1;
        a->pitch = bos[a->handle].pitch; a->size = size; return 0;
    }
    case DRM_IOCTL_MODE_MAP_DUMB: {
        struct drm_mode_map_dumb* a = arg;
        if (!bo_get(a->handle)) { errno = EINVAL; return -1; }
        a->offset = (uint64_t)a->handle << MAP_SHIFT; return 0;
    }
    case DRM_IOCTL_MODE_DESTROY_DUMB: return bo_close(((struct drm_mode_destroy_dumb*)arg)->handle);
    case DRM_IOCTL_GEM_CLOSE:         return bo_close(((struct drm_gem_close*)arg)->handle);
    case DRM_IOCTL_PRIME_HANDLE_TO_FD: {
        struct drm_prime_handle* a = arg; return prime_to_fd(a->handle, a->flags, &a->fd);
    }
    case DRM_IOCTL_PRIME_FD_TO_HANDLE: {
        struct drm_prime_handle* a = arg; return prime_to_handle(a->fd, &a->handle);
    }
    case DRM_IOCTL_GET_CAP: {
        struct drm_get_cap* a = arg; uint64_t v = 0;
        int r = get_cap(a->capability, &v); a->value = v; return r;
    }
    case DRM_IOCTL_GET_MAGIC:  ((struct drm_auth*)arg)->magic = 1; return 0;
    case DRM_IOCTL_AUTH_MAGIC: return 0;
    case DRM_IOCTL_SET_CLIENT_CAP: case DRM_IOCTL_SET_MASTER: case DRM_IOCTL_DROP_MASTER: return 0;
    case DRM_IOCTL_VERSION: {
        struct drm_version* a = arg;
        drmVersionPtr v = drmGetVersion(fd);
        if (!v) { errno = ENOMEM; return -1; }
        a->version_major = v->version_major; a->version_minor = v->version_minor;
        a->version_patchlevel = v->version_patchlevel;
        /* copy what fits (no NUL), report the full length: same two-call protocol as the kernel */
#define COPY_STR(f) do { size_t n = strlen(v->f), m = a->f##_len < n ? a->f##_len : n; \
        if (a->f && m) memcpy(a->f, v->f, m); a->f##_len = n; } while (0)
        COPY_STR(name); COPY_STR(date); COPY_STR(desc);
#undef COPY_STR
        drmFreeVersion(v); return 0;
    }
    case DRM_IOCTL_MODE_GETRESOURCES: {
        struct drm_mode_card_res* a = arg;
        drmModeResPtr r = drmModeGetResources(fd);   /* filtered for lessees */
        if (!r) return -1;
        /* two-call protocol: copy what fits, always report the total */
#define COPY_IDS(ptr, cnt, src, n) do { \
        uint32_t* out = (uint32_t*)(uintptr_t)a->ptr; \
        for (int i = 0; out && i < (n) && (uint32_t)i < a->cnt; i++) out[i] = (src)[i]; \
        a->cnt = (uint32_t)(n); } while (0)
        COPY_IDS(crtc_id_ptr, count_crtcs, r->crtcs, r->count_crtcs);
        COPY_IDS(connector_id_ptr, count_connectors, r->connectors, r->count_connectors);
        COPY_IDS(encoder_id_ptr, count_encoders, r->encoders, r->count_encoders);
#undef COPY_IDS
        a->count_fbs = 0;                            /* same as drmModeGetResources */
        a->min_width = r->min_width;   a->max_width = r->max_width;
        a->min_height = r->min_height; a->max_height = r->max_height;
        drmModeFreeResources(r); return 0;
    }
    case DRM_IOCTL_MODE_CREATE_LEASE: {
        struct drm_mode_create_lease* a = arg;
        if (a->object_count > 3 * MAX_PIPE) { errno = EINVAL; return -1; }
        uint32_t id = 0;
        int r = drmModeCreateLease(fd, (const uint32_t*)(uintptr_t)a->object_ids,
                                   (int)a->object_count, (int)a->flags, &id);
        if (r < 0) return -1;                      /* errno already set */
        a->lessee_id = id; a->fd = (uint32_t)r; return 0;
    }
    case DRM_IOCTL_MODE_LIST_LESSEES: {
        struct drm_mode_list_lessees* a = arg;
        if (a->pad) { errno = EINVAL; return -1; }
        drmModeLesseeListPtr l = drmModeListLessees(fd);
        if (!l) return -1;
        uint32_t* out = (uint32_t*)(uintptr_t)a->lessees_ptr;
        for (uint32_t i = 0; i < l->count && i < a->count_lessees; i++) out[i] = l->lessees[i];
        a->count_lessees = l->count;               /* total, as the kernel reports it */
        free(l); return 0;
    }
    case DRM_IOCTL_MODE_GET_LEASE: {
        struct drm_mode_get_lease* a = arg;
        if (a->pad) { errno = EINVAL; return -1; }
        drmModeObjectListPtr l = drmModeGetLease(fd);
        if (!l) return -1;
        uint32_t* out = (uint32_t*)(uintptr_t)a->objects_ptr;
        for (uint32_t i = 0; i < l->count && i < a->count_objects; i++) out[i] = l->objects[i];
        a->count_objects = l->count;
        free(l); return 0;
    }
    case DRM_IOCTL_MODE_REVOKE_LEASE:
        return drmModeRevokeLease(fd, ((struct drm_mode_revoke_lease*)arg)->lessee_id) ? -1 : 0;
    case DRM_IOCTL_WAIT_VBLANK: {
        union drm_wait_vblank* v = arg;
        int vp = vblank_pipe(fd, v->request.type);
        if (vp < 0) { errno = EINVAL; return -1; }
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        v->reply.type = 0; /* relative */
        v->reply.sequence = next_seq(vp);
        v->reply.tval_sec = (uint32_t)ts.tv_sec;
        v->reply.tval_usec = (uint32_t)(ts.tv_nsec / 1000);
        return 0;
    }
    }
    errno = ENOTTY; return -1;
}

static const char* ioctl_name(unsigned long req) {
#define N(x) case x: return #x
    switch (req) {
    N(DRM_IOCTL_VERSION); N(DRM_IOCTL_GET_CAP); N(DRM_IOCTL_SET_CLIENT_CAP);
    N(DRM_IOCTL_GET_MAGIC); N(DRM_IOCTL_AUTH_MAGIC); N(DRM_IOCTL_SET_MASTER); N(DRM_IOCTL_DROP_MASTER);
    N(DRM_IOCTL_GEM_CLOSE); N(DRM_IOCTL_PRIME_HANDLE_TO_FD); N(DRM_IOCTL_PRIME_FD_TO_HANDLE);
    N(DRM_IOCTL_WAIT_VBLANK); N(DRM_IOCTL_MODE_GETRESOURCES);
    N(DRM_IOCTL_MODE_GETCRTC); N(DRM_IOCTL_MODE_GETENCODER); N(DRM_IOCTL_MODE_GETCONNECTOR);
    N(DRM_IOCTL_MODE_GETPLANERESOURCES); N(DRM_IOCTL_MODE_GETPLANE);
    N(DRM_IOCTL_MODE_GETPROPERTY); N(DRM_IOCTL_MODE_OBJ_GETPROPERTIES); N(DRM_IOCTL_MODE_GETPROPBLOB);
    N(DRM_IOCTL_MODE_SETCRTC); N(DRM_IOCTL_MODE_PAGE_FLIP); N(DRM_IOCTL_MODE_ATOMIC);
    N(DRM_IOCTL_MODE_ADDFB); N(DRM_IOCTL_MODE_ADDFB2); N(DRM_IOCTL_MODE_RMFB);
    N(DRM_IOCTL_MODE_CREATE_DUMB); N(DRM_IOCTL_MODE_MAP_DUMB); N(DRM_IOCTL_MODE_DESTROY_DUMB);
    N(DRM_IOCTL_MODE_CREATE_LEASE); N(DRM_IOCTL_MODE_LIST_LESSEES);
    N(DRM_IOCTL_MODE_GET_LEASE); N(DRM_IOCTL_MODE_REVOKE_LEASE);
    default: return "?";
    }
#undef N
}

int drmIoctl(int fd, unsigned long req, void* arg) {
    if (!is_ours(fd)) {
        int r;
        do { r = ioctl(fd, req, arg); } while (r == -1 && (errno == EINTR || errno == EAGAIN));
        return r;
    }
    int r = drm_ioctl_fake(fd, req, arg);
    if (getenv("DRM_AHB_DEBUG")) {
        int e = errno;   /* fprintf may change it */
        fprintf(stderr, "[drm-ahb] ioctl fd=%d %s (nr 0x%x) = %d%s%s\n", fd, ioctl_name(req),
                (unsigned)_IOC_NR(req), r, r < 0 ? " " : "", r < 0 ? strerror(e) : "");
        errno = e;
    }
    return r;
}

/* direct ioctl() on a fake fd (requires LD_PRELOAD); everything else goes to the kernel */
#ifdef __BIONIC__
int ioctl(int fd, int request, ...) {
    va_list ap; va_start(ap, request);
    unsigned long req = (unsigned)request;
#else
int ioctl(int fd, unsigned long req, ...) {
    va_list ap; va_start(ap, req);
#endif
    void* arg = va_arg(ap, void*);
    va_end(ap);
    if (!in_ahb && _IOC_TYPE(req) == DRM_IOCTL_BASE && is_ours(fd)) return drmIoctl(fd, req, arg);
    return (int)syscall(SYS_ioctl, fd, req, arg);
}

/* libdrm 2.4.125 symbols used by KWin's DRM backend. The fake KMS has
 * g_npipe fixed CRTCs; provide compatible no-ops. */
int drmModeCloseFB(int fd, uint32_t buffer_id) { return drmModeRmFB(fd, buffer_id); }   /* frees the fb + its AHB reference */
uint32_t drmModeConnectorGetPossibleCrtcs(int fd, const drmModeConnector* c) {
    int p = c ? CONN_IDX(c->connector_id) : -1;
    return pipe_ok(fd, p) ? (1u << crtc_index(fd, p)) : 0;
}
int drmModeCrtcSetGamma(int fd, uint32_t crtc, uint32_t size,
        const uint16_t* r, const uint16_t* g, const uint16_t* b) {
    (void)fd; (void)crtc; (void)size; (void)r; (void)g; (void)b; return 0;
}
bool drmModeFormatModifierBlobIterNext(const drmModePropertyBlobRes* blob,
        drmModeFormatModifierIterator* it) { (void)blob; (void)it; return false; }
int drmModeObjectSetProperty(int fd, uint32_t obj, uint32_t type,
        uint32_t prop, uint64_t val) {
    (void)fd; (void)obj; (void)type; (void)prop; (void)val; return 0;
}

/* libdrm's vblank helper. The fake node answers immediately; a real fd keeps
 * the normal ioctl path. */
int drmWaitVBlank(int fd, drmVBlankPtr v) {
    if (!v) { errno = EINVAL; return -1; }
    if (!is_ours(fd))
        return ioctl(fd, DRM_IOCTL_WAIT_VBLANK, v);
    int vp = vblank_pipe(fd, v->request.type);
    if (vp < 0) { errno = EINVAL; return -1; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    v->reply.type = DRM_VBLANK_RELATIVE;
    v->reply.sequence = next_seq(vp);
    v->reply.tval_sec = (uint32_t)ts.tv_sec;
    v->reply.tval_usec = (uint32_t)(ts.tv_nsec / 1000);
    return 0;
}

/* ---- libdrm convenience wrappers (wlroots links these) ---- */
int drmModeCreateDumbBuffer(int fd, uint32_t width, uint32_t height, uint32_t bpp,
        uint32_t flags, uint32_t* handle, uint32_t* pitch, uint64_t* size) {
    if (!handle || !width || !height) { errno = EINVAL; return -EINVAL; }
    struct drm_mode_create_dumb c;
    memset(&c, 0, sizeof c);
    c.width = width; c.height = height; c.bpp = bpp; c.flags = flags;
    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) return -errno;
    *handle = c.handle;
    if (pitch) *pitch = c.pitch;
    if (size) *size = c.size;
    return 0;
}
int drmModeMapDumbBuffer(int fd, uint32_t handle, uint64_t* offset) {
    if (!offset) { errno = EINVAL; return -EINVAL; }
    struct drm_mode_map_dumb m;
    memset(&m, 0, sizeof m);
    m.handle = handle;
    if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &m)) return -errno;
    *offset = m.offset;
    return 0;
}
int drmModeDestroyDumbBuffer(int fd, uint32_t handle) {
    struct drm_mode_destroy_dumb d;
    memset(&d, 0, sizeof d);
    d.handle = handle;
    if (drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d)) return -errno;
    return 0;
}
/* ---- DRM leases (in-process: the lessee fd is only known to this process) ----
 * Pipes are strictly 1:1, so a lease must name the CRTC and the connector of each
 * pipe it takes; the primary plane is optional in the list and always included. */
static int lease_live(int i) {   /* caller holds mu */
    if (!leases[i].pipes) return 0;
    for (int k = 0; k < MAX_DEV; k++) if (devs[k] && devlease[k] == leases[i].id) return 1;
    return 0;
}
int drmModeCreateLease(int fd, const uint32_t* objects, int num_objects, int flags,
        uint32_t* lessee_id) {
    static uint32_t next_id = 1;
    if (!is_kms(fd) || fd_lease(fd) || !objects || num_objects <= 0 || !lessee_id ||
        (flags & ~(O_CLOEXEC | O_NONBLOCK))) return -(errno = EINVAL);
    mode_init();
    unsigned crtcs = 0, conns = 0, planes = 0;
    for (int i = 0; i < num_objects; i++) {
        unsigned* m; int p;
        if      ((p = CRTC_IDX(objects[i]))  >= 0) m = &crtcs;
        else if ((p = CONN_IDX(objects[i]))  >= 0) m = &conns;
        else if ((p = PLANE_IDX(objects[i])) >= 0) m = &planes;
        else return -(errno = EINVAL);
        if (*m & (1u << p)) return -(errno = EINVAL);      /* duplicate */
        *m |= 1u << p;
    }
    if (!crtcs || crtcs != conns || (planes & ~crtcs)) return -(errno = EINVAL);

    int lfd = eventfd(0, ((flags & O_CLOEXEC) ? EFD_CLOEXEC : 0) | ((flags & O_NONBLOCK) ? EFD_NONBLOCK : 0));
    if (lfd < 0) return -errno;

    int err = 0, slot = -1, dev = -1;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_PIPE; i++) {
        if (!lease_live(i)) { if (slot < 0) slot = i; }
        else if (leases[i].pipes & crtcs) err = EBUSY;
    }
    for (int i = 0; i < MAX_DEV; i++) if (!devs[i]) { dev = i; break; }
    if (!err && (slot < 0 || dev < 0)) err = ENOSPC;
    if (!err) {
        leases[slot].id = next_id++; leases[slot].pipes = crtcs;
        devs[dev] = lfd; devtype[dev] = DRM_NODE_PRIMARY; devlease[dev] = leases[slot].id;
        *lessee_id = leases[slot].id;
    }
    pthread_mutex_unlock(&mu);
    if (err) { close(lfd); return -(errno = err); }
    return lfd;
}
drmModeLesseeListPtr drmModeListLessees(int fd) {
    if (!is_kms(fd) || fd_lease(fd)) { errno = EINVAL; return NULL; }
    drmModeLesseeListPtr r = calloc(1, sizeof *r + MAX_PIPE * sizeof(uint32_t));
    if (!r) return NULL;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_PIPE; i++) if (lease_live(i)) r->lessees[r->count++] = leases[i].id;
    pthread_mutex_unlock(&mu);
    return r;
}
drmModeObjectListPtr drmModeGetLease(int fd) {
    if (!is_kms(fd)) { errno = EINVAL; return NULL; }
    unsigned m = fd_pipes(fd);
    drmModeObjectListPtr r = calloc(1, sizeof *r + 3 * MAX_PIPE * sizeof(uint32_t));
    if (!r) return NULL;
    for (int p = 0; p < MAX_PIPE; p++) if ((m >> p) & 1u) {
        r->objects[r->count++] = CRTC_BASE + (uint32_t)p;
        r->objects[r->count++] = CONN_BASE + (uint32_t)p;
        r->objects[r->count++] = PLANE_BASE + (uint32_t)p;
    }
    return r;
}
int drmModeRevokeLease(int fd, uint32_t id) {
    if (!is_kms(fd) || fd_lease(fd)) return -(errno = EINVAL);
    int found = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAX_PIPE; i++)
        if (leases[i].id == id && lease_live(i)) { leases[i].pipes = 0; found = 1; }
    pthread_mutex_unlock(&mu);
    return found ? 0 : -(errno = ENOENT);
}

static int present(int pipe, uint32_t fb_id);
/* Present an AHardwareBuffer through the fake KMS path. Used by WSI layers
 * (Vulkan display surface) that only know the AHB, not a libdrm fb. */
int drm_ahb_present_output(AHardwareBuffer* ahb, uint32_t w, uint32_t h, uint32_t fourcc, uint32_t output) {
    static int fd = -2;
    static uint32_t prev_fb[MAX_PIPE];
    mode_init();
    if (!ahb || output >= (uint32_t)g_npipe) { errno = EINVAL; return -1; }
    if (fd == -2) fd = dev_open(DRM_NODE_PRIMARY);
    if (fd < 0) return -1;

    AHardwareBuffer_Desc d;
    AHardwareBuffer_describe(ahb, &d);
    if (!w) w = d.width;
    if (!h) h = d.height;
    uint32_t pitch = d.stride * 4;
    /* Register the AHB as a foreign bo so AddFB can find it by handle. Keep a
     * small cache because a swapchain presents the same images repeatedly. */
    uint32_t handle = 0;
    for (int i = 0; i < 16; i++)
        if (g_present_cache[i].ahb == ahb) { handle = g_present_cache[i].handle; break; }
    if (!handle) {
        int h = drm_ahb_register(ahb, (uint32_t)(uintptr_t)ahb);
        if (h < 0) return -1;
        handle = (uint32_t)h;
        for (int i = 0; i < 16; i++)
            if (!g_present_cache[i].ahb) {
                g_present_cache[i].ahb = ahb; g_present_cache[i].handle = handle; break;
            }
    }

    uint32_t hs[4] = { handle }, ps[4] = { pitch }, os[4] = { 0 };
    uint64_t mods[4] = { DRM_FORMAT_MOD_LINEAR };
    uint32_t fb = 0;
    if (drmModeAddFB2WithModifiers(fd, w, h, fourcc ? fourcc : DRM_FORMAT_XRGB8888,
                                   hs, ps, os, mods, &fb, 0)) {
        return -1;
    }
    int r = present((int)output, fb);
    if (prev_fb[output]) drmModeRmFB(fd, prev_fb[output]);
    prev_fb[output] = fb;
    return r;
}
int drm_ahb_present(AHardwareBuffer* ahb, uint32_t w, uint32_t h, uint32_t fourcc) {
    return drm_ahb_present_output(ahb, w, h, fourcc, 0);
}

/* ---- mmap for dumb buffers (requires LD_PRELOAD) ---- */
void* mmap(void* a, size_t l, int p, int f, int fd, off_t o) {
    static void* (*real)(void*, size_t, int, int, int, off_t);
    if (!in_ahb && fd >= 0 && is_ours(fd)) {
        uint32_t hd = (uint32_t)((uint64_t)o >> MAP_SHIFT);
        AHardwareBuffer* ahb = NULL; void* m = NULL;
        pthread_mutex_lock(&mu);
        bo_t* b = bo_get(hd);
        if (b) { ahb = b->ahb; m = b->map; }
        pthread_mutex_unlock(&mu);
        if (!ahb) { errno = EINVAL; return MAP_FAILED; }
        if (!m) {
            void* np = NULL;
            in_ahb = 1;   /* mmap performed by gralloc in lock() goes directly to libc */
            int rc = AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
                         AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, NULL, &np);
            in_ahb = 0;
            if (rc || !np) { errno = EINVAL; return MAP_FAILED; }
            pthread_mutex_lock(&mu);
            b = bo_get(hd);
            if (b && b->ahb == ahb) b->map = np;
            pthread_mutex_unlock(&mu);
            m = np;
        }
        return m;
    }
    if (!real) real = dlsym(RTLD_NEXT, "mmap");
    return real(a, l, p, f, fd, o);
}
void* mmap64(void* a, size_t l, int p, int f, int fd, off64_t o) { return mmap(a, l, p, f, fd, (off_t)o); }
int munmap(void* a, size_t l) {
    static int (*real)(void*, size_t);
    if (!in_ahb) {
        AHardwareBuffer* ahb = NULL;
        pthread_mutex_lock(&mu);
        for (int i = 1; i <= MAX_BO; i++)
            if (bos[i].ahb && bos[i].map == a) { ahb = bos[i].ahb; bos[i].map = NULL; break; }
        pthread_mutex_unlock(&mu);
        if (ahb) { in_ahb = 1; AHardwareBuffer_unlock(ahb, NULL); in_ahb = 0; return 0; }
    }
    if (!real) real = dlsym(RTLD_NEXT, "munmap");
    return real(a, l);
}

/* ---- fake KMS ---- */
static uint32_t* one_id(uint32_t id) { uint32_t* p = malloc(4); if (p) *p = id; return p; }

static uint32_t* id_list(uint32_t base, unsigned mask) {
    uint32_t* p = calloc(MAX_PIPE, sizeof(uint32_t));
    if (p) for (int i = 0, n = 0; i < g_npipe; i++) if ((mask >> i) & 1u) p[n++] = base + (uint32_t)i;
    return p;
}

drmModeResPtr drmModeGetResources(int fd) {
    if (!is_kms(fd)) { errno = EINVAL; return NULL; }
    mode_init();
    drmModeResPtr r = calloc(1, sizeof *r);
    if (!r) return NULL;
    unsigned m = fd_pipes(fd);
    r->count_crtcs = r->count_connectors = r->count_encoders = __builtin_popcount(m);
    r->crtcs = id_list(CRTC_BASE, m); r->connectors = id_list(CONN_BASE, m); r->encoders = id_list(ENC_BASE, m);
    r->min_width = r->min_height = 1; r->max_width = r->max_height = 16384;
    return r;
}
void drmModeFreeResources(drmModeResPtr r) {
    if (!r) return;
    free(r->fbs); free(r->crtcs); free(r->connectors); free(r->encoders); free(r);
}
drmModeConnectorPtr drmModeGetConnector(int fd, uint32_t id) {
    int p = CONN_IDX(id);
    if (!is_kms(fd) || !pipe_ok(fd, p)) { errno = ENOENT; return NULL; }
    edid_blob_id(p);
    drmModeConnectorPtr c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->connector_id = id; c->encoder_id = ENC_BASE + (uint32_t)p;
    /* type_id must be unique per type: Xorg names outputs "Virtual-<type_id>" */
    c->connector_type = DRM_MODE_CONNECTOR_VIRTUAL; c->connector_type_id = (uint32_t)p + 1;
    c->connection = DRM_MODE_CONNECTED; c->subpixel = DRM_MODE_SUBPIXEL_UNKNOWN;
    c->mmWidth = g_mode[p].hdisplay * 254 / 4200; c->mmHeight = g_mode[p].vdisplay * 254 / 4200;
    c->count_modes = 1; c->modes = malloc(sizeof g_mode[p]);
    if (c->modes) memcpy(c->modes, &g_mode[p], sizeof g_mode[p]);
    c->count_encoders = 1; c->encoders = one_id(ENC_BASE + (uint32_t)p);
    /* CRTC_ID / EDID / DPMS / link-status, same values as drmModeObjectGetProperties */
    conn_fill_props(p, c);
    return c;
}
const char* drmModeGetConnectorTypeName(uint32_t t) {
    switch (t) {
    case DRM_MODE_CONNECTOR_Unknown: return "Unknown";
    case DRM_MODE_CONNECTOR_VGA: return "VGA";
    case DRM_MODE_CONNECTOR_DVII: return "DVI-I";
    case DRM_MODE_CONNECTOR_DVID: return "DVI-D";
    case DRM_MODE_CONNECTOR_DVIA: return "DVI-A";
    case DRM_MODE_CONNECTOR_Composite: return "Composite";
    case DRM_MODE_CONNECTOR_SVIDEO: return "SVIDEO";
    case DRM_MODE_CONNECTOR_LVDS: return "LVDS";
    case DRM_MODE_CONNECTOR_Component: return "Component";
    case DRM_MODE_CONNECTOR_9PinDIN: return "9PinDIN";
    case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
    case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
    case DRM_MODE_CONNECTOR_HDMIB: return "HDMI-B";
    case DRM_MODE_CONNECTOR_TV: return "TV";
    case DRM_MODE_CONNECTOR_eDP: return "eDP";
    case DRM_MODE_CONNECTOR_VIRTUAL: return "Virtual";
    case DRM_MODE_CONNECTOR_DSI: return "DSI";
    case DRM_MODE_CONNECTOR_DPI: return "DPI";
#ifdef DRM_MODE_CONNECTOR_WRITEBACK
    case DRM_MODE_CONNECTOR_WRITEBACK: return "Writeback";
#endif
    default: return "Unknown";
    }
}
drmModeConnectorPtr drmModeGetConnectorCurrent(int fd, uint32_t id) { return drmModeGetConnector(fd, id); }
void drmModeFreeConnector(drmModeConnectorPtr c) {
    if (!c) return;
    free(c->modes); free(c->props); free(c->prop_values); free(c->encoders); free(c);
}
drmModeEncoderPtr drmModeGetEncoder(int fd, uint32_t id) {
    int p = ENC_IDX(id);
    if (!is_kms(fd) || !pipe_ok(fd, p)) { errno = ENOENT; return NULL; }
    drmModeEncoderPtr e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->encoder_id = id; e->encoder_type = DRM_MODE_ENCODER_VIRTUAL;
    e->crtc_id = CRTC_BASE + (uint32_t)p; e->possible_crtcs = 1u << crtc_index(fd, p);
    return e;
}
void drmModeFreeEncoder(drmModeEncoderPtr e) { free(e); }

drmModeCrtcPtr drmModeGetCrtc(int fd, uint32_t id) {
    int p = CRTC_IDX(id);
    if (!is_kms(fd) || !pipe_ok(fd, p)) { errno = ENOENT; return NULL; }
    drmModeCrtcPtr c = calloc(1, sizeof *c);
    if (!c) return NULL;
    pthread_mutex_lock(&mu);
    c->buffer_id = crtc_fb[p];
    pthread_mutex_unlock(&mu);
    c->crtc_id = id; c->mode_valid = 1; c->mode = g_mode[p];
    c->width = g_mode[p].hdisplay; c->height = g_mode[p].vdisplay;
    return c;
}
void drmModeFreeCrtc(drmModeCrtcPtr c) { free(c); }


/* ---- framebuffers ---- */
int drmModeAddFB2WithModifiers(int fd, uint32_t w, uint32_t h, uint32_t fmt, const uint32_t hs[4],
        const uint32_t pitches[4], const uint32_t offs[4], const uint64_t mods[4],
        uint32_t* id, uint32_t flags) {
    (void)fd; (void)flags;
    /* The AHB backing is a single 32-bit plane, linear/undefined modifier and
     * no offset. Reject anything else instead of silently importing the wrong
     * memory. */
    if (!id || w == 0 || h == 0 || !hs || !pitches || !hs[0]) {
        errno = EINVAL; return -1;
    }
    if (fmt != DRM_FORMAT_XRGB8888 && fmt != DRM_FORMAT_ARGB8888 &&
        fmt != DRM_FORMAT_XBGR8888 && fmt != DRM_FORMAT_ABGR8888) {
        errno = EINVAL; return -1;
    }
    if (pitches[0] < w * 4) { errno = EINVAL; return -1; }
    if ((offs && offs[0]) || (mods && mods[0] != DRM_FORMAT_MOD_LINEAR &&
                              mods[0] != DRM_FORMAT_MOD_INVALID)) {
        errno = EINVAL; return -1;
    }
    for (int i = 1; i < 4; i++)
        if (hs[i] || pitches[i] || (offs && offs[i])) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&mu);
    int r = -1;
    bo_t* bb = bo_lookup(hs[0]);
    if (!bb) {
        if (getenv("DRM_AHB_DEBUG")) fprintf(stderr, "[drm-ahb] AddFB: unknown handle 0x%x\n", hs[0]);
        errno = EINVAL;
    } else {
        static uint32_t next = FB_BASE;
        for (int i = 0; i < MAX_FB; i++) if (!fbs[i].id) {
            fbs[i] = (fb_t){ next, w, h, fmt, pitches[0], (uint32_t)(bb - bos) };
            /* like the kernel, the fb keeps the buffer alive after the GEM handle is closed */
            fbs[i].ahb = bb->ahb; fbs[i].bw = bb->w; fbs[i].bh = bb->h;
            if (bb->ahb) AHardwareBuffer_acquire(bb->ahb);
            *id = next++; r = 0; break;
        }
        if (r) errno = ENOMEM;
    }
    pthread_mutex_unlock(&mu);
    return r;
}
int drmModeAddFB2(int fd, uint32_t w, uint32_t h, uint32_t fmt, const uint32_t hs[4],
        const uint32_t p[4], const uint32_t o[4], uint32_t* id, uint32_t flags) {
    return drmModeAddFB2WithModifiers(fd, w, h, fmt, hs, p, o, NULL, id, flags);
}
int drmModeAddFB(int fd, uint32_t w, uint32_t h, uint8_t depth, uint8_t bpp, uint32_t pitch,
        uint32_t handle, uint32_t* id) {
    /* legacy depth/bpp -> fourcc, as the kernel does; only the 32-bit formats exist here */
    uint32_t fmt = (bpp == 32 && depth == 24) ? DRM_FORMAT_XRGB8888 :
                   (bpp == 32 && depth == 32) ? DRM_FORMAT_ARGB8888 : 0;
    if (!fmt) {
        if (getenv("DRM_AHB_DEBUG")) fprintf(stderr, "[drm-ahb] AddFB: unsupported depth %u bpp %u\n", depth, bpp);
        errno = EINVAL; return -1;
    }
    uint32_t hs[4] = { handle }, p[4] = { pitch }, o[4] = { 0 };
    return drmModeAddFB2WithModifiers(fd, w, h, fmt, hs, p, o, NULL, id, 0);
}
int drmModeRmFB(int fd, uint32_t id) {
    (void)fd;
    AHardwareBuffer* a = NULL; int found = 0;
    pthread_mutex_lock(&mu);
    fb_t* f = fb_get(id);
    if (f) { found = 1; a = f->ahb; memset(f, 0, sizeof *f); }
    pthread_mutex_unlock(&mu);
    if (a) { in_ahb = 1; AHardwareBuffer_release(a); in_ahb = 0; }
    if (!found) { errno = ENOENT; return -1; }
    return 0;
}
drmModeFBPtr drmModeGetFB(int fd, uint32_t id) {
    (void)fd;
    drmModeFBPtr o = NULL;
    pthread_mutex_lock(&mu);
    fb_t* f = fb_get(id);
    if (f && (o = calloc(1, sizeof *o))) {
        o->fb_id = f->id; o->width = f->w; o->height = f->h;
        o->pitch = f->pitch; o->bpp = 32; o->depth = 24; o->handle = f->handle;
    }
    pthread_mutex_unlock(&mu);
    return o;
}
void drmModeFreeFB(drmModeFBPtr f) { free(f); }

/* ---- flip: where the frame lands ---- */
static int present(int pipe, uint32_t fb_id) {
    AHardwareBuffer* ahb = NULL; uint32_t w = 0, h = 0;
    pthread_mutex_lock(&mu);
    fb_t* f = fb_get(fb_id);
    if (f) { ahb = f->ahb; w = f->bw; h = f->bh; crtc_fb[pipe] = fb_id; g_last_fmt[pipe] = g_last_fmt_any = f->fmt; }
    pthread_mutex_unlock(&mu);
    if (!f) { errno = ENOENT; return -1; }
    if (!ahb) return 0;             /* fd-backed import: no AHB for the sink */
    sink_autoload();
    if (g_sink2) g_sink2(ahb, w, h, (uint32_t)pipe, g_sink2_ud);
    else if (g_sink && pipe == 0) g_sink(ahb, w, h, g_sink_ud);   /* legacy sink: output 0 only */
    return 0;
}
static int pipe_ok_locked(unsigned mask, int p) { return p >= 0 && ((mask >> p) & 1u); }
static uint32_t fd_lease_locked(int fd) {
    for (int i = 0; i < MAX_DEV; i++) if (devs[i] == fd) return devlease[i];
    return 0;
}
static void push_event(void* user, uint32_t crtc, int pipe, uint32_t lease) {   /* caller holds mu */
    if (ev_cnt == 32) { ev_head = (ev_head + 1) % 32; ev_cnt--; }
    evq[(ev_head + ev_cnt++) % 32] = (ev_t){ (uint64_t)(uintptr_t)user, crtc, next_seq(pipe), now_ns(), lease };
}
int drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y,
        uint32_t* conns, int n, drmModeModeInfoPtr mode) {
    (void)x; (void)y; (void)conns; (void)n; (void)mode;
    int p = CRTC_IDX(crtc);
    if (!is_kms(fd) || !pipe_ok(fd, p)) { errno = ENOENT; return -1; }
    return fb ? present(p, fb) : 0;
}
int drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void* user) {
    int p = CRTC_IDX(crtc);
    if (!is_kms(fd) || !pipe_ok(fd, p)) { errno = ENOENT; return -1; }
    if (present(p, fb)) return -1;
    if (flags & DRM_MODE_PAGE_FLIP_EVENT) {
        pthread_mutex_lock(&mu);
        push_event(user, crtc, p, fd_lease_locked(fd));
        pthread_mutex_unlock(&mu);
        uint64_t one = 1; (void)!write(fd, &one, 8);
    }
    return 0;
}
int drmHandleEvent(int fd, drmEventContextPtr ctx) {
    uint64_t c; (void)!read(fd, &c, 8);
    uint32_t lease = fd_lease(fd);
    for (;;) {
        ev_t e; int k;
        pthread_mutex_lock(&mu);
        for (k = 0; k < ev_cnt && evq[(ev_head + k) % 32].lease != lease; k++) {}
        if (k == ev_cnt) { pthread_mutex_unlock(&mu); break; }
        e = evq[(ev_head + k) % 32];       /* only this fd's events: close the gap */
        for (; k + 1 < ev_cnt; k++) evq[(ev_head + k) % 32] = evq[(ev_head + k + 1) % 32];
        ev_cnt--;
        pthread_mutex_unlock(&mu);
        unsigned s = (unsigned)(e.ns / 1000000000ull), us = (unsigned)(e.ns % 1000000000ull / 1000);
        void* u = (void*)(uintptr_t)e.user;
        if (ctx->version >= 3 && ctx->page_flip_handler2) ctx->page_flip_handler2(fd, e.seq, s, us, e.crtc, u);
        else if (ctx->page_flip_handler) ctx->page_flip_handler(fd, e.seq, s, us, u);
    }
    return 0;
}

/* ---- replaces /dev/dri nodes: intercepted open/close/dup (requires LD_PRELOAD) ---- */
/* DRM_AHB_NODE=card9,renderD199 : only these nodes are fake (the rest of /dev/dri remains real).
 * Unset: any card or renderD node is replaced. */
static int node_for(const char* prefix, const char* dflt, char* out, size_t n) {
    const char* e = getenv("DRM_AHB_NODE");
    size_t pl = strlen(prefix);
    if (!e || !*e) { snprintf(out, n, "%s", dflt); return 1; }
    for (const char* t = e; *t;) {
        const char* c = strchr(t, ',');
        size_t tl = c ? (size_t)(c - t) : strlen(t);
        if (tl >= pl && tl < n && !strncmp(t, prefix, pl)) { memcpy(out, t, tl); out[tl] = 0; return 1; }
        t += tl; if (*t == ',') t++;
    }
    return 0;
}
static int is_drm_path(const char* p) {
    if (!p || strncmp(p, "/dev/dri/", 9)) return 0;
    p += 9;
    const char* e = getenv("DRM_AHB_NODE");
    if (!e || !*e) return !strncmp(p, "card", 4) || !strncmp(p, "renderD", 7);
    size_t l = strlen(p);
    for (const char* t = e; *t;) {
        const char* c = strchr(t, ',');
        size_t tl = c ? (size_t)(c - t) : strlen(t);
        if (tl == l && !strncmp(t, p, l)) return 1;
        t += tl; if (*t == ',') t++;
    }
    return 0;
}
static int path_type(const char* p) {
    return !strncmp(p + 9, "renderD", 7) ? DRM_NODE_RENDER : DRM_NODE_PRIMARY;
}

/* ---- B. close / dup / fcntl ---- */
int close(int fd) {
    REAL(int, close, (int));
    dev_unregister(fd);          /* înainte de close, ca să nu ștergi un fd refolosit de alt thread */
    return real(fd);
}
int dup(int oldfd) {
    REAL(int, dup, (int));
    int t = node_type(oldfd); uint32_t l = fd_lease(oldfd); int r = real(oldfd);
    if (r >= 0 && t >= 0) dev_register_l(r, t, l);
    return r;
}
int dup2(int oldfd, int newfd) {
    REAL(int, dup2, (int, int));
    int t = node_type(oldfd); uint32_t l = fd_lease(oldfd); int r = real(oldfd, newfd);
    if (r >= 0 && oldfd != newfd) {
        dev_unregister(r);                       /* newfd a fost înlocuit */
        if (t >= 0) dev_register_l(r, t, l);
    }
    return r;
}
int dup3(int oldfd, int newfd, int flags) {
    REAL(int, dup3, (int, int, int));
    int t = node_type(oldfd); uint32_t l = fd_lease(oldfd); int r = real(oldfd, newfd, flags);
    if (r >= 0) {
        dev_unregister(r);
        if (t >= 0) dev_register_l(r, t, l);
    }
    return r;
}
int fcntl(int fd, int cmd, ...) {
    REAL(int, fcntl, (int, int, ...));
    va_list ap; va_start(ap, cmd);
    long a = 0;
    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC || cmd == F_SETFD || cmd == F_SETFL ||
        cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW) {
        a = va_arg(ap, long);
    }
    va_end(ap);
    int r = real(fd, cmd, a);
    if (r >= 0 && (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC)) {
        int t = node_type(fd);
        if (t >= 0) dev_register_l(r, t, fd_lease(fd));
    }
    return r;
}

/* ---- C. open / access ---- */
static int real_open(const char* p, int fl, mode_t m) {
    REAL(int, open, (const char*, int, ...));
    return real(p, fl, m);
}
static int real_open64(const char* p, int fl, mode_t m) {
    REAL(int, open64, (const char*, int, ...));
    return real(p, fl, m);
}
int open(const char* p, int fl, ...) {
    mode_t m = 0;
    if (fl & (O_CREAT | O_TMPFILE)) { va_list ap; va_start(ap, fl); m = va_arg(ap, mode_t); va_end(ap); }
    if (is_drm_path(p)) return dev_open(path_type(p));
    return real_open(p, fl, m);
}
int open64(const char* p, int fl, ...) {
    mode_t m = 0;
    if (fl & (O_CREAT | O_TMPFILE)) { va_list ap; va_start(ap, fl); m = va_arg(ap, mode_t); va_end(ap); }
    if (is_drm_path(p)) return dev_open(path_type(p));
    return real_open64(p, fl, m);
}
int __open_2(const char* p, int fl) {
    REAL(int, __open_2, (const char*, int));
    if (is_drm_path(p)) return dev_open(path_type(p));
    return real(p, fl);
}
int openat(int dfd, const char* p, int fl, ...) {
    REAL(int, openat, (int, const char*, int, ...));
    mode_t m = 0;
    if (fl & (O_CREAT | O_TMPFILE)) { va_list ap; va_start(ap, fl); m = va_arg(ap, mode_t); va_end(ap); }
    if (is_drm_path(p)) return dev_open(path_type(p));
    return real(dfd, p, fl, m);
}
int __openat_2(int dfd, const char* p, int fl) {
    REAL(int, __openat_2, (int, const char*, int));
    if (is_drm_path(p)) return dev_open(path_type(p));
    return real(dfd, p, fl);
}
int access(const char* p, int mode) {
    REAL(int, access, (const char*, int));
    if (is_drm_path(p)) return 0;
    return real(p, mode);
}

/* ---- device enumeration (wlroots / Mesa / weston) ---- */
struct dev_blob {
    drmDevice d;
    char* nodes[DRM_NODE_MAX];
    char names[DRM_NODE_MAX][64];
    drmPlatformBusInfo bus;
    drmPlatformDeviceInfo info;
    char* compat[2];
};
static drmDevicePtr dev_new(void) {
    struct dev_blob* b = calloc(1, sizeof *b);
    if (!b) return NULL;
    int avail = 0; char nm[64];
    if (node_for("card", "card0", nm, sizeof nm)) {
        snprintf(b->names[DRM_NODE_PRIMARY], 64, "/dev/dri/%s", nm);
        b->nodes[DRM_NODE_PRIMARY] = b->names[DRM_NODE_PRIMARY]; avail |= 1 << DRM_NODE_PRIMARY;
    }
    if (node_for("renderD", "renderD128", nm, sizeof nm)) {
        snprintf(b->names[DRM_NODE_RENDER], 64, "/dev/dri/%s", nm);
        b->nodes[DRM_NODE_RENDER] = b->names[DRM_NODE_RENDER]; avail |= 1 << DRM_NODE_RENDER;
    }
    snprintf(b->bus.fullname, sizeof b->bus.fullname, "ahb");
    b->compat[0] = "generic,ahb";
    b->info.compatible = b->compat;
    b->d.nodes = b->nodes;
    b->d.available_nodes = avail;
    b->d.bustype = DRM_BUS_PLATFORM;
    b->d.businfo.platform = &b->bus;
    b->d.deviceinfo.platform = &b->info;
    return &b->d;
}
int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max) {
    (void)flags;
    if (!devices || max < 1) return 1;

    drmDevicePtr dev = dev_new();
    if (!dev) return -ENOMEM;

    devices[0] = dev;
    return 1;
}

int drmGetDevices(drmDevicePtr devices[], int max) {
    return drmGetDevices2(0, devices, max);
}
int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr* out) {
    (void)flags;
    if (!is_ours(fd)) return -ENODEV;
    *out = dev_new();
    return *out ? 0 : -ENOMEM;
}
int drmGetDevice(int fd, drmDevicePtr* out) { return drmGetDevice2(fd, 0, out); }
void drmFreeDevice(drmDevicePtr* d) { if (d) { free(*d); *d = NULL; } }
void drmFreeDevices(drmDevicePtr devs[], int n) { for (int i = 0; i < n; i++) drmFreeDevice(&devs[i]); }

int drmDevicesEqual(drmDevicePtr a, drmDevicePtr b) {
    if (a == b) return 1;
    if (!a || !b || a->bustype != b->bustype) return 0;
    for (int i = 0; i < DRM_NODE_MAX; i++)
        if ((a->available_nodes & (1 << i)) && (b->available_nodes & (1 << i)) &&
            !strcmp(a->nodes[i], b->nodes[i])) return 1;
    return 0;
}

/* ---- D. stat* ---- */
#include <sys/sysmacros.h>
static int fake_stat(const char* p, struct stat* st) {
    const char* r_ = strstr(p, "renderD"); const char* c_ = strstr(p, "card");
    unsigned minor = r_ ? (unsigned)atoi(r_ + 7) : c_ ? (unsigned)atoi(c_ + 4) : 0;
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFCHR | 0666; st->st_rdev = makedev(226, minor);
    st->st_nlink = 1; st->st_ino = 1000 + minor; st->st_blksize = 4096;
    return 0;
}

/* For VK_EXT_physical_device_drm: same major/minor that fake_stat() reports.
 * type: DRM_NODE_PRIMARY (0) or DRM_NODE_RENDER (2). Returns 0 if the node is absent. */
int drm_ahb_node_ids(int type, int64_t* maj, int64_t* min) {
    char nm[64];
    struct stat st;
    int render = type == DRM_NODE_RENDER;
    if (!node_for(render ? "renderD" : "card", render ? "renderD128" : "card0", nm, sizeof nm))
        return 0;
    fake_stat(nm, &st);
    *maj = major(st.st_rdev);
    *min = minor(st.st_rdev);
    return 1;
}

/* For VK_EXT_acquire_drm_display: first connector visible on this fd, 0 if fd is not KMS. */
uint32_t drm_ahb_first_connector(int fd) {
    drmModeResPtr r = drmModeGetResources(fd);
    if (!r) return 0;
    uint32_t id = r->count_connectors > 0 ? r->connectors[0] : 0;
    drmModeFreeResources(r);
    return id;
}

int stat(const char* p, struct stat* st) {
    REAL(int, stat, (const char*, struct stat*));
    if (is_drm_path(p)) return fake_stat(p, st);
    return real(p, st);
}
int lstat(const char* p, struct stat* st) {
    REAL(int, lstat, (const char*, struct stat*));
    if (is_drm_path(p)) return fake_stat(p, st);
    return real(p, st);
}
int fstatat(int dfd, const char* p, struct stat* st, int fl) {
    REAL(int, fstatat, (int, const char*, struct stat*, int));
    if (is_drm_path(p)) return fake_stat(p, st);
    return real(dfd, p, st, fl);
}
int fstat(int fd, struct stat* st) {
    REAL(int, fstat, (int, struct stat*));
    int t = node_type(fd);
    if (t >= 0) {
        char nm[64], path[96];
        node_name(t, nm, sizeof nm);
        snprintf(path, sizeof path, "/dev/dri/%s", nm);
        return fake_stat(path, st);
    }
    return real(fd, st);
}

/* ================= KMS atomic: planes, properties, blobs, commit ================= */
#include <drm_fourcc.h>

typedef struct { uint32_t id; const char* name; uint32_t flags; uint64_t lo, hi; } pdef_t;
static const pdef_t pdefs[] = {
    { PL_TYPE, "type",   DRM_MODE_PROP_ENUM | DRM_MODE_PROP_IMMUTABLE, 0, 0 },
    { PL_FB,   "FB_ID",  DRM_MODE_PROP_OBJECT, DRM_MODE_OBJECT_FB, 0 },
    { PL_CRTC, "CRTC_ID", DRM_MODE_PROP_OBJECT, DRM_MODE_OBJECT_CRTC, 0 },
    { PL_SX,   "SRC_X",  DRM_MODE_PROP_RANGE, 0, UINT32_MAX },
    { PL_SY,   "SRC_Y",  DRM_MODE_PROP_RANGE, 0, UINT32_MAX },
    { PL_SW,   "SRC_W",  DRM_MODE_PROP_RANGE, 0, UINT32_MAX },
    { PL_SH,   "SRC_H",  DRM_MODE_PROP_RANGE, 0, UINT32_MAX },
    { PL_CX,   "CRTC_X", DRM_MODE_PROP_SIGNED_RANGE, (uint64_t)(int64_t)INT32_MIN, INT32_MAX },
    { PL_CY,   "CRTC_Y", DRM_MODE_PROP_SIGNED_RANGE, (uint64_t)(int64_t)INT32_MIN, INT32_MAX },
    { PL_CW,   "CRTC_W", DRM_MODE_PROP_RANGE, 0, INT32_MAX },
    { PL_CH,   "CRTC_H", DRM_MODE_PROP_RANGE, 0, INT32_MAX },
    { PL_IN_FORMATS, "IN_FORMATS", DRM_MODE_PROP_BLOB, 0, 0 },
    { PL_ZPOS, "zpos",   DRM_MODE_PROP_RANGE, 0, 1 },
    { PL_ALPHA, "alpha", DRM_MODE_PROP_RANGE, 0, 0xffff },
    { PL_ROTATION, "rotation", DRM_MODE_PROP_BITMASK, 0, 15 },
    { PL_BLEND, "pixel blend mode", DRM_MODE_PROP_ENUM, 0, 2 },
    { CR_ACTIVE, "ACTIVE",  DRM_MODE_PROP_RANGE, 0, 1 },
    { CR_MODE,   "MODE_ID", DRM_MODE_PROP_BLOB, 0, 0 },
    { CN_CRTC,   "CRTC_ID", DRM_MODE_PROP_OBJECT, DRM_MODE_OBJECT_CRTC, 0 },
    { CN_EDID,   "EDID",    DRM_MODE_PROP_BLOB, 0, 0 },
    { CN_DPMS,   "DPMS",    DRM_MODE_PROP_ENUM, 0, 3 },
    { CN_LINK,   "link-status", DRM_MODE_PROP_ENUM, 0, 1 },
};

typedef struct {
    uint32_t fb, crtc, sx, sy, sw, sh, cw, ch; int32_t cx, cy;
    uint32_t active, mode, conn_crtc, conn_dpms;
    uint32_t zpos, alpha, rotation, blend;
} kms_t;
static kms_t kms[MAX_PIPE] = { [0 ... MAX_PIPE - 1] = { .alpha = 0xffff, .rotation = 1 } };
static uint32_t g_informats_id;
static uint32_t g_edid_id[MAX_PIPE];

/* 128-byte EDID base block for the virtual output. One detailed timing
 * descriptor matches g_mode[pipe], plus monitor-range and product-name descriptors. */
static void edid_put_dtd(uint8_t* d, const drmModeModeInfo* m, uint32_t hmm, uint32_t vmm,
                         uint8_t flags) {
    uint32_t pc = m->clock / 10;                 /* EDID: 10 kHz units */
    uint32_t hblank = m->htotal - m->hdisplay;
    uint32_t vblank = m->vtotal - m->vdisplay;
    uint32_t hso = m->hsync_start - m->hdisplay;
    uint32_t hsp = m->hsync_end - m->hsync_start;
    uint32_t vso = m->vsync_start - m->vdisplay;
    uint32_t vsp = m->vsync_end - m->vsync_start;
    d[0] = pc & 0xff; d[1] = (pc >> 8) & 0xff;
    d[2] = m->hdisplay & 0xff; d[3] = hblank & 0xff;
    d[4] = ((m->hdisplay >> 8) & 0xf) << 4 | ((hblank >> 8) & 0xf);
    d[5] = m->vdisplay & 0xff; d[6] = vblank & 0xff;
    d[7] = ((m->vdisplay >> 8) & 0xf) << 4 | ((vblank >> 8) & 0xf);
    d[8] = hso & 0xff; d[9] = hsp & 0xff;
    d[10] = ((vso & 0xf) << 4) | (vsp & 0xf);
    d[11] = ((hso >> 8) & 0x3) << 6 | ((hsp >> 8) & 0x3) << 4 |
            ((vso >> 4) & 0x3) << 2 | ((vsp >> 4) & 0x3);
    d[12] = hmm & 0xff; d[13] = vmm & 0xff;
    d[14] = ((hmm >> 8) & 0xf) << 4 | ((vmm >> 8) & 0xf);
    d[15] = 0; d[16] = 0; d[17] = flags;
}
static uint32_t edid_blob_id(int pi) {
    mode_init();
    if (pi < 0 || pi >= MAX_PIPE) return 0;
    if (g_edid_id[pi]) return g_edid_id[pi];
    const drmModeModeInfo* m = &g_mode[pi];
    uint32_t hmm = m->hdisplay * 254 / 4200;
    uint32_t vmm = m->vdisplay * 254 / 4200;
    if (!hmm) hmm = 1;
    if (!vmm) vmm = 1;
    uint8_t e[128];
    memset(e, 0, sizeof e);
    static const uint8_t hdr[8] = { 0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00 };
    memcpy(e, hdr, 8);
    uint16_t man = (1u << 10) | (8u << 5) | 2u;      /* "AHB" */
    e[8] = man >> 8; e[9] = man & 0xff;
    e[10] = 0x01; e[11] = 0x00;                      /* product 0x0001 */
    e[12] = (uint8_t)(0x04 + pi); e[13] = 0x03; e[14] = 0x02; e[15] = 0x01;   /* serial differs per output */
    e[16] = 1; e[17] = 36;                            /* week 1, 2026 */
    e[18] = 1; e[19] = 4;                             /* EDID 1.4 */
    e[20] = 0xa5;                                     /* digital, 8 bpc, DP */
    e[21] = hmm & 0xff; e[22] = vmm & 0xff;
    e[23] = 120;                                      /* gamma 2.2 */
    e[24] = 0x0a;                                     /* RGB, preferred timing */
    static const uint8_t chroma[10] = { 0xee,0x91,0xa3,0x54,0x4c,0x99,0x26,0x0f,0x50,0x54 };
    memcpy(e + 25, chroma, sizeof chroma);
    for (int i = 38; i < 54; i += 2) { e[i] = 0x01; e[i + 1] = 0x01; }
    edid_put_dtd(e + 54, m, hmm, vmm, 0x1a);
    /* monitor range limits */
    {
        uint8_t* d = e + 72;
        uint32_t hrate = (m->htotal && m->vtotal) ? (uint32_t)((uint64_t)m->vtotal * (m->vrefresh ? m->vrefresh : 60) / 1000) : 144;
        if (!hrate) hrate = 144;
        d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 0xfd; d[4] = 0;
        d[5] = 50; d[6] = 75; d[7] = 30; d[8] = hrate > 255 ? 255 : hrate;
        d[9] = (m->clock / 10000) > 255 ? 255 : (m->clock / 10000);
        d[10] = 0x01;
        memset(d + 11, 0x0a, 7);
    }
    /* product name */
    {
        uint8_t* d = e + 90;
        char name[16]; snprintf(name, sizeof name, "AHB-%d", pi + 1);
        d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 0xfc; d[4] = 0;
        memset(d + 5, 0x20, 13);
        memcpy(d + 5, name, strlen(name) > 12 ? 12 : strlen(name));
        d[17] = 0x0a;
    }
    /* dummy descriptor */
    e[108] = 0; e[109] = 0; e[110] = 0; e[111] = 0x10; e[112] = 0;
    memset(e + 113, 0x0a, 4); memset(e + 117, 0x20, 9);
    e[126] = 0;                                       /* no extensions */
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++) sum += e[i];
    e[127] = (uint8_t)(0x100 - sum);
    uint32_t id = 0;
    if (drmModeCreatePropertyBlob(-1, e, sizeof e, &id) == 0) g_edid_id[pi] = id;
    return g_edid_id[pi];
}

/* IN_FORMATS blob: the formats the plane can scan out, with LINEAR only. */
static void informats_init(void) {
    if (g_informats_id) return;
    struct __attribute__((packed)) {
        struct drm_format_modifier_blob hdr;
        uint32_t formats[4];
        struct drm_format_modifier mod[1];
    } b;
    memset(&b, 0, sizeof b);
    b.hdr.version = FORMAT_BLOB_CURRENT;
    b.hdr.count_formats = 4;
    b.hdr.formats_offset = sizeof(struct drm_format_modifier_blob);
    b.hdr.count_modifiers = 1;
    b.hdr.modifiers_offset = sizeof(struct drm_format_modifier_blob) + sizeof b.formats;
    b.formats[0] = DRM_FORMAT_XRGB8888;
    b.formats[1] = DRM_FORMAT_ARGB8888;
    b.formats[2] = DRM_FORMAT_XBGR8888;
    b.formats[3] = DRM_FORMAT_ABGR8888;
    b.mod[0].formats = 0xf;                 /* all four low bits */
    b.mod[0].offset = 0;
    b.mod[0].modifier = DRM_FORMAT_MOD_LINEAR;
    uint32_t id = 0;
    if (drmModeCreatePropertyBlob(-1, &b, sizeof b, &id) == 0) g_informats_id = id;
}

static uint64_t kget(const kms_t* k, int pipe, uint32_t id) {
    switch (id) {
    case PL_TYPE: return 1; /* primary */
    case PL_FB: return k->fb;   case PL_CRTC: return k->crtc;
    case PL_SX: return k->sx;   case PL_SY: return k->sy;
    case PL_SW: return k->sw;   case PL_SH: return k->sh;
    case PL_CX: return (uint64_t)(int64_t)k->cx; case PL_CY: return (uint64_t)(int64_t)k->cy;
    case PL_CW: return k->cw;   case PL_CH: return k->ch;
    case PL_IN_FORMATS: return g_informats_id;
    case PL_ZPOS: return k->zpos;
    case PL_ALPHA: return k->alpha;
    case PL_ROTATION: return k->rotation;
    case PL_BLEND: return k->blend;
    case CR_ACTIVE: return k->active; case CR_MODE: return k->mode;
    case CN_CRTC: return k->conn_crtc;
    case CN_EDID: return g_edid_id[pipe];
    case CN_DPMS: return k->conn_dpms;      /* 0 = On */
    case CN_LINK: return 0;                 /* 0 = Good */
    }
    return 0;
}
static int kset(kms_t* k, uint32_t id, uint64_t v) {
    switch (id) {
    case PL_FB: k->fb = (uint32_t)v; return 0;   case PL_CRTC: k->crtc = (uint32_t)v; return 0;
    case PL_SX: k->sx = (uint32_t)v; return 0;   case PL_SY: k->sy = (uint32_t)v; return 0;
    case PL_SW: k->sw = (uint32_t)v; return 0;   case PL_SH: k->sh = (uint32_t)v; return 0;
    case PL_CX: k->cx = (int32_t)(int64_t)v; return 0; case PL_CY: k->cy = (int32_t)(int64_t)v; return 0;
    case PL_CW: k->cw = (uint32_t)v; return 0;   case PL_CH: k->ch = (uint32_t)v; return 0;
    case PL_ZPOS: if (v > 1) return -1; k->zpos = (uint32_t)v; return 0;
    case PL_ALPHA: if (v > 0xffff) return -1; k->alpha = (uint32_t)v; return 0;
    case PL_ROTATION:
        if (!v || (v & ~15u)) return -1; k->rotation = (uint32_t)v; return 0;
    case PL_BLEND: if (v > 2) return -1; k->blend = (uint32_t)v; return 0;
    case PL_IN_FORMATS: return -1;          /* read-only */
    case CR_ACTIVE: k->active = (uint32_t)v; return 0; case CR_MODE: k->mode = (uint32_t)v; return 0;
    case CN_CRTC: k->conn_crtc = (uint32_t)v; return 0;
    case CN_DPMS: if (v > 3) return -1; k->conn_dpms = (uint32_t)v; return 0;
    case CN_LINK: if (v > 1) return -1; return 0;
    case CN_EDID: return -1;                /* read-only */
    }
    return -1; /* including "type" (immutable) */
}
static int obj_props(uint32_t obj, uint32_t* ids) {
    int n = 0;
    if (PLANE_IDX(obj) >= 0) for (uint32_t p = PL_TYPE; p <= PL_BLEND; p++) ids[n++] = p;
    else if (CRTC_IDX(obj) >= 0) { ids[n++] = CR_ACTIVE; ids[n++] = CR_MODE; }
    else if (CONN_IDX(obj) >= 0) { ids[n++] = CN_CRTC; ids[n++] = CN_EDID; ids[n++] = CN_DPMS; ids[n++] = CN_LINK; }
    else if (ENC_IDX(obj) < 0) return -1;
    return n;
}
static int prop_belongs(uint32_t obj, uint32_t prop) {
    uint32_t ids[16]; int n = obj_props(obj, ids);
    for (int i = 0; i < n; i++) if (ids[i] == prop) return 1;
    return 0;
}

/* connector props for the legacy drmModeGetConnector(); same list/values as ObjectGetProperties */
static void conn_fill_props(int p, drmModeConnectorPtr c) {
    uint32_t ids[16];
    int n = obj_props(CONN_BASE + (uint32_t)p, ids);
    if (n <= 0) return;
    c->props = calloc((size_t)n, sizeof(uint32_t));
    c->prop_values = calloc((size_t)n, sizeof(uint64_t));
    if (!c->props || !c->prop_values) { free(c->props); free(c->prop_values); c->props = NULL; c->prop_values = NULL; return; }
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; i++) { c->props[i] = ids[i]; c->prop_values[i] = kget(&kms[p], p, ids[i]); }
    pthread_mutex_unlock(&mu);
    c->count_props = n;
}

/* ---- blobs ---- */
static struct { uint32_t id; void* data; uint32_t len; } blobs[BLOB_MAX];
static uint32_t blob_next = 1000;
int drmModeCreatePropertyBlob(int fd, const void* data, size_t size, uint32_t* id) {
    (void)fd;
    void* c = malloc(size ? size : 1);
    if (!c) return -1;
    memcpy(c, data, size);
    pthread_mutex_lock(&mu);
    for (int i = 0; i < BLOB_MAX; i++) if (!blobs[i].id) {
        blobs[i].id = blob_next++; blobs[i].data = c; blobs[i].len = (uint32_t)size;
        *id = blobs[i].id; pthread_mutex_unlock(&mu); return 0;
    }
    pthread_mutex_unlock(&mu);
    free(c); errno = ENOMEM; return -1;
}
int drmModeDestroyPropertyBlob(int fd, uint32_t id) {
    (void)fd; int r = -1;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < BLOB_MAX; i++) if (blobs[i].id == id) { free(blobs[i].data); memset(&blobs[i], 0, sizeof blobs[i]); r = 0; }
    pthread_mutex_unlock(&mu);
    if (r) errno = ENOENT;
    return r;
}
drmModePropertyBlobPtr drmModeGetPropertyBlob(int fd, uint32_t id) {
    (void)fd;
    drmModePropertyBlobPtr b = NULL;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < BLOB_MAX && !b; i++) if (blobs[i].id == id && (b = calloc(1, sizeof *b))) {
        b->id = id; b->length = blobs[i].len; b->data = malloc(blobs[i].len ? blobs[i].len : 1);
        if (b->data) memcpy(b->data, blobs[i].data, blobs[i].len);
    }
    pthread_mutex_unlock(&mu);
    if (!b) errno = ENOENT;
    return b;
}
void drmModeFreePropertyBlob(drmModePropertyBlobPtr b) { if (b) { free(b->data); free(b); } }

/* ---- properties ---- */
drmModeObjectPropertiesPtr drmModeObjectGetProperties(int fd, uint32_t obj, uint32_t type) {
    (void)type;
    if (PLANE_IDX(obj) >= 0) informats_init();
    int cp = CONN_IDX(obj);
    if (cp >= 0) edid_blob_id(cp);
    uint32_t ids[16];
    int n = is_kms(fd) && pipe_ok(fd, obj_pipe(obj)) ? obj_props(obj, ids) : -1;
    int p = n >= 0 ? obj_pipe(obj) : -1;
    if (n < 0 || p < 0) { errno = ENOENT; return NULL; }
    drmModeObjectPropertiesPtr r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->count_props = n;
    r->props = calloc(n ? n : 1, sizeof(uint32_t));
    r->prop_values = calloc(n ? n : 1, sizeof(uint64_t));
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; i++) { r->props[i] = ids[i]; r->prop_values[i] = kget(&kms[p], p, ids[i]); }
    pthread_mutex_unlock(&mu);
    return r;
}
void drmModeFreeObjectProperties(drmModeObjectPropertiesPtr p) { if (p) { free(p->props); free(p->prop_values); free(p); } }

drmModePropertyPtr drmModeGetProperty(int fd, uint32_t id) {
    (void)fd;
    const pdef_t* d = NULL;
    for (size_t i = 0; i < sizeof pdefs / sizeof *pdefs; i++) if (pdefs[i].id == id) d = &pdefs[i];
    if (!d) { errno = ENOENT; return NULL; }
    drmModePropertyPtr p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->prop_id = id; p->flags = d->flags;
    snprintf(p->name, sizeof p->name, "%s", d->name);
    if (d->flags & (DRM_MODE_PROP_ENUM | DRM_MODE_PROP_BITMASK)) {
        static const char* ptype[3] = { "Overlay", "Primary", "Cursor" };
        static const char* dpms[4] = { "On", "StandBy", "Suspend", "Off" };
        static const char* link[2] = { "Good", "Bad" };
        static const char* rot[4] = { "rotate-0", "rotate-90", "rotate-180", "rotate-270" };
        static const char* blend[3] = { "Pre-multiplied", "Coverage", "None" };
        const char* const* en = ptype; int ne = 3;
        if (id == CN_DPMS) { en = dpms; ne = 4; }
        else if (id == CN_LINK) { en = link; ne = 2; }
        else if (id == PL_ROTATION) { en = rot; ne = 4; }
        else if (id == PL_BLEND) { en = blend; ne = 3; }
        p->count_enums = ne; p->enums = calloc(ne, sizeof *p->enums);
        for (int i = 0; i < ne && p->enums; i++) {
            p->enums[i].value = (uint32_t)i;
            snprintf(p->enums[i].name, sizeof p->enums[i].name, "%s", en[i]);
        }
    } else if (!(d->flags & DRM_MODE_PROP_BLOB)) {
        p->count_values = (d->flags & DRM_MODE_PROP_OBJECT) ? 1 : 2;
        p->values = calloc(2, sizeof(uint64_t));
        if (p->values) { p->values[0] = d->lo; p->values[1] = d->hi; }
    }
    return p;
}
void drmModeFreeProperty(drmModePropertyPtr p) {
    if (!p) return;
    free(p->values); free(p->enums); free(p);
}

/* ---- planes ---- */
drmModePlaneResPtr drmModeGetPlaneResources(int fd) {
    if (!is_kms(fd)) { errno = EINVAL; return NULL; }
    mode_init();
    drmModePlaneResPtr r = calloc(1, sizeof *r);
    if (!r) return NULL;
    unsigned m = fd_pipes(fd);
    r->count_planes = (uint32_t)__builtin_popcount(m); r->planes = id_list(PLANE_BASE, m);
    return r;
}
void drmModeFreePlaneResources(drmModePlaneResPtr p) { if (p) { free(p->planes); free(p); } }
drmModePlanePtr drmModeGetPlane(int fd, uint32_t id) {
    static const uint32_t fm[] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888 };
    int pi = PLANE_IDX(id);
    if (!is_kms(fd) || !pipe_ok(fd, pi)) { errno = ENOENT; return NULL; }
    drmModePlanePtr p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->count_formats = 4; p->formats = malloc(sizeof fm);
    if (p->formats) memcpy(p->formats, fm, sizeof fm);
    p->plane_id = id; p->possible_crtcs = 1u << crtc_index(fd, pi);
    pthread_mutex_lock(&mu);
    p->crtc_id = kms[pi].crtc; p->fb_id = kms[pi].fb; p->crtc_x = kms[pi].cx; p->crtc_y = kms[pi].cy;
    pthread_mutex_unlock(&mu);
    return p;
}
void drmModeFreePlane(drmModePlanePtr p) { if (p) { free(p->formats); free(p); } }
int drmModeSetPlane(int fd, uint32_t plane_id, uint32_t crtc_id, uint32_t fb_id,
        uint32_t flags, int32_t crtc_x, int32_t crtc_y, uint32_t crtc_w, uint32_t crtc_h,
        uint32_t src_x, uint32_t src_y, uint32_t src_w, uint32_t src_h) {
    (void)flags;
    int p = PLANE_IDX(plane_id);
    /* plane N can only drive CRTC N (possible_crtcs = 1 << N) */
    if (!is_kms(fd) || !pipe_ok(fd, p) || (crtc_id && crtc_id != CRTC_BASE + (uint32_t)p)) {
        errno = EINVAL; return -1;
    }
    pthread_mutex_lock(&mu);
    kms[p].crtc = crtc_id; kms[p].fb = fb_id;
    kms[p].cx = crtc_x; kms[p].cy = crtc_y; kms[p].cw = crtc_w; kms[p].ch = crtc_h;
    kms[p].sx = src_x; kms[p].sy = src_y; kms[p].sw = src_w; kms[p].sh = src_h;
    pthread_mutex_unlock(&mu);
    if (!fb_id) return 0;
    return present(p, fb_id);
}
/* Cursor planes are not emulated; accept the calls so compositors can fall
 * back to rendering the cursor in their scene graph. */
int drmModeSetCursor(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h) {
    (void)bo; (void)w; (void)h;
    if (!is_kms(fd) || !pipe_ok(fd, CRTC_IDX(crtc))) { errno = EINVAL; return -1; }
    return 0;
}
int drmModeSetCursor2(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h,
        int32_t hot_x, int32_t hot_y) {
    (void)hot_x; (void)hot_y;
    return drmModeSetCursor(fd, crtc, bo, w, h);
}
int drmModeMoveCursor(int fd, uint32_t crtc, int x, int y) {
    (void)x; (void)y;
    if (!is_kms(fd) || !pipe_ok(fd, CRTC_IDX(crtc))) { errno = EINVAL; return -1; }
    return 0;
}

/* ---- atomic ---- */
struct _drmModeAtomicReq { int n, cap; struct { uint32_t obj, prop; uint64_t val; }* e; };
drmModeAtomicReqPtr drmModeAtomicAlloc(void) { return calloc(1, sizeof(struct _drmModeAtomicReq)); }
void drmModeAtomicFree(drmModeAtomicReqPtr r) { if (r) { free(r->e); free(r); } }
int drmModeAtomicAddProperty(drmModeAtomicReqPtr r, uint32_t obj, uint32_t prop, uint64_t val) {
    if (!r) return -EINVAL;
    if (r->n == r->cap) {
        int nc = r->cap ? r->cap * 2 : 16;
        void* e = realloc(r->e, (size_t)nc * sizeof *r->e);
        if (!e) return -ENOMEM;
        r->e = e; r->cap = nc;
    }
    r->e[r->n].obj = obj; r->e[r->n].prop = prop; r->e[r->n].val = val; r->n++;
    return r->n;
}
int drmModeAtomicCommit(int fd, drmModeAtomicReqPtr req, uint32_t flags, void* user) {
    if (!is_kms(fd) || !req) { errno = EINVAL; return -1; }
    mode_init();
    kms_t s[MAX_PIPE];
    unsigned touched = 0;           /* pipes (bit = pipe index) that appear in this request */
    int bad = 0;
    unsigned lm = fd_pipes(fd);
    uint32_t lease = fd_lease(fd);
    pthread_mutex_lock(&mu);
    memcpy(s, kms, sizeof s);
    for (int i = 0; i < req->n && !bad; i++) {
        int p = obj_pipe(req->e[i].obj);
        if (!pipe_ok_locked(lm, p) || !prop_belongs(req->e[i].obj, req->e[i].prop) ||
            kset(&s[p], req->e[i].prop, req->e[i].val)) bad = 1;
        else touched |= 1u << p;
    }
    for (int p = 0; p < g_npipe && !bad; p++) {
        if (!((touched >> p) & 1u)) continue;        /* untouched pipes keep their (already valid) state */
        const kms_t* k = &s[p];
        uint32_t cid = CRTC_BASE + (uint32_t)p;      /* strict 1:1: plane N / connector N -> CRTC N */
        if (k->fb && (!fb_get(k->fb) || k->crtc != cid)) bad = 1;
        if (k->crtc && k->crtc != cid) bad = 1;
        if (k->conn_crtc && k->conn_crtc != cid) bad = 1;
        if (!bad && k->mode) {
            bad = 1;
            for (int i = 0; i < BLOB_MAX; i++) if (blobs[i].id == k->mode) bad = 0;
        }
    }
    if (!bad && !(flags & DRM_MODE_ATOMIC_TEST_ONLY))
        for (int p = 0; p < g_npipe; p++) if ((touched >> p) & 1u) kms[p] = s[p];
    pthread_mutex_unlock(&mu);
    if (bad) { errno = EINVAL; return -1; }
    if (flags & DRM_MODE_ATOMIC_TEST_ONLY) return 0;

    for (int p = 0; p < g_npipe; p++)
        if (((touched >> p) & 1u) && s[p].fb && s[p].active) present(p, s[p].fb);
    if (flags & DRM_MODE_PAGE_FLIP_EVENT) {
        if (!touched) touched = lm & -lm;            /* no CRTC in the request: still answer */
        pthread_mutex_lock(&mu);
        for (int p = 0; p < g_npipe; p++)
            if ((touched >> p) & 1u) push_event(user, CRTC_BASE + (uint32_t)p, p, lease);   /* one event per CRTC */
        pthread_mutex_unlock(&mu);
        uint64_t one = 1; (void)!write(fd, &one, 8);
    }
    return 0;
}
int drmIsKMS(int fd) { return is_kms(fd); }

/* ---- symbols requested by Mesa / GBM / Xwayland ---- */
static char* node_path(const char* prefix, const char* dflt) {
    char nm[64] = "";
    if (!node_for(prefix, dflt, nm, sizeof nm)) return NULL;
    char* r = malloc(80);
    if (r) snprintf(r, 80, "/dev/dri/%s", nm);
    return r;
}
/* render node: Mesa no longer requires authentication (drmGetMagic/AuthMagic) */
int drmGetNodeTypeFromFd(int fd) {
    int t = node_type(fd);
    return t < 0 ? -EINVAL : t;
}
char* drmGetPrimaryDeviceNameFromFd(int fd) { (void)fd; return node_path("card", "card0"); }
char* drmGetRenderDeviceNameFromFd(int fd) { (void)fd; return node_path("renderD", "renderD128"); }

int drmGetDeviceFromDevId(dev_t id, uint32_t flags, drmDevicePtr* out) {
    (void)id; (void)flags;
    *out = dev_new();
    return *out ? 0 : -ENOMEM;
}

char* drmGetBusid(int fd) { (void)fd; return strdup("platform:ahb"); }
void drmFreeBusid(const char* b) { free((void*)b); }
int drmGetMagic(int fd, drm_magic_t* m) { (void)fd; if (m) *m = 1; return 0; }
int drmAuthMagic(int fd, drm_magic_t m) { (void)fd; (void)m; return 0; }

drmVersionPtr drmGetLibVersion(int fd) {
    (void)fd;
    drmVersionPtr v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->version_major = 2; v->version_minor = 4; v->version_patchlevel = 125;
    return v;
}

char* drmGetFormatModifierName(uint64_t mod) {
    if (mod == DRM_FORMAT_MOD_INVALID) return strdup("INVALID");
    if (mod == DRM_FORMAT_MOD_LINEAR)  return strdup("LINEAR");
    char* r = malloc(32);
    if (r) snprintf(r, 32, "0x%016" PRIx64, mod);
    return r;
}

char* drmGetFormatModifierVendor(uint64_t mod) {
    switch (mod >> 56) {            /* fourcc_mod_get_vendor */
    case DRM_FORMAT_MOD_VENDOR_NONE:     return strdup("NONE");
    case DRM_FORMAT_MOD_VENDOR_INTEL:    return strdup("INTEL");
    case DRM_FORMAT_MOD_VENDOR_AMD:      return strdup("AMD");
    case DRM_FORMAT_MOD_VENDOR_NVIDIA:   return strdup("NVIDIA");
    case DRM_FORMAT_MOD_VENDOR_ARM:      return strdup("ARM");
    case DRM_FORMAT_MOD_VENDOR_QCOM:     return strdup("QCOM");
    default:                             return NULL;
    }
}

char* drmGetFormatName(uint32_t fmt) {
    char* r = malloc(5);
    if (!r) return NULL;
    for (int i = 0; i < 4; i++) {
        char c = (fmt >> (8 * i)) & 0xff;
        r[i] = (c >= 32 && c < 127) ? c : '?';
    }
    r[4] = 0;
    return r;
}
  
int drmModeDirtyFB(int fd, uint32_t id, drmModeClipPtr c, uint32_t n) {
    (void)fd; (void)id; (void)c; (void)n; return 0;
}

/* syncobj: DRM_CAP_SYNCOBJ cap returns 0, so Mesa doesn't use them. Stubs to satisfy loading. */
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t* h) { (void)fd; (void)flags; (void)h; return -ENOSYS; }
int drmSyncobjDestroy(int fd, uint32_t h) { (void)fd; (void)h; return -ENOSYS; }
int drmSyncobjHandleToFD(int fd, uint32_t h, int* o) { (void)fd; (void)h; (void)o; return -ENOSYS; }
int drmSyncobjFDToHandle(int fd, int f, uint32_t* h) { (void)fd; (void)f; (void)h; return -ENOSYS; }

int drmSyncobjImportSyncFile(int fd, uint32_t h, int sf) { (void)fd; (void)h; (void)sf; return -ENOSYS; }
int drmSyncobjExportSyncFile(int fd, uint32_t h, int* sf) { (void)fd; (void)h; (void)sf; return -ENOSYS; }
int drmSyncobjWait(int fd, uint32_t* hs, unsigned n, int64_t timeout, unsigned flags, uint32_t* first) {
    (void)fd; (void)hs; (void)n; (void)timeout; (void)flags; (void)first; return -ENOSYS;
}
int drmSyncobjReset(int fd, const uint32_t* hs, uint32_t n) { (void)fd; (void)hs; (void)n; return -ENOSYS; }
int drmSyncobjSignal(int fd, const uint32_t* hs, uint32_t n) { (void)fd; (void)hs; (void)n; return -ENOSYS; }
int drmSyncobjTransfer(int fd, uint32_t dst, uint64_t dst_pt, uint32_t src, uint64_t src_pt, uint32_t flags) {
    (void)fd; (void)dst; (void)dst_pt; (void)src; (void)src_pt; (void)flags; return -ENOSYS;
}
int drmSyncobjTimelineSignal(int fd, const uint32_t* hs, uint64_t* pts, uint32_t n) {
    (void)fd; (void)hs; (void)pts; (void)n; return -ENOSYS;
}
int drmSyncobjTimelineWait(int fd, uint32_t* hs, uint64_t* pts, unsigned n, int64_t timeout,
        unsigned flags, uint32_t* first) {
    (void)fd; (void)hs; (void)pts; (void)n; (void)timeout; (void)flags; (void)first; return -ENOSYS;
}
int drmSyncobjQuery(int fd, uint32_t* hs, uint64_t* pts, uint32_t n) {
    (void)fd; (void)hs; (void)pts; (void)n; return -ENOSYS;
}
int drmSyncobjQuery2(int fd, uint32_t* hs, uint64_t* pts, uint32_t n, uint32_t flags) {
    (void)fd; (void)hs; (void)pts; (void)n; (void)flags; return -ENOSYS;
}
int drmSyncobjEventfd(int fd, uint32_t h, uint64_t pt, int ev_fd, uint32_t flags) {
    (void)fd; (void)h; (void)pt; (void)ev_fd; (void)flags; return -ENOSYS;
}

int drmError(int err, const char* label) {
    switch (err) {
    case DRM_ERR_NO_DEVICE: fprintf(stderr, "%s: no device\n", label); break;
    case DRM_ERR_NO_ACCESS: fprintf(stderr, "%s: no access\n", label); break;
    case DRM_ERR_NOT_ROOT:  fprintf(stderr, "%s: not root\n", label); break;
    case DRM_ERR_INVALID:   fprintf(stderr, "%s: invalid args\n", label); break;
    default:
        if (err < 0) err = -err;
        fprintf(stderr, "%s: error %d (%s)\n", label, err, strerror(err));
        break;
    }
    return 1;
}
static int cmd_ioctl(int fd, unsigned dir, unsigned long idx, void* data, unsigned long size) {
    if (is_ours(fd)) return -ENOTTY;   
    unsigned long req = _IOC(dir, DRM_IOCTL_BASE, DRM_COMMAND_BASE + idx, size);
    return drmIoctl(fd, req, data) ? -errno : 0;
}
int drmCommandNone(int fd, unsigned long idx) {
    return cmd_ioctl(fd, _IOC_NONE, idx, NULL, 0);
}
int drmCommandRead(int fd, unsigned long idx, void* data, unsigned long size) {
    return cmd_ioctl(fd, _IOC_READ, idx, data, size);
}
int drmCommandWrite(int fd, unsigned long idx, void* data, unsigned long size) {
    return cmd_ioctl(fd, _IOC_WRITE, idx, data, size);
}
int drmCommandWriteRead(int fd, unsigned long idx, void* data, unsigned long size) {
    return cmd_ioctl(fd, _IOC_READ | _IOC_WRITE, idx, data, size);
}