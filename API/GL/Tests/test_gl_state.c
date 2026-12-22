/*
 * test_gl_state.c - regression test for the Desktop GL -> Mali GLES shim's
 * state-semantics changes (buffer-name pooling, immediate FBO state,
 * per-context state, DSA buffer hooks).
 *
 * Build/run on Termux/Pixel with a live X11 display:
 *   clang -O2 -o test_gl_state test_gl_state.c -L$PREFIX/lib -lX11 -lGL -ldl \
 *         -Wl,-rpath,$PREFIX/lib
 *   LD_LIBRARY_PATH=$HOME/Mali_Termux-wsi/build:$PREFIX/lib \
 *       DISPLAY=:0 ./test_gl_state
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void* Display;
typedef unsigned long GLXDrawable;
typedef void* GLXContext;
typedef void* GLXFBConfig;
typedef void* GLXVisualInfo;

extern Display* XOpenDisplay(const char*);
extern int XCloseDisplay(Display*);
extern GLXFBConfig* glXChooseFBConfig(Display*, int, const int*, int*);
extern GLXContext glXCreateNewContext(Display*, GLXFBConfig, int, GLXContext, int);
extern GLXDrawable glXCreatePbuffer(Display*, GLXFBConfig, const int*);
extern int glXMakeCurrent(Display*, GLXDrawable, GLXContext);
extern void glXDestroyContext(Display*, GLXContext);
extern void glXDestroyPbuffer(Display*, GLXDrawable);
extern void* glXGetProcAddressARB(const unsigned char*);

extern void glGenBuffers(int, unsigned*);
extern void glDeleteBuffers(int, const unsigned*);
extern void glBindBuffer(unsigned, unsigned);
extern void glBindBufferBase(unsigned, unsigned, unsigned);
extern void glBufferData(unsigned, long, const void*, unsigned);
extern void glBufferSubData(unsigned, long, long, const void*);
extern void glGetBufferSubData(unsigned, long, long, void*);
extern void glGetBufferParameteriv(unsigned, unsigned, int*);
extern unsigned char glIsBuffer(unsigned);
extern void* glMapBufferRange(unsigned, long, long, unsigned);
extern unsigned char glUnmapBuffer(unsigned);
extern unsigned glGetError(void);
extern void glGenFramebuffers(int, unsigned*);
extern void glDeleteFramebuffers(int, const unsigned*);
extern void glBindFramebuffer(unsigned, unsigned);
extern void glGetIntegerv(unsigned, int*);
extern const unsigned char* glGetString(unsigned);
extern void glFinish(void);

#define SSBO 0x90D2
#define FB 0x8D40
#define DRAW_BIND 0x8CA6
#define READ_BIND 0x8CAA
#define BUF_SIZE 0x8764
#define BUF_USAGE 0x8765
#define DYNAMIC_DRAW 0x88E8
#define DYNAMIC_STORAGE_BIT 0x0100
#define MAP_READ 1

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
static unsigned drain_err(void) {
    unsigned e, n = 0;
    while ((e = glGetError()) != 0 && n++ < 16) {}
    return e;
}


static void test_generic_bind_cache(void) {
    /* glBindBufferBase/Range also update the generic binding for
     * UBO/SSBO/atomic/TF targets. A following glBindBuffer must not be
     * skipped as redundant just because that name was cached earlier. */
    unsigned u[2] = {0, 0}, s[2] = {0, 0};
    unsigned char pat[128];
    for (int i = 0; i < 128; i++) pat[i] = (unsigned char)(i + 1);
    glGenBuffers(2, u);
    glBindBuffer(0x8A11, u[0]);
    glBufferData(0x8A11, 64, pat, DYNAMIC_DRAW);
    glBindBuffer(0x8A11, u[1]);
    glBufferData(0x8A11, 128, pat, DYNAMIC_DRAW);
    glBindBufferBase(0x8A11, 0, u[0]);
    glBindBuffer(0x8A11, u[1]);                 /* cache must not skip this */
    int sz = -1;
    glGetBufferParameteriv(0x8A11, BUF_SIZE, &sz);
    CHECK(sz == 128, "UBO generic binding cache desync: size %d expected 128", sz);
    glBindBufferBase(0x8A11, 0, u[1]);
    glBindBuffer(0x8A11, u[0]);
    glGetBufferParameteriv(0x8A11, BUF_SIZE, &sz);
    CHECK(sz == 64, "UBO generic binding cache desync (reverse): size %d expected 64", sz);

    glGenBuffers(2, s);
    glBindBuffer(SSBO, s[0]);
    glBufferData(SSBO, 64, pat, DYNAMIC_DRAW);
    glBindBuffer(SSBO, s[1]);
    glBufferData(SSBO, 128, pat, DYNAMIC_DRAW);
    glBindBufferBase(SSBO, 0, s[0]);
    glBufferData(SSBO, 256, pat, DYNAMIC_DRAW);  /* must resize s[0], not stale id */
    glBindBuffer(SSBO, s[1]);
    glGetBufferParameteriv(SSBO, BUF_SIZE, &sz);
    CHECK(sz == 128, "SSBO bind-base/data corrupted sibling buffer: size %d", sz);
    glBindBuffer(SSBO, s[0]);
    glGetBufferParameteriv(SSBO, BUF_SIZE, &sz);
    CHECK(sz == 256, "SSBO bind-base/data updated wrong buffer: size %d expected 256", sz);

    glDeleteBuffers(2, u);
    glDeleteBuffers(2, s);
    glFinish();
    drain_err();
}


static void test_core_buffer_storage(void) {
    typedef void (*P_bs)(unsigned, long, const void*, unsigned);
    P_bs p_bs = (P_bs)glXGetProcAddressARB((const unsigned char*)"glBufferStorage");
    if (!p_bs) p_bs = (P_bs)glXGetProcAddressARB((const unsigned char*)"glBufferStorageEXT");
    if (!p_bs) { fprintf(stderr, "glBufferStorage unavailable; skipped\n"); return; }
    unsigned b = 0;
    unsigned char pat[64], rd[64];
    for (int i = 0; i < 64; i++) pat[i] = (unsigned char)(i * 5 + 7);
    glGenBuffers(1, &b);
    glBindBuffer(0x8F37, b);                       /* COPY_WRITE scratch target */
    p_bs(0x8F37, 64, pat, DYNAMIC_STORAGE_BIT | MAP_READ);
    int sz = -1;
    glGetBufferParameteriv(0x8F37, BUF_SIZE, &sz);
    CHECK(sz == 64, "core glBufferStorage size %d", sz);
    glBufferData(0x8F37, 128, pat, DYNAMIC_DRAW);   /* immutable: must be ignored */
    drain_err();
    glGetBufferParameteriv(0x8F37, BUF_SIZE, &sz);
    CHECK(sz == 64, "core immutable store resized to %d", sz);
    memset(rd, 0, sizeof rd);
    glGetBufferSubData(0x8F37, 0, 64, rd);
    drain_err();
    CHECK(memcmp(rd, pat, 64) == 0, "core immutable store contents changed");
    glDeleteBuffers(1, &b);
    glFinish();
    drain_err();
}

static void test_storage_shadow_tombstones(void) {
    /* Every glBufferStorage/glBufferData records immutable/shadow metadata
     * keyed by GL buffer name. Deleting and regenerating names must tombstone
     * that entry and keep the live-entry count correct when tombstones are
     * recycled; otherwise a stale immutable flag silently skips the driver
     * storage allocation for the next buffer using that name. */
    typedef void (*P_bs)(unsigned, long, const void*, unsigned);
    P_bs p_bs = (P_bs)glXGetProcAddressARB((const unsigned char*)"glBufferStorage");
    if (!p_bs) p_bs = (P_bs)glXGetProcAddressARB((const unsigned char*)"glBufferStorageEXT");
    if (!p_bs) { fprintf(stderr, "glBufferStorage unavailable; skipped\n"); return; }
    const unsigned PERSIST_READ = 0x0040 | MAP_READ;
    for (int i = 0; i < 256; i++) {
        unsigned b = 0;
        const long sz = 256 + (long)(i % 17) * 16;
        glGenBuffers(1, &b);
        glBindBuffer(SSBO, b);
        p_bs(SSBO, sz, NULL, PERSIST_READ);
        int got = -1;
        glGetBufferParameteriv(SSBO, BUF_SIZE, &got);
        CHECK(got == (int)sz, "storage reuse iter %d id %u size %d expected %ld", i, b, got, sz);
        void* p = glMapBufferRange(SSBO, 0, sz, PERSIST_READ);
        CHECK(p != NULL, "storage reuse iter %d id %u map failed", i, b);
        if (p) glUnmapBuffer(SSBO);
        glBindBuffer(SSBO, 0);
        glDeleteBuffers(1, &b);
        if (fails) break;
    }
    glFinish();
    drain_err();
}

static void test_dsa_buffers(void) {
    typedef void (*P_create)(int, unsigned*);
    typedef void (*P_ndata)(unsigned, long, const void*, unsigned);
    typedef void (*P_nstorage)(unsigned, long, const void*, unsigned);
    typedef void (*P_nsub)(unsigned, long, long, const void*);
    typedef void (*P_nget)(unsigned, long, long, void*);
    typedef void (*P_nparam)(unsigned, unsigned, int*);
    P_create p_create = (P_create)glXGetProcAddressARB((const unsigned char*)"glCreateBuffers");
    P_ndata p_ndata = (P_ndata)glXGetProcAddressARB((const unsigned char*)"glNamedBufferData");
    P_nstorage p_nstorage = (P_nstorage)glXGetProcAddressARB((const unsigned char*)"glNamedBufferStorage");
    P_nsub p_nsub = (P_nsub)glXGetProcAddressARB((const unsigned char*)"glNamedBufferSubData");
    P_nget p_nget = (P_nget)glXGetProcAddressARB((const unsigned char*)"glGetNamedBufferSubData");
    P_nparam p_nparam = (P_nparam)glXGetProcAddressARB((const unsigned char*)"glGetNamedBufferParameteriv");
    if (!p_create || !p_ndata || !p_nstorage || !p_nsub || !p_nget || !p_nparam) {
        fprintf(stderr, "DSA buffer entry points unavailable; skipped\n");
        return;
    }
    unsigned ids[2] = {0, 0};
    unsigned char pat[128], pat2[4] = {0xde, 0xad, 0xbe, 0xef}, rd[128];
    for (int i = 0; i < 128; i++) pat[i] = (unsigned char)(i * 7 + 3);
    p_create(2, ids);
    CHECK(glIsBuffer(ids[0]) && glIsBuffer(ids[1]), "glCreateBuffers objects not reported live");
    p_ndata(ids[0], 128, pat, DYNAMIC_DRAW);
    int sz = -1;
    p_nparam(ids[0], BUF_SIZE, &sz);
    CHECK(sz == 128, "DSA buffer size %d", sz);
    p_nsub(ids[0], 16, 4, pat2);
    memset(rd, 0, sizeof rd);
    p_nget(ids[0], 16, 4, rd);
    CHECK(memcmp(rd, pat2, 4) == 0, "DSA subdata/readback mismatch");
    unsigned char pat3[64];
    for (int i = 0; i < 64; i++) pat3[i] = (unsigned char)(i ^ 0x5a);
    p_nstorage(ids[1], 64, pat3, DYNAMIC_STORAGE_BIT | MAP_READ);
    p_nparam(ids[1], BUF_SIZE, &sz);
    CHECK(sz == 64, "DSA immutable buffer size %d", sz);
    memset(rd, 0, sizeof rd);
    p_nget(ids[1], 0, 64, rd);
    CHECK(memcmp(rd, pat3, 64) == 0, "DSA immutable readback mismatch");
    p_ndata(ids[1], 128, pat, DYNAMIC_DRAW);          /* must not replace immutable store */
    drain_err();
    p_nparam(ids[1], BUF_SIZE, &sz);
    CHECK(sz == 64, "immutable store size changed to %d", sz);
    memset(rd, 0, sizeof rd);
    p_nget(ids[1], 0, 64, rd);
    drain_err();
    CHECK(memcmp(rd, pat3, 64) == 0, "immutable store contents changed");
    glDeleteBuffers(2, ids);
    CHECK(!glIsBuffer(ids[0]) && !glIsBuffer(ids[1]), "deleted DSA names still live");
    glFinish();
}

int main(void) {
    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "no display\n"); return 2; }
    int n = 0;
    GLXFBConfig* cfgs = glXChooseFBConfig(dpy, 0, NULL, &n);
    if (!cfgs || !n) { fprintf(stderr, "no fbconfig\n"); return 2; }
    GLXFBConfig cfg = cfgs[0];
    int pbattr[] = { 0x8041, 64, 0x8040, 64, 0 };
    GLXDrawable pb = glXCreatePbuffer(dpy, cfg, pbattr);
    if (!pb) { fprintf(stderr, "no pbuffer\n"); return 2; }
    GLXContext ctx = glXCreateNewContext(dpy, cfg, 1, NULL, 1);
    if (!ctx || !glXMakeCurrent(dpy, pb, ctx)) { fprintf(stderr, "make current failed\n"); return 2; }
    fprintf(stderr, "GL_VERSION=%s GL_RENDERER=%s\n", glGetString(0x1F02), glGetString(0x1F01));
    drain_err();

    /* Pooled SSBO names: recycling, fresh zero-size/unbound semantics. */
    unsigned a[8], b[8];
    memset(a, 0, sizeof a); memset(b, 0, sizeof b);
    glGenBuffers(8, a);
    unsigned char pat[512], pat2[256];
    for (int i = 0; i < 512; i++) pat[i] = (unsigned char)(i * 3 + 1);
    for (int i = 0; i < 256; i++) pat2[i] = (unsigned char)(i ^ 0x5a);
    for (int i = 0; i < 8; i++) {
        glBindBuffer(SSBO, a[i]);
        glBufferData(SSBO, 512, pat, DYNAMIC_DRAW);
    }
    drain_err();
    glDeleteBuffers(8, a);
    drain_err();
    glGenBuffers(8, b);
    int same = 0;
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++) if (b[i] == a[j]) same++;
    CHECK(same >= 4, "buffer pool did not recycle names (%d reused)", same);
    CHECK(!glIsBuffer(b[0]), "fresh generated pooled name is reported as live");
    glBindBuffer(SSBO, b[0]);
    CHECK(glIsBuffer(b[0]), "bound buffer name is not reported live");
    for (int i = 0; i < 8; i++) {
        glBindBuffer(SSBO, b[i]);
        int sz = -1, usage = -1;
        glGetBufferParameteriv(SSBO, BUF_SIZE, &sz);
        glGetBufferParameteriv(SSBO, BUF_USAGE, &usage);
        unsigned e = drain_err();
        CHECK(sz == 0, "fresh recycled id %u reports size %d", b[i], sz);
        CHECK(e == 0, "fresh size query set error 0x%x", e);
        if (i < 2) {
            glBufferSubData(SSBO, 0, 4, pat);
            drain_err();
            void* p = glMapBufferRange(SSBO, 0, 4, MAP_READ);
            e = drain_err();
            CHECK(p == NULL, "fresh map returned storage p=%p e=0x%x", p, e);
            if (p) glUnmapBuffer(SSBO);
        }
        glBufferData(SSBO, 256, pat2, DYNAMIC_DRAW);
        glGetBufferParameteriv(SSBO, BUF_SIZE, &sz);
        CHECK(sz == 256, "new store size %d", sz);
        unsigned char rd[256];
        memset(rd, 0, sizeof rd);
        glGetBufferSubData(SSBO, 0, 256, rd);
        e = drain_err();
        CHECK(e == 0 && memcmp(rd, pat2, 256) == 0,
              "subdata readback mismatch e=0x%x first=%02x/%02x", e, rd[0], pat2[0]);
    }
    unsigned probe = b[0];
    glDeleteBuffers(8, b);
    CHECK(!glIsBuffer(probe), "deleted pooled name still reported live");
    glFinish();
    drain_err();

    test_generic_bind_cache();
    test_core_buffer_storage();
    test_storage_shadow_tombstones();
    test_dsa_buffers();

    /* FBO state: bind, deletion while bound, per-context save/restore. */
    unsigned fb0 = 0, fb1 = 0, fb2 = 0;
    glGenFramebuffers(1, &fb0);
    glGenFramebuffers(1, &fb1);
    glBindFramebuffer(FB, fb0);
    glBindFramebuffer(FB, fb1);
    int q = -1;
    glGetIntegerv(DRAW_BIND, &q);
    CHECK((unsigned)q == fb1, "draw binding %d expected %u", q, fb1);
    glDeleteFramebuffers(1, &fb1);
    q = -1; glGetIntegerv(DRAW_BIND, &q);
    CHECK(q == 0, "after deleting bound fb draw binding=%d", q);
    glGetIntegerv(READ_BIND, &q);
    CHECK(q == 0, "after deleting bound fb read binding=%d", q);
    glGenFramebuffers(1, &fb2);
    q = -1; glGetIntegerv(DRAW_BIND, &q);
    CHECK(q == 0, "reusing deleted fb id must not re-bind: binding=%d fb2=%u", q, fb2);
    drain_err();

    GLXContext ctx2 = glXCreateNewContext(dpy, cfg, 1, ctx, 1);
    CHECK(ctx2 != NULL, "ctx2 create");
    glBindFramebuffer(FB, fb2);
    CHECK(glXMakeCurrent(dpy, pb, ctx2), "make ctx2");
    q = -1; glGetIntegerv(DRAW_BIND, &q);
    CHECK(q == 0, "ctx2 initial draw binding=%d", q);
    unsigned fb3 = 0;
    glGenFramebuffers(1, &fb3);
    glBindFramebuffer(FB, fb3);
    CHECK(glXMakeCurrent(dpy, pb, ctx), "make ctx1 again");
    q = -1; glGetIntegerv(DRAW_BIND, &q);
    CHECK((unsigned)q == fb2, "ctx1 restored fb2: got %d expected %u", q, fb2);
    CHECK(glXMakeCurrent(dpy, pb, ctx2), "make ctx2 again");
    q = -1; glGetIntegerv(DRAW_BIND, &q);
    CHECK((unsigned)q == fb3, "ctx2 restored pending fb3: got %d expected %u", q, fb3);
    glDeleteFramebuffers(1, &fb3);
    CHECK(glXMakeCurrent(dpy, pb, ctx), "make ctx1 final");
    glBindFramebuffer(FB, 0);
    drain_err();
    glFinish();

    glXDestroyContext(dpy, ctx2);
    glXDestroyContext(dpy, ctx);
    glXDestroyPbuffer(dpy, pb);
    XCloseDisplay(dpy);
    if (fails) { fprintf(stderr, "FAILURES=%d\n", fails); return 1; }
    fprintf(stderr, "ALL OK\n");
    return 0;
}
