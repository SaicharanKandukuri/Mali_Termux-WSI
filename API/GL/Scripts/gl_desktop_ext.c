/* gl_desktop_ext.c - missing desktop functions in ES (included by glx_shim.c after gl_es_emul.c) */
#include <stdio.h>
#include <limits.h>

typedef void (*F_mda)(unsigned, const int*, const int*, int);
static void ad_dump(unsigned, int, int, int, int, int, int, unsigned);
static void ad_install(void);
static int glx_or_dbg_texview(void);
static void dx_drawdbg(const char* fn, int a, int b, int c);
static void dx_drawdbg_post(void);

static void dx_warn(const char* m) {
    if (gl_compat_debug_enabled()) fprintf(stderr, "[gl_desktop] %s\n", m);
}

GLC void glTextureView(unsigned texture, unsigned target, unsigned origtexture,
                       unsigned internalformat, unsigned minlevel, unsigned numlevels,
                       unsigned minlayer, unsigned numlayers) {
    if (glx_or_dbg_texview())
        fprintf(stderr, "[texview] view=%u tgt=0x%x orig=%u ifmt=0x%x lvl=%u+%u layer=%u+%u\n",
                texture, target, origtexture, internalformat, minlevel, numlevels, minlayer, numlayers);
    tv_add_view(texture, target, origtexture, internalformat,
                (int)minlevel, (int)numlevels, (int)minlayer, (int)numlayers);
}
static int glx_or_dbg_texview(void) { const char* e = getenv("GLX_TEXVIEW"); return e && e[0] && e[0] != '0'; }
GLC void glMultiDrawArrays(unsigned mode, const int* first, const int* count, int n) {
    dx_drawdbg("MultiDrawArrays", (int)mode, n, 0);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    for (int i = 0; i < n; i++) if (count[i] > 0) {
        RP(glDrawArrays, F_da)(mode, first[i], count[i]);
        mrt_draw_call dc = { 0, mode, first[i], count[i], 0, 0, 0, NULL };
        mrt_extra_draw(&dc);
    }
}

GLC void glMultiDrawElements(unsigned mode, const int* count, unsigned type, const void* const* idx, int n) {
    dx_drawdbg("MultiDrawElements", (int)mode, n, (int)type);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    for (int i = 0; i < n; i++) if (count[i] > 0) {
        RP(glDrawElements, F_de)(mode, count[i], type, idx[i]);
        mrt_draw_call dc = { 1, mode, 0, count[i], 0, 0, type, idx[i] };
        mrt_extra_draw(&dc);
    }
}

/* ES3 only supports primitive restart on the maximum index of the type (0xFF/0xFFFF/0xFFFFFFFF) */
GLC void glPrimitiveRestartIndex(unsigned idx) {
    if (idx != 0xFFu && idx != 0xFFFFu && idx != 0xFFFFFFFFu)
        dx_warn("glPrimitiveRestartIndex: only the maximum index of the type is supported");
}

GLC void glProvokingVertex(unsigned mode) {
    if (mode == 0x8E4D) dx_warn("glProvokingVertex(FIRST) is not supported in ES (remains LAST)");
}

GLC void glClampColor(unsigned target, unsigned clamp) { (void)target; (void)clamp; }

static int dx_emulated(void) { return T_glx.ctx && T_glx.ctx->ver >= 2 && !T_glx.ctx->es_native; }

extern void* G_mali;   /* din libGLESv2_shim.c */


/* Desktop GL accepts many format/type combinations when uploading to sized
 * fixed-point textures; ES3 only accepts the matching normalized type.
 * Convert source pixels to the compatible normalized type when needed. */
static int dx_ifmt_fixed_bits(unsigned ifmt) {
    switch (ifmt) {
    case 0x8058: case 0x8051: case 0x8229: case 0x822B: case 0x8C41: case 0x8C43:
    case 0x1908: case 0x1907: case 0x1903: case 0x8227:
    case 0x8056: case 0x8057: case 0x8D62:
        return 8;
    case 0x805B: case 0x8054: case 0x822A: case 0x822C:
        return 16;
    default:
        return 0;
    }
}
static int dx_fmt_comps(unsigned f) {
    switch (f) {
    case 0x1903: return 1;                       /* RED */
    case 0x8227: return 2;                       /* RG */
    case 0x1907: case 0x80E0: return 3;          /* RGB, BGR */
    case 0x1908: case 0x80E1: return 4;          /* RGBA, BGRA */
    default: return 0;
    }
}
static int dx_scalar_type_size(unsigned ty) {
    switch (ty) {
    case 0x1400: case 0x1401: return 1;          /* BYTE, UNSIGNED_BYTE */
    case 0x1402: case 0x1403: return 2;          /* SHORT, UNSIGNED_SHORT */
    case 0x1404: case 0x1405: case 0x1406: return 4; /* INT, UINT, FLOAT */
    case 0x140B: return 2;                       /* HALF_FLOAT */
    default: return 0;
    }
}
static float dx_half_to_float(unsigned short h) {
    unsigned s = (h >> 15) & 1u, e = (h >> 10) & 0x1fu, m = h & 0x3ffu, f;
    if (e == 0) {
        if (!m) f = s << 31;
        else {
            e = 1;
            while (!(m & 0x400u)) { m <<= 1; e--; }
            m &= 0x3ffu;
            f = (s << 31) | ((e + 112u) << 23) | (m << 13);
        }
    } else if (e == 31) {
        f = (s << 31) | 0x7f800000u | (m << 13);
    } else {
        f = (s << 31) | ((e + 112u) << 23) | (m << 13);
    }
    float r;
    memcpy(&r, &f, 4);
    return r;
}
static float dx_read_component(const unsigned char* p, unsigned ty) {
    switch (ty) {
    case 0x1406: { float v; memcpy(&v, p, 4); return v; }
    case 0x140B: { unsigned short h; memcpy(&h, p, 2); return dx_half_to_float(h); }
    case 0x1401: return (float)p[0] / 255.0f;
    case 0x1400: { signed char c; memcpy(&c, p, 1); float v = (float)c / 127.0f; return v < -1.0f ? -1.0f : v; }
    case 0x1403: { unsigned short u; memcpy(&u, p, 2); return (float)u / 65535.0f; }
    case 0x1402: { short v; memcpy(&v, p, 2); float f = (float)v / 32767.0f; return f < -1.0f ? -1.0f : f; }
    case 0x1405: { unsigned int u; memcpy(&u, p, 4); return (float)((double)u / 4294967295.0); }
    case 0x1404: { int v; memcpy(&v, p, 4); float f = (float)((double)v / 2147483647.0); return f < -1.0f ? -1.0f : f; }
    default: return 0.0f;
    }
}
typedef struct {
    int align, rowlen, skiprows, skippix, pbo;
} dx_unpack_saved;
static void dx_unpack_save(dx_unpack_saved* st) {
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF5, &st->align);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF2, &st->rowlen);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF3, &st->skiprows);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF4, &st->skippix);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x88EF, &st->pbo);
}
static void dx_unpack_tight_begin(dx_unpack_saved* st) {
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF5, 1);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF2, 0);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF3, 0);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF4, 0);
    if (st->pbo) RP(glBindBuffer, void (*)(unsigned, unsigned))(0x88EC, 0);
}
static void dx_unpack_restore(dx_unpack_saved* st) {
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF5, st->align);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF2, st->rowlen);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF3, st->skiprows);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0CF4, st->skippix);
    if (st->pbo) RP(glBindBuffer, void (*)(unsigned, unsigned))(0x88EC, (unsigned)st->pbo);
}
static void dx_pack_save(dx_unpack_saved* st) {
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0D05, &st->align);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0D02, &st->rowlen);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0D03, &st->skiprows);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0D04, &st->skippix);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x88ED, &st->pbo);
}
static void dx_pack_tight_begin(dx_unpack_saved* st) {
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D05, 1);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D02, 0);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D03, 0);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D04, 0);
    if (st->pbo) RP(glBindBuffer, void (*)(unsigned, unsigned))(0x88EB, 0);
}
static void dx_pack_restore(dx_unpack_saved* st) {
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D05, st->align);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D02, st->rowlen);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D03, st->skiprows);
    RP(glPixelStorei, void (*)(unsigned, int))(0x0D04, st->skippix);
    if (st->pbo) RP(glBindBuffer, void (*)(unsigned, unsigned))(0x88EB, (unsigned)st->pbo);
}
static void dx_clear_errors(void) {
    typedef unsigned (*F_ge)(void);
    while (RP(glGetError, F_ge)() != 0) {}
}
static int dx_gl_errors(void) {
    typedef unsigned (*F_ge)(void);
    int bad = 0;
    while (RP(glGetError, F_ge)() != 0) bad = 1;
    return bad;
}
/* Returns 1 if caller should upload out_buf (or NULL data) with *out_type and
 * tight unpack state, 0 if the original upload is already valid. */
static int dx_normalize_upload(unsigned ifmt, int w, int h, unsigned fmt, unsigned ty,
                               const void* px, unsigned char** out_buf, unsigned* out_type) {
    int bits = dx_ifmt_fixed_bits(ifmt);
    int comps = dx_fmt_comps(fmt);
    int esz = dx_scalar_type_size(ty);
    if (!bits || comps <= 0 || esz <= 0 || w <= 0 || h <= 0) return 0;
    unsigned want = bits == 8 ? 0x1401 : 0x1403;
    if (ty == want) return 0;
    *out_type = want;
    dx_unpack_saved st;
    dx_unpack_save(&st);
    if (!px && !st.pbo) { *out_buf = NULL; return 1; }
    int align = st.align > 0 ? st.align : 4;
    int rowlen = st.rowlen > 0 ? st.rowlen : w;
    size_t pixsz = (size_t)comps * (size_t)esz;
    size_t row_elems, row_bytes, stride, skip = 0, sk2 = 0, span, total;
    if (__builtin_mul_overflow((size_t)rowlen, (size_t)comps, &row_elems) ||
        __builtin_mul_overflow(row_elems, (size_t)esz, &row_bytes) ||
        __builtin_add_overflow(row_bytes, (size_t)align - 1u, &stride) ||
        __builtin_mul_overflow(stride / (size_t)align, (size_t)align, &stride) ||
        __builtin_mul_overflow((size_t)(st.skiprows > 0 ? st.skiprows : 0), stride, &skip) ||
        __builtin_mul_overflow((size_t)(st.skippix > 0 ? st.skippix : 0), pixsz, &sk2) ||
        __builtin_add_overflow(skip, sk2, &skip) ||
        __builtin_mul_overflow((size_t)w, pixsz, &row_elems) ||
        __builtin_mul_overflow((size_t)(h - 1), stride, &span) ||
        __builtin_add_overflow(span, row_elems, &span) ||
        __builtin_add_overflow(skip, span, &total)) return 0;
    const unsigned char* src = (const unsigned char*)px;
    void* mapped = NULL;
    if (st.pbo) {
        uintptr_t offset = (uintptr_t)px;
        if (offset > (uintptr_t)LONG_MAX || total > (size_t)LONG_MAX - (size_t)offset) return 0;
        typedef void* (*F_mapr)(unsigned, long, long, unsigned);
        mapped = RP(glMapBufferRange, F_mapr)(0x88EC, (long)offset, (long)total, 0x0001);
        if (!mapped) return 0;
        src = (const unsigned char*)mapped;
    }
    size_t out_bpc = bits == 8 ? 1 : 2;
    size_t out_row, out_total;
    if (__builtin_mul_overflow((size_t)w * (size_t)comps, out_bpc, &out_row) ||
        __builtin_mul_overflow((size_t)h, out_row, &out_total)) {
        if (mapped) { typedef unsigned char (*F_unmap)(unsigned); RP(glUnmapBuffer, F_unmap)(0x88EC); }
        return 0;
    }
    unsigned char* dst = malloc(out_total);
    if (!dst) {
        if (mapped) { typedef unsigned char (*F_unmap)(unsigned); RP(glUnmapBuffer, F_unmap)(0x88EC); }
        return 0;
    }
    const unsigned char* in = src + skip;
    for (int y = 0; y < h; y++) {
        const unsigned char* srow = in + (size_t)y * stride;
        unsigned char* drow = dst + (size_t)y * out_row;
        for (int x = 0; x < w * comps; x++) {
            float v = dx_read_component(srow + (size_t)x * (size_t)esz, ty);
            if (!(v >= 0.0f)) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            if (bits == 8) {
                drow[x] = (unsigned char)(v * 255.0f + 0.5f);
            } else {
                unsigned short u = (unsigned short)(v * 65535.0f + 0.5f);
                memcpy(drow + (size_t)x * 2, &u, 2);
            }
        }
    }
    if (mapped) { typedef unsigned char (*F_unmap)(unsigned); RP(glUnmapBuffer, F_unmap)(0x88EC); }
    *out_buf = dst;
    return 1;
}

GLC void glGetTexImage(unsigned target, int level, unsigned fmt, unsigned type, void* px);

/* Track mutable textures created with glTexImage2D so glBindImageTexture can
 * transparently make them immutable (Mali requires immutable storage for
 * image units) while preserving existing level contents. */
typedef struct {
    unsigned tex;
    unsigned target, ifmt;
    int w, h, maxlevel;
    unsigned seen_mask;
    int immutable;
} dx_texrec;
static dx_texrec dx_texrecs[2048];
static int dx_ntexrecs;

static unsigned dx_binding_pname(unsigned target) {
    switch (target) {
    case 0x0DE1: return 0x8069;   /* 2D */
    case 0x806F: return 0x806A;   /* 3D */
    case 0x8C1A: return 0x8C1D;   /* 2D array */
    case 0x8513: return 0x8514;   /* cube */
    case 0x9009: return 0x900A;   /* cube array */
    case 0x8D41: return 0x8CA7;   /* renderbuffer */
    default: return 0x8069;
    }
}
static dx_texrec* dx_rec_find(unsigned tex) {
    for (int i = 0; i < dx_ntexrecs; i++)
        if (dx_texrecs[i].tex == tex) return &dx_texrecs[i];
    return NULL;
}
static dx_texrec* dx_rec_get(unsigned tex) {
    dx_texrec* r = dx_rec_find(tex);
    if (r) return r;
    if (dx_ntexrecs >= 2048) return NULL;
    r = &dx_texrecs[dx_ntexrecs++];
    memset(r, 0, sizeof *r);
    r->tex = tex;
    return r;
}
static void dx_tex_record_image2d(unsigned t, int l, int ifmt, int w, int h, const void* data) {
    (void)data;
    if (l < 0 || l > 31 || w <= 0 || h <= 0) return;
    unsigned tt = t1d(t);
    if (tt >= 0x8515 && tt <= 0x851A) tt = 0x8513;
    int bq = (int)dx_binding_pname(tt), tex = 0;
    RP(glGetIntegerv, void (*)(unsigned, int*))(bq, &tex);
    if (!tex) return;
    dx_texrec* r = dx_rec_get((unsigned)tex);
    if (!r || r->immutable) return;
    r->target = tt;
    if (l == 0) {
        r->ifmt = (unsigned)ifmt;
        r->w = w; r->h = h;
    }
    if (l > r->maxlevel) r->maxlevel = l;
    r->seen_mask |= 1u << l;
}

static int dx_tex_to_immutable(unsigned tex) {
    dx_texrec* r = dx_rec_find(tex);
    if (!r || r->immutable || r->target != 0x0DE1 || r->w <= 0 || r->h <= 0) return 0;
    unsigned sf = r->ifmt;
    if (sf == 0x1908) sf = 0x8058;          /* GL_RGBA -> GL_RGBA8 */
    unsigned rfmt = 0, rtype = 0; int bpp = 0;
    if (sf == 0x8058 || sf == 0x8C43) { rfmt = 0x1908; rtype = 0x1401; bpp = 4; }
    else if (sf == 0x881A || sf == 0x8814) { rfmt = 0x1908; rtype = 0x1406; bpp = 16; }
    else return 0;                          /* unsupported mutable format */
    int maxstd = 1;
    { int mx = r->w > r->h ? r->w : r->h; while (mx > 1) { mx >>= 1; maxstd++; } }
    if (maxstd > 32 || r->maxlevel >= 32) return 0;
    unsigned char* bufs[32] = {0};
    int bws[32] = {0}, bhs[32] = {0};
    int bq = (int)dx_binding_pname(r->target);
    int oldtex = 0;
    RP(glGetIntegerv, void (*)(unsigned, int*))(bq, &oldtex);
    RP(glBindTexture, void (*)(unsigned, unsigned))(r->target, tex);
    dx_clear_errors();
    dx_unpack_saved pst, ust;
    int pack_tight = 0, unpack_tight = 0;
    dx_pack_save(&pst);
    dx_pack_tight_begin(&pst);
    pack_tight = 1;
    for (int l = 0; l <= r->maxlevel; l++) {
        if (!(r->seen_mask & (1u << l))) continue;
        int lw = r->w >> l; if (lw < 1) lw = 1;
        int lh = r->h >> l; if (lh < 1) lh = 1;
        int aw = 0, ah = 0;
        glGetTexLevelParameteriv(r->target, l, 0x1000, &aw);
        glGetTexLevelParameteriv(r->target, l, 0x1001, &ah);
        if (aw <= 0 || ah <= 0 || aw != lw || ah != lh) goto fail;
        size_t npix, bsz;
        if (__builtin_mul_overflow((size_t)aw, (size_t)ah, &npix) ||
            __builtin_mul_overflow(npix, (size_t)bpp, &bsz)) goto fail;
        bufs[l] = calloc(1, bsz);
        if (!bufs[l]) goto fail;
        bws[l] = aw; bhs[l] = ah;
        dx_clear_errors();
        gti_failed = 0;
        glGetTexImage(r->target, l, rfmt, rtype, bufs[l]);
        if (gti_failed || dx_gl_errors()) goto fail;
    }
    dx_pack_restore(&pst);
    pack_tight = 0;
    {
        typedef void (*F_ts2)(unsigned, int, unsigned, int, int);
        typedef void (*F_tsub2)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
        F_ts2 ts2 = (F_ts2)dlsym(G_mali, "glTexStorage2D");
        F_tsub2 tsub = (F_tsub2)dlsym(G_mali, "glTexSubImage2D");
        if (!ts2 || !tsub) goto fail;
        dx_unpack_save(&ust);
        dx_unpack_tight_begin(&ust);
        unpack_tight = 1;
        dx_clear_errors();
        ts2(r->target, maxstd, sf, r->w, r->h);
        if (dx_gl_errors()) goto fail;
        r->immutable = 1;
        r->ifmt = sf;
        for (int l = 0; l <= r->maxlevel; l++) {
            if (!bufs[l]) continue;
            dx_clear_errors();
            tsub(r->target, l, 0, 0, bws[l], bhs[l], rfmt, rtype, bufs[l]);
            if (dx_gl_errors()) goto fail;
        }
        dx_unpack_restore(&ust);
        unpack_tight = 0;
    }
    for (int l = 0; l < 32; l++) free(bufs[l]);
    RP(glBindTexture, void (*)(unsigned, unsigned))(r->target, (unsigned)oldtex);
    return 1;
fail:
    if (pack_tight) dx_pack_restore(&pst);
    if (unpack_tight) dx_unpack_restore(&ust);
    for (int l = 0; l < 32; l++) free(bufs[l]);
    RP(glBindTexture, void (*)(unsigned, unsigned))(r->target, (unsigned)oldtex);
    return 0;
}

/* Hook glBindImageTexture: record the logical image-unit binding and make
 * mutable textures immutable before forwarding to the driver.  Lowered
 * readonly-sampler aliases are serviced generically by img_prepare_draw(). */
typedef void (*DX_bit_fn)(unsigned, unsigned, int, unsigned char, int, unsigned, unsigned);
GLC void glx_bind_image_texture_hook(unsigned unit, unsigned tex, int level, unsigned char layered,
                                     int layer, unsigned access, unsigned format) {
    static DX_bit_fn real;
    if (!real && G_mali) real = (DX_bit_fn)dlsym(G_mali, "glBindImageTexture");
    { const char* e = getenv("GLX_NO_IMG_ALL"); if (e && e[0] && e[0] != '0') return; }
    if (tex && tv_is_view(tex)) {
        img_record_binding(unit, tex, level, layered, layer, access, format);
        return;                                               /* bound per-program in img_prepare_draw */
    }
    if (tex) {
        dx_tex_to_immutable(tex);
    }
    img_record_binding(unit, tex, level, layered, layer, access, format);
    if (tex && unit < 64) {
        dx_texrec* r = dx_rec_find(tex);
        if (r) { img_shadow_meta(unit, r->target, r->ifmt, r->w, r->h); }
    }
    if (tex && tv_is_view(tex)) return;
    if ((img_skip_mask() >> (unit & 31u)) & 1u) return;
    if (real) real(unit, tex, level, layered, layer, access, gl_map_es_image_format(format));
}

GLC void glLogicOp(unsigned op) {
    static void (*real)(unsigned);
    if (!real && G_mali)
        real = (void (*)(unsigned))dlsym(G_mali, "glLogicOp");
    if (real) { real(op); return; }

    if (dx_emulated()) {
        if (op != 0x1503) dx_warn("glLogicOp != GL_COPY ignored");
        return;
    }
    RP(glLogicOp, F_ui)(op);
}

GLC unsigned char glIsEnabled(unsigned cap) {
    if (gl_cap_ignored(cap)) return 0;
    return RP(glIsEnabled, F_isen)(gl_cap_xlat(cap));
}

/* ---------- glPolygonMode: LINE/POINT emulated via custom index buffer ---------- */
typedef void (*F_bdata)(unsigned, long, const void*, unsigned);

static unsigned pm_mode = 0x1B02;       /* GL_FILL */
static unsigned prim_ebo;

GLC void glPolygonMode(unsigned face, unsigned mode) {
    (void)face;
    if (mode == 0x1B00 || mode == 0x1B01 || mode == 0x1B02) pm_mode = mode;
    if (!dx_emulated() && mode != 0x1B02) dx_warn("glPolygonMode(LINE/POINT) unimplemented in native ES/ES1 context");
}

/* Expands TRIANGLES/STRIP/FAN into index list for GL_LINES or GL_POINTS (glPolygonMode emulation).
 * Returns malloc'd array; *cnt = number of indices, *gm = new draw mode. */
static unsigned* prim_expand(unsigned mode, const unsigned* v, int n, int* cnt, unsigned* gm) {
    int ntri = mode == 4 ? n / 3 : n - 2;           /* 4=TRIANGLES, 5=STRIP, 6=FAN */
    if (ntri <= 0) return NULL;
    int pts = (pm_mode == 0x1B00);                  /* POINT vs LINE */
    size_t per = pts ? 3 : 6;
    unsigned* o = malloc((size_t)ntri * per * sizeof *o);
    if (!o) return NULL;
    size_t k = 0;
    for (int t = 0; t < ntri; t++) {
        unsigned a, b, c;
        if (mode == 4)      { a = v[3*t]; b = v[3*t+1]; c = v[3*t+2]; }
        else if (mode == 5) { a = v[t];   b = v[t+1];   c = v[t+2]; }
        else                { a = v[0];   b = v[t+1];   c = v[t+2]; }
        if (pts) { o[k++] = a; o[k++] = b; o[k++] = c; }
        else { o[k++] = a; o[k++] = b; o[k++] = b; o[k++] = c; o[k++] = c; o[k++] = a; }
    }
    *cnt = (int)k;
    *gm = pts ? 0u : 1u;                            /* GL_POINTS / GL_LINES */
    return o;
}

static void prim_draw_idx(unsigned mode, const unsigned* v, int n) {
    int cnt = 0, prev = 0; unsigned gm = 0;
    unsigned* o = prim_expand(mode, v, n, &cnt, &gm);
    if (!o) return;
    RP(glGetIntegerv, F_geti)(0x8895, &prev);                    /* ELEMENT_ARRAY_BUFFER_BINDING (part of VAO) */
    if (!prim_ebo) RP(glGenBuffers, F_gentex)(1, &prim_ebo);
    RP(glBindBuffer, F_uiui)(0x8893, prim_ebo);
    RP(glBufferData, F_bdata)(0x8893, (long)cnt * 4, o, 0x88E0); /* STREAM_DRAW */
    RP(glDrawElements, F_de)(gm, cnt, 0x1405, (const void*)0);
    RP(glBindBuffer, F_uiui)(0x8893, (unsigned)prev);            /* restores VAO's EBO */
    free(o);
}

GLC void glDrawArraysInstanced(unsigned mode, int first, int count, int inst) {
    dx_drawdbg("DrawArraysInstanced", (int)mode, count, inst);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    typedef void (*P)(unsigned, int, int, int);
    RP(glDrawArraysInstanced, P)(mode, first, count, inst);
    { mrt_draw_call dc = { 2, mode, first, count, inst, 0, 0, NULL }; mrt_extra_draw(&dc); }
    gl_erchk("DrawArraysInstanced");
}
GLC void glDrawElementsInstanced(unsigned mode, int count, unsigned type, const void* idx, int inst) {
    dx_drawdbg("DrawElementsInstanced", (int)mode, count, (int)type);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    typedef void (*P)(unsigned, int, unsigned, const void*, int);
    RP(glDrawElementsInstanced, P)(mode, count, type, idx, inst);
    { mrt_draw_call dc = { 3, mode, 0, count, inst, 0, type, idx }; mrt_extra_draw(&dc); }
    gl_erchk("DrawElementsInstanced");
}

/* Mali drops baseInstance from gl_InstanceID when a geometry shader is
 * attached to the program (indirect draws only expose gl_InstanceID starting
 * at 0).  Compensate by supplying our xl_BaseInstance uniform for those
 * programs.  Programs without a geometry shader already receive the offset
 * in gl_InstanceID from the driver. */
static int dx_prog_has_gs(unsigned prog) {
    static signed char cache[8192];
    static int init;
    if (!init) { memset(cache, -1, sizeof cache); init = 1; }
    if (prog >= sizeof cache) return 0;
    if (cache[prog] >= 0) return cache[prog];
    typedef void (*P_gpi)(unsigned, unsigned, int*);
    typedef void (*P_gas)(unsigned, int, int*, unsigned*);
    typedef void (*P_gsi)(unsigned, unsigned, int*);
    P_gpi gpi = (P_gpi)dlsym(G_mali, "glGetProgramiv");
    P_gas gas = (P_gas)dlsym(G_mali, "glGetAttachedShaders");
    P_gsi gsi = (P_gsi)dlsym(G_mali, "glGetShaderiv");
    int has = 0;
    if (gpi && gas && gsi) {
        int n = 0;
        gpi(prog, 0x8B85, &n); /* GL_ATTACHED_SHADERS */
        unsigned sh[8];
        if (n > 8) n = 8;
        if (n > 0) {
            int cnt = 0;
            gas(prog, n, &cnt, sh);
            for (int i = 0; i < cnt; i++) {
                int ty = 0;
                gsi(sh[i], 0x8B4F, &ty); /* GL_SHADER_TYPE */
                if (ty == 0x8DD9) { has = 1; break; } /* GL_GEOMETRY_SHADER */
            }
        }
    }
    cache[prog] = (signed char)has;
    return has;
}


GLC void glDrawArraysIndirect(unsigned mode, const void* ind) {
    dx_drawdbg("DrawArraysIndirect", (int)mode, (int)(size_t)ind, 0);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    unsigned bi = 0, bv = 0;
    ind_get_bi_bv(0, ind, &bi, &bv);
    int prog = 0, use_bi = 0;
    if (bi) {
        RP(glGetIntegerv, void (*)(unsigned, int*))(0x8B8D, &prog);
        use_bi = (prog > 0 && dx_prog_has_gs((unsigned)prog));
        if (use_bi) xb_set("xl_BaseInstance", (int)bi);
    }
    typedef void (*P)(unsigned, const void*);
    RP(glDrawArraysIndirect, P)(mode, ind);
    if (use_bi) xb_set("xl_BaseInstance", 0);
    { mrt_draw_call dc = { 6, mode, 0, 0, 0, 0, 0, ind }; mrt_extra_draw(&dc); }
    dx_drawdbg_post();
    gl_erchk("DrawArraysIndirect");
}
GLC void glDrawElementsIndirect(unsigned mode, unsigned type, const void* ind) {
    dx_drawdbg("DrawElementsIndirect", (int)mode, (int)type, (int)(size_t)ind);
    mrt_prepare_main();
    const char* noimg = getenv("GLX_NO_IMG_PREP");
    gl_errclr();
    if (!noimg || !noimg[0] || noimg[0] == '0') img_prepare_draw();
    gl_erchk("prep-before-DrawElementsIndirect");
    gl_errclr();
    xs_bind_textures();
    gl_erchk("sync-before-DrawElementsIndirect");
    gl_errclr();
    unsigned bi = 0, bv = 0;
    ind_get_bi_bv(1, ind, &bi, &bv);
    int prog = 0, use_bi = 0;
    if (bi) {
        RP(glGetIntegerv, void (*)(unsigned, int*))(0x8B8D, &prog);
        use_bi = (prog > 0 && dx_prog_has_gs((unsigned)prog));
        if (use_bi) xb_set("xl_BaseInstance", (int)bi);
    }
    if (bv) xb_set("xl_BaseVertex", (int)bv);
    typedef void (*P)(unsigned, unsigned, const void*);
    RP(glDrawElementsIndirect, P)(mode, type, ind);
    { mrt_draw_call dc = { 7, mode, 0, 0, 0, 0, type, ind }; mrt_extra_draw(&dc); }
    if (bv) xb_set("xl_BaseVertex", 0);
    if (use_bi) xb_set("xl_BaseInstance", 0);
    dx_drawdbg_post();
    if (gl_erchk_on()) {
        unsigned er = RP(glGetError, unsigned (*)(void))();
        if (er) {
            int prog = 0, ib = 0;
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x8B8D, &prog);
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x8F43, &ib);
            unsigned u[5] = {0,0,0,0,0};
            int bs = -1; unsigned merr = 0;
            if (ib) {
                RP(glGetBufferParameteriv, void (*)(unsigned, unsigned, int*))(0x8F3F, 0x8764, &bs);
                typedef void* (*P_map)(unsigned, long, long, unsigned);
                P_map mp = (P_map)dlsym(G_mali, "glMapBufferRange");
                if (mp) {
                    const unsigned* q = (const unsigned*)mp(0x8F3F, (long)(size_t)ind, 20, 1);
                    merr = RP(glGetError, unsigned (*)(void))();
                    if (q) { for (int k=0;k<5;k++) u[k]=q[k]; typedef unsigned char (*P_unmap)(unsigned); P_unmap um=(P_unmap)dlsym(G_mali,"glUnmapBuffer"); if(um) um(0x8F3F); }
                }
            }
            int ebo = 0, ebosz = -1, vao = 0;
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x8895, &ebo);
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x85B5, &vao);
            if (ebo) RP(glGetBufferParameteriv, void (*)(unsigned, unsigned, int*))(0x8893, 0x8764, &ebosz);
            fprintf(stderr, "[errchk] DrawElementsIndirect err=0x%x mode=0x%x type=0x%x prog=%u ib=%d bsz=%d off=%lu merr=0x%x ind=[%u %u %u %u %u] vao=%d ebo=%d ebosz=%d\n",
                    er, mode, type, (unsigned)prog, ib, bs, (unsigned long)(size_t)ind, merr, u[0], u[1], u[2], u[3], u[4], vao, ebo, ebosz);
            if (prog > 0) {
                int ls = -1; typedef void (*P_gpi)(unsigned, unsigned, int*);
                P_gpi gpi = (P_gpi)dlsym(G_mali, "glGetProgramiv");
                if (gpi) gpi((unsigned)prog, 0x8B82, &ls);
                char ilog[1024] = {0}; int ilen = 0;
                typedef void (*P_gpil)(unsigned, int, int*, char*);
                P_gpil gpil = (P_gpil)dlsym(G_mali, "glGetProgramInfoLog");
                if (gpil) gpil((unsigned)prog, 1000, &ilen, ilog);
                fprintf(stderr, "[errchk] prog=%d link=%d ilog=%.300s\n", prog, ls, ilog);
            {
                typedef void (*P_giv)(unsigned, unsigned, int*);
                P_giv giv = (P_giv)dlsym(G_mali, "glGetIntegeri_v");
                typedef void (*P_gbi)(unsigned, unsigned, int*);
                if (giv) {
                    for (int k = 0; k < 16; k++) { int v = -1; giv(0x90D3, (unsigned)k, &v); if (v > 0) fprintf(stderr, "[errchk] ssbo[%d]=%d\n", k, v); }
                    for (int k = 0; k < 16; k++) { int v = -1; giv(0x8A28, (unsigned)k, &v); if (v > 0) fprintf(stderr, "[errchk] ubo[%d]=%d\n", k, v); }
                }
                for (int k = 0; k < 8; k++) {
                    int bind = 0, s2 = 0, sarr = 0;
                    RP(glActiveTexture, void (*)(unsigned))(0x84C0 + (unsigned)k);
                    RP(glGetIntegerv, void (*)(unsigned, int*))(0x8069, &bind);
                    RP(glGetIntegerv, void (*)(unsigned, int*))(0x8C1D, &sarr);
                    if (bind || sarr) fprintf(stderr, "[errchk] tex%d 2d=%d 2darr=%d\n", k, bind, sarr);
                }
                RP(glActiveTexture, void (*)(unsigned))(0x84C0);
                typedef void (*P_gfap)(unsigned, unsigned, unsigned, int*);
                P_gfap gfap = (P_gfap)dlsym(G_mali, "glGetFramebufferAttachmentParameteriv");
                if (gfap) {
                    static const unsigned atts[] = {0x8CE0,0x8CE1,0x8CE2,0x8CE3,0x8CE4,0x8CE5,0x8CE6,0x8CE7,0x8D00,0x8D20,0x821A};
                    for (unsigned ai = 0; ai < sizeof atts/sizeof atts[0]; ai++) {
                        int ty = 0, nm = 0, lv = -1, ly = -1;
                        gfap(0x8D40, atts[ai], 0x8CD0, &ty);
                        if (ty == 0) continue;
                        gfap(0x8D40, atts[ai], 0x8CD1, &nm);
                        gfap(0x8D40, atts[ai], 0x8CD3, &lv);
                        gfap(0x8D40, atts[ai], 0x8CD4, &ly);
                        fprintf(stderr, "[errchk] fbo33 att=0x%x type=0x%x name=%d lv=%d layer=%d\n", atts[ai], ty, nm, lv, ly);
                    }
                }
                RP(glGetError, unsigned (*)(void))();
            }
                typedef void (*P_gas)(unsigned, int, int*, unsigned*);
                P_gas gas = (P_gas)dlsym(G_mali, "glGetAttachedShaders");
                typedef void (*P_gss)(unsigned, int, int*, char*);
                P_gss gss = (P_gss)dlsym(G_mali, "glGetShaderSource");
                unsigned shs[8]; int nsh = 0;
                if (gas && gss) {
                    gas((unsigned)prog, 8, &nsh, shs);
                    FILE* df = fopen("/data/data/com.termux/files/home/errshaders.txt", "a");
                    for (int k = 0; k < nsh && k < 8; k++) {
                        int sl = 0; char* buf = NULL;
                        typedef void (*P_gsi)(unsigned, unsigned, int*);
                        P_gsi gsi = (P_gsi)dlsym(G_mali, "glGetShaderiv");
                        if (gsi) gsi(shs[k], 0x8B88, &sl);
                        if (sl > 0) buf = (char*)malloc((size_t)sl + 1);
                        else buf = (char*)malloc(512);
                        int len = 0; if (buf) { buf[0] = 0; gss(shs[k], sl > 0 ? sl : 500, &len, buf); }
                        if (buf) {
                            if (df) { fprintf(df, "=== sh %u (prog %d) len=%d ===\n%s\n", shs[k], prog, len, buf); }
                            fprintf(stderr, "[errchk]   sh[%d]=%u len=%d src=%.150s\n", k, shs[k], len, buf);
                            free(buf);
                        }
                    }
                    if (df) fclose(df);
                }
            }
        }
    }
}
GLC void glDrawElementsBaseVertex(unsigned mode, int count, unsigned type, const void* idx, int bv) {
    dx_drawdbg("DrawElementsBaseVertex", (int)mode, count, (int)type);
    mrt_prepare_main();
    img_prepare_draw();
    xs_bind_textures();
    xb_set("xl_BaseVertex", bv);
    typedef void (*P)(unsigned, int, unsigned, const void*, int);
    RP(glDrawElementsBaseVertex, P)(mode, count, type, idx, bv);
    { mrt_draw_call dc = { 4, mode, 0, count, 0, bv, type, idx }; mrt_extra_draw(&dc); }
    xb_set("xl_BaseVertex", 0);
}

static int dx_dbg_prog, dx_dbg_fb, dx_dbg_vp[4];
static void dx_dump_prog(int prog) {
    static int done[8192]; if (prog <= 0 || prog >= 8192 || done[prog]) return; done[prog] = 1;
    typedef void (*P_gas)(unsigned, int, int*, unsigned*);
    typedef void (*P_gsi)(unsigned, unsigned, int*);
    typedef void (*P_gss)(unsigned, int, int*, char*);
    P_gas gas = (P_gas)dlsym(G_mali, "glGetAttachedShaders");
    P_gsi gsi = (P_gsi)dlsym(G_mali, "glGetShaderiv");
    P_gss gss = (P_gss)dlsym(G_mali, "glGetShaderSource");
    if (!gas || !gsi || !gss) return;
    char fn[128]; snprintf(fn, sizeof fn, "/data/data/com.termux/files/home/prog_%d.txt", prog);
    FILE* f = fopen(fn, "w"); if (!f) return;
    unsigned shs[8]; int n = 0; gas((unsigned)prog, 8, &n, shs);
    for (int k = 0; k < n && k < 8; k++) {
        int sl = 0; gsi(shs[k], 0x8B88, &sl);
        if (sl <= 0) sl = 4096;
        char* b = (char*)malloc((size_t)sl + 1); if (!b) continue;
        int len = 0; b[0] = 0; gss(shs[k], sl, &len, b);
        fprintf(f, "=== sh %u ===\n%s\n", shs[k], b); free(b);
    }
    fclose(f);
}
static void dx_drawdbg(const char* fn, int a, int b, int c) {
    static int n = -1; if (n < 0) { const char* e = getenv("GLX_DRAWDBG"); n = (e && e[0] && e[0] != '0') ? 0 : -2; }
    if (n < 0 || n >= 5000) return;
    n++;
    int prog = 0, fb = 0, vp[4] = {0,0,0,0};
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x8B8D, &prog);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x8CA6, &fb);
    RP(glGetIntegerv, void (*)(unsigned, int*))(0x0BA2, vp);
    if ((prog == 10 || prog == 21 || prog == 24) && !(vp[2] >= 1900 && vp[3] >= 800)) return;
    dx_dbg_prog = prog; dx_dbg_fb = fb;
    memcpy(dx_dbg_vp, vp, sizeof vp);
    dx_dump_prog(prog);
    fprintf(stderr, "[draw] %s prog=%d fbo=%d vp=%d,%d,%d,%d a=%d b=%d c=%d\n", fn, prog, fb, vp[0],vp[1],vp[2],vp[3], a,b,c);
    if (prog == 483 || prog == 368 || prog == 776) {
        int blend=0, depth=0, scissor=0, bs=0, bd=0, bas=0, bad=0, df=0, sb[4]={0,0,0,0}, cm[4]={0,0,0,0};
        typedef void (*P_ie)(unsigned); typedef unsigned char (*P_ise)(unsigned);
        typedef void (*P_gi2)(unsigned, int*); typedef void (*P_gb4)(unsigned, int*);
        P_ise ise=(P_ise)dlsym(G_mali,"glIsEnabled"); P_gi2 gi2=(P_gi2)dlsym(G_mali,"glGetIntegerv");
        if (ise && gi2) {
            blend=ise(0x0BE2); depth=ise(0x0B71); scissor=ise(0x0C11);
            gi2(0x80C9,&bs); gi2(0x80C8,&bd); gi2(0x80CB,&bas); gi2(0x80CA,&bad);
            gi2(0x0B74,&df); gi2(0x0C10,sb); gi2(0x0C23,cm);
        }
        fprintf(stderr, "[draw]   state blend=%d src=0x%x dst=0x%x asrc=0x%x adst=0x%x depth=%d func=0x%x scissor=%d box=%d,%d,%d,%d cmask=%d,%d,%d,%d\n",
                blend,bs,bd,bas,bad,depth,df,scissor,sb[0],sb[1],sb[2],sb[3],cm[0],cm[1],cm[2],cm[3]);
    }
    typedef void (*P_gfap)(unsigned, unsigned, unsigned, int*);
    P_gfap gfap = (P_gfap)dlsym(G_mali, "glGetFramebufferAttachmentParameteriv");
    if (gfap) {
        for (int ai = 0; ai < 8; ai++) {
            int ty=0,nm=0;
            gfap(0x8D40, 0x8CE0u + (unsigned)ai, 0x8CD0, &ty);
            if (ty != 0x1702) continue;
            gfap(0x8D40, 0x8CE0u + (unsigned)ai, 0x8CD1, &nm);
            fprintf(stderr, "[draw]   att%d tex=%d\n", ai, nm);
        }
    }
}
static void dx_read_tex_dbg(const char* tag, unsigned tex, int x, int y) {
    if (!G_mali) return;
    typedef void (*P_gf)(int, unsigned*); typedef void (*P_bf)(unsigned, unsigned);
    typedef void (*P_ft2)(unsigned, unsigned, unsigned, unsigned, int);
    typedef unsigned (*P_fs)(unsigned); typedef void (*P_rp)(int,int,int,int,unsigned,unsigned,void*);
    typedef void (*P_gi)(unsigned, int*); typedef unsigned (*P_ge)(void);
    P_gf gf=(P_gf)dlsym(G_mali,"glGenFramebuffers"); P_bf bf=(P_bf)dlsym(G_mali,"glBindFramebuffer");
    P_ft2 ft2=(P_ft2)dlsym(G_mali,"glFramebufferTexture2D"); P_fs fs=(P_fs)dlsym(G_mali,"glCheckFramebufferStatus");
    P_rp rp=(P_rp)dlsym(G_mali,"glReadPixels"); P_gi gi=(P_gi)dlsym(G_mali,"glGetIntegerv");
    P_ge ge=(P_ge)dlsym(G_mali,"glGetError");
    if (!gf||!bf||!ft2||!fs||!rp||!gi) return;
    int oldf=0; gi(0x8CA6,&oldf); while(ge()){}
    unsigned fb=0; gf(1,&fb); bf(0x8D40,fb); ft2(0x8D40,0x8CE0,0x0DE1,tex,0);
    unsigned st=fs(0x8D40);
    unsigned char px[16]={0};
    int rf=0,rt=0; gi(0x8B9B,&rf); gi(0x8B9A,&rt);
    if (st==0x8CD5) rp(x,y,1,1,rf?rf:0x1908,rt?rt:0x1401,px);
    unsigned er=ge();
    fprintf(stderr,"[readtex] %s tex=%u st=0x%x rf=0x%x rt=0x%x err=0x%x bytes=%02x%02x%02x%02x%02x%02x%02x%02x\n",tag,tex,st,rf,rt,er,px[0],px[1],px[2],px[3],px[4],px[5],px[6],px[7]);
    bf(0x8D40,(unsigned)oldf);
}
static float dx_h2f(unsigned short h) {
    int s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = ldexpf((float)m, -24);
    else if (e == 31) v = m ? 1.0f/0.0f : 1.0f/0.0f;
    else v = ldexpf((float)(m + 1024), e - 25);
    return s ? -v : v;
}
static void dx_scan_tex(unsigned tex) {
    if (!G_mali) return;
    typedef void (*P_gf)(int, unsigned*); typedef void (*P_bf)(unsigned, unsigned);
    typedef void (*P_ft2)(unsigned, unsigned, unsigned, unsigned, int);
    typedef unsigned (*P_fs)(unsigned); typedef void (*P_rp)(int,int,int,int,unsigned,unsigned,void*);
    typedef void (*P_gi)(unsigned, int*); typedef unsigned (*P_ge)(void);
    P_gf gf=(P_gf)dlsym(G_mali,"glGenFramebuffers"); P_bf bf=(P_bf)dlsym(G_mali,"glBindFramebuffer");
    P_ft2 ft2=(P_ft2)dlsym(G_mali,"glFramebufferTexture2D"); P_fs fs=(P_fs)dlsym(G_mali,"glCheckFramebufferStatus");
    P_rp rp=(P_rp)dlsym(G_mali,"glReadPixels"); P_gi gi=(P_gi)dlsym(G_mali,"glGetIntegerv");
    P_ge ge=(P_ge)dlsym(G_mali,"glGetError");
    if (!gf||!bf||!ft2||!fs||!rp||!gi) return;
    // find dims in tv_tab
    int w=0,h=0;
    for (int i=0;i<tv_n;i++) if (tv_tab[i].tex==tex && tv_tab[i].target==0x0DE1) { w=tv_tab[i].w; h=tv_tab[i].h; break; }
    if (w<=0 || h<=0 || w>2500 || h>1500) return;
    int oldf=0; gi(0x8CA6,&oldf); while(ge()){}
    unsigned fb=0; gf(1,&fb); bf(0x8D40,fb); ft2(0x8D40,0x8CE0,0x0DE1,tex,0);
    if (fs(0x8D40)!=0x8CD5) { bf(0x8D40,(unsigned)oldf); return; }
    size_t np=(size_t)w*h; unsigned short* px=(unsigned short*)malloc(np*8);
    if (px) {
        rp(0,0,w,h,0x1908,0x140b,px);
        unsigned er=ge();
        int rminx=w,rminy=h,rmaxx=-1,rmaxy=-1,rn=0,bn=0,an=0; float cr=0,cg=0,cb=0,ca=0,cbr=0,cbg=0,cbb=0,cba=0;
        for (int y=0;y<h;y++) for (int x=0;x<w;x++) {
            size_t o=((size_t)y*w+x)*4;
            float r=dx_h2f(px[o]), g=dx_h2f(px[o+1]), b=dx_h2f(px[o+2]), a=dx_h2f(px[o+3]);
            if (r>0.5f && r>g*2 && r>b*2) { rn++; if(x<rminx)rminx=x; if(x>rmaxx)rmaxx=x; if(y<rminy)rminy=y; if(y>rmaxy)rmaxy=y; }
            if (b>0.1f && b>g*1.1f) bn++;
            if (a>0.5f) an++;
        }
        size_t o0=0, oc=((size_t)(h/2)*w+(w/2))*4;
        cr=dx_h2f(px[oc]); cg=dx_h2f(px[oc+1]); cb=dx_h2f(px[oc+2]); ca=dx_h2f(px[oc+3]);
        cbr=dx_h2f(px[o0]); cbg=dx_h2f(px[o0+1]); cbb=dx_h2f(px[o0+2]); cba=dx_h2f(px[o0+3]);
        fprintf(stderr,"[scan] tex=%u %dx%d err=0x%x center=(%.3f,%.3f,%.3f,%.3f) corner=(%.3f,%.3f,%.3f,%.3f) red=%d bbox=%d,%d..%d,%d blue=%d alpha1=%d\n",
                tex,w,h,er,cr,cg,cb,ca,cbr,cbg,cbb,cba,rn,rminx,rminy,rmaxx,rmaxy,bn,an);
        free(px);
    }
    bf(0x8D40,(unsigned)oldf);
}
static void dx_drawdbg_post(void) {
    static int n = -1; if (n < 0) { const char* e = getenv("GLX_DRAWDBG"); n = (e && e[0] && e[0] != '0') ? 0 : -2; }
    if (n < 0) return;
    int prog = dx_dbg_prog; dx_dbg_prog = 0;
    if (prog != 483 && prog != 374 && prog != 384 && prog != 476 && prog != 473 && prog != 467 && prog != 495 && prog != 776) return;
    if ((prog == 384 || prog == 776 || prog == 495)) {
        static int sc_n;
        if (sc_n < 3) {
            sc_n++;
            for (int ti = 0; ti < tv_n; ti++)
                if (tv_tab[ti].target == 0x0DE1 && tv_tab[ti].w >= 1000 && tv_tab[ti].h >= 700)
                    dx_scan_tex(tv_tab[ti].tex);
            dx_scan_tex(2); dx_scan_tex(3); dx_scan_tex(34); dx_scan_tex(121);
        }
    }
    typedef unsigned (*GE)(void); typedef void (*GRP)(int,int,int,int,unsigned,unsigned,void*);
    typedef void (*GRB)(unsigned); typedef void (*GBF)(unsigned, unsigned);
    GE ge = (GE)dlsym(G_mali, "glGetError");
    GRP grp = (GRP)dlsym(G_mali, "glReadPixels");
    GRB grb = (GRB)dlsym(G_mali, "glReadBuffer");
    GBF gbf = (GBF)dlsym(G_mali, "glBindFramebuffer");
    if (!ge || !grp) return;
    int rfb = 0; RP(glGetIntegerv, void (*)(unsigned, int*))(0x8CAA, &rfb);
    if (gbf) gbf(0x8CA8, (unsigned)dx_dbg_fb);
    int x = dx_dbg_vp[0] + dx_dbg_vp[2]/2, y = dx_dbg_vp[1] + dx_dbg_vp[3]/2;
    if (x < 0) x = 0; if (y < 0) y = 0;
    for (int ai = 0; ai < 5; ai++) {
        if (grb) grb(0x8CE0u + (unsigned)ai);
        int rfmt = 0, rtype = 0;
        RP(glGetIntegerv, void (*)(unsigned, int*))(0x8B9B, &rfmt);
        RP(glGetIntegerv, void (*)(unsigned, int*))(0x8B9A, &rtype);
        unsigned e0 = ge();
        unsigned char px[16] = {0};
        grp(x, y, 1, 1, rfmt ? (unsigned)rfmt : 0x1908u, rtype ? (unsigned)rtype : 0x1401u, px);
        unsigned er = ge();
        static int lc;
        if (lc < 400) { lc++; fprintf(stderr, "[draw]   post prog=%d fbo=%d readfb=%d att%d rf=0x%x rt=0x%x bytes=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x e0=0x%x err=0x%x\n", prog, dx_dbg_fb, rfb, ai, rfmt, rtype, px[0],px[1],px[2],px[3],px[4],px[5],px[6],px[7],px[8],px[9],px[10],px[11],px[12],px[13],px[14],px[15], e0, er); }
    }
    if (gbf) gbf(0x8CA8, (unsigned)rfb);
}
GLC void glDrawArrays(unsigned mode, int first, int count) {
    dx_drawdbg("DrawArrays", (int)mode, first, count);
    mrt_prepare_main();
    gl_errclr();
    img_prepare_draw();
    gl_erchk("prep-before-DrawArrays");
    gl_errclr();
    xs_bind_textures();
    gl_erchk("sync-before-DrawArrays");
    gl_errclr();
    if (pm_mode != 0x1B02 && mode >= 4 && mode <= 6 && count >= 3 && dx_emulated()) {
        unsigned* v = malloc((size_t)count * sizeof *v);
        if (v) {
            for (int i = 0; i < count; i++) v[i] = (unsigned)(first + i);
            prim_draw_idx(mode, v, count); free(v); return;
        }
    }
    RP(glDrawArrays, F_da)(mode, first, count);
    { mrt_draw_call dc = { 0, mode, first, count, 0, 0, 0, NULL }; mrt_extra_draw(&dc); }
    gl_erchk("DrawArrays");
}

GLC void glDrawElements(unsigned mode, int count, unsigned type, const void* ind) {
    dx_drawdbg("DrawElements", (int)mode, count, (int)type);
    mrt_prepare_main();
    gl_errclr();
    img_prepare_draw();
    gl_erchk("prep-before-DrawElements");
    gl_errclr();
    xs_bind_textures();
    gl_erchk("sync-before-DrawElements");
    gl_errclr();
    int tb = type == 0x1401 ? 1 : type == 0x1403 ? 2 : type == 0x1405 ? 4 : 0;
    if (pm_mode == 0x1B02 || mode < 4 || mode > 6 || count < 3 || !tb || !dx_emulated()) {
        RP(glDrawElements, F_de)(mode, count, type, ind);
        { mrt_draw_call dc = { 1, mode, 0, count, 0, 0, type, ind }; mrt_extra_draw(&dc); }
        gl_erchk("DrawElements"); return;
    }
    int eb = 0;
    RP(glGetIntegerv, F_geti)(0x8895, &eb);
    const uint8_t* src = ind;
    if (eb) {                                                    /* "ind" is an offset in buffer: read via mapping */
        src = RP(glMapBufferRange, F_mapr)(0x8893, (long)(uintptr_t)ind, (long)count * tb, 0x0001);
        if (!src) { RP(glDrawElements, F_de)(mode, count, type, ind);
            mrt_draw_call dc = { 1, mode, 0, count, 0, 0, type, ind }; mrt_extra_draw(&dc); return; }
    }
    unsigned* v = malloc((size_t)count * sizeof *v);
    if (v) {
        for (int i = 0; i < count; i++)
            v[i] = tb == 1 ? src[i] : tb == 2 ? ((const uint16_t*)src)[i] : ((const uint32_t*)src)[i];
    }
    if (eb) RP(glUnmapBuffer, F_unmap)(0x8893);
    if (!v) { RP(glDrawElements, F_de)(mode, count, type, ind);
        mrt_draw_call dc = { 1, mode, 0, count, 0, 0, type, ind }; mrt_extra_draw(&dc); return; }
    prim_draw_idx(mode, v, count); free(v);
}

GLC void glDispatchCompute(unsigned nx, unsigned ny, unsigned nz) {
    dx_drawdbg("DispatchCompute", (int)nx, (int)ny, (int)nz);
    gl_errclr();
    img_prepare_draw();
    xs_bind_textures();
    gl_erchk("prep-before-DispatchCompute");
    gl_errclr();
    RP(glDispatchCompute, void (*)(unsigned, unsigned, unsigned))(nx, ny, nz);
    if (gl_erchk_on()) {
        unsigned er = RP(glGetError, unsigned (*)(void))();
        if (er) { static int n; if (n++ < 20) fprintf(stderr, "[errchk] DispatchCompute %u %u %u err=0x%x\n", nx, ny, nz, er); }
    }
}
GLC void glDispatchComputeIndirect(long ind) {
    dx_drawdbg("DispatchComputeIndirect", (int)ind, 0, 0);
    img_prepare_draw();
    xs_bind_textures();
    RP(glDispatchComputeIndirect, void (*)(long))(ind);
}

GLC void glTexImage2D(unsigned t, int l, int i, int w, int h, int b, unsigned f, unsigned ty, const void* p) {
    ml_texture("tex2d", t, l, w, h, (unsigned)i);
    {
        typedef void (*T_GI)(unsigned, int*); static T_GI gi;
        if (!gi) gi = (T_GI)dlsym(G_mali, "glGetIntegerv");
        unsigned bp = tv_bind_pname(t); int tex = 0;
        if (gi && bp) gi(bp, &tex);
        if (tex) { const tv_info* ti = tv_get((unsigned)tex); tv_set((unsigned)tex, t, (unsigned)i, l + 1, w, h, ti ? ti->d : 1); }
    }
    /* --- desktop formats rejected by ES (picom: default_mask, masks, brightness, high-bit pixmap) --- */
    if (i == 0x1903 && ty == 0x1401) i = 0x8229;                 /* GL_RED + UBYTE -> R8 */
    if (i == 0x8229 && f == 0x1908 && !p) f = 0x1903;            /* R8 + RGBA -> RED (masks, gl_new_image) */
    if (i == 0x8051 && f == 0x80E0) f = 0x1907;                  /* RGB8 + BGR -> RGB (brightness) */
    if (i == 0x805B && !p) { i = 0x881A; ty = 0x140B; f = 0x1908; } /* RGBA16 -> RGBA16F (high-bit pixmap) */

    if (f == 0x80E1) {                                   /* GL_BGRA */
        if (ty == 0x8367) ty = 0x1401;                   /* UNSIGNED_INT_8_8_8_8_REV -> UNSIGNED_BYTE */
        if (i == 0x1908 || i == 0x8058) i = 0x80E1;      /* internal = BGRA_EXT */
    }
    unsigned char* conv = NULL;
    unsigned conv_type = ty;
    dx_unpack_saved st;
    int converted = dx_normalize_upload((unsigned)i, w, h, f, ty, p, &conv, &conv_type);
    if (converted) {
        dx_unpack_save(&st);
        dx_unpack_tight_begin(&st);
        RP(glTexImage2D, F_teximg)(t1d(t), l, i, w, h, b, f, conv_type, conv);
        dx_unpack_restore(&st);
        free(conv);
    } else {
        RP(glTexImage2D, F_teximg)(t1d(t), l, i, w, h, b, f, ty, p);
    }
    dx_tex_record_image2d(t, l, i, w, h, p);
    if (t == 0x84F5 && l == 0 && dx_emulated()) {
        RP(glTexParameteri, F_da)(0x0DE1, 0x2801, 0x2601);
        RP(glTexParameteri, F_da)(0x0DE1, 0x2802, 0x812F);
        RP(glTexParameteri, F_da)(0x0DE1, 0x2803, 0x812F);
    }
}


static int dx_rgb_subimage(unsigned t, int l, int xo, int yo, int w, int h, const void* p) {
    t = t1d(t);
    if (!dx_emulated() || t != 0x0DE1 || w <= 0 || h <= 0) return 0;

    int ifmt = 0;
    RP(glGetTexLevelParameteriv, F_gtlp)(t, l, 0x1003, &ifmt);
    if (ifmt != 0x1908 && ifmt != 0x8058) return 0; /* RGBA / RGBA8 */

    int alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0, pbo = 0;
    RP(glGetIntegerv, F_geti)(0x0CF5, &alignment);
    RP(glGetIntegerv, F_geti)(0x0CF2, &row_length);
    RP(glGetIntegerv, F_geti)(0x0CF3, &skip_rows);
    RP(glGetIntegerv, F_geti)(0x0CF4, &skip_pixels);
    RP(glGetIntegerv, F_geti)(0x88EF, &pbo);
    if ((!p && !pbo) || alignment <= 0 || row_length < 0 || skip_rows < 0 || skip_pixels < 0) return 0;

    size_t row_bytes, stride, skip, span, src_size, dst_size;
    if (__builtin_mul_overflow((size_t)(row_length ? row_length : w), 3u, &row_bytes) ||
        __builtin_add_overflow(row_bytes, (size_t)alignment - 1u, &stride) ||
        __builtin_mul_overflow(stride / (size_t)alignment, (size_t)alignment, &stride) ||
        __builtin_mul_overflow((size_t)skip_rows, stride, &skip) ||
        __builtin_mul_overflow((size_t)skip_pixels, 3u, &src_size) ||
        __builtin_add_overflow(skip, src_size, &skip) ||
        __builtin_mul_overflow((size_t)(h - 1), stride, &span) ||
        __builtin_mul_overflow((size_t)w, 3u, &src_size) ||
        __builtin_add_overflow(span, src_size, &span) ||
        __builtin_add_overflow(skip, span, &src_size) ||
        __builtin_mul_overflow((size_t)w, (size_t)h, &dst_size) ||
        __builtin_mul_overflow(dst_size, 4u, &dst_size)) return 0;

    const unsigned char* src = p;
    void* mapped = NULL;
    if (pbo) {
        uintptr_t offset = (uintptr_t)p;
        if (offset > LONG_MAX || src_size > (size_t)LONG_MAX - offset) return 0;
        mapped = RP(glMapBufferRange, F_mapr)(0x88EC, (long)offset, (long)src_size, 0x0001);
        if (!mapped) return 0;
        src = mapped;
    }

    unsigned char* rgba = malloc(dst_size);
    if (rgba) {
        src += skip;
        for (int y = 0; y < h; y++) {
            const unsigned char* row = src + (size_t)y * stride;
            unsigned char* out = rgba + (size_t)y * (size_t)w * 4u;
            for (int x = 0; x < w; x++) {
                out[4 * x] = row[3 * x]; out[4 * x + 1] = row[3 * x + 1];
                out[4 * x + 2] = row[3 * x + 2]; out[4 * x + 3] = 255;
            }
        }
    }
    if (mapped) RP(glUnmapBuffer, F_unmap)(0x88EC);
    if (!rgba) return 0;

    int unpack[7];
    cs_ps_begin(unpack);
    RP(glTexSubImage2D, F_teximg)(t, l, xo, yo, w, h, 0x1908, 0x1401, rgba);
    cs_ps_end(unpack);
    free(rgba);
    return 1;
}

GLC void glTexSubImage2D(unsigned t, int l, int xo, int yo, int w, int h, unsigned f, unsigned ty, const void* p) {
    if (shim_p_on()) { shim_p_texsub++; if (w > 0 && h > 0) shim_p_texsub_bytes += (unsigned long)w * (unsigned long)h * 4ul; }
    ml_texture("tsub2d", t, l, w, h, f);
    if (ml_on()) {
        static void (*mgi)(unsigned, int*);
        if (!mgi) mgi = (void (*)(unsigned, int*))dlsym(G_mali, "glGetIntegerv");
        int bid = 0;
        if (mgi && t == 0x0DE1) mgi(0x8069, &bid);
        fprintf(stderr, "[mem] tsub2d_id tex=%d %dx%d fmt=0x%x\n", bid, w, h, f);
        static int dump = -1;
        if (dump < 0) { const char* e = getenv("SHIM_TEXDUMP"); dump = e && e[0] == '1'; }
        if (dump && t == 0x0DE1 && w == 32 && h == 32 && f == 0x1908 && ty == 0x1401 && p) {
            char fn[160];
            snprintf(fn, sizeof fn, "/data/data/com.termux/files/home/texdump_%d.raw", bid);
            FILE* fp = fopen(fn, "wb");
            if (fp) { fwrite(p, 1, (size_t)w * (size_t)h * 4u, fp); fclose(fp); }
        }
    }
    if (ts_get_limit() > 0 && ts_n > 0 && f == 0x1908 && ty == 0x1401 && p) {
        typedef void (*TS_GI)(unsigned, int*);
        static TS_GI gi;
        if (!gi) gi = (TS_GI)dlsym(G_mali, "glGetIntegerv");
        int bound = 0;
        unsigned tt = (unsigned)t1d(t);
        if (gi) {
            if (tt == 0x0DE1) gi(0x8069, &bound);
            else if (tt == 0x806F) gi(0x806A, &bound);
            else if (tt == 0x8C1A) gi(0x8C1D, &bound);
        }
        int ri = bound ? ts_find((unsigned)bound) : -1;
        if (ri >= 0 && l == 0 && xo == 0 && yo == 0 && w == ts_tab[ri].ow && h == ts_tab[ri].oh) {
            int pbo = 0, rowlen = 0, skipr = 0, skipp = 0, align = 4;
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x88EF, &pbo);
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF2, &rowlen);
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF3, &skipr);
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF4, &skipp);
            RP(glGetIntegerv, void (*)(unsigned, int*))(0x0CF5, &align);
            if (!pbo && rowlen == 0 && skipr == 0 && skipp == 0 && (align == 1 || align == 2 || align == 4 || align == 8)) {
                int sw = ts_tab[ri].sw, sh = ts_tab[ri].sh;
                int fx = (w + sw - 1) / sw, fy = (h + sh - 1) / sh;
                size_t sstride = ((size_t)w * 4u + (size_t)align - 1u) / (size_t)align * (size_t)align;
                unsigned char* dst = (unsigned char*)calloc((size_t)sw * (size_t)sh, 4u);
                if (dst) {
                    const unsigned char* src = (const unsigned char*)p;
                    for (int y = 0; y < sh; y++) {
                        int y0 = y * fy, y1 = y0 + fy; if (y1 > h) y1 = h;
                        unsigned char* dr = dst + (size_t)y * (size_t)sw * 4u;
                        for (int x = 0; x < sw; x++) {
                            int x0 = x * fx, x1 = x0 + fx; if (x1 > w) x1 = w;
                            unsigned s0 = 0, s1 = 0, s2 = 0, s3 = 0, n = 0;
                            for (int yy = y0; yy < y1; yy++) {
                                const unsigned char* sr = src + (size_t)yy * sstride + (size_t)x0 * 4u;
                                for (int xx = x0; xx < x1; xx++) {
                                    s0 += sr[0]; s1 += sr[1]; s2 += sr[2]; s3 += sr[3];
                                    sr += 4; n++;
                                }
                            }
                            dr[0] = (unsigned char)(s0 / (unsigned)n);
                            dr[1] = (unsigned char)(s1 / (unsigned)n);
                            dr[2] = (unsigned char)(s2 / (unsigned)n);
                            dr[3] = (unsigned char)(s3 / (unsigned)n);
                            dr += 4;
                        }
                    }
                    dx_unpack_saved st;
                    dx_unpack_save(&st);
                    dx_unpack_tight_begin(&st);
                    RP(glTexSubImage2D, F_teximg)(tt, 0, 0, 0, sw, sh, f, ty, dst);
                    dx_unpack_restore(&st);
                    free(dst);
                    if (t == 0x0DE1) ad_dump(0x0DE1, l, xo, yo, 0, w, h, f);
                    return;
                }
            }
        }
    }
    if (f == 0x80E1 && ty == 0x8367) ty = 0x1401;
    int ifmt = 0;
    if (dx_ifmt_fixed_bits(0x8058)) {
        RP(glGetTexLevelParameteriv, void (*)(unsigned, int, unsigned, int*))(
            t1d(t), l, 0x1003, &ifmt);
    }
    unsigned char* conv = NULL;
    unsigned conv_type = ty;
    if (dx_normalize_upload((unsigned)ifmt, w, h, f, ty, p, &conv, &conv_type)) {
        dx_unpack_saved st;
        dx_unpack_save(&st);
        dx_unpack_tight_begin(&st);
        RP(glTexSubImage2D, F_teximg)(t1d(t), l, xo, yo, w, h, f, conv_type, conv);
        dx_unpack_restore(&st);
        free(conv);
    } else if (f != 0x1907 || ty != 0x1401 || !dx_rgb_subimage(t, l, xo, yo, w, h, p)) {
        RP(glTexSubImage2D, F_teximg)(t1d(t), l, xo, yo, w, h, f, ty, p);
    }
    if (t == 0x0DE1) ad_dump(0x0DE1, l, xo, yo, 0, w, h, f);
}
/* GL 4.3 texture/buffer invalidate hints. ES has no equivalent; they are
 * hints, so a no-op is legal. */
GLC void glInvalidateTexImage(unsigned texture, int level) {
    (void)texture; (void)level;
}
GLC void glInvalidateTexSubImage(unsigned texture, int level, int x, int y, int z,
                                 int w, int h, int d) {
    (void)texture; (void)level; (void)x; (void)y; (void)z; (void)w; (void)h; (void)d;
}
GLC void glInvalidateBufferData(unsigned buffer) { (void)buffer; }
GLC void glInvalidateBufferSubData(unsigned buffer, long offset, long length) {
    (void)buffer; (void)offset; (void)length;
}