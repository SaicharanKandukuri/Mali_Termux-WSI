/*
 * wsi_wayland.c - Wayland transport for egl_x11_shim.
 *
 * - private wl_event_queue (never touches the app's default queue)
 * - zwp_linux_dmabuf_v1 -> wl_buffer (async create, no fatal protocol errors)
 * - wl_buffer.release -> callback into the shim (like PRESENT_IDLE_NOTIFY)
 * - wl_surface.frame for vsync, immediate commit for interval 0
 * - reads wl_egl_window from the REAL libwayland-egl (does not export wl_egl_window_*)
 *
 * Build:
 *   wayland-scanner client-header $P linux-dmabuf-client.h
 *   wayland-scanner private-code  $P linux-dmabuf-protocol.c
 *   (see WAYLAND_PATCH.md for the clang line)
 */
#define _GNU_SOURCE
#define WL_EGL_PLATFORM 1
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl-backend.h>
#include "linux-dmabuf-client.h"
#include "wsi_wayland.h"

#define MAXB 8
#define MAXF 48
#define MOD_LINEAR  0ULL
#define MOD_INVALID 0x00ffffffffffffffULL
#define FRAME_WAIT_MS 100

#define WDBG(...) do { if (getenv("EGL_DEBUG")) fprintf(stderr, __VA_ARGS__); } while (0)

void wl_wsi_set_dead(struct wl_wsi* w);
struct fmt_ent { uint32_t fourcc; int linear, implicit; int nmods; uint64_t mods[4]; };
struct buf_ud  { struct wl_wsi* w; int idx; int state; /* 0 pending, 1 ok, 2 failed */
                 int retired; struct wl_buffer* buf; struct buf_ud* next; };

struct wl_wsi {
    struct wl_display* dpy;
    struct wl_event_queue* q;
    struct wl_display* dw;            /* wrapper on q */
    struct wl_surface* sw;            /* wrapper on q */
    struct wl_registry* reg;
    struct zwp_linux_dmabuf_v1* dmabuf;
    struct wl_shm*              shm;
    struct zwp_linux_dmabuf_feedback_v1* feedback;
    int                         feedback_done;
    void*                       shm_map;
    size_t                      shm_size;
    uint32_t                    shm_stride;
    int                         shm_n;
    uint32_t dmabuf_ver;
    struct fmt_ent fmts[MAXF];
    int nf;
    struct wl_buffer* buf[MAXB];
    struct buf_ud* cur[MAXB];        /* user data of the buffer currently in the slot */
    struct buf_ud* retired;          /* buffers the compositor still owns (resize) */
    int released[MAXB];              /* 1 = compositor no longer owns the slot */
    struct wl_callback* frame;
    int frame_pending;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int dead, stop, th_started, mu_ok, threaded;
    int wake[2];
    pthread_t th;
    wl_wsi_release_fn rel;
    void* user;
    wl_wsi_retire_fn slot_drop;      /* resize: slot buffer kept or freed */
    wl_wsi_retire_fn slot_free;      /* retired slot buffer finally released */
};

/* ---------------- display / wl_egl_window ---------------- */

int wl_wsi_is_wl_display(void* p) {
    return p && *(const void* const*)p == (const void*)&wl_display_interface;
}

void* wl_wsi_connect(void) { return wl_display_connect(NULL); }
void  wl_wsi_disconnect(void* d) { if (d) wl_display_disconnect(d); }

static void (*g_on_resize)(void*, int, int);
static void (*g_on_destroy)(void*);

static void tramp_resize(struct wl_egl_window* win, void* priv) {
    if (g_on_resize) g_on_resize(priv, win->width, win->height);
}
static void tramp_destroy(void* priv) {
    if (g_on_destroy) g_on_destroy(priv);
}

int wl_wsi_window_info(void* p, int* w, int* h, void** surf) {
    struct wl_egl_window* win = p;
    if (!win || win->version < 3 || !win->surface) return -1;
    if (w) *w = win->width;
    if (h) *h = win->height;
    if (surf) *surf = win->surface;
    return 0;
}

void wl_wsi_window_hook(void* p, void* user,
                        void (*on_resize)(void*, int, int),
                        void (*on_destroy)(void*)) {
    struct wl_egl_window* win = p;
    if (!win) return;
    g_on_resize = on_resize;
    g_on_destroy = on_destroy;
    win->driver_private = user;
    win->resize_callback = tramp_resize;
    win->destroy_window_callback = tramp_destroy;
}

void wl_wsi_window_unhook(void* p, void* user) {
    struct wl_egl_window* win = p;
    if (!win || win->driver_private != user) return;
    win->resize_callback = NULL;
    win->destroy_window_callback = NULL;
    win->driver_private = NULL;
}

/* ---------------- registry / dmabuf ---------------- */

static struct fmt_ent* fmt_get(struct wl_wsi* w, uint32_t f) {
    for (int i = 0; i < w->nf; i++) if (w->fmts[i].fourcc == f) return &w->fmts[i];
    if (w->nf >= MAXF) return NULL;
    w->fmts[w->nf].fourcc = f;
    return &w->fmts[w->nf++];
}

static void dmabuf_format(void* d, struct zwp_linux_dmabuf_v1* z, uint32_t f) {
    (void)z;
    struct fmt_ent* e = fmt_get(d, f);
    if (e) e->implicit = 1;                    /* v1/v2: implicit modifier */
}
static void dmabuf_modifier(void* d, struct zwp_linux_dmabuf_v1* z, uint32_t f,
                            uint32_t hi, uint32_t lo) {
    (void)z;
    uint64_t m = ((uint64_t)hi << 32) | lo;
    struct fmt_ent* e = fmt_get(d, f);
    if (!e) return;
    if (m == MOD_LINEAR) e->linear = 1;
    else if (m == MOD_INVALID) e->implicit = 1;
}
static const struct zwp_linux_dmabuf_v1_listener dmabuf_l = { dmabuf_format, dmabuf_modifier };
static const struct zwp_linux_dmabuf_feedback_v1_listener fb_l;

static void reg_global(void* d, struct wl_registry* r, uint32_t name,
                       const char* iface, uint32_t ver) {
    struct wl_wsi* w = d;
    if (!strcmp(iface, zwp_linux_dmabuf_v1_interface.name) && !w->dmabuf) {
        uint32_t v = ver < 4 ? ver : 4;
        w->dmabuf = wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, v);
        w->dmabuf_ver = v;
        zwp_linux_dmabuf_v1_add_listener(w->dmabuf, &dmabuf_l, w);
        if (v >= 4) {
            w->feedback = zwp_linux_dmabuf_v1_get_default_feedback(w->dmabuf);
            if (w->feedback)
                zwp_linux_dmabuf_feedback_v1_add_listener(w->feedback, &fb_l, w);
        }
    } else if (!strcmp(iface, wl_shm_interface.name) && !w->shm) {
        w->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    }
}
static void reg_remove(void* d, struct wl_registry* r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_l = { reg_global, reg_remove };

/* ---------------- buffers ---------------- */

static void buf_release(void* data, struct wl_buffer* b) {
    (void)b;
    struct buf_ud* u = data;
    if (u->retired) {
        /* Resize retired this buffer: the compositor is done with the old
         * size, so the proxy and its bookkeeping can go now. Do not touch the
         * slot, it already holds the new-size buffer. */
        struct wl_wsi* w = u->w;
        struct buf_ud** pp = &w->retired;
        pthread_mutex_lock(&w->mu);
        while (*pp && *pp != u) pp = &(*pp)->next;
        if (*pp) *pp = u->next;
        pthread_mutex_unlock(&w->mu);
        wl_buffer_destroy(b);
        int slot = u->idx;
        wl_wsi_retire_fn cb = w->slot_free;
        free(u);
        if (cb) cb(w->user, slot, 0);
        return;
    }
    __atomic_store_n(&u->w->released[u->idx], 1, __ATOMIC_RELEASE);
    if (u->w->rel) u->w->rel(u->w->user, u->idx);
}
static const struct wl_buffer_listener buf_l = { buf_release };

static void params_created(void* data, struct zwp_linux_buffer_params_v1* p, struct wl_buffer* b) {
    (void)p;
    struct buf_ud* u = data;
    u->w->buf[u->idx] = b;
    u->buf = b;
    wl_buffer_add_listener(b, &buf_l, u);
    u->state = 1;
}
static void params_failed(void* data, struct zwp_linux_buffer_params_v1* p) {
    (void)p;
    ((struct buf_ud*)data)->state = 2;
}
static const struct zwp_linux_buffer_params_v1_listener params_l = { params_created, params_failed };

struct fb_table_ent { uint32_t format, pad; uint64_t mod; };

static void fb_format_table(void* d, struct zwp_linux_dmabuf_feedback_v1* fb,
                            int32_t fd, uint32_t size) {
    (void)fb;
    struct wl_wsi* w = d;
    if (size % sizeof(struct fb_table_ent)) { close(fd); return; }
    void* map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    const struct fb_table_ent* e = map;
    uint32_t n = size / sizeof *e;
    for (uint32_t i = 0; i < n; i++) {
        struct fmt_ent* f = fmt_get(w, e[i].format);
        if (!f) continue;
        if (e[i].mod == MOD_LINEAR) f->linear = 1;
        if (f->nmods < 4) f->mods[f->nmods++] = e[i].mod;
    }
    munmap(map, size);
}
static void fb_done(void* d, struct zwp_linux_dmabuf_feedback_v1* fb) {
    struct wl_wsi* w = d;
    w->feedback_done = 1;
    if (w->feedback == fb) w->feedback = NULL;
    zwp_linux_dmabuf_feedback_v1_destroy(fb);
}
static void fb_main_device(void* d, struct zwp_linux_dmabuf_feedback_v1* f, struct wl_array* a) {
    (void)d; (void)f; (void)a;
}
static void fb_tranche_done(void* d, struct zwp_linux_dmabuf_feedback_v1* f) { (void)d; (void)f; }
static void fb_tranche_target_device(void* d, struct zwp_linux_dmabuf_feedback_v1* f,
                                     struct wl_array* a) { (void)d; (void)f; (void)a; }
static void fb_tranche_formats(void* d, struct zwp_linux_dmabuf_feedback_v1* f,
                               struct wl_array* a) { (void)d; (void)f; (void)a; }
static void fb_tranche_flags(void* d, struct zwp_linux_dmabuf_feedback_v1* f, uint32_t v) {
    (void)d; (void)f; (void)v;
}
static const struct zwp_linux_dmabuf_feedback_v1_listener fb_l = {
    fb_done, fb_format_table, fb_main_device, fb_tranche_done,
    fb_tranche_target_device, fb_tranche_formats, fb_tranche_flags };

int wl_wsi_format_ok(struct wl_wsi* w, uint32_t fourcc) {
    for (int i = 0; i < w->nf; i++)
        if (w->fmts[i].fourcc == fourcc) {
            if (w->feedback_done) return w->fmts[i].linear;   /* we allocate linear only */
            return w->fmts[i].linear || w->fmts[i].implicit;
        }
    return 0;
}

/* Detach the current slot buffer. If the compositor still owns it, keep the
 * proxy and its user data on the retired list until wl_buffer.release; the
 * dmabuf/EGLImage backing can be freed immediately because the compositor got
 * its own fd when the buffer was created. Caller holds w->mu. */
static int buf_retire_locked(struct wl_wsi* w, int slot) {
    struct wl_buffer* b = w->buf[slot];
    struct buf_ud* u = w->cur[slot];
    w->buf[slot] = NULL;
    w->cur[slot] = NULL;
    if (!u) { if (b) wl_buffer_destroy(b); return 0; }
    if (!b || __atomic_load_n(&w->released[slot], __ATOMIC_ACQUIRE)) {
        if (b) wl_buffer_destroy(b);
        free(u);
        return 0;
    }
    u->retired = 1;
    u->next = w->retired;
    w->retired = u;
    return 1;
}

int wl_wsi_add_buffer(struct wl_wsi* w, int slot, int dfd, int width, int height,
                      uint32_t stride, uint32_t fourcc) {
    if (slot < 0 || slot >= MAXB || !w->dmabuf) { if (dfd >= 0) close(dfd); return -1; }
    struct fmt_ent* e = NULL;
    for (int i = 0; i < w->nf; i++) if (w->fmts[i].fourcc == fourcc) e = &w->fmts[i];
    uint64_t mod = (e && e->linear) ? MOD_LINEAR : MOD_INVALID;

    struct buf_ud* u = calloc(1, sizeof *u);
    if (!u) { if (dfd >= 0) close(dfd); return -1; }
    u->w = w; u->idx = slot; u->state = 0;
    pthread_mutex_lock(&w->mu);
    buf_retire_locked(w, slot);
    w->cur[slot] = u;
    __atomic_store_n(&w->released[slot], 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&w->mu);
    WDBG("[shim-wl] buffer slot=%d %dx%d fourcc=0x%x stride=%u mod=0x%llx\n",
         slot, width, height, fourcc, stride, (unsigned long long)mod);

    struct zwp_linux_buffer_params_v1* p = zwp_linux_dmabuf_v1_create_params(w->dmabuf);
    zwp_linux_buffer_params_v1_add(p, dfd, 0, 0, stride,
                                   (uint32_t)(mod >> 32), (uint32_t)(mod & 0xffffffffu));
    zwp_linux_buffer_params_v1_add_listener(p, &params_l, u);
    zwp_linux_buffer_params_v1_create(p, width, height, fourcc, 0);
    close(dfd);                                  /* libwayland already queued a dup */

    int rt = wl_display_roundtrip_queue(w->dpy, w->q);   /* created/failed arrive before this */
    zwp_linux_buffer_params_v1_destroy(p);
    if (rt < 0 || u->state != 1 || !w->buf[slot]) {
        WDBG("[shim-wl] dmabuf buffer rejected (slot %d, mod 0x%llx)\n", slot, (unsigned long long)mod);
        pthread_mutex_lock(&w->mu);
        if (w->cur[slot] == u) {
            w->cur[slot] = NULL;
            if (w->buf[slot]) { wl_buffer_destroy(w->buf[slot]); w->buf[slot] = NULL; }
            free(u);
        }
        pthread_mutex_unlock(&w->mu);
        return -1;
    }
    return 0;
}

int wl_wsi_has_dmabuf(struct wl_wsi* w) { return w && w->dmabuf; }
int wl_wsi_has_shm(struct wl_wsi* w) { return w && w->shm; }

int wl_wsi_shm_setup(struct wl_wsi* w, int n, int width, int height,
                     uint32_t stride, uint32_t fourcc, void** maps) {
    if (!w || !w->shm || n <= 0 || n > MAXB || width <= 0 || height <= 0 ||
        stride < (uint32_t)width * 4u || !maps)
        return -1;
    if (w->shm_map) return -1;

    size_t row = stride, total = row * (size_t)height * (size_t)n;
    int fd = (int)syscall(SYS_memfd_create, "udroid-wl-shm", 1 /* MFD_CLOEXEC */);
    if (fd < 0) {
        char t[] = "/tmp/udroid-wl-shm-XXXXXX";
        fd = mkstemp(t);
        if (fd >= 0) unlink(t);
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)total)) { close(fd); return -1; }
    void* map = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) { close(fd); return -1; }

    struct wl_shm_pool* pool = wl_shm_create_pool(w->shm, fd, (int32_t)total);
    if (!pool) { munmap(map, total); close(fd); return -1; }

    for (int i = 0; i < n; i++) {
        struct wl_buffer* b = wl_shm_pool_create_buffer(
            pool, (int32_t)(row * (size_t)height * (size_t)i),
            width, height, (int32_t)stride, fourcc);
        if (!b) {
            for (int k = 0; k < i; k++) { wl_buffer_destroy(w->buf[k]); w->buf[k] = NULL; }
            wl_shm_pool_destroy(pool);
            munmap(map, total);
            close(fd);
            return -1;
        }
        struct buf_ud* u = calloc(1, sizeof *u);
        if (!u) {
            wl_buffer_destroy(b);
            for (int k = 0; k < i; k++) { wl_buffer_destroy(w->buf[k]); free(w->cur[k]); w->buf[k] = NULL; w->cur[k] = NULL; }
            wl_shm_pool_destroy(pool);
            munmap(map, total);
            close(fd);
            return -1;
        }
        u->w = w; u->idx = i; u->state = 1;
        w->buf[i] = b;
        w->cur[i] = u;
        u->buf = b;
        __atomic_store_n(&w->released[i], 1, __ATOMIC_RELEASE);
        wl_buffer_add_listener(b, &buf_l, u);
        maps[i] = (uint8_t*)map + row * (size_t)height * (size_t)i;
    }
    wl_shm_pool_destroy(pool);
    /* The fd is sent with SCM_RIGHTS at flush; keep it open until then. */
    wl_display_flush(w->dpy);
    close(fd);
    w->shm_map = map;
    w->shm_size = total;
    w->shm_stride = stride;
    w->shm_n = n;
    wl_display_flush(w->dpy);
    WDBG("[shim-wl] shm pool %dx%d n=%d stride=%u fourcc=0x%x\n",
         width, height, n, stride, fourcc);
    return 0;
}

void wl_wsi_set_slot_hooks(wl_wsi* w, wl_wsi_retire_fn drop, wl_wsi_retire_fn free_cb) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    w->slot_drop = drop;
    w->slot_free = free_cb;
    pthread_mutex_unlock(&w->mu);
}

void wl_wsi_free_buffer(struct wl_wsi* w, int slot) {
    if (!w || slot < 0 || slot >= MAXB) return;
    pthread_mutex_lock(&w->mu);
    buf_retire_locked(w, slot);
    pthread_mutex_unlock(&w->mu);
}

/* Resize: drop every slot buffer, but keep the surface, queue and display so
 * the new size can be built and presented on the same connection. Buffers the
 * compositor still owns are freed from their release callback. */
void wl_wsi_drop_buffers(struct wl_wsi* w) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    for (int i = 0; i < MAXB; i++) {
        int kept = buf_retire_locked(w, i);
        if (w->slot_drop) w->slot_drop(w->user, i, kept);
    }
    if (w->shm_map) {
        munmap(w->shm_map, w->shm_size);
        w->shm_map = NULL;
        w->shm_size = 0;
        w->shm_stride = 0;
        w->shm_n = 0;
    }
    pthread_mutex_unlock(&w->mu);
}

/* ---------------- present ---------------- */

static void frame_done(void* d, struct wl_callback* cb, uint32_t t) {
    (void)t;
    struct wl_wsi* w = d;
    pthread_mutex_lock(&w->mu);
    w->frame_pending = 0;
    if (w->frame == cb) w->frame = NULL;
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
    wl_callback_destroy(cb);
}
static const struct wl_callback_listener frame_l = { frame_done };

void wl_wsi_present(struct wl_wsi* w, int slot, int vsync) {
    pthread_mutex_lock(&w->mu);
    if (w->stop) { pthread_mutex_unlock(&w->mu); return; }
    if (w->dead || slot < 0 || slot >= MAXB || !w->buf[slot]) {
        pthread_mutex_unlock(&w->mu);
        if (slot >= 0 && slot < MAXB)
            __atomic_store_n(&w->released[slot], 1, __ATOMIC_RELEASE);
        if (w->rel) w->rel(w->user, slot);        /* do not leave the slot busy */
        return;
    }
    if (vsync && w->frame_pending) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_nsec += FRAME_WAIT_MS * 1000000L;
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        while (w->frame_pending && !w->dead && !w->stop)
            if (pthread_cond_timedwait(&w->cv, &w->mu, &ts) == ETIMEDOUT) break;
        if (w->stop) { pthread_mutex_unlock(&w->mu); return; }
        if (w->dead) {
            pthread_mutex_unlock(&w->mu);
            __atomic_store_n(&w->released[slot], 1, __ATOMIC_RELEASE);
            if (w->rel) w->rel(w->user, slot);
            return;
        }
    }
    __atomic_store_n(&w->released[slot], 0, __ATOMIC_RELEASE);
    wl_surface_attach(w->sw, w->buf[slot], 0, 0);
    if (wl_proxy_get_version((struct wl_proxy*)w->sw) >= 4)
        wl_surface_damage_buffer(w->sw, 0, 0, INT32_MAX, INT32_MAX);
    else
        wl_surface_damage(w->sw, 0, 0, INT32_MAX, INT32_MAX);
    if (vsync && !w->frame_pending) {
        struct wl_callback* cb = wl_surface_frame(w->sw);
        wl_callback_add_listener(cb, &frame_l, w);
        w->frame = cb;
        w->frame_pending = 1;
    }
    wl_surface_commit(w->sw);
    pthread_mutex_unlock(&w->mu);

    if (wl_display_flush(w->dpy) < 0 && errno == EAGAIN) {
        char c = 1; (void)!write(w->wake[1], &c, 1);   /* thread will poll POLLOUT */
    }
}

/* ---------------- event thread ---------------- */

static void* ev_thread(void* arg) {
    struct wl_wsi* w = arg;
    struct pollfd pf[2];
    pf[0].fd = wl_display_get_fd(w->dpy);
    pf[1].fd = w->wake[0]; pf[1].events = POLLIN;

    while (!__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) {
        while (wl_display_prepare_read_queue(w->dpy, w->q) != 0)
            if (wl_display_dispatch_queue_pending(w->dpy, w->q) < 0) goto dead;

        int fl = wl_display_flush(w->dpy);
        if (fl < 0 && errno != EAGAIN) { wl_display_cancel_read(w->dpy); goto dead; }
        pf[0].events = POLLIN | (fl < 0 ? POLLOUT : 0);
        pf[0].revents = pf[1].revents = 0;

        int r = poll(pf, 2, 500);
        if (r < 0 && errno != EINTR) { wl_display_cancel_read(w->dpy); goto dead; }

        if (pf[1].revents & POLLIN) { char b[16]; while (read(w->wake[0], b, sizeof b) > 0) {} }

        if (r > 0 && (pf[0].revents & POLLIN)) {
            if (wl_display_read_events(w->dpy) < 0) goto dead;
        } else {
            wl_display_cancel_read(w->dpy);
        }
        if (wl_display_dispatch_queue_pending(w->dpy, w->q) < 0) goto dead;
    }
    return NULL;
dead:
    WDBG("[shim-wl] connection error, presenting disabled\n");
    pthread_mutex_lock(&w->mu);
    w->dead = 1;
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
    return NULL;
}

/* Default: NO background thread. The socket is read only by the app thread, inside
 * eglSwapBuffers (like Mesa), so we never steal wake-ups from the app's own poll().
 * SHIM_WL_THREAD=1 restores the old event-thread behaviour (for A/B testing). */
int wl_wsi_start(struct wl_wsi* w) {
    const char* e = getenv("SHIM_WL_THREAD");
    if (!(e && atoi(e))) return 0;
    if (w->th_started) return 0;
    if (pthread_create(&w->th, NULL, ev_thread, w)) return -1;
    w->th_started = 1;
    w->threaded = 1;
    return 0;
}

static long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Reads/dispatches events of OUR queue on the calling thread (prepare_read protocol).
 * Runs the release / frame-done callbacks. Returns events dispatched, <0 on error. */
int wl_wsi_pump(struct wl_wsi* w, int timeout_ms) {
    if (!w || __atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) return -1;
    if (w->threaded) { if (timeout_ms > 0) usleep(1000); return 0; }

    int n = wl_display_dispatch_queue_pending(w->dpy, w->q);
    if (n < 0) goto err;
    if (n > 0) return n;

    while (wl_display_prepare_read_queue(w->dpy, w->q) != 0)
        if (wl_display_dispatch_queue_pending(w->dpy, w->q) < 0) goto err;

    int fl = wl_display_flush(w->dpy);
    if (fl < 0 && errno != EAGAIN) { wl_display_cancel_read(w->dpy); goto err; }

    struct pollfd pf = { .fd = wl_display_get_fd(w->dpy),
                         .events = POLLIN | (fl < 0 ? POLLOUT : 0) };
    int r;
    do { r = poll(&pf, 1, timeout_ms); } while (r < 0 && errno == EINTR);

    if (r > 0 && (pf.revents & POLLIN)) {
        if (wl_display_read_events(w->dpy) < 0) goto err;
    } else {
        wl_display_cancel_read(w->dpy);
    }
    n = wl_display_dispatch_queue_pending(w->dpy, w->q);
    if (n < 0) goto err;
    return n;
err:
    WDBG("[shim-wl] connection error, presenting disabled\n");
    wl_wsi_set_dead(w);
    return -1;
}

/* Blocks (pumping) until the previous wl_surface.frame is done, up to timeout_ms.
 * 0 = done / nothing pending, -1 = timeout. */
int wl_wsi_wait_frame(struct wl_wsi* w, int timeout_ms) {
    long end = mono_ms() + timeout_ms;
    for (;;) {
        pthread_mutex_lock(&w->mu);
        int pend = w->frame_pending && !w->dead && !w->stop;
        pthread_mutex_unlock(&w->mu);
        if (!pend) return 0;
        long left = end - mono_ms();
        if (left <= 0) return -1;
        wl_wsi_pump(w, left < 10 ? (int)left : 10);
    }
}

/* Dispatch release events while the app thread still owns the queue read.
 * The caller guarantees that no other thread reads this display. */
static int wl_wsi_drain_once(struct wl_wsi* w, int timeout_ms) {
    int n = wl_display_dispatch_queue_pending(w->dpy, w->q);
    if (n < 0) return -1;
    if (n > 0) return n;

    while (wl_display_prepare_read_queue(w->dpy, w->q) != 0)
        if (wl_display_dispatch_queue_pending(w->dpy, w->q) < 0) return -1;

    if (wl_display_flush(w->dpy) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(w->dpy);
        return -1;
    }

    struct pollfd pf = { .fd = wl_display_get_fd(w->dpy), .events = POLLIN };
    int r;
    do { r = poll(&pf, 1, timeout_ms); } while (r < 0 && errno == EINTR);
    if (r > 0 && (pf.revents & POLLIN)) {
        if (wl_display_read_events(w->dpy) < 0) return -1;
    } else {
        wl_display_cancel_read(w->dpy);
    }
    n = wl_display_dispatch_queue_pending(w->dpy, w->q);
    return n < 0 ? -1 : n;
}

/* Waits until the compositor released every attached buffer, up to timeout_ms.
 * Returns the number of buffers still held, so teardown can log a leak. */
int wl_wsi_wait_released(struct wl_wsi* w, int timeout_ms) {
    if (!w) return 0;
    long end = mono_ms() + timeout_ms;
    for (;;) {
        int busy = 0;
        for (int i = 0; i < MAXB; i++)
            if (w->buf[i] && !__atomic_load_n(&w->released[i], __ATOMIC_ACQUIRE))
                busy++;
        if (!busy || w->dead) return busy;
        long left = end - mono_ms();
        if (left <= 0) return busy;
        if (wl_wsi_drain_once(w, left < 20 ? (int)left : 20) < 0) return busy;
    }
}

void wl_wsi_set_dead(struct wl_wsi* w) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    w->dead = 1;
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
}

/* Drop the compositor's reference to the current buffer. A compositor keeps
 * the last committed buffer attached until another commit replaces it, so a
 * teardown that only waits for wl_buffer.release() would always time out. */
void wl_wsi_detach(struct wl_wsi* w) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    if (!w->stop && !w->dead && w->sw) {
        wl_surface_attach(w->sw, NULL, 0, 0);
        wl_surface_commit(w->sw);
        wl_display_flush(w->dpy);
    }
    pthread_mutex_unlock(&w->mu);
}

/* Stops only the event thread, leaving the connection usable. Used when a
 * present worker exits for a resize and the wl_wsi is kept alive. */
void wl_wsi_stop_thread(struct wl_wsi* w) {
    if (!w || !w->th_started) return;
    char c = 1; (void)!write(w->wake[1], &c, 1);
    pthread_join(w->th, NULL);
    w->th_started = 0;
}

void wl_wsi_stop(struct wl_wsi* w) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    __atomic_store_n(&w->stop, 1, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
    wl_wsi_stop_thread(w);
}

/* ---------------- create / destroy ---------------- */

static void wsi_free(struct wl_wsi* w) {
    for (int i = 0; i < MAXB; i++) {
        if (w->buf[i]) wl_buffer_destroy(w->buf[i]);
        free(w->cur[i]);
    }
    while (w->retired) {
        struct buf_ud* u = w->retired;
        w->retired = u->next;
        if (u->buf) wl_buffer_destroy(u->buf);
        free(u);
    }
    if (w->frame) wl_callback_destroy(w->frame);
    if (w->shm_map) munmap(w->shm_map, w->shm_size);
    if (w->feedback) zwp_linux_dmabuf_feedback_v1_destroy(w->feedback);
    if (w->shm) wl_shm_destroy(w->shm);
    if (w->sw) wl_proxy_wrapper_destroy(w->sw);
    if (w->dmabuf) zwp_linux_dmabuf_v1_destroy(w->dmabuf);
    if (w->reg) wl_registry_destroy(w->reg);
    if (w->dw) wl_proxy_wrapper_destroy(w->dw);
    if (w->q) { wl_display_flush(w->dpy); wl_event_queue_destroy(w->q); }
    if (w->wake[0] > 0) close(w->wake[0]);
    if (w->wake[1] > 0) close(w->wake[1]);
    if (w->mu_ok) { pthread_mutex_destroy(&w->mu); pthread_cond_destroy(&w->cv); }
    free(w);
}

void wl_wsi_destroy(struct wl_wsi* w) {
    if (!w) return;
    wl_wsi_stop(w);                    /* thread first: no events while destroying proxies */
    wsi_free(w);
}

struct wl_wsi* wl_wsi_create(void* dpy, void* surface, wl_wsi_release_fn rel, void* user) {
    if (!dpy || !surface) return NULL;
    struct wl_wsi* w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->dpy = dpy; w->rel = rel; w->user = user;
    w->wake[0] = w->wake[1] = -1;

    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_mutex_init(&w->mu, NULL);
    pthread_cond_init(&w->cv, &ca);
    pthread_condattr_destroy(&ca);
    w->mu_ok = 1;

    if (pipe2(w->wake, O_CLOEXEC | O_NONBLOCK)) { w->wake[0] = w->wake[1] = -1; goto fail; }

    w->q = wl_display_create_queue(w->dpy);
    if (!w->q) goto fail;
    w->dw = wl_proxy_create_wrapper(w->dpy);
    if (!w->dw) goto fail;
    wl_proxy_set_queue((struct wl_proxy*)w->dw, w->q);

    w->reg = wl_display_get_registry(w->dw);
    wl_registry_add_listener(w->reg, &reg_l, w);
    if (wl_display_roundtrip_queue(w->dpy, w->q) < 0) goto fail;   /* globals */
    if (!w->dmabuf && !w->shm) {
        WDBG("[shim-wl] neither zwp_linux_dmabuf_v1 nor wl_shm is available\n");
        goto fail;
    }
    if (wl_display_roundtrip_queue(w->dpy, w->q) < 0) goto fail;   /* format/modifier */
    if (w->feedback && !w->feedback_done &&
        wl_display_roundtrip_queue(w->dpy, w->q) < 0) goto fail;   /* v4 feedback */

    w->sw = wl_proxy_create_wrapper(surface);
    if (!w->sw) goto fail;
    wl_proxy_set_queue((struct wl_proxy*)w->sw, w->q);

    WDBG("[shim-wl] dmabuf v%u, %d formats\n", w->dmabuf_ver, w->nf);
    for (int i = 0; i < w->nf; i++) {
        WDBG("[shim-wl]   fourcc=0x%x linear=%d implicit=%d mods=%d",
             w->fmts[i].fourcc, w->fmts[i].linear, w->fmts[i].implicit, w->fmts[i].nmods);
        for (int k = 0; k < w->fmts[i].nmods; k++)
            WDBG(" 0x%llx", (unsigned long long)w->fmts[i].mods[k]);
        WDBG("\n");
    }
    return w;
fail:
    wsi_free(w);
    return NULL;
}