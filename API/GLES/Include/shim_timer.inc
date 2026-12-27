/* GPU timestamps on the CLOCK_MONOTONIC timeline.
 * Mali-G52: GL_TIMESTAMP from glGetInteger64v and from glQueryCounterEXT use unrelated clocks.
 * Here glQueryCounterEXT becomes a native fence, and its result is the kernel's signal time of
 * that fence. glGetInteger64v(GL_TIMESTAMP) reads the same clock. TIME_ELAPSED stays native.
 * SHIM_TIMER=0 restores the driver's behaviour. */
#include <linux/sync_file.h>
#include <sys/ioctl.h>

#define TS_TIMESTAMP     0x8E28
#define TS_RESULT        0x8866
#define TS_AVAILABLE     0x8867
#define TS_NATIVE_FENCE  0x3144
#define TS_MAX           1024

typedef struct { void* ctx; unsigned id; int fd; void* sync; void* dpy; uint64_t ns; } ts_query;
static ts_query ts_tab[TS_MAX];
static pthread_mutex_t ts_mu = PTHREAD_MUTEX_INITIALIZER;
static void* (*ts_create)(void*, unsigned, const int*);
static unsigned (*ts_destroy)(void*, void*);
static int (*ts_dup)(void*, void*);

static int ts_on(void) {
    const char* e = getenv("SHIM_TIMER");
    return !(e && e[0] == '0') && m_eglGetCurrentContext && m_eglGetCurrentDisplay;
}

static uint64_t ts_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* caller holds ts_mu */
static ts_query* ts_find(void* ctx, unsigned id) {
    for (int i = 0; i < TS_MAX; i++)
        if (ts_tab[i].id == id && ts_tab[i].ctx == ctx) return &ts_tab[i];
    return NULL;
}

static void ts_drop_fence(ts_query* q) {
    if (q->fd >= 0) close(q->fd);
    if (q->sync) ts_destroy(q->dpy, q->sync);
    q->fd = -1;
    q->sync = NULL;
}

static uint64_t ts_signal_time(int fd) {
    struct sync_fence_info f[8];
    struct sync_file_info info;
    memset(f, 0, sizeof f);
    memset(&info, 0, sizeof info);
    info.num_fences = 8;
    info.sync_fence_info = (uintptr_t)f;
    uint64_t ns = 0;
    if (!ioctl(fd, SYNC_IOC_FILE_INFO, &info))
        for (unsigned i = 0; i < info.num_fences && i < 8; i++)
            if (f[i].timestamp_ns > ns) ns = f[i].timestamp_ns;
    return ns ? ns : ts_now();
}

/* 1 = result ready */
static int ts_resolve(ts_query* q, int block) {
    if (q->fd < 0) return 1;
    struct pollfd p = { .fd = q->fd, .events = POLLIN };
    int r;
    do r = poll(&p, 1, block ? 2000 : 0); while (r < 0 && errno == EINTR);
    if (r <= 0) return 0;
    q->ns = ts_signal_time(q->fd);
    ts_drop_fence(q);
    return 1;
}

EXPORT void glQueryCounterEXT(unsigned id, unsigned target) {
    void* ctx = ts_on() ? m_eglGetCurrentContext() : NULL;
    if (ctx && id && target == TS_TIMESTAMP) {
        if (!ts_create && real_gpa) {
            *(void**)&ts_destroy = real_gpa("eglDestroySyncKHR");
            *(void**)&ts_dup     = real_gpa("eglDupNativeFenceFDANDROID");
            *(void**)&ts_create  = real_gpa("eglCreateSyncKHR");
        }
        pthread_mutex_lock(&ts_mu);
        ts_query* q = ts_find(ctx, id);
        if (q) ts_drop_fence(q);
        else q = ts_find(NULL, 0);
        if (q) {
            q->ctx = ctx; q->id = id; q->fd = -1; q->sync = NULL;
            q->dpy = m_eglGetCurrentDisplay();
            q->ns = ts_now();                 /* used if native fences fail */
            if (ts_create && ts_destroy && ts_dup) {
                q->sync = ts_create(q->dpy, TS_NATIVE_FENCE, NULL);
                if (q->sync) {
                    ((void (*)(void))p_glFlush)();
                    q->fd = ts_dup(q->dpy, q->sync);
                }
            }
            pthread_mutex_unlock(&ts_mu);
            return;
        }
        pthread_mutex_unlock(&ts_mu);
    }
    if (p_glQueryCounterEXT) ((void (*)(unsigned, unsigned))p_glQueryCounterEXT)(id, target);
}

/* 1 = the query is ours and *v / *have were filled */
static int ts_get(unsigned id, unsigned pname, uint64_t* v, int* have) {
    if (!ts_on() || !id || (pname != TS_RESULT && pname != TS_AVAILABLE)) return 0;
    void* ctx = m_eglGetCurrentContext();
    if (!ctx) return 0;
    pthread_mutex_lock(&ts_mu);
    ts_query* q = ts_find(ctx, id);
    if (q) {
        int ready = ts_resolve(q, pname == TS_RESULT);
        *have = pname == TS_AVAILABLE || ready;
        *v = pname == TS_AVAILABLE ? (uint64_t)ready : q->ns;
    }
    pthread_mutex_unlock(&ts_mu);
    return q != NULL;
}

#define TS_GETTER(name, type)                                                   \
    EXPORT void name(unsigned id, unsigned pname, type* out) {                  \
        uint64_t v; int have;                                                   \
        if (ts_get(id, pname, &v, &have)) { if (have && out) *out = (type)v; return; } \
        if (p_##name) ((void (*)(unsigned, unsigned, type*))p_##name)(id, pname, out); \
    }
TS_GETTER(glGetQueryObjectuiv, unsigned)
TS_GETTER(glGetQueryObjectuivEXT, unsigned)
TS_GETTER(glGetQueryObjectivEXT, int)
TS_GETTER(glGetQueryObjecti64vEXT, long long)
TS_GETTER(glGetQueryObjectui64vEXT, unsigned long long)

static void ts_forget(int n, const unsigned* ids) {
    void* ctx = ts_on() ? m_eglGetCurrentContext() : NULL;
    if (!ctx || !ids) return;
    pthread_mutex_lock(&ts_mu);
    for (int i = 0; i < n; i++) {
        ts_query* q = ids[i] ? ts_find(ctx, ids[i]) : NULL;
        if (q) { ts_drop_fence(q); memset(q, 0, sizeof *q); }
    }
    pthread_mutex_unlock(&ts_mu);
}
#define TS_DELETER(name)                                                        \
    EXPORT void name(int n, const unsigned* ids) {                              \
        ts_forget(n, ids);                                                      \
        if (p_##name) ((void (*)(int, const unsigned*))p_##name)(n, ids);       \
    }
TS_DELETER(glDeleteQueries)
TS_DELETER(glDeleteQueriesEXT)

EXPORT void glGetInteger64v(unsigned pname, long long* v) {
    if (pname == TS_TIMESTAMP && v && ts_on()) { *v = (long long)ts_now(); return; }
    if (p_glGetInteger64v) ((void (*)(unsigned, long long*))p_glGetInteger64v)(pname, v);
}
