/* gl_desktop_ext.c - missing desktop functions in ES (included by glx_shim.c after gl_es_emul.c) */
#include <stdio.h>
#include <limits.h>

typedef void (*F_mda)(unsigned, const int*, const int*, int);
static void ad_dump(unsigned, int, int, int, int, int, int, unsigned);
static void ad_install(void);

static void dx_warn(const char* m) {
    if (gl_compat_debug_enabled()) fprintf(stderr, "[gl_desktop] %s\n", m);
}

GLC void glMultiDrawArrays(unsigned mode, const int* first, const int* count, int n) {
    xs_sync_all();
    for (int i = 0; i < n; i++) if (count[i] > 0) RP(glDrawArrays, F_da)(mode, first[i], count[i]);
}

GLC void glMultiDrawElements(unsigned mode, const int* count, unsigned type, const void* const* idx, int n) {
    xs_sync_all();
    for (int i = 0; i < n; i++) if (count[i] > 0) RP(glDrawElements, F_de)(mode, count[i], type, idx[i]);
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
    xs_sync_all();
    typedef void (*P)(unsigned, int, int, int);
    RP(glDrawArraysInstanced, P)(mode, first, count, inst);
}
GLC void glDrawElementsInstanced(unsigned mode, int count, unsigned type, const void* idx, int inst) {
    xs_sync_all();
    typedef void (*P)(unsigned, int, unsigned, const void*, int);
    RP(glDrawElementsInstanced, P)(mode, count, type, idx, inst);
}
GLC void glDrawArraysIndirect(unsigned mode, const void* ind) {
    xs_sync_all();
    typedef void (*P)(unsigned, const void*);
    RP(glDrawArraysIndirect, P)(mode, ind);
}
GLC void glDrawElementsIndirect(unsigned mode, unsigned type, const void* ind) {
    xs_sync_all();
    typedef void (*P)(unsigned, unsigned, const void*);
    RP(glDrawElementsIndirect, P)(mode, type, ind);
}
GLC void glDrawElementsBaseVertex(unsigned mode, int count, unsigned type, const void* idx, int bv) {
    xs_sync_all();
    typedef void (*P)(unsigned, int, unsigned, const void*, int);
    RP(glDrawElementsBaseVertex, P)(mode, count, type, idx, bv);
}

GLC void glDrawArrays(unsigned mode, int first, int count) {
    xs_sync_all();
    if (pm_mode != 0x1B02 && mode >= 4 && mode <= 6 && count >= 3 && dx_emulated()) {
        unsigned* v = malloc((size_t)count * sizeof *v);
        if (v) {
            for (int i = 0; i < count; i++) v[i] = (unsigned)(first + i);
            prim_draw_idx(mode, v, count); free(v); return;
        }
    }
    RP(glDrawArrays, F_da)(mode, first, count);
}

GLC void glDrawElements(unsigned mode, int count, unsigned type, const void* ind) {
    xs_sync_all();
    int tb = type == 0x1401 ? 1 : type == 0x1403 ? 2 : type == 0x1405 ? 4 : 0;
    if (pm_mode == 0x1B02 || mode < 4 || mode > 6 || count < 3 || !tb || !dx_emulated()) {
        RP(glDrawElements, F_de)(mode, count, type, ind); return;
    }
    int eb = 0;
    RP(glGetIntegerv, F_geti)(0x8895, &eb);
    const uint8_t* src = ind;
    if (eb) {                                                    /* "ind" is an offset in buffer: read via mapping */
        src = RP(glMapBufferRange, F_mapr)(0x8893, (long)(uintptr_t)ind, (long)count * tb, 0x0001);
        if (!src) { RP(glDrawElements, F_de)(mode, count, type, ind); return; }
    }
    unsigned* v = malloc((size_t)count * sizeof *v);
    if (v) {
        for (int i = 0; i < count; i++)
            v[i] = tb == 1 ? src[i] : tb == 2 ? ((const uint16_t*)src)[i] : ((const uint32_t*)src)[i];
    }
    if (eb) RP(glUnmapBuffer, F_unmap)(0x8893);
    if (!v) { RP(glDrawElements, F_de)(mode, count, type, ind); return; }
    prim_draw_idx(mode, v, count); free(v);
}

GLC void glTexImage2D(unsigned t, int l, int i, int w, int h, int b, unsigned f, unsigned ty, const void* p) {
    /* --- desktop formats rejected by ES (picom: default_mask, masks, brightness, high-bit pixmap) --- */
    if (i == 0x1903 && ty == 0x1401) i = 0x8229;                 /* GL_RED + UBYTE -> R8 */
    if (i == 0x8229 && f == 0x1908 && !p) f = 0x1903;            /* R8 + RGBA -> RED (masks, gl_new_image) */
    if (i == 0x8051 && f == 0x80E0) f = 0x1907;                  /* RGB8 + BGR -> RGB (brightness) */
    if (i == 0x805B && !p) { i = 0x881A; ty = 0x140B; f = 0x1908; } /* RGBA16 -> RGBA16F (high-bit pixmap) */

    if (f == 0x80E1) {                                   /* GL_BGRA */
        if (ty == 0x8367) ty = 0x1401;                   /* UNSIGNED_INT_8_8_8_8_REV -> UNSIGNED_BYTE */
        if (i == 0x1908 || i == 0x8058) i = 0x80E1;      /* internal = BGRA_EXT */
    }
    RP(glTexImage2D, F_teximg)(t1d(t), l, i, w, h, b, f, ty, p);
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
    if (f == 0x80E1 && ty == 0x8367) ty = 0x1401;
    if (f != 0x1907 || ty != 0x1401 || !dx_rgb_subimage(t, l, xo, yo, w, h, p))
        RP(glTexSubImage2D, F_teximg)(t1d(t), l, xo, yo, w, h, f, ty, p);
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