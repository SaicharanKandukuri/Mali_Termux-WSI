/*
 * gl_es_emul.c - included by glx_shim.c AFTER gl_compat.c.
 *   glGetString / glGetStringi / glGetIntegerv : ES1 -> "1.5 (...)", ES2 -> "2.1 (...)" + GLSL 1.20,
 *                                                ES3 -> "3.2 (Core Profile) (...)" or "4.6 (Core Profile) (...)"
 *   glShaderSource (ES2/ES3 ctx):
 *       GLSL 1.30-1.50/4.30 -> GLSL ES 3.20 (in/out, texture(), layout...)
 *       GLSL 1.10/1.20 (or no #version) -> GLSL ES 1.00 (attribute/varying/gl_FragColor/texture2D)
 *       #version ... es / #version 100 -> unchanged
 *       sampler1D / sampler2DRect / sampler1DArray -> mapped to sampler2D
 *   glCompressedTex[Sub]Image2D/3D: S3TC (DXT1/3/5, +sRGB), RGTC (BC4/BC5) and BPTC (BC6H/BC7) decoded on CPU
 *   glClearBufferData / glClearBufferSubData: emulation over ES 3.1 via glMapBufferRange.
 * Debug: GL_DEBUG=1 / MALI_DEBUG=1 / EGL_DEBUG=1, GLX_SHADER_DUMP=1 (shaders sent to Mali, on stderr), GLX_TRACE=1 (queries on stdout).
 * Extra: GLX_HIDE_EXT="GL_EXT_1,GL_EXT_2" for filtering problematic extensions.
 */

static void glx_fb_flush_pending(void);
static void glx_fb_dsa_save(int* d, int* r);
static void glx_fb_dsa_bind(unsigned draw, unsigned read);
static void glx_fb_dsa_restore(int d, int r);
static void glx_shadow_invalidate_gpu(unsigned id);
static void glx_shadow_named_data(unsigned id, long sz, const void* data, unsigned usage);
static void glx_shadow_named_sub_data(unsigned id, long off, long sz, const void* data);
static void glx_shadow_named_storage(unsigned id, long sz, const void* data, unsigned flags);
static void glx_shadow_named_mapped(unsigned id, int write);
static void glx_shadow_named_unmapped(unsigned id);
static void glx_shadow_named_invalidate(unsigned id);
static void glx_buf_note_target(unsigned id, unsigned target);
static void glx_buf_note_immutable(unsigned id);
static void glx_buf_touch(unsigned id);
static void glx_buf_fresh_reset_named(unsigned id);
static int glx_buffer_is_immutable(unsigned id);
static unsigned glx_bound_id_for_target(unsigned target);
static int glx_generic_binding_matches(unsigned target, unsigned buf);
static void glx_note_generic_binding(unsigned target, unsigned buf);
static void glx_restore_ssbo_generic_binding(void);
static void xs_note_gpu_write(void);
static void xs_note_tex_bind_at(unsigned unit, unsigned target);
static unsigned glx_cur_ssbo_bound;
static unsigned glx_cur_draw_indirect_bound;
static unsigned glx_cur_array_bound;
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

static inline double pf_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}
static inline int pf_on(void) {
    static int cached = -1;
    if (cached < 0) { const char* e = getenv("GLX_PROFILE"); cached = (e && e[0] && e[0] != '0'); }
    return cached;
}
static inline long pf_rss_kb(void) {
    FILE* f = fopen("/proc/self/statm", "r");
    long sz = 0, res = 0;
    if (f) { if (fscanf(f, "%ld %ld", &sz, &res) != 2) res = 0; fclose(f); }
    return res * (sysconf(_SC_PAGESIZE) / 1024);
}
static __thread double pf_glslang_ms, pf_cross_ms, pf_post_ms, pf_prep_ms, pf_opt_ms;
static inline int ml_on(void) {
    static int c = -1;
    if (c < 0) { const char* e = getenv("GLX_MEMLOG"); c = (e && e[0] && e[0] != '0'); }
    return c;
}
static void ml_texture(const char* what, unsigned tgt, int lvl, int w, int h, unsigned ifmt) {
    if (!ml_on()) return;
    fprintf(stderr, "[mem] %s tgt=0x%x lvl=%d %dx%d ifmt=0x%x rss=%ld\n",
            what, tgt, lvl, w, h, ifmt, pf_rss_kb());
}
/* Map desktop formats unsupported by Mali ES image/storage to ES-compatible ones.
 * Kept in sync with gl_fix_image_format_tokens()'s GLSL token map. */
static unsigned gl_map_es_image_format(unsigned f) {
    switch (f) {
    case 0x8059: return 0x881A; /* RGB10_A2 -> RGBA16F */
    case 0x906F: return 0x8D76; /* RGB10_A2UI -> RGBA16UI */
    case 0x805B: return 0x881A; /* RGBA16 -> RGBA16F */
    case 0x8F9B: return 0x881A; /* RGBA16_SNORM -> RGBA16F */
    case 0x822C: return 0x881A; /* RG16 -> RGBA16F */
    case 0x8F99: return 0x8F97; /* RG16_SNORM -> RGBA8_SNORM */
    case 0x822F: return 0x881A; /* RG16F -> RGBA16F */
    case 0x8230: return 0x8814; /* RG32F -> RGBA32F */
    case 0x823A: return 0x8D76; /* RG16UI -> RGBA16UI */
    case 0x8239: return 0x8D88; /* RG16I -> RGBA16I */
    case 0x822B: return 0x8058; /* RG8 -> RGBA8 */
    case 0x8F95: return 0x8F97; /* RG8_SNORM -> RGBA8_SNORM */
    case 0x8238: return 0x8D7C; /* RG8UI -> RGBA8UI */
    case 0x8237: return 0x8D8E; /* RG8I -> RGBA8I */
    case 0x822D: return 0x822E; /* R16F -> R32F */
    case 0x822A: return 0x822E; /* R16 -> R32F */
    case 0x8F98: return 0x822E; /* R16_SNORM -> R32F */
    case 0x8234: return 0x8236; /* R16UI -> R32UI */
    case 0x8233: return 0x8235; /* R16I -> R32I */
    case 0x8229: return 0x822E; /* R8 -> R32F */
    case 0x8F94: return 0x822E; /* R8_SNORM -> R32F */
    case 0x8232: return 0x8236; /* R8UI -> R32UI */
    case 0x8231: return 0x8235; /* R8I -> R32I */
    case 0x8C3A: return 0x881A; /* R11F_G11F_B10F -> RGBA16F */
    default: return f;
    }
}
/* Storage mapping avoids touching UI/common formats (R8, RG8, RGBA8, sRGB). */
static unsigned gl_map_es_storage_format(unsigned f) {
    switch (f) {
    case 0x8059: return 0x881A;
    case 0x906F: return 0x8D76;
    case 0x805B: return 0x881A;
    case 0x8F9B: return 0x881A;
    case 0x822C: return 0x881A;
    case 0x8F99: return 0x8F97;
    case 0x822F: return 0x881A;
    case 0x8230: return 0x8814;
    case 0x823A: return 0x8D76;
    case 0x8239: return 0x8D88;
    case 0x8238: return 0x8D7C;
    case 0x8237: return 0x8D8E;
    case 0x822D: return 0x822E;
    case 0x822A: return 0x822E;
    case 0x8F98: return 0x822E;
    case 0x8234: return 0x8236;
    case 0x8233: return 0x8235;
    case 0x8232: return 0x8236;
    case 0x8231: return 0x8235;
    case 0x8C3A: return 0x881A;
    /* leave 0x8229 R8, 0x822B RG8, 0x8F94 R8_SNORM, 0x8F95 RG8_SNORM, RGBA8, sRGB untouched */
    default: return f;
    }
}
/* Texture metadata for emulating desktop glTextureView (ES has no texture views). */
typedef struct { unsigned tex, target, ifmt; int w, h, d, levels; } tv_info;
static tv_info tv_tab[2048]; static int tv_n;
static int tv_find(unsigned tex) { for (int i = 0; i < tv_n; i++) if (tv_tab[i].tex == tex) return i; return -1; }
static void tv_set(unsigned tex, unsigned target, unsigned ifmt, int levels, int w, int h, int d) {
    if (!tex) return;
    int i = tv_find(tex);
    if (i < 0) { if (tv_n >= 2048) return; i = tv_n++; tv_tab[i].tex = tex; }
    tv_tab[i].target = target; tv_tab[i].ifmt = ifmt; tv_tab[i].levels = levels;
    tv_tab[i].w = w; tv_tab[i].h = h; tv_tab[i].d = d;
}
static const tv_info* tv_get(unsigned tex) { int i = tv_find(tex); return i < 0 ? NULL : &tv_tab[i]; }

/* Desktop glTextureView emulation: alias the view name onto the origin texture
 * with subresource offset translation (ES has no texture views). */
static unsigned tv_bind_pname(unsigned target);
typedef struct {
    unsigned view, orig, target, ifmt;
    int minlevel, numlevels, minlayer, numlayers;
    int w, h, d;
    int has_storage, dirty;
} tv_view;
static tv_view tv_views[256];
static int tv_nviews;
static tv_view* tv_view_find(unsigned tex) {
    for (int i = 0; i < tv_nviews; i++) if (tv_views[i].view == tex) return &tv_views[i];
    return NULL;
}
static void tv_view_remove(unsigned tex) {
    for (int i = 0; i < tv_nviews; i++)
        if (tv_views[i].view == tex) { tv_views[i] = tv_views[--tv_nviews]; return; }
    for (int i = tv_nviews - 1; i >= 0; i--)
        if (tv_views[i].orig == tex) tv_views[i] = tv_views[--tv_nviews];
}
static unsigned tv_orig(unsigned tex) {
    tv_view* v = tv_view_find(tex);
    return v ? v->orig : tex;
}
static int tv_ensure_storage(tv_view* v) {
    if (v->has_storage) return 1;
    if (!G_mali) return 0;
    typedef void (*N_gi)(unsigned, int*);
    typedef void (*N_bt)(unsigned, unsigned);
    typedef void (*N_ts2)(unsigned, int, unsigned, int, int);
    typedef void (*N_ts3)(unsigned, int, unsigned, int, int, int);
    typedef void (*N_tp)(unsigned, unsigned, int);
    N_gi gi = (N_gi)dlsym(G_mali, "glGetIntegerv");
    N_bt bt = (N_bt)dlsym(G_mali, "glBindTexture");
    N_tp tp = (N_tp)dlsym(G_mali, "glTexParameteri");
    if (!gi || !bt || !tp) return 0;
    unsigned target = v->target;
    int old = 0; unsigned bp = tv_bind_pname(target);
    if (bp) gi(bp, &old);
    bt(target, v->view);
    unsigned f = gl_map_es_storage_format(v->ifmt);
    if (target == 0x8C1A || target == 0x9009 || target == 0x806F) {
        N_ts3 ts3 = (N_ts3)dlsym(G_mali, "glTexStorage3D");
        if (!ts3) { bt(target, (unsigned)old); return 0; }
        int d = target == 0x8C1A || target == 0x9009 ? (v->d > 0 ? v->d : v->numlayers) : v->d;
        if (d < 1) d = 1;
        ts3(target, v->numlevels, f, v->w, v->h, d);
    } else {
        N_ts2 ts2 = (N_ts2)dlsym(G_mali, "glTexStorage2D");
        if (!ts2) { bt(target, (unsigned)old); return 0; }
        ts2(target, v->numlevels, f, v->w, v->h);
    }
    tp(target, 0x2801, 0x2601);
    tp(target, 0x2800, 0x2601);
    tp(target, 0x813D, v->numlevels > 0 ? v->numlevels - 1 : 0);
    tp(target, 0x813C, 0);
    bt(target, (unsigned)old);
    v->has_storage = 1;
    return 1;
}
static void tv_copy_view_to_orig(tv_view* v) {
    if (!v->dirty || !v->has_storage || !G_mali) return;
    typedef void (*N_ci)(unsigned, unsigned, int, int, int, int, unsigned, unsigned, int, int, int, int, int, int, int);
    static N_ci ci;
    if (!ci) ci = (N_ci)dlsym(G_mali, "glCopyImageSubData");
    const tv_info* oi = tv_get(v->orig);
    if (!ci || !oi) { v->dirty = 0; return; }
    int layers = (v->target == 0x8C1A || v->target == 0x9009 || v->target == 0x806F) ? (v->d > 0 ? v->d : 1) : 1;
    const char* dbe = getenv("GLX_ERRCHK"); int dbg = dbe && dbe[0] && dbe[0] != '0';
    if (dbg) { typedef unsigned (*GE)(void); GE ge = (GE)dlsym(G_mali, "glGetError"); if (ge) while (ge()) {} }
    ci(v->view, v->target, 0, 0, 0, 0,
       v->orig, oi->target, v->minlevel, 0, 0, v->minlayer,
       v->w, v->h, layers);
    if (dbg) {
        typedef unsigned (*GE)(void); GE ge = (GE)dlsym(G_mali, "glGetError");
        unsigned er = ge ? ge() : 0;
        static int n; if (n++ < 40) fprintf(stderr, "[tvcopy] view=%u(orig=%u,tgt=0x%x,fmt=0x%x) %dx%d %d->orig lv%d lay%d layers=%d err=0x%x\n",
            v->view, v->orig, v->target, v->ifmt, v->w, v->h, v->d, v->minlevel, v->minlayer, layers, er);
    }
    v->dirty = 0;
}
static void tv_sync_views_for(unsigned orig) {
    if (!orig) return;
    for (int i = 0; i < tv_nviews; i++)
        if (tv_views[i].orig == orig && tv_views[i].dirty) tv_copy_view_to_orig(&tv_views[i]);
}
typedef struct { unsigned tag; int base, maxl; } tv_lvl_rec;
static tv_lvl_rec tv_lvl_tab[1024];
static void tv_apply_levels(unsigned tgt, unsigned orig, int base, int maxl) {
    if (!orig || !G_mali || base < 0) return;
    typedef void (*N_tp)(unsigned, unsigned, int);
    static N_tp tp;
    if (!tp) tp = (N_tp)dlsym(G_mali, "glTexParameteri");
    if (!tp) return;
    tv_lvl_rec* r = &tv_lvl_tab[orig & 1023u];
    int force = (r->tag != orig);
    if (force || r->base != base) { tp(tgt, 0x813C, base); r->base = base; }
    if (maxl >= 0 && (force || r->maxl != maxl)) { tp(tgt, 0x813D, maxl); r->maxl = maxl; }
    r->tag = orig;
}
/* Prepare a sampling bind: sync view writes, compute desired level range,
 * and translate view -> origin texture. Returns 1 if *tex was a view. */
static int tv_prep_sample(unsigned* tex, int* base, int* maxl) {
    unsigned raw = *tex;
    *base = 0; *maxl = -1;
    if (!raw) return 0;
    tv_view* v = tv_view_find(raw);
    unsigned orig = v ? v->orig : raw;
    tv_sync_views_for(orig);
    const tv_info* oi = tv_get(orig);
    if (v) {
        *base = v->minlevel;
        *maxl = v->minlevel + v->numlevels - 1;
        *tex = orig;
    } else if (oi && oi->levels > 0) {
        *maxl = oi->levels - 1;
    }
    return v != NULL;
}
static unsigned tv_texture_target(unsigned tex) {
    tv_view* v = tv_view_find(tex);
    if (v) return v->target;
    const tv_info* ti = tv_get(tex);
    return ti ? ti->target : 0x0DE1;
}
static void tv_add_view(unsigned view, unsigned target, unsigned orig, unsigned ifmt,
                        int minlevel, int numlevels, int minlayer, int numlayers) {
    if (!view || view == orig) return;
    tv_view_remove(view);
    if (tv_nviews >= 256) return;
    const tv_info* oi = tv_get(orig);
    int ow = oi ? oi->w : 1, oh = oi ? oi->h : 1;
    int lw = ow >> minlevel; if (lw < 1) lw = 1;
    int lh = oh >> minlevel; if (lh < 1) lh = 1;
    tv_view* v = &tv_views[tv_nviews++];
    v->view = view; v->orig = orig; v->target = target; v->ifmt = ifmt;
    v->minlevel = minlevel; v->numlevels = numlevels < 1 ? 1 : numlevels;
    v->minlayer = minlayer; v->numlayers = numlayers < 1 ? 1 : numlayers;
    v->w = lw; v->h = lh; v->d = (target == 0x8C1A || target == 0x9009) ? v->numlayers : 1;
    v->has_storage = 0; v->dirty = 0;
}
/* Translate texture/image view subresource to origin. Returns 1 if view. */
static int tv_tr_image(unsigned* tex, int* level, unsigned char* layered, int* layer) {
    tv_view* v = tv_view_find(*tex);
    if (!v) return 0;
    *tex = v->orig;
    if (level) *level += v->minlevel;
    if (layer) *layer += v->minlayer;
    if (layered && v->numlayers == 1) *layered = 0;
    return 1;
}
static int tv_tr_fb2(unsigned* tex, unsigned* textarget, int* level) {
    tv_view* v = tv_view_find(*tex);
    if (!v) return 0;
    *tex = v->orig;
    if (level) *level += v->minlevel;
    if (textarget && v->target != 0x8C1A && v->target != 0x9009) *textarget = v->target;
    return 1;
}
static int tv_tr_fbl(unsigned* tex, int* level, int* layer) {
    tv_view* v = tv_view_find(*tex);
    if (!v) return 0;
    *tex = v->orig;
    if (level) *level += v->minlevel;
    if (layer) *layer += v->minlayer;
    return 1;
}
static int tv_is_view(unsigned tex) { return tv_view_find(tex) != NULL; }
static unsigned tv_bind_pname(unsigned target) {
    switch (target) {
    case 0x0DE1: return 0x8069; case 0x806F: return 0x806A; case 0x8C1A: return 0x8C1D;
    case 0x8513: return 0x8514; case 0x9009: return 0x900A; default: return 0;
    }
}
/* Optional memory-saving cap for large 2D textures (default off; MALI_TEX_MAX=2048).
 * Only handles full-level RGBA8/SRGB8 uploads (the image-texture path); all
 * other paths fall through unchanged. Keeps a small per-texture table. */
#define TS_MAX 1024
typedef struct { unsigned tex; int ow, oh, sw, sh; } ts_rec;
static ts_rec ts_tab[TS_MAX];
static int ts_n;
static int ts_limit_cached = -2;
static int ts_get_limit(void) {
    if (ts_limit_cached == -2) {
        const char* e = getenv("MALI_TEX_MAX");
        ts_limit_cached = (e && e[0]) ? atoi(e) : 0;
        if (ts_limit_cached < 16) ts_limit_cached = 0;
    }
    return ts_limit_cached;
}
static int ts_is_8rgba(unsigned ifmt) {
    return ifmt == 0x8058 || ifmt == 0x8C43 || ifmt == 0x805B || ifmt == 0x8C41;
}
static int ts_find(unsigned tex) {
    for (int i = 0; i < ts_n; i++) if (ts_tab[i].tex == tex) return i;
    return -1;
}
static void ts_remove(unsigned tex) {
    int i = ts_find(tex);
    if (i >= 0) { ts_tab[i] = ts_tab[--ts_n]; }
}
/* Called from glx_ts2 hook before native storage creation. Returns 1 if scaled. */
static int ts_prepare(unsigned target, unsigned tex, unsigned ifmt, int* levels, int* w, int* h) {
    int lim = ts_get_limit();
    if (!lim || target != 0x0DE1 || !tex || !ts_is_8rgba(ifmt) || *w <= 0 || *h <= 0) {
        if (tex) ts_remove(tex);
        return 0;
    }
    int mx = *w > *h ? *w : *h;
    if (mx <= lim) { ts_remove(tex); return 0; }
    int f = 1;
    while ((mx + f - 1) / f > lim) f <<= 1;
    int nw = (*w + f - 1) / f, nh = (*h + f - 1) / f;
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    int maxlev = 1;
    for (int m = nw > nh ? nw : nh; m > 1; m >>= 1) maxlev++;
    if (*levels > maxlev) *levels = maxlev;
    int i = ts_find(tex);
    if (i < 0) {
        if (ts_n >= TS_MAX) i = 0; else i = ts_n++;
    }
    ts_tab[i].tex = tex; ts_tab[i].ow = *w; ts_tab[i].oh = *h;
    ts_tab[i].sw = nw; ts_tab[i].sh = nh;
    if (ml_on()) fprintf(stderr, "[texscale] tex=%u %dx%d -> %dx%d ifmt=0x%x levels=%d\n", tex, *w, *h, nw, nh, ifmt, *levels);
    *w = nw; *h = nh;
    return 1;
}
static int gl_erchk_on(void) {
    static int c = -1;
    if (c < 0) { const char* e = getenv("GLX_ERRCHK"); c = (e && e[0] && e[0] != '0'); }
    return c;
}
static unsigned gl_errclr(void) {
    if (!gl_erchk_on()) return 0;
    unsigned e, any = 0;
    while ((e = RP(glGetError, unsigned (*)(void))()) != 0) any = e;
    return any;
}
static void gl_erchk(const char* where) {
    if (!gl_erchk_on()) return;
    static int n;
    unsigned er = RP(glGetError, unsigned (*)(void))();
    if (er && n < 60) {
        n++;
        int fb = 0, st = 0;
        RP(glGetIntegerv, void (*)(unsigned, int*))(0x8CA6, &fb);
        typedef int (*F_cfs)(unsigned);
        st = RP(glCheckFramebufferStatus, F_cfs)(0x8D40);
        fprintf(stderr, "[errchk] %s: GL error 0x%x rss=%ld fbo=%d status=0x%x\n", where, er, pf_rss_kb(), fb, st);
    }
}
static void ml_buffer(const char* what, unsigned tgt, long size, unsigned usage) {
    if (!ml_on()) return;
    fprintf(stderr, "[mem] %s tgt=0x%x size=%ld usage=0x%x rss=%ld\n",
            what, tgt, size, usage, pf_rss_kb());
}
static __thread int pf_stage_kind = -1;

/* MRT fallback prototypes (implementation in gl_mrt.c, included below) */
typedef struct {
    int kind;
    unsigned mode;
    int first, count, inst, bv;
    unsigned type;
    const void* ptr;
} mrt_draw_call;
static void mrt_shader_reset(unsigned sh);
static int mrt_shader_prepare_source(unsigned sh, const char* src, char** out);
static void mrt_link_program(unsigned prog);
static void mrt_program_deleted(unsigned prog);
static void dsa_note(unsigned tex, unsigned tgt);
GLC void glDrawArraysIndirect(unsigned mode, const void* ind);
GLC void glDrawElementsIndirect(unsigned mode, unsigned type, const void* ind);
static int mrt_fbo_query_att(unsigned fb, unsigned att, unsigned pname, int* v);
static void mrt_prepare_main(void);
static unsigned glx_cur_prog;

/* Viewport-index emulation (GL_ARB_viewport_array / EEVEE Next shadows). */
static unsigned char xs_sh_vp[65536];
static int gl_last_vpi;
static void xs_vp_install(void);
static void xs_vp_program_deleted(unsigned prog);
static void xs_vp_program_linked(unsigned prog);

#define BCDEC_IMPLEMENTATION
#include "bcdec.h"

typedef const unsigned char* (*F_gstr)(unsigned);
typedef void (*F_shsrc)(unsigned, int, const char* const*, const int*);

/* ---------- Debug Logging Helper ---------- */
static inline int gl_emul_debug_enabled(void) {
    static int c = -1;
    if (c < 0) {
        const char* env_gl = getenv("GL_DEBUG");
        const char* env_mali = getenv("MALI_DEBUG");
        const char* env_egl = getenv("EGL_DEBUG");
        c = (env_gl && env_gl[0] != '0') ||
            (env_mali && env_mali[0] != '0') ||
            (env_egl && env_egl[0] != '0');
    }
    return c;
}

#include <dlfcn.h>

static void* glc_resolve_gl_sym(const char* name) {
    return name ? dlsym(RTLD_DEFAULT, name) : NULL;
}

/* 0 = no emulation: native ES context (strings and GLSL driver features remain untouched) */
static int emu_ver(void) { return (T_glx.ctx && !T_glx.ctx->es_native) ? T_glx.ctx->ver : 0; }

/* ===== A) OpenGL 4.3 Spoofing Check ===== */
static const int gl_emu_valid[] = { 11, 12, 13, 14, 15, 20, 21, 30, 31, 32, 33, 40, 41, 42, 43, 44, 45, 46 };
#define GL_EMU_COMPAT_ES1  15      /* ES1 ctx -> "1.5" */
#define GL_EMU_COMPAT_ES2  21      /* ES2 ctx -> "2.1" */
#define GL_EMU_COMPAT_ES3  33
static int gl_emu_max_core(void) { return gl_emu_valid[sizeof gl_emu_valid / sizeof gl_emu_valid[0] - 1]; }

static int gl_emu_ver(void) {
    static int envv = -2;
    if (envv == -2) { const char* e = getenv("GLX_GL"); envv = e ? atoi(e) : -1; }

    int want;
    if (envv > 0) {
        want = envv;
    } else if (T_glx.ctx && T_glx.ctx->want_ver) {
        want = T_glx.ctx->want_ver;
    } else {
        int det = ae_detect();
        if (det == 1) want = 15;
        else if (det == 2) want = 46;
        else want = 46;
    }

    if (want == 121) return 121;

    int best = gl_emu_valid[0];
    for (unsigned i = 0; i < sizeof gl_emu_valid / sizeof gl_emu_valid[0]; i++)
        if (gl_emu_valid[i] <= want) best = gl_emu_valid[i];
    int ev = emu_ver();
    int pm = T_glx.ctx ? T_glx.ctx->profile_mask : 0;

    if (envv <= 0) {
        /* non-core ES3 context: the requested version is only a minimum */
        if (pm != 1 && ev >= 3) best = GL_EMU_COMPAT_ES3;
        /* compat: 2.0 .. 4.6 */
        if (pm == 2 && best > GL_EMU_COMPAT_ES3) best = GL_EMU_COMPAT_ES3;
        /* core: 3.3 .. 4.6 (only if the underlying context is ES3) */
        if (pm == 1 && ev >= 3 && best < 33) best = 33;
    }

    if (ev == 1 && best > GL_EMU_COMPAT_ES1) best = GL_EMU_COMPAT_ES1;
    if (ev == 2 && best > GL_EMU_COMPAT_ES2) best = GL_EMU_COMPAT_ES2;
    return best;
}

/* return: 0 = fixed-function, 1 = core, 2 = compat */
static int gl_emu_profile(int g) {
    if (g == 121 || g < 20) return 0;
    if (g <= 32) return 2;
    int pm = T_glx.ctx ? T_glx.ctx->profile_mask : 0;
    if (getenv("GLX_GL")) return 1;
    return pm == 1 ? 1 : 2;
}

static const char* gl_glsl_for(int g) {

    switch (g) {
        case 11:  return "";
        case 12:  return "";
        case 121: return "";
        case 13:  return "";
        case 14:  return "";
        case 15:  return "";
        case 20:  return "1.10";
        case 21:  return "1.20";
        case 30:  return "1.30";
        case 31:  return "1.40";
        case 32:  return "1.50";
        case 33:  return "3.30";
        case 40:  return "4.00";
        case 41:  return "4.10";
        case 42:  return "4.20";
        case 43:  return "4.30";
        case 44:  return "4.40";
        case 45:  return "4.50";
        case 46:  return "4.60";
        default:  return "1.50";
    }
}

static int gl43(void) { return gl_emu_ver() >= 43; }


/* ===== B) ARB extensions genuinely covered by ES 3.2 ===== */
static const char* const emu_arb3[] = {
    "GL_ARB_texture_compression",
    "GL_ARB_vertex_buffer_object",
    "GL_ARB_depth_texture",
    "GL_ARB_texture_non_power_of_two",
    "GL_ARB_half_float_pixel",
    "GL_ARB_texture_float",
    "GL_ARB_shader_objects",
    "GL_ARB_vertex_shader",
    "GL_ARB_fragment_shader",
    "GL_ARB_shading_language_100",
    "GL_EXT_framebuffer_object",
    "GL_ARB_ES3_2_compatibility",
    "GL_EXT_texture_compression_s3tc",
    "GL_EXT_texture_compression_dxt1",
    "GL_EXT_texture_compression_s3tc_srgb",
    "GL_EXT_texture_compression_rgtc",
    "GL_ATI_meminfo",
    "GL_NVX_gpu_memory_info",
    "GL_EXT_blend_func_extended",
    "GL_EXT_memory_object",
    "GL_EXT_memory_object_fd",
    "GL_EXT_semaphore",
    "GL_EXT_semaphore_fd",
    "GL_ARB_robustness",
    "GL_ARB_multitexture",
    "GL_ARB_point_sprite",
    "GL_ARB_occlusion_query",
    "GL_ARB_draw_buffers",
    "GL_ARB_pixel_buffer_object",
    "GL_ARB_framebuffer_object",
    "GL_ARB_vertex_array_object",
    "GL_ARB_map_buffer_range",
    "GL_ARB_texture_rg",
    "GL_ARB_texture_compression_rgtc",
    "GL_ARB_half_float_vertex",
    "GL_ARB_depth_buffer_float",
    "GL_ARB_color_buffer_float",
    "GL_ARB_framebuffer_sRGB",
    "GL_ARB_copy_buffer",
    "GL_ARB_draw_instanced",
    "GL_ARB_uniform_buffer_object",
    "GL_ARB_texture_buffer_object",
    "GL_ARB_texture_rectangle",
    "GL_ARB_draw_elements_base_vertex",
    "GL_ARB_sync",
    "GL_ARB_geometry_shader4",
    "GL_ARB_seamless_cube_map",
    "GL_ARB_texture_multisample",
    "GL_ARB_depth_clamp",
    "GL_ARB_fragment_coord_conventions",
    "GL_ARB_provoking_vertex",
    "GL_ARB_vertex_array_bgra",
    "GL_ARB_sampler_objects",
    "GL_ARB_instanced_arrays",
    "GL_ARB_blend_func_extended",
    "GL_ARB_explicit_attrib_location",
    "GL_ARB_occlusion_query2",
    "GL_ARB_shader_bit_encoding",
    "GL_ARB_texture_rgb10_a2ui",
    "GL_ARB_texture_swizzle",
    "GL_ARB_timer_query",
    "GL_ARB_vertex_type_2_10_10_10_rev",
    "GL_ARB_transform_feedback2",
    "GL_ARB_texture_cube_map_array",
    "GL_ARB_transform_feedback3",
    "GL_ARB_draw_indirect",
    "GL_ARB_draw_buffers_blend",
    "GL_ARB_sample_shading",
    "GL_ARB_tessellation_shader",
    "GL_ARB_texture_buffer_object_rgb32",
    "GL_ARB_texture_gather",
    "GL_ARB_texture_query_lod",
    "GL_ARB_gpu_shader5",
    "GL_ARB_ES2_compatibility",
    "GL_ARB_get_program_binary",
    "GL_ARB_separate_shader_objects",
    "GL_ARB_shader_precision",
    "GL_ARB_viewport_array",
    "GL_ARB_texture_storage",
    "GL_ARB_texture_compression_bptc",
    "GL_ARB_shader_image_load_store",
    "GL_ARB_shader_atomic_counters",
    "GL_ARB_base_instance",
    "GL_ARB_shading_language_420pack",
    "GL_ARB_shading_language_packing",
    "GL_ARB_internalformat_query",
    "GL_ARB_map_buffer_alignment",
    "GL_ARB_transform_feedback_instanced",
    "GL_ARB_conservative_depth",
    "GL_ARB_compressed_texture_pixel_storage",
    "GL_ARB_ES3_compatibility",
    "GL_ARB_copy_image",
    "GL_ARB_explicit_uniform_location",
    "GL_ARB_compute_shader",
    "GL_ARB_shader_storage_buffer_object",
    "GL_ARB_program_interface_query",
    "GL_ARB_vertex_attrib_binding",
    "GL_ARB_framebuffer_no_attachments",
    "GL_ARB_texture_storage_multisample",
    "GL_ARB_clear_buffer_object",
    "GL_ARB_arrays_of_arrays",
    "GL_ARB_fragment_layer_viewport",
    "GL_ARB_internalformat_query2",
    "GL_ARB_invalidate_subdata",
    "GL_ARB_multi_draw_indirect",
    "GL_ARB_robust_buffer_access_behavior",
    "GL_ARB_shader_image_size",
    "GL_ARB_stencil_texturing",
    "GL_ARB_texture_buffer_range",
    "GL_ARB_texture_query_levels",
    "GL_ARB_texture_view",
    "GL_ARB_buffer_storage",
    "GL_ARB_multi_bind",
    "GL_ARB_query_buffer_object",
    "GL_ARB_clear_texture",
    "GL_ARB_enhanced_layouts",
    "GL_ARB_texture_mirror_clamp_to_edge",
    "GL_ARB_texture_stencil8",
    "GL_ARB_vertex_type_10f_11f_11f_rev",
    "GL_ARB_clip_control",
    "GL_ARB_direct_state_access",
    "GL_ARB_ES3_1_compatibility",
    "GL_ARB_conditional_render_inverted",
    "GL_ARB_cull_distance",
    "GL_ARB_derivative_control",
    "GL_ARB_get_texture_sub_image",
    "GL_ARB_texture_barrier",
    "GL_ARB_shader_texture_image_samples",
    "GL_KHR_context_flush_control",
    "GL_ARB_shader_draw_parameters",
    "GL_ARB_gl_spirv",
    "GL_ARB_spirv_extensions",
    "GL_ARB_indirect_parameters",
    "GL_ARB_pipeline_statistics_query",
    "GL_ARB_polygon_offset_clamp",
    "GL_ARB_shader_atomic_counter_ops",
    "GL_ARB_shader_group_vote",
    "GL_ARB_texture_filter_anisotropic",
    "GL_ARB_transform_feedback_overflow_query",
    "GL_KHR_no_error",
};
static const unsigned char emu_min[] = {
    0, /* GL_ARB_texture_compression */
    0, /* GL_ARB_vertex_buffer_object */
    0, /* GL_ARB_depth_texture */
    0, /* GL_ARB_texture_non_power_of_two */
    0, /* GL_ARB_half_float_pixel */
    0, /* GL_ARB_texture_float */
    0, /* GL_ARB_shader_objects */
    0, /* GL_ARB_vertex_shader */
    0, /* GL_ARB_fragment_shader */
    0, /* GL_ARB_shading_language_100 */
    0, /* GL_EXT_framebuffer_object */
    0, /* GL_ARB_ES3_2_compatibility */
    0, /* GL_EXT_texture_compression_s3tc */
    0, /* GL_EXT_texture_compression_dxt1 */
    0, /* GL_EXT_texture_compression_s3tc_srgb */
    0, /* GL_EXT_texture_compression_rgtc */
    0, /* GL_ATI_meminfo */
    0, /* GL_NVX_gpu_memory_info */
    0, /* GL_EXT_blend_func_extended */
    0, /* GL_EXT_memory_object */
    0, /* GL_EXT_memory_object_fd */
    0, /* GL_EXT_semaphore */
    0, /* GL_EXT_semaphore_fd */
    0, /* GL_ARB_robustness */
    0, /* GL_ARB_multitexture */
    0, /* GL_ARB_point_sprite */
    0, /* GL_ARB_occlusion_query */
    0, /* GL_ARB_draw_buffers */
    0, /* GL_ARB_pixel_buffer_object */
    30, /* GL_ARB_framebuffer_object */
    30, /* GL_ARB_vertex_array_object */
    30, /* GL_ARB_map_buffer_range */
    30, /* GL_ARB_texture_rg */
    30, /* GL_ARB_texture_compression_rgtc */
    30, /* GL_ARB_half_float_vertex */
    30, /* GL_ARB_depth_buffer_float */
    30, /* GL_ARB_color_buffer_float */
    30, /* GL_ARB_framebuffer_sRGB */
    31, /* GL_ARB_copy_buffer */
    31, /* GL_ARB_draw_instanced */
    31, /* GL_ARB_uniform_buffer_object */
    31, /* GL_ARB_texture_buffer_object */
    31, /* GL_ARB_texture_rectangle */
    32, /* GL_ARB_draw_elements_base_vertex */
    32, /* GL_ARB_sync */
    32, /* GL_ARB_geometry_shader4 */
    32, /* GL_ARB_seamless_cube_map */
    32, /* GL_ARB_texture_multisample */
    32, /* GL_ARB_depth_clamp */
    32, /* GL_ARB_fragment_coord_conventions */
    32, /* GL_ARB_provoking_vertex */
    32, /* GL_ARB_vertex_array_bgra */
    33, /* GL_ARB_sampler_objects */
    33, /* GL_ARB_instanced_arrays */
    33, /* GL_ARB_blend_func_extended */
    33, /* GL_ARB_explicit_attrib_location */
    33, /* GL_ARB_occlusion_query2 */
    33, /* GL_ARB_shader_bit_encoding */
    33, /* GL_ARB_texture_rgb10_a2ui */
    33, /* GL_ARB_texture_swizzle */
    33, /* GL_ARB_timer_query */
    33, /* GL_ARB_vertex_type_2_10_10_10_rev */
    40, /* GL_ARB_transform_feedback2 */
    40, /* GL_ARB_texture_cube_map_array */
    40, /* GL_ARB_transform_feedback3 */
    40, /* GL_ARB_draw_indirect */
    40, /* GL_ARB_draw_buffers_blend */
    40, /* GL_ARB_sample_shading */
    40, /* GL_ARB_tessellation_shader */
    40, /* GL_ARB_texture_buffer_object_rgb32 */
    40, /* GL_ARB_texture_gather */
    40, /* GL_ARB_texture_query_lod */
    40, /* GL_ARB_gpu_shader5 */
    41, /* GL_ARB_ES2_compatibility */
    41, /* GL_ARB_get_program_binary */
    41, /* GL_ARB_separate_shader_objects */
    41, /* GL_ARB_shader_precision */
    41, /* GL_ARB_viewport_array */
    42, /* GL_ARB_texture_storage */
    42, /* GL_ARB_texture_compression_bptc */
    42, /* GL_ARB_shader_image_load_store */
    42, /* GL_ARB_shader_atomic_counters */
    42, /* GL_ARB_base_instance */
    42, /* GL_ARB_shading_language_420pack */
    42, /* GL_ARB_shading_language_packing */
    42, /* GL_ARB_internalformat_query */
    42, /* GL_ARB_map_buffer_alignment */
    42, /* GL_ARB_transform_feedback_instanced */
    42, /* GL_ARB_conservative_depth */
    42, /* GL_ARB_compressed_texture_pixel_storage */
    43, /* GL_ARB_ES3_compatibility */
    43, /* GL_ARB_copy_image */
    43, /* GL_ARB_explicit_uniform_location */
    43, /* GL_ARB_compute_shader */
    43, /* GL_ARB_shader_storage_buffer_object */
    43, /* GL_ARB_program_interface_query */
    43, /* GL_ARB_vertex_attrib_binding */
    43, /* GL_ARB_framebuffer_no_attachments */
    43, /* GL_ARB_texture_storage_multisample */
    43, /* GL_ARB_clear_buffer_object */
    43, /* GL_ARB_arrays_of_arrays */
    43, /* GL_ARB_fragment_layer_viewport */
    43, /* GL_ARB_internalformat_query2 */
    43, /* GL_ARB_invalidate_subdata */
    43, /* GL_ARB_multi_draw_indirect */
    43, /* GL_ARB_robust_buffer_access_behavior */
    43, /* GL_ARB_shader_image_size */
    43, /* GL_ARB_stencil_texturing */
    43, /* GL_ARB_texture_buffer_range */
    43, /* GL_ARB_texture_query_levels */
    43, /* GL_ARB_texture_view */
    44, /* GL_ARB_buffer_storage */
    44, /* GL_ARB_multi_bind */
    44, /* GL_ARB_query_buffer_object */
    44, /* GL_ARB_clear_texture */
    44, /* GL_ARB_enhanced_layouts */
    44, /* GL_ARB_texture_mirror_clamp_to_edge */
    44, /* GL_ARB_texture_stencil8 */
    44, /* GL_ARB_vertex_type_10f_11f_11f_rev */
    45, /* GL_ARB_clip_control */
    45, /* GL_ARB_direct_state_access */
    45, /* GL_ARB_ES3_1_compatibility */
    45, /* GL_ARB_conditional_render_inverted */
    45, /* GL_ARB_cull_distance */
    45, /* GL_ARB_derivative_control */
    45, /* GL_ARB_get_texture_sub_image */
    45, /* GL_ARB_texture_barrier */
    45, /* GL_ARB_shader_texture_image_samples */
    45, /* GL_KHR_context_flush_control */
    46, /* GL_ARB_shader_draw_parameters */
    46, /* GL_ARB_gl_spirv */
    46, /* GL_ARB_spirv_extensions */
    46, /* GL_ARB_indirect_parameters */
    46, /* GL_ARB_pipeline_statistics_query */
    46, /* GL_ARB_polygon_offset_clamp */
    46, /* GL_ARB_shader_atomic_counter_ops */
    46, /* GL_ARB_shader_group_vote */
    46, /* GL_ARB_texture_filter_anisotropic */
    46, /* GL_ARB_transform_feedback_overflow_query */
    46, /* GL_KHR_no_error */
};

#define EMU_ALL  ((int)(sizeof emu_arb3 / sizeof emu_arb3[0]))
static int emu_n3(void) {
    int g = gl_emu_ver(), n = 0;
    while (n < EMU_ALL && emu_min[n] <= g) n++;
    return n;
}
#define EMU_N3   emu_n3()

static const char emu_arb1[] =
    " GL_ARB_multitexture GL_ARB_vertex_buffer_object GL_ARB_texture_env_combine"
    " GL_ARB_texture_non_power_of_two GL_ARB_point_sprite GL_EXT_framebuffer_object"
    " GL_SGIS_generate_mipmap GL_ARB_texture_compression GL_EXT_texture_compression_s3tc"
    " GL_EXT_texture_compression_dxt1"
    " GL_ATI_meminfo";

static const char emu_arb2[] =
    " GL_ARB_shader_objects GL_ARB_vertex_shader GL_ARB_fragment_shader GL_ARB_shading_language_100"
    " GL_ARB_vertex_buffer_object GL_ARB_multitexture GL_ARB_texture_non_power_of_two"
    " GL_ARB_texture_cube_map GL_ARB_ES2_compatibility GL_EXT_framebuffer_object"
    " GL_ARB_texture_compression GL_EXT_texture_compression_s3tc GL_EXT_texture_compression_dxt1"
    " GL_EXT_texture_compression_s3tc_srgb GL_EXT_texture_compression_rgtc GL_ARB_texture_compression_rgtc"
    " GL_ARB_texture_compression_bptc"
    " GL_ATI_meminfo";

/* ---------- S3TC / RGTC / BPTC Decoder Helpers ---------- */
typedef void (*F_cti2)(unsigned, int, unsigned, int, int, int, int, const void*);
typedef void (*F_ctsi2)(unsigned, int, int, int, int, int, unsigned, int, const void*);
typedef void (*F_cti3)(unsigned, int, unsigned, int, int, int, int, int, const void*);
typedef void (*F_ctsi3)(unsigned, int, int, int, int, int, int, int, unsigned, int, const void*);
typedef void (*F_ti3)(unsigned, int, int, int, int, int, int, unsigned, unsigned, const void*);
typedef void (*F_tsi3)(unsigned, int, int, int, int, int, int, int, unsigned, unsigned, const void*);
typedef void (*F_pstore)(unsigned, int);
typedef void* (*F_mapr)(unsigned, long, long, unsigned);
typedef unsigned char (*F_unmap)(unsigned);

typedef struct { int kind, srgb, sgn, bs, bpp; } cs_fmt;

static const unsigned cs_all[] = { 0x83F0, 0x83F1, 0x83F2, 0x83F3, 0x8C4C, 0x8C4D, 0x8C4E, 0x8C4F,
                                   0x8DBB, 0x8DBC, 0x8DBD, 0x8DBE,
                                   0x8E8C, 0x8E8D, 0x8E8E, 0x8E8F };
static int cs_count(int ver) { return ver == 1 ? 4 : (int)(sizeof cs_all / sizeof cs_all[0]); }

/* ---------- ETC1 / ETC2 / EAC (native on Mali) ---------- */
static const unsigned etc_all[] = {
    0x8D64,
    0x9274, 0x9275, 0x9276, 0x9277,
    0x9278, 0x9279,
    0x9270, 0x9271, 0x9272, 0x9273
};

static int etc_is(unsigned f) {
    return f == 0x8D64 || (f >= 0x9270 && f <= 0x9279);
}

static void etc_dbg(unsigned fmt) {
    static int seen;
    if (!seen && etc_is(fmt) && gl_emul_debug_enabled()) {
        seen = 1;
        fprintf(stderr, "[gl_emul] ETC/EAC format 0x%x passed through to native driver\n", fmt);
    }
}

static int cs_merge(int ver, unsigned** out) {
    int n = 0;
    RP(glGetIntegerv, F_geti)(0x86A2, &n);
    if (n < 0) n = 0;
    int ncs = cs_count(ver);
    int ncand = ncs + (ver == 3 ? (int)(sizeof etc_all / sizeof etc_all[0]) : 0);
    unsigned* l = malloc(((size_t)n + (size_t)ncand + 1) * sizeof *l);
    *out = l;
    if (!l) return 0;
    if (n) RP(glGetIntegerv, F_geti)(0x86A3, (int*)l);
    int total = n;
    for (int i = 0; i < ncand; i++) {
        unsigned f = i < ncs ? cs_all[i] : etc_all[i - ncs];
        int dup = 0;
        for (int j = 0; j < total; j++) if (l[j] == f) { dup = 1; break; }
        if (!dup) l[total++] = f;
    }
    if (gl_emul_debug_enabled() && total > n)
        fprintf(stderr, "[gl_emul] Compressed format list: %d native + %d emulated/advertised\n", n, total - n);
    return total;
}

static int cs_lookup(unsigned f, int ver, cs_fmt* o) {
    switch (f) {
    case 0x83F0: *o = (cs_fmt){ 1, 0, 0,  8, 4 }; break;
    case 0x83F1: *o = (cs_fmt){ 2, 0, 0,  8, 4 }; break;
    case 0x83F2: *o = (cs_fmt){ 3, 0, 0, 16, 4 }; break;
    case 0x83F3: *o = (cs_fmt){ 4, 0, 0, 16, 4 }; break;
    case 0x8C4C: *o = (cs_fmt){ 1, 1, 0,  8, 4 }; break;
    case 0x8C4D: *o = (cs_fmt){ 2, 1, 0,  8, 4 }; break;
    case 0x8C4E: *o = (cs_fmt){ 3, 1, 0, 16, 4 }; break;
    case 0x8C4F: *o = (cs_fmt){ 4, 1, 0, 16, 4 }; break;
    case 0x8DBB: *o = (cs_fmt){ 5, 0, 0,  8, 1 }; break;
    case 0x8DBC: *o = (cs_fmt){ 5, 0, 1,  8, 1 }; break;
    case 0x8DBD: *o = (cs_fmt){ 6, 0, 0, 16, 2 }; break;
    case 0x8DBE: *o = (cs_fmt){ 6, 0, 1, 16, 2 }; break;
    case 0x8E8C: *o = (cs_fmt){ 7, 0, 0, 16, 4 }; break;
    case 0x8E8D: *o = (cs_fmt){ 7, 1, 0, 16, 4 }; break;
    case 0x8E8E: *o = (cs_fmt){ 8, 0, 1, 16, 12 }; break;
    case 0x8E8F: *o = (cs_fmt){ 8, 0, 0, 16, 12 }; break;
    default: return 0;
    }
    if (ver == 1 && (o->srgb || o->kind > 4)) return 0;
    return 1;
}

static void bc_565(unsigned c, int* o) {
    int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    o[0] = (r << 3) | (r >> 2); o[1] = (g << 2) | (g >> 4); o[2] = (b << 3) | (b >> 2);
}

static void bc1_block(const uint8_t* s, int force4, uint8_t px[16][4]) {
    unsigned c0 = (unsigned)s[0] | ((unsigned)s[1] << 8), c1 = (unsigned)s[2] | ((unsigned)s[3] << 8);
    int p[4][4];
    bc_565(c0, p[0]); bc_565(c1, p[1]);
    p[0][3] = p[1][3] = 255;
    if (c0 > c1 || force4) {
        for (int k = 0; k < 3; k++) { p[2][k] = (2 * p[0][k] + p[1][k]) / 3; p[3][k] = (p[0][k] + 2 * p[1][k]) / 3; }
        p[2][3] = p[3][3] = 255;
    } else {
        for (int k = 0; k < 3; k++) { p[2][k] = (p[0][k] + p[1][k]) / 2; p[3][k] = 0; }
        p[2][3] = 255; p[3][3] = 0;
    }
    uint32_t idx = (uint32_t)s[4] | ((uint32_t)s[5] << 8) | ((uint32_t)s[6] << 16) | ((uint32_t)s[7] << 24);
    for (int i = 0; i < 16; i++) {
        const int* c = p[(idx >> (2 * i)) & 3];
        px[i][0] = (uint8_t)c[0]; px[i][1] = (uint8_t)c[1]; px[i][2] = (uint8_t)c[2]; px[i][3] = (uint8_t)c[3];
    }
}

static void bc4_block(const uint8_t* s, int sgn, uint8_t out[16]) {
    int a0, a1, v[8];
    int mn = sgn ? -127 : 0, mx = sgn ? 127 : 255;
    if (sgn) { a0 = (int8_t)s[0]; a1 = (int8_t)s[1]; if (a0 < -127) a0 = -127; if (a1 < -127) a1 = -127; }
    else { a0 = s[0]; a1 = s[1]; }
    v[0] = a0; v[1] = a1;
    if (a0 > a1) for (int i = 2; i < 8; i++) v[i] = ((8 - i) * a0 + (i - 1) * a1) / 7;
    else { for (int i = 2; i < 6; i++) v[i] = ((6 - i) * a0 + (i - 1) * a1) / 5; v[6] = mn; v[7] = mx; }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= (uint64_t)s[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)v[(bits >> (3 * i)) & 7];
}

static void bc_decode(const cs_fmt* f, int w, int h, const uint8_t* src, uint8_t* dst) {
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            const uint8_t* b = src + ((size_t)by * bw + bx) * (size_t)f->bs;
            uint8_t px[16][4] = { { 0 } }, c1[16] = { 0 }, c2[16] = { 0 };
            float fl[48] = { 0 };
            switch (f->kind) {
            case 1: bc1_block(b, 0, px); for (int i = 0; i < 16; i++) px[i][3] = 255; break;
            case 2: bc1_block(b, 0, px); break;
            case 3: bc1_block(b + 8, 1, px);
                    for (int i = 0; i < 16; i++) px[i][3] = (uint8_t)(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
                    break;
            case 4: bc4_block(b, 0, c1); bc1_block(b + 8, 1, px); for (int i = 0; i < 16; i++) px[i][3] = c1[i]; break;
            case 5: bc4_block(b, f->sgn, c1); break;
            case 6: bc4_block(b, f->sgn, c1); bc4_block(b + 8, f->sgn, c2); break;
            case 7: bcdec_bc7(b, px, 16); break;
            case 8: bcdec_bc6h_float(b, fl, 12, f->sgn); break;
            }
            for (int py = 0; py < 4; py++) {
                int y = by * 4 + py;
                if (y >= h) break;
                for (int pxl = 0; pxl < 4; pxl++) {
                    int x = bx * 4 + pxl, i = py * 4 + pxl;
                    if (x >= w) break;
                    uint8_t* d = dst + ((size_t)y * (size_t)w + (size_t)x) * (size_t)f->bpp;
                    if (f->kind <= 4 || f->kind == 7) { d[0] = px[i][0]; d[1] = px[i][1]; d[2] = px[i][2]; d[3] = px[i][3]; }
                    else if (f->kind == 8) memcpy(d, fl + 3 * i, 12);
                    else if (f->kind == 5) d[0] = c1[i];
                    else { d[0] = c1[i]; d[1] = c2[i]; }
                }
            }
        }
}

static void um_read(unsigned long* total, unsigned long* avail) {
    unsigned long t = 0, a = 0, fr = 0;
    FILE* f = fopen("/proc/meminfo", "r");
    if (f) {
        char l[128];
        while (fgets(l, sizeof l, f)) {
            if (sscanf(l, "MemTotal: %lu kB", &t) == 1) continue;
            if (sscanf(l, "MemAvailable: %lu kB", &a) == 1) continue;
            sscanf(l, "MemFree: %lu kB", &fr);
        }
        fclose(f);
    }
    if (total) *total = t;
    if (avail) *avail = a ? a : fr;
}

static void ati_meminfo(int* v) {
    unsigned long avail;
    um_read(NULL, &avail);
    v[0] = v[1] = (int)avail;
    v[2] = v[3] = 0;
}

static int nvx_meminfo(unsigned pname) {
    unsigned long total, avail;
    um_read(&total, &avail);
    switch (pname) {
    case 0x9047: case 0x9048: return (int)total;
    case 0x9049:              return (int)avail;
    default:                  return 0;
    }
}

static int cs_prepare(unsigned fmt, int w, int h, int d, int size, const void* data, int need_data,
                      cs_fmt* f, unsigned* ifmt, unsigned* gfmt, unsigned* gtype, uint8_t** out) {
    int ver = emu_ver(), pbo = 0;
    *out = NULL;
    if (ver < 1 || !cs_lookup(fmt, ver, f) || w <= 0 || h <= 0 || d <= 0) return 0;
    if (ver >= 2) RP(glGetIntegerv, F_geti)(0x88EF, &pbo);
    int have = data != NULL || pbo;
    if (need_data && !have) return 0;
    size_t slice = (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * (size_t)f->bs;
    if (have && (size_t)size != slice * (size_t)d) return 0;
    if (f->kind <= 4 || f->kind == 7) {
        *ifmt = f->srgb ? (ver >= 2 ? 0x8C43 : 0x1908) : (ver >= 2 ? 0x8058 : 0x1908);
        *gfmt = 0x1908; *gtype = 0x1401;
    } else if (f->kind == 8) {
        *ifmt = 0x881B; *gfmt = 0x1907; *gtype = 0x1406;
    } else if (f->kind == 5) {
        *ifmt = f->sgn ? 0x8F94 : 0x8229; *gfmt = 0x1903; *gtype = f->sgn ? 0x1400 : 0x1401;
    } else {
        *ifmt = f->sgn ? 0x8F95 : 0x822B; *gfmt = 0x8227; *gtype = f->sgn ? 0x1400 : 0x1401;
    }
    if (have) {
        const uint8_t* src = data;
        if (pbo) {
            src = RP(glMapBufferRange, F_mapr)(0x88EC, (long)(uintptr_t)data, size, 0x0001);
            if (!src) return 0;
        }
        size_t isz = (size_t)w * (size_t)h * (size_t)f->bpp;
        uint8_t* o = malloc(isz * (size_t)d);
        if (o) for (int z = 0; z < d; z++) bc_decode(f, w, h, src + slice * (size_t)z, o + isz * (size_t)z);
        if (pbo) RP(glUnmapBuffer, F_unmap)(0x88EC);
        if (!o) return 0;
        *out = o;
    }
    return 1;
}

static void cs_ps_begin(int* sv) {
    int ver = emu_ver();
    static const unsigned pn[5] = { 0x0CF2, 0x0CF3, 0x0CF4, 0x806E, 0x806D };
    sv[6] = 0;
    RP(glGetIntegerv, F_geti)(0x0CF5, &sv[0]);
    RP(glPixelStorei, F_pstore)(0x0CF5, 1);
    if (ver >= 2) {
        for (int i = 0; i < 5; i++) { RP(glGetIntegerv, F_geti)(pn[i], &sv[1 + i]); RP(glPixelStorei, F_pstore)(pn[i], 0); }
        RP(glGetIntegerv, F_geti)(0x88EF, &sv[6]);
        if (sv[6]) RP(glBindBuffer, F_uiui)(0x88EC, 0);
    }
}
static void cs_ps_end(const int* sv) {
    int ver = emu_ver();
    static const unsigned pn[5] = { 0x0CF2, 0x0CF3, 0x0CF4, 0x806E, 0x806D };
    RP(glPixelStorei, F_pstore)(0x0CF5, sv[0]);
    if (ver >= 2) {
        for (int i = 0; i < 5; i++) RP(glPixelStorei, F_pstore)(pn[i], sv[1 + i]);
        if (sv[6]) RP(glBindBuffer, F_uiui)(0x88EC, (unsigned)sv[6]);
    }
}

/* ---------- GPU decode (gl_dt_bridge.cpp) ---------- */
extern int      dtb_init(void* (*gp)(const char*));
extern unsigned dtb_decode(int dtfmt, const void* blocks, int w, int h);
extern void     dtb_release(unsigned tex);
typedef void (*F_cpimg)(unsigned, unsigned, int, int, int, int,
                        unsigned, unsigned, int, int, int, int, int, int, int);

static void* cs_gp(const char* n) {
    void* r = G_mali ? dlsym(G_mali, n) : NULL;
    return r ? r : eglGetProcAddress(n);
}

static int cs_gpu_ready(void) {
    static void* ctx; static int ok;
    void* c = T_glx.ctx ? T_glx.ctx->ectx : NULL;
    if (c != ctx) {
        ctx = c;
        ok = c && p_glCopyImageSubData && dtb_init(cs_gp);
        if (gl_emul_debug_enabled()) fprintf(stderr, "[gl_emul] GPU BC decode: %s\n", ok ? "on" : "off (CPU fallback)");
    }
    return ok;
}

typedef void (*CS_gtp)(unsigned, unsigned, int*);
typedef void (*CS_tpi)(unsigned, unsigned, int);

/* 1 = handled on GPU, 0 = use CPU path */
static int cs_gpu(unsigned target, int level, int xo, int yo, int zo, int w, int h, int d,
                  unsigned fmt, int size, const void* data, int sub, int is3d) {
    const char* e = getenv("GLX_NO_GPU_BC");
    if (e && *e && *e != '0') return 0;
    cs_fmt f; int ver = emu_ver();
    if (ver < 3 || w <= 0 || h <= 0 || d <= 0 || !cs_lookup(fmt, ver, &f)) return 0;
    if (fmt == 0x83F0 || fmt == 0x8C4C) return 0;   /* BC1 RGB -> CPU (alpha opac) */
    if (f.kind == 5 || f.kind == 6) return 0;               /* BC4/BC5: R8/RG8 */

    unsigned bind, ct = target;
    switch (target) {
    case 0x0DE1: bind = 0x8069; break;                      /* 2D */
    case 0x806F: bind = 0x806A; break;                      /* 3D */
    case 0x8C1A: bind = 0x8C1D; break;                      /* 2D_ARRAY */
    case 0x9009: bind = 0x900A; break;                      /* CUBE_ARRAY */
    default:
        return 0;   /* cubemap (non-array) -> CPU */
    }
    int pbo = 0;
    RP(glGetIntegerv, F_geti)(0x88EF, &pbo);
    if (!data && !pbo) return 0;
    size_t slice = (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * (size_t)f.bs;
    if ((size_t)size != slice * (size_t)d) return 0;
    if (!cs_gpu_ready()) return 0;

    int tex = 0;
    RP(glGetIntegerv, F_geti)(bind, &tex);
    if (!tex) return 0;

    const uint8_t* src = data; uint8_t* tmp = NULL;
    if (pbo) {
        const uint8_t* m = RP(glMapBufferRange, F_mapr)(0x88EC, (long)(uintptr_t)data, size, 0x0001);
        if (!m) return 0;
        tmp = malloc((size_t)size);
        if (tmp) memcpy(tmp, m, (size_t)size);
        RP(glUnmapBuffer, F_unmap)(0x88EC);
        if (!tmp) return 0;
        src = tmp;
    }
    int dt = f.kind <= 2 ? 0 : f.kind == 3 ? 1 : f.kind == 4 ? 2 : f.kind == 7 ? 5 : (f.sgn ? 7 : 6);
    unsigned ifmt  = f.kind == 8 ? 0x881A : (f.srgb ? 0x8C43 : 0x8058);   /* RGBA16F / SRGB8_A8 / RGBA8 */
    unsigned gtype = f.kind == 8 ? 0x140B : 0x1401;

    int sv[8] = { 0 }; cs_ps_begin(sv);
    if (!sub) {
        if (is3d) RP(glTexImage3D, F_ti3)(target, level, (int)ifmt, w, h, d, 0, 0x1908, gtype, NULL);
        else      RP(glTexImage2D, F_teximg)(target, level, (int)ifmt, w, h, 0, 0x1908, gtype, NULL);
    }

    int minf = 0;
    RP(glGetTexParameteriv, CS_gtp)(ct, 0x2801, &minf);
    int relax = (minf != 0x2600 && minf != 0x2601);      /* nu NEAREST/LINEAR */
    if (relax) RP(glTexParameteri, CS_tpi)(ct, 0x2801, 0x2600);

    int ok = 1;
    for (int z = 0; z < d && ok; z++) {
        unsigned t = dtb_decode(dt, src + slice * (size_t)z, w, h);
        if (!t) { ok = 0; break; }
        RP(glGetError, unsigned (*)(void))();            /* golește */
        RP(glCopyImageSubData, F_cpimg)(t, 0x0DE1, 0, 0, 0, 0, (unsigned)tex, ct, level,
                                        xo, yo, is3d ? zo + z : 0, w, h, 1);
        unsigned er = RP(glGetError, unsigned (*)(void))();
        if (er) {
            if (gl_emul_debug_enabled()) fprintf(stderr, "[gl_emul] GPU BC copy failed: 0x%x\n", er);
            ok = 0;
        }
        dtb_release(t);
    }
    if (relax) RP(glTexParameteri, CS_tpi)(ct, 0x2801, minf);

    cs_ps_end(sv); free(tmp);
    return ok;
}

GLC void glCompressedTexImage2D(unsigned target, int level, unsigned fmt, int w, int h, int border, int size, const void* data) {
    cs_fmt f; unsigned ifmt, gfmt, gtype; uint8_t* px;
    if (border == 0 && cs_gpu(target, level, 0, 0, 0, w, h, 1, fmt, size, data, 0, 0)) return;
    if (border == 0 && cs_prepare(fmt, w, h, 1, size, data, 0, &f, &ifmt, &gfmt, &gtype, &px)) {
        int sv[8] = { 0 }; cs_ps_begin(sv);
        RP(glTexImage2D, F_teximg)(target, level, (int)ifmt, w, h, 0, gfmt, gtype, px);
        cs_ps_end(sv); free(px);
        return;
    }
    etc_dbg(fmt);
    RP(glCompressedTexImage2D, F_cti2)(target, level, fmt, w, h, border, size, data);
}

GLC void glCompressedTexSubImage2D(unsigned target, int level, int xo, int yo, int w, int h, unsigned fmt, int size, const void* data) {
    cs_fmt f; unsigned ifmt, gfmt, gtype; uint8_t* px;
    if (cs_gpu(target, level, xo, yo, 0, w, h, 1, fmt, size, data, 1, 0)) return;
    if (cs_prepare(fmt, w, h, 1, size, data, 1, &f, &ifmt, &gfmt, &gtype, &px)) {
        int sv[8] = { 0 }; cs_ps_begin(sv);
        RP(glTexSubImage2D, F_teximg)(target, level, xo, yo, w, h, gfmt, gtype, px);
        cs_ps_end(sv); free(px);
        return;
    }
    etc_dbg(fmt);
    RP(glCompressedTexSubImage2D, F_ctsi2)(target, level, xo, yo, w, h, fmt, size, data);
}

GLC void glCompressedTexImage3D(unsigned target, int level, unsigned fmt, int w, int h, int d, int border, int size, const void* data) {
    cs_fmt f; unsigned ifmt, gfmt, gtype; uint8_t* px;
    if (border == 0 && cs_gpu(target, level, 0, 0, 0, w, h, d, fmt, size, data, 0, 1)) return;
    if (border == 0 && cs_prepare(fmt, w, h, d, size, data, 0, &f, &ifmt, &gfmt, &gtype, &px)) {
        int sv[8] = { 0 }; cs_ps_begin(sv);
        RP(glTexImage3D, F_ti3)(target, level, (int)ifmt, w, h, d, 0, gfmt, gtype, px);
        cs_ps_end(sv); free(px);
        return;
    }
    etc_dbg(fmt);
    RP(glCompressedTexImage3D, F_cti3)(target, level, fmt, w, h, d, border, size, data);
}

GLC void glCompressedTexSubImage3D(unsigned target, int level, int xo, int yo, int zo, int w, int h, int d, unsigned fmt, int size, const void* data) {
    cs_fmt f; unsigned ifmt, gfmt, gtype; uint8_t* px;
    if (cs_gpu(target, level, xo, yo, zo, w, h, d, fmt, size, data, 1, 1)) return;
    if (cs_prepare(fmt, w, h, d, size, data, 1, &f, &ifmt, &gfmt, &gtype, &px)) {
        int sv[8] = { 0 }; cs_ps_begin(sv);
        RP(glTexSubImage3D, F_tsi3)(target, level, xo, yo, zo, w, h, d, gfmt, gtype, px);
        cs_ps_end(sv); free(px);
        return;
    }
    etc_dbg(fmt);
    RP(glCompressedTexSubImage3D, F_ctsi3)(target, level, xo, yo, zo, w, h, d, fmt, size, data);
}


GLC void glCompressedTexImage1D(unsigned t, int lv, unsigned f, int w, int b, int sz, const void* d) {
    glCompressedTexImage2D(t1d(t), lv, f, w, 1, b, sz, d);
}
GLC void glCompressedTexSubImage1D(unsigned t, int lv, int xo, int w, unsigned f, int sz, const void* d) {
    glCompressedTexSubImage2D(t1d(t), lv, xo, 0, w, 1, f, sz, d);
}

static int gl_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("GLX_TRACE") != NULL;
    return t;
}

/* ===== Extension Filtering Helper (GLX_HIDE_EXT) ===== */
static int ext_hidden(const char* e) {
    const char* h = getenv("GLX_HIDE_EXT");
    if (!h || !*h) return 0;
    size_t l = strlen(e);
    for (const char* p = h; (p = strstr(p, e)); p += l)
        if ((p == h || p[-1] == ',' || p[-1] == ' ') && (!p[l] || p[l] == ',' || p[l] == ' ')) return 1;
    return 0;
}

static const char** ext_tab = NULL;
static int ext_n = 0;
static pthread_mutex_t ext_mu = PTHREAD_MUTEX_INITIALIZER;

static void ext_build(void) {
    pthread_mutex_lock(&ext_mu);
    static int ext_g;
    if (ext_tab && ext_g == gl_emu_ver()) {
        pthread_mutex_unlock(&ext_mu);
        return;
    }
    int n = 0;
    RP(glGetIntegerv, F_geti)(0x821D, &n);
    const char** t = malloc(((size_t)n + EMU_ALL + 1) * sizeof *t);
    if (!t) {
        pthread_mutex_unlock(&ext_mu);
        return;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        const char* s = (const char*)RP(glGetStringi, F_gstri)(0x1F03, (unsigned)i);
        if (s && !ext_hidden(s)) t[k++] = s;
    }
    for (int i = 0; i < EMU_N3; i++) {
        if (!ext_hidden(emu_arb3[i])) t[k++] = emu_arb3[i];
    }
    ext_n = k;
    ext_tab = t;
    ext_g = gl_emu_ver();
    pthread_mutex_unlock(&ext_mu);
}

/* ===== ARB_clip_control emulat (fără EXT_clip_control în Mali) ===== */
typedef int  (*CC_gul)(unsigned, const char*);
typedef void (*CC_u2f)(int, float, float);
typedef struct { unsigned prog, ver; int loc, loc_clamp, clamp_val; } cc_ent;
#define CC_N 256
static cc_ent   cc_tab[CC_N];
static unsigned cc_prog, cc_ver;                  /* cc_ver == 0 -> nu s-a apelat niciodată */
static unsigned cc_origin = 0x8CA1, cc_depth = 0x935E, cc_front = 0x0901;
static int      cc_flip, cc_z01;

static void cc_forget(unsigned p) { cc_ent* e = &cc_tab[p % CC_N]; if (e->prog == p) e->prog = 0; }

static void cc_apply(void) {
    if (!cc_prog) return;
    cc_ent* e = &cc_tab[cc_prog % CC_N];
    if (e->prog != cc_prog) {
        e->prog = cc_prog; e->ver = ~0u; e->clamp_val = -1;
        e->loc = RP(glGetUniformLocation, CC_gul)(cc_prog, "xl_clip");
        e->loc_clamp = RP(glGetUniformLocation, CC_gul)(cc_prog, "xl_depth_clamp_flags");
    }
    if (e->loc >= 0 && e->ver != cc_ver) {
        RP(glUniform2f, CC_u2f)(e->loc, cc_flip ? 1.f : 0.f, cc_z01 ? 1.f : 0.f);
        e->ver = cc_ver;
    }
    int want = glx_depth_clamp ? 3 : 0;
    if (e->loc_clamp >= 0 && e->clamp_val != want) {
        RP(glUniform1i, void (*)(int,int))(e->loc_clamp, want);
        e->clamp_val = want;
    }
}

static void cc_note_front(unsigned m) { cc_front = m; }

static void cc_setfront(void) {
    unsigned m = cc_front;
    if (cc_flip) m = (m == 0x0900) ? 0x0901 : 0x0900;   /* flip Y inversează winding-ul */
    RP(glFrontFace, F_ui)(m);
}

GLC void glClipControl(unsigned origin, unsigned depth) {
    if ((origin != 0x8CA1 && origin != 0x8CA2) || (depth != 0x935E && depth != 0x935F)) return;
    cc_origin = origin; cc_depth = depth;
    cc_flip = (origin == 0x8CA2); cc_z01 = (depth == 0x935F);
    cc_ver++;
    cc_apply();
    cc_setfront();
}


/* GL 4.3+: GL_NUM_SHADING_LANGUAGE_VERSIONS and the indexed GLSL version strings */
static const struct { int gl; const char* s; } emu_glsl[] = {
    { 46, "460" }, { 46, "460 compatibility" }, { 45, "450" }, { 45, "450 compatibility" },
    { 44, "440" }, { 44, "440 compatibility" }, { 43, "430" }, { 43, "430 compatibility" },
    { 0, "420" }, { 0, "410" }, { 0, "400" }, { 0, "330" }, { 0, "150" }, { 0, "140" },
    { 0, "130" }, { 0, "120" }, { 0, "" },   /* "" means GLSL 1.10 */
    { 0, "320 es" }, { 0, "310 es" }, { 0, "300 es" }, { 0, "100" },
};

/* returns how many entries apply; stores entry `index` in *out if out is set */
static int emu_glsl_list(int g, unsigned index, const char** out) {
    int n = 0;
    for (unsigned i = 0; i < sizeof emu_glsl / sizeof emu_glsl[0]; i++) {
        if (emu_glsl[i].gl > g) continue;
        if (out && (unsigned)n == index) *out = emu_glsl[i].s;
        n++;
    }
    return n;
}

/* ===== C) Version and Extensions Query ===== */
GLC const unsigned char* glGetString(unsigned name) {
    const unsigned char* r = RP(glGetString, F_gstr)(name);
    int ver = emu_ver();
    int g = gl_emu_ver();

    if (!r || ver < 1 || ver > 3) return r;

    static char ext[4][16384];
    static int ext_gv[4];

    switch (name) {
        case 0x1F02: { // GL_VERSION
            static char versions[128][3][256];
            if (g >= 11 && g < 128) {
                int p = gl_emu_profile(g);
                char* b = versions[g][p];
                if (!b[0]) {
                    if (g == 121)    snprintf(b, 256, "1.2.1 (%s)", (const char*)r);
                    else if (p == 1) snprintf(b, 256, "%d.%d (Core Profile) (%s)", g / 10, g % 10, (const char*)r);
                    else if (p == 2) snprintf(b, 256, "%d.%d (Compatibility Profile) (%s)", g / 10, g % 10, (const char*)r);
                    else             snprintf(b, 256, "%d.%d (%s)", g / 10, g % 10, (const char*)r);
                }
                return (const unsigned char*)b;
            }
            return r;
        }

        case 0x8B8C: // GL_SHADING_LANGUAGE_VERSION
            return (const unsigned char*)gl_glsl_for(g);

        case 0x1F03: // GL_EXTENSIONS
            if (!ext[ver][0] || ext_gv[ver] != g) {
                ext_gv[ver] = g;
                size_t n = (size_t)snprintf(ext[ver], sizeof ext[ver], "%s", (const char*)r);
                while (n && ext[ver][n - 1] == ' ') ext[ver][--n] = 0;

                if (ver == 1)
                    snprintf(ext[ver] + n, sizeof ext[ver] - n, "%s", emu_arb1);
                else if (ver == 2) {
                    n += (size_t)snprintf(ext[ver] + n, sizeof ext[ver] - n, "%s", emu_arb2);
                    if (n < sizeof ext[ver] && strstr((const char*)r, "GL_OES_packed_depth_stencil"))
                        snprintf(ext[ver] + n, sizeof ext[ver] - n, " GL_EXT_packed_depth_stencil");
                }
                else
                    for (int i = 0; i < EMU_N3 && n < sizeof ext[ver] - 48; i++)
                        n += (size_t)snprintf(ext[ver] + n, sizeof ext[ver] - n, " %s", emu_arb3[i]);
            }
            return (const unsigned char*)ext[ver];

        default:
            return r;
    }
}

/* ===== D) Integer Values Query ===== */
GLC void glGetIntegerv(unsigned pname, int* v) {
    if (pname == 0x8CA6 || pname == 0x8CAA || pname == 0x8D40) glx_fb_flush_pending();
    if (gl_trace_on()) printf("[trace] glGetIntegerv(0x%x)\n", pname);
    int ver = emu_ver();

    if (ver >= 1 && pname >= 0x87FB && pname <= 0x87FD) { ati_meminfo(v); return; }
    if (ver >= 1 && pname >= 0x9047 && pname <= 0x904B) { *v = nvx_meminfo(pname); return; }
    if (pname == 0x88FC) { *v = 1; return; } /* GL_MAX_DUAL_SOURCE_DRAW_BUFFERS */
    if (pname == 0x8068 || pname == 0x8C1C || pname == 0x84F6) pname = 0x8069;
    if (pname == 0x9596) { *v = 1; return; }
    if (pname >= 0x90D6 && pname <= 0x90DE) {
        int r = -1;
        RP(glGetIntegerv, F_geti)(pname, &r);
        unsigned e = RP(glGetError, unsigned (*)(void))();
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[ssbo-lim] 0x%x real=%d (err=0x%x)\n", pname, r, e);
        }
        if (!e && r >= 0) {
            /* Vertex SSBOs are emulated via the 16 texture-backed slots in
             * gl_ssbo.c. Keep guest-visible stage counts and binding counts
             * consistent with that table, and cap the block size to the
             * 128 MiB texture range the emulation can address. */
            switch (pname) {
            case 0x90D6: // GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS
                r = 16;
                break;
            case 0x90D7: // GL_MAX_GEOMETRY_SHADER_STORAGE_BLOCKS
            case 0x90D8: // GL_MAX_TESS_CONTROL_SHADER_STORAGE_BLOCKS
            case 0x90D9: // GL_MAX_TESS_EVALUATION_SHADER_STORAGE_BLOCKS
                r = 0;
                break;
            case 0x90DA: // GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS
            case 0x90DB: // GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS
            case 0x90DC: // GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS
            case 0x90DD: // GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS
                if (r > 16) r = 16;
                break;
            case 0x90DE: // GL_MAX_SHADER_STORAGE_BLOCK_SIZE
                if (r > 134217728) r = 134217728;
                break;
            }
            *v = r;
            return;
        }
        /* Fallback doar dacă driverul nu recunoaște enum-ul (ex. Geometry/Tess) */
        switch (pname) {
        case 0x90D6: // GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS
            *v = 16; return;
        case 0x90D7: // GL_MAX_GEOMETRY_SHADER_STORAGE_BLOCKS
        case 0x90D8: // GL_MAX_TESS_CONTROL_SHADER_STORAGE_BLOCKS
        case 0x90D9: // GL_MAX_TESS_EVALUATION_SHADER_STORAGE_BLOCKS
            *v = 0; return;
        case 0x90DA: // GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS
        case 0x90DB: // GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS
        case 0x90DC: // GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS
        case 0x90DD: // GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS
            *v = 16; return;
        case 0x90DE: // GL_MAX_SHADER_STORAGE_BLOCK_SIZE
            *v = 134217728; return;
        }
    }


    int gg = gl_emu_ver();
    if (ver == 3 && pname == 0x82E9 && gg >= 43 && gg != 121) { *v = emu_glsl_list(gg, 0, NULL); return; }
    if (ver >= 1 && pname == 0x821B) { *v = gg == 121 ? 1 : gg / 10; return; }
    if (ver >= 1 && pname == 0x821C) { *v = gg == 121 ? 2 : gg % 10; return; }
    if (ver >= 1 && pname == 0x825B && gg >= 41 && gg != 121) { *v = 1; return; }   /* GL_MAX_VIEWPORTS */
    if (ver >= 1 && pname == 0x9126) { *v = (gg >= 32 && gg != 121) ? gl_emu_profile(gg) : 0; return; }
    if (ver >= 1 && pname == 0x821E) {
        int f = T_glx.ctx ? T_glx.ctx->flags : 0;
        if (gg >= 30 && gl_emu_profile(gg) == 1) f |= 0x1;
        *v = f; return;
    }
    if (ver >= 2) {
        if (pname == 0x8B4B) {
            int n = 0;
            RP(glGetIntegerv, F_geti)(0x8DFC, &n);
            *v = n * 4; return;
        }
        if (pname == 0x0B11 || pname == 0x0B13) { *v = 1; return; }
    }
    if (ver == 3) {
        switch (pname) {
        case 0x821E: *v = 0; return;
        case 0x821D: {
            if (getenv("GLX_HIDE_EXT")) {
                ext_build();
                if (ext_tab) { *v = ext_n; return; }
            }
            int n = 0;
            RP(glGetIntegerv, F_geti)(0x821D, &n);
            *v = n + EMU_N3;
            return;
        }

        case 0x8DF9: *v = 1;      return; /* NUM_SHADER_BINARY_FORMATS */
        case 0x8DF8: v[0] = 0x9551; return; /* SHADER_BINARY_FORMATS */
        case 0x9554: *v = 0;      return; /* NUM_SPIR_V_EXTENSIONS */

        /* Desktop GL fallback mocks for Mali GLES */
        case 0x8871: *v = 8;      return; /* GL_MAX_TEXTURE_COORDS */
        case 0x88A0: *v = 16;     return; /* GL_MAX_VERTEX_UNIFORM_BLOCKS */

        /* Compute shaders */
        case 0x91BE: v[0] = 65535; v[1] = 65535; v[2] = 65535; return;
        case 0x91BF: v[0] = 512;   v[1] = 512;   v[2] = 512;   return; /* Mali MAX_COMPUTE_WORK_GROUP_SIZE */
        case 0x90EB: *v = 512;    return; /* Mali max compute work-group invocations */
        /* GL_MAX_COMPUTE_SHARED_MEMORY_SIZE is queried from the driver. */

        /* Shader Storage Buffer Objects (SSBO) */
        case 0x90D2: *v = 134217728; return;
        case 0x90D3: *v = 8;         return;

        /* Tessellation */
        case 0x8E7D: *v = 64; return;
        case 0x8E7E: *v = 32; return;
        }
        if (pname == 0x935C) { *v = (int)cc_origin; return; }
        if (pname == 0x935D) { *v = (int)cc_depth;  return; }
        if (pname == 0x0B46) { *v = (int)cc_front;  return; } /* GL_FRONT_FACE, application state */
    } else if (ver == 2) {
        if (pname == 0x821B) { *v = 2; return; }
        if (pname == 0x821C) { *v = 1; return; }
    }

    if (ver >= 1 && (pname == 0x86A2 || pname == 0x86A3)) {
        unsigned* l = NULL;
        int total = cs_merge(ver, &l);
        if (pname == 0x86A2) *v = total;
        else if (l) for (int i = 0; i < total; i++) v[i] = (int)l[i];
        free(l);
        return;
    }
    RP(glGetIntegerv, F_geti)(pname, v);
    /* Mali devices can report non-power-of-two dimension limits, e.g.
     * GL_MAX_TEXTURE_SIZE = 16383 instead of 16384. Blender's glyph/icon
     * atlas sizes use power-of-two width masks, so a non-power-of-two limit
     * corrupts text and icons. Round dimension limits down to a power of two. */
    if (v) switch (pname) {
    case 0x0D33: /* GL_MAX_TEXTURE_SIZE */
    case 0x8073: /* GL_MAX_3D_TEXTURE_SIZE */
    case 0x851C: /* GL_MAX_CUBE_MAP_TEXTURE_SIZE */
    case 0x84E8: /* GL_MAX_RENDERBUFFER_SIZE */
    case 0x9315: /* GL_MAX_FRAMEBUFFER_WIDTH */
    case 0x9316: /* GL_MAX_FRAMEBUFFER_HEIGHT */
        if (*v > 1) *v = 1 << (31 - __builtin_clz((unsigned)*v));
        break;
    case 0x0D3A: /* GL_MAX_VIEWPORT_DIMS */
        for (int i = 0; i < 2; i++)
            if (v[i] > 1) v[i] = 1 << (31 - __builtin_clz((unsigned)v[i]));
        break;
    case 0x9318: { /* GL_MAX_FRAMEBUFFER_SAMPLES */
        int max_samples = 0;
        RP(glGetIntegerv, F_geti)(0x8D57 /* GL_MAX_SAMPLES */, &max_samples);
        if (max_samples > 0 && *v > max_samples) *v = max_samples;
        break;
    }
    }
}

GLC const unsigned char* glGetStringi(unsigned name, unsigned index) {
    if (gl_trace_on() && index == 0) printf("[trace] glGetStringi(0x%x, 0..)\n", name);
    if (name == 0x8B8C && emu_ver() == 3 && gl_emu_ver() >= 43 && gl_emu_ver() != 121) {
        const char* v = NULL;
        emu_glsl_list(gl_emu_ver(), index, &v);
        if (v) return (const unsigned char*)v;
    }
    if (name == 0x1F03 && emu_ver() == 3) {
        if (getenv("GLX_HIDE_EXT")) {
            ext_build();
            if (ext_tab) return index < (unsigned)ext_n ? (const unsigned char*)ext_tab[index] : NULL;
        }
        int n = 0;
        RP(glGetIntegerv, F_geti)(0x821D, &n);
        if (index >= (unsigned)n) {
            unsigned k = index - (unsigned)n;
            return k < (unsigned)EMU_N3 ? (const unsigned char*)emu_arb3[k] : NULL;
        }
    }
    return RP(glGetStringi, F_gstri)(name, index);
}

/* ---------- GLSL Translation (moved) ---------- */
#include "gl_glsl.c"


/* ===== E1) Word detection and unsupported types warning ===== */
static int gl_word(const char* h, size_t hl, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= hl; i++)
        if (!memcmp(h + i, w, wl) && (i == 0 || !gl_idch(h[i - 1])) && (i + wl == hl || !gl_idch(h[i + wl])))
            return 1;
    return 0;
}

static void gl_warn_unsupported(const char* b, size_t n) {
    if (!gl_emul_debug_enabled()) return;
    static const char* const bad[] = {
        "double", "dvec2", "dvec3", "dvec4", "dmat2", "dmat3", "dmat4",
        "gl_ClipDistance", "gl_CullDistance", "textureQueryLod", "textureQueryLevels",
        "xfb_buffer", "xfb_offset", "xfb_stride", "subroutine",
        "sampler1DArray", "sampler2DRect", "sampler2DRectShadow" };
    static unsigned long seen;
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
        if (!((seen >> i) & 1) && gl_word(b, n, bad[i])) {
            seen |= 1ul << i;
            fprintf(stderr, "[glsl] '%s' is not supported in GLSL ES 3.20: compilation will fail\n", bad[i]);
        }
}

/* ===== E4) sampler1D -> sampler2D ===== */
#define S1D_MAX 32
static const char* const s1d_types[] = { "sampler1D", "isampler1D", "usampler1D", "sampler1DShadow" };
static const char* const s1d_fn[][2] = {
    { "texture",     "u1d_tex"     }, { "textureLod",  "u1d_texLod"  },
    { "texelFetch",  "u1d_texFch"  }, { "textureGrad", "u1d_texGrad" },
    { "textureSize", "u1d_texSize" } };

static int s1d_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static int s1d_apply(char* b, size_t n) {
    char names[S1D_MAX][48]; int nn = 0;
    for (unsigned t = 0; t < 4; t++) {
        size_t tl = strlen(s1d_types[t]);
        size_t off = (size_t)(strchr(s1d_types[t], '1') - s1d_types[t]);
        for (size_t i = 0; i + tl <= n; i++) {
            if (memcmp(b + i, s1d_types[t], tl) || (i && gl_idch(b[i - 1])) ||
                (i + tl < n && gl_idch(b[i + tl]))) continue;
            size_t j = i + tl; while (j < n && s1d_ws(b[j])) j++;
            size_t k = j;      while (k < n && gl_idch(b[k])) k++;
            if (k > j && k - j < 48 && nn < S1D_MAX) { memcpy(names[nn], b + j, k - j); names[nn++][k - j] = 0; }
            b[i + off] = '2';
        }
    }
    if (!nn) return 0;
    for (unsigned f = 0; f < sizeof s1d_fn / sizeof s1d_fn[0]; f++) {
        size_t fl = strlen(s1d_fn[f][0]);
        for (size_t i = 0; i + fl <= n; i++) {
            if (memcmp(b + i, s1d_fn[f][0], fl) || (i && gl_idch(b[i - 1])) ||
                (i + fl < n && gl_idch(b[i + fl]))) continue;
            size_t j = i + fl; while (j < n && s1d_ws(b[j])) j++;
            if (j >= n || b[j] != '(') continue;
            j++; while (j < n && s1d_ws(b[j])) j++;
            size_t k = j; while (k < n && gl_idch(b[k])) k++;
            size_t id = k - j; if (!id) continue;
            while (k < n && s1d_ws(b[k])) k++;
            if (k >= n || b[k] != ',') continue;
            for (int q = 0; q < nn; q++)
                if (strlen(names[q]) == id && !memcmp(names[q], b + j, id)) { memcpy(b + i, s1d_fn[f][1], fl); break; }
        }
    }
    return 1;
}

static size_t s1d_wrappers(char* o) {
    static const char* const T[3][2] = { {"vec4","sampler2D"}, {"ivec4","isampler2D"}, {"uvec4","usampler2D"} };
    size_t n = 0;
    for (int i = 0; i < 3; i++) {
        const char *r = T[i][0], *s = T[i][1];
        n += (size_t)sprintf(o + n, "%s u1d_tex(%s s,float x){return texture(s,vec2(x,.5));}\n", r, s);
        n += (size_t)sprintf(o + n, "%s u1d_texLod(%s s,float x,float l){return textureLod(s,vec2(x,.5),l);}\n", r, s);
        n += (size_t)sprintf(o + n, "%s u1d_texFch(%s s,int p,int l){return texelFetch(s,ivec2(p,0),l);}\n", r, s);
        n += (size_t)sprintf(o + n, "%s u1d_texGrad(%s s,float x,float a,float b){return textureGrad(s,vec2(x,.5),vec2(a,0.),vec2(b,0.));}\n", r, s);
        n += (size_t)sprintf(o + n, "int u1d_texSize(%s s,int l){return textureSize(s,l).x;}\n", s);
    }
    n += (size_t)sprintf(o + n, "float u1d_tex(sampler2DShadow s,vec3 p){return texture(s,vec3(p.x,.5,p.z));}\n"
                                "int u1d_texSize(sampler2DShadow s,int l){return textureSize(s,l).x;}\n");
    return n;
}

/* ===== E5) sampler2DRect / sampler1DArray -> sampler2D ===== */
typedef struct { const char *from, *to; } sx_ty;
static const sx_ty sx_t2r[] = { {"sampler2DRect","sampler2D"}, {"isampler2DRect","isampler2D"}, {"usampler2DRect","usampler2D"} };
static const char* const sx_f2r[][2] = { {"texture","u2r_tex"}, {"texelFetch","u2r_texFch"}, {"textureSize","u2r_texSize"} };
static const sx_ty sx_t1a[] = { {"sampler1DArray","sampler2D"}, {"isampler1DArray","isampler2D"}, {"usampler1DArray","usampler2D"} };
static const char* const sx_f1a[][2] = { {"texture","u1a_tex"}, {"textureLod","u1a_texLod"},
                                         {"texelFetch","u1a_texFch"}, {"textureSize","u1a_texSize"} };

static int sx_apply(char* b, size_t n, const sx_ty* ty, int nty, const char* const (*fn)[2], int nfn) {
    char names[S1D_MAX][48]; int nn = 0;
    for (int t = 0; t < nty; t++) {
        size_t tl = strlen(ty[t].from), nl = strlen(ty[t].to);
        for (size_t i = 0; i + tl <= n; i++) {
            if (memcmp(b + i, ty[t].from, tl) || (i && gl_idch(b[i - 1])) ||
                (i + tl < n && gl_idch(b[i + tl]))) continue;
            size_t j = i + tl; while (j < n && s1d_ws(b[j])) j++;
            size_t k = j;      while (k < n && gl_idch(b[k])) k++;
            if (k > j && k - j < 48 && nn < S1D_MAX) { memcpy(names[nn], b + j, k - j); names[nn++][k - j] = 0; }
            memcpy(b + i, ty[t].to, nl); memset(b + i + nl, ' ', tl - nl);
        }
    }
    if (!nn) return 0;
    for (int f = 0; f < nfn; f++) {
        size_t fl = strlen(fn[f][0]);
        for (size_t i = 0; i + fl <= n; i++) {
            if (memcmp(b + i, fn[f][0], fl) || (i && gl_idch(b[i - 1])) ||
                (i + fl < n && gl_idch(b[i + fl]))) continue;
            size_t j = i + fl; while (j < n && s1d_ws(b[j])) j++;
            if (j >= n || b[j] != '(') continue;
            j++; while (j < n && s1d_ws(b[j])) j++;
            size_t k = j; while (k < n && gl_idch(b[k])) k++;
            size_t id = k - j; if (!id) continue;
            while (k < n && s1d_ws(b[k])) k++;
            if (k >= n || (b[k] != ',' && b[k] != ')')) continue;
            for (int q = 0; q < nn; q++)
                if (strlen(names[q]) == id && !memcmp(names[q], b + j, id)) { memcpy(b + i, fn[f][1], fl); break; }
        }
    }
    return 1;
}

static size_t s2r_wrappers(char* o) {
    static const char* const T[3][2] = { {"vec4","sampler2D"}, {"ivec4","isampler2D"}, {"uvec4","usampler2D"} };
    size_t n = 0;
    for (int i = 0; i < 3; i++) {
        n += (size_t)sprintf(o + n, "%s u2r_tex(%s s,vec2 p){return texture(s,p/vec2(textureSize(s,0)));}\n", T[i][0], T[i][1]);
        n += (size_t)sprintf(o + n, "%s u2r_texFch(%s s,ivec2 p){return texelFetch(s,p,0);}\n", T[i][0], T[i][1]);
        n += (size_t)sprintf(o + n, "ivec2 u2r_texSize(%s s){return textureSize(s,0);}\n", T[i][1]);
    }
    return n;
}

static size_t s1a_wrappers(char* o) {
    static const char* const T[3][2] = { {"vec4","sampler2D"}, {"ivec4","isampler2D"}, {"uvec4","usampler2D"} };
    size_t n = 0;
    for (int i = 0; i < 3; i++) {
        const char *r = T[i][0], *s = T[i][1];
        n += (size_t)sprintf(o + n, "%s u1a_tex(%s s,vec2 p){return texture(s,vec2(p.x,(floor(p.y+.5)+.5)/float(textureSize(s,0).y)));}\n", r, s);
        n += (size_t)sprintf(o + n, "%s u1a_texLod(%s s,vec2 p,float l){return textureLod(s,vec2(p.x,(floor(p.y+.5)+.5)/float(textureSize(s,0).y)),l);}\n", r, s);
        n += (size_t)sprintf(o + n, "%s u1a_texFch(%s s,ivec2 p,int l){return texelFetch(s,p,l);}\n", r, s);
        n += (size_t)sprintf(o + n, "ivec2 u1a_texSize(%s s,int l){return textureSize(s,l);}\n", s);
    }
    return n;
}

/* ===== E6) gl_ClipDistance -> vClipDistance_x[N] ===== */
static __thread int gl_last_cd;

static int cd_apply(char* b, size_t n) {
    static const char nm[] = "gl_ClipDistance", rep[] = "vClipDistance_x";
    const size_t l = sizeof nm - 1;
    int declN = 0, maxi = -1, dyn = 0, used = 0;
    for (size_t i = 0; i + l <= n; i++) {
        if (memcmp(b + i, nm, l) || (i && gl_idch(b[i - 1])) || (i + l < n && gl_idch(b[i + l]))) continue;
        used = 1;
        memcpy(b + i, rep, l);
        size_t j = i + l;
        while (j < n && s1d_ws(b[j])) j++;
        int br = (j < n && b[j] == '['), idx = -1;
        if (br) {
            size_t k = j + 1;
            while (k < n && s1d_ws(b[k])) k++;
            if (k < n && b[k] >= '0' && b[k] <= '9') {
                idx = 0;
                while (k < n && b[k] >= '0' && b[k] <= '9') idx = idx * 10 + (b[k++] - '0');
                while (k < n && s1d_ws(b[k])) k++;
                if (k >= n || b[k] != ']') idx = -1;
            }
        }
        size_t q = i;
        while (q && s1d_ws(b[q - 1])) q--;
        int decl = 0;
        if (q >= 5 && !memcmp(b + q - 5, "float", 5) && (q == 5 || !gl_idch(b[q - 6]))) {
            size_t o = q - 5;
            while (o && s1d_ws(b[o - 1])) o--;
            if (o >= 3 && !memcmp(b + o - 3, "out", 3) && (o == 3 || !gl_idch(b[o - 4]))) {
                decl = 1;
                if (idx > 0) declN = idx;
                size_t e = i;
                while (e < n && b[e] != ';') e++;
                if (e < n) e++;
                for (size_t z = o - 3; z < e; z++) if (b[z] != '\n') b[z] = ' ';
            }
        }
        if (!decl) {
            if (br && idx >= 0) { if (idx > maxi) maxi = idx; }
            else dyn = 1;
        }
    }
    if (!used) return 0;
    int N = declN > 0 ? declN : ((dyn || maxi < 0) ? 8 : maxi + 1);
    if (declN > 0 && maxi >= declN) N = maxi + 1;
    return N > 8 ? 8 : N;
}

static char* cd_inject(char* s, const char* pre, const char* post) {
    size_t n = strlen(s);
    for (size_t i = 0; i + 4 <= n; i++) {
        if (memcmp(s + i, "main", 4) || (i && gl_idch(s[i - 1])) || gl_idch(s[i + 4])) continue;
        size_t v = i;
        while (v && s1d_ws(s[v - 1])) v--;
        if (v < 4 || memcmp(s + v - 4, "void", 4)) continue;
        v -= 4;
        size_t j = i + 4;
        while (j < n && s1d_ws(s[j])) j++;
        if (j >= n || s[j] != '(') continue;
        while (j < n && s[j] != ')') j++;
        if (j >= n) return s;
        j++;
        while (j < n && s1d_ws(s[j])) j++;
        if (j >= n || s[j] != '{') continue;
        j++;
        size_t pl = strlen(pre), ql = strlen(post);
        char* o = malloc(n + pl + ql + 1);
        if (!o) return s;
        size_t w = 0;
        memcpy(o + w, s, v);          w += v;
        memcpy(o + w, pre, pl);       w += pl;
        memcpy(o + w, s + v, j - v);  w += j - v;
        memcpy(o + w, post, ql);      w += ql;
        memcpy(o + w, s + j, n - j + 1);
        free(s);
        return o;
    }
    return s;
}


/* 1 if the shader already declares a vec4 fragment output: "out vec4 x;", "layout(...) out highp vec4 x;" */
static int gl_has_vec4_out(const char* b, size_t n) {
    static const char* const pq[] = { "highp", "mediump", "lowp" };
    for (size_t i = 0; i + 3 <= n; i++) {
        if (memcmp(b + i, "out", 3) || (i && gl_idch(b[i - 1])) || (i + 3 < n && gl_idch(b[i + 3]))) continue;
        size_t j = i + 3;
        while (j < n && s1d_ws(b[j])) j++;
        for (int q = 0; q < 3; q++) {
            size_t l = strlen(pq[q]);
            if (j + l <= n && !memcmp(b + j, pq[q], l) && (j + l == n || !gl_idch(b[j + l]))) {
                j += l;
                while (j < n && s1d_ws(b[j])) j++;
                break;
            }
        }
        if (j + 4 <= n && !memcmp(b + j, "vec4", 4) && (j + 4 == n || !gl_idch(b[j + 4]))) return 1;
    }
    return 0;
}

static void dl_shader(unsigned, const char*);
static void dl_attach(unsigned, unsigned);
static void dl_install(void);
static char* xs_rewrite(const char* src);
static char* xs_fix_low16_mask(const char* src);

#include "gl_dsb.c"

/* ===== E7) Fixed-function GLSL 1.10/1.20 built-ins -> xl_* ===== */
static const char* const leg_nm[][3] = {
    { "gl_Vertex",                   "xl_Vertex",                   "attribute vec4 xl_Vertex;" },
    { "gl_Normal",                   "xl_Normal",                   "attribute vec3 xl_Normal;" },
    { "gl_MultiTexCoord0",           "xl_MultiTexCoord0",           "attribute vec4 xl_MultiTexCoord0;" },
    { "gl_MultiTexCoord1",           "xl_MultiTexCoord1",           "attribute vec4 xl_MultiTexCoord1;" },
    { "gl_MultiTexCoord2",           "xl_MultiTexCoord2",           "attribute vec4 xl_MultiTexCoord2;" },
    { "gl_MultiTexCoord3",           "xl_MultiTexCoord3",           "attribute vec4 xl_MultiTexCoord3;" },
    { "gl_ModelViewMatrix",          "xl_ModelViewMatrix",          "uniform mat4 xl_ModelViewMatrix;" },
    { "gl_ProjectionMatrix",         "xl_ProjectionMatrix",         "uniform mat4 xl_ProjectionMatrix;" },
    { "gl_ModelViewProjectionMatrix","xl_ModelViewProjectionMatrix","uniform mat4 xl_ModelViewProjectionMatrix;" },
    { "gl_NormalMatrix",             "xl_NormalMatrix",             "uniform mat3 xl_NormalMatrix;" },
    { "gl_TextureMatrix",            "xl_TextureMatrix",            "uniform mat4 xl_TextureMatrix[4];" },
    { "gl_TexCoord",                 "xl_TexCoord",                 "varying vec4 xl_TexCoord[4];" },
};

static size_t leg_apply(char* b, size_t n, char* o) {
    size_t on = 0;
    int ft = gl_word(b, n, "ftransform");
    for (unsigned k = 0; k < sizeof leg_nm / sizeof leg_nm[0]; k++) {
        int use = gl_word(b, n, leg_nm[k][0]);
        int forced = ft && (!strcmp(leg_nm[k][0], "gl_Vertex") || !strcmp(leg_nm[k][0], "gl_ModelViewProjectionMatrix"));
        if (use) gl_rep_word(b, n, leg_nm[k][0], leg_nm[k][1]);
        if (use || forced) on += (size_t)sprintf(o + on, "%s\n", leg_nm[k][2]);
    }
    int vs = gl_word(b, n, "gl_Position");
    int col = gl_word(b, n, "gl_Color"), fcol = gl_word(b, n, "gl_FrontColor");
    if (vs) {
        if (col)  { gl_rep_word(b, n, "gl_Color", "xl_Color");
                    on += (size_t)sprintf(o + on, "attribute vec4 xl_Color;\n"); }
        if (fcol) { gl_rep_word(b, n, "gl_FrontColor", "xl_VCol      ");
                    on += (size_t)sprintf(o + on, "varying vec4 xl_VCol;\n"); }
    } else if (col) {
        gl_rep_word(b, n, "gl_Color", "xl_VCol ");
        on += (size_t)sprintf(o + on, "varying vec4 xl_VCol;\n");
    }
    if (ft) on += (size_t)sprintf(o + on, "vec4 ftransform(){return xl_ModelViewProjectionMatrix*xl_Vertex;}\n");
    return on;
}

/* Mali rejects passing elements loaded from readonly SSBO blocks to function
 * calls ("Function call discards 'readonly' access qualifier"). Strip the
 * access qualifier on buffer blocks (not images); writable buffers behave
 * identically for these read-only accesses. */
static size_t gl_strip_buffer_qual(char* b, size_t n) {
    static const char* const quals[] = { "readonly", "writeonly" };
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        size_t wl = j - i;
        int hit = 0;
        for (unsigned q = 0; q < 2; q++)
            if (wl == strlen(quals[q]) && !memcmp(b + i, quals[q], wl)) hit = 1;
        if (hit) {
            size_t k = j;
            int is_buf = 0;
            for (;;) {
                while (k < n && (b[k] == ' ' || b[k] == '\t' || b[k] == '\n' || b[k] == '\r')) k++;
                if (k >= n || !((b[k] >= 'a' && b[k] <= 'z') || (b[k] >= 'A' && b[k] <= 'Z') || b[k] == '_')) break;
                size_t e = k;
                while (e < n && gl_idch(b[e])) e++;
                size_t el = e - k;
                if (el == 6 && !memcmp(b + k, "buffer", 6) && (e == n || b[e] != '(')) { is_buf = 1; break; }
                static const char* const q2[] = { "coherent","volatile","restrict","readonly","writeonly","layout","std430","std140" };
                int okq = 0;
                for (unsigned z = 0; z < sizeof q2 / sizeof q2[0]; z++)
                    if (el == strlen(q2[z]) && !memcmp(b + k, q2[z], el)) okq = 1;
                if (!okq) break;
                k = e;
                while (k < n && (b[k] == ' ' || b[k] == '\t' || b[k] == '\n' || b[k] == '\r')) k++;
                if (k < n && b[k] == '(') {
                    int d = 0; size_t m = k;
                    for (; m < n; m++) {
                        if (b[m] == '(') d++;
                        else if (b[m] == ')' && --d == 0) { m++; break; }
                    }
                    if (d == 0) k = m;
                }
            }
            if (is_buf) {
                for (size_t z = i; z < j; z++) b[z] = ' ';
            }
        }
        i = j;
    }
    return n;
}

/* Vertex shaders on Mali cannot have SSBOs. After xs_rewrite() converts the
 * scalar-array blocks it supports, drop any remaining buffer block declarations
 * (struct/aggregate blocks from shared headers are not used by vertex stages). */
static size_t gl_strip_ssbo_vertex(char* b, size_t n) {
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i; while (j < n && gl_idch(b[j])) j++;
        if (j - i == 6 && !memcmp(b + i, "buffer", 6) &&
            (i == 0 || !gl_idch(b[i - 1])) && (j == n || !gl_idch(b[j]))) {
            /* find block end: {...}; */
            size_t k = j;
            while (k < n && b[k] != '{') { if (b[k] == ';') break; k++; }
            if (k < n && b[k] == '{') {
                int d = 0; size_t e = k;
                for (; e < n; e++) {
                    if (b[e] == '{') d++;
                    else if (b[e] == '}' && --d == 0) { e++; break; }
                }
                while (e < n && b[e] != ';') e++;
                if (e < n) e++;
                /* extend back to start of declaration (layout/qualifiers) */
                size_t st = i;
                while (st > 0 && b[st - 1] != ';' && b[st - 1] != '}' && b[st - 1] != '{' &&
                       b[st - 1] != '\n') st--;
                if (st > 0 && b[st - 1] == '\n') {
                    /* include previous layout lines if any start with layout */
                    size_t ls = st;
                    while (ls > 0) {
                        size_t pe = ls - 1;
                        size_t ps = pe;
                        while (ps > 0 && b[ps - 1] != '\n') ps--;
                        size_t q = ps;
                        while (q < pe && (b[q] == ' ' || b[q] == '\t')) q++;
                        if (q + 6 <= pe && !memcmp(b + q, "layout", 6) &&
                            !memchr(b + ps, ';', pe - ps) &&
                            !memchr(b + ps, '{', pe - ps) &&
                            !memchr(b + ps, '}', pe - ps)) {
                            st = ps;
                            ls = ps;
                        } else break;
                    }
                }
                for (size_t z = st; z < e; z++) if (b[z] != '\n') b[z] = ' ';
                i = e; continue;
            }
        }
        i = j;
    }
    return n;
}

/* Virtualize compute work-groups whose logical size exceeds a safe physical
 * work-group limit.  Some Mali devices report 512 but reject larger shaders
 * in the compiler (some cap at 384 per dimension).  One physical
 * work-group of P <= 256 threads loops K chunks (P*K = logical size);
 * built-ins are rewritten to virtual ids. Top-level barrier() statements are
 * split into phases across all chunks so barrier ordering between virtual
 * invocations is preserved. */
typedef struct { char* p; size_t n, cap; } gv_buf;
static void gv_put(gv_buf* b, const char* s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2 + 64;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void gv_str(gv_buf* b, const char* s) { gv_put(b, s, strlen(s)); }
static int gv_idch(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
    (c >= '0' && c <= '9') || c == '_'; }

static char* gv_rewrite_builtins(const char* b, size_t n, size_t* on,
                                 unsigned wx, unsigned wy, unsigned wz) {
    char wgs[80];
    snprintf(wgs, sizeof wgs, "uvec3(%uu, %uu, %uu)", wx, wy, wz);
    gv_buf o = {0};
    for (size_t i = 0; i < n; ) {
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '/') {
            size_t j = i; while (j < n && b[j] != '\n') j++;
            gv_put(&o, b + i, j - i); i = j; continue;
        }
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '*') {
            size_t j = i + 2; while (j + 1 < n && !(b[j] == '*' && b[j + 1] == '/')) j++;
            if (j + 1 < n) j += 2; else j = n;
            gv_put(&o, b + i, j - i); i = j; continue;
        }
        if (b[i] == '"' || b[i] == '\'') {
            char q = b[i]; size_t j = i + 1;
            while (j < n && b[j] != q) { if (b[j] == '\\' && j + 1 < n) j += 2; else j++; }
            if (j < n) j++;
            gv_put(&o, b + i, j - i); i = j; continue;
        }
        if ((b[i] >= 'a' && b[i] <= 'z') || (b[i] >= 'A' && b[i] <= 'Z') || b[i] == '_') {
            size_t j = i; while (j < n && gv_idch(b[j])) j++;
            size_t l = j - i;
            const char* rep = NULL;
            if (l == 20 && !memcmp(b + i, "gl_LocalInvocationID", 20)) rep = "xs_v_local";
            else if (l == 23 && !memcmp(b + i, "gl_LocalInvocationIndex", 23)) rep = "xs_v_linear";
            else if (l == 21 && !memcmp(b + i, "gl_GlobalInvocationID", 21)) rep = "xs_v_global";
            else if (l == 16 && !memcmp(b + i, "gl_WorkGroupSize", 16)) rep = wgs;
            if (rep) { gv_str(&o, rep); i = j; continue; }
            gv_put(&o, b + i, l); i = j; continue;
        }
        gv_put(&o, b + i, 1); i++;
    }
    if (!o.p) { o.p = malloc(1); o.p[0] = 0; }
    *on = o.n;
    return o.p;
}

typedef struct { size_t a, z; } gv_span;
static int gv_parse_local_size(const char* b, size_t n, unsigned vals[3],
                               gv_span* spans, int maxspans, int* conflict, int* bad) {
    int ns = 0; *conflict = 0; *bad = 0;
    vals[0] = vals[1] = vals[2] = 0;
    for (size_t i = 0; i + 6 <= n; ) {
        if (memcmp(b + i, "layout", 6) || (i && gv_idch(b[i - 1])) || gv_idch(b[i + 6])) { i++; continue; }
        size_t j = i + 6;
        while (j < n && s1d_ws(b[j])) j++;
        if (j >= n || b[j] != '(') { i = j; continue; }
        int d = 0; size_t op = j, cl = j;
        for (; cl < n; cl++) {
            if (b[cl] == '(') d++;
            else if (b[cl] == ')' && --d == 0) { cl++; break; }
        }
        if (d != 0) break;
        const char* inside = b + op + 1;
        size_t inlen = cl - op - 2;
        int has_ls = 0;
        for (size_t k = 0; k < inlen; ) {
            if (!gv_idch(inside[k])) { k++; continue; }
            size_t e = k; while (e < inlen && gv_idch(inside[e])) e++;
            const char* w = inside + k; size_t wl = e - k;
            int axis = -1;
            if (wl == 12 && !memcmp(w, "local_size_x", 12)) axis = 0;
            else if (wl == 12 && !memcmp(w, "local_size_y", 12)) axis = 1;
            else if (wl == 12 && !memcmp(w, "local_size_z", 12)) axis = 2;
            if (axis < 0) { k = e; continue; }
            has_ls = 1;
            size_t q = e;
            while (q < inlen && (inside[q] == ' ' || inside[q] == '\t')) q++;
            if (q >= inlen || inside[q] != '=') { *bad = 1; break; }
            q++;
            while (q < inlen && (inside[q] == ' ' || inside[q] == '\t' ||
                   inside[q] == '\n' || inside[q] == '\r')) q++;
            int neg = 0;
            if (q < inlen && inside[q] == '-') { neg = 1; q++; }
            size_t d0 = q;
            unsigned val = 0;
            while (q < inlen && inside[q] >= '0' && inside[q] <= '9') {
                if (val < 100000) val = val * 10u + (unsigned)(inside[q] - '0');
                q++;
            }
            if (q == d0 || neg || val == 0) { *bad = 1; break; }
            size_t q2 = q;
            while (q2 < inlen && (inside[q2] == ' ' || inside[q2] == '\t')) q2++;
            if (q2 < inlen && inside[q2] != ',') { *bad = 1; break; }
            if (vals[axis] && vals[axis] != val) *conflict = 1;
            vals[axis] = val;
            k = q;
        }
        if (has_ls) {
            size_t stmt_end = cl;
            while (stmt_end < n && b[stmt_end] != ';') stmt_end++;
            if (stmt_end < n) stmt_end++;
            if (ns < maxspans) { spans[ns].a = i; spans[ns].z = stmt_end; }
            ns++;
            i = stmt_end; continue;
        }
        i = cl;
    }
    return ns;
}

static int gv_has_word(const char* b, size_t n, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= n; i++)
        if (!memcmp(b + i, w, wl) && (i == 0 || !gv_idch(b[i - 1])) &&
            (i + wl == n || !gv_idch(b[i + wl]))) return 1;
    return 0;
}

static int gv_has_define(const char* b, size_t n, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i < n; ) {
        size_t le = i;
        while (le < n && b[le] != '\n') le++;
        size_t q = i;
        while (q < le && (b[q] == ' ' || b[q] == '\t')) q++;
        int found = 0;
        if (q < le && b[q] == '#') {
            q++;
            while (q < le && (b[q] == ' ' || b[q] == '\t')) q++;
            if (q + 6 <= le && !memcmp(b + q, "define", 6) &&
                (q + 6 == le || !gv_idch(b[q + 6]))) {
                q += 6;
                while (q < le && (b[q] == ' ' || b[q] == '\t')) q++;
                if (q + wl <= le && !memcmp(b + q, w, wl) &&
                    (q + wl == le || !gv_idch(b[q + wl]))) found = 1;
            }
        }
        if (found) return 1;
        i = le < n ? le + 1 : le;
    }
    return 0;
}

typedef struct {
    char type[48], name[48];
    size_t st, semi, init_a, init_z;
    int has_init;
} gv_decl;

typedef struct {
    char type[48], name[48], gname[24];
    int seg;
} gv_hoist;

static size_t gv_skip_cs(const char* s, size_t n, size_t i) {
    for (;;) {
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i = i + 1 < n ? i + 2 : n;
            continue;
        }
        break;
    }
    return i;
}

static int gv_qword(const char* w, size_t l) {
    static const char* const qs[] = { "const","constexpr","static","inline","highp","mediump",
        "lowp","coherent","restrict","readonly","writeonly","volatile","flat","smooth",
        "noperspective","in","out","inout","uniform","shared" };
    for (unsigned k = 0; k < sizeof qs / sizeof qs[0]; k++)
        if (strlen(qs[k]) == l && !memcmp(qs[k], w, l)) return 1;
    return 0;
}

static int gv_badtype(const char* w, size_t l) {
    static const char* const bs[] = { "struct","interface","return","if","else","for","while",
        "switch","case","do","break","continue","discard","layout" };
    for (unsigned k = 0; k < sizeof bs / sizeof bs[0]; k++)
        if (strlen(bs[k]) == l && !memcmp(bs[k], w, l)) return 1;
    return 0;
}

static int gv_try_decl(const char* s, size_t n, size_t pos, gv_decl* d) {
    memset(d, 0, sizeof *d);
    size_t i = pos;
    int got_type = 0;
    for (;;) {
        i = gv_skip_cs(s, n, i);
        if (i >= n || !((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '_'))
            return 0;
        size_t a = i;
        while (i < n && gv_idch(s[i])) i++;
        size_t l = i - a;
        if (gv_qword(s + a, l)) continue;
        if (gv_badtype(s + a, l) || l >= sizeof d->type) return 0;
        memcpy(d->type, s + a, l); d->type[l] = 0;
        got_type = 1; break;
    }
    if (!got_type) return 0;
    i = gv_skip_cs(s, n, i);
    if (i >= n || !((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '_'))
        return 0;
    size_t na = i;
    while (i < n && gv_idch(s[i])) i++;
    size_t nl = i - na;
    if (!nl || nl >= sizeof d->name) return 0;
    memcpy(d->name, s + na, nl); d->name[nl] = 0;
    i = gv_skip_cs(s, n, i);
    if (i >= n) return 0;
    if (s[i] == '[' || s[i] == '(') return 0;      /* arrays/ctors: not a simple decl */
    if (s[i] != '=' && s[i] != ';') return 0;
    d->st = pos;
    if (s[i] == ';') { d->semi = i; d->has_init = 0; return 1; }
    d->has_init = 1;
    d->init_a = gv_skip_cs(s, n, i + 1);
    int par = 0, br = 0, bd = 0;
    size_t k = i + 1;
    while (k < n) {
        if (k + 1 < n && s[k] == '/' && s[k + 1] == '/') { while (k < n && s[k] != '\n') k++; continue; }
        if (k + 1 < n && s[k] == '/' && s[k + 1] == '*') {
            k += 2; while (k + 1 < n && !(s[k] == '*' && s[k + 1] == '/')) k++; if (k + 1 < n) k += 2; continue;
        }
        char c = s[k];
        if (c == '(') par++; else if (c == ')' && par) par--;
        else if (c == '[') br++; else if (c == ']' && br) br--;
        else if (c == '{') bd++; else if (c == '}' && bd) bd--;
        else if (c == ',' && !par && !br && !bd) return 0;   /* multiple declarators: skip */
        else if (c == ';' && !par && !br && !bd) break;
        k++;
    }
    if (k >= n || s[k] != ';') return 0;
    d->semi = k;
    size_t iz = k;
    while (iz > d->init_a && (s[iz - 1] == ' ' || s[iz - 1] == '\t' || s[iz - 1] == '\r' || s[iz - 1] == '\n')) iz--;
    d->init_z = iz;
    return 1;
}

static void gv_find_decls(const char* s, size_t n, gv_decl* out, int max, int* nout) {
    size_t i = 0; int bd = 0, par = 0, br = 0, stmt = 1;
    while (i < n && *nout < max) {
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; continue; }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++; i = i + 1 < n ? i + 2 : n; continue;
        }
        if (s[i] == '#') { while (i < n && s[i] != '\n') i++; continue; }
        char c = s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { i++; continue; }
        if (stmt && bd == 0 && par == 0 && br == 0 &&
            ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')) {
            gv_decl d;
            if (gv_try_decl(s, n, i, &d)) {
                if (*nout < max) out[(*nout)++] = d;
                i = d.semi + 1; stmt = 1; continue;
            }
            stmt = 0;
        }
        if (c == '{') bd++;
        else if (c == '}') { if (bd) bd--; if (bd == 0 && par == 0 && br == 0) stmt = 1; }
        else if (c == '(') { par++; stmt = 0; }
        else if (c == ')') { if (par) par--; }
        else if (c == '[') { br++; stmt = 0; }
        else if (c == ']') { if (br) br--; }
        else if (c == ';' && bd == 0 && par == 0 && br == 0) stmt = 1;
        else stmt = 0;
        i++;
    }
}

static int gv_seg_has_ident(const char* s, size_t n, const char* nm) {
    size_t nl = strlen(nm);
    for (size_t i = 0; i < n; ) {
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; continue; }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++; i = i + 1 < n ? i + 2 : n; continue;
        }
        if (i + 1 < n && s[i] == '"') {
            char q = s[i++]; while (i < n && s[i] != q) { if (s[i] == '\\' && i + 1 < n) i++; i++; } if (i < n) i++; continue;
        }
        if (i + nl <= n && !memcmp(s + i, nm, nl) &&
            (i == 0 || !gv_idch(s[i - 1])) && (i + nl == n || !gv_idch(s[i + nl]))) {
            if (i == 0 || s[i - 1] != '.') return 1;
        }
        i++;
    }
    (void)n;
    return 0;
}

static void gv_repl_ident(const char* s, size_t n, const char* nm, const char* rep, gv_buf* o) {
    size_t nl = strlen(nm), rl = strlen(rep);
    for (size_t i = 0; i < n; ) {
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') {
            size_t j = i; while (j < n && s[j] != '\n') j++;
            gv_put(o, s + i, j - i); i = j; continue;
        }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            size_t j = i + 2; while (j + 1 < n && !(s[j] == '*' && s[j + 1] == '/')) j++;
            j = j + 1 < n ? j + 2 : n;
            gv_put(o, s + i, j - i); i = j; continue;
        }
        if (s[i] == '"') {
            size_t j = i + 1; while (j < n && s[j] != '"') { if (s[j] == '\\' && j + 1 < n) j++; j++; }
            if (j < n) j++;
            gv_put(o, s + i, j - i); i = j; continue;
        }
        if (i + nl <= n && !memcmp(s + i, nm, nl) &&
            (i == 0 || (!gv_idch(s[i - 1]) && s[i - 1] != '.')) &&
            (i + nl == n || !gv_idch(s[i + nl]))) {
            gv_put(o, rep, rl); i += nl; continue;
        }
        gv_put(o, s + i, 1); i++;
    }
}

/* ---- Recursive compute work-group virtualization ----
 * A logical work-group of N > 256 invocations is emulated by P physical
 * invocations looping K = N / P virtual chunks.  Every barrier() must
 * synchronize all virtual invocations, including barriers inside uniform
 * loops/branches, so the main body is parsed into statements and emitted in
 * phases: each phase runs all K chunks (with per-chunk local storage), then
 * executes a physical barrier before the next phase. */
typedef struct gvt_node gvt_node;
enum { GVT_SIMPLE = 0, GVT_BARRIER, GVT_BLOCK, GVT_IF, GVT_FOR, GVT_WHILE, GVT_DO, GVT_SWITCH };
struct gvt_node {
    int kind;
    size_t a, z;
    size_t hdr_a, hdr_z;
    gvt_node** list;
    int n, cap;
    gvt_node* body;
    gvt_node* els;
    int has_barrier;
    int is_decl;
    gv_decl decl;
    int hoist_idx;
};
typedef struct {
    char name[64], type[96], gname[32];
    int is_scalar, id;
} gvt_hoist;
typedef struct {
    const char* src;
    size_t n;
    gvt_hoist* hs;
    int nh, cap;
    int next_id;
    unsigned K, P, wx, wy, wz;
} gvt_ctx;
typedef struct gvt_scope {
    struct gvt_scope* parent;
    int* ids;
    int n, cap;
} gvt_scope;

static int gvt_is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int gvt_kw_at(const char* s, size_t n, size_t i, const char* kw) {
    size_t l = strlen(kw);
    if (i + l > n || memcmp(s + i, kw, l)) return 0;
    if (i && gv_idch(s[i - 1])) return 0;
    if (i + l < n && gv_idch(s[i + l])) return 0;
    return 1;
}

/* matching close delimiter, starting at s[i] == open; returns index of close or n */
static size_t gvt_match_delim(const char* s, size_t n, size_t i, char open, char close) {
    int d = 0;
    for (size_t k = i; k < n; ) {
        if (k + 1 < n && s[k] == '/' && s[k + 1] == '/') { while (k < n && s[k] != '\n') k++; continue; }
        if (k + 1 < n && s[k] == '/' && s[k + 1] == '*') {
            k += 2; while (k + 1 < n && !(s[k] == '*' && s[k + 1] == '/')) k++;
            k = k + 1 < n ? k + 2 : n; continue;
        }
        if (s[k] == '"' || s[k] == '\'') {
            char q = s[k++]; while (k < n && s[k] != q) { if (s[k] == '\\' && k + 1 < n) k += 2; else k++; }
            if (k < n) k++; continue;
        }
        if (s[k] == open) d++;
        else if (s[k] == close) { d--; if (d == 0) return k; }
        k++;
    }
    return n;
}

static int gvt_is_barrier_tok(const char* s, size_t a, size_t z) {
    size_t i = gv_skip_cs(s, z, a);
    if (!gvt_kw_at(s, z, i, "barrier")) return 0;
    i += 7;
    i = gv_skip_cs(s, z, i);
    if (i >= z || s[i] != '(') return 0;
    i++; i = gv_skip_cs(s, z, i);
    if (i >= z || s[i] != ')') return 0;
    i++; i = gv_skip_cs(s, z, i);
    if (i >= z || s[i] != ';') return 0;
    i++; i = gv_skip_cs(s, z, i);
    return i >= z;
}

static int gvt_range_has_barrier(const char* s, size_t a, size_t z) {
    for (size_t i = a; i + 7 <= z; ) {
        if (i + 1 < z && s[i] == '/' && s[i + 1] == '/') { while (i < z && s[i] != '\n') i++; continue; }
        if (i + 1 < z && s[i] == '/' && s[i + 1] == '*') {
            i += 2; while (i + 1 < z && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i = i + 1 < z ? i + 2 : z; continue;
        }
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i++]; while (i < z && s[i] != q) { if (s[i] == '\\' && i + 1 < z) i += 2; else i++; }
            if (i < z) i++; continue;
        }
        if (gvt_is_ident_start(s[i])) {
            size_t j = i; while (j < z && gv_idch(s[j])) j++;
            if (j - i == 7 && !memcmp(s + i, "barrier", 7)) {
                size_t q = gv_skip_cs(s, z, j);
                if (q < z && s[q] == '(') {
                    q++; q = gv_skip_cs(s, z, q);
                    if (q < z && s[q] == ')') {
                        q++; q = gv_skip_cs(s, z, q);
                        if (q < z && s[q] == ';') return 1;
                    }
                }
            }
            i = j; continue;
        }
        i++;
    }
    return 0;
}

static gvt_node* gvt_node_new(int kind, size_t a, size_t z) {
    gvt_node* n = calloc(1, sizeof *n);
    if (!n) return NULL;
    n->kind = kind; n->a = a; n->z = z; n->hoist_idx = -1;
    return n;
}

static void gvt_node_free(gvt_node* n) {
    if (!n) return;
    gvt_node_free(n->body);
    gvt_node_free(n->els);
    for (int i = 0; i < n->n; i++) gvt_node_free(n->list[i]);
    free(n->list);
    free(n);
}

static void gvt_list_add(gvt_node*** list, int* n, int* cap, gvt_node* nd) {
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 8;
        gvt_node** nl = realloc(*list, (size_t)nc * sizeof *nl);
        if (!nl) return;
        *list = nl; *cap = nc;
    }
    (*list)[(*n)++] = nd;
}

static gvt_node* gvt_parse_stmt(gvt_ctx* c, size_t* io);
static void gvt_parse_list(gvt_ctx* c, size_t a, size_t z, gvt_node*** out, int* on) {
    const char* s = c->src;
    size_t pos = a;
    gvt_node** list = NULL; int n = 0, cap = 0;
    for (;;) {
        pos = gv_skip_cs(s, z, pos);
        if (pos >= z) break;
        size_t before = pos;
        gvt_node* nd = gvt_parse_stmt(c, &pos);
        if (!nd || nd->z <= before) { gvt_node_free(nd); break; }
        gvt_list_add(&list, &n, &cap, nd);
    }
    *out = list; *on = n;
}

static gvt_node* gvt_parse_stmt(gvt_ctx* c, size_t* io) {
    const char* s = c->src;
    size_t n = c->n;
    size_t pos = gv_skip_cs(s, n, *io);
    if (pos >= n) { *io = n; return gvt_node_new(GVT_SIMPLE, pos, pos); }
    if (s[pos] == '{') {
        size_t close = gvt_match_delim(s, n, pos, '{', '}');
        if (close >= n) close = n - 1;
        gvt_node* nd = gvt_node_new(GVT_BLOCK, pos, close + 1);
        if (!nd) { *io = n; return NULL; }
        gvt_parse_list(c, pos + 1, close, &nd->list, &nd->n);
        for (int i = 0; i < nd->n; i++) if (nd->list[i]->has_barrier) nd->has_barrier = 1;
        *io = nd->z;
        return nd;
    }
    if (gvt_kw_at(s, n, pos, "if")) {
        size_t p = gv_skip_cs(s, n, pos + 2);
        if (p < n && s[p] == '(') {
            size_t cl = gvt_match_delim(s, n, p, '(', ')');
            if (cl < n) {
                gvt_node* nd = gvt_node_new(GVT_IF, pos, 0);
                if (!nd) { *io = n; return NULL; }
                nd->hdr_a = p + 1; nd->hdr_z = cl;
                size_t q = cl + 1;
                nd->body = gvt_parse_stmt(c, &q);
                q = gv_skip_cs(s, n, q);
                if (gvt_kw_at(s, n, q, "else")) {
                    q += 4;
                    nd->els = gvt_parse_stmt(c, &q);
                }
                nd->z = nd->els ? nd->els->z : (nd->body ? nd->body->z : q);
                nd->has_barrier = (nd->body && nd->body->has_barrier) ||
                                  (nd->els && nd->els->has_barrier);
                *io = nd->z;
                return nd;
            }
        }
    }
    if (gvt_kw_at(s, n, pos, "for") || gvt_kw_at(s, n, pos, "while")) {
        int is_for = (s[pos] == 'f');
        size_t p = gv_skip_cs(s, n, pos + (is_for ? 3 : 5));
        if (p < n && s[p] == '(') {
            size_t cl = gvt_match_delim(s, n, p, '(', ')');
            if (cl < n) {
                gvt_node* nd = gvt_node_new(is_for ? GVT_FOR : GVT_WHILE, pos, 0);
                if (!nd) { *io = n; return NULL; }
                nd->hdr_a = p + 1; nd->hdr_z = cl;
                size_t q = cl + 1;
                nd->body = gvt_parse_stmt(c, &q);
                nd->z = nd->body ? nd->body->z : q;
                nd->has_barrier = nd->body && nd->body->has_barrier;
                *io = nd->z;
                return nd;
            }
        }
    }
    if (gvt_kw_at(s, n, pos, "do")) {
        size_t q = pos + 2;
        gvt_node* nd = gvt_node_new(GVT_DO, pos, 0);
        if (!nd) { *io = n; return NULL; }
        nd->body = gvt_parse_stmt(c, &q);
        q = gv_skip_cs(s, n, q);
        if (gvt_kw_at(s, n, q, "while")) {
            q = gv_skip_cs(s, n, q + 5);
            if (q < n && s[q] == '(') {
                size_t cl = gvt_match_delim(s, n, q, '(', ')');
                if (cl < n) {
                    nd->hdr_a = q + 1; nd->hdr_z = cl;
                    q = gv_skip_cs(s, n, cl + 1);
                    if (q < n && s[q] == ';') q++;
                }
            }
        }
        nd->z = q;
        nd->has_barrier = nd->body && nd->body->has_barrier;
        *io = nd->z;
        return nd;
    }
    if (gvt_kw_at(s, n, pos, "switch")) {
        size_t p = gv_skip_cs(s, n, pos + 6);
        size_t cl = (p < n && s[p] == '(') ? gvt_match_delim(s, n, p, '(', ')') : n;
        size_t brace = (cl < n) ? gv_skip_cs(s, n, cl + 1) : n;
        size_t close = (brace < n && s[brace] == '{') ? gvt_match_delim(s, n, brace, '{', '}') : n;
        gvt_node* nd = gvt_node_new(GVT_SWITCH, pos, close < n ? close + 1 : n);
        if (!nd) { *io = n; return NULL; }
        nd->hdr_a = (cl < n && p < cl) ? p + 1 : p;
        nd->hdr_z = cl < n ? cl : p;
        nd->has_barrier = gvt_range_has_barrier(s, pos, nd->z);
        *io = nd->z;
        return nd;
    }
    /* simple statement: up to top-level ';' */
    size_t i = pos;
    int par = 0, br = 0, bd = 0;
    for (; i < n; ) {
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; continue; }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i = i + 1 < n ? i + 2 : n; continue;
        }
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i++]; while (i < n && s[i] != q) { if (s[i] == '\\' && i + 1 < n) i += 2; else i++; }
            if (i < n) i++; continue;
        }
        char ch = s[i];
        if (ch == '(') par++;
        else if (ch == ')' && par) par--;
        else if (ch == '[') br++;
        else if (ch == ']' && br) br--;
        else if (ch == '{') bd++;
        else if (ch == '}' && bd) bd--;
        else if (ch == ';' && !par && !br && !bd) { i++; break; }
        else if (ch == '}' && !par && !br && !bd) { break; }
        i++;
    }
    size_t z = i;
    int is_bar = gvt_is_barrier_tok(s, pos, z);
    gvt_node* nd = gvt_node_new(is_bar ? GVT_BARRIER : GVT_SIMPLE, pos, z);
    if (!nd) { *io = n; return NULL; }
    if (is_bar) nd->has_barrier = 1;
    if (!is_bar) {
        gv_decl d;
        if (z > pos && gv_try_decl(s, n, pos, &d) && d.semi + 1 == z) {
            nd->is_decl = 1;
            nd->decl = d;
        }
    }
    *io = z;
    return nd;
}

static int gvt_scope_find(gvt_ctx* c, gvt_scope* sc, const char* name) {
    for (; sc; sc = sc->parent) {
        for (int i = sc->n - 1; i >= 0; i--) {
            int id = sc->ids[i];
            if (id >= 0 && !strcmp(c->hs[id].name, name)) return id;
        }
    }
    return -1;
}

static void gvt_scope_add(gvt_scope* sc, int id) {
    if (sc->n == sc->cap) {
        int nc = sc->cap ? sc->cap * 2 : 8;
        int* ni = realloc(sc->ids, (size_t)nc * sizeof *ni);
        if (!ni) return;
        sc->ids = ni; sc->cap = nc;
    }
    sc->ids[sc->n++] = id;
}

static int gvt_stmt_header_uses(gvt_ctx* c, gvt_node* st, const char* name) {
    if (!st || !st->has_barrier) return 0;
    switch (st->kind) {
    case GVT_FOR:
    case GVT_WHILE:
    case GVT_DO:
        if (st->hdr_z > st->hdr_a) {
            size_t hl = st->hdr_z - st->hdr_a;
            char* seg = malloc(hl + 1);
            int found = 0;
            if (seg) {
                memcpy(seg, c->src + st->hdr_a, hl);
                seg[hl] = 0;
                found = gv_seg_has_ident(seg, hl, name);
                free(seg);
            }
            if (found) return 1;
        }
        return gvt_stmt_header_uses(c, st->body, name);
    case GVT_IF:
        return gvt_stmt_header_uses(c, st->body, name) ||
               gvt_stmt_header_uses(c, st->els, name);
    case GVT_BLOCK:
        for (int i = 0; i < st->n; i++)
            if (gvt_stmt_header_uses(c, st->list[i], name)) return 1;
        return 0;
    default:
        return 0;
    }
}

static void gvt_repl_scoped(gvt_ctx* c, gv_buf* out, const char* s,
                            size_t a, size_t z, gvt_scope* sc, int chunked) {
    for (size_t i = a; i < z; ) {
        if (i + 1 < z && s[i] == '/' && s[i + 1] == '/') {
            size_t j = i; while (j < z && s[j] != '\n') j++;
            gv_put(out, s + i, j - i); i = j; continue;
        }
        if (i + 1 < z && s[i] == '/' && s[i + 1] == '*') {
            size_t j = i + 2; while (j + 1 < z && !(s[j] == '*' && s[j + 1] == '/')) j++;
            j = j + 1 < z ? j + 2 : z;
            gv_put(out, s + i, j - i); i = j; continue;
        }
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i]; size_t j = i + 1;
            while (j < z && s[j] != q) { if (s[j] == '\\' && j + 1 < z) j += 2; else j++; }
            if (j < z) j++;
            gv_put(out, s + i, j - i); i = j; continue;
        }
        if (gvt_is_ident_start(s[i])) {
            size_t j = i + 1;
            while (j < z && gv_idch(s[j])) j++;
            char nm[96];
            size_t nl = j - i;
            if (nl < sizeof nm) {
                memcpy(nm, s + i, nl); nm[nl] = 0;
                if (!(i > 0 && s[i - 1] == '.')) {
                    int id = gvt_scope_find(c, sc, nm);
                    if (id >= 0) {
                        gvt_hoist* h = &c->hs[id];
                        gv_str(out, h->gname);
                        if (!h->is_scalar) gv_str(out, chunked ? "[xs_c]" : "[0u]");
                        i = j; continue;
                    }
                }
            }
            gv_put(out, s + i, nl); i = j; continue;
        }
        gv_put(out, s + i, 1); i++;
    }
}

static void gvt_chunk_open(gvt_ctx* c, gv_buf* out) {
    char buf[512];
    snprintf(buf, sizeof buf,
        "for (uint xs_c = 0u; xs_c < %uu; xs_c++) {\n"
        "  xs_v_linear = xs_c * %uu + xs_p;\n"
        "  xs_v_local = uvec3(xs_v_linear %% %uu,\n"
        "                     (xs_v_linear / %uu) %% %uu,\n"
        "                     xs_v_linear / (%uu * %uu));\n"
        "  xs_v_global = gl_WorkGroupID * uvec3(%uu, %uu, %uu) + xs_v_local;\n"
        "  {\n",
        c->K, c->P, c->wx, c->wx, c->wy, c->wx, c->wy, c->wx, c->wy, c->wz);
    gv_str(out, buf);
}

static void gvt_chunk_close(gv_buf* out) {
    gv_str(out, "\n  }\n}\n");
}

static void gvt_emit_block(gvt_ctx* c, gv_buf* out, gvt_scope* parent,
                           gvt_node** list, int n);
static void gvt_emit_control(gvt_ctx* c, gv_buf* out, gvt_scope* sc, gvt_node* nd);

static void gvt_emit_hoist_decl(gvt_ctx* c, gv_buf* out, gvt_scope* sc, gvt_node* nd) {
    if (nd->hoist_idx < 0 || nd->hoist_idx >= c->nh) return;
    gvt_hoist* h = &c->hs[nd->hoist_idx];
    if (nd->decl.has_init) {
        gv_str(out, h->gname);
        if (!h->is_scalar) gv_str(out, "[xs_c]");
        gv_str(out, " = ");
        gvt_repl_scoped(c, out, c->src, nd->decl.init_a, nd->decl.init_z, sc, 1);
        gv_str(out, ";");
    }
    gv_str(out, "\n");
}

static void gvt_emit_child_body(gvt_ctx* c, gv_buf* out, gvt_scope* sc, gvt_node* child) {
    if (!child) return;
    if (child->kind == GVT_BLOCK) {
        gvt_emit_block(c, out, sc, child->list, child->n);
    } else {
        gvt_node* tmp = child;
        gvt_emit_block(c, out, sc, &tmp, 1);
    }
}

static void gvt_emit_control(gvt_ctx* c, gv_buf* out, gvt_scope* sc, gvt_node* nd) {
    switch (nd->kind) {
    case GVT_BLOCK:
        gv_str(out, "{\n");
        gvt_emit_block(c, out, sc, nd->list, nd->n);
        gv_str(out, "}\n");
        break;
    case GVT_IF:
        gv_str(out, "if (");
        gvt_repl_scoped(c, out, c->src, nd->hdr_a, nd->hdr_z, sc, 0);
        gv_str(out, ") {\n");
        gvt_emit_child_body(c, out, sc, nd->body);
        gv_str(out, "}");
        if (nd->els) {
            gv_str(out, " else {\n");
            gvt_emit_child_body(c, out, sc, nd->els);
            gv_str(out, "}");
        }
        gv_str(out, "\n");
        break;
    case GVT_FOR:
        gv_str(out, "for (");
        gvt_repl_scoped(c, out, c->src, nd->hdr_a, nd->hdr_z, sc, 0);
        gv_str(out, ") {\n");
        gvt_emit_child_body(c, out, sc, nd->body);
        gv_str(out, "}\n");
        break;
    case GVT_WHILE:
        gv_str(out, "while (");
        gvt_repl_scoped(c, out, c->src, nd->hdr_a, nd->hdr_z, sc, 0);
        gv_str(out, ") {\n");
        gvt_emit_child_body(c, out, sc, nd->body);
        gv_str(out, "}\n");
        break;
    case GVT_DO:
        gv_str(out, "do {\n");
        gvt_emit_child_body(c, out, sc, nd->body);
        gv_str(out, "} while (");
        gvt_repl_scoped(c, out, c->src, nd->hdr_a, nd->hdr_z, sc, 0);
        gv_str(out, ");\n");
        break;
    case GVT_SWITCH:
        /* Switches containing barriers are not present in the shader corpus;
         * emit unchanged so the compiler still sees the original construct. */
        gv_put(out, c->src + nd->a, nd->z - nd->a);
        gv_str(out, "\n");
        break;
    default:
        break;
    }
}

static void gvt_emit_block(gvt_ctx* c, gv_buf* out, gvt_scope* parent,
                           gvt_node** list, int n) {
    gvt_scope sc;
    memset(&sc, 0, sizeof sc);
    sc.parent = parent;

    int first_new = c->nh;
    for (int i = 0; i < n; i++) {
        gvt_node* nd = list[i];
        if (!nd || nd->kind != GVT_SIMPLE || !nd->is_decl) continue;
        int id = c->nh;
        if (id == c->cap) {
            int nc = c->cap ? c->cap * 2 : 64;
            gvt_hoist* nh = realloc(c->hs, (size_t)nc * sizeof *nh);
            if (!nh) continue;
            c->hs = nh; c->cap = nc;
        }
        gvt_hoist* h = &c->hs[c->nh++];
        memset(h, 0, sizeof *h);
        snprintf(h->name, sizeof h->name, "%s", nd->decl.name);
        snprintf(h->type, sizeof h->type, "%s", nd->decl.type);
        h->id = c->next_id++;
        h->is_scalar = 0;
        nd->hoist_idx = id;
        gvt_scope_add(&sc, id);
    }
    /* A hoisted variable referenced in the header of a barrier-containing loop
     * must be a single uniform scalar shared by all chunks: the loop header runs
     * once per physical invocation, outside the per-chunk loops. */
    for (int id = first_new; id < c->nh; id++) {
        gvt_hoist* h = &c->hs[id];
        int scalar = 0;
        for (int i = 0; i < n && !scalar; i++)
            if (list[i]->has_barrier && gvt_stmt_header_uses(c, list[i], h->name))
                scalar = 1;
        h->is_scalar = scalar;
        snprintf(h->gname, sizeof h->gname, "xs_%c%d", scalar ? 'u' : 'g', h->id);
    }

    gv_buf phase = {0};
    int phase_any = 0;
#define GVT_FLUSH_PHASE() do { \
        if (phase_any) { \
            gvt_chunk_open(c, out); \
            if (phase.p) gv_put(out, phase.p, phase.n); \
            gvt_chunk_close(out); \
            free(phase.p); memset(&phase, 0, sizeof phase); \
            phase_any = 0; \
        } \
    } while (0)

    for (int i = 0; i < n; i++) {
        gvt_node* nd = list[i];
        if (!nd) continue;
        if (nd->kind == GVT_BARRIER) {
            GVT_FLUSH_PHASE();
            gv_str(out, "barrier();\n");
        } else if (nd->has_barrier) {
            GVT_FLUSH_PHASE();
            gvt_emit_control(c, out, &sc, nd);
        } else if (nd->kind == GVT_SIMPLE && nd->is_decl && nd->hoist_idx >= 0) {
            gvt_emit_hoist_decl(c, &phase, &sc, nd);
            phase_any = 1;
        } else {
            gvt_repl_scoped(c, &phase, c->src, nd->a, nd->z, &sc, 1);
            gv_str(&phase, "\n");
            phase_any = 1;
        }
    }
    GVT_FLUSH_PHASE();
#undef GVT_FLUSH_PHASE
    free(phase.p);
    free(sc.ids);
}

static char* gv_virtualize_compute(const char* b, size_t n, size_t* out_n) {
    unsigned orig[3]; gv_span spans[16]; int conflict = 0, bad = 0;
    int ns = gv_parse_local_size(b, n, orig, spans, 16, &conflict, &bad);
    if (conflict || bad) { *out_n = n; return NULL; }
    if (!ns) {
        /* No local size in this shader object.  If it uses runtime compute
         * builtins, give it a temporary default layout (1,1,1) so it compiles
         * standalone; link-time merging with another compute shader supplies
         * the actual program-wide layout.  gl_WorkGroupSize must still fail to
         * compile without a fixed layout, as required by the GLSL spec. */
        int graphics_stage =
            gv_has_define(b, n, "GPU_VERTEX_SHADER") ||
            gv_has_define(b, n, "GPU_FRAGMENT_SHADER") ||
            gv_has_define(b, n, "GPU_GEOMETRY_SHADER") ||
            gv_has_define(b, n, "GPU_TESSELLATION_CONTROL_SHADER") ||
            gv_has_define(b, n, "GPU_TESSELLATION_EVALUATION_SHADER");
        int compute_stage = gv_has_define(b, n, "GPU_COMPUTE_SHADER");
        int uses_builtin =
            gv_has_word(b, n, "gl_GlobalInvocationID") ||
            gv_has_word(b, n, "gl_LocalInvocationID") ||
            gv_has_word(b, n, "gl_LocalInvocationIndex") ||
            gv_has_word(b, n, "gl_WorkGroupID") ||
            gv_has_word(b, n, "gl_NumWorkGroups");
        if (!uses_builtin || gv_has_word(b, n, "gl_WorkGroupSize") ||
            (graphics_stage && !compute_stage)) {
            *out_n = n;
            return NULL;
        }
        gv_buf fr = {0};
        gv_str(&fr, "layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;\n");
        gv_put(&fr, b, n);
        *out_n = fr.n;
        return fr.p;
    }
    unsigned wx = orig[0] ? orig[0] : 1u;
    unsigned wy = orig[1] ? orig[1] : 1u;
    unsigned wz = orig[2] ? orig[2] : 1u;
    unsigned long long N = (unsigned long long)wx * wy * wz;
    if (ns == 1 && N <= 256ULL && wx <= 256 && wy <= 256 && wz <= 256) {
        *out_n = n; return NULL;
    }
    int virt = (N > 256ULL || wx > 256 || wy > 256 || wz > 256);
    unsigned P = 0, K = 1;
    if (virt) {
        for (unsigned d = 256; d >= 1; d--)
            if (N % d == 0) { P = d; break; }
        if (!P) { *out_n = n; return NULL; }
        K = (unsigned)(N / P);
    }
    unsigned out_px = virt ? P : wx;
    unsigned out_py = virt ? 1u : wy;
    unsigned out_pz = virt ? 1u : wz;

    gv_buf blanked = {0};
    size_t last = 0;
    for (int si = 0; si < ns && si < 16; si++) {
        gv_span sp = spans[si];
        gv_put(&blanked, b + last, sp.a - last);
        for (size_t z = sp.a; z < sp.z; z++) {
            char c = b[z] == '\n' ? '\n' : ' ';
            gv_put(&blanked, &c, 1);
        }
        last = sp.z;
    }
    gv_put(&blanked, b + last, n - last);

    size_t b2n = 0;
    char* b2 = NULL;
    if (virt) b2 = gv_rewrite_builtins(blanked.p, blanked.n, &b2n, wx, wy, wz);
    else { b2 = blanked.p; b2n = blanked.n; blanked.p = NULL; }
    free(blanked.p);

    gv_buf res = {0};
    char hdr[256];
    if (virt) gv_str(&res, "uint xs_v_linear; uvec3 xs_v_local; uvec3 xs_v_global;\n");
    snprintf(hdr, sizeof hdr,
             "layout(local_size_x = %u, local_size_y = %u, local_size_z = %u) in;\n",
             out_px, out_py, out_pz);
    gv_str(&res, hdr);

    if (!virt) {
        gv_put(&res, b2, b2n);
        free(b2);
        *out_n = res.n;
        return res.p;
    }

    /* locate main definition */
    size_t main_tok = (size_t)-1, body_a = 0, body_z = 0;
    for (size_t i = 0; i + 4 <= b2n; ) {
        if (b2[i] == '/' && i + 1 < b2n && b2[i + 1] == '/') { while (i < b2n && b2[i] != '\n') i++; continue; }
        if (b2[i] == '/' && i + 1 < b2n && b2[i + 1] == '*') { i += 2; while (i + 1 < b2n && !(b2[i] == '*' && b2[i + 1] == '/')) i++; i += 2; continue; }
        if ((b2[i] >= 'a' && b2[i] <= 'z') || (b2[i] >= 'A' && b2[i] <= 'Z') || b2[i] == '_') {
            size_t j = i; while (j < b2n && gv_idch(b2[j])) j++;
            if (j - i == 4 && !memcmp(b2 + i, "main", 4)) {
                size_t q = j; while (q < b2n && s1d_ws(b2[q])) q++;
                if (q < b2n && b2[q] == '(') {
                    int d = 0; size_t cl = q;
                    for (; cl < b2n; cl++) { if (b2[cl] == '(') d++; else if (b2[cl] == ')' && --d == 0) { cl++; break; } }
                    size_t br = cl; while (br < b2n && s1d_ws(b2[br])) br++;
                    if (d == 0 && br < b2n && b2[br] == '{') {
                        int bd = 0; size_t en = br;
                        for (; en < b2n; en++) {
                            if (b2[en] == '/' && en + 1 < b2n && b2[en + 1] == '/') { while (en < b2n && b2[en] != '\n') en++; continue; }
                            if (b2[en] == '/' && en + 1 < b2n && b2[en + 1] == '*') { en += 2; while (en + 1 < b2n && !(b2[en] == '*' && b2[en + 1] == '/')) en++; if (en + 1 < b2n) en++; continue; }
                            if (b2[en] == '{') bd++;
                            else if (b2[en] == '}' && --bd == 0) break;
                        }
                        if (bd == 0 && en < b2n) {
                            main_tok = i; body_a = br + 1; body_z = en; break;
                        }
                    }
                }
            }
            i = j; continue;
        }
        i++;
    }
    if (main_tok == (size_t)-1) {
        /* no main: just emit rewritten source with layout/globals */
        gv_put(&res, b2, b2n);
        free(b2);
        *out_n = res.n;
        return res.p;
    }
    /* start of declaration before main (return type/qualifiers) */
    size_t decl_start = main_tok;
    while (decl_start > 0 && s1d_ws(b2[decl_start - 1])) decl_start--;
    {
        size_t we = decl_start;
        while (decl_start > 0 && gv_idch(b2[decl_start - 1])) decl_start--;
        if (decl_start == we) decl_start = main_tok;
    }
    while (decl_start > 0 && (b2[decl_start - 1] == ' ' || b2[decl_start - 1] == '\t')) decl_start--;
    gv_put(&res, b2, decl_start);

    gvt_ctx c;
    memset(&c, 0, sizeof c);
    c.src = b2; c.n = b2n;
    c.K = K; c.P = P; c.wx = wx; c.wy = wy; c.wz = wz;
    gvt_node** list = NULL; int ln = 0;
    gvt_parse_list(&c, body_a, body_z, &list, &ln);

    gv_buf wrap = {0};
    gv_str(&wrap, "void main() {\n  uint xs_p = gl_LocalInvocationID.x;\n");
    gvt_emit_block(&c, &wrap, NULL, list, ln);
    gv_str(&wrap, "}\n");

    for (int hi = 0; hi < c.nh; hi++) {
        char gd[192];
        gvt_hoist* h = &c.hs[hi];
        if (h->is_scalar)
            snprintf(gd, sizeof gd, "%s %s;\n", h->type, h->gname);
        else
            snprintf(gd, sizeof gd, "%s %s[%uu];\n", h->type, h->gname, K);
        gv_str(&res, gd);
    }
    gv_put(&res, wrap.p ? wrap.p : "", wrap.n);
    free(wrap.p);
    for (int li = 0; li < ln; li++) gvt_node_free(list[li]);
    free(list);
    free(c.hs);
    gv_put(&res, b2 + body_z + 1, b2n - (body_z + 1));
    free(b2);
    *out_n = res.n;
    return res.p;
}

static void gl_strip_depth_layout(char* b, size_t n) {
    for (size_t i = 0; i + 6 < n; i++) {
        if (memcmp(b + i, "layout", 6) || (i && gl_idch(b[i - 1]))) continue;
        size_t j = i + 6;
        while (j < n && s1d_ws(b[j])) j++;
        if (j >= n || b[j] != '(') continue;
        j++;
        while (j < n && s1d_ws(b[j])) j++;
        if (j + 6 > n || memcmp(b + j, "depth_", 6)) continue;
        size_t e = j;
        while (e < n && b[e] != ';') e++;
        if (e < n) e++;
        for (size_t z = i; z < e; z++) if (b[z] != '\n') b[z] = ' ';
    }
}

/* ES 3.20 does not allow layout(offset=N) on uniform-block members. std140
 * already determines the offsets, so drop just that qualifier and keep any
 * other layout tokens (for example std140 and binding). */
static size_t gl_strip_offset_layout(char* b, size_t n) {
    for (size_t i = 0; i + 6 < n; i++) {
        if (memcmp(b + i, "layout", 6) || (i && gl_idch(b[i - 1]))) continue;
        size_t j = i + 6;
        while (j < n && s1d_ws(b[j])) j++;
        if (j >= n || b[j] != '(') continue;
        size_t open = j, close = open + 1;
        int depth = 1;
        while (close < n && depth) {
            if (b[close] == '(') depth++;
            else if (b[close] == ')') depth--;
            if (depth) close++;
        }
        if (close >= n) continue;

        int has_offset = 0;
        for (size_t k = open + 1; k + 6 <= close; k++)
            if (!memcmp(b + k, "offset", 6) && (k == open + 1 || !gl_idch(b[k - 1])))
                { has_offset = 1; break; }
        if (!has_offset) { i = close; continue; }

        char keep[512];
        size_t kn = 0, start = open + 1;
        for (size_t k = open + 1; k <= close; k++) {
            if (k != close && b[k] != ',') continue;
            size_t a = start, z = k;
            while (a < z && s1d_ws(b[a])) a++;
            while (z > a && s1d_ws(b[z - 1])) z--;
            int is_offset = (z - a >= 6 && !memcmp(b + a, "offset", 6) &&
                             (z - a == 6 || s1d_ws(b[a + 6]) || b[a + 6] == '='));
            if (!is_offset && z > a) {
                if (kn && kn + 1 < sizeof keep) keep[kn++] = ',';
                if (kn + (z - a) < sizeof keep) {
                    memcpy(keep + kn, b + a, z - a);
                    kn += z - a;
                }
            }
            start = k + 1;
        }
        if (!kn) {
            for (size_t z = i; z <= close; z++) b[z] = ' ';
        } else {
            size_t old = close - open - 1;
            memmove(b + open + 1 + kn, b + close, n - close);
            memcpy(b + open + 1, keep, kn);
            n = n - old + kn;
            i = open + 1 + kn;
        }
    }
    b[n] = 0;
    return n;
}

/* GLSL ES 3.20 only allows a small subset of image format layout qualifiers.
 * Desktop GLSL (including the Blender shader corpus) uses formats such as
 * r16f, rgb10_a2, rg16, etc. Rewrite those tokens to the closest supported ES
 * format. */
static int gl_is_image_type_tok(const char* s, size_t l);
static int gl_line_has_image_format(const char* l, size_t n) {
    static const char* const fmts[] = {
        "rgba32f","rgba16f","rg32f","rg16f","r32f","r16f","r11f_g11f_b10f","rgba8","rgba8_snorm",
        "rg8","rg8_snorm","r8","r8_snorm","rgba32i","rgba16i","rg32i","rg16i","r32i","r16i","r8i",
        "rgba32ui","rgba16ui","rg32ui","rg16ui","r32ui","r16ui","r8ui","rgba8i","rgba8ui",
        "rg8i","rg8ui","r8ui","rg8_snorm","rgba16","rgba16_snorm","rgb10_a2","rgb10_a2ui"
    };
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(l[i])) { i++; continue; }
        size_t j = i; while (j < n && gl_idch(l[j])) j++;
        size_t wl = j - i;
        for (unsigned k = 0; k < sizeof fmts / sizeof fmts[0]; k++) {
            if (wl == strlen(fmts[k]) && !memcmp(l + i, fmts[k], wl)) return 1;
        }
        i = j;
    }
    return 0;
}

/* Desktop GLSL permits image declarations without a format layout qualifier
 * (the format is then taken from glBindImageTexture). GLSL ES/Mali requires
 * an explicit format; add rgba8 as the default for formatless images. */
static char* gl_add_default_image_formats(const char* b, size_t n, size_t* out_n) {
    gv_buf o = {0};
    size_t last = 0;
    for (size_t ls = 0; ls < n; ) {
        size_t le = ls; while (le < n && b[le] != '\n') le++;
        /* find a 'uniform' word and an image type on this line */
        int has_uniform = 0, has_image = 0;
        for (size_t i = ls; i < le; ) {
            if (b[i] == '/' && i + 1 < le && b[i + 1] == '/') break;
            if (!gl_idch(b[i])) { i++; continue; }
            size_t j = i; while (j < le && gl_idch(b[j])) j++;
            size_t wl = j - i;
            if (wl == 7 && !memcmp(b + i, "uniform", 7)) { has_uniform = 1; }
            if (gl_is_image_type_tok(b + i, wl)) has_image = 1;
            i = j;
        }
        if (has_uniform && has_image && !gl_line_has_image_format(b + ls, le - ls)) {
            /* insert into existing layout(...) if present before the type */
            const char* lay = NULL;
            for (size_t i = ls; i + 6 < le; i++) {
                if (!memcmp(b + i, "layout", 6) && (i == ls || !gl_idch(b[i - 1])) && !gl_idch(b[i + 6]))
                    { lay = b + i; break; }
            }
            gv_put(&o, b + last, ls - last);
            last = ls;
            if (lay) {
                size_t op = (size_t)(lay - b) + 6;
                while (op < n && s1d_ws(b[op])) op++;
                if (op < n && b[op] == '(') {
                    gv_put(&o, b + ls, op - ls + 1);  /* include '(' */
                    gv_str(&o, "rgba8, ");
                    gv_put(&o, b + op + 1, le - op - 1);
                    last = le;
                }
            } else {
                size_t ins = ls;
                while (ins < le && (b[ins] == ' ' || b[ins] == '\t')) ins++;
                gv_put(&o, b + ls, ins - ls);
                gv_str(&o, "layout(rgba8) ");
                gv_put(&o, b + ins, le - ins);
                last = le;
            }
        }
        ls = le + (le < n ? 1 : 0);
    }
    if (o.n == 0 || o.p == NULL) { free(o.p); *out_n = n; return NULL; }
    size_t tail = n - last;
    gv_put(&o, b + last, tail);
    *out_n = o.n;
    return o.p;
}

static char* gl_fix_image_format_tokens(const char* b, size_t n, size_t* out_n) {
    static const struct { const char* from; const char* to; } map[] = {
        { "rgb10_a2",    "rgba16f" },
        { "rgb10_a2ui",  "rgba16ui" },
        { "rgba16",      "rgba16f" },
        { "rgba16_snorm","rgba16f" },
        { "rg16",        "rgba16f" },
        { "rg16_snorm",  "rgba8_snorm" },
        { "rg16f",       "rgba16f" },
        { "rg32f",       "rgba32f" },
        { "rg16ui",      "rgba16ui" },
        { "rg16i",       "rgba16i" },
        { "rg8",         "rgba8" },
        { "rg8_snorm",   "rgba8_snorm" },
        { "rg8ui",       "rgba8ui" },
        { "rg8i",        "rgba8i" },
        { "r16f",        "r32f" },
        { "r16",         "r32f" },
        { "r16_snorm",   "r32f" },
        { "r16ui",       "r32ui" },
        { "r16i",        "r32i" },
        { "r8",          "r32f" },
        { "r8_snorm",    "r32f" },
        { "r8ui",        "r32ui" },
        { "r8i",         "r32i" },
        { "r11f_g11f_b10f", "rgba16f" },
    };
    gv_buf o = {0};
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(b[i])) { gv_put(&o, b + i, 1); i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        size_t len = j - i;
        int matched = 0;
        for (unsigned k = 0; k < sizeof map / sizeof map[0]; k++) {
            const char* from = map[k].from;
            if (strlen(from) != len || memcmp(b + i, from, len)) continue;
            const char* to = map[k].to;
            gv_str(&o, to);
            matched = 1;
            break;
        }
        if (!matched) gv_put(&o, b + i, len);
        i = j;
    }
    if (!o.p && n) return NULL;
    *out_n = o.n;
    return o.p ? o.p : strdup("");
}

/* ---- GLSL ES image memory qualifiers ----
 * GLSL ES requires readonly/writeonly on image declarations for all formats
 * except r32f/r32i/r32ui. Desktop GLSL allows unqualified read/write images.
 * For an unqualified image used for both loads and stores, split it into two
 * variables sharing the same binding (readonly for loads, writeonly for stores)
 * and redirect imageStore/imageAtomic calls to the writeonly alias. */
static int gl_has_word_range(const char* b, size_t a, size_t z, const char* w) {
    size_t wl = strlen(w);
    if (wl == 0 || z < a) return 0;
    for (size_t i = a; i + wl <= z; i++)
        if (!memcmp(b + i, w, wl) && (i == a || !gl_idch(b[i - 1])) &&
            (i + wl == z || !gl_idch(b[i + wl]))) return 1;
    return 0;
}

static int gl_is_image_type_tok(const char* s, size_t l) {
    static const char* const base[] = {
        "image1D","image2D","image3D","imageCube","image2DRect","image1DArray",
        "image2DArray","imageBuffer","imageCubeArray","image2DMS","image2DMSArray"
    };
    for (unsigned k = 0; k < sizeof base / sizeof base[0]; k++) {
        size_t bl = strlen(base[k]);
        if (l >= bl && !memcmp(s, base[k], bl)) return 1;
        if (l == bl + 1 && (s[0] == 'i' || s[0] == 'u') && !memcmp(s + 1, base[k], bl)) return 1;
    }
    return 0;
}

static int gl_image_call_access(const char* b, size_t n, size_t p) {
    size_t z = p;
    while (z > 0 && s1d_ws(b[z - 1])) z--;
    if (z == 0 || b[z - 1] != '(') return 0;
    size_t fe = z - 1;
    while (fe > 0 && s1d_ws(b[fe - 1])) fe--;
    size_t fs = fe;
    while (fs > 0 && gl_idch(b[fs - 1])) fs--;
    size_t fl = fe - fs;
    if (fl >= 10 && !memcmp(b + fs, "imageStore", 10)) return 1;
    if (fl >= 11 && !memcmp(b + fs, "imageAtomic", 11)) return 1;
    if (fl >= 9 && !memcmp(b + fs, "imageLoad", 9)) return 2;
    return 0;
}

typedef struct {
    size_t start, end, tpos, npos;
    char name[48], alias[64];
    int action; /* 1 = insert qualifier, 2 = split read+write */
    char qual[12];
} gl_img_fix;

static char* gl_fix_image_memory(const char* b, size_t n, size_t* out_n) {
    gl_img_fix d[128];
    int nd = 0;
    for (size_t i = 0; i < n && nd < 128; ) {
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        size_t tl = j - i;
        if (!gl_is_image_type_tok(b + i, tl)) { i = j; continue; }
        size_t st = i;
        while (st > 0 && b[st - 1] != ';' && b[st - 1] != '{' && b[st - 1] != '}' &&
               b[st - 1] != '\n') st--;
        size_t en = j;
        while (en < n && b[en] != ';' && b[en] != '{' && b[en] != '}') en++;
        if (en >= n || b[en] != ';') { i = j; continue; }
        en++;
        if (!gl_has_word_range(b, st, i, "layout") &&
            !gl_has_word_range(b, st, i, "uniform")) { i = j; continue; }
        if (gl_has_word_range(b, st, i, "readonly") ||
            gl_has_word_range(b, st, i, "writeonly")) { i = en; continue; }
        size_t k = j;
        while (k < en && s1d_ws(b[k])) k++;
        size_t ns = k;
        while (k < en && gl_idch(b[k])) k++;
        size_t nl = k - ns;
        if (nl == 0 || nl >= 48) { i = en; continue; }
        /* r32* image formats are allowed to be unqualified read/write. */
        if (gl_has_word_range(b, st, i, "r32f") ||
            gl_has_word_range(b, st, i, "r32i") ||
            gl_has_word_range(b, st, i, "r32ui")) { i = en; continue; }
        int rd = 0, wr = 0;
        for (size_t p = 0; p < n; ) {
            if (!gl_idch(b[p])) { p++; continue; }
            size_t q = p;
            while (q < n && gl_idch(b[q])) q++;
            if (q - p == nl && !memcmp(b + p, b + ns, nl) && !(p >= st && p < en)) {
                int a = gl_image_call_access(b, n, p);
                if (a == 1) wr = 1;
                else if (a == 2) rd = 1;
            }
            p = q;
        }
        if (!rd && !wr) rd = 1;
        gl_img_fix* f = &d[nd++];
        memset(f, 0, sizeof *f);
        f->start = st; f->end = en; f->tpos = i; f->npos = ns;
        memcpy(f->name, b + ns, nl); f->name[nl] = 0;
        if (rd && wr) {
            f->action = 2;
            snprintf(f->alias, sizeof f->alias, "%s_xs_w", f->name);
        } else {
            f->action = 1;
            strcpy(f->qual, wr ? "writeonly" : "readonly");
        }
        i = en;
    }
    size_t cap2 = n * 2 + 8192;
    char* tmp = malloc(cap2);
    if (!tmp) { *out_n = n; return NULL; }
    size_t tn = 0, pos = 0;
    for (int x = 0; x < nd; x++) {
        gl_img_fix* f = &d[x];
        if (f->start < pos) continue;
        size_t cpy = f->start - pos;
        if (tn + cpy + 32 >= cap2) break;
        memcpy(tmp + tn, b + pos, cpy); tn += cpy;
        pos = f->start;
        size_t seglen = f->end - f->start;
        size_t tp = f->tpos - f->start, np = f->npos - f->start;
        if (f->action == 1) {
            size_t ql = strlen(f->qual);
            if (tn + seglen + ql + 4 >= cap2) break;
            memcpy(tmp + tn, b + f->start, tp); tn += tp;
            memcpy(tmp + tn, f->qual, ql); tn += ql;
            tmp[tn++] = ' ';
            memcpy(tmp + tn, b + f->start + tp, seglen - tp); tn += seglen - tp;
        } else {
            size_t al = strlen(f->alias);
            if (tn + seglen * 2 + al + 32 >= cap2) break;
            memcpy(tmp + tn, b + f->start, tp); tn += tp;
            memcpy(tmp + tn, "readonly ", 9); tn += 9;
            memcpy(tmp + tn, b + f->start + tp, seglen - tp); tn += seglen - tp;
            tmp[tn++] = '\n';
            memcpy(tmp + tn, b + f->start, tp); tn += tp;
            memcpy(tmp + tn, "writeonly ", 10); tn += 10;
            size_t mid = np - tp;
            memcpy(tmp + tn, b + f->start + tp, mid); tn += mid;
            memcpy(tmp + tn, f->alias, al); tn += al;
            size_t tail = seglen - np - strlen(f->name);
            memcpy(tmp + tn, b + f->start + np + strlen(f->name), tail); tn += tail;
        }
        pos = f->end;
    }
    if (nd == 0 || pos < n) {
        size_t rest = n - pos;
        if (tn + rest + 8 >= cap2) {
            cap2 = tn + rest + 64;
            tmp = realloc(tmp, cap2);
        }
        memcpy(tmp + tn, b + pos, rest); tn += rest;
    }
    tmp[tn] = 0;
    /* Redirect imageStore/imageAtomic calls for split declarations. */
    int any_split = 0;
    for (int x = 0; x < nd; x++) if (d[x].action == 2) any_split = 1;
    if (any_split) {
        size_t cap3 = tn * 2 + 8192;
        char* out = malloc(cap3);
        if (out) {
            size_t o = 0;
            for (size_t p = 0; p < tn; ) {
                if (!gl_idch(tmp[p])) { out[o++] = tmp[p++]; continue; }
                size_t q = p;
                while (q < tn && gl_idch(tmp[q])) q++;
                size_t tl = q - p;
                const char* repl = NULL;
                if (gl_image_call_access(tmp, tn, p) == 1) {
                    for (int x = 0; x < nd; x++) {
                        if (d[x].action == 2 && strlen(d[x].name) == tl &&
                            !memcmp(tmp + p, d[x].name, tl)) {
                            repl = d[x].alias; break;
                        }
                    }
                }
                if (repl) {
                    size_t rl = strlen(repl);
                    if (o + rl + 32 >= cap3) break;
                    memcpy(out + o, repl, rl); o += rl;
                } else {
                    memcpy(out + o, tmp + p, tl); o += tl;
                }
                p = q;
            }
            out[o] = 0;
            free(tmp);
            *out_n = o;
            return out;
        }
    }
    *out_n = tn;
    return tmp;
}

/* Desktop GL allows image units to be assigned at draw time through
 * glUniform1i(location, unit).  GLES does not: image uniform values are
 * fixed by layout(binding = ...) at link time.  Give every translated
 * image uniform declaration a unique physical binding; the runtime layer
 * mirrors the logical image unit bindings onto those physical units. */
static int gl_count_image_slots(const char* b, size_t n) {
    int total = 0;
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        size_t tl = j - i;
        if (!gl_is_image_type_tok(b + i, tl)) { i = j; continue; }
        size_t ls = i;
        while (ls > 0 && b[ls - 1] != '\n') ls--;
        size_t lq = ls;
        while (lq < i && (b[lq] == ' ' || b[lq] == '\t')) lq++;
        if (lq < i && b[lq] == '#') { i = j; continue; }
        size_t st = i;
        while (st > 0 && b[st - 1] != ';' && b[st - 1] != '{' && b[st - 1] != '}') st--;
        size_t en = j;
        while (en < n && b[en] != ';' && b[en] != '{' && b[en] != '}') en++;
        if (en >= n || b[en] != ';') { i = j; continue; }
        if (!gl_has_word_range(b, st, i, "uniform")) { i = en + 1; continue; }
        size_t k = j;
        while (k < en && (b[k] == ' ' || b[k] == '\t' || b[k] == '\n' || b[k] == '\r')) k++;
        size_t ns = k;
        while (k < en && gl_idch(b[k])) k++;
        if (k == ns) { i = en + 1; continue; }
        size_t q = k;
        while (q < en && (b[q] == ' ' || b[q] == '\t' || b[q] == '\n' || b[q] == '\r')) q++;
        int arr = 1;
        if (q < en && b[q] == '[') {
            q++;
            while (q < en && (b[q] == ' ' || b[q] == '\t')) q++;
            int v = 0, any = 0;
            while (q < en && b[q] >= '0' && b[q] <= '9') { v = v * 10 + (b[q] - '0'); q++; any = 1; }
            if (any && v > 0) arr = v;
        }
        if (arr > 32) arr = 32;
        total += arr;
        i = en + 1;
    }
    return total;
}
static char* gl_assign_image_bindings(const char* b, size_t n, size_t* out_n) {
    typedef struct { size_t pos, end; char rep[48]; int len; } img_edit;
    img_edit ed[256];
    int ne = 0, nb = 0;
    int nslots = gl_count_image_slots(b, n);
    const char* nrm = getenv("GLX_IMG_NOREMAP");
    /* Leave physical image unit 20 free for the MRT fallback image-store
     * output (see gl_mrt.c).  App image uniforms occupy [20-nslots, 19]. */
    int ibase = (nslots > 0 && nslots <= 8 && !(nrm && nrm[0] && nrm[0] != '0')) ? 20 - nslots : 0;
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        size_t tl = j - i;
        if (!gl_is_image_type_tok(b + i, tl)) { i = j; continue; }
        size_t ls = i;
        while (ls > 0 && b[ls - 1] != '\n') ls--;
        size_t lq = ls;
        while (lq < i && (b[lq] == ' ' || b[lq] == '\t')) lq++;
        if (lq < i && b[lq] == '#') { i = j; continue; }
        size_t st = i;
        while (st > 0 && b[st - 1] != ';' && b[st - 1] != '{' && b[st - 1] != '}') st--;
        size_t en = j;
        while (en < n && b[en] != ';' && b[en] != '{' && b[en] != '}') en++;
        if (en >= n || b[en] != ';') { i = j; continue; }
        if (!gl_has_word_range(b, st, i, "uniform")) { i = en + 1; continue; }
        size_t k = j;
        while (k < en && (b[k] == ' ' || b[k] == '\t' || b[k] == '\n' || b[k] == '\r')) k++;
        size_t ns = k;
        while (k < en && gl_idch(b[k])) k++;
        if (k == ns) { i = en + 1; continue; }
        size_t q = k;
        while (q < en && (b[q] == ' ' || b[q] == '\t' || b[q] == '\n' || b[q] == '\r')) q++;
        int arr = 1;
        if (q < en && b[q] == '[') {
            q++;
            while (q < en && (b[q] == ' ' || b[q] == '\t')) q++;
            int v = 0, any = 0;
            while (q < en && b[q] >= '0' && b[q] <= '9') { v = v * 10 + (b[q] - '0'); q++; any = 1; }
            if (any && v > 0) arr = v;
        }
        if (arr > 32) arr = 32;
        int bind = ibase + nb;
        nb += arr;
        size_t lop = 0, lcp = 0;
        int has_layout = 0;
        for (size_t p = st; p + 6 <= i; p++) {
            if (!memcmp(b + p, "layout", 6) &&
                (p == st || !gl_idch(b[p - 1])) &&
                (p + 6 >= n || !gl_idch(b[p + 6]))) {
                size_t z = p + 6;
                while (z < i && (b[z] == ' ' || b[z] == '\t' || b[z] == '\n' || b[z] == '\r')) z++;
                if (z < i && b[z] == '(') {
                    size_t e = z + 1;
                    int depth = 1;
                    while (e < en && depth > 0) {
                        if (b[e] == '(') depth++;
                        else if (b[e] == ')') depth--;
                        if (depth > 0) e++;
                    }
                    if (depth == 0) { lop = z; lcp = e; has_layout = 1; break; }
                }
            }
        }
        if (ne >= 256) { i = en + 1; continue; }
        img_edit* edt = &ed[ne];
        if (has_layout) {
            int found = 0;
            for (size_t p = lop + 1; p + 7 <= lcp; p++) {
                if (!memcmp(b + p, "binding", 7) &&
                    (p == lop + 1 || !gl_idch(b[p - 1])) &&
                    (p + 7 >= n || !gl_idch(b[p + 7]))) {
                    size_t z = p + 7;
                    while (z < lcp && (b[z] == ' ' || b[z] == '\t' || b[z] == '\n' || b[z] == '\r')) z++;
                    if (z < lcp && b[z] == '=') {
                        z++;
                        while (z < lcp && (b[z] == ' ' || b[z] == '\t' || b[z] == '\n' || b[z] == '\r')) z++;
                        size_t vs = z;
                        while (z < lcp && b[z] >= '0' && b[z] <= '9') z++;
                        if (z > vs) {
                            edt->pos = vs; edt->end = z;
                            edt->len = snprintf(edt->rep, sizeof edt->rep, "%d", bind);
                            ne++;
                            found = 1;
                        }
                        break;
                    }
                }
            }
            if (!found) {
                int nonempty = 0;
                for (size_t p = lop + 1; p < lcp; p++)
                    if (!(b[p] == ' ' || b[p] == '\t' || b[p] == '\n' || b[p] == '\r')) { nonempty = 1; break; }
                edt->pos = lcp; edt->end = lcp;
                if (nonempty) edt->len = snprintf(edt->rep, sizeof edt->rep, ", binding = %d", bind);
                else          edt->len = snprintf(edt->rep, sizeof edt->rep, "binding = %d", bind);
                ne++;
            }
        } else {
            size_t ins = st;
            while (ins < i && (b[ins] == ' ' || b[ins] == '\t' || b[ins] == '\n' || b[ins] == '\r')) ins++;
            edt->pos = ins; edt->end = ins;
            edt->len = snprintf(edt->rep, sizeof edt->rep, "layout(binding = %d) ", bind);
            ne++;
        }
        i = en + 1;
    }
    if (!ne) { *out_n = n; return NULL; }
    size_t cap = n * 2 + 8192;
    char* out = malloc(cap);
    if (!out) { *out_n = n; return NULL; }
    size_t on = 0, pos = 0;
    for (int e = 0; e < ne; e++) {
        if (ed[e].pos < pos || ed[e].pos > n || ed[e].end > n) continue;
        if (on + (ed[e].pos - pos) + (size_t)ed[e].len + 128 >= cap) break;
        memcpy(out + on, b + pos, ed[e].pos - pos);
        on += ed[e].pos - pos;
        memcpy(out + on, ed[e].rep, (size_t)ed[e].len);
        on += (size_t)ed[e].len;
        pos = ed[e].end;
    }
    if (on + (n - pos) + 16 >= cap) {
        if (on + (n - pos) + 16 >= cap) cap = on + (n - pos) + 64;
    }
    memcpy(out + on, b + pos, n - pos);
    on += n - pos;
    out[on] = 0;
    *out_n = on;
    return out;
}

static int gl_count_image_uniforms(const char* b, size_t n) {
    int count = 0;
    for (size_t i = 0; i < n; ) {
        /* skip comments */
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(b[i] == '*' && b[i + 1] == '/')) i++; i += 2; continue;
        }
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i; while (j < n && gl_idch(b[j])) j++;
        if (j - i == 7 && !memcmp(b + i, "uniform", 7)) {
            /* scan this statement up to ';' */
            size_t k = j;
            int is_img = 0;
            while (k < n && b[k] != ';' && b[k] != '{' && b[k] != '}') {
                if (!gl_idch(b[k])) { k++; continue; }
                size_t e = k; while (e < n && gl_idch(b[e])) e++;
                if (gl_is_image_type_tok(b + k, e - k)) is_img = 1;
                k = e;
            }
            if (is_img) count++;
            i = k;
            continue;
        }
        i = j;
    }
    return count;
}

/* Fix mixed int/float arithmetic inside object-like float #define bodies.
 * Example: #define UTIL_TEX_UV_SCALE ((UTIL_TEX_SIZE - 1.0f) / UTIL_TEX_SIZE)
 * where UTIL_TEX_SIZE is an integer macro. Wrap integer macros in float(). */
/* Readonly image aliases can be lowered to sampler uniforms when the driver's
 * image-unit budget is exceeded.  A sampler binding is a texture unit; the
 * runtime mirrors the logical image-unit binding onto the reserved texture
 * unit chosen here.  All declarations are recorded so the runtime knows both
 * the original logical unit and (after lowering) the sampler unit/target. */
typedef struct {
    char name[64], base[64];
    int def_unit;
    int converted;
    int sampler_unit;
    unsigned sampler_target, sampler_type;
} gl_img_decl;
static gl_img_decl* gl_img_decls;
static int gl_img_ndecls, gl_img_decl_cap;

static void gl_img_base_name(const char* name, char* out, size_t cap) {
    size_t n = strlen(name);
    for (size_t i = 0; i < n; i++) if (name[i] == '[') { n = i; break; }
    if (n >= 5 && !memcmp(name + n - 5, "_xs_w", 5)) n -= 5;
    if (n >= cap) n = cap - 1;
    memcpy(out, name, n); out[n] = 0;
}

static gl_img_decl* gl_img_decl_lookup(const char* name) {
    for (int i = gl_img_ndecls - 1; i >= 0; i--)
        if (!strcmp(gl_img_decls[i].name, name)) return &gl_img_decls[i];
    return NULL;
}

static gl_img_decl* gl_img_decl_get(const char* name) {
    gl_img_decl* r = gl_img_decl_lookup(name);
    if (r) return r;
    if (gl_img_ndecls >= gl_img_decl_cap) {
        int nc = gl_img_decl_cap ? gl_img_decl_cap * 2 : 64;
        gl_img_decl* np = realloc(gl_img_decls, (size_t)nc * sizeof *np);
        if (!np) return NULL;
        gl_img_decls = np; gl_img_decl_cap = nc;
    }
    r = &gl_img_decls[gl_img_ndecls++];
    memset(r, 0, sizeof *r);
    snprintf(r->name, sizeof r->name, "%s", name);
    gl_img_base_name(name, r->base, sizeof r->base);
    r->sampler_unit = -1;
    return r;
}

static size_t gl_tok_end(const char* b, size_t n, size_t i) {
    if (i >= n || !gl_idch(b[i])) return i;
    while (i < n && gl_idch(b[i])) i++;
    return i;
}

static int gl_max_image_uniforms_for(const char* src) {
    int lim = 0, v = 0, sv = 0;
    unsigned pname = 0;
    if (strstr(src, "GPU_COMPUTE_SHADER")) pname = 0x91BD;          /* MAX_COMPUTE_IMAGE_UNIFORMS */
    else if (strstr(src, "GPU_VERTEX_SHADER")) pname = 0x90CA;      /* MAX_VERTEX_IMAGE_UNIFORMS */
    else if (strstr(src, "GPU_FRAGMENT_SHADER")) pname = 0x90CE;    /* MAX_FRAGMENT_IMAGE_UNIFORMS */
    else if (strstr(src, "GPU_GEOMETRY_SHADER")) pname = 0x90CD;    /* MAX_GEOMETRY_IMAGE_UNIFORMS */
    else if (strstr(src, "GPU_TESS_CONTROL_SHADER")) pname = 0x90CB;
    else if (strstr(src, "GPU_TESS_EVALUATION_SHADER")) pname = 0x90CC;
    RP(glGetIntegerv, F_geti)(0x90CF, &v);                          /* MAX_COMBINED_IMAGE_UNIFORMS */
    if (v > 0) lim = v;
    if (pname) {
        RP(glGetIntegerv, F_geti)(pname, &sv);
        if (sv > 0 && (!lim || sv < lim)) lim = sv;
    }
    if (lim <= 0) lim = 8;
    return lim;
}

/* Record all image uniform declarations (including split readonly/writeonly
 * aliases) and their declared logical binding unit. */
static void gl_record_image_decls(const char* b, size_t n) {
    size_t st = 0;
    for (size_t i = 0; i <= n; ) {
        if (i < n) {
            if (b[i] == '/' && i + 1 < n && b[i + 1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
            if (b[i] == '/' && i + 1 < n && b[i + 1] == '*') {
                i += 2; while (i + 1 < n && !(b[i] == '*' && b[i + 1] == '/')) i++;
                i = i + 1 < n ? i + 2 : n; continue;
            }
            if (b[i] == '"') {
                char q = b[i++]; while (i < n && b[i] != q) { if (b[i] == '\\' && i + 1 < n) i++; i++; }
                if (i < n) i++; continue;
            }
            if (b[i] == ';') {
                size_t sem = i;
                int has_uniform = 0, bind = -1;
                char imgtype[32] = "", name[64] = "";
                for (size_t p = st; p < sem; ) {
                    if (b[p] == '/' && p + 1 < sem && b[p + 1] == '/') { while (p < sem && b[p] != '\n') p++; continue; }
                    if (b[p] == '/' && p + 1 < sem && b[p + 1] == '*') {
                        p += 2; while (p + 1 < sem && !(b[p] == '*' && b[p + 1] == '/')) p++; p = p + 1 < sem ? p + 2 : sem; continue;
                    }
                    if (!gl_idch(b[p])) { p++; continue; }
                    size_t q = gl_tok_end(b, sem, p);
                    size_t wl = q - p;
                    if (wl == 7 && !memcmp(b + p, "uniform", 7)) has_uniform = 1;
                    else if (wl == 7 && !memcmp(b + p, "binding", 7)) {
                        size_t z = q; while (z < sem && s1d_ws(b[z])) z++;
                        if (z < sem && b[z] == '=') {
                            z++; while (z < sem && s1d_ws(b[z])) z++;
                            int v = 0, any = 0;
                            while (z < sem && b[z] >= '0' && b[z] <= '9') { v = v * 10 + (b[z] - '0'); z++; any = 1; }
                            if (any) bind = v;
                        }
                    } else if (!imgtype[0] && gl_is_image_type_tok(b + p, wl) &&
                               (p == st || !gl_idch(b[p - 1]))) {
                        if (wl < sizeof imgtype) { memcpy(imgtype, b + p, wl); imgtype[wl] = 0; }
                        size_t z = q; while (z < sem && (s1d_ws(b[z]))) z++;
                        if (z < sem && gl_idch(b[z])) {
                            size_t ne = gl_tok_end(b, sem, z);
                            if (ne - z < sizeof name) { memcpy(name, b + z, ne - z); name[ne - z] = 0; }
                        }
                    }
                    p = q;
                }
                if (has_uniform && imgtype[0] && name[0]) {
                    gl_img_decl* r = gl_img_decl_get(name);
                    if (r) {
                        r->def_unit = bind >= 0 ? bind : 0;
                        r->converted = 0;
                        r->sampler_unit = -1;
                    }
                }
                st = sem + 1;
            }
        }
        i++;
    }
}

static unsigned gl_img_sampler_enum(const char* imgtype, char* stype, size_t scap) {
    int uns = !strncmp(imgtype, "uimage", 6);
    int sgn = !strncmp(imgtype, "iimage", 6);
    const char* rest = imgtype + (uns || sgn ? 6 : 5);   /* after image / iimage / uimage */
    snprintf(stype, scap, "%s%s", uns ? "usampler" : sgn ? "isampler" : "sampler", rest);
    if (strstr(rest, "2DArray"))
        return uns ? 0x8DD7u : sgn ? 0x8DCFu : 0x8DC1u;
    if (strstr(rest, "3D"))
        return uns ? 0x8DD3u : sgn ? 0x8DCBu : 0x8B5Fu;
    if (strstr(rest, "Cube"))
        return uns ? 0x8DD4u : sgn ? 0x8DCCu : 0x8B60u;
    return uns ? 0x8DD2u : sgn ? 0x8DCAu : 0x8B5Eu;
}

static int gl_img_token_in(const char* b, size_t n, const char* name) {
    size_t nl = strlen(name);
    for (size_t i = 0; i + nl <= n; ) {
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(b[i] == '*' && b[i + 1] == '/')) i++; i = i + 1 < n ? i + 2 : n; continue;
        }
        if (i + nl <= n && !memcmp(b + i, name, nl) &&
            (i == 0 || !gl_idch(b[i - 1])) && (i + nl == n || !gl_idch(b[i + nl]))) return 1;
        i++;
    }
    return 0;
}

static int gl_img_only_loads_sizes(const char* b, size_t n, const char* name,
                                   size_t decl_a, size_t decl_z) {
    size_t nl = strlen(name);
    for (size_t i = 0; i < n; ) {
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(b[i] == '*' && b[i + 1] == '/')) i++; i = i + 1 < n ? i + 2 : n; continue;
        }
        if (b[i] == '"') {
            char q = b[i++]; while (i < n && b[i] != q) { if (b[i] == '\\' && i + 1 < n) i++; i++; }
            if (i < n) i++; continue;
        }
        if (i + nl <= n && !memcmp(b + i, name, nl) &&
            (i == 0 || !gl_idch(b[i - 1])) && (i + nl == n || !gl_idch(b[i + nl]))) {
            if (i >= decl_a && i + nl <= decl_z) { i += nl; continue; }
            size_t k = i;
            while (k > 0 && s1d_ws(b[k - 1])) k--;
            if (k == 0 || b[k - 1] != '(') return 0;
            size_t fe = k - 1;
            while (fe > 0 && s1d_ws(b[fe - 1])) fe--;
            size_t fs = fe;
            while (fs > 0 && gl_idch(b[fs - 1])) fs--;
            size_t fl = fe - fs;
            int ok = (fl == 9 && !memcmp(b + fs, "imageLoad", 9)) ||
                     (fl == 13 && !memcmp(b + fs, "imageLoadFast", 13)) ||
                     (fl == 9 && !memcmp(b + fs, "imageSize", 9));
            if (!ok) return 0;
            i += nl;
            continue;
        }
        i++;
    }
    return 1;
}

static int gl_img_tex_unit_used(const char* b, size_t n, int unit) {
    for (size_t ls = 0; ls < n; ) {
        size_t le = ls; while (le < n && b[le] != '\n') le++;
        int has_txt = 0; size_t bind = (size_t)-1;
        for (size_t p = ls; p < le; ) {
            if (!gl_idch(b[p])) { p++; continue; }
            size_t q = gl_tok_end(b, le, p);
            size_t wl = q - p;
            if ((wl >= 7 && (!memcmp(b + p, "sampler", 7) || !memcmp(b + p, "isampler", 8) ||
                             !memcmp(b + p, "usampler", 8)))) has_txt = 1;
            if (wl == 7 && !memcmp(b + p, "binding", 7)) {
                size_t z = q; while (z < le && s1d_ws(b[z])) z++;
                if (z < le && b[z] == '=') {
                    z++; while (z < le && s1d_ws(b[z])) z++;
                    int v = 0, any = 0;
                    while (z < le && b[z] >= '0' && b[z] <= '9') { v = v * 10 + (b[z] - '0'); z++; any = 1; }
                    if (any) bind = (size_t)v;
                }
            }
            p = q;
        }
        if (has_txt && bind == (size_t)unit) return 1;
        ls = le < n ? le + 1 : le;
    }
    return 0;
}

/* Convert one eligible readonly image2D/2DArray/3D uniform to a sampler at a
 * free texture unit.  Returns a new translated source or NULL. */
static char* gl_convert_image_to_sampler(const char* b, size_t n, size_t* out_n) {
    size_t best_ls = 0, best_le = 0;
    char best_name[64] = "", best_imgtype[32] = "";
    int best_bind = 0, best_fallback = 0, have = 0;
    for (size_t ls = 0; ls < n; ) {
        size_t le = ls; while (le < n && b[le] != '\n') le++;
        size_t sem = ls; while (sem < le && b[sem] != ';') sem++;
        if (sem < le) {
            int has_uniform = 0, bind = -1, unsupported = 0;
            char imgtype[32] = "", name[64] = "";
            for (size_t p = ls; p <= sem; ) {
                if (p < sem && b[p] == '/' && p + 1 < sem && b[p + 1] == '/') break;
                if (b[p] == '/' && p + 1 < sem && b[p + 1] == '*') {
                    p += 2; while (p + 1 < sem && !(b[p] == '*' && b[p + 1] == '/')) p++; p = p + 1 < sem ? p + 2 : sem; continue;
                }
                if (p >= sem || !gl_idch(b[p])) { if (p < sem) p++; else break; continue; }
                size_t q = gl_tok_end(b, sem, p);
                size_t wl = q - p;
                if (wl == 7 && !memcmp(b + p, "uniform", 7)) has_uniform = 1;
                else if (wl == 7 && !memcmp(b + p, "binding", 7)) {
                    size_t z = q; while (z < sem && s1d_ws(b[z])) z++;
                    if (z < sem && b[z] == '=') {
                        z++; while (z < sem && s1d_ws(b[z])) z++;
                        int v = 0, any = 0;
                        while (z < sem && b[z] >= '0' && b[z] <= '9') { v = v * 10 + (b[z] - '0'); z++; any = 1; }
                        if (any) bind = v;
                    }
                } else if (!imgtype[0] && gl_is_image_type_tok(b + p, wl)) {
                    if (wl < sizeof imgtype) { memcpy(imgtype, b + p, wl); imgtype[wl] = 0; }
                    if (memmem(b + p, wl, "MS", 2) || memmem(b + p, wl, "Buffer", 6) ||
                        memmem(b + p, wl, "Rect", 4) || memmem(b + p, wl, "1D", 2))
                        unsupported = 1;
                    size_t z = q; while (z < sem && s1d_ws(b[z])) z++;
                    if (z < sem && gl_idch(b[z])) {
                        size_t ne = gl_tok_end(b, sem, z);
                        if (ne - z < sizeof name) { memcpy(name, b + z, ne - z); name[ne - z] = 0; }
                        z = ne; while (z < sem && s1d_ws(b[z])) z++;
                        if (z < sem && b[z] == '[') unsupported = 1;
                    }
                }
                p = q;
            }
            if (has_uniform && imgtype[0] && name[0] && !unsupported) {
                int readonly = 0;
                for (size_t p = ls; p + 8 <= sem; p++)
                    if (!memcmp(b + p, "readonly", 8) && (p == ls || !gl_idch(b[p - 1])) &&
                        (p + 8 == sem || !gl_idch(b[p + 8]))) { readonly = 1; break; }
                if (readonly && gl_img_only_loads_sizes(b, n, name, ls, sem + 1)) {
                    char alias[96]; snprintf(alias, sizeof alias, "%s_xs_w", name);
                    int fallback = gl_img_token_in(b, n, alias);
                    if (!have || (best_fallback && !fallback)) {
                        best_ls = ls; best_le = sem + 1;
                        best_bind = bind >= 0 ? bind : 0;
                        snprintf(best_name, sizeof best_name, "%s", name);
                        snprintf(best_imgtype, sizeof best_imgtype, "%s", imgtype);
                        best_fallback = fallback; have = 1;
                        if (!fallback) break;
                    }
                }
            }
        }
        ls = le < n ? le + 1 : le;
    }
    if (!have) return NULL;
    int mx = 0;
    RP(glGetIntegerv, F_geti)(0x8872, &mx);            /* MAX_TEXTURE_IMAGE_UNITS */
    if (mx <= 0) mx = 16;
    if (mx > 64) mx = 64;
    int unit = -1;
    for (int u = mx - 1; u >= 0; u--) {
        if (u >= 32 && u <= 47) continue;               /* reserved for vertex SSBO emulation (gl_ssbo.c) */
        if (!gl_img_tex_unit_used(b, n, u)) { unit = u; break; }
    }
    if (unit < 0) return NULL;
    char stype[32];
    unsigned stype_enum = gl_img_sampler_enum(best_imgtype, stype, sizeof stype);
    unsigned target = 0x0DE1;
    if (strstr(best_imgtype, "2DArray")) target = 0x8C1A;
    else if (strstr(best_imgtype, "3D")) target = 0x806F;
    else if (strstr(best_imgtype, "Cube")) target = 0x8513;
    /* Preserve indentation before the declaration. */
    size_t ins = best_ls;
    while (ins < best_le && (b[ins] == ' ' || b[ins] == '\t')) ins++;
    char decl[256];
    int dl = snprintf(decl, sizeof decl, "layout(binding = %d) uniform highp %s %s;", unit, stype, best_name);
    if (dl <= 0) return NULL;
    size_t cap = n + 1024;
    char* tmp = malloc(cap);
    if (!tmp) return NULL;
    size_t tn = 0;
    memcpy(tmp + tn, b, ins); tn += ins;
    memcpy(tmp + tn, decl, (size_t)dl); tn += (size_t)dl;
    memcpy(tmp + tn, b + best_le, n - best_le); tn += n - best_le;
    tmp[tn] = 0;
    gl_img_decl* rec = gl_img_decl_get(best_name);
    if (rec) {
        rec->def_unit = best_bind;
        rec->converted = 1;
        rec->sampler_unit = unit;
        rec->sampler_target = target;
        rec->sampler_type = stype_enum;
    }
    char* out = malloc(tn * 2 + 1024);
    if (!out) { free(tmp); return NULL; }
    size_t o = 0;
    int changed = 0;
    for (size_t p = 0; p < tn; ) {
        if (tmp[p] == '/' && p + 1 < tn && tmp[p + 1] == '/') {
            size_t q = p; while (q < tn && tmp[q] != '\n') q++;
            memcpy(out + o, tmp + p, q - p); o += q - p; p = q; continue;
        }
        if (tmp[p] == '/' && p + 1 < tn && tmp[p + 1] == '*') {
            size_t q = p + 2; while (q + 1 < tn && !(tmp[q] == '*' && tmp[q + 1] == '/')) q++;
            q = q + 1 < tn ? q + 2 : tn;
            memcpy(out + o, tmp + p, q - p); o += q - p; p = q; continue;
        }
        if (tmp[p] == '"') {
            size_t q = p + 1; while (q < tn && tmp[q] != '"') { if (tmp[q] == '\\' && q + 1 < tn) q++; q++; }
            if (q < tn) q++;
            memcpy(out + o, tmp + p, q - p); o += q - p; p = q; continue;
        }
        if (gl_idch(tmp[p])) {
            size_t q = p; while (q < tn && gl_idch(tmp[q])) q++;
            size_t tl = q - p;
            int is_load = (tl == 13 && !memcmp(tmp + p, "imageLoadFast", 13)) ||
                          (tl == 9 && !memcmp(tmp + p, "imageLoad", 9));
            int is_size = (tl == 9 && !memcmp(tmp + p, "imageSize", 9));
            if (is_load || is_size) {
                size_t op = q; while (op < tn && s1d_ws(tmp[op])) op++;
                if (op < tn && tmp[op] == '(') {
                    int depth = 0; size_t cl = op;
                    for (; cl < tn; cl++) {
                        if (tmp[cl] == '(') depth++;
                        else if (tmp[cl] == ')' && --depth == 0) break;
                    }
                    if (cl < tn) {
                        size_t a = op + 1; while (a < cl && s1d_ws(tmp[a])) a++;
                        size_t an = a; while (an < cl && gl_idch(tmp[an])) an++;
                        char first[64]; size_t fl = an - a;
                        if (fl < sizeof first) {
                            memcpy(first, tmp + a, fl); first[fl] = 0;
                            if (!strcmp(first, best_name)) {
                                const char* repl = is_load ? "texelFetch" : "textureSize";
                                size_t rl = strlen(repl);
                                memcpy(out + o, repl, rl); o += rl;
                                memcpy(out + o, tmp + op, cl - op); o += cl - op;
                                memcpy(out + o, ", 0)", 4); o += 4;
                                changed = 1;
                                p = cl + 1;
                                continue;
                            }
                        }
                    }
                }
            }
            memcpy(out + o, tmp + p, tl); o += tl; p = q; continue;
        }
        out[o++] = tmp[p++];
    }
    free(tmp);
    if (!changed) { free(out); return NULL; }
    out[o] = 0;
    *out_n = o;
    return out;
}

static int gl_macro_head(const char* b, size_t n, size_t pos, size_t line_end,
                         size_t* name_a, size_t* name_z, size_t* body) {
    size_t i = pos;
    while (i < line_end && s1d_ws(b[i])) i++;
    if (i >= line_end || b[i] != '#') return 0;
    i++;
    while (i < line_end && s1d_ws(b[i])) i++;
    if (i + 6 > line_end || memcmp(b + i, "define", 6)) return 0;
    i += 6;
    if (i < line_end && !s1d_ws(b[i])) return 0;
    while (i < line_end && s1d_ws(b[i])) i++;
    if (i >= line_end || !gl_idch(b[i])) return 0;
    size_t a = i;
    while (i < line_end && gl_idch(b[i])) i++;
    if (i < line_end && b[i] == '(') return 0;      /* function-like macro */
    if (name_a) *name_a = a;
    if (name_z) *name_z = i;
    while (i < line_end && (b[i] == ' ' || b[i] == '\t')) i++;
    if (body) *body = i;
    return 1;
}

static char* gl_fix_float_macros(const char* b, size_t n, size_t* out_n) {
    char imac[256][48];
    int nim = 0;
    for (size_t ls = 0; ls < n; ) {
        size_t le = ls;
        while (le < n && b[le] != '\n') le++;
        size_t na = 0, nz = 0, body = 0;
        if (gl_macro_head(b, n, ls, le, &na, &nz, &body) && nz - na < 48) {
            size_t i = body;
            if (i < le && b[i] == '-') i++;
            if (i < le && b[i] == '0' && i + 1 < le && (b[i+1] == 'x' || b[i+1] == 'X')) {
                i += 2;
                while (i < le && ((b[i] >= '0' && b[i] <= '9') || (b[i] >= 'a' && b[i] <= 'f') || (b[i] >= 'A' && b[i] <= 'F'))) i++;
            } else while (i < le && b[i] >= '0' && b[i] <= '9') i++;
            while (i < le && (b[i] == 'u' || b[i] == 'U' || b[i] == 'l' || b[i] == 'L')) i++;
            while (i < le && (b[i] == ' ' || b[i] == '\t' || b[i] == '\r')) i++;
            if (i > body && (i == le || (b[i] == '/' && i + 1 < le && (b[i+1] == '/' || b[i+1] == '*')))) {
                if (nim < 256) {
                    size_t nl = nz - na;
                    memcpy(imac[nim], b + na, nl);
                    imac[nim++][nl] = 0;
                }
            }
        }
        ls = le < n ? le + 1 : le;
    }
    size_t cap = n * 2 + 8192;
    char* out = malloc(cap);
    if (!out) { *out_n = n; return NULL; }
    size_t on = 0;
    for (size_t ls = 0; ls < n; ) {
        size_t le = ls;
        while (le < n && b[le] != '\n') le++;
        size_t na = 0, nz = 0, body = 0;
        int is_head = gl_macro_head(b, n, ls, le, &na, &nz, &body);
        int has_float = 0;
        if (is_head) {
            for (size_t k = body; k < le; k++) {
                if (b[k] == '/' && k + 1 < le && (b[k+1] == '/' || b[k+1] == '*')) {
                    while (k < le && b[k] != '\n') k++;
                    break;
                }
                if (b[k] == '.' && ((k > body && b[k-1] >= '0' && b[k-1] <= '9') ||
                                    (k + 1 < le && b[k+1] >= '0' && b[k+1] <= '9'))) { has_float = 1; break; }
            }
        }
        if (is_head && has_float && nim) {
            if (on + (body - ls) + 64 >= cap) { cap = (on + (body - ls) + 64) * 2; out = realloc(out, cap); }
            memcpy(out + on, b + ls, body - ls); on += body - ls;
            size_t i = body;
            while (i < le) {
                if (gl_idch(b[i])) {
                    size_t j = i;
                    while (j < le && gl_idch(b[j])) j++;
                    size_t tl = j - i;
                    const char* hit = NULL;
                    for (int m = 0; m < nim; m++)
                        if (strlen(imac[m]) == tl && !memcmp(b + i, imac[m], tl)) { hit = imac[m]; break; }
                    if (hit) {
                        if (on + 7 + tl + (le - j) >= cap) { cap = (on + 7 + tl + (le - j)) * 2 + 64; out = realloc(out, cap); }
                        memcpy(out + on, "float(", 6); on += 6;
                        memcpy(out + on, hit, tl); on += tl;
                        out[on++] = ')';
                    } else {
                        if (on + tl + (le - j) + 8 >= cap) { cap = (on + tl + (le - j) + 8) * 2; out = realloc(out, cap); }
                        memcpy(out + on, b + i, tl); on += tl;
                    }
                    i = j;
                } else {
                    if (on + (le - i) + 8 >= cap) { cap = (on + (le - i) + 8) * 2; out = realloc(out, cap); }
                    out[on++] = b[i++];
                }
            }
            if (le < n) { if (on + 2 >= cap) { cap *= 2; out = realloc(out, cap); } out[on++] = '\n'; }
            ls = le < n ? le + 1 : le;
        } else {
            size_t len = le - ls + (le < n ? 1 : 0);
            if (on + len + 8 >= cap) { cap = (on + len + 8) * 2; out = realloc(out, cap); }
            memcpy(out + on, b + ls, len); on += len;
            ls = le < n ? le + 1 : le;
        }
    }
    out[on] = 0;
    *out_n = on;
    return out;
}

/* Strip image uniform declarations from vertex shaders: Mali reports
 * GL_MAX_VERTEX_IMAGE_UNIFORMS = 0. EEVEE common headers declare images for
 * all stages even when the vertex stage never accesses them. */
static int gl_is_vertex_source(const char* s) {
    for (const char* p = s; p && *p; ) {
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "#define", 7)) {
            q += 7;
            while (*q == ' ' || *q == '\t') q++;
            if (!strncmp(q, "GPU_VERTEX_SHADER", 17) && !gl_idch(q[17])) return 1;
        }
        const char* e = strchr(p, '\n');
        p = e ? e + 1 : NULL;
    }
    return 0;
}

static size_t gl_strip_image_decls(char* b, size_t n) {
    for (size_t i = 0; i < n; ) {
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        size_t tl = j - i;
        if (!gl_is_image_type_tok(b + i, tl)) { i = j; continue; }
        size_t st = i;
        while (st > 0 && b[st - 1] != ';' && b[st - 1] != '{' && b[st - 1] != '}' &&
               b[st - 1] != '\n') st--;
        size_t en = j;
        while (en < n && b[en] != ';' && b[en] != '{' && b[en] != '}') en++;
        if (en >= n || b[en] != ';') { i = j; continue; }
        en++;
        if (!gl_has_word_range(b, st, i, "layout") &&
            !gl_has_word_range(b, st, i, "uniform")) { i = j; continue; }
        for (size_t k = st; k < en; k++)
            if (b[k] != '\n' && b[k] != '\r') b[k] = ' ';
        i = en;
    }
    return n;
}

static char* gl_expand_paste(const char* src);
static char* ts_wrap(char* s);

/* ES3 compilers reject the ES2 idiom "#if GL_OES_standard_derivatives" and
 * an extension directive after precision statements. Derivatives are core in
 * ES3, so neutralize the macro and drop its extension directive. */
static char* glsl_es3_fix(const char* src) {
    size_t n = strlen(src);
    char* out = malloc(n * 2 + 64);
    if (!out) return NULL;
    char* o = out;
    for (const char* p = src; *p; ) {
        const char* e = strchr(p, '\n');
        size_t L = e ? (size_t)(e - p) + 1 : strlen(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (strncmp(q, "#extension", 10) && !strstr(p, "GL_OES_standard_derivatives")) {
            memcpy(o, p, L); o += L; p += L; continue;
        }
        if (!strncmp(q, "#extension", 10) && strstr(p, "GL_OES_standard_derivatives")) {
            p += L; continue;                       /* drop the directive */
        }
        for (size_t i = 0; i < L; i++) {
            static const char tok[] = "defined(GL_OES_standard_derivatives)";
            static const char name[] = "GL_OES_standard_derivatives";
            if (i + sizeof tok - 1 <= L && !memcmp(p + i, tok, sizeof tok - 1)) {
                *o++ = '0'; i += sizeof tok - 2;
            } else if (i + sizeof name - 1 <= L && !memcmp(p + i, name, sizeof name - 1)) {
                *o++ = '0'; i += sizeof name - 2;
            } else *o++ = p[i];
        }
        p += L;
    }
    *o = 0;
    return out;
}

static char* gl_fix_array_initializers(const char* b, size_t n, size_t* out_n);

/* Desktop GLSL allows implicitly sized local/global arrays whose size is
 * inferred from the indices written by the shader.  GLSL ES requires every
 * array declaration to have an explicit size, so infer the largest used
 * constant index and fill in the bound.  Shader storage block members are
 * left alone because xs_rewrite() handles runtime-sized SSBO arrays. */
static int ua_is_word_before(const char* b, size_t n, size_t pos, const char* w) {
    size_t wl = strlen(w);
    if (pos >= wl && !memcmp(b + pos - wl, w, wl) &&
        (pos == wl || !gl_idch(b[pos - wl - 1]))) return 1;
    (void)n;
    return 0;
}

static int ua_in_buffer_block(const char* b, size_t pos) {
    size_t p = pos;
    int depth = 0;
    while (p > 0) {
        p--;
        if (b[p] == '}') depth++;
        else if (b[p] == '{') {
            if (depth == 0) {
                /* header of this brace: search back to previous ; { } for "buffer" */
                size_t st = p;
                while (st > 0 && b[st-1] != ';' && b[st-1] != '{' && b[st-1] != '}') st--;
                for (size_t k = st; k + 6 <= p; k++) {
                    if (!memcmp(b + k, "buffer", 6) &&
                        (k == st || !gl_idch(b[k-1])) &&
                        (k + 6 >= p || !gl_idch(b[k+6]))) return 1;
                }
                return 0;
            }
            depth--;
        }
    }
    return 0;
}

static int ua_max_index(const char* b, size_t n, const char* name) {
    size_t nl = strlen(name);
    int mx = -1;
    for (size_t i = 0; i < n; ) {
        if (b[i] == '/' && i + 1 < n && b[i+1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '*') { i += 2; while (i + 1 < n && !(b[i]=='*' && b[i+1]=='/')) i++; i = i + 1 < n ? i + 2 : n; continue; }
        if (b[i] == '"' || b[i] == '\'') { char q = b[i++]; while (i < n && b[i] != q) { if (b[i]=='\\' && i+1 < n) i++; i++; } if (i < n) i++; continue; }
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        if (j - i == nl && !memcmp(b + i, name, nl)) {
            size_t q = j;
            while (q < n && (b[q] == ' ' || b[q] == '\t' || b[q] == '\n' || b[q] == '\r')) q++;
            if (q < n && b[q] == '[') {
                q++;
                while (q < n && (b[q] == ' ' || b[q] == '\t')) q++;
                if (q < n && b[q] >= '0' && b[q] <= '9') {
                    long v = 0;
                    while (q < n && b[q] >= '0' && b[q] <= '9') { if (v < 1000000) v = v * 10 + (b[q] - '0'); q++; }
                    while (q < n && (b[q] == ' ' || b[q] == '\t')) q++;
                    if (q < n && b[q] == ']' && v > mx) mx = (int)v;
                }
            }
        }
        i = j;
    }
    return mx;
}

static char* gl_fix_unsized_arrays(const char* b, size_t n, size_t* out_n) {
    typedef struct { size_t pos, end; char rep[24]; int len; } ua_edit;
    typedef struct { char name[64]; int size; } ua_name;
    ua_edit ed[128];
    ua_name names[32];
    int ne = 0, nnames = 0, paren = 0;
    for (size_t i = 0; i < n; ) {
        if (i == 0 || b[i-1] == '\n') {
            size_t q = i;
            while (q < n && (b[q] == ' ' || b[q] == '\t')) q++;
            if (q < n && b[q] == '#') { while (i < n && b[i] != '\n') i++; continue; }
        }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '*') { i += 2; while (i + 1 < n && !(b[i]=='*' && b[i+1]=='/')) i++; i = i + 1 < n ? i + 2 : n; continue; }
        if (b[i] == '"' || b[i] == '\'') { char q = b[i++]; while (i < n && b[i] != q) { if (b[i]=='\\' && i+1 < n) i++; i++; } if (i < n) i++; continue; }
        if (b[i] == '(') { paren++; i++; continue; }
        if (b[i] == ')') { if (paren) paren--; i++; continue; }
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        if (paren == 0) {
            size_t q = j;
            while (q < n && (b[q] == ' ' || b[q] == '\t')) q++;
            if (q < n && b[q] == '[') {
                size_t r = q + 1;
                while (r < n && (b[r] == ' ' || b[r] == '\t')) r++;
                if (r < n && b[r] == ']' && !ua_in_buffer_block(b, i)) {
                    size_t nx = r + 1;
                    while (nx < n && (b[nx] == ' ' || b[nx] == '\t' || b[nx] == '\n')) nx++;
                    if (nx < n && b[nx] == '(') { i = j; continue; } /* array constructor, not unsized array */
                    char name[64];
                    size_t nl = j - i;
                    if (nl < sizeof name) {
                        memcpy(name, b + i, nl); name[nl] = 0;
                        int mx = ua_max_index(b, n, name);
                        int size = mx >= 0 ? mx + 1 : 1;
                        if (ne < 128) {
                            ua_edit* e = &ed[ne++];
                            e->pos = q; e->end = r + 1;
                            e->len = snprintf(e->rep, sizeof e->rep, "[%d]", size);
                        }
                        if (nnames < 32) {
                            memcpy(names[nnames].name, name, nl + 1);
                            names[nnames].size = size;
                            nnames++;
                        }
                    }
                }
            }
        }
        i = j;
    }
    if (!ne) { *out_n = n; return NULL; }
    /* Array .length() on a now-fixed unsized array is a known constant. */
    for (int ni = 0; ni < nnames; ni++) {
        size_t nl = strlen(names[ni].name);
        for (size_t i = 0; i + nl < n; ) {
            if (i == 0 || b[i-1] == '\n') {
                size_t q = i;
                while (q < n && (b[q] == ' ' || b[q] == '\t')) q++;
                if (q < n && b[q] == '#') { while (i < n && b[i] != '\n') i++; continue; }
            }
            if (b[i] == '/' && i + 1 < n && b[i+1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
            if (b[i] == '/' && i + 1 < n && b[i+1] == '*') { i += 2; while (i + 1 < n && !(b[i]=='*' && b[i+1]=='/')) i++; i = i + 1 < n ? i + 2 : n; continue; }
            if (!gl_idch(b[i])) { i++; continue; }
            size_t j = i;
            while (j < n && gl_idch(b[j])) j++;
            if (j - i == nl && !memcmp(b + i, names[ni].name, nl) &&
                (i == 0 || !gl_idch(b[i-1]))) {
                size_t q = j;
                while (q < n && (b[q]==' '||b[q]=='\t')) q++;
                if (q < n && b[q] == '.') {
                    q++;
                    while (q < n && (b[q]==' '||b[q]=='\t')) q++;
                    if (q + 6 <= n && !memcmp(b + q, "length", 6) &&
                        (q + 6 == n || !gl_idch(b[q+6]))) {
                        size_t r = q + 6;
                        while (r < n && (b[r]==' '||b[r]=='\t')) r++;
                        if (r < n && b[r] == '(') {
                            r++;
                            while (r < n && (b[r]==' '||b[r]=='\t')) r++;
                            if (r < n && b[r] == ')') {
                                r++;
                                if (ne < 128) {
                                    ua_edit* e = &ed[ne++];
                                    e->pos = i; e->end = r;
                                    e->len = snprintf(e->rep, sizeof e->rep, "%d", names[ni].size);
                                }
                                i = r;
                                continue;
                            }
                        }
                    }
                }
            }
            i = j;
        }
    }
    for (int a = 1; a < ne; a++) {
        ua_edit t = ed[a];
        int c = a - 1;
        while (c >= 0 && ed[c].pos > t.pos) { ed[c + 1] = ed[c]; c--; }
        ed[c + 1] = t;
    }
    size_t cap = n + (size_t)ne * 16 + 64;
    char* out = malloc(cap);
    if (!out) { *out_n = n; return NULL; }
    size_t on = 0, pos = 0;
    for (int k = 0; k < ne; k++) {
        if (ed[k].pos < pos || ed[k].end > n) continue;
        memcpy(out + on, b + pos, ed[k].pos - pos); on += ed[k].pos - pos;
        memcpy(out + on, ed[k].rep, (size_t)ed[k].len); on += (size_t)ed[k].len;
        pos = ed[k].end;
    }
    memcpy(out + on, b + pos, n - pos); on += n - pos;
    out[on] = 0;
    *out_n = on;
    return out;
}

/* GL_ARB_shader_atomic_counter_ops adds extra operations on atomic counters;
 * GLES only has atomicCounterIncrement/Decrement.  Rewrite atomic counter
 * declarations into an SSBO block and lower all counter operations to SSBO
 * atomics when a shader uses the ARB operations. */
static int ac_has_word(const char* b, size_t n, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= n; i++)
        if (!memcmp(b + i, w, wl) && (i == 0 || !gl_idch(b[i-1])) &&
            (i + wl == n || !gl_idch(b[i+wl]))) return 1;
    return 0;
}

static char* gl_rewrite_atomic_counters(const char* b, size_t n, size_t* out_n) {
    static const char* const arb_ops[] = {
        "atomicCounterAddARB", "atomicCounterSubtractARB", "atomicCounterMinARB",
        "atomicCounterMaxARB", "atomicCounterAndARB", "atomicCounterOrARB",
        "atomicCounterXorARB", "atomicCounterExchangeARB", "atomicCounterCompSwapARB"
    };
    int has_arb = 0;
    for (unsigned i = 0; i < sizeof arb_ops / sizeof arb_ops[0]; i++)
        if (ac_has_word(b, n, arb_ops[i])) { has_arb = 1; break; }
    if (!has_arb) { *out_n = n; return NULL; }

    typedef struct { int bind; char field[96]; size_t st, en; int first; } ac_decl;
    ac_decl d[64];
    int nd = 0;
    for (size_t i = 0; i < n; ) {
        if (i == 0 || b[i-1] == '\n') {
            size_t q0 = i;
            while (q0 < n && (b[q0] == ' ' || b[q0] == '\t')) q0++;
            if (q0 < n && b[q0] == '#') { while (i < n && b[i] != '\n') i++; continue; }
        }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '*') { i += 2; while (i + 1 < n && !(b[i]=='*' && b[i+1]=='/')) i++; i = i + 1 < n ? i + 2 : n; continue; }
        if (!gl_idch(b[i])) { i++; continue; }
        size_t j = i;
        while (j < n && gl_idch(b[j])) j++;
        if (j - i != 11 || memcmp(b + i, "atomic_uint", 11)) { i = j; continue; }
        if (i > 0 && gl_idch(b[i-1])) { i = j; continue; }
        size_t st = i;
        while (st > 0 && b[st-1] != ';' && b[st-1] != '{' && b[st-1] != '}') st--;
        size_t en = j;
        while (en < n && b[en] != ';' && b[en] != '{' && b[en] != '}') en++;
        if (en >= n || b[en] != ';') { i = j; continue; }
        en++;
        if (!gl_has_word_range(b, st, i, "uniform")) { i = en; continue; }
        int bind = 0;
        for (size_t p = st; p + 6 < i; p++) {
            if (!memcmp(b + p, "binding", 7) && (p == st || !gl_idch(b[p-1])) && !gl_idch(b[p+7])) {
                size_t z = p + 7;
                while (z < i && (b[z] == ' ' || b[z] == '\t')) z++;
                if (z < i && b[z] == '=') {
                    z++;
                    while (z < i && (b[z] == ' ' || b[z] == '\t' || b[z] == '\n')) z++;
                    int v = 0;
                    while (z < i && b[z] >= '0' && b[z] <= '9') { v = v * 10 + (b[z] - '0'); z++; }
                    bind = v;
                }
                break;
            }
        }
        size_t q = j;
        while (q < en && (b[q] == ' ' || b[q] == '\t' || b[q] == '\n')) q++;
        size_t ns = q;
        while (q < en && gl_idch(b[q])) q++;
        size_t nl = q - ns;
        if (!nl || nl >= 48) { i = en; continue; }
        char nm[48]; memcpy(nm, b + ns, nl); nm[nl] = 0;
        int arrsz = 0;
        size_t z = q;
        while (z < en && (b[z] == ' ' || b[z] == '\t')) z++;
        if (z < en && b[z] == '[') {
            z++;
            while (z < en && (b[z] == ' ' || b[z] == '\t')) z++;
            int v = 0;
            while (z < en && b[z] >= '0' && b[z] <= '9') { v = v * 10 + (b[z] - '0'); z++; }
            if (v > 0) arrsz = v;
        }
        if (nd < 64) {
            ac_decl* e = &d[nd++];
            e->bind = bind; e->st = st; e->en = en; e->first = 0;
            if (arrsz > 0) snprintf(e->field, sizeof e->field, "    uint %s[%d];\n", nm, arrsz);
            else           snprintf(e->field, sizeof e->field, "    uint %s;\n", nm);
        }
        i = en;
    }
    if (!nd) { *out_n = n; return NULL; }
    for (int i = 0; i < nd; i++) {
        d[i].first = 1;
        for (int k = 0; k < i; k++)
            if (d[k].bind == d[i].bind) { d[i].first = 0; break; }
    }
    const char* macros =
        "#define atomicCounterIncrement(a) atomicAdd((a), 1u)\n"
        "#define atomicCounterDecrement(a) (atomicAdd((a), 0xFFFFFFFFu) - 1u)\n"
        "#define atomicCounterAddARB(a,b) atomicAdd((a), (b))\n"
        "#define atomicCounterSubtractARB(a,b) atomicAdd((a), (0u - (b)))\n"
        "#define atomicCounterMinARB(a,b) atomicMin((a), (b))\n"
        "#define atomicCounterMaxARB(a,b) atomicMax((a), (b))\n"
        "#define atomicCounterAndARB(a,b) atomicAnd((a), (b))\n"
        "#define atomicCounterOrARB(a,b) atomicOr((a), (b))\n"
        "#define atomicCounterXorARB(a,b) atomicXor((a), (b))\n"
        "#define atomicCounterExchangeARB(a,b) atomicExchange((a), (b))\n"
        "#define atomicCounterCompSwapARB(a,b,c) atomicCompSwap((a), (b), (c))\n";
    size_t cap = n * 2 + (size_t)nd * 512 + 4096;
    char* out = malloc(cap);
    if (!out) { *out_n = n; return NULL; }
    size_t on = 0;
    memcpy(out + on, macros, strlen(macros)); on += strlen(macros);
    size_t pos = 0;
    for (int i = 0; i < nd; i++) {
        if (d[i].st < pos) continue;
        memcpy(out + on, b + pos, d[i].st - pos); on += d[i].st - pos;
        if (d[i].first) {
            int phys = 54 + (d[i].bind & 15);
            on += (size_t)snprintf(out + on, cap - on,
                "layout(std430, binding = %d) buffer xl_ac_%d {\n", phys, d[i].bind & 15);
            for (int k = i; k < nd; k++) {
                if (d[k].bind != d[i].bind) continue;
                size_t fl = strlen(d[k].field);
                memcpy(out + on, d[k].field, fl); on += fl;
            }
            on += (size_t)snprintf(out + on, cap - on, "};\n");
        }
        pos = d[i].en;
    }
    memcpy(out + on, b + pos, n - pos); on += n - pos;
    out[on] = 0;
    *out_n = on;
    return out;
}

static char* glsl_try_spirv_path(const char* src);

/* Geometry shaders produced by Blender write gl_ViewportIndex per vertex before
 * EmitVertex().  Mali ES has a single viewport, so turn that write into a filter
 * checked against xs_vp_mask; the draw layer replays the draw once per unique
 * viewport with the matching mask bit set. */
static int xs_vp_is_decl(const char* src, size_t i) {
    size_t q = i;
    while (q > 0 && s1d_ws(src[q-1])) q--;
    size_t e = q;
    while (q > 0 && gl_idch(src[q-1])) q--;
    size_t l = e - q;
    if (l == 3 && !memcmp(src + q, "int", 3)) return 1;
    if (l == 4 && (!memcmp(src + q, "uint", 4) || !memcmp(src + q, "bool", 4))) return 1;
    if (l == 5 && !memcmp(src + q, "float", 5)) return 1;
    return 0;
}
static int xs_vp_asgn_end(const char* src, size_t n, size_t i) {
    if (i + 16 >= n || memcmp(src + i, "xs_ViewportIndex", 16) ||
        (i && gl_idch(src[i-1])) || gl_idch(src[i+16])) return 0;
    if (xs_vp_is_decl(src, i)) return 0;
    size_t j = i + 16;
    while (j < n && s1d_ws(src[j])) j++;
    if (j >= n || src[j] != '=' || (j + 1 < n && src[j+1] == '=')) return 0;
    size_t k = j + 1;
    while (k < n && src[k] != ';') k++;
    return k < n ? (int)k : 0;
}
static char* xs_vp_filter_source(const char* src) {
    static const char chk[] =
        " if(xs_ViewportIndex<0||xs_ViewportIndex>=16||"
        "((xs_vp_mask>>uint(xs_ViewportIndex))&1u)==0u)return;";
    size_t n = strlen(src), add = 0, cnt = 0;
    for (size_t i = 0; i + 16 < n; i++) {
        int e = xs_vp_asgn_end(src, n, i);
        if (e > 0) { cnt++; i = (size_t)e; }
    }
    if (!cnt || n > (1u << 27)) return NULL;
    add = cnt * (sizeof chk - 1);
    char* out = malloc(n + add + 1);
    if (!out) return NULL;
    size_t on = 0;
    for (size_t i = 0; i < n; ) {
        int e = xs_vp_asgn_end(src, n, i);
        if (e > 0) {
            memcpy(out + on, src + i, (size_t)e - i + 1);
            on += (size_t)e - i + 1;
            memcpy(out + on, chk, sizeof chk - 1);
            on += sizeof chk - 1;
            i = (size_t)e + 1;
            continue;
        }
        out[on++] = src[i++];
    }
    out[on] = 0;
    return out;
}

static char* glsl_to_es(const char* src) {
    static int said; if (!said && gl_emul_debug_enabled()) { said = 1; fprintf(stderr, "[glsl] build: dsb-vertex-fix\n"); }
    gl_last_vpi = 0;
    const char* v = strstr(src, "#version");
    const char* start = src;
    int ver = 110;
    if (v) {
        const char* eol = strchr(v, '\n');
        if (!eol) return NULL;
        ver = atoi(v + 8);
        if (gl_has(v, (size_t)(eol - v), " es")) return ver >= 300 ? glsl_es3_fix(src) : NULL;
        if (ver == 100) return NULL;
        start = eol + 1;
    }
    int legacy = ver < 130;
    int is_gs = strstr(start, "GPU_GEOMETRY_SHADER") != NULL;
    if (!legacy) {
        char* spvout = glsl_try_spirv_path(src);
        if (spvout) return spvout;
    }
    int has1d = 0, has2r = 0, has1a = 0, cd = 0;
    int leg1d = 0;
    char dn0[48] = {0}, dn1[48] = {0};
    int dsb = 0;
    int cc = 0;
    int has_bi = 0, has_bv = 0, has_di = 0;
    int has_fc = 0;
    int has_vpi = 0;
    size_t blen = strlen(start);
    char* hdr  = malloc(blen + 64);
    char* body = malloc(blen * 4 + 4096);
    char* out  = malloc(blen * 4 + 16384);
    if (!hdr || !body || !out) { free(hdr); free(body); free(out); return NULL; }

    size_t hn = 0, bn = 0;
    int cdepth = 0;

    for (const char* p = start; *p; ) {
        const char* e = strchr(p, '\n');
        size_t L = e ? (size_t)(e - p) + 1 : strlen(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;

        if (*q == '#') {
            const char* d = q + 1;
            while (*d == ' ' || *d == '\t') d++;
            if (!strncmp(d, "if", 2)) cdepth++;
            else if (!strncmp(d, "endif", 5) && cdepth) cdepth--;
        }

        if (!strncmp(q, "#extension", 10)) {
            if (!gl_has(p, L, "GL_ARB_")) {
                memcpy(hdr + hn, p, L);
                if (cdepth)
                    for (size_t z = 0; z + 7 <= L; z++)
                        if (!memcmp(hdr + hn + z, "require", 7)) { memcpy(hdr + hn + z, "enable ", 7); break; }
                hn += L;
            }
        } else if (!strncmp(q, "#line", 5) && (q[5] == ' ' || q[5] == '\t' || q[5] == '\r' || q[5] == '\n')) {
            /* Application preprocessor (#moj_import) emits #line <n> <src>
             * resets. Drop them so our single body line numbering and litfix's
             * error-line mapping stay consistent. */
        } else if (!strncmp(q, "#error", 6) && (q[6] == ' ' || q[6] == '\t' || q[6] == '\r' || q[6] == '\n')) {
            /* Mali's ESSL preprocessor still lexes quoted #error messages in
             * inactive #else branches (Sodium's chunk_vertex.glsl has
             * `#error "Vertex compression must be enabled"`), rejecting '"'.
             * Keep the directive but turn quotes into spaces. */
            size_t o = bn;
            memcpy(body + bn, p, L);
            for (size_t z = 0; z < L; z++)
                if (body[o + z] == '"') body[o + z] = ' ';
            bn += L;
        } else { memcpy(body + bn, p, L); bn += L; }
        p += L;
    }
    body[bn] = 0;
    if (legacy) {
        gl_blank_word(body, bn, "centroid");
        if (gl_word(body, bn, "sampler1D")) {
            gl_rep_word(body, bn, "sampler1D", "sampler2D");
            gl_rep_word(body, bn, "texture1D", "u1d_tex_1");
            leg1d = 1;
        }
    }
    else {
        gl_blank_word(body, bn, "noperspective");
        gl_blank_word(body, bn, "smooth");
        gl_rep_word(body, bn, "texture2D",     "texture  ");
        gl_rep_word(body, bn, "texture3D",     "texture  ");
        gl_rep_word(body, bn, "textureCube",   "texture    ");
        gl_rep_word(body, bn, "texture2DLod",  "textureLod  ");
        gl_rep_word(body, bn, "texture2DProj", "textureProj  ");
        { char* w = ts_wrap(body); if (w != body) { free(body); body = w; bn = strlen(w); } }
        gl_strip_depth_layout(body, bn);
        bn = gl_strip_offset_layout(body, bn);
        {
            size_t vn = 0;
            char* vb = gv_virtualize_compute(body, bn, &vn);
            if (vb) { free(body); body = vb; bn = vn; }
        }
        {
            size_t ifn = 0;
            char* ifb = gl_fix_image_format_tokens(body, bn, &ifn);
            if (ifb) { free(body); body = ifb; bn = ifn; }
        }
        {
            size_t dfn = 0;
            char* df = gl_add_default_image_formats(body, bn, &dfn);
            if (df) { free(body); body = df; bn = dfn; }
        }
        {
            size_t fmn = 0;
            char* fm = gl_fix_image_memory(body, bn, &fmn);
            if (fm) { free(body); body = fm; bn = fmn; }
            {
                gl_record_image_decls(body, bn);
                int maximg = gl_max_image_uniforms_for(start);
                for (int pass = 0; pass < 32; pass++) {
                    int icnt = gl_count_image_uniforms(body, bn);
                    if (icnt <= maximg) break;
                    size_t cvn = 0;
                    char* cv = gl_convert_image_to_sampler(body, bn, &cvn);
                    if (!cv) break;
                    if (gl_emul_debug_enabled())
                        fprintf(stderr, "[img-limit] images=%d -> lowered readonly image to sampler\n", icnt);
                    free(body);
                    body = cv;
                    bn = cvn;
                    gl_record_image_decls(body, bn);
                }
            }
            size_t mmn = 0;
            char* mm = gl_fix_float_macros(body, bn, &mmn);
            if (mm) { free(body); body = mm; bn = mmn; }
            if (gl_is_vertex_source(start)) {
                bn = gl_strip_image_decls(body, bn);
            } else {
                size_t ibn = 0;
                char* ib = gl_assign_image_bindings(body, bn, &ibn);
                if (ib) { free(body); body = ib; bn = ibn; }
            }
            {
                size_t ain = 0;
                char* ai = gl_fix_array_initializers(body, bn, &ain);
                if (ai) { free(body); body = ai; bn = ain; }
            }
            {
                size_t uan = 0;
                char* ua = gl_fix_unsized_arrays(body, bn, &uan);
                if (ua) { free(body); body = ua; bn = uan; }
            }
            {
                size_t acn = 0;
                char* ac = gl_rewrite_atomic_counters(body, bn, &acn);
                if (ac) { free(body); body = ac; bn = acn; }
            }
        }
        if (gl_word(body, bn, "gl_Position")) {
            body[bn] = 0;
            char* pe = gl_expand_paste(body);
            if (pe) { free(body); body = pe; bn = strlen(pe); }
            char* r = xs_rewrite(body);
            if (r) {
                free(body); body = r; bn = strlen(r);
                char* f16 = xs_fix_low16_mask(body);
                if (f16) { free(body); body = f16; bn = strlen(f16); }
                if (bn > blen) {
                    blen = bn;
                    char* o2 = realloc(out, blen * 2 + 8192);
                    if (!o2) { free(hdr); free(body); free(out); return NULL; }
                    out = o2;
                }
            }
        }
        if (gl_is_vertex_source(start)) bn = gl_strip_ssbo_vertex(body, bn);
        has1d = s1d_apply(body, bn);

        /* filter TEXTURE_RECT activation */
        int rect_active = !strstr(start, "WR_FEATURE_TEXTURE_RECT") ||
                          strstr(start, "#define WR_FEATURE_TEXTURE_RECT");
        has2r = sx_apply(body, bn, sx_t2r, 3, sx_f2r, rect_active ? 3 : 0);

        has1a = sx_apply(body, bn, sx_t1a, 3, sx_f1a, 4);
        cd = cd_apply(body, bn);
        if (!cd && !strstr(start, "#define WR_FRAGMENT_SHADER") &&
            !gl_word(body, bn, "fragColor") &&
            gl_word(body, bn, "gl_Position") && gl_word(body, bn, "main")) {
            gl_rep_word(body, bn, "main", "xcc_");   /* "main" is 4 chars, matching "xcc_" */
            cc = 1;
        }
        int dsb_ok = !strstr(start, "#define WR_VERTEX_SHADER");
        if (dsb_ok && strstr(start, "WR_FEATURE_DUAL_SOURCE_BLENDING") &&
            !strstr(start, "#define WR_FEATURE_DUAL_SOURCE_BLENDING"))
            dsb_ok = 0;
        dsb = dsb_ok ? dsb_find(body, bn, dn0, dn1) : 0;
        gl_warn_unsupported(body, bn);
        has_vpi = gl_word(body, bn, "gl_ViewportIndex");
        if (has_vpi) {
            gl_last_vpi = 1;
            gl_rep_word(body, bn, "gl_ViewportIndex", "xs_ViewportIndex");
        }
        /* ARB_shader_draw_parameters -> uniforms */
        has_bi = gl_word(body, bn, "gl_BaseInstanceARB");
        has_bv = gl_word(body, bn, "gl_BaseVertexARB");
        has_di = gl_word(body, bn, "gl_DrawIDARB");

        if (has_bi) gl_rep_word(body, bn, "gl_BaseInstanceARB", "xl_BaseInstance   ");
        if (has_bv) gl_rep_word(body, bn, "gl_BaseVertexARB",   "xl_BaseVertex  ");
        if (has_di) gl_rep_word(body, bn, "gl_DrawIDARB",       "xl_DrawID   ");
        body[bn] = 0;       /* ensure null termination before strstr checks */
        has_fc = gl_word(body, bn, "gl_FragColor") && !gl_word(body, bn, "gl_FragData")
         && !dsb
         && !gl_has_vec4_out(body, bn);
        if (has_fc) gl_rep_word(body, bn, "gl_FragColor", "xl_FragColor");  /* 12 letters = 12 letters */
    }

    size_t on = (size_t)sprintf(out, legacy ? "#version 100\n" : "#version 320 es\n");
    if (legacy && !gl_has(hdr, hn, "GL_OES_standard_derivatives") &&
        (gl_word(body, bn, "dFdx") || gl_word(body, bn, "dFdy") || gl_word(body, bn, "fwidth"))) {
        on += (size_t)sprintf(out + on, "#extension GL_OES_standard_derivatives : enable\n");
    }
    if (dsb) {
        on += (size_t)sprintf(out + on, "#extension GL_EXT_shader_framebuffer_fetch : require\n");
    }
    memcpy(out + on, hdr, hn); on += hn;
    if (legacy) {
        on += (size_t)sprintf(out + on, "precision highp float;\nprecision highp int;\n");
        on += leg_apply(body, bn, out + on);
        if (leg1d) on += (size_t)sprintf(out + on, "vec4 u1d_tex_1(sampler2D s,float x){return texture2D(s,vec2(x,.5));}\n");
        on += (size_t)sprintf(out + on, "#line %d\n", v ? 2 : 1);
    } else {
        on += (size_t)sprintf(out + on,
            "precision highp float;\nprecision highp int;\n"
            "precision highp sampler2D;\nprecision highp samplerCube;\nprecision highp sampler3D;\n"
            "precision highp sampler2DArray;\nprecision highp sampler2DShadow;\n"
            "precision highp samplerCubeShadow;\nprecision highp sampler2DArrayShadow;\n"
            "precision highp samplerCubeArray;\nprecision highp samplerCubeArrayShadow;\n"
            "precision highp samplerBuffer;\nprecision highp sampler2DMS;\n"
            "precision highp sampler2DMSArray;\n"
            "precision highp isampler2D;\nprecision highp isampler3D;\nprecision highp isamplerCube;\n"
            "precision highp isampler2DArray;\nprecision highp isamplerBuffer;\n"
            "precision highp isampler2DMS;\nprecision highp isampler2DMSArray;\n"
            "precision highp usampler2D;\nprecision highp usampler3D;\n"
            "precision highp usamplerCube;\nprecision highp usampler2DArray;\n"
            "precision highp usamplerBuffer;\nprecision highp usampler2DMS;\n"
            "precision highp usampler2DMSArray;\n"
            "precision highp image2D;\nprecision highp iimage2D;\nprecision highp uimage2D;\n"
            "precision highp image3D;\nprecision highp iimage3D;\nprecision highp uimage3D;\n"
            "precision highp image2DArray;\nprecision highp iimage2DArray;\nprecision highp uimage2DArray;\n"
            "precision highp imageCube;\nprecision highp iimageCube;\nprecision highp uimageCube;\n"
            "precision highp imageBuffer;\nprecision highp iimageBuffer;\nprecision highp uimageBuffer;\n");
        if (has1d) on += s1d_wrappers(out + on);
        if (has2r) on += s2r_wrappers(out + on);
        if (has1a) on += s1a_wrappers(out + on);
        if (has_bi) on += (size_t)sprintf(out + on, "uniform int xl_BaseInstance;\n");
        if (has_bv) on += (size_t)sprintf(out + on, "uniform int xl_BaseVertex;\n");
        if (has_di) on += (size_t)sprintf(out + on, "const int xl_DrawID = 0;\n");
        if (has_fc) on += (size_t)sprintf(out + on, "layout(location = 0) out vec4 xl_FragColor;\n");
        if (has_vpi) on += (size_t)sprintf(out + on, "int xs_ViewportIndex = 0;\nuniform uint xs_vp_mask;\n");
        if (dsb) on += (size_t)sprintf(out + on, "#define out inout\n");
        on += (size_t)sprintf(out + on, "#line 2\n");
    }

    /* --- Shader Patching Test (FS Debug Injection) --- */
    size_t body_start = on;
    memcpy(out + on, body, bn); on += bn; out[on] = 0;
    if (cc) on += (size_t)sprintf(out + on,
        "\nuniform vec2 xl_clip;\nuniform int xl_depth_clamp_flags;\n"
        "void main(){xcc_();"
        "gl_Position.y*=1.0-2.0*xl_clip.x;"
        "gl_Position.z+=xl_clip.y*(gl_Position.z-gl_Position.w);"
        "if((xl_depth_clamp_flags&1)!=0 && gl_Position.z < -gl_Position.w) gl_Position.z=-gl_Position.w;"
        "if((xl_depth_clamp_flags&2)!=0 && gl_Position.z > gl_Position.w) gl_Position.z=gl_Position.w;}\n");
    {
        const char* ft = getenv("GLX_FS_TEST");
        if (ft && !legacy && !dsb && !strstr(start, "#define WR_VERTEX_SHADER") && strstr(out, "COLOR_MODE_ALPHA")) {
            int m = atoi(ft);
            int nw = strstr(out, "v_uv_bounds") != NULL;
            const char* uv = nw ? "v_uv" : "vUv";
            const char* bd = nw ? "v_uv_bounds" : "vUvBorder";
            gl_rep_word(out + body_start, bn, "main", "xl_m");
            on += (size_t)sprintf(out + on, "\nvoid main(){xl_m();oFragColor=");
            if (m == 1)      on += (size_t)sprintf(out + on, "vec4(fract(%s*64.0),0.0,1.0);}\n", uv);
            else if (m == 2) on += (size_t)sprintf(out + on, "vec4(vec3(texture(sColor0,clamp(%s,%s.xy,%s.zw)).r),1.0);}\n", uv, bd, bd);
            else             on += (size_t)sprintf(out + on, "vec4(vec3(texture(sColor0,%s).r),1.0);}\n", uv);
            if (gl_emul_debug_enabled()) fprintf(stderr, "[fs-test] mode %d on text shader (%s,%s)\n", m, uv, bd);
        }
    }

    if (dsb) {
        on += dsb_emit(out + on, dn0, dn1);
    }

    {   /* DEBUG: GLX_FS_DBG=1..5, only for ps_text_run (fragment) */
        const char* dbg = getenv("GLX_FS_DBG");
        const char* pat = "frag.color = v_color * mask;";
        if (dbg && !legacy && strstr(start, "// shader: ps_text_run") && strstr(start, "#define WR_FRAGMENT_SHADER")) {
            int m = atoi(dbg);
            const char* rep =
                m == 1 ? "frag.color = vec4(fract(v_uv * 16.0), 0.0, 1.0);" :
                m == 2 ? "frag.color = vec4(vec3(texture(sColor0, v_uv).r), 1.0);" :
                m == 3 ? "frag.color = vec4(vec3(clamp((v_uv_bounds.w - v_uv_bounds.y) * 512.0, 0.0, 1.0)), 1.0);" :
                m == 4 ? "frag.color = vec4(vec3(float(textureSize(sColor0, 0).y) / 2048.0), 1.0);" :
                         "frag.color = vec4(vec3(fract(v_uv.y * 2048.0 / 8.0)), 1.0);";
            char* at = strstr(out, pat);
            size_t pl = strlen(pat), rl = strlen(rep);
            if (at && on + rl + 64 < blen * 2 + 8000) {
                memmove(at + rl, at + pl, strlen(at + pl) + 1);
                memcpy(at, rep, rl);
                fprintf(stderr, "[fs-dbg] mode %d applied on ps_text_run\n", m);
            }
        }
    }

    gl_last_cd = cd;
    gl_last_dsb = dsb;

    if (cd) {
        char pre[96], post[96];
        snprintf(pre, sizeof pre, "out float vClipDistance_x[%d];", cd);
        snprintf(post, sizeof post, "for(int cdi=0;cdi<%d;cdi++)vClipDistance_x[cdi]=1.0;", cd);
        out = cd_inject(out, pre, post);
    }
    if (has_vpi && is_gs) {
        char* vf = xs_vp_filter_source(out);
        if (vf) { free(out); out = vf; }
    }
    free(hdr); free(body);
    return out;
}


#include "gl_litfix.c"

/* Mali's ESSL compiler miscompiles `x & 0xffff` when the mask is folded
 * directly onto a texelFetch result (as our vertex-shader SSBO accessors
 * are). Rewrite unsigned low-16 masks into the equivalent shift pair,
 * which compiles correctly. */
static int xs_l16_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int xs_l16_id(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static char* xs_fix_low16_mask(const char* s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    if (!memchr(s, '&', n)) return NULL;
    gl_sb o = {0};
    size_t i = 0, last = 0;
    int changed = 0;
    while (i + 4 < n) {
        if (s[i] == 'x' && s[i+1] == 's' && s[i+2] == '_' && s[i+3] == '_' &&
            (i == 0 || !xs_l16_id(s[i-1]))) {
            size_t id_end = i + 4;
            while (id_end < n && xs_l16_id(s[id_end])) id_end++;
            size_t p = id_end;
            while (p < n && xs_l16_ws(s[p])) p++;
            if (p < n && s[p] == '(') {
                int depth = 0;
                size_t q = p;
                for (; q < n; q++) {
                    if (s[q] == '(') depth++;
                    else if (s[q] == ')') { depth--; if (depth == 0) { q++; break; } }
                }
                if (depth == 0 && q > p) {
                    size_t ex = q;
                    for (;;) {
                        size_t z = ex;
                        while (z < n && xs_l16_ws(s[z])) z++;
                        if (z < n && s[z] == '.') {
                            z++;
                            while (z < n && xs_l16_ws(s[z])) z++;
                            size_t e = z;
                            while (e < n && xs_l16_id(s[e])) e++;
                            if (e == z) break;
                            ex = e;
                            continue;
                        }
                        if (z < n && s[z] == '[') {
                            int bd = 0;
                            size_t e = z;
                            for (; e < n; e++) {
                                if (s[e] == '[') bd++;
                                else if (s[e] == ']') { bd--; if (bd == 0) { e++; break; } }
                            }
                            if (bd == 0 && e > z) { ex = e; continue; }
                        }
                        break;
                    }
                    size_t am = ex;
                    while (am < n && xs_l16_ws(s[am])) am++;
                    if (am < n && s[am] == '&' &&
                        !(am + 1 < n && (s[am+1] == '&' || s[am+1] == '='))) {
                        size_t lt = am + 1;
                        while (lt < n && xs_l16_ws(s[lt])) lt++;
                        size_t l0 = lt;
                        unsigned long v = 0;
                        int ok = 0, isu = 0;
                        if (lt + 2 <= n && s[lt] == '0' && (s[lt+1] == 'x' || s[lt+1] == 'X')) {
                            lt += 2;
                            int any = 0;
                            while (lt < n) {
                                char c = s[lt];
                                int d;
                                if (c >= '0' && c <= '9') d = c - '0';
                                else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                                else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
                                else break;
                                if (v <= 0xfffffful) v = v * 16ul + (unsigned long)d;
                                lt++; any = 1;
                            }
                            if (any) ok = 1;
                        } else {
                            while (lt < n && s[lt] >= '0' && s[lt] <= '9') {
                                if (v <= 0xfffffful) v = v * 10ul + (unsigned long)(s[lt] - '0');
                                lt++;
                            }
                            if (lt > l0) ok = 1;
                        }
                        if (ok && lt < n && (s[lt] == 'u' || s[lt] == 'U')) { isu = 1; lt++; }
                        if (ok && isu && v == 65535ul &&
                            (lt >= n || (!xs_l16_id(s[lt]) && s[lt] != '.'))) {
                            sb_put(&o, s + last, i - last);
                            sb_put(&o, "((", 2);
                            sb_put(&o, s + i, ex - i);
                            static const char tail[] = " << 16u) >> 16u)";
                            sb_put(&o, tail, sizeof tail - 1);
                            last = lt;
                            i = lt;
                            changed = 1;
                            continue;
                        }
                    }
                }
            }
        }
        i++;
    }
    if (!changed) { free(o.p); return NULL; }
    if (last < n) sb_put(&o, s + last, n - last);
    return o.p;
}


/* Desktop GLSL 4.20+ array initializer lists (including nested brace
 * initializers for vectors and unsized array types written as T[]) are not
 * accepted by GLSL ES.  Lower them to explicitly sized arrays and array
 * constructors.  Runs after gl_litfix helpers are available. */
static void ac2_trim(const char** p, size_t* n) {
    const char* s = *p;
    size_t l = *n;
    while (l && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) { s++; l--; }
    while (l && (s[l-1] == ' ' || s[l-1] == '\t' || s[l-1] == '\n' || s[l-1] == '\r')) l--;
    *p = s; *n = l;
}

static int ac2_split(const char* s, size_t n, char out[][256], int max) {
    int cnt = 0;
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= n; i++) {
        char c = i < n ? s[i] : ',';
        if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; }
        if (c == ',' && depth == 0) {
            const char* q = s + start; size_t ql = i - start;
            ac2_trim(&q, &ql);
            if (ql && cnt < max && ql < 256) {
                memcpy(out[cnt], q, ql); out[cnt][ql] = 0; cnt++;
            }
            start = i + 1;
        }
    }
    return cnt;
}

static void ac2_add(gl_sb* o, const char* s, size_t n) { sb_put(o, s, n); }

static int ac2_emit_array(gl_sb* o, const char* type, size_t tl,
                          const char* body, size_t bl) {
    char items[64][256];
    int cnt = ac2_split(body, bl, items, 64);
    ac2_add(o, type, tl);
    char hdr[64];
    int hl = snprintf(hdr, sizeof hdr, "[%d](", cnt);
    ac2_add(o, hdr, (size_t)hl);
    for (int i = 0; i < cnt; i++) {
        if (i) ac2_add(o, ", ", 2);
        const char* it = items[i];
        size_t il = strlen(it);
        if (il >= 2 && it[0] == '{' && it[il-1] == '}') {
            char comps[16][256];
            int nc = ac2_split(it + 1, il - 2, comps, 16);
            ac2_add(o, type, tl);
            ac2_add(o, "(", 1);
            for (int k = 0; k < nc; k++) {
                if (k) ac2_add(o, ", ", 2);
                ac2_add(o, comps[k], strlen(comps[k]));
            }
            ac2_add(o, ")", 1);
        } else {
            ac2_add(o, it, il);
        }
    }
    ac2_add(o, ")", 1);
    return cnt;
}

static char* gl_fix_array_initializers(const char* b, size_t n, size_t* out_n) {
    typedef struct { size_t pos, end; char* rep; size_t rl; } ac2_edit;
    ac2_edit ed[64];
    int ne = 0;
    for (size_t i = 0; i < n; ) {
        if (i == 0 || b[i-1] == '\n') {
            size_t q0 = i;
            while (q0 < n && (b[q0] == ' ' || b[q0] == '\t')) q0++;
            if (q0 < n && b[q0] == '#') { while (i < n && b[i] != '\n') i++; continue; }
        }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '/') { while (i < n && b[i] != '\n') i++; continue; }
        if (b[i] == '/' && i + 1 < n && b[i+1] == '*') { i += 2; while (i + 1 < n && !(b[i]=='*' && b[i+1]=='/')) i++; i = i + 1 < n ? i + 2 : n; continue; }
        if (b[i] != '[') { i++; continue; }
        size_t q = i + 1;
        while (q < n && (b[q] == ' ' || b[q] == '\t')) q++;
        if (q >= n || b[q] != ']') { i++; continue; }
        size_t after = q + 1;
        size_t vq = after;
        while (vq < n && (b[vq] == ' ' || b[vq] == '\t')) vq++;
        if (vq >= n || !lf_alpha(b[vq])) { i = after; continue; }
        size_t ve = vq;
        while (ve < n && lf_idch(b[ve])) ve++;
        size_t te = i;
        while (te > 0 && (b[te-1] == ' ' || b[te-1] == '\t')) te--;
        size_t ts = te;
        while (ts > 0 && lf_idch(b[ts-1])) ts--;
        if (ts == te) { i = after; continue; }
        size_t st = ts;
        while (st > 0 && b[st-1] != ';' && b[st-1] != '{' && b[st-1] != '}') st--;
        size_t en = ve;
        int depth = 0;
        while (en < n) {
            char c = b[en];
            if (c == '(' || c == '[' || c == '{') depth++;
            else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; }
            else if (c == ';' && depth == 0) { en++; break; }
            en++;
        }
        if (en > n || b[en-1] != ';') { i = ve; continue; }
        size_t eq = ve;
        while (eq + 1 < en && (b[eq] == ' ' || b[eq] == '\t')) eq++;
        if (eq >= en || b[eq] != '=') { i = ve; continue; }
        size_t ins = eq + 1;
        while (ins < en && (b[ins] == ' ' || b[ins] == '\t' || b[ins] == '\n' || b[ins] == '\r')) ins++;
        size_t init_end = en - 1;
        while (init_end > ins && (b[init_end-1] == ' ' || b[init_end-1] == '\t' || b[init_end-1] == '\n' || b[init_end-1] == '\r')) init_end--;
        if (ins >= init_end) { i = ve; continue; }
        const char* init = b + ins;
        size_t init_len = init_end - ins;
        int brace = (init_len >= 2 && init[0] == '{' && init[init_len-1] == '}');
        int ctor = 0;
        size_t ctor_open = 0;
        if (!brace) {
            size_t tl = te - ts;
            if (init_len >= tl + 2 && !memcmp(init, b + ts, tl)) {
                size_t z = tl;
                while (z < init_len && (init[z] == ' ' || init[z] == '\t')) z++;
                if (z < init_len && init[z] == '[') {
                    size_t z2 = z + 1;
                    while (z2 < init_len && (init[z2] == ' ' || init[z2] == '\t')) z2++;
                    if (z2 < init_len && init[z2] == ']') {
                        z2++;
                        while (z2 < init_len && (init[z2] == ' ' || init[z2] == '\t')) z2++;
                        if (z2 < init_len && init[z2] == '(') { ctor = 1; ctor_open = z2; }
                    }
                }
            }
        }
        if (!brace && !ctor) { i = ve; continue; }
        const char* type = b + ts;
        size_t tl = te - ts;
        gl_sb initb = { 0 };
        int n_el = 0;
        if (brace) {
            n_el = ac2_emit_array(&initb, type, tl, init + 1, init_len - 2);
        } else {
            int d = 0;
            size_t close = init_len;
            for (size_t z = ctor_open; z < init_len; z++) {
                if (init[z] == '(') d++;
                else if (init[z] == ')' && --d == 0) { close = z; break; }
            }
            if (close >= init_len) { i = ve; continue; }
            n_el = ac2_emit_array(&initb, type, tl, init + ctor_open + 1, close - ctor_open - 1);
        }
        gl_sb nw = { 0 };
        ac2_add(&nw, b + st, ts - st);
        ac2_add(&nw, type, tl);
        ac2_add(&nw, " ", 1);
        ac2_add(&nw, b + vq, ve - vq);
        char sz[32];
        int sl = snprintf(sz, sizeof sz, "[%d]", n_el);
        ac2_add(&nw, sz, (size_t)sl);
        ac2_add(&nw, b + ve, ins - ve);
        ac2_add(&nw, initb.p ? initb.p : "", initb.n);
        ac2_add(&nw, ";", 1);
        free(initb.p);
        if (ne < 64) {
            ed[ne].pos = st; ed[ne].end = en;
            ed[ne].rep = nw.p; ed[ne].rl = nw.n;
            ne++;
        } else free(nw.p);
        i = en;
    }
    if (!ne) { *out_n = n; return NULL; }
    size_t cap = n + 4096;
    for (int k = 0; k < ne; k++) cap += ed[k].rl + 16;
    char* out = malloc(cap);
    if (!out) { for (int k = 0; k < ne; k++) free(ed[k].rep); *out_n = n; return NULL; }
    size_t on = 0, pos = 0;
    for (int k = 0; k < ne; k++) {
        if (ed[k].pos < pos || ed[k].end > n) continue;
        memcpy(out + on, b + pos, ed[k].pos - pos); on += ed[k].pos - pos;
        memcpy(out + on, ed[k].rep, ed[k].rl); on += ed[k].rl;
        pos = ed[k].end;
    }
    memcpy(out + on, b + pos, n - pos); on += n - pos;
    out[on] = 0;
    for (int k = 0; k < ne; k++) free(ed[k].rep);
    *out_n = on;
    return out;
}

#include "gl_ssbo.c"
#include "gl_spirv.c"


static void cd_note(unsigned sh, int n);

/* ===== Uniform initializers (desktop GLSL 4.30) -> glUniform at first use ===== */
typedef struct { unsigned sh; char type[24], name[64], val[160]; int count; } ud_ent;
typedef struct { char type[24], name[64], val[160]; int count; } ud_init;
#define UD_MAX_PROG 4096
#define UD_MAX_TAB 512
#define UD_MAX_TOKENS 16
static ud_ent ud_tab[UD_MAX_TAB];
static int ud_n;
static ud_init* ud_prog[UD_MAX_PROG];
static unsigned short ud_prog_n[UD_MAX_PROG];
static unsigned char ud_done[UD_MAX_PROG];
typedef void (*UD_f1)(int, float);
typedef void (*UD_f3)(int, float, float, float);
typedef void (*UD_f4)(int, float, float, float, float);
typedef void (*UD_u1)(int, unsigned);
typedef void (*UD_i1)(int, int);
typedef void (*UD_vf)(int, int, const float*);
typedef void (*UD_vi)(int, int, const int*);
typedef void (*UD_vu)(int, int, const unsigned*);
typedef void (*UD_mat)(int, int, unsigned char, const float*);

static int ud_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
static int ud_id0(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static size_t ud_id(const char* b, size_t i, size_t n, char* o, size_t max) {
    size_t k = i;
    while (k < n && gl_idch(b[k])) k++;
    size_t l = k - i;
    if (o) { if (l >= max) l = max - 1; memcpy(o, b + i, l); o[l] = 0; }
    return k;
}
static void ud_blank(char* b, size_t a, size_t e) {
    for (size_t z = a; z < e; z++)
        if (b[z] != '\n' && b[z] != '\r') b[z] = ' ';
}
static void *ud_sym(const char* name) {
    return (G_mali && name) ? dlsym(G_mali, name) : NULL;
}

/* Parse a complete uniform declaration statement.  Initializers are stripped
 * from the ES source even when their type/value is not emulated by WSI, so an
 * ES compiler never sees desktop-only uniform initializer syntax. */
static void ud_strip(unsigned sh, char* b) {
    size_t n = strlen(b);
    size_t i = 0;
    int brace_depth = 0;
    while (i < n) {
        char c = b[i];
        if (c == '/' && i + 1 < n && b[i + 1] == '/') {
            while (i < n && b[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < n && b[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(b[i] == '*' && b[i + 1] == '/')) i++;
            i = (i + 1 < n) ? i + 2 : n;
            continue;
        }
        if (c == '"') {
            i++;
            while (i < n && b[i] != '"') { if (b[i] == '\\' && i + 1 < n) i++; i++; }
            if (i < n) i++;
            continue;
        }
        if (c == '{') { brace_depth++; i++; continue; }
        if (c == '}') { if (brace_depth > 0) brace_depth--; i++; continue; }
        if (brace_depth == 0 && c == 'u' && i + 7 <= n &&
            !memcmp(b + i, "uniform", 7) &&
            (i == 0 || !gl_idch(b[i - 1])) &&
            (i + 7 == n || !gl_idch(b[i + 7]))) {
            size_t e = i + 7;
            int par = 0, br = 0, blk = 0, has_eq = 0;
            while (e < n) {
                char x = b[e];
                if (x == '/' && e + 1 < n && b[e + 1] == '/') {
                    while (e < n && b[e] != '\n') e++;
                    continue;
                }
                if (x == '/' && e + 1 < n && b[e + 1] == '*') {
                    e += 2;
                    while (e + 1 < n && !(b[e] == '*' && b[e + 1] == '/')) e++;
                    e = (e + 1 < n) ? e + 2 : n;
                    continue;
                }
                if (x == '"') {
                    e++;
                    while (e < n && b[e] != '"') { if (b[e] == '\\' && e + 1 < n) e++; e++; }
                    if (e < n) e++;
                    continue;
                }
                if (x == '(') par++;
                else if (x == ')' && par > 0) par--;
                else if (x == '[') br++;
                else if (x == ']' && br > 0) br--;
                else if (x == '{') blk++;
                else if (x == '}' && blk > 0) blk--;
                else if (x == '=' && par == 0 && br == 0 && blk == 0) has_eq = 1;
                else if (x == ';' && par == 0 && br == 0 && blk == 0) break;
                e++;
            }
            if (e >= n) break;
            if (!has_eq || blk) { i = e + 1; continue; }
            size_t k = i + 7;
            while (k < e && ud_ws(b[k])) k++;
            size_t t0 = k;
            while (k < e && gl_idch(b[k])) k++;
            size_t tl = k - t0;
            while (tl) {
                if ((tl == 5 && !memcmp(b + t0, "highp", 5)) ||
                    (tl == 6 && !memcmp(b + t0, "mediump", 6)) ||
                    (tl == 4 && !memcmp(b + t0, "lowp", 4))) {
                    while (k < e && ud_ws(b[k])) k++;
                    t0 = k;
                    while (k < e && gl_idch(b[k])) k++;
                    tl = k - t0;
                } else break;
            }
            char type[24] = {0};
            if (tl && tl < sizeof type) memcpy(type, b + t0, tl);
            while (k < e && ud_ws(b[k])) k++;
            int type_array = 0;
            if (k < e && b[k] == '[') {
                type_array = 1;
                while (k < e && b[k] != ']') k++;
                if (k < e) k++;
                while (k < e && ud_ws(b[k])) k++;
            }
            while (k < e && tl) {
                while (k < e && ud_ws(b[k])) k++;
                if (k >= e || !ud_id0(b[k])) break;
                size_t n0 = k;
                while (k < e && gl_idch(b[k])) k++;
                size_t nl = k - n0;
                char name[64] = {0};
                if (nl >= sizeof name) nl = sizeof name - 1;
                memcpy(name, b + n0, nl);
                while (k < e && ud_ws(b[k])) k++;
                int arrn = 0;
                while (k < e && b[k] == '[') {
                    size_t q = k + 1;
                    long dim = 0; int hasd = 0;
                    while (q < e && b[q] != ']') {
                        if (b[q] >= '0' && b[q] <= '9') {
                            hasd = 1;
                            if (dim < 100000) dim = dim * 10 + (b[q] - '0');
                        }
                        q++;
                    }
                    if (q >= e) { k = e; break; }
                    if (!arrn && hasd && dim > 0) arrn = (int)dim;
                    k = q + 1;
                    while (k < e && ud_ws(b[k])) k++;
                }
                size_t de = k, eq = 0;
                int p2 = 0, b2 = 0, k2 = 0;
                while (de < e) {
                    char x = b[de];
                    if (x == '/' && de + 1 < e && b[de + 1] == '/') {
                        while (de < e && b[de] != '\n') de++;
                        continue;
                    }
                    if (x == '/' && de + 1 < e && b[de + 1] == '*') {
                        de += 2;
                        while (de + 1 < e && !(b[de] == '*' && b[de + 1] == '/')) de++;
                        de = (de + 1 < e) ? de + 2 : e;
                        continue;
                    }
                    if (x == '"') {
                        de++;
                        while (de < e && b[de] != '"') { if (b[de] == '\\' && de + 1 < e) de++; de++; }
                        if (de < e) de++;
                        continue;
                    }
                    if (x == '(') p2++;
                    else if (x == ')' && p2 > 0) p2--;
                    else if (x == '[') b2++;
                    else if (x == ']' && b2 > 0) b2--;
                    else if (x == '{') k2++;
                    else if (x == '}' && k2 > 0) k2--;
                    else if (x == ',' && p2 == 0 && b2 == 0 && k2 == 0) break;
                    else if (x == '=' && p2 == 0 && b2 == 0 && k2 == 0 && !eq) eq = de;
                    de++;
                }
                if (eq) {
                    size_t vs = eq + 1, ve = de;
                    while (vs < ve && ud_ws(b[vs])) vs++;
                    while (ve > vs && ud_ws(b[ve - 1])) ve--;
                    if (ve > vs && ud_n < UD_MAX_TAB) {
                        ud_ent* u = &ud_tab[ud_n++];
                        memset(u, 0, sizeof *u);
                        u->sh = sh;
                        snprintf(u->type, sizeof u->type, "%s", type);
                        snprintf(u->name, sizeof u->name, "%s", name);
                        u->count = arrn > 0 ? arrn : (type_array ? 0 : 1);
                        size_t vl = ve - vs;
                        if (vl > sizeof u->val - 1) vl = sizeof u->val - 1;
                        memcpy(u->val, b + vs, vl);
                        u->val[vl] = 0;
                    }
                    ud_blank(b, eq, de);
                }
                k = de;
                if (k < e && b[k] == ',') { k++; continue; }
                break;
            }
            i = e + 1;
            continue;
        }
        i++;
    }
}

static int ud_tokens(const char* s, double* fv, long long* iv,
                     unsigned long long* uv, int max) {
    int n = 0;
    const char* p = s;
    while (*p && n < max) {
        while (*p && (ud_ws(*p) || *p == ',' || *p == '(' || *p == ')' ||
                      *p == '{' || *p == '}')) p++;
        if (!*p) break;
        if (*p == '[') {
            int depth = 1;
            p++;
            while (*p && depth) {
                if (*p == '[') depth++;
                else if (*p == ']') depth--;
                p++;
            }
            continue;
        }
        if (ud_id0(*p)) {
            const char* q = p + 1;
            while (gl_idch(*q)) q++;
            size_t l = (size_t)(q - p);
            if (l == 4 && !memcmp(p, "true", 4)) {
                fv[n] = 1.0; iv[n] = 1; uv[n] = 1; n++;
            } else if (l == 5 && !memcmp(p, "false", 5)) {
                fv[n] = 0.0; iv[n] = 0; uv[n] = 0; n++;
            }
            p = q;
            continue;
        }
        if (*p == '-' || *p == '+' || *p == '.' || (*p >= '0' && *p <= '9')) {
            const char* q = p;
            int neg = 0;
            if (*q == '+' || *q == '-') { neg = (*q == '-'); q++; }
            if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
                char* e;
                unsigned long long u = strtoull(q, &e, 16);
                if (e > q) {
                    uv[n] = neg ? (unsigned long long)(-(long long)u) : u;
                    iv[n] = (long long)uv[n];
                    fv[n] = neg ? -(double)u : (double)u;
                    n++;
                    p = e;
                    continue;
                }
            }
            char* e;
            double d = strtod(p, &e);
            if (e > p) {
                fv[n] = d;
                iv[n] = (long long)d;
                uv[n] = d < 0.0 ? (unsigned long long)(long long)d
                                : (unsigned long long)d;
                n++;
                p = e;
                continue;
            }
        }
        p++;
    }
    return n;
}

static int ud_type_info(const char* t, int* kind, int* comps) {
    /* kind: 0=float, 1=int/bool, 2=uint, 3=matrix */
    if (!strcmp(t, "float")) { *kind = 0; *comps = 1; return 1; }
    if (!strcmp(t, "vec2")) { *kind = 0; *comps = 2; return 1; }
    if (!strcmp(t, "vec3")) { *kind = 0; *comps = 3; return 1; }
    if (!strcmp(t, "vec4")) { *kind = 0; *comps = 4; return 1; }
    if (!strcmp(t, "int") || !strcmp(t, "bool")) { *kind = 1; *comps = 1; return 1; }
    if (!strcmp(t, "ivec2") || !strcmp(t, "bvec2")) { *kind = 1; *comps = 2; return 1; }
    if (!strcmp(t, "ivec3") || !strcmp(t, "bvec3")) { *kind = 1; *comps = 3; return 1; }
    if (!strcmp(t, "ivec4") || !strcmp(t, "bvec4")) { *kind = 1; *comps = 4; return 1; }
    if (!strcmp(t, "uint")) { *kind = 2; *comps = 1; return 1; }
    if (!strcmp(t, "uvec2")) { *kind = 2; *comps = 2; return 1; }
    if (!strcmp(t, "uvec3")) { *kind = 2; *comps = 3; return 1; }
    if (!strcmp(t, "uvec4")) { *kind = 2; *comps = 4; return 1; }
    if (!strcmp(t, "mat2")) { *kind = 3; *comps = 2; return 1; }
    if (!strcmp(t, "mat3")) { *kind = 3; *comps = 3; return 1; }
    if (!strcmp(t, "mat4")) { *kind = 3; *comps = 4; return 1; }
    return 0;
}

typedef void (*UD_pvf)(unsigned,int,int,const float*);
typedef void (*UD_pvi)(unsigned,int,int,const int*);
typedef void (*UD_pvu)(unsigned,int,int,const unsigned*);
typedef void (*UD_pmat)(unsigned,int,int,unsigned char,const float*);

static int ud_apply_one_ex(unsigned prog, const ud_init* u, int program_uniform) {
    int loc = RP(glGetUniformLocation, CC_gul)(prog, u->name);
    if (loc < 0) return 1;
    int kind = 0, comps = 0;
    if (!ud_type_info(u->type, &kind, &comps)) return 1;
    double df[UD_MAX_TOKENS]; long long di[UD_MAX_TOKENS]; unsigned long long du[UD_MAX_TOKENS];
    int n = ud_tokens(u->val, df, di, du, UD_MAX_TOKENS);
    if (n <= 0) return 1;
    int count = u->count > 0 ? u->count : 1;
    char name[48];
    if (kind == 3) {
        int need = comps * comps * count;
        if (need > UD_MAX_TOKENS) return 1;
        float m[UD_MAX_TOKENS];
        memset(m, 0, sizeof m);
        if (n == 1) {
            for (int c = 0; c < count; c++)
                for (int d = 0; d < comps; d++)
                    m[(c * comps + d) * comps + d] = (float)df[0];
        } else {
            for (int i = 0; i < need && i < n; i++) m[i] = (float)df[i];
        }
        snprintf(name, sizeof name, "gl%sUniformMatrix%dfv", program_uniform ? "Program" : "", comps);
        void* sym = ud_sym(name);
        if (!sym) return 0;
        if (program_uniform) ((UD_pmat)sym)(prog, loc, count, 0, m);
        else ((UD_mat)sym)(loc, count, 0, m);
        return 1;
    }
    int need = comps * count;
    if (need > UD_MAX_TOKENS) return 1;
    if (kind == 0) {
        float v[UD_MAX_TOKENS];
        for (int i = 0; i < need; i++)
            v[i] = (float)(n == 1 ? df[0] : (i < n ? df[i] : df[n - 1]));
        snprintf(name, sizeof name, "gl%sUniform%dfv", program_uniform ? "Program" : "", comps);
        void* sym = ud_sym(name);
        if (!sym) return 0;
        if (program_uniform) ((UD_pvf)sym)(prog, loc, count, v);
        else ((UD_vf)sym)(loc, count, v);
    } else if (kind == 1) {
        int v[UD_MAX_TOKENS];
        for (int i = 0; i < need; i++)
            v[i] = (int)(n == 1 ? di[0] : (i < n ? di[i] : di[n - 1]));
        snprintf(name, sizeof name, "gl%sUniform%div", program_uniform ? "Program" : "", comps);
        void* sym = ud_sym(name);
        if (!sym) return 0;
        if (program_uniform) ((UD_pvi)sym)(prog, loc, count, v);
        else ((UD_vi)sym)(loc, count, v);
    } else {
        unsigned v[UD_MAX_TOKENS];
        for (int i = 0; i < need; i++)
            v[i] = (unsigned)(n == 1 ? du[0] : (i < n ? du[i] : du[n - 1]));
        snprintf(name, sizeof name, "gl%sUniform%duiv", program_uniform ? "Program" : "", comps);
        void* sym = ud_sym(name);
        if (!sym) return 0;
        if (program_uniform) ((UD_pvu)sym)(prog, loc, count, v);
        else ((UD_vu)sym)(loc, count, v);
    }
    return 1;
}
static void ud_apply_one(unsigned prog, const ud_init* u) {
    (void)ud_apply_one_ex(prog, u, 0);
}

static char* gl_es_rename_normalize(char* t) {
    if (!t) return t;
    if (!strstr(t, "normalize(float2x2") && !strstr(t, "normalize(float3x3")
        && !strstr(t, "normalize(float4x4")) return t;
    const char* l1 = NULL;
    for (const char* p = t; p && *p; ) {
        if (!strncmp(p, "#line 1 ", 8)) { l1 = p; break; }
        const char* e = strchr(p, '\n');
        p = e ? e + 1 : NULL;
    }
    gl_sb b = { 0 };
    const char* p = t;
    if (l1) {
        sb_put(&b, t, (size_t)(l1 - t));
        const char* proto = "vec2 xs_normalize(vec2);\nvec3 xs_normalize(vec3);\nvec4 xs_normalize(vec4);\n";
        sb_put(&b, proto, strlen(proto));
        p = l1;
    }
    for (; *p; ) {
        if (!strncmp(p, "normalize", 9) && (p == t || !gl_idch(p[-1])) && !gl_idch(p[9])) {
            sb_put(&b, "xs_normalize", 12);
            p += 9;
            continue;
        }
        sb_put(&b, p, 1);
        p++;
    }
    if (!b.p) return t;
    free(t);
    return b.p;
}

static char* gl_es_wrap_mod(char* t) {
    if (!t) return t;
    int has_mod = 0;
    for (const char* p = t; (p = strstr(p, "mod")) != NULL; p += 3) {
        if ((p == t || !gl_idch(p[-1])) && p[3] == '(') { has_mod = 1; break; }
    }
    if (!has_mod) return t;
    const char* l1 = NULL;
    for (const char* p = t; p && *p; ) {
        if (!strncmp(p, "#line 1 ", 8)) { l1 = p; break; }
        const char* e = strchr(p, '\n');
        p = e ? e + 1 : NULL;
    }
    if (!l1) return t;
    static const char wrappers[] =
        "float xs_mod(float x, float y){return mod(x,y);}\n"
        "vec2 xs_mod(vec2 x, vec2 y){return mod(x,y);}\n"
        "vec3 xs_mod(vec3 x, vec3 y){return mod(x,y);}\n"
        "vec4 xs_mod(vec4 x, vec4 y){return mod(x,y);}\n"
        "vec2 xs_mod(vec2 x, float y){return mod(x,y);}\n"
        "vec3 xs_mod(vec3 x, float y){return mod(x,y);}\n"
        "vec4 xs_mod(vec4 x, float y){return mod(x,y);}\n"
        "int xs_mod(int x, int y){return x % y;}\n"
        "uint xs_mod(uint x, uint y){return x % y;}\n";
    gl_sb b = { 0 };
    sb_put(&b, t, (size_t)(l1 - t));
    sb_put(&b, wrappers, sizeof wrappers - 1);
    const char* p = l1;
    for (; *p; ) {
        if (!strncmp(p, "mod", 3) && (p == t || !gl_idch(p[-1])) && !gl_idch(p[3])) {
            sb_put(&b, "xs_mod", 6);
            p += 3;
            continue;
        }
        sb_put(&b, p, 1);
        p++;
    }
    if (!b.p) return t;
    free(t);
    return b.p;
}

static char* gl_es_repl(char* t, const char* from, const char* to) {
    if (!t || !strstr(t, from)) return t;
    size_t fl = strlen(from), tl = strlen(to);
    gl_sb b = { 0 };
    for (const char* p = t; *p; ) {
        const char* q = strstr(p, from);
        if (!q) { sb_put(&b, p, strlen(p)); break; }
        sb_put(&b, p, (size_t)(q - p));
        sb_put(&b, to, tl);
        p = q + fl;
    }
    if (!b.p) return t;
    free(t);
    return b.p;
}

static char* gl_es_fix_macros(char* t) {
    if (!t) return t;
    t = gl_es_repl(t, "tan(M_PI / 8)", "tan(M_PI / 8.0)");
    t = gl_es_repl(t, "tan(3 * M_PI / 8)", "tan(3.0 * M_PI / 8.0)");
    t = gl_es_repl(t, "(M_SQRT2 / 2)", "(M_SQRT2 / 2.0)");
    return t;
}

/* The Mali compiler collapses backslash-newline continuations without keeping
 * their line numbers, so diagnostics point earlier than the offending line.
 * Splice them in the translated source so driver line numbers match our text. */
static char* gl_es_splice_continuations(char* t) {
    if (!t) return t;
    char* d = t;
    const char* s = t;
    while (*s) {
        if (s[0] == '\\' && s[1] == '\n') { s += 2; continue; }
        if (s[0] == '\\' && s[1] == '\r' && s[2] == '\n') { s += 3; continue; }
        *d++ = *s++;
    }
    *d = 0;
    return t;
}

static void ud_apply(unsigned prog) {
    if (prog >= UD_MAX_PROG || ud_done[prog]) return;
    ud_done[prog] = 1;
    ud_init* arr = ud_prog[prog];
    int cnt = ud_prog_n[prog];
    for (int k = 0; k < cnt; k++) ud_apply_one(prog, &arr[k]);
}

static void ud_program_linked(unsigned prog) {
    if (prog >= UD_MAX_PROG) return;
    ud_done[prog] = 0;
    int link_ok = 0;
    RP(glGetProgramiv, void (*)(unsigned, unsigned, int*))(prog, 0x8B82, &link_ok);
    if (!link_ok) return;
    int all_ok = 1;
    for (int k = 0; k < ud_prog_n[prog]; k++)
        if (!ud_apply_one_ex(prog, &ud_prog[prog][k], 1)) all_ok = 0;
    if (all_ok) ud_done[prog] = 1;
}

static void ud_program_deleted(unsigned prog) {
    if (prog >= UD_MAX_PROG) return;
    free(ud_prog[prog]);
    ud_prog[prog] = NULL;
    ud_prog_n[prog] = 0;
    ud_done[prog] = 0;
}

static unsigned char* glx_sh_mw;
static unsigned glx_sh_mw_cap;
static unsigned char* glx_pr_mw;
static unsigned glx_pr_mw_cap;
static void glx_bitbuf_set(unsigned char** buf, unsigned* cap, unsigned id, int val) {
    if (id >= *cap) {
        unsigned nc = *cap ? *cap : 256;
        while (nc <= id) nc *= 2;
        unsigned char* nb = realloc(*buf, nc);
        if (!nb) return;
        memset(nb + *cap, 0, nc - *cap);
        *buf = nb; *cap = nc;
    }
    if (val) (*buf)[id] = 1; else (*buf)[id] = 0;
}
static int glx_bitbuf_get(const unsigned char* buf, unsigned cap, unsigned id) {
    return buf && id < cap && buf[id];
}
static int glx_glsl_may_write_gpu(const char* s, size_t n) {
    if (!s) return 0;
    /* Storage blocks without readonly can be written by the shader. */
    for (size_t i = 0; i + 6 <= n; i++) {
        if (memcmp(s + i, "buffer", 6) || (i && gl_idch(s[i - 1])) ||
            (i + 6 < n && gl_idch(s[i + 6]))) continue;
        size_t d = i, lim = i > 768 ? i - 768 : 0;
        while (d > lim && s[d - 1] != ';' && s[d - 1] != '}') d--;
        int readonly = 0;
        for (size_t k = d; k + 8 <= i; k++) {
            if (!memcmp(s + k, "readonly", 8) &&
                (k == 0 || !gl_idch(s[k - 1])) &&
                (k + 8 == n || !gl_idch(s[k + 8]))) { readonly = 1; break; }
        }
        if (!readonly) {
            return 1;
        }
    }
    return 0;
}
GLC void glShaderSource(unsigned sh, int n, const char* const* str, const int* len) {
    mrt_shader_reset(sh);
    size_t tot = 1;
    for (int i = 0; i < n; i++) tot += (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
    char* j = malloc(tot);
    if (!j) return;
    size_t k = 0;
    for (int i = 0; i < n; i++) {
        size_t l = (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
        memcpy(j + k, str[i], l); k += l;
    }
    j[k] = 0;
    {
        int st = 0;
        RP(glGetShaderiv, void (*)(unsigned, unsigned, int*))(sh, 0x8B4F, &st);
        int mw = (st && st != 0x8B31) ? glx_glsl_may_write_gpu(j, k) : 0;
        glx_bitbuf_set(&glx_sh_mw, &glx_sh_mw_cap, sh, mw);
    }
    if (sh < sizeof df_flag) df_flag[sh] = 0;
    if (getenv("GLX_SRC_DUMP"))
        fprintf(stderr, "[src] sh=%u n=%d len=%zu has_def=%d\n", sh, n, k,
                strstr(j, "window_shader()") && strstr(j, "window_shader() {") ? 1 : 0);
    for (int i = 0; i < n; i++)
        if (getenv("GLX_SRC_DUMP"))
            fprintf(stderr, "[src] part %d: %.80s...\n", i, str[i]);

    gl_last_cd = 0;
    gl_last_dsb = 0;
    gl_last_vpi = 0;
    if (sh < sizeof xs_sh_vp) xs_sh_vp[sh] = 0;
    double pf_t0 = pf_on() ? pf_now_ms() : 0.0;
    pf_glslang_ms = pf_cross_ms = pf_post_ms = pf_prep_ms = pf_opt_ms = 0.0;
    pf_stage_kind = -1;
    const char* nt = getenv("GLX_NO_TRANSLATE");
    char* t = (emu_ver() >= 2 && !(nt && nt[0] && nt[0] != '0')) ? glsl_to_es(j) : NULL;
    double pf_t1 = pf_on() ? pf_now_ms() : 0.0;
    if (t) {
        char* px = gl_expand_paste(t);
        if (px) { free(t); t = px; }
        t = gl_es_rename_normalize(t);
        t = gl_es_wrap_mod(t);
        t = gl_es_fix_macros(t);
        t = gl_es_splice_continuations(t);
    }
    double pf_t2 = pf_on() ? pf_now_ms() : 0.0;
    if (t) {
        for (int idx = 0; idx < ud_n; ) {
            if (ud_tab[idx].sh == sh) ud_tab[idx] = ud_tab[--ud_n];
            else idx++;
        }
        ud_strip(sh, t);
        char* mrt_out = NULL;
        if (mrt_shader_prepare_source(sh, t, &mrt_out)) {
            free(t);
            t = mrt_out;
        }
    }

    cd_note(sh, t ? gl_last_cd : 0);
    dsb_note(sh, t ? gl_last_dsb : 0);
    if (sh < sizeof xs_sh_vp) xs_sh_vp[sh] = (unsigned char)(t && gl_last_vpi ? 1 : 0);

    const char* s = t ? t : j;

    /* --- TEXT SHADER DUMP INJECTION (GLX_DUMP_TEXT) --- */
    if (getenv("GLX_DUMP_TEXT") && t && strstr(j, "COLOR_MODE_ALPHA") && strstr(j, "WR_FEATURE_ALPHA_PASS")) {
        const char* d = getenv("TMPDIR"); if (!d) d = ".";
        char fn[256];
        snprintf(fn, sizeof fn, "%s/text_%u_%s.glsl", d, sh, strstr(j, "#define WR_VERTEX_SHADER") ? "vs" : "fs");
        FILE* f = fopen(fn, "w");
        if (f) {
            fputs("// ===== ORIGINAL =====\n", f);
            fputs(j, f);
            fputs("\n// ===== TRANSLATED =====\n", f);
            fputs(s, f);
            fclose(f);
            if (gl_emul_debug_enabled()) {
                fprintf(stderr, "[dump-text] Saved text shader ID %u to %s\n", sh, fn);
            }
        }
    }

    dl_shader(sh, j);
    if (getenv("GLX_SHADER_DUMP")) fprintf(stderr, "[glsl] %s\n%s\n", t ? "translated" : "unchanged", s);
    RP(glShaderSource, F_shsrc)(sh, 1, &s, NULL);
    double pf_t3 = pf_on() ? pf_now_ms() : 0.0;
    if (pf_on()) {
        fprintf(stderr, "[prof] S sh=%u st=%d in=%zu out=%zu tot=%.2f trans=%.2f prep=%.2f glslang=%.2f opt=%.2f cross=%.2f post=%.2f fix=%.2f drive=%.2f rss=%ld\n",
                sh, pf_stage_kind, k, t ? strlen(t) : 0, pf_t3 - pf_t0, pf_t1 - pf_t0,
                pf_prep_ms, pf_glslang_ms, pf_opt_ms, pf_cross_ms, pf_post_ms, pf_t2 - pf_t1, pf_t3 - pf_t2, pf_rss_kb());
    }
    sh_life_source_reset(sh);
    if (t) { sh_store(sh, j); sh_tr_store(sh, t); }
    else   { sh_store(sh, NULL); sh_tr_store(sh, NULL); free(j); }
}

static void ad_install(void);

/* ---- Desktop image unit bindings emulated over GLES ---- */
typedef struct {
    int loc, size;
    int phys[32];
    int logical[32];
    int kind;                 /* 0 = image uniform, 1 = lowered readonly sampler */
    unsigned target;          /* texture target for lowered sampler */
    char base[64];
} img_uni;
typedef struct { img_uni* u; int n, cap; } img_prog;
static img_prog* img_progs;
static unsigned img_prog_cap;
static int img_any;

/* Image bind state is replayed only when sampler/image state changes, analogous
 * to Mesa's state-atom binding updates in
 * src/mesa/state_tracker/st_atom_image.c and st_atom_texture.c. */
typedef struct {
    unsigned tex, access, format;
    int level, layered, layer, valid;
    unsigned tgt, tifmt; int tw, th;
} img_bind_state;
static img_bind_state img_shadow[64];
static img_bind_state img_mirrored[64];

static int img_is_image_type(unsigned t) { return t >= 0x904C && t <= 0x906C; }

static img_prog* img_prog_at(unsigned id, int create) {
    if (id == 0 || id >= (1u << 20)) return NULL;
    if (id >= img_prog_cap) {
        if (!create) return NULL;
        unsigned nc = img_prog_cap ? img_prog_cap : 64;
        while (nc <= id) nc *= 2;
        img_prog* np = realloc(img_progs, (size_t)nc * sizeof *img_progs);
        if (!np) return NULL;
        memset(np + img_prog_cap, 0, (size_t)(nc - img_prog_cap) * sizeof *np);
        img_progs = np;
        img_prog_cap = nc;
    }
    return &img_progs[id];
}

static void img_program_deleted(unsigned id) {
    img_prog* P = img_prog_at(id, 0);
    if (!P) return;
    free(P->u);
    P->u = NULL; P->n = P->cap = 0;
}

static void img_base_from_name(const char* name, char* out, size_t cap) {
    size_t n = strlen(name);
    for (size_t i = 0; i < n; i++) if (name[i] == '[') { n = i; break; }
    if (n >= 5 && !memcmp(name + n - 5, "_xs_w", 5)) n -= 5;
    if (n >= cap) n = cap - 1;
    memcpy(out, name, n);
    out[n] = 0;
}

static void img_program_linked(unsigned prog) {
    img_prog* P = img_prog_at(prog, 1);
    if (!P) return;
    free(P->u);
    P->u = NULL; P->n = 0; P->cap = 0;
    int ok = 0;
    RP(glGetProgramiv, void (*)(unsigned, unsigned, int*))(prog, 0x8B82, &ok);
    if (!ok) return;
    { const char* ble = getenv("GLX_SAMP_LOG");
      if (ble && ble[0] && ble[0] != '0') {
        int nb = 0; RP(glGetProgramiv, void (*)(unsigned, unsigned, int*))(prog, 0x8A36, &nb);
        typedef void (*P_gabn)(unsigned, unsigned, int, int*, char*);
        typedef void (*P_ggubi)(unsigned, unsigned, unsigned, int*);
        P_gabn gabn = (P_gabn)dlsym(G_mali, "glGetActiveUniformBlockName");
        P_ggubi ggubi = (P_ggubi)dlsym(G_mali, "glGetActiveUniformBlockiv");
        for (int bi = 0; bi < nb && gabn && ggubi; bi++) {
          char nm[128] = {0}; int ln = 0, bd = -1;
          gabn(prog, (unsigned)bi, 120, &ln, nm);
          ggubi(prog, (unsigned)bi, 0x8A3F, &bd);
          fprintf(stderr, "[blocklog] prog=%d block=%d name=%s binding=%d\n", prog, bi, nm, bd);
        }
      }
    }
    int nact = 0;
    RP(glGetProgramiv, void (*)(unsigned, unsigned, int*))(prog, 0x8B86, &nact);
    if (nact <= 0) return;
    for (int i = 0; i < nact; i++) {
        char name[128] = {0};
        int len = 0, size = 0;
        unsigned type = 0;
        RP(glGetActiveUniform, void (*)(unsigned, unsigned, int, int*, int*, unsigned*, char*))(
            prog, (unsigned)i, (int)sizeof name, &len, &size, &type, name);
        if (!name[0] || size <= 0) continue;
        int is_img = img_is_image_type(type);
        if (is_img && !strcmp(name, "xs_mrt_img")) continue;
        gl_img_decl* rec = NULL;
        if (is_img) {
            rec = gl_img_decl_lookup(name);
        } else {
            /* Multiple shaders can declare the same image name; pick the
             * lowered record matching this active sampler's GL type. */
            for (int k = gl_img_ndecls - 1; k >= 0; k--)
                if (!strcmp(gl_img_decls[k].name, name) && gl_img_decls[k].converted &&
                    gl_img_decls[k].sampler_type == type) { rec = &gl_img_decls[k]; break; }
        }
        int is_lowered = !is_img && rec && rec->converted && rec->sampler_type == type;
        if (!is_img && !is_lowered) {
            const char* sle = getenv("GLX_SAMP_LOG");
            if (sle && sle[0] && sle[0] != '0' && type >= 0x8B5A && type <= 0x8DD8) {
                int l2 = RP(glGetUniformLocation, CC_gul)(prog, name);
                int uv = -1;
                if (l2 >= 0) RP(glGetUniformiv, void (*)(unsigned, int, int*))(prog, l2, &uv);
                fprintf(stderr, "[samplog] prog=%d name=%s type=0x%x loc=%d val=%d\n", prog, name, type, l2, uv);
            }
            continue;
        }
        int loc = RP(glGetUniformLocation, CC_gul)(prog, name);
        if (loc < 0) continue;
        if (P->n >= P->cap) {
            int nc = P->cap ? P->cap * 2 : 8;
            img_uni* nu = realloc(P->u, (size_t)nc * sizeof *nu);
            if (!nu) break;
            P->u = nu; P->cap = nc;
        }
        img_uni* e = &P->u[P->n];
        memset(e, 0, sizeof *e);
        e->loc = loc;
        e->size = size > 32 ? 32 : size;
        img_base_from_name(name, e->base, sizeof e->base);
        if (is_lowered) {
            e->kind = 1;
            e->target = rec->sampler_target;
            e->size = 1;
            e->phys[0] = rec->sampler_unit >= 0 ? rec->sampler_unit : 0;
            e->logical[0] = rec->def_unit;
        } else {
            e->kind = 0;
            for (int k = 0; k < e->size; k++) {
                int p = -1;
                RP(glGetUniformiv, void (*)(unsigned, int, int*))(prog, loc + k, &p);
                e->phys[k] = p >= 0 ? p : 0;
                e->logical[k] = rec ? rec->def_unit : 0;
            }
        }
        P->n++;
    }
    if (P->n > 0) img_any = 1;
}

static int img_try_uniform(unsigned prog, int loc, int count, const int* vals) {
    if (!img_any || loc < 0 || count <= 0 || !vals) return 0;
    img_prog* P = img_prog_at(prog, 0);
    if (!P || !P->n) return 0;
    int touched = 0;
    for (int i = 0; i < count; i++) {
        int l = loc + i;
        img_uni* host = NULL;
        int idx = -1;
        for (int j = 0; j < P->n; j++) {
            img_uni* e = &P->u[j];
            if (l >= e->loc && l < e->loc + e->size) { host = e; idx = l - e->loc; break; }
        }
        if (!host || idx < 0 || idx >= host->size) continue;
        touched = 1;
        host->logical[idx] = vals[i];
        for (int j = 0; j < P->n; j++) {
            img_uni* o = &P->u[j];
            if (o != host && idx < o->size && o->loc != host->loc && !strcmp(o->base, host->base))
                o->logical[idx] = vals[i];
        }
    }
    return touched;
}

static void img_record_binding(unsigned unit, unsigned tex, int level, unsigned char layered,
                               int layer, unsigned access, unsigned format) {
    if (unit >= 64) return;
    img_shadow[unit].tex = tex;
    img_shadow[unit].level = level;
    img_shadow[unit].layered = layered;
    img_shadow[unit].layer = layer;
    img_shadow[unit].access = access;
    img_shadow[unit].format = format;
    img_shadow[unit].valid = 1;
    img_mirrored[unit].valid = 0;
}

static void img_shadow_meta(unsigned unit, unsigned tgt, unsigned ifmt, int w, int h) {
    if (unit >= 64) return;
    img_shadow[unit].tgt = tgt; img_shadow[unit].tifmt = ifmt; img_shadow[unit].tw = w; img_shadow[unit].th = h;
}
static int dbg_env_on(const char* name) { const char* e = getenv(name); return e && e[0] && e[0] != '0'; }
static unsigned img_skip_mask(void) {
    static int cached = -1; static unsigned m;
    if (cached < 0) { const char* e = getenv("GLX_IMG_SKIP"); cached = 1; m = (e && e[0]) ? (unsigned)strtoul(e, NULL, 0) : 0; }
    return m;
}
static int img_fbo_atts(unsigned* out, int max) {
    int n = 0;
    if (!G_mali) return 0;
    typedef void (*GI)(unsigned, int*);
    typedef void (*GFAP)(unsigned, unsigned, unsigned, int*);
    static GI gi; static GFAP gfap;
    if (!gi) gi = (GI)dlsym(G_mali, "glGetIntegerv");
    if (!gfap) gfap = (GFAP)dlsym(G_mali, "glGetFramebufferAttachmentParameteriv");
    if (!gi || !gfap) return 0;
    int fb = 0; gi(0x8CA6, &fb);
    if (!fb) return 0;
    static const unsigned atts[] = {0x8CE0,0x8CE1,0x8CE2,0x8CE3,0x8CE4,0x8CE5,0x8CE6,0x8CE7,0x8D00,0x8D20,0x821A};
    for (unsigned ai = 0; ai < sizeof atts/sizeof atts[0] && n < max; ai++) {
        int ty = 0, nm = 0;
        gfap(0x8D40, atts[ai], 0x8CD0, &ty);
        if (ty != 0x1702) continue;                           /* GL_TEXTURE */
        gfap(0x8D40, atts[ai], 0x8CD1, &nm);
        if (nm > 0) out[n++] = (unsigned)nm;
    }
    return n;
}
static unsigned img_samp_bound_tex[64];
static unsigned img_samp_bound_target[64];
/* Reissue image bindings only when shadow/mirrored state differs, following
 * Mesa's state-atom bind-on-change approach (st_atom_image.c/st_atom_texture.c). */
static void img_prepare_draw(void) {
    glx_fb_flush_pending();
    if (!img_any) return;
    static int no_prep = -1;
    if (no_prep < 0) no_prep = dbg_env_on("GLX_NO_IMG_PREP");
    if (no_prep) return;
    static int ilog_on = -1;
    if (ilog_on < 0) { const char* e = getenv("GLX_IMGLOG"); ilog_on = e && e[0] && e[0] != '0'; }
    unsigned prog = glx_cur_prog;
    if (!prog) return;
    img_prog* P = img_prog_at(prog, 0);
    if (!P || !P->n) return;
    typedef void (*F_bit)(unsigned, unsigned, int, unsigned char, int, unsigned, unsigned);
    static F_bit real;
    if (!real && G_mali) real = (F_bit)dlsym(G_mali, "glBindImageTexture");
    if (!real) return;
    for (int i = 0; i < P->n; i++) {
        img_uni* e = &P->u[i];
        for (int k = 0; k < e->size; k++) {
            int phys = e->phys[k];
            if (phys < 0 || phys >= 64) continue;
            int log = e->logical[k];
            if (e->kind == 1) {
                unsigned want_tex = 0;
                if (log >= 0 && log < 64 && img_shadow[log].valid) {
                    want_tex = img_shadow[log].tex;
                    if (want_tex && tv_is_view(want_tex)) { tv_view* vv = tv_view_find(want_tex); tv_sync_views_for(vv->orig); want_tex = vv->orig; }
                    else if (want_tex) tv_sync_views_for(want_tex);
                }
                if (img_samp_bound_tex[phys] != want_tex || img_samp_bound_target[phys] != e->target) {
                    unsigned at = xs_state_active();
                    int dbg = gl_erchk_on();
                    if (dbg) gl_errclr();
                    RP(glActiveTexture, F_ui)(0x84C0 + (unsigned)phys);
                    RP(glBindTexture, F_uiui)(e->target, want_tex);
                    RP(glActiveTexture, F_ui)(at);
                    if (dbg) { unsigned er = RP(glGetError, unsigned (*)(void))(); if (er) fprintf(stderr, "[errchk] img_samp phys=%d tgt=0x%x tex=%u base=%s err=0x%x\n", phys, e->target, want_tex, e->base, er); }
                    img_samp_bound_tex[phys] = want_tex;
                    img_samp_bound_target[phys] = e->target;
                }
                continue;
            }
            img_bind_state want;
            if (log >= 0 && log < 64 && img_shadow[log].valid) {
                want = img_shadow[log];
            } else {
                memset(&want, 0, sizeof want);
                want.access = 0x88BA;
                want.format = 0x8058;
            }
            want.valid = 1;
            if (want.tex) {
                tv_view* vv = tv_view_find(want.tex);
                if (vv) {
                    unsigned fatt[16]; int nfa = img_fbo_atts(fatt, 16), conf = 0;
                    for (int fi = 0; fi < nfa; fi++) if (fatt[fi] == vv->orig) { conf = 1; break; }
                    if (conf && tv_ensure_storage(vv)) {
                        if (vv->numlayers == 1) want.layered = 0;
                        vv->dirty = 1;
                    } else {
                        want.tex = vv->orig;
                        want.level += vv->minlevel;
                        if (vv->numlayers == 1) want.layered = 0;
                        want.layer += vv->minlayer;
                        tv_sync_views_for(want.tex);
                    }
                    if (!want.format) want.format = vv->ifmt;
                } else {
                    tv_sync_views_for(want.tex);
                }
            }
            { const char* m5 = getenv("GLX_IMG5_MODE");
              if (m5 && phys == 5) {
                if (!strcmp(m5, "replace")) { want.tex = 121; want.level = 0; want.layered = 1; want.layer = 0; }
                else if (!strcmp(m5, "layered")) { want.layered = 1; want.layer = 0; }
              }
            }
            img_bind_state* cur = &img_mirrored[phys];
            if (cur->valid && cur->tex == want.tex && cur->level == want.level &&
                cur->layered == want.layered && cur->layer == want.layer &&
                cur->access == want.access && cur->format == want.format)
                continue;
            int dbg = gl_erchk_on();
            if (dbg) gl_errclr();
            unsigned bfmt = gl_map_es_image_format(want.format);
            if (ilog_on) fprintf(stderr, "[imglog] prog=%d base=%s log=%d phys=%d tex=%u tgt=0x%x tifmt=0x%x %dx%d lvl=%d lay=%d layer=%d acc=0x%x fmt=0x%x->0x%x\n", prog, e->base, log, phys, want.tex, want.tgt, want.tifmt, want.tw, want.th, want.level, want.layered, want.layer, want.access, want.format, bfmt);
            if ((img_skip_mask() >> (unsigned)phys) & 1u) { *cur = want; cur->valid = 1; continue; }
            real((unsigned)phys, want.tex, want.level, (unsigned char)want.layered,
                 want.layer, want.access, bfmt);
            if (dbg) { unsigned er = RP(glGetError, unsigned (*)(void))(); if (er) fprintf(stderr, "[errchk] img_bind phys=%d tex=%u tgt=0x%x ifmt=0x%x %dx%d lvl=%d lay=%d layer=%d acc=0x%x fmt=0x%x base=%s err=0x%x\n", phys, want.tex, want.tgt, want.tifmt, want.tw, want.th, want.level, want.layered, want.layer, want.access, want.format, e->base, er); }
            *cur = want;
            cur->valid = 1;
        }
    }
}

static void gl_texture_deleted_notify(unsigned tex) {
    if (!tex) return;
    unsigned dead[64]; int nd = 0;
    dead[nd++] = tex;
    for (int i = 0; i < tv_nviews && nd < 64; i++)
        if (tv_views[i].orig == tex) dead[nd++] = tv_views[i].view;
    for (int i = 0; i < 64; i++) {
        if (img_shadow[i].valid) {
            unsigned bt = img_shadow[i].tex;
            for (int k = 0; k < nd; k++) if (bt == dead[k]) { memset(&img_shadow[i], 0, sizeof img_shadow[i]); break; }
        }
        if (img_mirrored[i].valid) {
            unsigned bt = img_mirrored[i].tex;
            for (int k = 0; k < nd; k++) if (bt == dead[k]) { memset(&img_mirrored[i], 0, sizeof img_mirrored[i]); break; }
        }
        unsigned st = img_samp_bound_tex[i];
        if (st) for (int k = 0; k < nd; k++)
            if (st == dead[k]) { img_samp_bound_tex[i] = 0; img_samp_bound_target[i] = 0; break; }
    }
    tv_view_remove(tex);
    for (int i = 0; i < tv_n; i++)
        if (tv_tab[i].tex == tex) { tv_tab[i] = tv_tab[--tv_n]; break; }
    /* Texture parameter shadows are keyed by object name; reset them so a
     * recycled name never inherits a previous texture's level range. */
    memset(tv_lvl_tab, 0, sizeof tv_lvl_tab);
}


GLC void glUniform1i(int loc, int v) {
    unsigned prog = glx_cur_prog;
    if (prog > 0 && img_try_uniform(prog, loc, 1, &v)) return;
    RP(glUniform1i, UD_i1)(loc, v);
}
GLC void glUniform1iv(int loc, int count, const int* v) {
    unsigned prog = glx_cur_prog;
    if (prog > 0 && img_try_uniform(prog, loc, count, v)) return;
    RP(glUniform1iv, void (*)(int, int, const int*))(loc, count, v);
}
GLC int glGetUniformLocation(unsigned prog, const char* name) {
    return RP(glGetUniformLocation, CC_gul)(prog, name);
}

/* Desktop GL permits attaching multiple shader objects of the same stage;
 * they are logically combined at link time.  GLES rejects attaching a second
 * shader of the same type, so keep the additional ones pending and merge each
 * duplicate stage group into one source before linking. */
typedef struct {
    unsigned att[16];     /* all app-attached shader objects, in order */
    int n;
    unsigned merged[8];   /* merged shaders currently attached to Mali */
    int nmerged;
} cm_prog;
static cm_prog* cm_pr;
static unsigned cm_pr_cap;

static cm_prog* cm_prog_get(unsigned prog) {
    if (prog == 0 || prog >= (1u << 20)) return NULL;
    if (prog >= cm_pr_cap) {
        unsigned nc = cm_pr_cap ? cm_pr_cap : 64;
        while (nc <= prog) nc *= 2;
        cm_prog* np = realloc(cm_pr, (size_t)nc * sizeof *cm_pr);
        if (!np) return NULL;
        memset(np + cm_pr_cap, 0, (size_t)(nc - cm_pr_cap) * sizeof *np);
        cm_pr = np; cm_pr_cap = nc;
    }
    return &cm_pr[prog];
}

/* Snapshot uniform initializers at link time: applications may detach and
 * delete shader objects after linking, so glGetAttachedShaders() cannot be
 * used at first glUseProgram(). */
static void ud_link_program(unsigned prog) {
    if (prog >= UD_MAX_PROG) return;
    free(ud_prog[prog]);
    ud_prog[prog] = NULL;
    ud_prog_n[prog] = 0;
    ud_done[prog] = 0;
    if (!ud_n) return;
    cm_prog* P = cm_prog_get(prog);
    unsigned sh[32];
    int nsh = 0;
    if (P) for (int i = 0; i < P->n && nsh < 32; i++) sh[nsh++] = P->att[i];
    int cnt = 0;
    for (int i = 0; i < nsh; i++)
        for (int k = 0; k < ud_n; k++)
            if (ud_tab[k].sh == sh[i]) cnt++;
    if (!cnt) return;
    ud_init* arr = calloc((size_t)cnt, sizeof *arr);
    if (!arr) return;
    int ci = 0;
    for (int i = 0; i < nsh; i++)
        for (int k = 0; k < ud_n; k++)
            if (ud_tab[k].sh == sh[i] && ci < cnt) {
                memcpy(arr[ci].type, ud_tab[k].type, sizeof arr[ci].type);
                memcpy(arr[ci].name, ud_tab[k].name, sizeof arr[ci].name);
                memcpy(arr[ci].val, ud_tab[k].val, sizeof arr[ci].val);
                arr[ci].count = ud_tab[k].count;
                ci++;
            }
    ud_prog[prog] = arr;
    ud_prog_n[prog] = (unsigned short)cnt;
}

static int cm_shader_type(unsigned sh) {
    int ty = 0;
    RP(glGetShaderiv, void (*)(unsigned, unsigned, int*))(sh, 0x8B4F, &ty);
    return ty;
}

static void cm_restore(unsigned prog) {
    cm_prog* P = cm_prog_get(prog);
    if (!P || !P->nmerged) return;
    for (int m = 0; m < P->nmerged; m++) {
        unsigned ms = P->merged[m];
        int ty = cm_shader_type(ms);
        RP(glDetachShader, F_uiui)(prog, ms);
        for (int i = 0; i < P->n; i++) {
            if (cm_shader_type(P->att[i]) == ty) {
                RP(glAttachShader, F_uiui)(prog, P->att[i]);
                break;
            }
        }
        glDeleteShader(ms);
    }
    P->nmerged = 0;
}

static void cm_program_deleted(unsigned prog) {
    cm_prog* P = cm_pr && prog < cm_pr_cap ? &cm_pr[prog] : NULL;
    if (!P) return;
    for (int m = 0; m < P->nmerged; m++) {
        RP(glDetachShader, F_uiui)(prog, P->merged[m]);
        glDeleteShader(P->merged[m]);
    }
    P->nmerged = 0;
    P->n = 0;
}

typedef struct {
    char* s;
    size_t n;
    char* key;      /* declared variable name for cross-object dedup */
    int has_layout;
} cm_chunk;

typedef struct {
    cm_chunk* v;
    int n, cap;
} cm_chunks;

static int cm_is_ident(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static int cm_has_word(const char* s, size_t n, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= n; i++)
        if (!memcmp(s + i, w, wl) &&
            (i == 0 || !cm_is_ident(s[i - 1])) &&
            (i + wl == n || !cm_is_ident(s[i + wl]))) return 1;
    return 0;
}

static int cm_starts_word(const char* s, size_t n, const char* w) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    size_t wl = strlen(w);
    return i + wl <= n && !memcmp(s + i, w, wl) &&
           (i + wl == n || !cm_is_ident(s[i + wl]));
}

static char* cm_dup_key(const char* s, size_t n) {
    char* k = malloc(n + 1);
    if (!k) return NULL;
    memcpy(k, s, n);
    k[n] = 0;
    return k;
}

static void cm_chunks_free(cm_chunks* c) {
    for (int i = 0; i < c->n; i++) {
        free(c->v[i].s);
        free(c->v[i].key);
    }
    free(c->v);
    c->v = NULL;
    c->n = c->cap = 0;
}

static int cm_chunk_push(cm_chunks* c, const char* s, size_t n, char* key, int has_layout) {
    if (c->n >= c->cap) {
        int nc = c->cap ? c->cap * 2 : 16;
        cm_chunk* nv = realloc(c->v, (size_t)nc * sizeof *nv);
        if (!nv) { free(key); return 0; }
        c->v = nv;
        c->cap = nc;
    }
    char* d = malloc(n + 1);
    if (!d) { free(key); return 0; }
    memcpy(d, s, n);
    d[n] = 0;
    c->v[c->n].s = d;
    c->v[c->n].n = n;
    c->v[c->n].key = key;
    c->v[c->n].has_layout = has_layout;
    c->n++;
    return 1;
}

static int cm_same_text(const cm_chunk* c, const char* s, size_t n) {
    size_t al = c->n, bl = n;
    while (al && (c->s[al-1]=='\n' || c->s[al-1]=='\r' || c->s[al-1]==' ' || c->s[al-1]=='\t')) al--;
    while (bl && (s[bl-1]=='\n' || s[bl-1]=='\r' || s[bl-1]==' ' || s[bl-1]=='\t')) bl--;
    size_t ai = 0, bi = 0;
    while (ai < al && (c->s[ai]==' ' || c->s[ai]=='\t')) ai++;
    while (bi < bl && (s[bi]==' ' || s[bi]=='\t')) bi++;
    return al - ai == bl - bi && !memcmp(c->s + ai, s + bi, al - ai);
}

static int cm_add_unique_text(cm_chunks* c, const char* s, size_t n) {
    for (int i = 0; i < c->n; i++)
        if (cm_same_text(&c->v[i], s, n)) return 1;
    return cm_chunk_push(c, s, n, NULL, 0);
}

static size_t cm_skip_layout(const char* s, size_t n, size_t i) {
    size_t j = i + 6;
    while (j < n && (s[j]==' ' || s[j]=='\t' || s[j]=='\r' || s[j]=='\n')) j++;
    if (j < n && s[j] == '(') {
        int d = 1;
        j++;
        while (j < n && d) {
            if (s[j] == '(') d++;
            else if (s[j] == ')') d--;
            j++;
        }
    }
    return j;
}

/* A top-level declaration with a non-layout '(' is a function prototype. */
static int cm_is_proto(const char* s, size_t n) {
    for (size_t i = 0; i < n; ) {
        if (s[i]=='/' && i+1<n && s[i+1]=='/') {
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (s[i]=='/' && i+1<n && s[i+1]=='*') {
            i += 2;
            while (i+1<n && !(s[i]=='*' && s[i+1]=='/')) i++;
            i = i+1<n ? i+2 : n;
            continue;
        }
        if (s[i]=='l' && i+6<=n && !memcmp(s+i, "layout", 6) &&
            (i==0 || !cm_is_ident(s[i-1])) && (i+6==n || !cm_is_ident(s[i+6]))) {
            i = cm_skip_layout(s, n, i);
            continue;
        }
        if (s[i] == '(') return 1;
        i++;
    }
    return 0;
}

static char* cm_decl_key(const char* s, size_t n) {
    size_t e = n;
    while (e && (s[e-1]==';' || s[e-1]==' ' || s[e-1]=='\t' || s[e-1]=='\r' || s[e-1]=='\n')) e--;
    if (e && s[e-1] == ']') {
        size_t b = e - 1;
        while (b && s[b] != '[') b--;
        if (b) {
            e = b;
            while (e && (s[e-1]==' ' || s[e-1]=='\t')) e--;
        }
    }
    size_t b = e;
    while (b && cm_is_ident(s[b-1])) b--;
    if (b == e || (s[b] >= '0' && s[b] <= '9')) return NULL;
    return cm_dup_key(s + b, e - b);
}

static int cm_add_decl(cm_chunks* body, const char* s, size_t n) {
    int has_brace = 0;
    for (size_t i = 0; i < n; ) {
        if (s[i]=='/' && i+1<n && s[i+1]=='/') {
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (s[i]=='/' && i+1<n && s[i+1]=='*') {
            i += 2;
            while (i+1<n && !(s[i]=='*' && s[i+1]=='/')) i++;
            i = i+1<n ? i+2 : n;
            continue;
        }
        if (s[i] == '{') { has_brace = 1; break; }
        i++;
    }
    if (has_brace || cm_starts_word(s, n, "precision") || cm_starts_word(s, n, "invariant"))
        return cm_add_unique_text(body, s, n);
    if (cm_is_proto(s, n))
        return cm_add_unique_text(body, s, n);

    char* key = cm_decl_key(s, n);
    if (!key) return cm_add_unique_text(body, s, n);
    int has_layout = cm_has_word(s, n, "layout");
    int has_init = (memchr(s, '=', n) != NULL);
    for (int i = 0; i < body->n; i++) {
        if (body->v[i].key && !strcmp(body->v[i].key, key)) {
            int old_init = (memchr(body->v[i].s, '=', body->v[i].n) != NULL);
            int new_score = has_layout * 2 + has_init;
            int old_score = body->v[i].has_layout * 2 + old_init;
            if (new_score > old_score) {
                char* d = malloc(n + 1);
                if (d) {
                    memcpy(d, s, n);
                    d[n] = 0;
                    free(body->v[i].s);
                    body->v[i].s = d;
                    body->v[i].n = n;
                    body->v[i].has_layout = has_layout;
                }
            }
            free(key);
            return 1;
        }
    }
    return cm_chunk_push(body, s, n, key, has_layout);
}

/* Split a GLSL source into top-level declarations/definitions. Shader objects
 * can be minified (all declarations on one line), so a line-based pass cannot
 * deduplicate declarations when multiple same-stage objects are merged. */
static int cm_scan_source(const char* src, cm_chunks* headers, cm_chunks* body) {
    const char* p = src;
    const char* e = src + strlen(src);
    int bol = 1;
    while (p < e) {
        for (;;) {
            if (p >= e) break;
            char c = *p;
            if (c == '\n') { bol = 1; p++; continue; }
            if (c == ' ' || c == '\t' || c == '\r') { p++; continue; }
            if (c == '/' && p+1 < e && p[1] == '/') {
                while (p < e && *p != '\n') p++;
                continue;
            }
            if (c == '/' && p+1 < e && p[1] == '*') {
                p += 2;
                while (p+1 < e && !(*p == '*' && p[1] == '/')) {
                    if (*p == '\n') bol = 1;
                    p++;
                }
                if (p+1 < e) p += 2;
                continue;
            }
            break;
        }
        if (p >= e) break;
        if (bol && *p == '#') {
            const char* q = p;
            while (q < e && *q != '\n') {
                if (*q == '\\' && q+1 < e && q[1] == '\n') q += 2;
                else q++;
            }
            size_t ll = (size_t)(q - p);
            const char* t = p + 1;
            while (t < q && (*t == ' ' || *t == '\t')) t++;
            int is_ver = t + 7 <= q && !memcmp(t, "version", 7) &&
                         (t + 7 == q || !cm_is_ident(t[7]));
            int is_ext = t + 9 <= q && !memcmp(t, "extension", 9) &&
                         (t + 9 == q || !cm_is_ident(t[9]));
            if (!cm_add_unique_text((is_ver || is_ext) ? headers : body, p, ll))
                return 0;
            p = q;
            if (p < e && *p == '\n') p++;
            bol = 1;
            continue;
        }
        const char* cs = p;
        int brace = 0, paren = 0, brack = 0;
        while (p < e) {
            char c = *p;
            if (c == '/' && p+1 < e && p[1] == '/') {
                while (p < e && *p != '\n') p++;
                continue;
            }
            if (c == '/' && p+1 < e && p[1] == '*') {
                p += 2;
                while (p+1 < e && !(*p == '*' && p[1] == '/')) p++;
                if (p+1 < e) p += 2;
                continue;
            }
            if (c == '"') {
                p++;
                while (p < e && *p != '"') {
                    if (*p == '\\' && p+1 < e) p++;
                    p++;
                }
                if (p < e) p++;
                continue;
            }
            if (c == '(') paren++;
            else if (c == ')' && paren > 0) paren--;
            else if (c == '[') brack++;
            else if (c == ']' && brack > 0) brack--;
            else if (c == '{' && paren == 0 && brack == 0) brace++;
            else if (c == '}' && paren == 0 && brack == 0) {
                if (brace > 0) brace--;
                if (brace == 0) {
                    p++;
                    const char* q = p;
                    while (q < e && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
                    if (q < e && *q == ';') p = q + 1;
                    break;
                }
            } else if (c == ';' && brace == 0 && paren == 0 && brack == 0) {
                p++;
                break;
            }
            p++;
        }
        size_t cl = (size_t)(p - cs);
        if (cl && !cm_add_decl(body, cs, cl)) return 0;
        bol = 0;
    }
    return 1;
}

static unsigned cm_merge_group(unsigned prog, unsigned* grp, int ng) {
    cm_chunks headers = {0}, body = {0};
    for (int i = 0; i < ng && i < 16; i++) {
        char* src = sh_get_dup(grp[i]);
        if (!src) continue;
        int ok = cm_scan_source(src, &headers, &body);
        free(src);
        if (!ok) {
            cm_chunks_free(&headers);
            cm_chunks_free(&body);
            return 0;
        }
    }
    size_t total = 1;
    for (int i = 0; i < headers.n; i++) total += headers.v[i].n + 1;
    for (int i = 0; i < body.n; i++) total += body.v[i].n + 1;
    char* comb = malloc(total);
    if (!comb) {
        cm_chunks_free(&headers);
        cm_chunks_free(&body);
        return 0;
    }
    size_t on = 0;
    for (int i = 0; i < headers.n; i++) {
        memcpy(comb + on, headers.v[i].s, headers.v[i].n);
        on += headers.v[i].n;
        comb[on++] = '\n';
    }
    for (int i = 0; i < body.n; i++) {
        memcpy(comb + on, body.v[i].s, body.v[i].n);
        on += body.v[i].n;
        comb[on++] = '\n';
    }
    comb[on] = 0;
    cm_chunks_free(&headers);
    cm_chunks_free(&body);

    int ty = cm_shader_type(grp[0]);
    unsigned ns = RP(glCreateShader, unsigned (*)(unsigned))(ty ? (unsigned)ty : 0x8B30);
    if (!ns) { free(comb); return 0; }
    const char* csrc = comb;
    glShaderSource(ns, 1, &csrc, NULL);
    glCompileShader(ns);
    int ok = 0;
    RP(glGetShaderiv, void (*)(unsigned, unsigned, int*))(ns, 0x8B81, &ok);
    free(comb);
    if (!ok) { glDeleteShader(ns); return 0; }
    RP(glDetachShader, F_uiui)(prog, grp[0]);
    RP(glAttachShader, F_uiui)(prog, ns);
    return ns;
}

static int cm_note_attach(unsigned prog, unsigned sh) {
    cm_prog* P = cm_prog_get(prog);
    if (!P) return 1;
    int ty = cm_shader_type(sh);
    int dup_type = 0;
    for (int i = 0; i < P->n; i++)
        if (cm_shader_type(P->att[i]) == ty) { dup_type = 1; break; }
    int dup_id = 0;
    for (int i = 0; i < P->n; i++)
        if (P->att[i] == sh) { dup_id = 1; break; }
    if (!dup_id && P->n < 16) P->att[P->n++] = sh;
    return dup_type ? 0 : 1;
}

static void cm_note_detach(unsigned prog, unsigned sh) {
    cm_prog* P = cm_pr && prog < cm_pr_cap ? &cm_pr[prog] : NULL;
    if (!P) return;
    for (int i = 0; i < P->n; i++)
        if (P->att[i] == sh) { P->att[i] = P->att[--P->n]; break; }
}

static void glx_program_link_maywrite(unsigned prog) {
    int mw = 0;
    cm_prog* P = cm_prog_get(prog);
    if (P) {
        for (int i = 0; i < P->n; i++)
            if (glx_bitbuf_get(glx_sh_mw, glx_sh_mw_cap, P->att[i])) { mw = 1; break; }
    }
    glx_bitbuf_set(&glx_pr_mw, &glx_pr_mw_cap, prog, mw);
}
static int glx_prog_maywrite(unsigned prog) {
    return glx_bitbuf_get(glx_pr_mw, glx_pr_mw_cap, prog);
}

static void cm_prepare(unsigned prog) {
    cm_restore(prog);
    cm_prog* P = cm_prog_get(prog);
    if (!P) return;
    int seen[16], nseen = 0;
    for (int i = 0; i < P->n; i++) {
        int ty = cm_shader_type(P->att[i]);
        int have = 0;
        for (int k = 0; k < nseen; k++) if (seen[k] == ty) have = 1;
        if (have || !ty) continue;
        if (nseen < 16) seen[nseen++] = ty;
        unsigned grp[16]; int ng = 0;
        for (int j = i; j < P->n && ng < 16; j++)
            if (cm_shader_type(P->att[j]) == ty) grp[ng++] = P->att[j];
        if (ng < 2 || P->nmerged >= 8) continue;
        unsigned ns = cm_merge_group(prog, grp, ng);
        if (ns) P->merged[P->nmerged++] = ns;
    }
}

static void xb_forget(unsigned p);
GLC void glDeleteProgram(unsigned p) {
    xb_forget(p);
    glx_bitbuf_set(&glx_pr_mw, &glx_pr_mw_cap, p, 0);
    ud_program_deleted(p);
    cm_program_deleted(p);
    mrt_program_deleted(p);
    img_program_deleted(p);
    cc_forget(p); dsb_on_delete(p);
    sh_life_program_deleted(p);
    xs_vp_program_deleted(p);
    RP(glDeleteProgram, F_ui)(p);
}
GLC void glUseProgram(unsigned p) {
    if (shim_p_on()) shim_p_use++;
    xs_vp_install();
    /* Same-program fast path follows Mesa state-set dedup (st_validate_state
     * in src/mesa/state_tracker/st_util.h:119): skip if still active. */
    if (p && p < 4096 && p == glx_cur_prog && xs_prog_done[p]) return;
    cc_prog = p; ad_install(); dl_install();
    glx_cur_prog = p;
    if (shim_p_on()) shim_p_use_native++;
    RP(glUseProgram, F_ui)(p); dsb_on_use(p); cc_apply();
    if (p) ud_apply(p);
    xs_bind_uniforms(p);
}

/* ===== F) Texture 1D Emulation & Buffer Reading Functions ===== */

GLC void glTexImage1D(unsigned target, int level, int ifmt, int w, int border,
                      unsigned fmt, unsigned type, const void* px) {
    RP(glTexImage2D, F_teximg)(t1d(target), level, ifmt, w, 1, border, fmt, type, px);
}

GLC void glTexSubImage1D(unsigned target, int level, int xo, int w,
                         unsigned fmt, unsigned type, const void* px) {
    RP(glTexSubImage2D, F_teximg)(t1d(target), level, xo, 0, w, 1, fmt, type, px);
}
typedef void (*T1_pi)(unsigned, unsigned, int);
typedef void (*T1_pf)(unsigned, unsigned, float);
typedef void (*T1_piv)(unsigned, unsigned, const int*);
typedef void (*T1_pfv)(unsigned, unsigned, const float*);
typedef void (*T1_giv)(unsigned, unsigned, int*);
typedef void (*T1_gfv)(unsigned, unsigned, float*);
typedef void (*T1_gm)(unsigned);
typedef void (*T1_lvi)(unsigned, int, unsigned, int*);
typedef void (*T1_lvf)(unsigned, int, unsigned, float*);
typedef void (*T1_cti2)(unsigned, int, unsigned, int, int, int, int, int);
typedef void (*T1_ctsi2)(unsigned, int, int, int, int, int, int, int);
typedef void (*T1_ts2)(unsigned, int, unsigned, int, int);

GLC void glTexParameteri(unsigned t, unsigned p, int v)           { if (p == 0x9580) return; RP(glTexParameteri, T1_pi)(t1d(t), p, v); }
GLC void glTexParameterf(unsigned t, unsigned p, float v)         { if (p == 0x9580) return; RP(glTexParameterf, T1_pf)(t1d(t), p, v); }
GLC void glTexParameteriv(unsigned t, unsigned p, const int* v) {
    if (p == 0x9580) return;
    if (p == 0x8E46) {                                   /* SWIZZLE_RGBA -> R,G,B,A separated */
        for (int k = 0; k < 4; k++) RP(glTexParameteri, T1_pi)(t1d(t), 0x8E42 + k, v[k]);
        return;
    }
    RP(glTexParameteriv, T1_piv)(t1d(t), p, v);
}
GLC void glTexParameterfv(unsigned t, unsigned p, const float* v) { if (p == 0x9580) return; RP(glTexParameterfv, T1_pfv)(t1d(t), p, v); }
GLC void glGetTexParameteriv(unsigned t, unsigned p, int* v)      { if (p == 0x9580) { *v = 0x9584; return; } RP(glGetTexParameteriv, T1_giv)(t1d(t), p, v); }
GLC void glGetTexParameterfv(unsigned t, unsigned p, float* v)    { if (p == 0x9580) { *v = (float)0x9584; return; } RP(glGetTexParameterfv, T1_gfv)(t1d(t), p, v); }
GLC void glGenerateMipmap(unsigned t)                             { if (ml_on()) fprintf(stderr, "[mem] mipmap tgt=0x%x rss=%ld\n", t, pf_rss_kb()); RP(glGenerateMipmap, T1_gm)(t1d(t)); }


GLC void glGetTexLevelParameteriv(unsigned t, int l, unsigned p, int* v) {
    if (t == 0x0DE0 && p == 0x1001) { *v = 1; return; }
    RP(glGetTexLevelParameteriv, T1_lvi)(t1d(t), l, p, v);
}
GLC void glGetTexLevelParameterfv(unsigned t, int l, unsigned p, float* v) {
    if (t == 0x0DE0 && p == 0x1001) { *v = 1.0f; return; }
    RP(glGetTexLevelParameterfv, T1_lvf)(t1d(t), l, p, v);
}

GLC void glCopyTexImage1D(unsigned t, int level, unsigned ifmt, int x, int y, int w, int border) {
    RP(glCopyTexImage2D, T1_cti2)(t1d(t), level, ifmt, x, y, w, 1, border);
}
GLC void glCopyTexSubImage1D(unsigned t, int level, int xo, int x, int y, int w) {
    RP(glCopyTexSubImage2D, T1_ctsi2)(t1d(t), level, xo, 0, x, y, w, 1);
}
GLC void glTexStorage1D(unsigned t, int levels, unsigned ifmt, int w) {
    RP(glTexStorage2D, T1_ts2)(t1d(t), levels, ifmt, w, 1);
}

typedef void (*F_gtlp)(unsigned, int, unsigned, int*);
typedef void (*F_rdpx)(int, int, int, int, unsigned, unsigned, void*);
typedef void (*F_genfb)(int, unsigned*);
typedef void (*F_delfb)(int, const unsigned*);
typedef void (*F_fbtex)(unsigned, unsigned, unsigned, unsigned, int);
typedef unsigned (*F_chkfb)(unsigned);

GLC void glBindFramebuffer(unsigned target, unsigned fb);

static __thread int gti_failed;

static float gti_h2f(unsigned short h) {
    int s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = ldexpf((float)m, -24);
    else if (e == 31) v = m ? 1.0f / 0.0f : 1.0f / 0.0f;
    else v = ldexpf((float)(m + 1024), e - 25);
    return s ? -v : v;
}

#include "gl_readback.c"

GLC void glGetTexImage(unsigned target, int level, unsigned fmt, unsigned type, void* px) {
    unsigned bq;
    gti_failed = 0;
    target = t1d(target);
    if (target == 0x0DE1) bq = 0x8069;
    else if (target >= 0x8515 && target <= 0x851A) bq = 0x8514;
    else {
        gti_failed = 1;
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glGetTexImage: Unsupported target 0x%x\n", target);
        }
        return;
    }

    int tex = 0, w = 0, h = 0, rfb = 0, pack = 4;
    RP(glGetIntegerv, F_geti)(bq, &tex);
    RP(glGetIntegerv, F_geti)(0x8CAA, &rfb);
    RP(glGetIntegerv, F_geti)(0x0D05, &pack);
    unsigned orig_tex = (unsigned)tex;
    int qlevel = level;
    int attach_layer = -1;
    unsigned attach_target = target;
    tv_view* tvv = tex ? tv_view_find((unsigned)tex) : NULL;
    if (tvv) {
        orig_tex = tvv->orig;
        qlevel = level + tvv->minlevel;
        const tv_info* ti = tv_get(orig_tex);
        if (ti) {
            attach_target = ti->target;
            w = ti->w; h = ti->h;
            if (attach_target == 0x8C1A || attach_target == 0x9009 || attach_target == 0x806F) attach_layer = tvv->minlayer;
            for (int lv = 0; lv < qlevel; lv++) { w = (w + 1) / 2; h = (h + 1) / 2; }
        } else {
            RP(glGetTexLevelParameteriv, F_gtlp)(target, level, 0x1000, &w);
            RP(glGetTexLevelParameteriv, F_gtlp)(target, level, 0x1001, &h);
        }
    } else {
        RP(glGetTexLevelParameteriv, F_gtlp)(target, level, 0x1000, &w);
        RP(glGetTexLevelParameteriv, F_gtlp)(target, level, 0x1001, &h);
    }
    if (!tex || w <= 0 || h <= 0 || !px) { gti_failed = 1; return; }

    unsigned fbo = 0;
    RP(glGenFramebuffers, F_genfb)(1, &fbo);
    glBindFramebuffer(0x8CA8, fbo);
    if (attach_layer >= 0) {
        typedef void (*F_fbtl)(unsigned, unsigned, unsigned, int, int);
        F_fbtl fbtl = (F_fbtl)cs_gp("glFramebufferTextureLayer");
        if (fbtl) fbtl(0x8CA8, 0x8CE0, orig_tex, qlevel, attach_layer);
        else RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, attach_target, orig_tex, qlevel);
    } else {
        RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, attach_target, orig_tex, qlevel);
    }
    if (RP(glCheckFramebufferStatus, F_chkfb)(0x8CA8) != 0x8CD5) {
        gti_failed = 1;
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glGetTexImage: Incomplete FBO\n");
        }
    } else {
        gti_read_fbo(0, 0, w, h, fmt, type, px);
    }
    glBindFramebuffer(0x8CA8, (unsigned)rfb);
    RP(glDeleteFramebuffers, F_delfb)(1, &fbo);
}

GLC void glGetBufferSubData(unsigned target, long offset, long size, void* data) {
    if (size <= 0 || !data) return;
    void* m = RP(glMapBufferRange, F_mapr)(target, offset, size, 0x0001);
    if (!m) {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glGetBufferSubData: glMapBufferRange failed\n");
        }
        return;
    }
    memcpy(data, m, (size_t)size);
    RP(glUnmapBuffer, F_unmap)(target);
}

/* ===== G) glClearBufferData / glClearBufferSubData Over ES 3.1 ===== */

typedef void (*F_gbpi)(unsigned, unsigned, int*);

static int cb_fmt(unsigned f, int* comps, int* bytes) {
    static const struct { unsigned f; unsigned char c, b; } t[] = {
        { 0x8229, 1, 1 }, { 0x822A, 1, 2 }, { 0x822B, 2, 1 }, { 0x822C, 2, 2 },
        { 0x822D, 1, 2 }, { 0x822E, 1, 4 }, { 0x822F, 2, 2 }, { 0x8230, 2, 4 },
        { 0x8231, 1, 1 }, { 0x8232, 1, 1 }, { 0x8233, 1, 2 }, { 0x8234, 1, 2 },
        { 0x8235, 1, 4 }, { 0x8236, 1, 4 },
        { 0x8237, 2, 1 }, { 0x8238, 2, 1 }, { 0x8239, 2, 2 }, { 0x823A, 2, 2 },
        { 0x823B, 2, 4 }, { 0x823C, 2, 4 },
        { 0x8051, 3, 1 }, { 0x8054, 3, 2 }, { 0x881B, 3, 2 }, { 0x8815, 3, 4 },
        { 0x8D7D, 3, 1 }, { 0x8D8F, 3, 1 }, { 0x8D77, 3, 2 }, { 0x8D89, 3, 2 },
        { 0x8D71, 3, 4 }, { 0x8D83, 3, 4 },
        { 0x8058, 4, 1 }, { 0x805B, 4, 2 }, { 0x881A, 4, 2 }, { 0x8814, 4, 4 },
        { 0x8D7C, 4, 1 }, { 0x8D8E, 4, 1 }, { 0x8D76, 4, 2 }, { 0x8D88, 4, 2 },
        { 0x8D70, 4, 4 }, { 0x8D82, 4, 4 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (t[i].f == f) { *comps = t[i].c; *bytes = t[i].b; return 1; }
    return 0;
}

static int cb_fcomps(unsigned f) {
    switch (f) {
    case 0x1903: case 0x8D94: return 1;
    case 0x8227: case 0x8228: return 2;
    case 0x1907: case 0x8D98: return 3;
    case 0x1908: case 0x8D99: return 4;
    }
    return 0;
}

static int cb_tbytes(unsigned t) {
    switch (t) {
    case 0x1400: case 0x1401: return 1;
    case 0x1402: case 0x1403: case 0x140B: return 2;
    case 0x1404: case 0x1405: case 0x1406: return 4;
    }
    return 0;
}

static float cb_p2(int e) { float r = 1; while (e > 0) { r *= 2; e--; } while (e < 0) { r /= 2; e++; } return r; }

static float cb_h2f(uint16_t h) {
    int s = h >> 15, e = (h >> 10) & 31, m = h & 1023; float f;
    if (!e) f = m * cb_p2(-24); else if (e == 31) f = m ? 0.0f : 3.0e38f; else f = (m | 1024) * cb_p2(e - 25);
    return s ? -f : f;
}

static uint16_t cb_f2h(float f) {
    uint32_t u; memcpy(&u, &f, 4);
    uint32_t s = (u >> 16) & 0x8000; int e = (int)((u >> 23) & 255) - 127 + 15;
    if (e <= 0) return (uint16_t)s;
    if (e >= 31) return (uint16_t)(s | 0x7C00);
    return (uint16_t)(s | (e << 10) | ((u & 0x7FFFFF) >> 13));
}

static int cb_class(unsigned f) {
    switch (f) {
    case 0x822D: case 0x822E: case 0x822F: case 0x8230: case 0x881B: case 0x8815: case 0x881A: case 0x8814: return 1;
    case 0x8232: case 0x8234: case 0x8236: case 0x8238: case 0x823A: case 0x823C:
    case 0x8D7D: case 0x8D77: case 0x8D71: case 0x8D7C: case 0x8D76: case 0x8D70: return 2;
    case 0x8231: case 0x8233: case 0x8235: case 0x8237: case 0x8239: case 0x823B:
    case 0x8D8F: case 0x8D89: case 0x8D83: case 0x8D8E: case 0x8D88: case 0x8D82: return 3;
    }
    return 0;
}

static double cb_rd(const void* d, int i, unsigned t, int integer) {
    double v;
    switch (t) {
    case 0x1401: v = ((const uint8_t*)d)[i];  return integer ? v : v / 255.0;
    case 0x1400: v = ((const int8_t*)d)[i];   return integer ? v : (v / 127.0 < -1 ? -1 : v / 127.0);
    case 0x1403: v = ((const uint16_t*)d)[i]; return integer ? v : v / 65535.0;
    case 0x1402: v = ((const int16_t*)d)[i];  return integer ? v : (v / 32767.0 < -1 ? -1 : v / 32767.0);
    case 0x1405: v = ((const uint32_t*)d)[i]; return integer ? v : v / 4294967295.0;
    case 0x1404: v = ((const int32_t*)d)[i];  return integer ? v : (v / 2147483647.0 < -1 ? -1 : v / 2147483647.0);
    case 0x1406: return ((const float*)d)[i];
    case 0x140B: return cb_h2f(((const uint16_t*)d)[i]);
    }
    return 0;
}

static void cb_wr(uint8_t* o, int b, int cls, double v) {
    if (cls == 1) { if (b == 4) { float f = (float)v; memcpy(o, &f, 4); } else { uint16_t h = cb_f2h((float)v); memcpy(o, &h, 2); } return; }
    if (cls == 0) {
        double mx = b == 1 ? 255.0 : 65535.0; v = v < 0 ? 0 : (v > 1 ? 1 : v);
        uint32_t u = (uint32_t)(v * mx + 0.5);
        if (b == 1) o[0] = (uint8_t)u; else { uint16_t h = (uint16_t)u; memcpy(o, &h, 2); }
        return;
    }
    if (cls == 2) {
        double mx = b == 1 ? 255.0 : (b == 2 ? 65535.0 : 4294967295.0);
        if (v < 0) v = 0; if (v > mx) v = mx;
        uint32_t u = (uint32_t)v; memcpy(o, &u, (size_t)b); return;
    }
    double lo = -(double)(1ull << (8 * b - 1)), hi = (double)((1ull << (8 * b - 1)) - 1);
    if (v < lo) v = lo; if (v > hi) v = hi;
    int32_t s = (int32_t)v; memcpy(o, &s, (size_t)b);
}

static void cb_fill(unsigned target, unsigned ifmt, long off, long size,
                    unsigned fmt, unsigned type, const void* data, int whole) {
    int comps = 0, bytes = 0;
    if (!cb_fmt(ifmt, &comps, &bytes)) {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glClearBuffer*: Unsupported internalformat 0x%x\n", ifmt);
        }
        return;
    }
    int esz = comps * bytes;
    uint8_t pat[16] = { 0 };
    int zero = 1;
    if (data) {
        int fc = cb_fcomps(fmt), tb = cb_tbytes(type);
        if (!fc || !tb) {
            if (gl_emul_debug_enabled()) {
                fprintf(stderr, "[gl_emul] glClearBuffer*: Unsupported format 0x%x / type 0x%x\n", fmt, type);
            }
            return;
        }
        int cls = cb_class(ifmt), integer = cls >= 2;
        for (int ci = 0; ci < comps; ci++) {
            double v = ci < fc ? cb_rd(data, ci, type, integer) : (ci == 3 ? 1.0 : 0.0);
            cb_wr(pat + ci * bytes, bytes, cls, v);
        }
        (void)tb;
        for (int i = 0; i < esz; i++) if (pat[i]) { zero = 0; break; }
    }
    if (whole) {
        int sz = 0;
        RP(glGetBufferParameteriv, F_gbpi)(target, 0x8764, &sz);
        off = 0; size = sz;
        if (size % esz) size -= size % esz;
    }
    if (size <= 0) return;
    if (off < 0 || (size % esz) || (off % esz)) {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glClearBuffer*: Offset/size unaligned to %d-byte element\n", esz);
        }
        return;
    }
    uint8_t* d = RP(glMapBufferRange, F_mapr)(target, off, size, 0x0002 | 0x0004);
    if (!d) {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glClearBuffer*: glMapBufferRange failed\n");
        }
        return;
    }
    if (zero || esz == 1) {
        memset(d, zero ? 0 : pat[0], (size_t)size);
    } else {
        memcpy(d, pat, (size_t)esz);
        for (long done = esz; done < size; ) {
            long n = done < size - done ? done : size - done;
            memcpy(d + done, d, (size_t)n);
            done += n;
        }
    }
    RP(glUnmapBuffer, F_unmap)(target);
}

GLC void glClearBufferSubData(unsigned target, unsigned ifmt, long off, long size,
                              unsigned fmt, unsigned type, const void* data) {
    cb_fill(target, ifmt, off, size, fmt, type, data, 0);
    unsigned id = glx_bound_id_for_target(target);
    if (id) glx_shadow_named_invalidate(id);
    xs_note_gpu_write();
}

GLC void glClearBufferData(unsigned target, unsigned ifmt, unsigned fmt, unsigned type, const void* data) {
    cb_fill(target, ifmt, 0, 0, fmt, type, data, 1);
    unsigned id = glx_bound_id_for_target(target);
    if (id) glx_shadow_named_invalidate(id);
    xs_note_gpu_write();
}

/* ===== H) Desktop 3.3 timer queries mapped to EXT_disjoint_timer_query ===== */
typedef void (*H_qc)(unsigned, unsigned);
typedef void (*H_q64)(unsigned, unsigned, long long*);
typedef void (*H_qu64)(unsigned, unsigned, unsigned long long*);
typedef void (*H_bfdl)(unsigned, unsigned, const char*);

GLC void glQueryCounter(unsigned id, unsigned target) {
    RP(glQueryCounterEXT, H_qc)(id, target);
}
GLC void glGetQueryObjecti64v(unsigned id, unsigned p, long long* v) {
    RP(glGetQueryObjecti64vEXT, H_q64)(id, p, v);
}
GLC void glGetQueryObjectui64v(unsigned id, unsigned p, unsigned long long* v) {
    RP(glGetQueryObjectui64vEXT, H_qu64)(id, p, v);
}

GLC void glBeginConditionalRender(unsigned id, unsigned mode) {
    (void)id; (void)mode;
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] glBeginConditionalRender ignored\n");
}
GLC void glEndConditionalRender(void) { }

GLC void glShaderStorageBlockBinding(unsigned prog, unsigned idx, unsigned binding) {
    (void)prog; (void)idx; (void)binding;
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] glShaderStorageBlockBinding(%u,%u,%u) ignored\n", prog, idx, binding);
}

GLC void glBindFragDataLocation(unsigned prog, unsigned color, const char* name) {
    (void)prog; (void)color;
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] glBindFragDataLocation('%s') ignored\n", name ? name : "");
}

GLC void glGetCompressedTexImage(unsigned target, int level, void* img) {
    (void)target; (void)level; (void)img;
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] glGetCompressedTexImage is not supported on ES (ignored)\n");
}

/* ===== I) GL 3.0 integer vertex attribs missing in ES ===== */
typedef void (*V_4i)(unsigned, int, int, int, int);
typedef void (*V_4ui)(unsigned, unsigned, unsigned, unsigned, unsigned);

#define VI4(i, x, y, z, w)   RP(glVertexAttribI4i,  V_4i )(i, x, y, z, w)
#define VI4U(i, x, y, z, w)  RP(glVertexAttribI4ui, V_4ui)(i, x, y, z, w)

GLC void glVertexAttribI1i(unsigned i, int x)                 { VI4(i, x, 0, 0, 1); }
GLC void glVertexAttribI2i(unsigned i, int x, int y)          { VI4(i, x, y, 0, 1); }
GLC void glVertexAttribI3i(unsigned i, int x, int y, int z)   { VI4(i, x, y, z, 1); }

GLC void glVertexAttribI1ui(unsigned i, unsigned x)                          { VI4U(i, x, 0, 0, 1); }
GLC void glVertexAttribI2ui(unsigned i, unsigned x, unsigned y)              { VI4U(i, x, y, 0, 1); }
GLC void glVertexAttribI3ui(unsigned i, unsigned x, unsigned y, unsigned z)  { VI4U(i, x, y, z, 1); }

GLC void glVertexAttribI1iv(unsigned i, const int* v) { VI4(i, v[0], 0, 0, 1); }
GLC void glVertexAttribI2iv(unsigned i, const int* v) { VI4(i, v[0], v[1], 0, 1); }
GLC void glVertexAttribI3iv(unsigned i, const int* v) { VI4(i, v[0], v[1], v[2], 1); }

GLC void glVertexAttribI1uiv(unsigned i, const unsigned* v) { VI4U(i, v[0], 0, 0, 1); }
GLC void glVertexAttribI2uiv(unsigned i, const unsigned* v) { VI4U(i, v[0], v[1], 0, 1); }
GLC void glVertexAttribI3uiv(unsigned i, const unsigned* v) { VI4U(i, v[0], v[1], v[2], 1); }

GLC void glVertexAttribI4bv(unsigned i, const signed char* v)    { VI4(i, v[0], v[1], v[2], v[3]); }
GLC void glVertexAttribI4sv(unsigned i, const short* v)          { VI4(i, v[0], v[1], v[2], v[3]); }
GLC void glVertexAttribI4ubv(unsigned i, const unsigned char* v)  { VI4U(i, v[0], v[1], v[2], v[3]); }
GLC void glVertexAttribI4usv(unsigned i, const unsigned short* v) { VI4U(i, v[0], v[1], v[2], v[3]); }

/* ===== J) FBO / uniform name functions missing in ES ===== */
typedef void (*J_fbt2)(unsigned, unsigned, unsigned, unsigned, int);
typedef void (*J_fbtl)(unsigned, unsigned, unsigned, int, int);
typedef void (*J_gau)(unsigned, unsigned, int, int*, int*, unsigned*, char*);
typedef void (*J_gfap)(unsigned, unsigned, unsigned, int*);
extern void*    eglGetCurrentDisplay(void);
extern void*    eglGetCurrentContext(void);
extern unsigned eglQueryContext(void*, void*, int, int*);

extern unsigned shim_x11_default_fbo(void);

GLC void glGetFramebufferAttachmentParameteriv(unsigned target, unsigned att,
                                               unsigned pname, int* v) {
    glx_fb_flush_pending();
    int fb = 0;
    unsigned bq = (target == 0x8CA8) ? 0x8CAA : 0x8CA6;
    RP(glGetIntegerv, F_geti)(bq, &fb);

    /* FBO 0 al aplicației = FBO intern al shim-ului EGL */
    unsigned def = shim_x11_default_fbo();
    int is_default = (!fb || (def && (unsigned)fb == def));

    if (is_default) {
        switch (pname) {
        case 0x8212: case 0x8213: case 0x8214: case 0x8215: *v = 8;  return;
        case 0x8216: *v = 24; return;
        case 0x8217: *v = 8;  return;
        }
    }

    if (target == 0x8D40 || target == 0x8CA8 || target == 0x8CA9) {
        unsigned qfb = (target == 0x8CA8) ? (unsigned)fb : (unsigned)fb;
        if (qfb && mrt_fbo_query_att(qfb, att, pname, v)) return;
    }
    RP(glGetFramebufferAttachmentParameteriv, J_gfap)(target, att, pname, v);
}

GLC void glFramebufferTexture1D(unsigned target, unsigned att, unsigned textarget,
                                unsigned tex, int level) {
    RP(glFramebufferTexture2D, J_fbt2)(target, att, t1d(textarget), tex, level);
}

GLC void glFramebufferTexture3D(unsigned target, unsigned att, unsigned textarget,
                                unsigned tex, int level, int zoffset) {
    (void)textarget;
    RP(glFramebufferTextureLayer, J_fbtl)(target, att, tex, level, zoffset);
}

GLC void glGetActiveUniformName(unsigned prog, unsigned index, int bufSize,
                                int* length, char* name) {
    int sz = 0; unsigned ty = 0;
    RP(glGetActiveUniform, J_gau)(prog, index, bufSize, length, &sz, &ty, name);
}

/* ===== K) GL 1.5 / 2.0 gaps ===== */
typedef void (*K_gqo)(unsigned, unsigned, int*);
typedef void (*K_va4)(unsigned, float, float, float, float);

GLC void glGetQueryObjectiv(unsigned id, unsigned p, int* v) {
    RP(glGetQueryObjectivEXT, K_gqo)(id, p, v);
}

#define VA4(i,x,y,z,w) RP(glVertexAttrib4f, K_va4)(i,(float)(x),(float)(y),(float)(z),(float)(w))
static float k_nb(int v, int mx) { float f = (float)v / (float)mx; return f < -1.f ? -1.f : f; }

GLC void glVertexAttrib1s(unsigned i, short x)                         { VA4(i,x,0,0,1); }
GLC void glVertexAttrib1d(unsigned i, double x)                        { VA4(i,x,0,0,1); }
GLC void glVertexAttrib2s(unsigned i, short x, short y)                { VA4(i,x,y,0,1); }
GLC void glVertexAttrib2d(unsigned i, double x, double y)              { VA4(i,x,y,0,1); }
GLC void glVertexAttrib3s(unsigned i, short x, short y, short z)       { VA4(i,x,y,z,1); }
GLC void glVertexAttrib3d(unsigned i, double x, double y, double z)    { VA4(i,x,y,z,1); }
GLC void glVertexAttrib4s(unsigned i, short x, short y, short z, short w)          { VA4(i,x,y,z,w); }
GLC void glVertexAttrib4d(unsigned i, double x, double y, double z, double w)      { VA4(i,x,y,z,w); }
GLC void glVertexAttrib4Nub(unsigned i, unsigned char x, unsigned char y, unsigned char z, unsigned char w)
    { VA4(i,x/255.f,y/255.f,z/255.f,w/255.f); }

GLC void glVertexAttrib1sv(unsigned i, const short* v)   { VA4(i,v[0],0,0,1); }
GLC void glVertexAttrib1dv(unsigned i, const double* v)  { VA4(i,v[0],0,0,1); }
GLC void glVertexAttrib2sv(unsigned i, const short* v)   { VA4(i,v[0],v[1],0,1); }
GLC void glVertexAttrib2dv(unsigned i, const double* v)  { VA4(i,v[0],v[1],0,1); }
GLC void glVertexAttrib3sv(unsigned i, const short* v)   { VA4(i,v[0],v[1],v[2],1); }
GLC void glVertexAttrib3dv(unsigned i, const double* v)  { VA4(i,v[0],v[1],v[2],1); }
GLC void glVertexAttrib4bv(unsigned i, const signed char* v)   { VA4(i,v[0],v[1],v[2],v[3]); }
GLC void glVertexAttrib4sv(unsigned i, const short* v)         { VA4(i,v[0],v[1],v[2],v[3]); }
GLC void glVertexAttrib4iv(unsigned i, const int* v)           { VA4(i,v[0],v[1],v[2],v[3]); }
GLC void glVertexAttrib4dv(unsigned i, const double* v)        { VA4(i,v[0],v[1],v[2],v[3]); }
GLC void glVertexAttrib4ubv(unsigned i, const unsigned char* v){ VA4(i,v[0],v[1],v[2],v[3]); }
GLC void glVertexAttrib4usv(unsigned i, const unsigned short* v){ VA4(i,v[0],v[1],v[2],v[3]); }
GLC void glVertexAttrib4uiv(unsigned i, const unsigned* v)     { VA4(i,v[0],v[1],v[2],v[3]); }

GLC void glVertexAttrib4Nubv(unsigned i, const unsigned char* v)
    { VA4(i,v[0]/255.f,v[1]/255.f,v[2]/255.f,v[3]/255.f); }
GLC void glVertexAttrib4Nusv(unsigned i, const unsigned short* v)
    { VA4(i,v[0]/65535.f,v[1]/65535.f,v[2]/65535.f,v[3]/65535.f); }
GLC void glVertexAttrib4Nuiv(unsigned i, const unsigned* v)
    { VA4(i,v[0]/4294967295.0,v[1]/4294967295.0,v[2]/4294967295.0,v[3]/4294967295.0); }
GLC void glVertexAttrib4Nbv(unsigned i, const signed char* v)
    { VA4(i,k_nb(v[0],127),k_nb(v[1],127),k_nb(v[2],127),k_nb(v[3],127)); }
GLC void glVertexAttrib4Nsv(unsigned i, const short* v)
    { VA4(i,k_nb(v[0],32767),k_nb(v[1],32767),k_nb(v[2],32767),k_nb(v[3],32767)); }
GLC void glVertexAttrib4Niv(unsigned i, const int* v)
    { VA4(i,k_nb(v[0],2147483647),k_nb(v[1],2147483647),k_nb(v[2],2147483647),k_nb(v[3],2147483647)); }

GLC void glGetVertexAttribdv(unsigned i, unsigned p, double* v) {
    float f[4] = {0}; int n = (p == 0x8626) ? 4 : 1;
    RP(glGetVertexAttribfv, void (*)(unsigned, unsigned, float*))(i, p, f);
    for (int k = 0; k < n; k++) v[k] = f[k];
}

/* ===== M) ARB_multi_bind: buffers, samplers, vertex buffers ===== */
typedef void (*M_bbb)(unsigned, unsigned, unsigned);
typedef void (*M_bbr)(unsigned, unsigned, unsigned, long, long);
typedef void (*M_bs)(unsigned, unsigned);
typedef void (*M_bvb)(unsigned, unsigned, long, int);
typedef void (*M_at)(unsigned);
typedef void (*M_bt)(unsigned, unsigned);
typedef void (*M_bit)(unsigned, unsigned, int, unsigned char, int, unsigned, unsigned);

GLC void glBindBuffersBase(unsigned target, unsigned first, int count, const unsigned* b) {
    for (int i = 0; i < count; i++)
        glBindBufferBase(target, first + (unsigned)i, b ? b[i] : 0);
}

GLC void glBindBuffersRange(unsigned target, unsigned first, int count, const unsigned* b,
                            const long* off, const long* size) {
    for (int i = 0; i < count; i++) {
        if (b && b[i]) glBindBufferRange(target, first + (unsigned)i, b[i], off[i], size[i]);
        else           glBindBufferBase(target, first + (unsigned)i, 0);
    }
}

GLC void glBindSamplers(unsigned first, int count, const unsigned* s) {
    for (int i = 0; i < count; i++)
        RP(glBindSampler, M_bs)(first + (unsigned)i, s ? s[i] : 0);
}

GLC void glBindVertexBuffers(unsigned first, int count, const unsigned* b,
                             const long* off, const int* stride) {
    for (int i = 0; i < count; i++) {
        if (b && b[i]) glx_buf_note_target(b[i], 0x8892);
        RP(glBindVertexBuffer, M_bvb)(first + (unsigned)i, b ? b[i] : 0, b ? off[i] : 0, b ? stride[i] : 0);
    }
}

static int tv_dbg_bindt_n;
GLC void glBindTextures(unsigned first, int count, const unsigned* textures) {
    unsigned old = xs_state_active();
    unsigned cur = old;
    for (int i = 0; i < count; i++) {
        unsigned raw = textures ? textures[i] : 0, tex = raw;
        unsigned tgt = raw ? tv_texture_target(raw) : 0x0DE1;
        int base = 0, maxl = -1; unsigned orig = 0;
        if (tex) {
            if (tv_prep_sample(&tex, &base, &maxl)) {
                if (tv_dbg_bindt_n++ < 40)
                    { const char* tve = getenv("GLX_TEXVIEW"); if (tve && tve[0] && tve[0] != '0') fprintf(stderr, "[tvuse] bindTextures view=%u -> orig=%u tgt=0x%x unit=%u\n", raw, tex, tgt, first + (unsigned)i); }
            }
            orig = tex;
        }
        if (raw) dsa_note(raw, tgt);
        unsigned unit = 0x84C0u + (unsigned)(first + i);
        if (cur != unit) {
            RP(glActiveTexture, M_at)(unit);
            cur = unit;
        }
        RP(glBindTexture, M_bt)(tgt, tex);
        xs_note_tex_bind_at((unsigned)(first + i), tgt);
        if (tex) tv_apply_levels(tgt, orig, base, maxl);
    }
    if (cur != old) RP(glActiveTexture, M_at)(old);
}

GLC void glBindImageTextures(unsigned first, int count, const unsigned* textures) {
    for (int i = 0; i < count; i++) {
        unsigned tex = textures ? textures[i] : 0;
        RP(glBindImageTexture, M_bit)(first + i, tex, 0, 0, 0, 0x88BA, 0x8814);
    }
}

/* ===== Wrapper-e pentru glTexGen ===== */
typedef void (*F_tgfv)(unsigned, unsigned, const float*);
typedef void (*F_tgiv)(unsigned, unsigned, const int*);

GLC void glTexGenfv(unsigned coord, unsigned pname, const float* params) {
    RP(glTexGenfvOES, F_tgfv)(coord, pname, params);
}

GLC void glTexGeniv(unsigned coord, unsigned pname, const int* params) {
    RP(glTexGenivOES, F_tgiv)(coord, pname, params);
}

GLC void glTexGenf(unsigned coord, unsigned pname, float param) {
    float p[4] = { param, 0.0f, 0.0f, 0.0f };
    RP(glTexGenfvOES, F_tgfv)(coord, pname, p);
}

GLC void glTexGeni(unsigned coord, unsigned pname, int param) {
    int p[4] = { param, 0, 0, 0 };
    RP(glTexGenivOES, F_tgiv)(coord, pname, p);
}

GLC void glTexGenx(unsigned coord, unsigned pname, int param) {
    float p[4] = { (float)param, 0.0f, 0.0f, 0.0f };
    RP(glTexGenfvOES, F_tgfv)(coord, pname, p);
}

GLC void glTexGenxv(unsigned coord, unsigned pname, const int* params) {
    float p[4] = { (float)params[0], (float)params[1], (float)params[2], (float)params[3] };
    RP(glTexGenfvOES, F_tgfv)(coord, pname, p);
}

/* ===== L) GL 3.2 multisample textures ===== */
typedef void (*L_tsm2)(unsigned, int, unsigned, int, int, unsigned char);
typedef void (*L_tsm3)(unsigned, int, unsigned, int, int, int, unsigned char);

GLC void glTexImage2DMultisample(unsigned target, int samples, unsigned ifmt,
                                 int w, int h, unsigned char fixed) {
    RP(glTexStorage2DMultisample, L_tsm2)(target, samples, ifmt, w, h, fixed);
}

GLC void glTexImage3DMultisample(unsigned target, int samples, unsigned ifmt,
                                 int w, int h, int d, unsigned char fixed) {
    RP(glTexStorage3DMultisampleOES, L_tsm3)(target, samples, ifmt, w, h, d, fixed);
}

/* ===== N) glDrawTransformFeedback over ES3 ===== */
typedef void (*N_gq)(int, unsigned*);
typedef void (*N_bq)(unsigned, unsigned);
typedef void (*N_eq)(unsigned);
typedef void (*N_gqo)(unsigned, unsigned, unsigned*);
typedef void (*N_btf)(unsigned);
typedef void (*N_btf2)(unsigned, unsigned);
typedef void (*N_da)(unsigned, int, int);

#define TFO_MAX 4096
static unsigned tfo_q[TFO_MAX];
static int      tfo_vpp[TFO_MAX];
static unsigned tfo_cur;

GLC void glBindTransformFeedback(unsigned target, unsigned id) {
    tfo_cur = id;
    RP(glBindTransformFeedback, N_btf2)(target, id);
}

GLC void glBeginTransformFeedback(unsigned mode) {
    unsigned id = tfo_cur;
    if (id < TFO_MAX) {
        if (!tfo_q[id]) RP(glGenQueries, N_gq)(1, &tfo_q[id]);
        tfo_vpp[id] = mode == 0x0000 ? 1 : (mode == 0x0001 ? 2 : 3);
        RP(glBeginQuery, N_bq)(0x8C88, tfo_q[id]);
    }
    RP(glBeginTransformFeedback, N_btf)(mode);
}

GLC void glEndTransformFeedback(void) {
    RP(glEndTransformFeedback, void (*)(void))();
    if (tfo_cur < TFO_MAX && tfo_q[tfo_cur]) RP(glEndQuery, N_eq)(0x8C88);
    xs_note_gpu_write();
}

GLC void glDrawTransformFeedback(unsigned mode, unsigned id) {
    xs_bind_textures();
    unsigned n = 0;
    if (id < TFO_MAX && tfo_q[id]) {
        RP(glGetQueryObjectuiv, N_gqo)(tfo_q[id], 0x8866, &n);
        n *= (unsigned)tfo_vpp[id];
    }
    RP(glDrawArrays, N_da)(mode, 0, (int)n);
}

GLC void glDrawTransformFeedbackStream(unsigned mode, unsigned id, unsigned stream) {
    xs_bind_textures();
    (void)stream; glDrawTransformFeedback(mode, id);
}

GLC void glDrawTransformFeedbackInstanced(unsigned mode, unsigned id, int inst) {
    xs_bind_textures();
    unsigned n = 0;
    if (id < TFO_MAX && tfo_q[id]) {
        RP(glGetQueryObjectuiv, N_gqo)(tfo_q[id], 0x8866, &n);
        n *= (unsigned)tfo_vpp[id];
    }
    RP(glDrawArraysInstanced, void (*)(unsigned,int,int,int))(mode, 0, (int)n, inst);
}

/* ===== O) GL_ARB_ES3_2_compatibility ===== */
typedef void (*O_pbb)(float, float, float, float, float, float, float, float);

GLC void glPrimitiveBoundingBoxARB(float minX, float minY, float minZ, float minW,
                                   float maxX, float maxY, float maxZ, float maxW) {
    void* p = p_glPrimitiveBoundingBox;
    if (!p) p = p_glPrimitiveBoundingBoxEXT;
    if (!p) p = p_glPrimitiveBoundingBoxOES;
    if (p) ((O_pbb)p)(minX, minY, minZ, minW, maxX, maxY, maxZ, maxW);
}

#include "gl_mrt.c"
#include "gl_dsa.c"

/* ===== P) GL_ARB_base_instance emulated via vertex binding offsets (Mali has no EXT_base_instance) ===== */
typedef void (*P_dai0)(unsigned, int, int, int);
typedef void (*P_dei0)(unsigned, int, unsigned, const void*, int);
typedef void (*P_deibv0)(unsigned, int, unsigned, const void*, int, int);

typedef int  (*XB_gul)(unsigned, const char*);
typedef void (*XB_u1i)(int, int);

/* Cache xl_BaseInstance / xl_BaseVertex uniform locations per program,
 * following Mesa's immutable uniform-location lookup handling
 * (src/mesa/main/uniform_query.cpp:1280-1325,2117-2132). Uniform values are
 * emitted only when needed and restored to 0 after each draw, so no
 * cross-context value cache is required (cf. Mesa unknown_src_ctx guard). */
#define XB_CACHE_N 65536
static int xb_loc[XB_CACHE_N][2];
static unsigned char xb_done[XB_CACHE_N]; /* bit0=instance, bit1=vertex */
static int xb_slot(const char* name) {
    return (name[7] == 'I' || name[7] == 'i') ? 0 : 1;
}
static void xb_forget(unsigned p) {
    if (p < XB_CACHE_N) xb_done[p] = 0;
}
static int xb_loc_for(unsigned p, const char* name) {
    if (!p) return -1;
    int k = xb_slot(name);
    if (p < XB_CACHE_N) {
        unsigned char bit = (unsigned char)(1u << k);
        if (!(xb_done[p] & bit)) {
            xb_loc[p][k] = RP(glGetUniformLocation, XB_gul)(p, name);
            xb_done[p] |= bit;
        }
        return xb_loc[p][k];
    }
    return RP(glGetUniformLocation, XB_gul)(p, name);
}
static int xb_cur_loc(const char* name) { return xb_loc_for(glx_cur_prog, name); }
static void xb_set_loc(int loc, int v) {
    if (loc >= 0) RP(glUniform1i, XB_u1i)(loc, v);
}
static void xb_set(const char* name, int v) {
    xb_set_loc(xb_cur_loc(name), v);
}

/* ---- CPU shadow of small buffer uploads, used to decode indirect draws
 * without glMapBufferRange (which forces a writable COW instance / driver
 * flush on Mali for every indirect draw).  Adapted from Zink's indirect
 * resource shadow/readback pattern (src/gallium/drivers/zink/zink_draw.cpp:
 * 103,866; src/gallium/drivers/zink/zink_batch.c:1005); unlike Mesa
 * bufferobj_data(), NULL data never skips forwarding storage replacement. ---- */
#define GLX_BSH_SLOT 2048
#define GLX_BSH_MAXSZ 65536u
typedef struct {
    unsigned id, size, cap;
    unsigned gl_size, gl_usage;
    unsigned char* data;
    unsigned char valid;
    unsigned char has_meta;
    unsigned char immutable;
    unsigned char mapped;
} glx_bsh_ent;
static glx_bsh_ent glx_bsh[GLX_BSH_SLOT];
static unsigned glx_bsh_used;
static glx_bsh_ent* glx_bsh_get(unsigned id) {
    if (!id) return NULL;
    unsigned h = (id * 2654435761u) & (GLX_BSH_SLOT - 1);
    for (unsigned i = 0; i < GLX_BSH_SLOT; i++) {
        glx_bsh_ent* e = &glx_bsh[(h + i) & (GLX_BSH_SLOT - 1)];
        if (e->id == id) return e;
        if (!e->id) return NULL;
    }
    return NULL;
}
static glx_bsh_ent* glx_bsh_alloc(unsigned id) {
    unsigned h = (id * 2654435761u) & (GLX_BSH_SLOT - 1);
    int tomb = -1;
    for (unsigned i = 0; i < GLX_BSH_SLOT; i++) {
        unsigned k = (h + i) & (GLX_BSH_SLOT - 1);
        glx_bsh_ent* e = &glx_bsh[k];
        if (e->id == id) return e;
        if (e->id == 0xffffffffu && tomb < 0) tomb = (int)k;
        if (!e->id) {
            if (tomb >= 0) {
                e = &glx_bsh[tomb];
                glx_bsh_used++;  /* tombstoned entry becomes live again */
            }
            else if (glx_bsh_used >= GLX_BSH_SLOT * 3 / 4) return NULL;
            else glx_bsh_used++;
            memset(e, 0, sizeof *e);
            e->id = id;
            return e;
        }
    }
    if (tomb >= 0) {
        /* No empty slot remains; recycle a tombstone in place. */
        glx_bsh_ent* e = &glx_bsh[tomb];
        memset(e, 0, sizeof *e);
        e->id = id;
        glx_bsh_used++;
        return e;
    }
    return NULL;
}
static unsigned glx_buf_binding_pname(unsigned target) {
    switch (target) {
    case 0x8892: return 0x8894; /* ARRAY_BUFFER */
    case 0x8893: return 0x8895; /* ELEMENT_ARRAY_BUFFER */
    case 0x88EB: return 0x88ED; /* PIXEL_PACK_BUFFER */
    case 0x88EC: return 0x88EF; /* PIXEL_UNPACK_BUFFER */
    case 0x8C8E: return 0x8C8F; /* TRANSFORM_FEEDBACK_BUFFER */
    case 0x8A11: return 0x8A28; /* UNIFORM_BUFFER */
    case 0x8C2A: return 0x8C2B; /* TEXTURE_BUFFER */
    case 0x8F36: return 0x8F36; /* COPY_READ_BUFFER */
    case 0x8F37: return 0x8F37; /* COPY_WRITE_BUFFER */
    case 0x8F3F: return 0x8F43; /* DRAW_INDIRECT_BUFFER */
    case 0x92C0: return 0x92C1; /* ATOMIC_COUNTER_BUFFER */
    case 0x90EE: return 0x90EF; /* DISPATCH_INDIRECT_BUFFER */
    case 0x90D2: return 0x90D3; /* SHADER_STORAGE_BUFFER */
    default: return 0;
    }
}

/* ---- recycle small SHADER_STORAGE_BUFFER objects ----
 * Blender recreates per-frame overlay storage buffers (typically 512 bytes)
 * and deletes the previous frame's set. Keeping the driver buffer objects
 * alive under a pooled name lets cached TEXTURE_BUFFER attachments stay valid.
 * GL object lifetime rules are preserved conservatively:
 *   - only buffers created/uploaded as SSBOs, used by a single context and
 *     never bound to vertex/index/UBO/TF/atomic/... targets are pooled;
 *   - deleted names are unbound from all tracked current-context points and
 *     shadow metadata is dropped;
 *   - a recycled name has fresh-object size/usage behavior lazily restored
 *     before any query/map/subdata (glBufferData replaces the store anyway). */
extern unsigned glx_param_buf;
#define GLX_BPOOL_LIMIT 65536u
#define GLX_BPOOL_MAX 2048
static unsigned char glx_bpool_mark[GLX_BPOOL_LIMIT / 8];
static unsigned char glx_bpool_freeb[GLX_BPOOL_LIMIT / 8];
static unsigned char glx_bpool_no[GLX_BPOOL_LIMIT / 8];
static unsigned char glx_bpool_fresh[GLX_BPOOL_LIMIT / 8];
static unsigned char glx_bpool_unbound[GLX_BPOOL_LIMIT / 8];
static unsigned glx_bpool_owner[GLX_BPOOL_LIMIT];
static unsigned glx_bpool_fresh_n;
static unsigned glx_bpool_free[GLX_BPOOL_MAX];
static int glx_bpool_nfree;
static void (*glx_real_gen_buffers)(int, unsigned*);
static int glx_bpool_is(unsigned id, const unsigned char* bits) {
    return id < GLX_BPOOL_LIMIT && (bits[id >> 3] & (1u << (id & 7)));
}
static void glx_bpool_set(unsigned id, unsigned char* bits, int on) {
    if (id >= GLX_BPOOL_LIMIT) return;
    if (on) bits[id >> 3] |= (unsigned char)(1u << (id & 7));
    else bits[id >> 3] &= (unsigned char)~(1u << (id & 7));
}
static unsigned glx_ctx_owner(void) {
    return T_glx.ctx ? T_glx.ctx->shim_id : 1u;
}
static void glx_buf_touch(unsigned id) {
    if (!id || id >= GLX_BPOOL_LIMIT) return;
    if (glx_bpool_is(id, glx_bpool_unbound)) glx_bpool_set(id, glx_bpool_unbound, 0);
    unsigned c = glx_ctx_owner();
    if (!glx_bpool_owner[id]) glx_bpool_owner[id] = c;
    else if (glx_bpool_owner[id] != c) glx_bpool_set(id, glx_bpool_no, 1);
}
static void glx_buf_note_target(unsigned id, unsigned target) {
    if (!id || id >= GLX_BPOOL_LIMIT) return;
    glx_buf_touch(id);
    if (target != 0x90D2 && target != 0x8F3F)   /* only SSBO / indirect-draw use */
        glx_bpool_set(id, glx_bpool_no, 1);
}
static void glx_buf_note_immutable(unsigned id) {
    if (!id || id >= GLX_BPOOL_LIMIT) return;
    glx_buf_touch(id);
    glx_bpool_set(id, glx_bpool_no, 1);
}
static void glx_buf_fresh_clear(unsigned id) {
    if (id < GLX_BPOOL_LIMIT && glx_bpool_is(id, glx_bpool_fresh)) {
        glx_bpool_set(id, glx_bpool_fresh, 0);
        if (glx_bpool_fresh_n) glx_bpool_fresh_n--;
    }
}
static void glx_ssbo_buf_mark(unsigned id) {
    if (id && id < GLX_BPOOL_LIMIT && !glx_bpool_is(id, glx_bpool_mark)) {
        glx_bpool_set(id, glx_bpool_mark, 1);
        glx_buf_touch(id);
    }
}
static void glx_shadow_buffers_deleted(int n, const unsigned* ids);

static unsigned glx_shadow_bound_id(unsigned target) {
    if (target == 0x90D2) return glx_cur_ssbo_bound;          /* SHADER_STORAGE_BUFFER */
    if (target == 0x8892) return glx_cur_array_bound;         /* ARRAY_BUFFER */
    if (target == 0x8F3F) return glx_cur_draw_indirect_bound; /* DRAW_INDIRECT_BUFFER */
    return 0;
}
static void glx_shadow_buffer_data_id(unsigned id, long sz, const void* data, unsigned usage) {
    if (!id) return;
    xs_note_cpu_write(id);
    glx_bsh_ent* e = glx_bsh_alloc(id);
    if (!e) return;
    if (e->immutable) return;           /* GL errors; do not touch metadata */
    e->gl_size = sz > 0 ? (unsigned)sz : 0;
    e->gl_usage = usage;
    e->has_meta = 1;
    e->valid = 0; e->size = 0;
    /* data==NULL leaves undefined storage whose contents cannot be shadowed.
     * Never mark it valid or substitute zeros: indirect-draw decoding must
     * fall back to reading the driver buffer (Zink shadow/readback pattern
     * above; Mesa's same-size NULL glBufferData skip in bufferobj.c:268-405
     * is intentionally not adopted). */
    if (!data || sz <= 0 || (unsigned long)sz > GLX_BSH_MAXSZ) return;
    unsigned nsz = (unsigned)sz;
    if (e->cap < nsz) {
        unsigned char* nd = realloc(e->data, nsz);
        if (!nd) return;
        e->data = nd; e->cap = nsz;
    }
    memcpy(e->data, data, nsz);
    e->size = nsz; e->valid = 1;
}
static void glx_shadow_buffer_data(unsigned target, long sz, const void* data, unsigned usage) {
    unsigned id = glx_shadow_bound_id(target);
    if (!id) return;
    glx_buf_touch(id);
    glx_buf_note_target(id, target);
    glx_buf_fresh_clear(id);
    glx_shadow_buffer_data_id(id, sz, data, usage);
}
static void glx_shadow_buffer_sub_data_id(unsigned id, long off, long sz, const void* data) {
    if (!id) return;
    glx_buf_touch(id);
    if (!data || off < 0 || sz <= 0) return;
    xs_note_cpu_write(id);
    glx_bsh_ent* e = glx_bsh_get(id);
    if (!e || !e->valid) return;
    if ((unsigned long)off + (unsigned long)sz > e->size) { e->valid = 0; return; }
    memcpy(e->data + off, data, (size_t)sz);
}
static void glx_shadow_buffer_sub_data(unsigned target, long off, long sz, const void* data) {
    unsigned id = glx_shadow_bound_id(target);
    if (!id) return;
    glx_shadow_buffer_sub_data_id(id, off, sz, data);
}
static void glx_shadow_buffer_mapped_id(unsigned id, int write) {
    if (!id) return;
    glx_buf_touch(id);
    if (write) xs_note_cpu_write(id);
    glx_bsh_ent* e = glx_bsh_get(id);
    if (!e) return;
    e->mapped++;
    if (write) e->valid = 0;
}
static void glx_shadow_buffer_mapped(unsigned target, int write) {
    unsigned id = glx_shadow_bound_id(target);
    if (!id) return;
    glx_shadow_buffer_mapped_id(id, write);
}
static void glx_shadow_buffer_unmapped_id(unsigned id) {
    if (!id) return;
    glx_bsh_ent* e = glx_bsh_get(id);
    if (e && e->mapped) e->mapped--;
}
static void glx_shadow_buffer_unmapped(unsigned target) {
    unsigned id = glx_shadow_bound_id(target);
    if (!id) return;
    glx_shadow_buffer_unmapped_id(id);
}
static void glx_shadow_named_data(unsigned id, long sz, const void* data, unsigned usage) {
    glx_buf_touch(id);
    glx_buf_fresh_clear(id);
    glx_shadow_buffer_data_id(id, sz, data, usage);
}
static void glx_shadow_named_sub_data(unsigned id, long off, long sz, const void* data) {
    glx_shadow_buffer_sub_data_id(id, off, sz, data);
}
static void glx_shadow_named_storage(unsigned id, long sz, const void* data, unsigned flags) {
    (void)flags;
    glx_buf_touch(id);
    xs_note_cpu_write(id);
    glx_buf_note_immutable(id);
    glx_buf_fresh_clear(id);
    glx_bsh_ent* e = glx_bsh_alloc(id);
    if (!e) return;
    e->immutable = 1;
    e->gl_size = sz > 0 ? (unsigned)sz : 0;
    e->gl_usage = 0;
    e->has_meta = 1;
    e->valid = 0; e->size = 0;
    if (data && sz > 0 && (unsigned long)sz <= GLX_BSH_MAXSZ) {
        unsigned nsz = (unsigned)sz;
        if (e->cap < nsz) {
            unsigned char* nd = realloc(e->data, nsz);
            if (nd) { e->data = nd; e->cap = nsz; }
        }
        if (e->cap >= nsz && e->data) {
            memcpy(e->data, data, nsz);
            e->size = nsz; e->valid = 1;
        }
    }
}
static void glx_shadow_named_mapped(unsigned id, int write) {
    glx_shadow_buffer_mapped_id(id, write);
}
static void glx_shadow_named_unmapped(unsigned id) {
    glx_shadow_buffer_unmapped_id(id);
}
static void glx_shadow_named_invalidate(unsigned id) {
    if (!id) return;
    glx_buf_touch(id);
    xs_note_cpu_write(id);
    glx_bsh_ent* e = glx_bsh_get(id);
    if (e) e->valid = 0;
}
static void glx_shadow_buffers_deleted(int n, const unsigned* ids) {
    if (!glx_bsh_used) return;
    for (int i = 0; i < n; i++) {
        glx_bsh_ent* e = glx_bsh_get(ids[i]);
        if (!e) continue;
        e->valid = 0; e->size = 0;
        e->gl_size = 0; e->gl_usage = 0;
        e->has_meta = 0; e->immutable = 0; e->mapped = 0;
        free(e->data); e->data = NULL; e->cap = 0;
        e->id = 0xffffffffu; /* tombstone */
        if (glx_bsh_used) glx_bsh_used--;
    }
}
static int glx_shadow_read(unsigned buf, long off, void* out, size_t len) {
    glx_bsh_ent* e = glx_bsh_get(buf);
    if (!e || !e->valid || off < 0) return 0;
    if ((unsigned long)off + len > e->size) return 0;
    memcpy(out, e->data + off, len);
    return 1;
}
static void glx_shadow_invalidate_gpu(unsigned id) {
    glx_bsh_ent* e = id ? glx_bsh_get(id) : NULL;
    if (e) e->valid = 0;
}
static int glx_buffer_is_immutable(unsigned id) {
    glx_bsh_ent* e = id ? glx_bsh_get(id) : NULL;
    return e && e->immutable;
}

/* Reset a recycled pooled buffer to an empty data store.  Used only when an
 * application observes the fresh object before glBufferData replaces it. */
static void glx_bpool_raw_reset(unsigned id, unsigned target, int id_bound) {
    typedef void (*P_bd)(unsigned, long, const void*, unsigned);
    typedef void (*P_bb)(unsigned, unsigned);
    typedef void (*P_gi)(unsigned, int*);
    static P_bd raw_bd; static P_bb raw_bind; static P_gi raw_gi;
    if (!raw_bd) {
        raw_bd = (P_bd)dlsym(G_mali, "glBufferData");
        raw_bind = (P_bb)dlsym(G_mali, "glBindBuffer");
        raw_gi = (P_gi)dlsym(G_mali, "glGetIntegerv");
    }
    if (!raw_bd) return;
    if (id_bound && target) {
        raw_bd(target, 0, NULL, 0x88E0);
        xs_btex_invalidate_buffer(id);
        return;
    }
    if (!raw_bind || !raw_gi) return;
    int prev = 0;
    raw_gi(0x8F36, &prev);
    raw_bind(0x8F36, id);
    raw_bd(0x8F36, 0, NULL, 0x88E0);
    raw_bind(0x8F36, (unsigned)prev);
    xs_btex_invalidate_buffer(id);
}
static void glx_buf_fresh_reset_named(unsigned id) {
    if (!id || id >= GLX_BPOOL_LIMIT || !glx_bpool_is(id, glx_bpool_fresh)) return;
    glx_buf_fresh_clear(id);
    glx_bpool_raw_reset(id, 0, 0);
    glx_shadow_buffers_deleted(1, &id);
}
static void glx_gen_buffers_hook(int n, unsigned* ids) {
    if (n <= 0 || !ids) return;
    for (int i = 0; i < n; i++) {
        if (glx_bpool_nfree > 0) {
            unsigned id = glx_bpool_free[--glx_bpool_nfree];
            glx_bpool_set(id, glx_bpool_freeb, 0);
            glx_bpool_set(id, glx_bpool_mark, 0);
            glx_bpool_set(id, glx_bpool_no, 0);
            glx_bpool_owner[id] = 0;
            glx_bpool_set(id, glx_bpool_fresh, 1);
            glx_bpool_set(id, glx_bpool_unbound, 1);
            glx_bpool_fresh_n++;
            glx_shadow_buffers_deleted(1, &id);
            ids[i] = id;
        } else if (glx_real_gen_buffers) {
            glx_real_gen_buffers(1, &ids[i]);
        } else ids[i] = 0;
    }
}
/* Name-only recycling follows Mesa's DummyBufferObject / delete_buffers()
 * lifetime model (src/mesa/main/bufferobj.c:662,1773): unused or freshly
 * generated names stay hidden from _mesa_IsBuffer()-style queries
 * (bufferobj.c:2065) until first use, and immutable/non-SSBO/cross-context
 * objects fall back to real deletion.
 * Returns 1 if the id was kept in the recycle pool (caller must skip real delete). */
static int glx_bpool_retire(unsigned id) {
    if (!id || id >= GLX_BPOOL_LIMIT || !glx_bpool_is(id, glx_bpool_mark)) return 0;
    if (glx_bpool_is(id, glx_bpool_freeb)) return 1;   /* already pooled */
    if (glx_bpool_is(id, glx_bpool_no) ||
        glx_bpool_owner[id] != glx_ctx_owner() ||
        glx_bpool_is(id, glx_bpool_fresh)) {
        return 0;
    }
    if (glx_bpool_nfree >= GLX_BPOOL_MAX) return 0;
    glx_bpool_set(id, glx_bpool_freeb, 1);
    glx_bpool_free[glx_bpool_nfree++] = id;
    return 1;
}
static void glx_bpool_drop_state(unsigned id) {
    if (id >= GLX_BPOOL_LIMIT) return;
    glx_buf_fresh_clear(id);
    glx_bpool_set(id, glx_bpool_mark, 0);
    glx_bpool_set(id, glx_bpool_no, 0);
    glx_bpool_set(id, glx_bpool_unbound, 0);
    glx_bpool_owner[id] = 0;
}
/* Pooled/deleted names and freshly generated names are not live buffer
 * objects until the application first binds/uses them (Mesa DummyBufferObject
 * and immediate hash removal in src/mesa/main/bufferobj.c:662,1773; hidden
 * query behavior mirrors _mesa_IsBuffer() at :2065). */
static int glx_buf_name_hidden(unsigned id) {
    if (id >= GLX_BPOOL_LIMIT) return 0;
    return glx_bpool_is(id, glx_bpool_freeb) || glx_bpool_is(id, glx_bpool_unbound);
}
#define GLX_BIND_SLOTS 16
static unsigned glx_bind_tgt[GLX_BIND_SLOTS], glx_bind_buf[GLX_BIND_SLOTS];
static unsigned char glx_bind_ok[GLX_BIND_SLOTS];
static unsigned long glx_bind_epoch = 1;
static int glx_bind_slot(unsigned target) {
    switch (target) {
    case 0x8892: return 0;  /* ARRAY_BUFFER (context state; element is per-VAO) */
    case 0x88EB: return 1;  /* PIXEL_PACK_BUFFER */
    case 0x88EC: return 2;  /* PIXEL_UNPACK_BUFFER */
    case 0x8C8E: return 3;  /* TRANSFORM_FEEDBACK_BUFFER */
    case 0x8A11: return 4;  /* UNIFORM_BUFFER */
    case 0x8C2A: return 5;  /* TEXTURE_BUFFER */
    case 0x8F36: return 6;  /* COPY_READ_BUFFER */
    case 0x8F37: return 7;  /* COPY_WRITE_BUFFER */
    case 0x8F3F: return 8;  /* DRAW_INDIRECT_BUFFER */
    case 0x92C0: return 9;  /* ATOMIC_COUNTER_BUFFER */
    case 0x90EE: return 10; /* DISPATCH_INDIRECT_BUFFER */
    case 0x90D2: return 11; /* SHADER_STORAGE_BUFFER */
    default: return -1;
    }
}
static int glx_generic_binding_matches(unsigned target, unsigned buf) {
    int sl = glx_bind_slot(target);
    if (sl < 0 || !glx_bind_ok[sl] || glx_bind_tgt[sl] != target || glx_bind_buf[sl] != buf)
        return 0;
    if (target == 0x90D2) return glx_cur_ssbo_bound == buf;
    if (target == 0x8F3F) return glx_cur_draw_indirect_bound == buf;
    if (target == 0x8892) return glx_cur_array_bound == buf;
    return 1;
}
static void glx_note_generic_binding(unsigned target, unsigned buf) {
    if (target == 0x90D2) glx_cur_ssbo_bound = buf;
    else if (target == 0x8F3F) glx_cur_draw_indirect_bound = buf;
    else if (target == 0x8892) glx_cur_array_bound = buf;
    int sl = glx_bind_slot(target);
    if (sl >= 0) {
        glx_bind_ok[sl] = 1; glx_bind_tgt[sl] = target; glx_bind_buf[sl] = buf;
    }
}
static void glx_restore_ssbo_generic_binding(void) {
    RP(glBindBuffer, void (*)(unsigned, unsigned))(0x90D2, glx_cur_ssbo_bound);
}
static unsigned glx_bound_id_for_target(unsigned target) {
    if (target == 0x90D2) return glx_cur_ssbo_bound;
    if (target == 0x8892) return glx_cur_array_bound;
    if (target == 0x8F3F) return glx_cur_draw_indirect_bound;
    int sl = glx_bind_slot(target);
    if (sl >= 0 && glx_bind_ok[sl] && glx_bind_tgt[sl] == target)
        return glx_bind_buf[sl];
    return 0;
}
static void glx_fresh_reset_bound(unsigned target) {
    if (!glx_bpool_fresh_n) return;
    if (target == 0x8F36 || target == 0x8F37) return; /* DSA temp binds bypass cache */
    unsigned id = glx_bound_id_for_target(target);
    if (!id || id >= GLX_BPOOL_LIMIT || !glx_bpool_is(id, glx_bpool_fresh)) return;
    glx_buf_fresh_clear(id);
    glx_bpool_raw_reset(id, target, 1);
    glx_shadow_buffers_deleted(1, &id);
}
static void glx_bind_forget(unsigned id) {
    if (!id) return;
    for (int i = 0; i < GLX_BIND_SLOTS; i++) {
        if (!glx_bind_ok[i] || glx_bind_buf[i] != id) continue;
        RP(glBindBuffer, void (*)(unsigned, unsigned))(glx_bind_tgt[i], 0);
        glx_bind_buf[i] = 0; glx_bind_ok[i] = 0;
    }
}
static void glx_buf_deleted_notify(unsigned id) {
    glx_bind_epoch++;
    if (id && glx_cur_ssbo_bound == id) glx_cur_ssbo_bound = 0;
    if (id && glx_cur_draw_indirect_bound == id) glx_cur_draw_indirect_bound = 0;
    if (id && glx_cur_array_bound == id) glx_cur_array_bound = 0;
    if (id && glx_param_buf == id) glx_param_buf = 0;
    glx_bind_forget(id);
}

typedef struct { int n; unsigned idx[16], buf[16]; long long off[16]; int st[16]; } bi_sv;

static void bi_shift(unsigned bi, bi_sv* s) {
    int mx = 16;
    s->n = 0;
    if (!bi) return;
    DP(glGetIntegerv, F_geti)(0x82DA, &mx);                       /* MAX_VERTEX_ATTRIB_BINDINGS */
    if (mx > 16) mx = 16;
    for (int i = 0; i < mx; i++) {
        int div = 0, buf = 0, st = 0; long long off = 0;
        DP(glGetIntegeri_v, D_gfp)(0x82D6, (unsigned)i, &div);    /* VERTEX_BINDING_DIVISOR */
        if (!div) continue;
        DP(glGetIntegeri_v, D_gfp)(0x8F4F, (unsigned)i, &buf);    /* VERTEX_BINDING_BUFFER */
        if (!buf) continue;
        DP(glGetInteger64i_v, D_gi64)(0x82D7, (unsigned)i, &off); /* VERTEX_BINDING_OFFSET */
        DP(glGetIntegeri_v, D_gfp)(0x82D8, (unsigned)i, &st);     /* VERTEX_BINDING_STRIDE */
        int k = s->n++;
        s->idx[k] = (unsigned)i; s->buf[k] = (unsigned)buf; s->off[k] = off; s->st[k] = st;
        DP(glBindVertexBuffer, M_bvb)((unsigned)i, (unsigned)buf,
                                      (long)(off + (long long)bi * st), st);
    }
}
static void bi_restore(const bi_sv* s) {
    for (int k = 0; k < s->n; k++)
        DP(glBindVertexBuffer, M_bvb)(s->idx[k], s->buf[k], (long)s->off[k], s->st[k]);
}

/* Read baseInstance (and baseVertex for element draws) from an indirect command:
 * use the Zink-style CPU shadow when valid, else one driver map/readback
 * (zink_draw.cpp:103,866; zink_batch.c:1005). */
static int ind_get_bi_bv(int elements, const void* ind, unsigned* bi, unsigned* bv) {
    if (bi) *bi = 0;
    if (bv) *bv = 0;
    if (!ind) return 0;
    int n = elements ? 5 : 4;
    unsigned cmd[5] = {0,0,0,0,0};
    int ib = (int)glx_cur_draw_indirect_bound;           /* tracked DRAW_INDIRECT_BUFFER binding */
    if (ib) {
        if (glx_shadow_read((unsigned)ib, (long)(uintptr_t)ind, cmd, (size_t)n * 4)) {
            if (bi) *bi = elements ? cmd[4] : cmd[3];
            if (bv) *bv = elements ? cmd[3] : 0;
            return 1;
        }
        glx_bsh_ent* ent = glx_bsh_get((unsigned)ib);
        int cb = 0;
        RP(glGetIntegerv, F_geti)(0x8F36, &cb);          /* COPY_READ_BUFFER */
        RP(glBindBuffer, F_uiui)(0x8F36, (unsigned)ib);
        const void* p = NULL;
        if (ent && ent->gl_size > 0 && ent->gl_size <= GLX_BSH_MAXSZ) {
            if (ent->cap < ent->gl_size) {
                unsigned char* nd = realloc(ent->data, ent->gl_size);
                if (nd) { ent->data = nd; ent->cap = ent->gl_size; }
            }
            if (ent->data && ent->cap >= ent->gl_size) {
                p = RP(glMapBufferRange, F_mapr)(0x8F36, 0, (long)ent->gl_size, 0x0001);
                if (p) {
                    memcpy(ent->data, p, ent->gl_size);
                    RP(glUnmapBuffer, F_unmap)(0x8F36);
                    ent->size = ent->gl_size;
                    ent->valid = 1;
                }
            }
        }
        if (ent && ent->valid && glx_shadow_read((unsigned)ib, (long)(uintptr_t)ind, cmd, (size_t)n * 4)) {
            RP(glBindBuffer, F_uiui)(0x8F36, (unsigned)cb);
            if (bi) *bi = elements ? cmd[4] : cmd[3];
            if (bv) *bv = elements ? cmd[3] : 0;
            return 1;
        }
        p = RP(glMapBufferRange, F_mapr)(0x8F36, (long)(uintptr_t)ind,
                                          (long)n * 4, 0x0001);
        if (p) {
            memcpy(cmd, p, (size_t)n * 4);
            RP(glUnmapBuffer, F_unmap)(0x8F36);
        }
        RP(glBindBuffer, F_uiui)(0x8F36, (unsigned)cb);
        if (!p) return 0;
    } else {
        memcpy(cmd, ind, (size_t)n * 4);
    }
    if (bi) *bi = elements ? cmd[4] : cmd[3];
    if (bv) *bv = elements ? cmd[3] : 0;
    return 1;
}

static void dx_drawdbg(const char* fn, int a, int b, int c);
static void dx_drawdbg_post(void);
static int xs_fast_draw(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("SHIM_FAST_DRAW");
        v = e && e[0] == '1';
    }
    return v;
}
GLC void glDrawArraysInstancedBaseInstance(unsigned mode, int first, int count, int inst, unsigned bi) {
    if (xs_fast_draw()) { RP(glDrawArraysInstanced, P_dai0)(mode, first, count, inst); return; }
    dx_drawdbg("DrawArraysInstancedBaseInstance", (int)mode, count, inst);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    int loc_bi = bi ? xb_cur_loc("xl_BaseInstance") : -1;
    bi_sv s; s.n = 0;
    if (bi) bi_shift(bi, &s);
    if (loc_bi >= 0) xb_set_loc(loc_bi, (int)bi);
    RP(glDrawArraysInstanced, P_dai0)(mode, first, count, inst);
    { mrt_draw_call dc = { 2, mode, first, count, inst, 0, 0, NULL }; mrt_extra_draw(&dc); }
    dx_drawdbg_post();
    if (loc_bi >= 0) xb_set_loc(loc_bi, 0);
    if (bi) bi_restore(&s);
}

GLC void glDrawElementsInstancedBaseInstance(unsigned mode, int count, unsigned type, const void* idx,
                                             int inst, unsigned bi) {
    if (xs_fast_draw()) { RP(glDrawElementsInstanced, P_dei0)(mode, count, type, idx, inst); return; }
    dx_drawdbg("DrawElementsInstancedBaseInstance", (int)mode, count, (int)type);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    int loc_bi = bi ? xb_cur_loc("xl_BaseInstance") : -1;
    bi_sv s; s.n = 0;
    if (bi) bi_shift(bi, &s);
    if (loc_bi >= 0) xb_set_loc(loc_bi, (int)bi);
    RP(glDrawElementsInstanced, P_dei0)(mode, count, type, idx, inst);
    { mrt_draw_call dc = { 3, mode, 0, count, inst, 0, type, idx }; mrt_extra_draw(&dc); }
    if (loc_bi >= 0) xb_set_loc(loc_bi, 0);
    if (bi) bi_restore(&s);
}
GLC void glDrawElementsInstancedBaseVertexBaseInstance(unsigned mode, int count, unsigned type, const void* idx,
                                                       int inst, int bv, unsigned bi) {
    if (xs_fast_draw()) { RP(glDrawElementsInstancedBaseVertex, P_deibv0)(mode, count, type, idx, inst, bv); return; }
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    int loc_bi = bi ? xb_cur_loc("xl_BaseInstance") : -1;
    int loc_bv = bv ? xb_cur_loc("xl_BaseVertex") : -1;
    bi_sv s; s.n = 0;
    if (bi) bi_shift(bi, &s);
    if (loc_bi >= 0) xb_set_loc(loc_bi, (int)bi);
    if (loc_bv >= 0) xb_set_loc(loc_bv, bv);
    RP(glDrawElementsInstancedBaseVertex, P_deibv0)(mode, count, type, idx, inst, bv);
    { mrt_draw_call dc = { 5, mode, 0, count, inst, bv, type, idx }; mrt_extra_draw(&dc); }
    if (loc_bv >= 0) xb_set_loc(loc_bv, 0);
    if (loc_bi >= 0) xb_set_loc(loc_bi, 0);
    if (bi) bi_restore(&s);
}

typedef void (*F_drawbufs)(int, const unsigned*);

GLC void glDrawBuffers(int n, const unsigned* b) {
    glx_fb_flush_pending();
    int fb = 0, mx = 4;
    RP(glGetIntegerv, F_geti)(0x8CA6, &fb);
    RP(glGetIntegerv, F_geti)(0x8824, &mx);
    unsigned def = shim_x11_default_fbo();
    int is_def = (!fb || (def && (unsigned)fb == def));
    if (n < 0) n = 0;
    if (n > 16) n = 16;
    unsigned orig[16], t[16];
    for (int i = 0; i < n; i++) {
        unsigned m = b ? b[i] : 0x8CDF;
        if (is_def && m >= 0x0400 /*FRONT_LEFT*/ && m <= 0x0408 /*FRONT_AND_BACK*/)
            m = 0x8CE0;
        orig[i] = m;
    }
    mrt_fbo_set_drawbuffers((unsigned)fb, n, orig);
    int rn = mrt_filter_draw_buffers(orig, n, t, mx > 0 ? mx : 4);
    RP(glDrawBuffers, F_drawbufs)(rn, t);
}

typedef void (*G46_ff)(float, float);
typedef void (*G46_mb)(unsigned);
typedef void (*G46_dai)(unsigned, const void*);
typedef void (*G46_dei)(unsigned, unsigned, const void*);
typedef void (*G46_bb)(unsigned, unsigned);
typedef void (*G46_gnufv)(unsigned, int, int, float*);
typedef void (*G46_fbl)(unsigned, unsigned, unsigned, int, int);

/* GL_PARAMETER_BUFFER binding (ES cannot bind it, so we track it ourselves) */
unsigned glx_param_buf;

GLC void glBindBuffer(unsigned target, unsigned buf) {
    if (target == 0x80EE) { glx_param_buf = buf; if (buf) glx_buf_touch(buf); return; } /* GL_PARAMETER_BUFFER */
    if (target == 0x90D2) glx_cur_ssbo_bound = buf;             /* SHADER_STORAGE_BUFFER */
    else if (target == 0x8F3F) glx_cur_draw_indirect_bound = buf; /* DRAW_INDIRECT_BUFFER */
    else if (target == 0x8892) glx_cur_array_bound = buf;       /* ARRAY_BUFFER */
    if (buf) glx_buf_note_target(buf, target);
    int sl = glx_bind_slot(target);
    if (sl >= 0) {
        if (glx_bind_ok[sl] && glx_bind_tgt[sl] == target && glx_bind_buf[sl] == buf) {
            /* Elide redundant bind as in Mesa bind_buffer_object()
             * (src/mesa/main/bufferobj.c:1338); the cache only tracks driver
             * state that is already current, matching state-set dedup
             * (cf. st_validate_state(), st_util.h:119). */
            return;
        }
        glx_bind_ok[sl] = 1; glx_bind_tgt[sl] = target; glx_bind_buf[sl] = buf;
    }
    RP(glBindBuffer, G46_bb)(target, buf);
}

/* ===== GL 4.6 ===== */

GLC void glPolygonOffsetClamp(float factor, float units, float clamp) {
    if (clamp != 0.0f && gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] glPolygonOffsetClamp: clamp=%g ignored\n", (double)clamp);
    RP(glPolygonOffset, G46_ff)(factor, units);
}

/* Reads a uint from GL_PARAMETER_BUFFER at byte offset `off`. 1 = ok. */
static int g46_read_count(long off, unsigned* n) {
    int sv = 0, ok = 0;
    if (!glx_param_buf) {
        if (gl_emul_debug_enabled())
            fprintf(stderr, "[gl_emul] MultiDraw*IndirectCount: no GL_PARAMETER_BUFFER bound\n");
        return 0;
    }
    RP(glGetIntegerv, F_geti)(0x8F36, &sv);                      /* COPY_READ_BUFFER binding */
    RP(glBindBuffer, G46_bb)(0x8F36, glx_param_buf);
    const uint32_t* p = RP(glMapBufferRange, F_mapr)(0x8F36, off, 4, 0x0001);
    if (p) { *n = *p; ok = 1; RP(glUnmapBuffer, F_unmap)(0x8F36); }
    RP(glBindBuffer, G46_bb)(0x8F36, (unsigned)sv);
    return ok;
}

GLC void glMultiDrawArraysIndirectCount(unsigned mode, const void* indirect, long drawcount,
                                        int maxdraw, int stride) {
    unsigned n = 0;
    if (maxdraw <= 0 || !g46_read_count(drawcount, &n)) return;
    if (n > (unsigned)maxdraw) n = (unsigned)maxdraw;
    size_t st = stride ? (size_t)stride : 16;                    /* DrawArraysIndirectCommand */
    for (unsigned i = 0; i < n; i++)
        glDrawArraysIndirect(mode, (const char*)indirect + (size_t)i * st);
}

GLC void glMultiDrawElementsIndirectCount(unsigned mode, unsigned type, const void* indirect,
                                          long drawcount, int maxdraw, int stride) {
    unsigned n = 0;
    if (maxdraw <= 0 || !g46_read_count(drawcount, &n)) return;
    if (n > (unsigned)maxdraw) n = (unsigned)maxdraw;
    size_t st = stride ? (size_t)stride : 20;                    /* DrawElementsIndirectCommand */
    for (unsigned i = 0; i < n; i++)
        glDrawElementsIndirect(mode, type, (const char*)indirect + (size_t)i * st);
}

/* ===== GL 4.5 ===== */

GLC void glTextureBarrier(void) {
    /* TEXTURE_FETCH_BARRIER_BIT | FRAMEBUFFER_BARRIER_BIT */
    RP(glMemoryBarrier, G46_mb)(0x00000008u | 0x00000400u);
}

GLC void glGetnTexImage(unsigned target, int level, unsigned fmt, unsigned type, int bufSize, void* px) {
    (void)bufSize;
    glGetTexImage(target, level, fmt, type, px);
}

GLC void glGetnCompressedTexImage(unsigned target, int level, int bufSize, void* img) {
    (void)bufSize;
    glGetCompressedTexImage(target, level, img);
}

/* doubles are not supported on ES: read as float and widen */
GLC void glGetnUniformdv(unsigned prog, int loc, int bufSize, double* p) {
    int n = bufSize / 8;
    if (n <= 0 || !p) return;
    float* f = calloc((size_t)n, sizeof *f);
    if (!f) return;
    RP(glGetnUniformfv, G46_gnufv)(prog, loc, n * 4, f);
    for (int i = 0; i < n; i++) p[i] = (double)f[i];
    free(f);
}

/* RGBA8 / RGBA32F read-back through an FBO (2D, 3D and array textures) */
GLC void glGetTextureSubImage(unsigned tex, int level, int xo, int yo, int zo,
                              int w, int h, int d, unsigned fmt, unsigned type,
                              int bufSize, void* px) {
    (void)bufSize;
    if (!tex || !px || w <= 0 || h <= 0 || d <= 0) return;
    unsigned orig_tex = tex;
    int qlevel = level;
    tv_view* vv = tv_view_find(tex);
    unsigned tg = 0;
    if (vv) {
        orig_tex = vv->orig;
        qlevel = level + vv->minlevel;
        const tv_info* oi = tv_get(orig_tex);
        tg = oi && oi->target ? oi->target : vv->target;
    } else {
        const tv_info* ti = tv_get(tex);
        tg = ti && ti->target ? ti->target : ((tex < DSA_MAXTEX && dsa_tt[tex]) ? dsa_tt[tex] : 0x0DE1);
    }
    if (!tg) tg = 0x0DE1;
    int outcomp = (fmt == 0x1903) ? 1 : (fmt == 0x8227) ? 2 : ((fmt == 0x1907 || fmt == 0x80E0) ? 3 : 4);
    int bpc = (type == 0x1406 || type == 0x1405 || type == 0x1404) ? 4 :
              ((type == 0x140B || type == 0x1403 || type == 0x1402) ? 2 : 1);
    size_t slice = (size_t)w * (size_t)h * (size_t)outcomp * (size_t)bpc;

    int rfb = 0, pack = 4;
    RP(glGetIntegerv, F_geti)(0x8CAA, &rfb);
    RP(glGetIntegerv, F_geti)(0x0D05, &pack);
    RP(glPixelStorei, F_pstore)(0x0D05, 1);

    unsigned fbo = 0;
    RP(glGenFramebuffers, F_genfb)(1, &fbo);
    glBindFramebuffer(0x8CA8, fbo);
    gti_failed = 0;
    for (int z = 0; z < d; z++) {
        int layer = zo + z;
        if (vv) layer += vv->minlayer;
        if (tg == 0x8513) {                                     /* cubemap: zo = face */
            unsigned face = (unsigned)((zo + z) % 6);
            RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, 0x8515 + face, orig_tex, qlevel);
        } else if (tg == 0x0DE1 || tg == 0x0DE0) {              /* 2D */
            RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, tg, orig_tex, qlevel);
        } else {                                                /* 3D / 2D array / cube array */
            RP(glFramebufferTextureLayer, G46_fbl)(0x8CA8, 0x8CE0, orig_tex, qlevel, layer);
        }
        if (RP(glCheckFramebufferStatus, F_chkfb)(0x8CA8) != 0x8CD5) {
            gti_failed = 1;
            if (gl_emul_debug_enabled())
                fprintf(stderr, "[gl_emul] glGetTextureSubImage: incomplete FBO (tex=%u tgt=0x%x lvl=%d layer=%d)\n",
                        orig_tex, tg, qlevel, layer);
            break;
        }
        gti_read_fbo(xo, yo, w, h, fmt, type, (uint8_t*)px + (size_t)z * slice);
        if (gti_failed) break;
    }
    glBindFramebuffer(0x8CA8, (unsigned)rfb);
    RP(glDeleteFramebuffers, F_delfb)(1, &fbo);
    RP(glPixelStorei, F_pstore)(0x0D05, pack);
}

GLC void glGetCompressedTextureSubImage(unsigned tex, int level, int xo, int yo, int zo,
                                        int w, int h, int d, int bufSize, void* px) {
    (void)tex; (void)level; (void)xo; (void)yo; (void)zo; (void)w; (void)h; (void)d;
    (void)bufSize; (void)px;
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] glGetCompressedTextureSubImage is not supported on ES (ignored)\n");
}

/* ===== Q) ARB_shader_objects: generic handle (shader+program) over ES ===== */
typedef unsigned char (*Q_is)(unsigned);
typedef unsigned (*Q_crs)(unsigned);
typedef unsigned (*Q_crp)(void);
typedef void (*Q_u)(unsigned);
typedef void (*Q_uu)(unsigned, unsigned);
typedef void (*Q_giv)(unsigned, unsigned, int*);
typedef void (*Q_log)(unsigned, int, int*, char*);
typedef void (*Q_att)(unsigned, int, int*, unsigned*);

#define QA_PROGRAM_OBJECT 0x8B40
#define QA_SHADER_OBJECT  0x8B48
#define QA_OBJECT_TYPE    0x8B4E

static int qa_isprog(unsigned h) { return h && RP(glIsProgram, Q_is)(h); }

GLC unsigned glCreateShaderObjectARB(unsigned type) { return RP(glCreateShader, Q_crs)(type); }
GLC unsigned glCreateProgramObjectARB(void)         { return RP(glCreateProgram, Q_crp)(); }

GLC void glDeleteObjectARB(unsigned h) {
    if (!h) return;                                   /* spec: 0 is ignored */
    if (qa_isprog(h)) glDeleteProgram(h);             /* our wrapper (cc_forget/dsb) */
    else if (RP(glIsShader, Q_is)(h)) glDeleteShader(h);
}

GLC unsigned glGetHandleARB(unsigned pname) {
    int p = 0;
    if (pname != QA_PROGRAM_OBJECT) return 0;
    RP(glGetIntegerv, F_geti)(0x8B8D, &p);            /* CURRENT_PROGRAM */
    return (unsigned)p;
}

GLC void glAttachObjectARB(unsigned c, unsigned o) { glAttachShader(c, o); }
GLC void glDetachObjectARB(unsigned c, unsigned o) { glDetachShader(c, o); }

/* route through our glShaderSource so GLSL translation is applied */
GLC void glShaderSourceARB(unsigned sh, int n, const char* const* s, const int* len) {
    glShaderSource(sh, n, s, len);
}
GLC void glUseProgramObjectARB(unsigned p) { glUseProgram(p); }   /* keeps cc_apply/dsb */

GLC void glGetObjectParameterivARB(unsigned obj, unsigned pname, int* v) {
    int isp = qa_isprog(obj);
    if (pname == QA_OBJECT_TYPE) { *v = isp ? QA_PROGRAM_OBJECT : QA_SHADER_OBJECT; return; }
    /* remaining tokens (0x8B80..0x8B88, SUBTYPE=0x8B4F=SHADER_TYPE) match core */
    if (isp) RP(glGetProgramiv, Q_giv)(obj, pname, v);
    else     RP(glGetShaderiv,  Q_giv)(obj, pname, v);
}

GLC void glGetObjectParameterfvARB(unsigned obj, unsigned pname, float* v) {
    int i = 0;
    glGetObjectParameterivARB(obj, pname, &i);
    *v = (float)i;
}

GLC void glGetInfoLogARB(unsigned obj, int max, int* len, char* log) {
    if (qa_isprog(obj)) RP(glGetProgramInfoLog, Q_log)(obj, max, len, log);
    else                RP(glGetShaderInfoLog,  Q_log)(obj, max, len, log);
}

GLC void glGetAttachedObjectsARB(unsigned c, int max, int* count, unsigned* o) {
    RP(glGetAttachedShaders, Q_att)(c, max, count, o);
}

/* ===== R) GL_ARB_robustness over KHR_robustness (core in ES 3.2) ===== */
typedef unsigned (*R_grs)(void);
typedef void (*R_rnp)(int, int, int, int, unsigned, unsigned, int, void*);
typedef void (*R_gnu)(unsigned, int, int, void*);

GLC unsigned glGetGraphicsResetStatusARB(void) {
    return RP(glGetGraphicsResetStatus, R_grs)();
}

GLC void glReadnPixelsARB(int x, int y, int w, int h, unsigned fmt, unsigned type,
                          int bufSize, void* data) {
    RP(glReadnPixels, R_rnp)(x, y, w, h, fmt, type, bufSize, data);
}

GLC void glGetnUniformfvARB(unsigned prog, int loc, int bufSize, float* p) {
    RP(glGetnUniformfv, R_gnu)(prog, loc, bufSize, p);
}
GLC void glGetnUniformivARB(unsigned prog, int loc, int bufSize, int* p) {
    RP(glGetnUniformiv, R_gnu)(prog, loc, bufSize, p);
}
GLC void glGetnUniformuivARB(unsigned prog, int loc, int bufSize, unsigned* p) {
    RP(glGetnUniformuiv, R_gnu)(prog, loc, bufSize, p);
}

GLC void glGetnUniformdvARB(unsigned prog, int loc, int bufSize, double* p) {
    glGetnUniformdv(prog, loc, bufSize, p);
}
GLC void glGetnTexImageARB(unsigned t, int lv, unsigned fmt, unsigned type, int bufSize, void* px) {
    glGetnTexImage(t, lv, fmt, type, bufSize, px);
}
GLC void glGetnCompressedTexImageARB(unsigned t, int lv, int bufSize, void* img) {
    glGetnCompressedTexImage(t, lv, bufSize, img);
}

typedef void (*glc_fn_u1)(unsigned int);
typedef int (*glc_fn_getloc)(unsigned int, const char*);
typedef void (*glc_fn_active)(unsigned int, unsigned int, int, int*, int*, unsigned int*, char*);
typedef void (*glc_fn_bindattr)(unsigned int, unsigned int, const char*);

typedef void (*glc_fn_u1f)(int, float);
typedef void (*glc_fn_u2f)(int, float, float);
typedef void (*glc_fn_u3f)(int, float, float, float);
typedef void (*glc_fn_u4f)(int, float, float, float, float);
typedef void (*glc_fn_u1i)(int, int);
typedef void (*glc_fn_u2i)(int, int, int);
typedef void (*glc_fn_u3i)(int, int, int, int);
typedef void (*glc_fn_u4i)(int, int, int, int, int);

typedef void (*glc_fn_u1fv)(int, int, const float*);
typedef void (*glc_fn_u2fv)(int, int, const float*);
typedef void (*glc_fn_u3fv)(int, int, const float*);
typedef void (*glc_fn_u4fv)(int, int, const float*);
typedef void (*glc_fn_u1iv)(int, int, const int*);
typedef void (*glc_fn_u2iv)(int, int, const int*);
typedef void (*glc_fn_u3iv)(int, int, const int*);
typedef void (*glc_fn_u4iv)(int, int, const int*);

typedef void (*glc_fn_umat)(int, int, unsigned char, const float*);
typedef void (*glc_fn_getufv)(unsigned int, int, float*);
typedef void (*glc_fn_getuiv)(unsigned int, int, int*);

typedef void (*glc_fn_va1f)(unsigned int, float);
typedef void (*glc_fn_va1s)(unsigned int, short);
typedef void (*glc_fn_va1d)(unsigned int, double);
typedef void (*glc_fn_va2f)(unsigned int, float, float);
typedef void (*glc_fn_va2s)(unsigned int, short, short);
typedef void (*glc_fn_va2d)(unsigned int, double, double);
typedef void (*glc_fn_va3f)(unsigned int, float, float, float);
typedef void (*glc_fn_va3s)(unsigned int, short, short, short);
typedef void (*glc_fn_va3d)(unsigned int, double, double, double);
typedef void (*glc_fn_va4f)(unsigned int, float, float, float, float);
typedef void (*glc_fn_va4s)(unsigned int, short, short, short, short);
typedef void (*glc_fn_va4d)(unsigned int, double, double, double, double);
typedef void (*glc_fn_va4nub)(unsigned int, unsigned char, unsigned char, unsigned char, unsigned char);

typedef void (*glc_fn_va1fv)(unsigned int, const float*);
typedef void (*glc_fn_va1sv)(unsigned int, const short*);
typedef void (*glc_fn_va1dv)(unsigned int, const double*);
typedef void (*glc_fn_va2fv)(unsigned int, const float*);
typedef void (*glc_fn_va2sv)(unsigned int, const short*);
typedef void (*glc_fn_va2dv)(unsigned int, const double*);
typedef void (*glc_fn_va3fv)(unsigned int, const float*);
typedef void (*glc_fn_va3sv)(unsigned int, const short*);
typedef void (*glc_fn_va3dv)(unsigned int, const double*);
typedef void (*glc_fn_va4fv)(unsigned int, const float*);
typedef void (*glc_fn_va4sv)(unsigned int, const short*);
typedef void (*glc_fn_va4dv)(unsigned int, const double*);
typedef void (*glc_fn_va4iv)(unsigned int, const int*);
typedef void (*glc_fn_va4bv)(unsigned int, const signed char*);
typedef void (*glc_fn_va4ubv)(unsigned int, const unsigned char*);
typedef void (*glc_fn_va4usv)(unsigned int, const unsigned short*);
typedef void (*glc_fn_va4uiv)(unsigned int, const unsigned int*);
typedef void (*glc_fn_va4nbv)(unsigned int, const signed char*);
typedef void (*glc_fn_va4nsv)(unsigned int, const short*);
typedef void (*glc_fn_va4niv)(unsigned int, const int*);
typedef void (*glc_fn_va4nubv)(unsigned int, const unsigned char*);
typedef void (*glc_fn_va4nusv)(unsigned int, const unsigned short*);
typedef void (*glc_fn_va4nuiv)(unsigned int, const unsigned int*);

typedef void (*glc_fn_vaptr)(unsigned int, int, unsigned int, unsigned char, int, const void*);
typedef void (*glc_fn_vaidx)(unsigned int);
typedef void (*glc_fn_getvadv)(unsigned int, unsigned int, double*);
typedef void (*glc_fn_getvafv)(unsigned int, unsigned int, float*);
typedef void (*glc_fn_getvaiv)(unsigned int, unsigned int, int*);
typedef void (*glc_fn_getvaptrv)(unsigned int, unsigned int, void**);

/* Shader / program / uniform / attrib ARB -> GLC void */
GLC void glCompileShaderARB(unsigned int shader) {
    glc_fn_u1 fn = (glc_fn_u1)glc_resolve_gl_sym("glCompileShader");
    if (fn) fn(shader);
}
GLC void glLinkProgramARB(unsigned int program) {
    glc_fn_u1 fn = (glc_fn_u1)glc_resolve_gl_sym("glLinkProgram");
    if (fn) fn(program);
}
GLC void glValidateProgramARB(unsigned int program) {
    glc_fn_u1 fn = (glc_fn_u1)glc_resolve_gl_sym("glValidateProgram");
    if (fn) fn(program);
}
GLC int glGetUniformLocationARB(unsigned int program, const char* name) {
    glc_fn_getloc fn = (glc_fn_getloc)glc_resolve_gl_sym("glGetUniformLocation");
    return fn ? fn(program, name) : -1;
}
GLC void glGetActiveUniformARB(unsigned int program, unsigned int index, int bufSize, int* length, int* size, unsigned int* type, char* name) {
    glc_fn_active fn = (glc_fn_active)glc_resolve_gl_sym("glGetActiveUniform");
    if (fn) fn(program, index, bufSize, length, size, type, name);
}
GLC void glBindAttribLocationARB(unsigned int program, unsigned int index, const char* name) {
    glc_fn_bindattr fn = (glc_fn_bindattr)glc_resolve_gl_sym("glBindAttribLocation");
    if (fn) fn(program, index, name);
}
GLC void glGetActiveAttribARB(unsigned int program, unsigned int index, int bufSize, int* length, int* size, unsigned int* type, char* name) {
    glc_fn_active fn = (glc_fn_active)glc_resolve_gl_sym("glGetActiveAttrib");
    if (fn) fn(program, index, bufSize, length, size, type, name);
}
GLC int glGetAttribLocationARB(unsigned int program, const char* name) {
    glc_fn_getloc fn = (glc_fn_getloc)glc_resolve_gl_sym("glGetAttribLocation");
    return fn ? fn(program, name) : -1;
}

/* Uniform scalars & vectors ARB -> GLC void */
GLC void glUniform1fARB(int loc, float v0) {
    glc_fn_u1f fn = (glc_fn_u1f)glc_resolve_gl_sym("glUniform1f");
    if (fn) fn(loc, v0);
}
GLC void glUniform2fARB(int loc, float v0, float v1) {
    glc_fn_u2f fn = (glc_fn_u2f)glc_resolve_gl_sym("glUniform2f");
    if (fn) fn(loc, v0, v1);
}
GLC void glUniform3fARB(int loc, float v0, float v1, float v2) {
    glc_fn_u3f fn = (glc_fn_u3f)glc_resolve_gl_sym("glUniform3f");
    if (fn) fn(loc, v0, v1, v2);
}
GLC void glUniform4fARB(int loc, float v0, float v1, float v2, float v3) {
    glc_fn_u4f fn = (glc_fn_u4f)glc_resolve_gl_sym("glUniform4f");
    if (fn) fn(loc, v0, v1, v2, v3);
}
GLC void glUniform1iARB(int loc, int v0) {
    glc_fn_u1i fn = (glc_fn_u1i)glc_resolve_gl_sym("glUniform1i");
    if (fn) fn(loc, v0);
}
GLC void glUniform2iARB(int loc, int v0, int v1) {
    glc_fn_u2i fn = (glc_fn_u2i)glc_resolve_gl_sym("glUniform2i");
    if (fn) fn(loc, v0, v1);
}
GLC void glUniform3iARB(int loc, int v0, int v1, int v2) {
    glc_fn_u3i fn = (glc_fn_u3i)glc_resolve_gl_sym("glUniform3i");
    if (fn) fn(loc, v0, v1, v2);
}
GLC void glUniform4iARB(int loc, int v0, int v1, int v2, int v3) {
    glc_fn_u4i fn = (glc_fn_u4i)glc_resolve_gl_sym("glUniform4i");
    if (fn) fn(loc, v0, v1, v2, v3);
}

GLC void glUniform1fvARB(int loc, int count, const float* val) {
    glc_fn_u1fv fn = (glc_fn_u1fv)glc_resolve_gl_sym("glUniform1fv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform2fvARB(int loc, int count, const float* val) {
    glc_fn_u2fv fn = (glc_fn_u2fv)glc_resolve_gl_sym("glUniform2fv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform3fvARB(int loc, int count, const float* val) {
    glc_fn_u3fv fn = (glc_fn_u3fv)glc_resolve_gl_sym("glUniform3fv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform4fvARB(int loc, int count, const float* val) {
    glc_fn_u4fv fn = (glc_fn_u4fv)glc_resolve_gl_sym("glUniform4fv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform1ivARB(int loc, int count, const int* val) {
    glc_fn_u1iv fn = (glc_fn_u1iv)glc_resolve_gl_sym("glUniform1iv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform2ivARB(int loc, int count, const int* val) {
    glc_fn_u2iv fn = (glc_fn_u2iv)glc_resolve_gl_sym("glUniform2iv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform3ivARB(int loc, int count, const int* val) {
    glc_fn_u3iv fn = (glc_fn_u3iv)glc_resolve_gl_sym("glUniform3iv");
    if (fn) fn(loc, count, val);
}
GLC void glUniform4ivARB(int loc, int count, const int* val) {
    glc_fn_u4iv fn = (glc_fn_u4iv)glc_resolve_gl_sym("glUniform4iv");
    if (fn) fn(loc, count, val);
}

/* Uniform matrices & getters ARB -> GLC void */
GLC void glUniformMatrix2fvARB(int loc, int count, unsigned char transpose, const float* val) {
    glc_fn_umat fn = (glc_fn_umat)glc_resolve_gl_sym("glUniformMatrix2fv");
    if (fn) fn(loc, count, transpose, val);
}
GLC void glUniformMatrix3fvARB(int loc, int count, unsigned char transpose, const float* val) {
    glc_fn_umat fn = (glc_fn_umat)glc_resolve_gl_sym("glUniformMatrix3fv");
    if (fn) fn(loc, count, transpose, val);
}
GLC void glUniformMatrix4fvARB(int loc, int count, unsigned char transpose, const float* val) {
    glc_fn_umat fn = (glc_fn_umat)glc_resolve_gl_sym("glUniformMatrix4fv");
    if (fn) fn(loc, count, transpose, val);
}
GLC void glGetUniformfvARB(unsigned int prog, int loc, float* params) {
    glc_fn_getufv fn = (glc_fn_getufv)glc_resolve_gl_sym("glGetUniformfv");
    if (fn) fn(prog, loc, params);
}
GLC void glGetUniformivARB(unsigned int prog, int loc, int* params) {
    glc_fn_getuiv fn = (glc_fn_getuiv)glc_resolve_gl_sym("glGetUniformiv");
    if (fn) fn(prog, loc, params);
}

/* VertexAttrib ARB -> GLC void */
GLC void glVertexAttrib1fARB(unsigned int idx, float x) {
    glc_fn_va1f fn = (glc_fn_va1f)glc_resolve_gl_sym("glVertexAttrib1f");
    if (fn) fn(idx, x);
}
GLC void glVertexAttrib1sARB(unsigned int idx, short x) {
    glc_fn_va1s fn = (glc_fn_va1s)glc_resolve_gl_sym("glVertexAttrib1s");
    if (fn) fn(idx, x);
}
GLC void glVertexAttrib1dARB(unsigned int idx, double x) {
    glc_fn_va1d fn = (glc_fn_va1d)glc_resolve_gl_sym("glVertexAttrib1d");
    if (fn) fn(idx, x);
}
GLC void glVertexAttrib2fARB(unsigned int idx, float x, float y) {
    glc_fn_va2f fn = (glc_fn_va2f)glc_resolve_gl_sym("glVertexAttrib2f");
    if (fn) fn(idx, x, y);
}
GLC void glVertexAttrib2sARB(unsigned int idx, short x, short y) {
    glc_fn_va2s fn = (glc_fn_va2s)glc_resolve_gl_sym("glVertexAttrib2s");
    if (fn) fn(idx, x, y);
}
GLC void glVertexAttrib2dARB(unsigned int idx, double x, double y) {
    glc_fn_va2d fn = (glc_fn_va2d)glc_resolve_gl_sym("glVertexAttrib2d");
    if (fn) fn(idx, x, y);
}
GLC void glVertexAttrib3fARB(unsigned int idx, float x, float y, float z) {
    glc_fn_va3f fn = (glc_fn_va3f)glc_resolve_gl_sym("glVertexAttrib3f");
    if (fn) fn(idx, x, y, z);
}
GLC void glVertexAttrib3sARB(unsigned int idx, short x, short y, short z) {
    glc_fn_va3s fn = (glc_fn_va3s)glc_resolve_gl_sym("glVertexAttrib3s");
    if (fn) fn(idx, x, y, z);
}
GLC void glVertexAttrib3dARB(unsigned int idx, double x, double y, double z) {
    glc_fn_va3d fn = (glc_fn_va3d)glc_resolve_gl_sym("glVertexAttrib3d");
    if (fn) fn(idx, x, y, z);
}
GLC void glVertexAttrib4fARB(unsigned int idx, float x, float y, float z, float w) {
    glc_fn_va4f fn = (glc_fn_va4f)glc_resolve_gl_sym("glVertexAttrib4f");
    if (fn) fn(idx, x, y, z, w);
}
GLC void glVertexAttrib4sARB(unsigned int idx, short x, short y, short z, short w) {
    glc_fn_va4s fn = (glc_fn_va4s)glc_resolve_gl_sym("glVertexAttrib4s");
    if (fn) fn(idx, x, y, z, w);
}
GLC void glVertexAttrib4dARB(unsigned int idx, double x, double y, double z, double w) {
    glc_fn_va4d fn = (glc_fn_va4d)glc_resolve_gl_sym("glVertexAttrib4d");
    if (fn) fn(idx, x, y, z, w);
}
GLC void glVertexAttrib4NubARB(unsigned int idx, unsigned char x, unsigned char y, unsigned char z, unsigned char w) {
    glc_fn_va4nub fn = (glc_fn_va4nub)glc_resolve_gl_sym("glVertexAttrib4Nub");
    if (fn) fn(idx, x, y, z, w);
}

GLC void glVertexAttrib1fvARB(unsigned int idx, const float* v) {
    glc_fn_va1fv fn = (glc_fn_va1fv)glc_resolve_gl_sym("glVertexAttrib1fv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib1svARB(unsigned int idx, const short* v) {
    glc_fn_va1sv fn = (glc_fn_va1sv)glc_resolve_gl_sym("glVertexAttrib1sv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib1dvARB(unsigned int idx, const double* v) {
    glc_fn_va1dv fn = (glc_fn_va1dv)glc_resolve_gl_sym("glVertexAttrib1dv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib2fvARB(unsigned int idx, const float* v) {
    glc_fn_va2fv fn = (glc_fn_va2fv)glc_resolve_gl_sym("glVertexAttrib2fv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib2svARB(unsigned int idx, const short* v) {
    glc_fn_va2sv fn = (glc_fn_va2sv)glc_resolve_gl_sym("glVertexAttrib2sv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib2dvARB(unsigned int idx, const double* v) {
    glc_fn_va2dv fn = (glc_fn_va2dv)glc_resolve_gl_sym("glVertexAttrib2dv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib3fvARB(unsigned int idx, const float* v) {
    glc_fn_va3fv fn = (glc_fn_va3fv)glc_resolve_gl_sym("glVertexAttrib3fv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib3svARB(unsigned int idx, const short* v) {
    glc_fn_va3sv fn = (glc_fn_va3sv)glc_resolve_gl_sym("glVertexAttrib3sv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib3dvARB(unsigned int idx, const double* v) {
    glc_fn_va3dv fn = (glc_fn_va3dv)glc_resolve_gl_sym("glVertexAttrib3dv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4fvARB(unsigned int idx, const float* v) {
    glc_fn_va4fv fn = (glc_fn_va4fv)glc_resolve_gl_sym("glVertexAttrib4fv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4svARB(unsigned int idx, const short* v) {
    glc_fn_va4sv fn = (glc_fn_va4sv)glc_resolve_gl_sym("glVertexAttrib4sv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4dvARB(unsigned int idx, const double* v) {
    glc_fn_va4dv fn = (glc_fn_va4dv)glc_resolve_gl_sym("glVertexAttrib4dv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4ivARB(unsigned int idx, const int* v) {
    glc_fn_va4iv fn = (glc_fn_va4iv)glc_resolve_gl_sym("glVertexAttrib4iv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4bvARB(unsigned int idx, const signed char* v) {
    glc_fn_va4bv fn = (glc_fn_va4bv)glc_resolve_gl_sym("glVertexAttrib4bv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4ubvARB(unsigned int idx, const unsigned char* v) {
    glc_fn_va4ubv fn = (glc_fn_va4ubv)glc_resolve_gl_sym("glVertexAttrib4ubv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4usvARB(unsigned int idx, const unsigned short* v) {
    glc_fn_va4usv fn = (glc_fn_va4usv)glc_resolve_gl_sym("glVertexAttrib4usv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4uivARB(unsigned int idx, const unsigned int* v) {
    glc_fn_va4uiv fn = (glc_fn_va4uiv)glc_resolve_gl_sym("glVertexAttrib4uiv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4NbvARB(unsigned int idx, const signed char* v) {
    glc_fn_va4nbv fn = (glc_fn_va4nbv)glc_resolve_gl_sym("glVertexAttrib4Nbv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4NsvARB(unsigned int idx, const short* v) {
    glc_fn_va4nsv fn = (glc_fn_va4nsv)glc_resolve_gl_sym("glVertexAttrib4Nsv");
    if (fn) fn(idx, v);
}

GLC void glVertexAttrib4NivARB(unsigned int idx, const int* v) {
    glc_fn_va4niv fn = (glc_fn_va4niv)glc_resolve_gl_sym("glVertexAttrib4Niv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4NubvARB(unsigned int idx, const unsigned char* v) {
    glc_fn_va4nubv fn = (glc_fn_va4nubv)glc_resolve_gl_sym("glVertexAttrib4Nubv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4NusvARB(unsigned int idx, const unsigned short* v) {
    glc_fn_va4nusv fn = (glc_fn_va4nusv)glc_resolve_gl_sym("glVertexAttrib4Nusv");
    if (fn) fn(idx, v);
}
GLC void glVertexAttrib4NuivARB(unsigned int idx, const unsigned int* v) {
    glc_fn_va4nuiv fn = (glc_fn_va4nuiv)glc_resolve_gl_sym("glVertexAttrib4Nuiv");
    if (fn) fn(idx, v);
}

GLC void glVertexAttribPointerARB(unsigned int idx, int size, unsigned int type, unsigned char normalized, int stride, const void* ptr) {
    glc_fn_vaptr fn = (glc_fn_vaptr)glc_resolve_gl_sym("glVertexAttribPointer");
    if (fn) fn(idx, size, type, normalized, stride, ptr);
}
GLC void glEnableVertexAttribArrayARB(unsigned int idx) {
    glc_fn_vaidx fn = (glc_fn_vaidx)glc_resolve_gl_sym("glEnableVertexAttribArray");
    if (fn) fn(idx);
}
GLC void glDisableVertexAttribArrayARB(unsigned int idx) {
    glc_fn_vaidx fn = (glc_fn_vaidx)glc_resolve_gl_sym("glDisableVertexAttribArray");
    if (fn) fn(idx);
}
GLC void glGetVertexAttribdvARB(unsigned int idx, unsigned int pname, double* params) {
    glc_fn_getvadv fn = (glc_fn_getvadv)glc_resolve_gl_sym("glGetVertexAttribdv");
    if (fn) fn(idx, pname, params);
}
GLC void glGetVertexAttribfvARB(unsigned int idx, unsigned int pname, float* params) {
    glc_fn_getvafv fn = (glc_fn_getvafv)glc_resolve_gl_sym("glGetVertexAttribfv");
    if (fn) fn(idx, pname, params);
}
GLC void glGetVertexAttribivARB(unsigned int idx, unsigned int pname, int* params) {
    glc_fn_getvaiv fn = (glc_fn_getvaiv)glc_resolve_gl_sym("glGetVertexAttribiv");
    if (fn) fn(idx, pname, params);
}
GLC void glGetVertexAttribPointervARB(unsigned int idx, unsigned int pname, void** ptr) {
    glc_fn_getvaptrv fn = (glc_fn_getvaptrv)glc_resolve_gl_sym("glGetVertexAttribPointerv");
    if (fn) fn(idx, pname, ptr);
}


/* ===== Remaining getproc MISS: legacy colour setters, EdgeFlag, GetShaderSourceARB, GetnXxxARB ===== */

/* Cached resolve: glColor* is called per vertex, so avoid dlsym on every call. */
typedef void (*glc_fn_c4f)(float, float, float, float);
static void glc_color4f(float r, float g, float b, float a) {
    static glc_fn_c4f fn;
    if (!fn) fn = (glc_fn_c4f)glc_resolve_gl_sym("glColor4f");
    if (fn) fn(r, g, b, a);
}

/* GL signed -> float: f = (2c + 1) / (2^bits - 1) */
#define GLC_SB(v) (((float)(v) * 2.0f + 1.0f) / 255.0f)
#define GLC_SS(v) (((float)(v) * 2.0f + 1.0f) / 65535.0f)
#define GLC_SI(v) ((float)(((double)(v) * 2.0 + 1.0) / 4294967295.0))

GLC void glColor3b(signed char r, signed char g, signed char b) {
    glc_color4f(GLC_SB(r), GLC_SB(g), GLC_SB(b), 1.0f);
}
GLC void glColor3s(short r, short g, short b) {
    glc_color4f(GLC_SS(r), GLC_SS(g), GLC_SS(b), 1.0f);
}
GLC void glColor3i(int r, int g, int b) {
    glc_color4f(GLC_SI(r), GLC_SI(g), GLC_SI(b), 1.0f);
}
GLC void glColor4b(signed char r, signed char g, signed char b, signed char a) {
    glc_color4f(GLC_SB(r), GLC_SB(g), GLC_SB(b), GLC_SB(a));
}
GLC void glColor4s(short r, short g, short b, short a) {
    glc_color4f(GLC_SS(r), GLC_SS(g), GLC_SS(b), GLC_SS(a));
}
GLC void glColor4i(int r, int g, int b, int a) {
    glc_color4f(GLC_SI(r), GLC_SI(g), GLC_SI(b), GLC_SI(a));
}

/* ES has no edge flags: accepted and ignored (polygons are always filled/drawn whole). */
GLC void glEdgeFlag(unsigned char flag) { (void)flag; }

/* Returns the source as stored by the driver (i.e. after our GLSL translation). */
GLC void glGetShaderSourceARB(unsigned obj, int maxLength, int* length, char* source) {
    RP(glGetShaderSource, Q_log)(obj, maxLength, length, source);
}

/* ARB_robustness "n" variants of desktop-only queries. ES has no backing entry point, so:
 * forward to the un-sized function if something in the process exports it, else do nothing.
 * bufSize is not enforced on the forwarded path. */
typedef void (*glc_fn_gm)(unsigned, unsigned, void*);
typedef void (*glc_fn_gpm)(unsigned, void*);
typedef void (*glc_fn_gps)(void*);
typedef void (*glc_fn_gct)(unsigned, unsigned, unsigned, void*);
typedef void (*glc_fn_gsf)(unsigned, unsigned, unsigned, void*, void*, void*);
typedef void (*glc_fn_ghm)(unsigned, unsigned char, unsigned, unsigned, void*);

GLC void glGetnMapdvARB(unsigned target, unsigned query, int bufSize, double* v) {
    (void)bufSize; glc_fn_gm fn = (glc_fn_gm)glc_resolve_gl_sym("glGetMapdv"); if (fn) fn(target, query, v);
}
GLC void glGetnMapfvARB(unsigned target, unsigned query, int bufSize, float* v) {
    (void)bufSize; glc_fn_gm fn = (glc_fn_gm)glc_resolve_gl_sym("glGetMapfv"); if (fn) fn(target, query, v);
}
GLC void glGetnMapivARB(unsigned target, unsigned query, int bufSize, int* v) {
    (void)bufSize; glc_fn_gm fn = (glc_fn_gm)glc_resolve_gl_sym("glGetMapiv"); if (fn) fn(target, query, v);
}
GLC void glGetnPixelMapfvARB(unsigned map, int bufSize, float* v) {
    (void)bufSize; glc_fn_gpm fn = (glc_fn_gpm)glc_resolve_gl_sym("glGetPixelMapfv"); if (fn) fn(map, v);
}
GLC void glGetnPixelMapuivARB(unsigned map, int bufSize, unsigned* v) {
    (void)bufSize; glc_fn_gpm fn = (glc_fn_gpm)glc_resolve_gl_sym("glGetPixelMapuiv"); if (fn) fn(map, v);
}
GLC void glGetnPixelMapusvARB(unsigned map, int bufSize, unsigned short* v) {
    (void)bufSize; glc_fn_gpm fn = (glc_fn_gpm)glc_resolve_gl_sym("glGetPixelMapusv"); if (fn) fn(map, v);
}
GLC void glGetnPolygonStippleARB(int bufSize, unsigned char* pattern) {
    (void)bufSize; glc_fn_gps fn = (glc_fn_gps)glc_resolve_gl_sym("glGetPolygonStipple"); if (fn) fn(pattern);
}
GLC void glGetnColorTableARB(unsigned target, unsigned format, unsigned type, int bufSize, void* table) {
    (void)bufSize; glc_fn_gct fn = (glc_fn_gct)glc_resolve_gl_sym("glGetColorTable"); if (fn) fn(target, format, type, table);
}
GLC void glGetnConvolutionFilterARB(unsigned target, unsigned format, unsigned type, int bufSize, void* image) {
    (void)bufSize; glc_fn_gct fn = (glc_fn_gct)glc_resolve_gl_sym("glGetConvolutionFilter"); if (fn) fn(target, format, type, image);
}
GLC void glGetnSeparableFilterARB(unsigned target, unsigned format, unsigned type,
                                  int rowBufSize, void* row, int columnBufSize, void* column, void* span) {
    (void)rowBufSize; (void)columnBufSize;
    glc_fn_gsf fn = (glc_fn_gsf)glc_resolve_gl_sym("glGetSeparableFilter");
    if (fn) fn(target, format, type, row, column, span);
}
GLC void glGetnHistogramARB(unsigned target, unsigned char reset, unsigned format, unsigned type, int bufSize, void* values) {
    (void)bufSize; glc_fn_ghm fn = (glc_fn_ghm)glc_resolve_gl_sym("glGetHistogram"); if (fn) fn(target, reset, format, type, values);
}
GLC void glGetnMinmaxARB(unsigned target, unsigned char reset, unsigned format, unsigned type, int bufSize, void* values) {
    (void)bufSize; glc_fn_ghm fn = (glc_fn_ghm)glc_resolve_gl_sym("glGetMinmax"); if (fn) fn(target, reset, format, type, values);
}


/* ===== Viewport array / gl_ViewportIndex emulation =====
 * GLES exposes one viewport.  EEVEE Next renders its shadow atlas with a set of
 * multi-viewports (sizes 256..8192) and selects one per primitive in a generated
 * geometry shader via gl_ViewportIndex.  We replay each indexed draw once per
 * unique viewport, setting the real viewport for that pass and passing a bitmask
 * of matching viewport indices to the geometry shader, where gl_ViewportIndex
 * writes are guarded by the mask (xs_vp_filter_source above). */
#define XS_VP_MAX 16
static float xs_vp_state[XS_VP_MAX][4];
static int xs_vp_state_ready;

typedef void (*XS_vi4)(int, int, int, int);
typedef void (*XS_gi)(unsigned, int*);
typedef void (*XS_gas_t)(unsigned, int, int*, unsigned*);
typedef int  (*XS_gul_t)(unsigned, const char*);
typedef void (*XS_u1ui_t)(int, unsigned);

static void xs_native_viewport(int x, int y, int w, int h) {
    RP(glViewport, XS_vi4)(x, y, w, h);
}

static void xs_vp_state_init(void) {
    if (xs_vp_state_ready) return;
    xs_vp_state_ready = 1;
    int v[4] = {0, 0, 1, 1};
    RP(glGetIntegerv, XS_gi)(0x0BA2, v);
    for (int i = 0; i < XS_VP_MAX; i++)
        for (int k = 0; k < 4; k++) xs_vp_state[i][k] = (float)v[k];
}

typedef struct { unsigned char known, uses; int mask_loc; } xs_vp_prog;
static xs_vp_prog* xs_vp_progs;
static unsigned xs_vp_prog_cap;

static xs_vp_prog* xs_vp_prog_at(unsigned p, int create) {
    if (p >= (1u << 20)) return NULL;
    if (p >= xs_vp_prog_cap) {
        if (!create) return NULL;
        unsigned nc = xs_vp_prog_cap ? xs_vp_prog_cap : 64;
        while (nc <= p) nc *= 2;
        xs_vp_prog* np = realloc(xs_vp_progs, (size_t)nc * sizeof *np);
        if (!np) return NULL;
        memset(np + xs_vp_prog_cap, 0, (size_t)(nc - xs_vp_prog_cap) * sizeof *np);
        xs_vp_progs = np; xs_vp_prog_cap = nc;
    }
    return &xs_vp_progs[p];
}

static void xs_vp_program_deleted(unsigned p) {
    xs_vp_prog* P = xs_vp_prog_at(p, 0);
    if (P) memset(P, 0, sizeof *P);
}
static void xs_vp_program_linked(unsigned p) {
    xs_vp_prog* P = xs_vp_prog_at(p, 0);
    if (P) memset(P, 0, sizeof *P);
}

static xs_vp_prog* xs_vp_prog_info(unsigned p) {
    if (!p) return NULL;
    xs_vp_prog* P = xs_vp_prog_at(p, 1);
    if (!P) return NULL;
    if (P->known) return P;
    P->known = 1; P->uses = 0; P->mask_loc = -1;
    unsigned sh[16]; int cnt = 0;
    RP(glGetAttachedShaders, XS_gas_t)(p, 16, &cnt, sh);
    for (int i = 0; i < cnt; i++)
        if (sh[i] < sizeof xs_sh_vp && xs_sh_vp[sh[i]]) P->uses = 1;
    if (P->uses) {
        P->mask_loc = RP(glGetUniformLocation, XS_gul_t)(p, "xs_vp_mask");
        if (P->mask_loc < 0) P->uses = 0;
    }
    return P;
}

typedef struct { unsigned mask; int vp[4]; } xs_vp_group;
typedef struct { int n; int mask_loc; xs_vp_group g[XS_VP_MAX]; } xs_vp_plan;

static int xs_vp_begin(xs_vp_plan* P) {
    memset(P, 0, sizeof *P);
    xs_vp_prog* pi = xs_vp_prog_info(glx_cur_prog);
    if (!pi || !pi->uses) return 0;
    xs_vp_state_init();
    P->mask_loc = pi->mask_loc;
    int ng = 0;
    for (int i = 0; i < XS_VP_MAX; i++) {
        int vp[4];
        for (int k = 0; k < 4; k++) vp[k] = (int)xs_vp_state[i][k];
        if (vp[2] <= 0 || vp[3] <= 0) continue;
        int found = -1;
        for (int g = 0; g < ng; g++)
            if (!memcmp(P->g[g].vp, vp, sizeof vp)) { found = g; break; }
        if (found < 0) {
            if (ng >= XS_VP_MAX) continue;
            found = ng++;
            memcpy(P->g[found].vp, vp, sizeof vp);
            P->g[found].mask = 0;
        }
        P->g[found].mask |= 1u << (unsigned)i;
    }
    P->n = ng;
    return ng ? ng : -1;
}

static void xs_vp_apply(xs_vp_plan* P, int g) {
    xs_native_viewport(P->g[g].vp[0], P->g[g].vp[1], P->g[g].vp[2], P->g[g].vp[3]);
    RP(glUniform1ui, XS_u1ui_t)(P->mask_loc, P->g[g].mask);
}

static void xs_vp_end(xs_vp_plan* P) {
    if (P->mask_loc >= 0)
        RP(glUniform1ui, XS_u1ui_t)(P->mask_loc, 0xFFFFu);
    xs_vp_state_init();
    xs_native_viewport((int)xs_vp_state[0][0], (int)xs_vp_state[0][1],
                       (int)xs_vp_state[0][2], (int)xs_vp_state[0][3]);
}

static void xs_draw_note_writes(void) {
    img_prog* P = img_prog_at(glx_cur_prog, 0);
    if ((P && P->n) || glx_prog_maywrite(glx_cur_prog)) xs_note_gpu_write();
}

#define XS_DRAW_HOOK(name, id, proto, params, args) \
    static proto xs_vp_orig_##name; \
    static void xs_vp_hook_##name params { \
        glx_fb_flush_pending(); \
        if (shim_p_on()) { shim_p_draw++; shim_p_draw_t[id]++; } \
        xs_vp_plan P; \
        int np = xs_vp_begin(&P); \
        if (np == 0) { xs_vp_orig_##name args; xs_draw_note_writes(); return; } \
        if (np < 0) { xs_vp_end(&P); return; } \
        for (int i = 0; i < np; i++) { \
            xs_vp_apply(&P, i); \
            xs_vp_orig_##name args; \
        } \
        xs_vp_end(&P); \
        xs_draw_note_writes(); \
    }

typedef void (*XS_da_t)(unsigned, int, int);
typedef void (*XS_dai_t)(unsigned, int, int, int);
typedef void (*XS_daind_t)(unsigned, const void*);
typedef void (*XS_de_t)(unsigned, int, unsigned, const void*);
typedef void (*XS_dei_t)(unsigned, int, unsigned, const void*, int);
typedef void (*XS_deind_t)(unsigned, unsigned, const void*);
typedef void (*XS_drei_t)(unsigned, int, unsigned, const void*, int);
typedef void (*XS_deibv_t)(unsigned, int, unsigned, const void*, int, int);
typedef void (*XS_dre_t)(unsigned, unsigned, unsigned, int, unsigned, const void*);
typedef void (*XS_drebv_t)(unsigned, unsigned, unsigned, int, unsigned, const void*, int);

XS_DRAW_HOOK(glDrawArrays, 0, XS_da_t, (unsigned mode, int first, int count), (mode, first, count))
XS_DRAW_HOOK(glDrawArraysInstanced, 1, XS_dai_t, (unsigned mode, int first, int count, int inst), (mode, first, count, inst))
XS_DRAW_HOOK(glDrawArraysIndirect, 2, XS_daind_t, (unsigned mode, const void* ind), (mode, ind))
XS_DRAW_HOOK(glDrawElements, 3, XS_de_t, (unsigned mode, int count, unsigned type, const void* ind), (mode, count, type, ind))
XS_DRAW_HOOK(glDrawElementsInstanced, 4, XS_dei_t, (unsigned mode, int count, unsigned type, const void* ind, int inst), (mode, count, type, ind, inst))
XS_DRAW_HOOK(glDrawElementsIndirect, 5, XS_deind_t, (unsigned mode, unsigned type, const void* ind), (mode, type, ind))
XS_DRAW_HOOK(glDrawElementsBaseVertex, 6, XS_drei_t, (unsigned mode, int count, unsigned type, const void* ind, int bv), (mode, count, type, ind, bv))
XS_DRAW_HOOK(glDrawElementsInstancedBaseVertex, 7, XS_deibv_t, (unsigned mode, int count, unsigned type, const void* ind, int inst, int bv), (mode, count, type, ind, inst, bv))
XS_DRAW_HOOK(glDrawRangeElements, 8, XS_dre_t, (unsigned mode, unsigned start, unsigned end, int count, unsigned type, const void* ind), (mode, start, end, count, type, ind))
XS_DRAW_HOOK(glDrawRangeElementsBaseVertex, 9, XS_drebv_t, (unsigned mode, unsigned start, unsigned end, int count, unsigned type, const void* ind, int bv), (mode, start, end, count, type, ind, bv))

static void xs_vp_install(void) {
    static int done;
    if (done) return;
    done = 1;
#define XS_HOOK(N, T) do { if (p_##N) { xs_vp_orig_##N = (T)p_##N; p_##N = (void*)xs_vp_hook_##N; } } while (0)
    XS_HOOK(glDrawArrays, XS_da_t);
    XS_HOOK(glDrawArraysInstanced, XS_dai_t);
    XS_HOOK(glDrawArraysIndirect, XS_daind_t);
    XS_HOOK(glDrawElements, XS_de_t);
    XS_HOOK(glDrawElementsInstanced, XS_dei_t);
    XS_HOOK(glDrawElementsIndirect, XS_deind_t);
    XS_HOOK(glDrawElementsBaseVertex, XS_drei_t);
    XS_HOOK(glDrawElementsInstancedBaseVertex, XS_deibv_t);
    XS_HOOK(glDrawRangeElements, XS_dre_t);
    XS_HOOK(glDrawRangeElementsBaseVertex, XS_drebv_t);
#undef XS_HOOK
}

GLC void glViewport(int x, int y, int w, int h) {
    xs_vp_state_init();
    xs_vp_state[0][0] = (float)x; xs_vp_state[0][1] = (float)y;
    xs_vp_state[0][2] = (float)w; xs_vp_state[0][3] = (float)h;
    xs_native_viewport(x, y, w, h);
}

/* ===== GL 4.x entry points that map onto ES 3.2 =====
 * ES has a single viewport / scissor / depth range / query stream, so the *Indexed and *Array
 * variants act on index 0 only; any other index is ignored (logged with GL_DEBUG=1).
 * No GL error is raised for those: this file has no error-injection path. */
typedef void (*gx_fn_i4)(int, int, int, int);
typedef void (*gx_fn_ff)(float, float);
typedef void (*gx_fn_getfv)(unsigned, float*);
typedef void (*gx_fn_bq)(unsigned, unsigned);
typedef void (*gx_fn_eq)(unsigned);
typedef void (*gx_fn_gqiv)(unsigned, unsigned, int*);
typedef void (*gx_fn_gifv)(unsigned, unsigned, unsigned, int, int*);

static int gx_idx_ok(const char* fn, unsigned idx) {
    if (idx == 0) return 1;
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] %s: index %u ignored (only index 0 exists)\n", fn, idx);
    return 0;
}

/* 1 if the [first, first+count) range contains index 0 */
static int gx_range_has0(const char* fn, unsigned first, int count) {
    if (count <= 0) return 0;
    if ((unsigned long long)first + (unsigned)count > 1ull && gl_emul_debug_enabled())
        fprintf(stderr, "[gl_emul] %s: first=%u count=%d, indices >= 1 ignored\n", fn, first, count);
    return first == 0;
}

/* ES viewport/scissor are integer: fractional parts of the float viewport are truncated. */
static void gx_viewport(float x, float y, float w, float h) {
    xs_vp_state_init();
    xs_vp_state[0][0] = x; xs_vp_state[0][1] = y;
    xs_vp_state[0][2] = w; xs_vp_state[0][3] = h;
    xs_native_viewport((int)x, (int)y, (int)w, (int)h);
}
static void gx_scissor(int x, int y, int w, int h) {
    gx_fn_i4 fn = (gx_fn_i4)glc_resolve_gl_sym("glScissor");
    if (fn) fn(x, y, w, h);
}
static void gx_depthrange(double n, double f) {
    gx_fn_ff fn = (gx_fn_ff)glc_resolve_gl_sym("glDepthRangef");
    if (fn) fn((float)n, (float)f);
}

GLC void glViewportIndexedf(unsigned index, float x, float y, float w, float h) {
    if (index >= XS_VP_MAX) { gx_idx_ok("glViewportIndexedf", index); return; }
    xs_vp_state_init();
    xs_vp_state[index][0] = x; xs_vp_state[index][1] = y;
    xs_vp_state[index][2] = w; xs_vp_state[index][3] = h;
    if (index == 0) xs_native_viewport((int)x, (int)y, (int)w, (int)h);
}
GLC void glViewportIndexedfv(unsigned index, const float* v) {
    if (v) glViewportIndexedf(index, v[0], v[1], v[2], v[3]);
}
GLC void glViewportArrayv(unsigned first, int count, const float* v) {
    if (!v || count <= 0) return;
    xs_vp_state_init();
    for (int i = 0; i < count; i++) {
        unsigned idx = first + (unsigned)i;
        if (idx >= XS_VP_MAX) { if (gl_emul_debug_enabled()) fprintf(stderr, "[gl_emul] glViewportArrayv: index %u ignored\n", idx); continue; }
        xs_vp_state[idx][0] = v[4*i]; xs_vp_state[idx][1] = v[4*i+1];
        xs_vp_state[idx][2] = v[4*i+2]; xs_vp_state[idx][3] = v[4*i+3];
    }
    if (first == 0) xs_native_viewport((int)v[0], (int)v[1], (int)v[2], (int)v[3]);
}

GLC void glScissorIndexed(unsigned index, int l, int b, int w, int h) {
    if (gx_idx_ok("glScissorIndexed", index)) gx_scissor(l, b, w, h);
}
GLC void glScissorIndexedv(unsigned index, const int* v) {
    if (v && gx_idx_ok("glScissorIndexedv", index)) gx_scissor(v[0], v[1], v[2], v[3]);
}
GLC void glScissorArrayv(unsigned first, int count, const int* v) {
    if (v && gx_range_has0("glScissorArrayv", first, count)) gx_scissor(v[0], v[1], v[2], v[3]);
}

GLC void glDepthRangeIndexed(unsigned index, double n, double f) {
    if (gx_idx_ok("glDepthRangeIndexed", index)) gx_depthrange(n, f);
}
GLC void glDepthRangeArrayv(unsigned first, int count, const double* v) {
    if (v && gx_range_has0("glDepthRangeArrayv", first, count)) gx_depthrange(v[0], v[1]);
}

/* targets: GL_VIEWPORT 0x0BA2, GL_SCISSOR_BOX 0x0C10, GL_DEPTH_RANGE 0x0B70 */
GLC void glGetFloati_v(unsigned target, unsigned index, float* data) {
    if (!data) return;
    if (target == 0x0BA2) {
        if (index >= XS_VP_MAX) { gx_idx_ok("glGetFloati_v", index); return; }
        xs_vp_state_init();
        for (int k = 0; k < 4; k++) data[k] = xs_vp_state[index][k];
        return;
    }
    if (!gx_idx_ok("glGetFloati_v", index)) return;
    gx_fn_getfv fn = (gx_fn_getfv)glc_resolve_gl_sym("glGetFloatv");
    if (fn) fn(target, data);
}
GLC void glGetDoublei_v(unsigned target, unsigned index, double* data) {
    float tmp[4] = {0, 0, 0, 0};
    if (!data || !gx_idx_ok("glGetDoublei_v", index)) return;
    gx_fn_getfv fn = (gx_fn_getfv)glc_resolve_gl_sym("glGetFloatv");
    if (!fn) return;
    fn(target, tmp);
    int n = (target == 0x0B70) ? 2 : 4;
    for (int i = 0; i < n; i++) data[i] = (double)tmp[i];
}

/* Indexed queries: index 0 == the normal query */
GLC void glBeginQueryIndexed(unsigned target, unsigned index, unsigned id) {
    if (!gx_idx_ok("glBeginQueryIndexed", index)) return;
    gx_fn_bq fn = (gx_fn_bq)glc_resolve_gl_sym("glBeginQuery");
    if (fn) fn(target, id);
}
GLC void glEndQueryIndexed(unsigned target, unsigned index) {
    if (!gx_idx_ok("glEndQueryIndexed", index)) return;
    gx_fn_eq fn = (gx_fn_eq)glc_resolve_gl_sym("glEndQuery");
    if (fn) fn(target);
}
GLC void glGetQueryIndexediv(unsigned target, unsigned index, unsigned pname, int* params) {
    if (!params || !gx_idx_ok("glGetQueryIndexediv", index)) return;
    gx_fn_gqiv fn = (gx_fn_gqiv)glc_resolve_gl_sym("glGetQueryiv");
    if (fn) fn(target, pname, params);
}

/* Non-count multi draw: same approach as glMultiDraw*IndirectCount above.
 * `indirect` is an offset into GL_DRAW_INDIRECT_BUFFER; stride 0 = tightly packed. */
GLC void glMultiDrawArraysIndirect(unsigned mode, const void* indirect, int drawcount, int stride) {
    xs_bind_textures();
    if (drawcount <= 0 || stride < 0) return;
    size_t st = stride ? (size_t)stride : 16;                    /* DrawArraysIndirectCommand */
    for (int i = 0; i < drawcount; i++)
        glDrawArraysIndirect(mode, (const char*)indirect + (size_t)i * st);
}
GLC void glMultiDrawElementsIndirect(unsigned mode, unsigned type, const void* indirect,
                                     int drawcount, int stride) {
    xs_bind_textures();
    if (drawcount <= 0 || stride < 0) return;
    size_t st = stride ? (size_t)stride : 20;                    /* DrawElementsIndirectCommand */
    for (int i = 0; i < drawcount; i++)
        glDrawElementsIndirect(mode, type, (const char*)indirect + (size_t)i * st);
}

/* ARB_indirect_parameters names (advertised in emu_arb3) -> the core 4.6 implementations */
GLC void glMultiDrawArraysIndirectCountARB(unsigned mode, const void* indirect, long drawcount,
                                           int maxdraw, int stride) {
    glMultiDrawArraysIndirectCount(mode, indirect, drawcount, maxdraw, stride);
}
GLC void glMultiDrawElementsIndirectCountARB(unsigned mode, unsigned type, const void* indirect,
                                             long drawcount, int maxdraw, int stride) {
    glMultiDrawElementsIndirectCount(mode, type, indirect, drawcount, maxdraw, stride);
}

/* 64-bit variant of glGetInternalformativ: query as int, then widen. Number of values written
 * matches GL: SAMPLES -> NUM_SAMPLE_COUNTS values, every other pname -> 1. */
GLC void glGetInternalformati64v(unsigned target, unsigned fmt, unsigned pname, int bufSize, long long* params) {
    int tmp[64];
    if (bufSize <= 0 || !params) return;
    gx_fn_gifv fn = (gx_fn_gifv)glc_resolve_gl_sym("glGetInternalformativ");
    if (!fn) return;
    int n = 1;
    if (pname == 0x80A9) {                                       /* GL_SAMPLES */
        int ns = 0;
        fn(target, fmt, 0x9380, 1, &ns);                         /* GL_NUM_SAMPLE_COUNTS */
        n = ns;
    }
    if (n > bufSize) n = bufSize;
    if (n > 64) n = 64;
    if (n <= 0) return;
    for (int i = 0; i < n; i++) tmp[i] = 0;
    fn(target, fmt, pname, n, tmp);
    for (int i = 0; i < n; i++) params[i] = (long long)tmp[i];
}


/* ===== Packed 2_10_10_10 vertex data (ARB_vertex_type_2_10_10_10_rev), unpacked on the CPU =====
 * Attribs go to glVertexAttribNf; immediate-mode ones go to the matching float entry point of the
 * compat layer (resolved at call time, silently dropped if the layer does not export it).
 * Only GL_UNSIGNED_INT_2_10_10_10_REV / GL_INT_2_10_10_10_REV are handled; other types are ignored. */
static int gx_sx(unsigned v, int bits) { unsigned m = 1u << (bits - 1); return (int)((v ^ m) - m); }
static float gx_snorm(int c, int den) { float f = (float)c / (float)den; return f < -1.0f ? -1.0f : f; }

static int gx_unpack(unsigned type, int normalized, unsigned p, float o[4]) {
    unsigned x = p & 0x3FFu, y = (p >> 10) & 0x3FFu, z = (p >> 20) & 0x3FFu, w = p >> 30;
    if (type == 0x8368) {                                        /* GL_UNSIGNED_INT_2_10_10_10_REV */
        if (normalized) { o[0] = x / 1023.0f; o[1] = y / 1023.0f; o[2] = z / 1023.0f; o[3] = w / 3.0f; }
        else            { o[0] = (float)x; o[1] = (float)y; o[2] = (float)z; o[3] = (float)w; }
        return 1;
    }
    if (type == 0x8D9F) {                                        /* GL_INT_2_10_10_10_REV */
        int sx = gx_sx(x, 10), sy = gx_sx(y, 10), sz = gx_sx(z, 10), sw = gx_sx(w, 2);
        if (normalized) { o[0] = gx_snorm(sx, 511); o[1] = gx_snorm(sy, 511); o[2] = gx_snorm(sz, 511); o[3] = gx_snorm(sw, 1); }
        else            { o[0] = (float)sx; o[1] = (float)sy; o[2] = (float)sz; o[3] = (float)sw; }
        return 1;
    }
    if (gl_emul_debug_enabled()) fprintf(stderr, "[gl_emul] packed vertex data: unsupported type 0x%x ignored\n", type);
    return 0;
}

typedef void (*gx_f1)(float);
typedef void (*gx_f2)(float, float);
typedef void (*gx_f3)(float, float, float);
typedef void (*gx_f4)(float, float, float, float);
typedef void (*gx_uf1)(unsigned, float);
typedef void (*gx_uf2)(unsigned, float, float);
typedef void (*gx_uf3)(unsigned, float, float, float);
typedef void (*gx_uf4)(unsigned, float, float, float, float);

/* calls <base><n>f(f[0..n-1]) or, with `lead`, <base><n>f(first, f[0..n-1]) */
static void gx_call(const char* base, int n, int lead, unsigned first, const float* f) {
    char name[64];
    snprintf(name, sizeof name, "%s%df", base, n);
    void* p = glc_resolve_gl_sym(name);
    if (!p && lead) { snprintf(name, sizeof name, "%s%dfARB", base, n); p = glc_resolve_gl_sym(name); }
    if (!p) return;
    if (!lead) {
        switch (n) {
        case 1: ((gx_f1)p)(f[0]); break;
        case 2: ((gx_f2)p)(f[0], f[1]); break;
        case 3: ((gx_f3)p)(f[0], f[1], f[2]); break;
        case 4: ((gx_f4)p)(f[0], f[1], f[2], f[3]); break;
        }
    } else {
        switch (n) {
        case 1: ((gx_uf1)p)(first, f[0]); break;
        case 2: ((gx_uf2)p)(first, f[0], f[1]); break;
        case 3: ((gx_uf3)p)(first, f[0], f[1], f[2]); break;
        case 4: ((gx_uf4)p)(first, f[0], f[1], f[2], f[3]); break;
        }
    }
}

/* glVertexAttrib<N>f(index, ...): missing y/z/w default to 0/0/1 on the GL side */
#define GX_ATTRIBP(N) \
GLC void glVertexAttribP##N##ui(unsigned idx, unsigned type, unsigned char norm, unsigned v) { \
    float f[4]; if (gx_unpack(type, norm, v, f)) gx_call("glVertexAttrib", N, 1, idx, f); } \
GLC void glVertexAttribP##N##uiv(unsigned idx, unsigned type, unsigned char norm, const unsigned* v) { \
    if (v) glVertexAttribP##N##ui(idx, type, norm, *v); }
GX_ATTRIBP(1) GX_ATTRIBP(2) GX_ATTRIBP(3) GX_ATTRIBP(4)

/* Vertex/TexCoord: values taken as-is (not normalized); Normal/Color/SecondaryColor: normalized */
#define GX_IMM(Fn, Base, N, NORM) \
GLC void Fn##ui(unsigned type, unsigned v) { \
    float f[4]; if (gx_unpack(type, NORM, v, f)) gx_call(Base, N, 0, 0, f); } \
GLC void Fn##uiv(unsigned type, const unsigned* v) { if (v) Fn##ui(type, *v); }
GX_IMM(glVertexP2, "glVertex", 2, 0)  GX_IMM(glVertexP3, "glVertex", 3, 0)  GX_IMM(glVertexP4, "glVertex", 4, 0)
GX_IMM(glTexCoordP1, "glTexCoord", 1, 0) GX_IMM(glTexCoordP2, "glTexCoord", 2, 0)
GX_IMM(glTexCoordP3, "glTexCoord", 3, 0) GX_IMM(glTexCoordP4, "glTexCoord", 4, 0)
GX_IMM(glNormalP3, "glNormal", 3, 1)
GX_IMM(glColorP3, "glColor", 3, 1)    GX_IMM(glColorP4, "glColor", 4, 1)
GX_IMM(glSecondaryColorP3, "glSecondaryColor", 3, 1)

#define GX_MTC(N) \
GLC void glMultiTexCoordP##N##ui(unsigned tex, unsigned type, unsigned v) { \
    float f[4]; if (gx_unpack(type, 0, v, f)) gx_call("glMultiTexCoord", N, 1, tex, f); } \
GLC void glMultiTexCoordP##N##uiv(unsigned tex, unsigned type, const unsigned* v) { \
    if (v) glMultiTexCoordP##N##ui(tex, type, *v); }
GX_MTC(1) GX_MTC(2) GX_MTC(3) GX_MTC(4)

/* ===== GLSL subroutines: ES has none, so every program reports zero subroutines ===== */
GLC unsigned glGetSubroutineIndex(unsigned program, unsigned shadertype, const char* name) {
    (void)program; (void)shadertype; (void)name;
    return 0xFFFFFFFFu;                                          /* GL_INVALID_INDEX */
}
GLC int glGetSubroutineUniformLocation(unsigned program, unsigned shadertype, const char* name) {
    (void)program; (void)shadertype; (void)name;
    return -1;
}
/* all of ACTIVE_SUBROUTINES / _UNIFORMS / _UNIFORM_LOCATIONS / _MAX_LENGTH / _UNIFORM_MAX_LENGTH are 0 */
GLC void glGetProgramStageiv(unsigned program, unsigned shadertype, unsigned pname, int* values) {
    (void)program; (void)shadertype; (void)pname;
    if (values) *values = 0;
}

GLC void glClientActiveTextureARB(unsigned texture) {
    RP(glActiveTexture, F_ui)(texture);
}

GLC void glGetProgramivARB(unsigned target, unsigned pname, int* params) {
    if (params) *params = 0;
}

/* ---- Per-GL-context shim state (Mesa st_context/bufferobj analogue) ----
 * GLX/EGL contexts retain independent GL binding and cached state.  The shim
 * saves/restores the state that is cached on the GLES side around context
 * switches, mirroring Mesa's per-context structs (struct st_context in
 * src/mesa/state_tracker/st_context.h; src/mesa/main/context.c) and CSO
 * save/restore caches (cso_save_* and cso_restore_* in
 * src/gallium/auxiliary/cso_cache/cso_context.c) rather than global caches. */
typedef struct {
    unsigned cur_prog;
    unsigned ssbo_bound, draw_indirect_bound, array_bound, param_buf;
    unsigned xs_cur_buf[16];
    long xs_cur_off[16], xs_cur_sz[16];
    unsigned xs_slot_cur_tex[16];
    unsigned xs_active_tex;
    int xs_state_inited;
    unsigned xs_cur_slot_mask;
    int xs_cur_has_ssbo;
    img_bind_state img_shadow[64];
    img_bind_state img_mirrored[64];
    unsigned img_samp_bound_tex[64];
    unsigned img_samp_bound_target[64];
    unsigned mrt_inj_last_tex, mrt_inj_last_prog;
    int mrt_inj_last_lvl, mrt_inj_last_layer, mrt_inj_last_loc;
    unsigned tfo_cur;
    unsigned bind_tgt[GLX_BIND_SLOTS], bind_buf[GLX_BIND_SLOTS];
    unsigned char bind_ok[GLX_BIND_SLOTS];
    unsigned long bind_epoch;
    unsigned char xs_bind_valid[16];
    unsigned long xs_bind_gen_done;
    unsigned xs_bind_mask_done;
    unsigned cc_prog, cc_ver, cc_origin, cc_depth, cc_front;
    int cc_flip, cc_z01, depth_clamp;
    unsigned dsb_cur;
    int dsb_off;
    int dsb_en;
    int dsb_f[4], dsb_eq[2];
    float dsb_c[4];
    float xs_vp_state[16][4];
    int xs_vp_state_ready;
} glx_es_state;

static void glx_es_state_defaults(glx_es_state* st) {
    memset(st, 0, sizeof *st);
    st->xs_active_tex = 0x84C0;
    st->mrt_inj_last_lvl = -1;
    st->mrt_inj_last_layer = -999;
    st->mrt_inj_last_loc = -999;
    st->cc_origin = 0x8CA1; st->cc_depth = 0x935E; st->cc_front = 0x0901;
    st->dsb_f[0] = 1; st->dsb_f[1] = 0; st->dsb_f[2] = 1; st->dsb_f[3] = 0;
    st->dsb_eq[0] = 0x8006; st->dsb_eq[1] = 0x8006;
}
static void glx_es_state_save(glx_ctx* c) {
    if (!c) return;
    glx_es_state* st = (glx_es_state*)c->shim_es_state;
    if (!st) {
        st = (glx_es_state*)calloc(1, sizeof *st);
        if (!st) return;
        glx_es_state_defaults(st);
        c->shim_es_state = st;
    }
    st->cur_prog = glx_cur_prog;
    st->ssbo_bound = glx_cur_ssbo_bound;
    st->draw_indirect_bound = glx_cur_draw_indirect_bound;
    st->array_bound = glx_cur_array_bound;
    st->param_buf = glx_param_buf;
    memcpy(st->xs_cur_buf, xs_cur_buf, sizeof st->xs_cur_buf);
    memcpy(st->xs_cur_off, xs_cur_off, sizeof st->xs_cur_off);
    memcpy(st->xs_cur_sz, xs_cur_sz, sizeof st->xs_cur_sz);
    memcpy(st->xs_slot_cur_tex, xs_slot_cur_tex, sizeof st->xs_slot_cur_tex);
    st->xs_active_tex = xs_active_tex;
    st->xs_state_inited = xs_state_inited;
    st->xs_cur_slot_mask = xs_cur_slot_mask;
    st->xs_cur_has_ssbo = xs_cur_has_ssbo;
    memcpy(st->img_shadow, img_shadow, sizeof st->img_shadow);
    memcpy(st->img_mirrored, img_mirrored, sizeof st->img_mirrored);
    memcpy(st->img_samp_bound_tex, img_samp_bound_tex, sizeof st->img_samp_bound_tex);
    memcpy(st->img_samp_bound_target, img_samp_bound_target, sizeof st->img_samp_bound_target);
    st->mrt_inj_last_tex = mrt_inj_last_tex;
    st->mrt_inj_last_prog = mrt_inj_last_prog;
    st->mrt_inj_last_lvl = mrt_inj_last_lvl;
    st->mrt_inj_last_layer = mrt_inj_last_layer;
    st->mrt_inj_last_loc = mrt_inj_last_loc;
    st->tfo_cur = tfo_cur;
    memcpy(st->bind_tgt, glx_bind_tgt, sizeof st->bind_tgt);
    memcpy(st->bind_buf, glx_bind_buf, sizeof st->bind_buf);
    memcpy(st->bind_ok, glx_bind_ok, sizeof st->bind_ok);
    st->bind_epoch = glx_bind_epoch;
    memcpy(st->xs_bind_valid, xs_bind_valid, sizeof st->xs_bind_valid);
    st->xs_bind_gen_done = xs_bind_gen_done;
    st->xs_bind_mask_done = xs_bind_mask_done;
    st->cc_prog = cc_prog; st->cc_ver = cc_ver;
    st->cc_origin = cc_origin; st->cc_depth = cc_depth; st->cc_front = cc_front;
    st->cc_flip = cc_flip; st->cc_z01 = cc_z01; st->depth_clamp = glx_depth_clamp;
    st->dsb_cur = dsb_cur; st->dsb_off = dsb_off;
    st->dsb_en = dsb_st.en;
    memcpy(st->dsb_f, dsb_st.f, sizeof st->dsb_f);
    memcpy(st->dsb_eq, dsb_st.eq, sizeof st->dsb_eq);
    memcpy(st->dsb_c, dsb_st.c, sizeof st->dsb_c);
    memcpy(st->xs_vp_state, xs_vp_state, sizeof st->xs_vp_state);
    st->xs_vp_state_ready = xs_vp_state_ready;
}
static void glx_es_state_load(glx_ctx* c) {
    if (!c) return;
    glx_es_state* st = (glx_es_state*)c->shim_es_state;
    if (!st) {
        st = (glx_es_state*)calloc(1, sizeof *st);
        if (!st) return;
        glx_es_state_defaults(st);
        c->shim_es_state = st;
    }
    glx_cur_prog = st->cur_prog;
    glx_cur_ssbo_bound = st->ssbo_bound;
    glx_cur_draw_indirect_bound = st->draw_indirect_bound;
    glx_cur_array_bound = st->array_bound;
    glx_param_buf = st->param_buf;
    memcpy(xs_cur_buf, st->xs_cur_buf, sizeof xs_cur_buf);
    memcpy(xs_cur_off, st->xs_cur_off, sizeof xs_cur_off);
    memcpy(xs_cur_sz, st->xs_cur_sz, sizeof xs_cur_sz);
    memcpy(xs_slot_cur_tex, st->xs_slot_cur_tex, sizeof xs_slot_cur_tex);
    xs_active_tex = st->xs_active_tex;
    xs_state_inited = st->xs_state_inited;
    xs_cur_slot_mask = st->xs_cur_slot_mask;
    xs_cur_has_ssbo = st->xs_cur_has_ssbo;
    memcpy(img_shadow, st->img_shadow, sizeof img_shadow);
    memcpy(img_mirrored, st->img_mirrored, sizeof img_mirrored);
    memcpy(img_samp_bound_tex, st->img_samp_bound_tex, sizeof img_samp_bound_tex);
    memcpy(img_samp_bound_target, st->img_samp_bound_target, sizeof img_samp_bound_target);
    mrt_inj_last_tex = st->mrt_inj_last_tex;
    mrt_inj_last_prog = st->mrt_inj_last_prog;
    mrt_inj_last_lvl = st->mrt_inj_last_lvl;
    mrt_inj_last_layer = st->mrt_inj_last_layer;
    mrt_inj_last_loc = st->mrt_inj_last_loc;
    tfo_cur = st->tfo_cur;
    memcpy(glx_bind_tgt, st->bind_tgt, sizeof glx_bind_tgt);
    memcpy(glx_bind_buf, st->bind_buf, sizeof glx_bind_buf);
    memcpy(glx_bind_ok, st->bind_ok, sizeof glx_bind_ok);
    if (st->bind_epoch != glx_bind_epoch) {
        /* Another shared context deleted/reused buffer names: do not trust
         * deduplicated generic or indexed binding caches in this context. */
        memset(glx_bind_ok, 0, sizeof glx_bind_ok);
        memset(xs_bind_valid, 0, sizeof xs_bind_valid);
        xs_bind_gen++;
        st->bind_epoch = glx_bind_epoch;
    } else {
        memcpy(xs_bind_valid, st->xs_bind_valid, sizeof xs_bind_valid);
        st->bind_epoch = glx_bind_epoch;
    }
    xs_bind_gen_done = st->xs_bind_gen_done;
    xs_bind_mask_done = st->xs_bind_mask_done;
    cc_prog = st->cc_prog; cc_ver = st->cc_ver;
    cc_origin = st->cc_origin; cc_depth = st->cc_depth; cc_front = st->cc_front;
    cc_flip = st->cc_flip; cc_z01 = st->cc_z01; glx_depth_clamp = st->depth_clamp;
    dsb_cur = st->dsb_cur; dsb_off = st->dsb_off;
    dsb_st.en = st->dsb_en;
    memcpy(dsb_st.f, st->dsb_f, sizeof dsb_st.f);
    memcpy(dsb_st.eq, st->dsb_eq, sizeof dsb_st.eq);
    memcpy(dsb_st.c, st->dsb_c, sizeof dsb_st.c);
    memcpy(xs_vp_state, st->xs_vp_state, sizeof xs_vp_state);
    xs_vp_state_ready = st->xs_vp_state_ready;
}

#include "gl_extmem.c"
#include "gl_es_alias.c"
