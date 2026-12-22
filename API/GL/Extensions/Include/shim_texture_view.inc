/* shim_texture_view.inc - GL_OES_texture_view / GL_EXT_texture_view for libGLESv2_shim.c
 *
 * Wired against the real structure of libGLESv2_shim.c (trampolines + EXPORT wrappers).
 * NOT compiled against your tree: see the EDIT LIST at the bottom.
 *
 * #include "shim_texture_view.inc" inside the existing  #ifndef GLX_SHIM_BUILD  region,
 * right BEFORE remap_norm16_ifmt() (it needs G_mali, real_glGetIntegerv, has_ext_name).
 * Link gl_texture_view.c separately.
 *
 * Everything is lazy: no change to gles_shim_init(); state is created on first use,
 * when a GL context is current. One context / share group is assumed (like the rest of
 * this file, which keeps its state in statics).
 */
#ifndef TV_NO_GL_HEADER
#define TV_NO_GL_HEADER
#endif
#include "gl_texture_view.h"

#ifndef TV_MAX_TEXTURE_SIZE
#define TV_MAX_TEXTURE_SIZE 0x0D33
#define TV_MAX_CUBE_SIZE    0x851C
#define TV_MAX_3D_SIZE      0x8073
#define TV_MAX_LAYERS       0x88FF
#endif

static unsigned remap_norm16_ifmt(unsigned f);          /* defined below this include */

static void     (*real_glGenTextures)(int, unsigned*);
static void     (*real_glDeleteTextures)(int, const unsigned*);
static void     (*real_glBindTexture)(unsigned, unsigned);
static void     (*real_glActiveTexture)(unsigned);
static void     (*real_glTexParameteri)(unsigned, unsigned, int);
static void     (*real_glTexParameterf)(unsigned, unsigned, float);
static void     (*real_glGetTexParameteriv)(unsigned, unsigned, int*);
static void     (*real_glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
static void     (*real_glFramebufferTextureLayer)(unsigned, unsigned, unsigned, int, int);
static void     (*real_glBindImageTexture)(unsigned, unsigned, int, unsigned char, int, unsigned, unsigned);
static void     (*real_glCopyImageSubData)(unsigned, unsigned, int, int, int, int,
                                           unsigned, unsigned, int, int, int, int, int, int, int);

static tv_ctx  *g_tv;
static int      tv_state;                 /* 0 = not tried, 1 = ready, -1 = disabled */
static unsigned tv_pending_err;           /* errors raised by glTextureView*, served by glGetError */

static void tv_no_copy(unsigned a, unsigned b, int c, int d, int e, int f,
                       unsigned g, unsigned h, int i, int j, int k, int l, int m, int n, int o) {
    (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i;(void)j;(void)k;(void)l;(void)m;(void)n;(void)o;
    static int once; if (!once++) fprintf(stderr, "[gles-shim] texture_view: no glCopyImageSubData, Tier 2 views will be empty\n");
}

static int tv_ready(void) {
    if (tv_state) return tv_state > 0;
    if (!G_mali || !real_glGetIntegerv) return 0;          /* too early: do not cache */
#define TVL(n) *(void**)&real_##n = dlsym(G_mali, #n)
    TVL(glGenTextures); TVL(glDeleteTextures); TVL(glBindTexture); TVL(glActiveTexture);
    TVL(glTexParameteri); TVL(glTexParameterf); TVL(glGetTexParameteriv);
    TVL(glFramebufferTexture2D); TVL(glFramebufferTextureLayer); TVL(glBindImageTexture);
    TVL(glCopyImageSubData);
#undef TVL
    if (!real_glCopyImageSubData) *(void**)&real_glCopyImageSubData = dlsym(G_mali, "glCopyImageSubDataEXT");
    if (!real_glCopyImageSubData) *(void**)&real_glCopyImageSubData = dlsym(G_mali, "glCopyImageSubDataOES");
    if (!real_glCopyImageSubData) real_glCopyImageSubData = tv_no_copy;
    if (!real_glGenTextures || !real_glDeleteTextures || !real_glBindTexture ||
        !real_glTexParameteri || !real_glActiveTexture) return tv_state = -1, 0;

    tv_hooks h;
    memset(&h, 0, sizeof h);
    h.GenTextures = real_glGenTextures;       h.DeleteTextures = real_glDeleteTextures;
    h.BindTexture = real_glBindTexture;       h.TexParameteri = real_glTexParameteri;
    h.TexStorage2D = real_glTexStorage2D;     h.TexStorage3D = real_glTexStorage3D;
    h.CopyImageSubData = real_glCopyImageSubData;
    h.RealFormat = remap_norm16_ifmt;         /* norm16 emulation; BCn -> ASTC mapping goes here too */
    real_glGetIntegerv(TV_MAX_TEXTURE_SIZE, &h.max_tex);
    real_glGetIntegerv(TV_MAX_CUBE_SIZE, &h.max_cube);
    real_glGetIntegerv(TV_MAX_3D_SIZE, &h.max_3d);
    real_glGetIntegerv(TV_MAX_LAYERS, &h.max_layers);
    h.has_srgb_decode = has_ext_name("GL_EXT_texture_sRGB_decode");
    h.has_cube_array  = has_ext_name("GL_EXT_texture_cube_map_array") || has_ext_name("GL_OES_texture_cube_map_array");
    h.has_ms_array    = has_ext_name("GL_OES_texture_storage_multisample_2d_array");
    h.has_buffer      = has_ext_name("GL_EXT_texture_buffer") || has_ext_name("GL_OES_texture_buffer");
    /* No shader rewriting: layer-clamped and sRGB-flipped views are served by Tier 2 proxies. */
    h.avoid_shader_variants = 1;
    h.lenient_names = 1;          /* survive a glGenTextures that bypasses glGenTextures() below */
    g_tv = tv_create(&h);
    return tv_state = g_tv ? 1 : -1, tv_state > 0;
}

/* ---- per-unit binding table (app-visible names) ---- */
#define TV_UNITS 32
#define TV_NT    9
static unsigned tv_unit;
static unsigned tv_bound_name[TV_UNITS][TV_NT];

static int tv_tidx(unsigned t) {
    switch (t) {
    case 0x0DE1: return 0;                                  /* 2D */
    case 0x806F: return 1;                                  /* 3D */
    case 0x8513: case 0x8515: case 0x8516: case 0x8517:
    case 0x8518: case 0x8519: case 0x851A: return 2;        /* cube + faces */
    case 0x8C1A: return 3;                                  /* 2D array */
    case 0x9009: return 4;                                  /* cube array */
    case 0x9100: return 5;                                  /* 2D MS */
    case 0x9102: return 6;                                  /* 2D MS array */
    case 0x8C2A: return 7;                                  /* buffer */
    case 0x8D65: return 8;                                  /* external OES */
    default: return -1;
    }
}
static unsigned tv_cur(unsigned tgt) {
    int i = tv_tidx(tgt);
    return i < 0 ? 0 : tv_bound_name[tv_unit][i];
}
static unsigned tv_cube_target(unsigned t) { return (t >= 0x8515 && t <= 0x851A) ? 0x8513 : t; }

/* ---- lifetime / binding ---- */
EXPORT void glActiveTexture(unsigned tex) {
    if (tex >= 0x84C0 && tex < 0x84C0 + TV_UNITS) tv_unit = tex - 0x84C0;
    if (real_glActiveTexture || tv_ready()) real_glActiveTexture(tex);
}

EXPORT void glGenTextures(int n, unsigned* o) {
    if (!tv_ready()) return;
    real_glGenTextures(n, o);
    for (int i = 0; i < n; i++) tv_on_gen(g_tv, o[i]);
}

EXPORT void glDeleteTextures(int n, const unsigned* t) {
    if (!tv_ready()) return;
    zf_fl_delete(n, t);
    for (int i = 0; i < n; i++) {
        for (int u = 0; u < TV_UNITS; u++)
            for (int k = 0; k < TV_NT; k++) if (tv_bound_name[u][k] == t[i]) tv_bound_name[u][k] = 0;
        unsigned real = tv_on_delete(g_tv, t[i]);          /* 0 = store still used by another view */
        if (real) real_glDeleteTextures(1, &real);
    }
}

EXPORT void glBindTexture(unsigned tgt, unsigned name) {
    if (!tv_ready()) return;
    int i = tv_tidx(tgt);
    if (i >= 0) tv_bound_name[tv_unit][i] = name;
    zf_fl_bind();
    tv_on_bind(g_tv, tv_cube_target(tgt), name);
    tv_bound b;
    if (name && tv_resolve(g_tv, name, 0, &b)) {
        real_glBindTexture(b.tier < 0 ? tgt : b.target, b.real);
        return;
    }
    real_glBindTexture(tgt, name);
}

/* ---- storage: called from the existing glTexStorage2D/3D wrappers ---- */
static void tv_after_storage(unsigned tgt, unsigned ifmt, int levels, int w, int h, int d) {
    if (!tv_ready()) return;
    unsigned n = tv_cur(tgt);
    if (n) tv_on_storage(g_tv, n, tv_cube_target(tgt), ifmt, levels, w, h, d);
}

/* ---- the extension entry points ---- */
static void tv_view(unsigned tex, unsigned target, unsigned orig, unsigned ifmt,
                    unsigned minlevel, unsigned numlevels, unsigned minlayer, unsigned numlayers) {
    if (!tv_ready()) return;
    unsigned e = tv_texture_view(g_tv, tex, target, orig, ifmt, minlevel, numlevels, minlayer, numlayers);
    if (e && !tv_pending_err) tv_pending_err = e;
}
EXPORT void glTextureViewOES(unsigned a, unsigned b, unsigned c, unsigned d,
                             unsigned e, unsigned f, unsigned g, unsigned h) { tv_view(a, b, c, d, e, f, g, h); }
EXPORT void glTextureViewEXT(unsigned a, unsigned b, unsigned c, unsigned d,
                             unsigned e, unsigned f, unsigned g, unsigned h) { tv_view(a, b, c, d, e, f, g, h); }

EXPORT unsigned glGetError(void) {
    if (tv_pending_err) { unsigned e = tv_pending_err; tv_pending_err = 0; return e; }
    return real_glGetError ? real_glGetError() : 0;
}

/* ---- parameters ---- */
EXPORT void glTexParameteri(unsigned tgt, unsigned pn, int v) {
    if (zf_fl_param(tgt, pn, v)) return;
    if (tv_ready()) {
        unsigned n = tv_cur(tgt);
        if (n && tv_on_param(g_tv, n, pn, v)) {
            tv_bound b;                                      /* apply now: the texture is bound on this unit,
                                                              * and apps rarely rebind after glTexParameter */
            tv_resolve(g_tv, n, 0, &b);
            return;
        }
    }
    if (real_glTexParameteri) real_glTexParameteri(tgt, pn, v);
}
EXPORT void glTexParameterf(unsigned tgt, unsigned pn, float v) {
    if (pn != 0x813A && pn != 0x813B && zf_fl_param(tgt, pn, (int)v)) return;
    if (tv_ready()) {
        unsigned n = tv_cur(tgt);
        /* LOD params are fractional; they are recorded truncated, so only enum-like params go through tv */
        if (n && pn != 0x813A && pn != 0x813B && tv_on_param(g_tv, n, pn, (int)v)) {
            tv_bound b;
            tv_resolve(g_tv, n, 0, &b);
            return;
        }
    }
    if (real_glTexParameterf) real_glTexParameterf(tgt, pn, v);
}
EXPORT void glGetTexParameteriv(unsigned tgt, unsigned pn, int* o) {
    if (tv_ready()) {
        unsigned n = tv_cur(tgt);
        if (n && tv_get_param(g_tv, n, pn, o)) return;
    }
    if (real_glGetTexParameteriv) real_glGetTexParameteriv(tgt, pn, o);
}

/* ---- writes: one line at the top of the existing wrappers ----
 * The real binding already is the store/proxy (glBindTexture resolved it), so only the
 * level/layer need shifting. tv_resolve here also forward-syncs a stale proxy BEFORE a
 * partial write, so untouched texels are not lost at write-back. */
static void tv_map_write(unsigned tgt, int* lvl, int* zoff) {
    if (!tv_ready()) return;
    unsigned n = tv_cur(tgt);
    tv_bound b;
    if (!n || !tv_resolve(g_tv, n, 0, &b) || b.tier < 0) return;
    *lvl += b.level_off;
    if (zoff) *zoff += b.layer_off;
    tv_mark_written(g_tv, n);
}

EXPORT void glFramebufferTexture2D(unsigned fb, unsigned att, unsigned textarget, unsigned tex, int level) {
    if (tex && tv_ready()) {
        tv_bound b;
        if (tv_resolve(g_tv, tex, 0, &b) && b.tier >= 0) {
            real_glFramebufferTexture2D(fb, att, textarget, b.real, level + b.level_off);
            tv_mark_written(g_tv, tex);           /* conservative: assume it will be drawn to */
            return;
        }
    }
    if (real_glFramebufferTexture2D) real_glFramebufferTexture2D(fb, att, textarget, tex, level);
}
EXPORT void glFramebufferTextureLayer(unsigned fb, unsigned att, unsigned tex, int level, int layer) {
    if (tex && tv_ready()) {
        tv_bound b;
        if (tv_resolve(g_tv, tex, 0, &b) && b.tier >= 0) {
            real_glFramebufferTextureLayer(fb, att, b.real, level + b.level_off, layer + b.layer_off);
            tv_mark_written(g_tv, tex);
            return;
        }
    }
    if (real_glFramebufferTextureLayer) real_glFramebufferTextureLayer(fb, att, tex, level, layer);
}

EXPORT void glBindImageTexture(unsigned unit, unsigned tex, int level, unsigned char layered,
                               int layer, unsigned access, unsigned fmt) {
    if (tex && tv_ready()) {
        tv_bound b;
        if (tv_resolve(g_tv, tex, 1, &b) && b.tier >= 0) {   /* for_image = 1 enables Tier 1 */
            /* layered + layer_off != 0 cannot be expressed here; with avoid_shader_variants this
             * only happens for tier 1 views over array stores: add the offset in the shader. */
            real_glBindImageTexture(unit, b.real, level + b.level_off,
                                    layered, layered ? 0 : layer + b.layer_off, access, fmt);
            if (access != 0x88B8 /* READ_ONLY */) {
                /* tier 1 writes land in the STORE; marking the proxy dirty would write stale data back */
                if (b.tier == 1) tv_mark_store_written(g_tv, tex); else tv_mark_written(g_tv, tex);
            }
            return;
        }
    }
    if (real_glBindImageTexture) real_glBindImageTexture(unit, tex, level, layered, layer, access, fmt);
}

/* ---- extension strings: names to append in glGetString/glGetStringi/glGetIntegerv ---- */
static const char* TV_EXTS[] = { "GL_OES_texture_view", "GL_EXT_texture_view" };
#define TV_NEXTS 2

/* ===================== EDIT LIST for libGLESv2_shim.c =====================
 *
 * 1. Both rename blocks (the #undef list before AND after the X() trampolines): add
 *      glGenTextures glDeleteTextures glBindTexture glActiveTexture glTexParameteri
 *      glTexParameterf glGetTexParameteriv glFramebufferTexture2D glFramebufferTextureLayer
 *      glBindImageTexture glGetError
 *    (#undef x / #define x shim_tramp_x), so their trampolines don't collide with the wrappers.
 *    glTextureViewOES/EXT are not in the Mali list, so they need no rename.
 *
 * 2. Add  #include "shim_texture_view.inc"  just before remap_norm16_ifmt().
 *
 * 3. Existing wrappers, one line each:
 *      glTexStorage2D : after real_glTexStorage2D(...)  ->  tv_after_storage(tgt, ifmt, levels, w, h, 1);
 *      glTexStorage3D : after real_glTexStorage3D(...)  ->  tv_after_storage(tgt, ifmt, levels, w, h, d);
 *      glTexSubImage2D: first line (before the norm16 branch) ->  tv_map_write(tgt, &lvl, NULL);
 *      glTexSubImage3D: first line                          ->  tv_map_write(tgt, &lvl, &zoff);
 *    (same for glCompressedTexSubImage2D/3D if you wrap them for the BCn -> ASTC path)
 *
 * 4. shim_gles_get_hook() table: add
 *      glGenTextures glDeleteTextures glBindTexture glActiveTexture glTexParameteri
 *      glTexParameterf glGetTexParameteriv glFramebufferTexture2D glFramebufferTextureLayer
 *      glBindImageTexture glGetError glTextureViewOES glTextureViewEXT
 *    otherwise loaders that use eglGetProcAddress (glad, epoxy, SDL) bypass everything.
 *
 * 5. Extension string: glGetString / glGetStringi / glGetIntegerv currently inject only when
 *    norm16_needed(). Make the condition (norm16_needed() || tv_ready()) and append TV_EXTS[]
 *    after the norm16 names (count +TV_NEXTS in glGetIntegerv, indices n.. in glGetStringi).
 *    Advertise ONLY if Mali exposes glCopyImageSubData (ES 3.2 core or EXT/OES_copy_image).
 *
 * KNOWN LIMITS (next steps)
 *  - Tier 2 proxies are re-synced at glBindTexture / write time, not at draw time. If the store
 *    is written after the proxy was bound (FBO draw, image store, compute), the proxy stays stale
 *    until the next bind. Fix: tv epoch counter + re-resolve bound proxied views before
 *    glDraw* and glDispatchCompute.
 *  - Not wrapped yet: glTexParameteriv/fv, glTexStorage2D/3DMultisample (MS stores are not
 *    tracked, so MS views fail with INVALID_OPERATION), glTexStorage on an immutable view
 *    (should raise INVALID_OPERATION), glGetIntegerv(TEXTURE_BINDING_*) returns the real name.
 *  - GLX_SHIM_BUILD (libGL.so.1): glBindImageTexture there already goes through
 *    glx_bind_image_texture_hook; chain it instead of dlsym(G_mali, ...) before reusing this file.
 * ====================================================================== */
