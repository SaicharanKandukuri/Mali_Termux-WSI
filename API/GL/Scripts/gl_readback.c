/* gl_readback.c - desktop GL readback conversions and shader-based
 * depth/stencil readback for the ESP-less Mali backend.
 *
 * GLES3 rejects GL_DEPTH_COMPONENT/STENCIL_INDEX/DEPTH_STENCIL in
 * glReadPixels (probed on device: GL_INVALID_ENUM) and only supports the
 * implementation-defined color read format/type.  This module performs:
 *   - arbitrary desktop color format/type conversions (including integer)
 *     from the implementation-defined read;
 *   - depth readback by blitting the current read FBO's depth attachment into
 *     a temporary depth texture and sampling it in a fullscreen pass;
 *   - stencil readback with 8 stencil-test bit-plane passes;
 *   - depth-stencil packing (UNSIGNED_INT_24_8) and output PACK_* layout.
 */

static void (*gti_raw_readpixels)(int,int,int,int,unsigned,unsigned,void*);
#define GTI_RAW(name, type) ({ static type gti_fn; if (!gti_fn) gti_fn = (type)dlsym(G_mali, #name); gti_fn; })
static int gti_rdbg(void) { static int v = -1; if (v < 0) { const char* e = getenv("GLX_READDBG"); v = e && e[0] && e[0] != '0'; } return v; }

typedef struct {
    int align, rowlen, skiprows, skippix, pbo;
} gti_pack_state;

static void gti_pack_get(gti_pack_state* st) {
    GTI_RAW(glGetIntegerv, F_geti)(0x0D05, &st->align);
    GTI_RAW(glGetIntegerv, F_geti)(0x0D02, &st->rowlen);
    GTI_RAW(glGetIntegerv, F_geti)(0x0D03, &st->skiprows);
    GTI_RAW(glGetIntegerv, F_geti)(0x0D04, &st->skippix);
    GTI_RAW(glGetIntegerv, F_geti)(0x88ED, &st->pbo);
}
static void gti_pack_tight(gti_pack_state* st) {
    GTI_RAW(glGetIntegerv, F_geti)(0x0D05, &st->align);
    GTI_RAW(glGetIntegerv, F_geti)(0x0D02, &st->rowlen);
    GTI_RAW(glGetIntegerv, F_geti)(0x0D03, &st->skiprows);
    GTI_RAW(glGetIntegerv, F_geti)(0x0D04, &st->skippix);
    GTI_RAW(glGetIntegerv, F_geti)(0x88ED, &st->pbo);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D05, 1);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D02, 0);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D03, 0);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D04, 0);
    if (st->pbo) GTI_RAW(glBindBuffer, F_uiui)(0x88EB, 0);   /* PIXEL_PACK_BUFFER */
}
static void gti_pack_restore(gti_pack_state* st) {
    GTI_RAW(glPixelStorei, F_pstore)(0x0D05, st->align);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D02, st->rowlen);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D03, st->skiprows);
    GTI_RAW(glPixelStorei, F_pstore)(0x0D04, st->skippix);
    if (st->pbo) GTI_RAW(glBindBuffer, F_uiui)(0x88EB, (unsigned)st->pbo);
}

/* Raw driver read with tight pack state (no conversion, no recursion). */
static void gti_raw_read(int x, int y, int w, int h, unsigned fmt, unsigned type, void* dst) {
    gti_pack_state st;
    gti_pack_tight(&st);
    if (gti_raw_readpixels) gti_raw_readpixels(x, y, w, h, fmt, type, dst);
    else GTI_RAW(glReadPixels, F_rdpx)(x, y, w, h, fmt, type, dst);
    gti_pack_restore(&st);
}

static int gti_fmt_info(unsigned fmt, int* comps, int* is_int, int map[4]) {
    *is_int = 0;
    switch (fmt) {
    case 0x1903: *comps = 1; map[0] = 0; return 1;                    /* RED */
    case 0x8227: *comps = 2; map[0] = 0; map[1] = 1; return 1;        /* RG */
    case 0x1907: *comps = 3; map[0] = 0; map[1] = 1; map[2] = 2; return 1;
    case 0x80E0: *comps = 3; map[0] = 2; map[1] = 1; map[2] = 0; return 1; /* BGR */
    case 0x1908: *comps = 4; map[0] = 0; map[1] = 1; map[2] = 2; map[3] = 3; return 1;
    case 0x80E1: *comps = 4; map[0] = 2; map[1] = 1; map[2] = 0; map[3] = 3; return 1;
    case 0x8D94: *comps = 1; *is_int = 1; map[0] = 0; return 1;       /* RED_INTEGER */
    case 0x8D96: *comps = 2; *is_int = 1; map[0] = 0; map[1] = 1; return 1;
    case 0x8D98: *comps = 3; *is_int = 1; map[0] = 0; map[1] = 1; map[2] = 2; return 1;
    case 0x8D9A: *comps = 3; *is_int = 1; map[0] = 2; map[1] = 1; map[2] = 0; return 1;
    case 0x8D99: *comps = 4; *is_int = 1; map[0] = 0; map[1] = 1; map[2] = 2; map[3] = 3; return 1;
    case 0x8D9B: *comps = 4; *is_int = 1; map[0] = 2; map[1] = 1; map[2] = 0; map[3] = 3; return 1;
    }
    return 0;
}
/* kind: 0 float, 1 half, 2 signed int, 3 unsigned int */
static int gti_type_info(unsigned type, int* bytes, int* kind) {
    switch (type) {
    case 0x1406: *bytes = 4; *kind = 0; return 1;       /* FLOAT */
    case 0x140B: *bytes = 2; *kind = 1; return 1;       /* HALF_FLOAT */
    case 0x1400: *bytes = 1; *kind = 2; return 1;       /* BYTE */
    case 0x1402: *bytes = 2; *kind = 2; return 1;       /* SHORT */
    case 0x1404: *bytes = 4; *kind = 2; return 1;       /* INT */
    case 0x1401: *bytes = 1; *kind = 3; return 1;       /* UNSIGNED_BYTE */
    case 0x1403: *bytes = 2; *kind = 3; return 1;       /* UNSIGNED_SHORT */
    case 0x1405: *bytes = 4; *kind = 3; return 1;       /* UNSIGNED_INT */
    }
    return 0;
}
static double gti_num_get(const unsigned char* p, int bytes, int kind, int normalize) {
    switch (kind) {
    case 0: { float f; memcpy(&f, p, 4); return (double)f; }
    case 1: { unsigned short h; memcpy(&h, p, 2); return (double)gti_h2f(h); }
    case 2: {
        double v;
        if (bytes == 1) { signed char x = (signed char)p[0]; v = (double)x; }
        else if (bytes == 2) { short x; memcpy(&x, p, 2); v = (double)x; }
        else { int x; memcpy(&x, p, 4); v = (double)x; }
        if (normalize) {
            double m = bytes == 1 ? 127.0 : bytes == 2 ? 32767.0 : 2147483647.0;
            v /= m;
        }
        return v;
    }
    case 3: {
        double v;
        if (bytes == 1) v = (double)p[0];
        else if (bytes == 2) { unsigned short x; memcpy(&x, p, 2); v = (double)x; }
        else { unsigned int x; memcpy(&x, p, 4); v = (double)x; }
        if (normalize) {
            double m = bytes == 1 ? 255.0 : bytes == 2 ? 65535.0 : 4294967295.0;
            v /= m;
        }
        return v;
    }
    }
    return 0.0;
}
static void gti_float_to_half(float x, unsigned short* h) {
    if (x != x) { *h = 0x7e00; return; }
    if (x > 65504.0f) { *h = 0x7bff; return; }
    if (x < -65504.0f) { *h = 0xfbff; return; }
    unsigned sign = x < 0 ? 0x8000u : 0;
    float m = x < 0 ? -x : x;
    if (m < 6.103515625e-5f) *h = (unsigned short)(sign | (unsigned)(m * 16777216.0f));
    else {
        int e = 0;
        frexpf(m, &e);
        e += 14;
        int mant = (int)((m / ldexpf(1.0f, e - 15)) - 1024.0f + 0.5f);
        *h = (unsigned short)(sign | ((e + 15) << 10) | (mant & 1023));
    }
}
static void gti_num_put(unsigned char* p, int bytes, int kind, int is_int_dst,
                        double v, int src_is_int) {
    if (kind == 0) { float f = (float)v; memcpy(p, &f, 4); return; }
    if (kind == 1) { unsigned short h; gti_float_to_half((float)v, &h); memcpy(p, &h, 2); return; }
    if (is_int_dst && src_is_int) {
        double minv, maxv;
        if (kind == 2) {
            minv = bytes == 1 ? -128.0 : bytes == 2 ? -32768.0 : -2147483648.0;
            maxv = bytes == 1 ? 127.0 : bytes == 2 ? 32767.0 : 2147483647.0;
        } else {
            minv = 0.0;
            maxv = bytes == 1 ? 255.0 : bytes == 2 ? 65535.0 : 4294967295.0;
        }
        if (v < minv) v = minv;
        if (v > maxv) v = maxv;
        double r = v < 0 ? ceil(v - 0.5) : floor(v + 0.5);
        if (kind == 2) {
            if (bytes == 1) { signed char x = (signed char)(int)r; p[0] = (unsigned char)x; }
            else if (bytes == 2) { short x = (short)(int)r; memcpy(p, &x, 2); }
            else { int x = (int)r; memcpy(p, &x, 4); }
        } else {
            if (bytes == 1) p[0] = (unsigned char)(unsigned)r;
            else if (bytes == 2) { unsigned short x = (unsigned short)(unsigned)r; memcpy(p, &x, 2); }
            else { unsigned int x = (unsigned int)r; memcpy(p, &x, 4); }
        }
        return;
    }
    if (kind == 2) {                                     /* signed fixed-point */
        if (v < -1.0) v = -1.0;
        if (v > 1.0) v = 1.0;
        double maxv = bytes == 1 ? 127.0 : bytes == 2 ? 32767.0 : 2147483647.0;
        double r = v * maxv;
        long long ir = (long long)(r >= 0 ? r + 0.5 : r - 0.5);
        if (bytes == 1) { signed char x = (signed char)ir; p[0] = (unsigned char)x; }
        else if (bytes == 2) { short x = (short)ir; memcpy(p, &x, 2); }
        else { int x = (int)ir; memcpy(p, &x, 4); }
    } else {                                             /* unsigned fixed-point */
        if (v < 0.0) v = 0.0;
        if (v > 1.0) v = 1.0;
        double maxv = bytes == 1 ? 255.0 : bytes == 2 ? 65535.0 : 4294967295.0;
        double r = v * maxv + 0.5;
        if (r > maxv) r = maxv;
        unsigned long long ur = (unsigned long long)r;
        if (bytes == 1) p[0] = (unsigned char)ur;
        else if (bytes == 2) { unsigned short x = (unsigned short)ur; memcpy(p, &x, 2); }
        else { unsigned int x = (unsigned int)ur; memcpy(p, &x, 4); }
    }
}

/* Scatter a tightly packed output image to the app's PACK_* layout/PBO. */
static int gti_store_pixels(const unsigned char* tight, int w, int h,
                            size_t out_pix, void* px) {
    if (!px && !w) return 0;
    gti_pack_state st;
    gti_pack_get(&st);
    int align = st.align > 0 ? st.align : 4;
    int rowlen = st.rowlen > 0 ? st.rowlen : w;
    int skiprows = st.skiprows > 0 ? st.skiprows : 0;
    int skippix = st.skippix > 0 ? st.skippix : 0;
    size_t row_bytes, stride, skip, span, total;
    if (__builtin_mul_overflow((size_t)rowlen, out_pix, &row_bytes) ||
        __builtin_add_overflow(row_bytes, (size_t)align - 1u, &stride) ||
        __builtin_mul_overflow(stride / (size_t)align, (size_t)align, &stride) ||
        __builtin_mul_overflow((size_t)skiprows, stride, &skip) ||
        __builtin_mul_overflow((size_t)skippix, out_pix, &span) ||
        __builtin_add_overflow(skip, span, &skip) ||
        __builtin_mul_overflow((size_t)(h - 1), stride, &span) ||
        __builtin_mul_overflow((size_t)w, out_pix, &row_bytes) ||
        __builtin_add_overflow(span, row_bytes, &span) ||
        __builtin_add_overflow(skip, span, &total)) return 0;
    size_t tight_row = (size_t)w * out_pix;
    if (st.pbo) {
        uintptr_t off = (uintptr_t)px;
        if (off > (uintptr_t)LONG_MAX || total > (size_t)LONG_MAX - off) return 0;
        unsigned char* m = GTI_RAW(glMapBufferRange, F_mapr)(0x88EB, (long)off, (long)total, 0x0002);
        if (!m) return 0;
        for (int y = 0; y < h; y++)
            memcpy(m + skip + (size_t)y * stride, tight + (size_t)y * tight_row, tight_row);
        GTI_RAW(glUnmapBuffer, F_unmap)(0x88EB);
    } else {
        unsigned char* d = (unsigned char*)px;
        if (!d) return 0;
        for (int y = 0; y < h; y++)
            memcpy(d + skip + (size_t)y * stride, tight + (size_t)y * tight_row, tight_row);
    }
    return 1;
}

/* Convert the current read framebuffer's color buffer to desktop fmt/type. */
static int gti_read_color_impl(int x, int y, int w, int h, unsigned fmt, unsigned type, void* px) {
    int icomps = 0, dst_comps = 0, dst_int = 0, imap[4] = {0}, dmap[4] = {0};
    int dbytes = 0, dkind = 0;
    if (!w || !h || !gti_fmt_info(fmt, &dst_comps, &dst_int, dmap)) return 0;
    if (!gti_type_info(type, &dbytes, &dkind)) return 0;
    int rf = 0, rt = 0;
    GTI_RAW(glGetIntegerv, F_geti)(0x8B9B, &rf);
    GTI_RAW(glGetIntegerv, F_geti)(0x8B9A, &rt);
    if (!rf) rf = 0x1908;
    if (!rt) rt = 0x1401;
    int src_int = 0, src_map[4] = {0};
    if (!gti_fmt_info((unsigned)rf, &icomps, &src_int, src_map)) {
        /* Implementation format may already be non-desktop token; fall back RGBA. */
        rf = 0x1908; icomps = 4; src_int = 0; src_map[0]=0; src_map[1]=1; src_map[2]=2; src_map[3]=3;
    }
    int sbytes = 0, skind = 0;
    if (!gti_type_info((unsigned)rt, &sbytes, &skind)) return 0;
    size_t np = (size_t)w * (size_t)h;
    if (!np || np > (1u << 27)) return 0;
    size_t raw_pix = (size_t)icomps * (size_t)sbytes;
    unsigned char* raw = malloc(np * raw_pix);
    if (!raw) return 0;
    gti_raw_read(x, y, w, h, (unsigned)rf, (unsigned)rt, raw);
    size_t out_pix = (size_t)dst_comps * (size_t)dbytes;
    unsigned char* tight = malloc(np * out_pix);
    if (!tight) { free(raw); return 0; }
    int src_is_int = src_int;
    for (size_t i = 0; i < np; i++) {
        double v[4] = {0.0, 0.0, 0.0, 1.0};
        const unsigned char* sp = raw + i * raw_pix;
        for (int c = 0; c < icomps && c < 4; c++) {
            int cc = src_map[c];
            double n = gti_num_get(sp + (size_t)c * (size_t)sbytes, sbytes, skind, !src_is_int);
            if (src_is_int && cc == 3) { /* alpha from integer buffer */ }
            v[cc] = n;
        }
        unsigned char* dp = tight + i * out_pix;
        for (int c = 0; c < dst_comps; c++) {
            double val = v[dmap[c]];
            gti_num_put(dp + (size_t)c * (size_t)dbytes, dbytes, dkind, dst_int, val, src_is_int);
        }
    }
    int ok = gti_store_pixels(tight, w, h, out_pix, px);
    free(tight);
    free(raw);
    return ok;
}

/* Read into internal tightly-packed storage, independent of app PACK state/PBO. */
static int gti_read_color_internal(int x, int y, int w, int h, unsigned fmt, unsigned type, void* px) {
    gti_pack_state st;
    gti_pack_tight(&st);
    int ok = gti_read_color_impl(x, y, w, h, fmt, type, px);
    gti_pack_restore(&st);
    return ok;
}

/* ---------------- temporary-GL state around shader depth readback ---------------- */
typedef struct {
    int readfb, drawfb, prog, active, tex0, samp0, vao, viewport[4];
    int scissor, blend, depthtest, stenciltest, cull, discard;
    int dfunc, dmask, color_mask[4];
    int sfunc[2], sref[2], smask[2], swmask[2], sfail[2], sdepthfail[2], sdpp[2];
    float clear_color[4];
} gti_glstate;
typedef void (*G_fbv)(unsigned, int*);
typedef void (*G_fgv)(unsigned, float*);
typedef void (*G_gbv)(unsigned, unsigned char*);
typedef void (*G_ui)(unsigned);
typedef void (*G_uiui)(unsigned, unsigned);
typedef void (*G_colmask)(unsigned char,unsigned char,unsigned char,unsigned char);
typedef void (*G_b1)(unsigned char);
typedef void (*G_c4)(float,float,float,float);
typedef void (*G_i4)(int,int,int,int);
typedef void (*G_sfs)(unsigned,unsigned,int,unsigned);
typedef void (*G_sms)(unsigned,unsigned);
typedef void (*G_sos)(unsigned,unsigned,unsigned,unsigned);
typedef void (*G_ui2)(unsigned,unsigned);
typedef void (*G_bit)(unsigned,unsigned,unsigned,unsigned,int);
typedef void (*G_ts2)(unsigned,int,unsigned,int,int);
typedef void (*G_bfb)(unsigned,unsigned,unsigned,unsigned);
typedef void (*G_ui_cp)(unsigned,const unsigned*);
typedef void (*G_glb)(int,int,int,int,int,int,int,int,unsigned,unsigned);
typedef void (*G_rb)(unsigned);
typedef void (*G_tp)(unsigned,unsigned,int);
typedef void (*G_fbt2)(unsigned,unsigned,unsigned,unsigned,int);
typedef void (*G_gtlp)(unsigned,int,unsigned,int*);
typedef void (*G_fap)(unsigned,unsigned,unsigned,int*);
typedef unsigned (*G_cfbs)(unsigned);
typedef unsigned char (*G_ise)(unsigned);
typedef unsigned (*G_ge)(void);
typedef int (*G_gul)(unsigned, const char*);
typedef void (*G_u1i)(int, int);
typedef void (*G_u2i)(int, int, int);
typedef void (*G_da)(unsigned, int, int);
typedef void (*G_rbp)(unsigned, unsigned, int*);
typedef void (*G_bdata)(unsigned, long, const void*, unsigned);
typedef unsigned (*G_cp)(void);

static void gti_raw_bind_fb(unsigned target, unsigned fb) {
    static void (*f)(unsigned, unsigned);
    if (!f) f = (void (*)(unsigned, unsigned))dlsym(G_mali, "glBindFramebuffer");
    if (f) f(target, fb);
}

static void gti_glstate_save(gti_glstate* st) {
    GTI_RAW(glGetIntegerv, F_geti)(0x8CAA, &st->readfb);
    GTI_RAW(glGetIntegerv, F_geti)(0x8CA6, &st->drawfb);
    GTI_RAW(glGetIntegerv, F_geti)(0x8B8D, &st->prog);
    GTI_RAW(glGetIntegerv, F_geti)(0x84E0, &st->active);
    GTI_RAW(glGetIntegerv, F_geti)(0x85B5, &st->vao);
    GTI_RAW(glGetIntegerv, F_geti)(0x0BA2, st->viewport); /* GL_VIEWPORT -> 4 ints */
    st->scissor = GTI_RAW(glIsEnabled, G_ise)(0x0C11);
    st->blend = GTI_RAW(glIsEnabled, G_ise)(0x0BE2);
    st->depthtest = GTI_RAW(glIsEnabled, G_ise)(0x0B71);
    st->stenciltest = GTI_RAW(glIsEnabled, G_ise)(0x0B90);
    st->cull = GTI_RAW(glIsEnabled, G_ise)(0x0B44);
    st->discard = GTI_RAW(glIsEnabled, G_ise)(0x8C89);
    GTI_RAW(glGetIntegerv, F_geti)(0x0B74, &st->dfunc);
    int dm = 0; GTI_RAW(glGetIntegerv, F_geti)(0x0B72, &dm); st->dmask = dm;
    unsigned char cmb[4] = {1,1,1,1};
    GTI_RAW(glGetBooleanv, G_gbv)(0x0C23, cmb);
    for (int i = 0; i < 4; i++) st->color_mask[i] = cmb[i];
    GTI_RAW(glGetFloatv, G_fgv)(0x0C22, st->clear_color);
    static const unsigned pn[2][7] = {
        {0x0B92,0x0B97,0x0B93,0x0B98,0x0B94,0x0B95,0x0B96},
        {0x8800,0x8CA3,0x8CA4,0x8CA5,0x8801,0x8802,0x8803}
    };
    for (int f = 0; f < 2; f++) {
        int v[7] = {0};
        for (int i = 0; i < 7; i++) GTI_RAW(glGetIntegerv, F_geti)(pn[f][i], &v[i]);
        st->sfunc[f] = v[0]; st->sref[f] = v[1]; st->smask[f] = v[2];
        st->swmask[f] = v[3]; st->sfail[f] = v[4]; st->sdepthfail[f] = v[5]; st->sdpp[f] = v[6];
    }
    /* active texture unit 0 bindings */
    GTI_RAW(glActiveTexture, G_ui)(0x84C0);
    GTI_RAW(glGetIntegerv, F_geti)(0x8069, &st->tex0);
    GTI_RAW(glGetIntegerv, F_geti)(0x8919, &st->samp0);
}
static void gti_glstate_restore(const gti_glstate* st) {
    if (gti_rdbg()) fprintf(stderr, "[rd] r1 color/depth\n");
    GTI_RAW(glColorMask, G_colmask)(st->color_mask[0], st->color_mask[1], st->color_mask[2], st->color_mask[3]);
    GTI_RAW(glDepthMask, G_b1)((unsigned char)st->dmask);
    GTI_RAW(glDepthFunc, G_ui)((unsigned)st->dfunc);
    if (gti_rdbg()) fprintf(stderr, "[rd] r2 stencil\n");
    static const unsigned fnt[2] = {0x0404, 0x0405}; /* FRONT, BACK */
    for (int f = 0; f < 2; f++) {
        GTI_RAW(glStencilMaskSeparate, G_sms)(fnt[f], (unsigned)st->swmask[f]);
        GTI_RAW(glStencilFuncSeparate, G_sfs)(fnt[f], (unsigned)st->sfunc[f], st->sref[f], (unsigned)st->smask[f]);
        GTI_RAW(glStencilOpSeparate, G_sos)(fnt[f], (unsigned)st->sfail[f], (unsigned)st->sdepthfail[f], (unsigned)st->sdpp[f]);
    }
    if (gti_rdbg()) fprintf(stderr, "[rd] r3 clear/enables\n");
    GTI_RAW(glClearColor, G_c4)(st->clear_color[0], st->clear_color[1], st->clear_color[2], st->clear_color[3]);
    if (st->scissor) GTI_RAW(glEnable, G_ui)(0x0C11); else GTI_RAW(glDisable, G_ui)(0x0C11);
    if (st->blend) GTI_RAW(glEnable, G_ui)(0x0BE2); else GTI_RAW(glDisable, G_ui)(0x0BE2);
    if (st->depthtest) GTI_RAW(glEnable, G_ui)(0x0B71); else GTI_RAW(glDisable, G_ui)(0x0B71);
    if (st->stenciltest) GTI_RAW(glEnable, G_ui)(0x0B90); else GTI_RAW(glDisable, G_ui)(0x0B90);
    if (st->cull) GTI_RAW(glEnable, G_ui)(0x0B44); else GTI_RAW(glDisable, G_ui)(0x0B44);
    if (st->discard) GTI_RAW(glEnable, G_ui)(0x8C89); else GTI_RAW(glDisable, G_ui)(0x8C89);
    if (gti_rdbg()) fprintf(stderr, "[rd] r4 program/texture/vao/fbo\n");
    GTI_RAW(glUseProgram, G_ui)((unsigned)st->prog);
    GTI_RAW(glActiveTexture, G_ui)(0x84C0);
    GTI_RAW(glBindTexture, G_ui2)(0x0DE1, (unsigned)st->tex0);
    GTI_RAW(glBindSampler, G_ui2)(0, (unsigned)st->samp0);
    GTI_RAW(glActiveTexture, G_ui)((unsigned)st->active);
    GTI_RAW(glBindVertexArray, G_ui)((unsigned)st->vao);
    if (gti_rdbg()) fprintf(stderr, "[rd] r5 viewport/fbo\n");
    GTI_RAW(glViewport, G_i4)(st->viewport[0], st->viewport[1], st->viewport[2], st->viewport[3]);
    gti_raw_bind_fb(0x8CA8, (unsigned)st->readfb);
    gti_raw_bind_fb(0x8CA9, (unsigned)st->drawfb);
    if (gti_rdbg()) { int rfb=0,dfb=0; GTI_RAW(glGetIntegerv,F_geti)(0x8CAA,&rfb); GTI_RAW(glGetIntegerv,F_geti)(0x8CA6,&dfb); fprintf(stderr, "[rd] r6 end cur r=%d d=%d\n", rfb, dfb); }
}

static unsigned gti_compile_prog(const char* fs_src) {
    static const char* vs_src =
        "#version 300 es\n"
        "precision highp float;\n"
        "layout(location=0) in vec2 p;\n"
        "void main(){ gl_Position=vec4(p,0.0,1.0); }\n";
    typedef unsigned (*F_cs)(unsigned);
    typedef void (*F_src)(unsigned,int,const char* const*,const int*);
    typedef void (*F_ui)(unsigned);
    typedef void (*F_uui)(unsigned,unsigned);
    typedef void (*F_giv)(unsigned,unsigned,int*);
    typedef void (*F_del)(unsigned);
    F_cs cs = GTI_RAW(glCreateShader, F_cs);
    F_src src = GTI_RAW(glShaderSource, F_src);
    F_ui comp = GTI_RAW(glCompileShader, F_ui);
    F_giv giv = GTI_RAW(glGetShaderiv, F_giv);
    F_uui attach = GTI_RAW(glAttachShader, F_uui);
    F_ui link = GTI_RAW(glLinkProgram, F_ui);
    F_del delsh = GTI_RAW(glDeleteShader, F_del);
    if (!cs || !src || !comp || !giv || !attach || !link || !delsh) return 0;
    unsigned v = cs(0x8B31), f = cs(0x8B30);
    if (!v || !f) return 0;
    const char* s1 = vs_src; const char* s2 = fs_src;
    src(v, 1, &s1, NULL); comp(v);
    src(f, 1, &s2, NULL); comp(f);
    int okv = 0, okf = 0;
    giv(v, 0x8B81, &okv); giv(f, 0x8B81, &okf);
    unsigned prog = 0;
    if (okv && okf) {
        prog = GTI_RAW(glCreateProgram, G_cp)();
        if (prog) {
            attach(prog, v); attach(prog, f); link(prog);
            int ok = 0; GTI_RAW(glGetProgramiv, F_giv)(prog, 0x8B82, &ok);
            if (!ok) { GTI_RAW(glDeleteProgram, F_del)(prog); prog = 0; }
        }
    }
    delsh(v); delsh(f);
    return prog;
}

typedef struct {
    unsigned fbo, out_fbo, ds_fbo, out_tex, ds_tex, color_tex, vao, vbo;
    unsigned prog_depth, prog_white;
    unsigned ds_att;
    int cw, ch;
} gti_depth_ctx;

/* Allocate textures/FBOs for w x h readback. */
static int gti_depth_setup(gti_depth_ctx* c, int w, int h, unsigned ds_internal, int need_color) {
    memset(c, 0, sizeof *c);
    c->cw = w; c->ch = h;
    typedef void (*F_gt)(int,unsigned*); typedef void (*F_dt)(int,const unsigned*);
    typedef void (*F_bt)(unsigned,unsigned); typedef void (*F_tp)(unsigned,unsigned,int);
    typedef void (*F_ts2)(unsigned,int,unsigned,int,int);
    F_gt gt = GTI_RAW(glGenTextures, F_gt); F_dt dt = GTI_RAW(glDeleteTextures, F_dt);
    F_bt bt = GTI_RAW(glBindTexture, F_bt); F_tp tp = GTI_RAW(glTexParameteri, F_tp);
    F_ts2 ts2 = GTI_RAW(glTexStorage2D, G_ts2);
    if (!gt || !dt || !bt || !tp || !ts2) return 0;
    /* RGBA8 is the portable renderable target.  Depth is encoded as 24-bit
     * RGB bytes in the shader so no float render target is needed. */
    gt(1, &c->out_tex); bt(0x0DE1, c->out_tex);
    ts2(0x0DE1, 1, 0x8058, w, h);
    tp(0x0DE1, 0x2801, 0x2600); tp(0x0DE1, 0x2800, 0x2600);
    tp(0x0DE1, 0x2802, 0x812F); tp(0x0DE1, 0x2803, 0x812F);
    gt(1, &c->color_tex); bt(0x0DE1, c->color_tex);
    ts2(0x0DE1, 1, 0x8058, w, h); /* RGBA8 for stencil bit results */
    tp(0x0DE1, 0x2801, 0x2600); tp(0x0DE1, 0x2800, 0x2600);
    gt(1, &c->ds_tex); bt(0x0DE1, c->ds_tex);
    ts2(0x0DE1, 1, ds_internal, w, h);
    tp(0x0DE1, 0x2801, 0x2600); tp(0x0DE1, 0x2800, 0x2600);
    tp(0x0DE1, 0x2802, 0x812F); tp(0x0DE1, 0x2803, 0x812F);
    typedef void (*F_gf)(int,unsigned*); typedef void (*F_df)(int,const unsigned*);
    typedef void (*F_fbt)(unsigned,unsigned,unsigned,unsigned,int);
    typedef unsigned (*F_cfbs)(unsigned);
    F_gf gf = GTI_RAW(glGenFramebuffers, F_gf); F_df df = GTI_RAW(glDeleteFramebuffers, F_df);
    F_fbt fbt = GTI_RAW(glFramebufferTexture2D, F_fbtex);
    F_cfbs cfbs = GTI_RAW(glCheckFramebufferStatus, F_cfbs);
    if (!gf || !df || !fbt || !cfbs) return 0;
    gf(1, &c->out_fbo); gti_raw_bind_fb(0x8CA9, c->out_fbo);
    fbt(0x8CA9, 0x8CE0, 0x0DE1, c->out_tex, 0);
    if (cfbs(0x8CA9) != 0x8CD5) return 0;
    gf(1, &c->ds_fbo); gti_raw_bind_fb(0x8CA9, c->ds_fbo);
    unsigned ds_att = (ds_internal == 0x88F0 || ds_internal == 0x8CAD) ? 0x821A :
                      (ds_internal == 0x8D48) ? 0x8D20 : 0x8D00;
    c->ds_att = ds_att;
    fbt(0x8CA9, ds_att, 0x0DE1, c->ds_tex, 0);
    if (need_color) fbt(0x8CA9, 0x8CE0, 0x0DE1, c->color_tex, 0);
    if (cfbs(0x8CA9) != 0x8CD5) return 0;
    /* Quad VAO/VBO */
    typedef void (*F_gva)(int,unsigned*); typedef void (*F_bva)(unsigned);
    typedef void (*F_gb)(int,unsigned*); typedef void (*F_bb)(unsigned,unsigned);
    F_gva gva = GTI_RAW(glGenVertexArrays, F_gva); F_bva bva = GTI_RAW(glBindVertexArray, F_bva);
    F_gb gb = GTI_RAW(glGenBuffers, F_gb); F_bb bb = GTI_RAW(glBindBuffer, F_bb);
    if (!gva || !bva || !gb || !bb) return 0;
    static const float verts[8] = { -1,-1, 1,-1, -1,1, 1,1 };
    gva(1, &c->vao); bva(c->vao);
    gb(1, &c->vbo); bb(0x8892, c->vbo);
    GTI_RAW(glBufferData, G_bdata)(0x8892, (long)sizeof verts, verts, 0x88E0);
    GTI_RAW(glEnableVertexAttribArray, G_ui)(0);
    typedef void (*F_vap)(unsigned,int,unsigned,unsigned char,int,const void*);
    GTI_RAW(glVertexAttribPointer, F_vap)(0, 2, 0x1406, 0, 0, NULL);
    /* Programs */
    static const char* dfsrc =
        "#version 300 es\n"
        "precision highp float;\n"
        "precision highp sampler2D;\n"
        "uniform sampler2D u_tex;\n"
        "uniform ivec2 u_off;\n"
        "uniform int u_lod;\n"
        "out vec4 o;\n"
        "void main(){\n"
        "  float z=clamp(texelFetch(u_tex,ivec2(gl_FragCoord.xy)+u_off,u_lod).r,0.0,1.0);\n"
        "  float v=floor(z*16777215.0+0.5);\n"
        "  float r=floor(v/65536.0);\n"
        "  float g=floor(mod(v,65536.0)/256.0);\n"
        "  float b=mod(v,256.0);\n"
        "  o=vec4(r/255.0,g/255.0,b/255.0,1.0);\n"
        "}\n";
    static const char* wfsrc =
        "#version 300 es\n"
        "precision highp float;\n"
        "out vec4 o;\n"
        "void main(){ o=vec4(1.0); }\n";
    c->prog_depth = gti_compile_prog(dfsrc);
    c->prog_white = gti_compile_prog(wfsrc);
    return 1;
}
static void gti_depth_teardown(gti_depth_ctx* c) {
    typedef void (*F_dt)(int,const unsigned*); typedef void (*F_df)(int,const unsigned*);
    typedef void (*F_dv)(int,const unsigned*); typedef void (*F_dp)(unsigned);
    typedef void (*F_db)(int,const unsigned*);
    if (gti_rdbg()) fprintf(stderr, "[rd] td begin\n");
    { typedef void (*G_fin)(void); GTI_RAW(glFinish, G_fin)(); }
    if (c->prog_depth) { GTI_RAW(glDeleteProgram, F_dp)(c->prog_depth); c->prog_depth = 0; }
    if (c->prog_white) { GTI_RAW(glDeleteProgram, F_dp)(c->prog_white); c->prog_white = 0; }
    if (c->vao) { GTI_RAW(glDeleteVertexArrays, F_dv)(1, &c->vao); c->vao = 0; }
    if (c->vbo) { GTI_RAW(glDeleteBuffers, F_db)(1, &c->vbo); c->vbo = 0; }
    if (c->fbo) GTI_RAW(glDeleteFramebuffers, F_df)(1, &c->fbo);
    if (c->ds_fbo) GTI_RAW(glDeleteFramebuffers, F_df)(1, &c->ds_fbo);
    if (c->out_fbo) GTI_RAW(glDeleteFramebuffers, F_df)(1, &c->out_fbo);
    if (c->out_tex) GTI_RAW(glDeleteTextures, F_dt)(1, &c->out_tex);
    if (c->ds_tex) GTI_RAW(glDeleteTextures, F_dt)(1, &c->ds_tex);
    if (c->color_tex) GTI_RAW(glDeleteTextures, F_dt)(1, &c->color_tex);
}

/* Query source depth/stencil attachment description. returns internal format
 * and attachment enums/bitmask; 0 if neither present. */
static unsigned gti_src_ds_format(int* has_depth, int* has_stencil, unsigned* blit_att,
                                   unsigned* out_tex, int* out_level) {
    typedef void (*F_fap)(unsigned,unsigned,unsigned,int*);
    F_fap fap = GTI_RAW(glGetFramebufferAttachmentParameteriv, G_fap);
    if (!fap) return 0;
    *has_depth = *has_stencil = 0; *blit_att = 0;
    if (out_tex) *out_tex = 0;
    if (out_level) *out_level = 0;
    int ds_type = 0, ds_name = 0;
    fap(0x8CA8, 0x821A, 0x8CD0, &ds_type);
    int d_type = 0, s_type = 0;
    if (ds_type) { *has_depth = 1; *has_stencil = 1; }
    else {
        fap(0x8CA8, 0x8D00, 0x8CD0, &d_type);
        fap(0x8CA8, 0x8D20, 0x8CD0, &s_type);
        if (d_type) *has_depth = 1;
        if (s_type) *has_stencil = 1;
    }
    if (!*has_depth && !*has_stencil) return 0;
    unsigned fmt = 0;
    unsigned att = ds_type ? 0x821A : (d_type ? 0x8D00 : 0x8D20);
    *blit_att = att;
    int type = 0, name = 0;
    fap(0x8CA8, att, 0x8CD0, &type);
    fap(0x8CA8, att, 0x8CD1, &name);
    if (type == 0x1702 && name) {                    /* GL_TEXTURE */
        int level = 0;
        fap(0x8CA8, att, 0x8CD2, &level);            /* TEXTURE_LEVEL */
        if (out_tex) *out_tex = (unsigned)name;
        if (out_level) *out_level = level;
        int old = 0;
        gti_glstate* dummy = NULL; (void)dummy;
        /* Save/restore texture binding for unit 0 (caller already has state). */
        GTI_RAW(glGetIntegerv, F_geti)(0x8069, &old);
        GTI_RAW(glBindTexture, F_uiui)(0x0DE1, (unsigned)name);
        GTI_RAW(glGetTexLevelParameteriv, G_gtlp)(0x0DE1, level, 0x1003, (int*)&fmt);
        GTI_RAW(glBindTexture, F_uiui)(0x0DE1, (unsigned)old);
    } else if (type == 0x8D41 && name) {             /* GL_RENDERBUFFER */
        int old = 0;
        GTI_RAW(glGetIntegerv, F_geti)(0x8CA7, &old);     /* RENDERBUFFER_BINDING */
        GTI_RAW(glBindRenderbuffer, F_uiui)(0x8D41, (unsigned)name);
        GTI_RAW(glGetRenderbufferParameteriv, G_rbp)(0x8D41, 0x8CAB, (int*)&fmt);
        GTI_RAW(glBindRenderbuffer, F_uiui)(0x8D41, (unsigned)old);
    } else if (type == 0x8216) {                     /* FRAMEBUFFER_DEFAULT */
        int ds = 24, ss = 8;
        fap(0x8CA8, att, 0x8216, &ds);
        fap(0x8CA8, att, 0x8217, &ss);
        fmt = (ds && ss) ? 0x88F0 : (ds ? 0x81A6 : 0x8D48);
        if (ds && ss && ds == 16) fmt = 0x88F0;      /* no ES depth16-stencil8 renderable token; use D24S8 */
    }
    if (!fmt) fmt = (*has_depth && *has_stencil) ? 0x88F0 : (*has_depth ? 0x81A6 : 0x8D48);
    /* Normalize unsupported/desktop tokens to ES renderable ones. */
    if (fmt == 0x8D48) { }
    else if (*has_depth && *has_stencil) {
        if (fmt != 0x88F0 && fmt != 0x8CAD) fmt = 0x88F0;
    } else {
        if (fmt != 0x81A5 && fmt != 0x81A6 && fmt != 0x8CAC) fmt = 0x81A6;
    }
    return fmt;
}

/* Read depth (float array np) and/or stencil (byte array np) from the current
 * read framebuffer. Returns 0 on failure. */
static int gti_read_ds_raw(int x, int y, int w, int h, float* depth_out, unsigned char* st_out) {
    int has_depth = 0, has_st = 0;
    unsigned att = 0;
    int readfb = 0;
    unsigned src_tex = 0; int src_level = 0;
    GTI_RAW(glGetIntegerv, F_geti)(0x8CAA, &readfb);
    unsigned src_fmt = gti_src_ds_format(&has_depth, &has_st, &att, &src_tex, &src_level);
    if (gti_rdbg()) fprintf(stderr, "[rd] ds src readfb=%d fmt=0x%x depth=%d st=%d att=0x%x tex=%u lv=%d\n", readfb, src_fmt, has_depth, has_st, att, src_tex, src_level);
    if (!src_fmt) return 0;
    if (depth_out && !has_depth) return 0;
    if (st_out && !has_st) return 0;
    gti_glstate st;
    gti_glstate_save(&st);
    gti_depth_ctx c;
    int need_color = st_out != NULL;
    if (!gti_depth_setup(&c, w, h, src_fmt, need_color)) {
        if (gti_rdbg()) fprintf(stderr, "[rd] depth setup failed err=0x%x\n", GTI_RAW(glGetError, G_ge)());
        gti_glstate_restore(&st); gti_depth_teardown(&c); return 0;
    }
    if (gti_rdbg()) fprintf(stderr, "[rd] setup ok out_fbo=%u ds_fbo=%u color_tex=%u ds_tex=%u\n", c.out_fbo, c.ds_fbo, c.color_tex, c.ds_tex);
    GTI_RAW(glDisable, G_ui)(0x0C11); /* scissor */
    GTI_RAW(glDisable, G_ui)(0x0BE2); /* blend */
    GTI_RAW(glDisable, G_ui)(0x0B71); /* depth test */
    GTI_RAW(glDisable, G_ui)(0x0B90); /* stencil test */
    GTI_RAW(glDisable, G_ui)(0x0B44); /* cull */
    GTI_RAW(glDisable, G_ui)(0x8C89); /* discard */
    unsigned char cm[4] = {1,1,1,1};
    GTI_RAW(glColorMask, G_colmask)(1,1,1,1);
    GTI_RAW(glViewport, G_i4)(0,0,w,h);
    /* A depth-only texture source can be sampled directly; combined
     * depth/stencil and renderbuffers are copied into a temporary matching
     * depth/depth-stencil texture first (Mali ES supports DS->DS depth blits). */
    int direct_depth = (src_tex && has_depth && !has_st && depth_out && !st_out);
    if (!direct_depth) {
        gti_raw_bind_fb(0x8CA8, (unsigned)readfb);
        gti_raw_bind_fb(0x8CA9, c.ds_fbo);
        unsigned mask = 0;
        if (depth_out && has_depth) mask |= 0x00000100; /* DEPTH_BUFFER_BIT */
        if (st_out && has_st) mask |= 0x00000400;       /* STENCIL_BUFFER_BIT */
        GTI_RAW(glBlitFramebuffer, G_glb)(x, y, x + w, y + h, 0, 0, w, h, mask, 0x2600);
        unsigned er = GTI_RAW(glGetError, G_ge)();
        if (gti_rdbg()) fprintf(stderr, "[rd] blit mask=0x%x err=0x%x\n", mask, er);
        while (GTI_RAW(glGetError, G_ge)()) {}
        if (er) { gti_glstate_restore(&st); gti_depth_teardown(&c); return 0; }
    }
    int ok = 1;
    if (depth_out) {
        gti_raw_bind_fb(0x8CA8, c.out_fbo);
        gti_raw_bind_fb(0x8CA9, c.out_fbo);
        GTI_RAW(glUseProgram, G_ui)(c.prog_depth);
        GTI_RAW(glActiveTexture, G_ui)(0x84C0);
        unsigned sample_tex = direct_depth ? src_tex : c.ds_tex;
        int sample_lod = direct_depth ? src_level : 0;
        int old_cmp = 0;
        if (direct_depth) {
            int old_bind = 0;
            GTI_RAW(glGetIntegerv, F_geti)(0x8069, &old_bind);
            GTI_RAW(glBindTexture, G_uiui)(0x0DE1, src_tex);
            { typedef void (*G_gtp)(unsigned,unsigned,int*); GTI_RAW(glGetTexParameteriv, G_gtp)(0x0DE1, 0x884C, &old_cmp); }
            GTI_RAW(glTexParameteri, G_tp)(0x0DE1, 0x884C, 0);
            GTI_RAW(glBindTexture, G_uiui)(0x0DE1, (unsigned)old_bind);
        }
        GTI_RAW(glBindTexture, G_uiui)(0x0DE1, sample_tex);
        GTI_RAW(glBindSampler, G_uiui)(0, 0);
        GTI_RAW(glTexParameteri, G_tp)(0x0DE1, 0x2801, 0x2600);
        GTI_RAW(glTexParameteri, G_tp)(0x0DE1, 0x2800, 0x2600);
        GTI_RAW(glTexParameteri, G_tp)(0x0DE1, 0x884C, 0); /* TEXTURE_COMPARE_MODE NONE */
        GTI_RAW(glUniform1i, G_u1i)(GTI_RAW(glGetUniformLocation, G_gul)(c.prog_depth, "u_tex"), 0);
        GTI_RAW(glUniform1i, G_u1i)(GTI_RAW(glGetUniformLocation, G_gul)(c.prog_depth, "u_lod"), sample_lod);
        GTI_RAW(glUniform2i, G_u2i)(GTI_RAW(glGetUniformLocation, G_gul)(c.prog_depth, "u_off"), direct_depth ? x : 0, direct_depth ? y : 0);
        GTI_RAW(glBindVertexArray, G_ui)(c.vao);
        GTI_RAW(glDrawArrays, G_da)(0x0005, 0, 4);
        if (direct_depth) {
            /* restore source texture compare mode (binding restored by glstate_restore) */
            GTI_RAW(glBindTexture, G_uiui)(0x0DE1, sample_tex);
            GTI_RAW(glTexParameteri, G_tp)(0x0DE1, 0x884C, old_cmp);
        }
        while (GTI_RAW(glGetError, G_ge)()) {}
        /* Read RGBA/FLOAT via color conversion helper using raw implementation read. */
        unsigned derr = GTI_RAW(glGetError, G_ge)();
        if (gti_rdbg()) fprintf(stderr, "[rd] depth draw err=0x%x\n", derr);
        size_t np = (size_t)w * (size_t)h;
        unsigned char* dpix = malloc(np * 4);
        if (!dpix || !gti_read_color_internal(0, 0, w, h, 0x1908, 0x1401, dpix)) ok = 0;
        else {
            for (size_t i = 0; i < np; i++) {
                unsigned v = ((unsigned)dpix[4*i] << 16) |
                             ((unsigned)dpix[4*i+1] << 8) |
                              (unsigned)dpix[4*i+2];
                depth_out[i] = (float)((double)v / 16777215.0);
            }
        }
        free(dpix);
        if (gti_rdbg()) fprintf(stderr, "[rd] depth read ok=%d z=%.4f err=0x%x\n", ok, depth_out ? depth_out[0] : -1.f, GTI_RAW(glGetError, G_ge)());
    }
    if (ok && st_out) {
        /* Stencil bit-plane passes on ds_fbo (has color_tex attachment). */
        gti_raw_bind_fb(0x8CA8, c.ds_fbo);
        gti_raw_bind_fb(0x8CA9, c.ds_fbo);
        GTI_RAW(glDrawBuffers, G_ui_cp)(1, (const unsigned[]){0x8CE0});
        GTI_RAW(glUseProgram, G_ui)(c.prog_white);
        GTI_RAW(glBindVertexArray, G_ui)(c.vao);
        GTI_RAW(glDepthMask, G_b1)(0);
        memset(st_out, 0, (size_t)w * (size_t)h);
        unsigned char* tmp = malloc((size_t)w * (size_t)h * 4);
        if (!tmp) ok = 0;
        for (unsigned bit = 0; ok && bit < 8; bit++) {
            GTI_RAW(glDisable, G_ui)(0x0B90);
            GTI_RAW(glClearColor, G_c4)(0.0f, 0.0f, 0.0f, 1.0f);
            GTI_RAW(glClear, G_ui)(0x00004000);
            GTI_RAW(glEnable, G_ui)(0x0B90);
            GTI_RAW(glStencilMaskSeparate, G_sms)(0x0408, 0);
            unsigned ref = 1u << bit;
            GTI_RAW(glStencilFuncSeparate, G_sfs)(0x0408, 0x0202 /*EQUAL*/, (int)ref, ref);
            GTI_RAW(glStencilOpSeparate, G_sos)(0x0408, 0, 0, 0); /* KEEP */
            GTI_RAW(glDrawArrays, G_da)(0x0005, 0, 4);
            gti_raw_bind_fb(0x8CA8, c.ds_fbo);
            if (!gti_read_color_internal(0, 0, w, h, 0x1908, 0x1401, tmp)) { ok = 0; break; }
            for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
                if (tmp[4 * i]) st_out[i] |= (unsigned char)ref;
        }
        free(tmp);
    }
    if (gti_rdbg()) { int rfb=0,dfb=0,fb=0; GTI_RAW(glGetIntegerv,F_geti)(0x8CAA,&rfb); GTI_RAW(glGetIntegerv,F_geti)(0x8CA6,&dfb); GTI_RAW(glGetIntegerv,F_geti)(0x8CA6,&fb); fprintf(stderr, "[rd] restore begin saved r=%d d=%d cur\n", st.readfb, st.drawfb); }
    gti_glstate_restore(&st);
    if (gti_rdbg()) fprintf(stderr, "[rd] restore done; teardown\n");
    gti_depth_teardown(&c);
    if (gti_rdbg()) fprintf(stderr, "[rd] teardown done\n");
    return ok;
}

/* Read DEPTH_COMPONENT / STENCIL_INDEX / DEPTH_STENCIL into desktop fmt/type. */
static int gti_read_depth_stencil(int x, int y, int w, int h, unsigned fmt, unsigned type, void* px) {
    int need_d = (fmt == 0x1902 || fmt == 0x84F9);
    int need_s = (fmt == 0x1901 || fmt == 0x84F9);
    if (!w || !h) return 0;
    float* depth = need_d ? malloc((size_t)w * (size_t)h * sizeof(float)) : NULL;
    unsigned char* sten = need_s ? malloc((size_t)w * (size_t)h) : NULL;
    if ((need_d && !depth) || (need_s && !sten)) { free(depth); free(sten); return 0; }
    int ok = gti_read_ds_raw(x, y, w, h, depth, sten);
    if (ok) {
        int dbytes = 0, dkind = 0;
        if (fmt == 0x84F9) {
            if (type == 0x84FA || type == 0x8DAD) { dbytes = 4; dkind = 0; }
            else ok = 0;
        } else if (!gti_type_info(type, &dbytes, &dkind)) ok = 0;
        if (ok) {
            size_t np = (size_t)w * (size_t)h, out_pix = 0;
            if (fmt == 0x84F9) {
                if (type == 0x84FA) out_pix = 4;
                else if (type == 0x8DAD) out_pix = 8;
                else ok = 0;
            } else out_pix = (size_t)dbytes;
            if (ok) {
                unsigned char* tight = malloc(np * out_pix);
                if (!tight) ok = 0;
                else {
                    for (size_t i = 0; i < np; i++) {
                        double z = need_d ? depth[i] : 0.0;
                        if (need_d) { if (!(z >= 0.0)) z = 0.0; if (z > 1.0) z = 1.0; }
                        unsigned stv = need_s ? sten[i] : 0;
                        unsigned char* dp = tight + i * out_pix;
                        if (fmt == 0x1902) {
                            gti_num_put(dp, dbytes, dkind, 0, z, 0);
                        } else if (fmt == 0x1901) {
                            if (dkind == 0 || dkind == 1) {
                                if (dkind == 0) { float f = (float)stv; memcpy(dp, &f, 4); }
                                else { unsigned short hh; gti_float_to_half((float)stv, &hh); memcpy(dp, &hh, 2); }
                            } else {
                                /* stencil integer value preserved/clamped to destination integer range */
                                gti_num_put(dp, dbytes, dkind, 1, (double)stv, 1);
                            }
                        } else { /* DEPTH_STENCIL */
                            if (type == 0x84FA) {
                                unsigned d24 = (unsigned)(z * 16777215.0 + 0.5);
                                if (d24 > 0xFFFFFFu) d24 = 0xFFFFFFu;
                                unsigned packed = ((d24 & 0xFFFFFFu) << 8) | (stv & 0xFFu);
                                memcpy(dp, &packed, 4);
                            } else { /* FLOAT_32_UNSIGNED_INT_24_8_REV: depth float, stencil in high byte of next word */
                                float zf = (float)z;
                                memcpy(dp, &zf, 4);
                                unsigned hi = (stv & 0xFFu) << 24;
                                memcpy(dp + 4, &hi, 4);
                            }
                        }
                    }
                    ok = gti_store_pixels(tight, w, h, out_pix, px);
                    free(tight);
                }
            }
        }
    }
    free(depth); free(sten);
    return ok;
}

/* Entry point used by glReadPixels/glGetTexImage/glGetTextureSubImage. */
static int gti_desktop_readpixels(int x, int y, int w, int h, unsigned fmt, unsigned type, void* px) {
    if (fmt == 0x1902 || fmt == 0x1901 || fmt == 0x84F9)
        return gti_read_depth_stencil(x, y, w, h, fmt, type, px);
    return gti_read_color_impl(x, y, w, h, fmt, type, px);
}
/* keep legacy name used inside gl_es_emul.c */
static void gti_read_fbo(int x, int y, int w, int h, unsigned fmt, unsigned type, void* px) {
    if (!gti_desktop_readpixels(x, y, w, h, fmt, type, px)) {
        /* Preserve legacy fallback behavior: let the driver report its own error. */
        gti_raw_read(x, y, w, h, fmt, type, px);
    }
}
