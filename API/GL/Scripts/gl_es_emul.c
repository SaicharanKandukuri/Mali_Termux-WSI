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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>

#define BCDEC_IMPLEMENTATION
#include "bcdec.h"

typedef const unsigned char* (*F_gstr)(unsigned);
typedef void (*F_shsrc)(unsigned, int, const char* const*, const int*);

/* ---------- Debug Logging Helper ---------- */
static inline int gl_emul_debug_enabled(void) {
    const char* env_gl = getenv("GL_DEBUG");
    const char* env_mali = getenv("MALI_DEBUG");
    const char* env_egl = getenv("EGL_DEBUG");
    return (env_gl && env_gl[0] != '0') || 
           (env_mali && env_mali[0] != '0') || 
           (env_egl && env_egl[0] != '0');
}

#include <dlfcn.h>

static void* glc_resolve_gl_sym(const char* name) {
    return name ? dlsym(RTLD_DEFAULT, name) : NULL;
}

/* 0 = no emulation: native ES context (strings and GLSL driver features remain untouched) */
static int emu_ver(void) { return (T_glx.ctx && !T_glx.ctx->es_native) ? T_glx.ctx->ver : 0; }

/* ===== A) OpenGL 4.3 Spoofing Check ===== */
static const int gl_emu_valid[] = { 11, 12, 13, 14, 15, 20, 21, 30, 32, 33, 40, 41, 42, 43, 44, 45, 46 };
#define GL_EMU_COMPAT_ES1  15      /* ES1 ctx -> "1.5" */
#define GL_EMU_COMPAT_ES2  21      /* ES2 ctx -> "2.1" */
#define GL_EMU_COMPAT_ES3  32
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
        /* compat: 2.0 .. 3.2 */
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
    return pm == 2 ? 2 : 1;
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
    "GL_ARB_vertex_array_object", "GL_ARB_framebuffer_object", "GL_ARB_texture_storage",
    "GL_ARB_draw_elements_base_vertex", "GL_ARB_copy_image", "GL_ARB_buffer_storage", "GL_ARB_multi_bind",
    "GL_ARB_ES2_compatibility", "GL_ARB_ES3_compatibility", "GL_ARB_vertex_buffer_object",
    "GL_ARB_uniform_buffer_object", "GL_ARB_sampler_objects", "GL_ARB_instanced_arrays",
    "GL_ARB_draw_instanced", "GL_ARB_map_buffer_range", "GL_ARB_texture_rg",
    "GL_ARB_texture_non_power_of_two", "GL_ARB_depth_texture", "GL_ARB_texture_cube_map_array",
    "GL_EXT_framebuffer_object",
    "GL_ARB_transform_feedback2", "GL_ARB_ES3_2_compatibility", "GL_ARB_copy_buffer",
    "GL_ARB_texture_compression", "GL_EXT_texture_compression_s3tc", 
    "GL_ARB_sync", "GL_ARB_texture_float", "GL_ARB_half_float_pixel", "GL_EXT_texture_compression_dxt1",
    "GL_EXT_texture_compression_s3tc_srgb", "GL_EXT_texture_compression_rgtc", "GL_ARB_texture_compression_rgtc",
    "GL_ARB_texture_compression_bptc", "GL_ATI_meminfo", "GL_NVX_gpu_memory_info",
    "GL_EXT_blend_func_extended",
    "GL_ARB_clip_control", "GL_ARB_shader_draw_parameters",
    "GL_EXT_memory_object", "GL_EXT_memory_object_fd",
    "GL_ARB_shader_objects", "GL_ARB_vertex_shader", "GL_ARB_fragment_shader", "GL_ARB_shading_language_100",
    "GL_EXT_semaphore", "GL_EXT_semaphore_fd", "GL_ARB_explicit_uniform_location",
      "GL_ARB_robustness",
    /* from here: last 29, only on 4.3+ (see EMU_N3) */
    "GL_ARB_compute_shader", "GL_ARB_shader_storage_buffer_object", "GL_ARB_shader_image_load_store",
    "GL_ARB_shader_atomic_counters", "GL_ARB_program_interface_query",
    "GL_ARB_vertex_attrib_binding", "GL_ARB_framebuffer_no_attachments", "GL_ARB_texture_storage_multisample",
    "GL_ARB_draw_indirect", "GL_ARB_ES3_1_compatibility", "GL_ARB_clear_buffer_object", "GL_ARB_direct_state_access", "GL_ARB_query_buffer_object", "GL_ARB_gl_spirv", "GL_ARB_spirv_extensions",
    "GL_ARB_conditional_render_inverted", "GL_ARB_cull_distance", "GL_ARB_derivative_control",
    "GL_ARB_get_texture_sub_image", "GL_ARB_texture_barrier", "GL_KHR_context_flush_control",
    "GL_ARB_indirect_parameters", "GL_ARB_pipeline_statistics_query", "GL_ARB_polygon_offset_clamp",
    "GL_ARB_shader_atomic_counter_ops", "GL_ARB_shader_group_vote",
    "GL_ARB_texture_filter_anisotropic", "GL_ARB_transform_feedback_overflow_query", "GL_KHR_no_error",
};

#define EMU_ALL  ((int)(sizeof emu_arb3 / sizeof emu_arb3[0]))
#define EMU_N3 (gl43() ? EMU_ALL : EMU_ALL - 29)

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
    if (ext_tab) {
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
    pthread_mutex_unlock(&ext_mu);
}

/* ===== ARB_clip_control emulat (fără EXT_clip_control în Mali) ===== */
typedef int  (*CC_gul)(unsigned, const char*);
typedef void (*CC_u2f)(int, float, float);
typedef struct { unsigned prog, ver; int loc; } cc_ent;
#define CC_N 256
static cc_ent   cc_tab[CC_N];
static unsigned cc_prog, cc_ver;                  /* cc_ver == 0 -> nu s-a apelat niciodată */
static unsigned cc_origin = 0x8CA1, cc_depth = 0x935E, cc_front = 0x0901;
static int      cc_flip, cc_z01;

static void cc_forget(unsigned p) { cc_ent* e = &cc_tab[p % CC_N]; if (e->prog == p) e->prog = 0; }

static void cc_apply(void) {
    if (!cc_prog || !cc_ver) return;
    cc_ent* e = &cc_tab[cc_prog % CC_N];
    if (e->prog != cc_prog) {
        e->prog = cc_prog; e->ver = 0;
        e->loc = RP(glGetUniformLocation, CC_gul)(cc_prog, "xl_clip");
    }
    if (e->loc >= 0 && e->ver != cc_ver) {
        RP(glUniform2f, CC_u2f)(e->loc, cc_flip ? 1.f : 0.f, cc_z01 ? 1.f : 0.f);
        e->ver = cc_ver;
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


/* ===== C) Version and Extensions Query ===== */
GLC const unsigned char* glGetString(unsigned name) {
    const unsigned char* r = RP(glGetString, F_gstr)(name);
    int ver = emu_ver();
    int g = gl_emu_ver();
    
    if (!r || ver < 1 || ver > 3) return r;
    
    static char ext[4][16384];
    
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
            if (!ext[ver][0]) {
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
            /* vertex SSBO: emulated via textures (gl_ssbo.c) */
            if (pname == 0x90D6 && r < 16) r = 16;
            *v = r;
            return;
        }
        /* Fallback doar dacă driverul nu recunoaște enum-ul (ex. Geometry/Tess) */
        switch (pname) {
        case 0x90D6: // GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS
        case 0x90D7: // GL_MAX_GEOMETRY_SHADER_STORAGE_BLOCKS
        case 0x90D8: // GL_MAX_TESS_CONTROL_SHADER_STORAGE_BLOCKS
        case 0x90D9: // GL_MAX_TESS_EVALUATION_SHADER_STORAGE_BLOCKS
            *v = 0; return;
        case 0x90DA: // GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS
        case 0x90DB: // GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS
        case 0x90DC: // GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS
        case 0x90DD: // GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS
            *v = 8; return;
        case 0x90DE: // GL_MAX_SHADER_STORAGE_BLOCK_SIZE
            *v = 134217728; return;
        }
    }

    
    int gg = gl_emu_ver();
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
        case 0x91BF: v[0] = 1024;  v[1] = 1024;  v[2] = 64;    return;
        case 0x90EB: *v = 1024;   return;
        case 0x8262: *v = 12;     return;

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
    if (gl_emul_debug_enabled()) {
        unsigned e = RP(glGetError, unsigned (*)(void))();
        if (e) fprintf(stderr, "[gl-err] glGetIntegerv(0x%x) -> 0x%x\n", pname, e);
    }
}

GLC const unsigned char* glGetStringi(unsigned name, unsigned index) {
    if (gl_trace_on() && index == 0) printf("[trace] glGetStringi(0x%x, 0..)\n", name);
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
  
static char* glsl_to_es(const char* src) {
    static int said; if (!said && gl_emul_debug_enabled()) { said = 1; fprintf(stderr, "[glsl] build: dsb-vertex-fix\n"); }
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
    int has1d = 0, has2r = 0, has1a = 0, cd = 0;
    int leg1d = 0;
    char dn0[48] = {0}, dn1[48] = {0};
    int dsb = 0;
    int cc = 0;
    int has_bi = 0, has_bv = 0, has_di = 0;
    int has_fc = 0;
    size_t blen = strlen(start);
    char* hdr  = malloc(blen + 64);
    char* body = malloc(blen + 1);
    char* out  = malloc(blen * 2 + 8192);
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
        } else { memcpy(body + bn, p, L); bn += L; }
        p += L;
    }
    body[bn] = 0;          /* null-terminate before any strlen/string operations on body */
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
        gl_rep_word(body, bn, "texture2D",     "texture  ");
        gl_rep_word(body, bn, "texture3D",     "texture  ");
        gl_rep_word(body, bn, "textureCube",   "texture    ");
        gl_rep_word(body, bn, "texture2DLod",  "textureLod  ");
        gl_rep_word(body, bn, "texture2DProj", "textureProj  ");
        { char* w = ts_wrap(body); if (w != body) { free(body); body = w; bn = strlen(w); } }
        gl_strip_depth_layout(body, bn);
        bn = gl_strip_offset_layout(body, bn);
        if (gl_word(body, bn, "gl_Position")) {
            body[bn] = 0;
            char* pe = gl_expand_paste(body);
            if (pe) { free(body); body = pe; bn = strlen(pe); }

            char* r = xs_rewrite(body);
            if (r) {
                free(body); body = r; bn = strlen(r);
                if (bn > blen) {
                    blen = bn;
                    char* o2 = realloc(out, blen * 2 + 8192);
                    if (!o2) { free(hdr); free(body); free(out); return NULL; }
                    out = o2;
                }
            }
        }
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
        if (dsb) on += (size_t)sprintf(out + on, "#define out inout\n");
        on += (size_t)sprintf(out + on, "#line 2\n");
    }

    /* --- Shader Patching Test (FS Debug Injection) --- */
    size_t body_start = on;
    memcpy(out + on, body, bn); on += bn; out[on] = 0;
    if (cc) on += (size_t)sprintf(out + on,
        "\nuniform vec2 xl_clip;\n"
        "void main(){xcc_();"
        "gl_Position.y*=1.0-2.0*xl_clip.x;"
        "gl_Position.z+=xl_clip.y*(gl_Position.z-gl_Position.w);}\n");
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
    free(hdr); free(body);
    return out;
}


#include "gl_litfix.c"
#include "gl_ssbo.c"
#include "gl_spirv.c"

  
static void cd_note(unsigned sh, int n);

/* ===== Uniform initializers (desktop GLSL 4.30) -> glUniform at first use ===== */
typedef struct { unsigned sh; char type[16], name[48], val[96]; } ud_ent;
static ud_ent ud_tab[256];
static int ud_n;
static unsigned char ud_done[4096];
typedef void (*UD_f1)(int, float);
typedef void (*UD_f3)(int, float, float, float);
typedef void (*UD_f4)(int, float, float, float, float);
typedef void (*UD_u1)(int, unsigned);
typedef void (*UD_gas)(unsigned, int, int*, unsigned*);
typedef void (*UD_i1)(int, int);
  
static size_t ud_id(const char* b, size_t i, size_t n, char* o, size_t max) {
    size_t k = i;
    while (k < n && gl_idch(b[k])) k++;
    size_t l = k - i;
    if (o) { if (l >= max) l = max - 1; memcpy(o, b + i, l); o[l] = 0; }
    return k;
}

static void ud_strip(unsigned sh, char* b) {
    size_t n = strlen(b);
    for (size_t i = 0; i + 7 < n; i++) {
        if (memcmp(b + i, "uniform", 7) || (i && gl_idch(b[i - 1])) || gl_idch(b[i + 7])) continue;
        size_t j = i + 7;
        char type[16], name[48];
        while (j < n && s1d_ws(b[j])) j++;
        j = ud_id(b, j, n, type, sizeof type);
        if (!strcmp(type, "highp") || !strcmp(type, "mediump") || !strcmp(type, "lowp")) {
            while (j < n && s1d_ws(b[j])) j++;
            j = ud_id(b, j, n, type, sizeof type);
        }
        while (j < n && s1d_ws(b[j])) j++;
        j = ud_id(b, j, n, name, sizeof name);
        while (j < n && s1d_ws(b[j])) j++;
        if (j >= n || b[j] != '=') continue;
        size_t e = j;
        while (e < n && b[e] != ';') e++;
        if (e >= n) return;
        if (ud_n < 256) {
            ud_ent* u = &ud_tab[ud_n++];
            u->sh = sh;
            snprintf(u->type, sizeof u->type, "%s", type);
            snprintf(u->name, sizeof u->name, "%s", name);
            size_t l = e - j - 1; if (l > 95) l = 95;
            memcpy(u->val, b + j + 1, l); u->val[l] = 0;
        }
        for (size_t z = j; z < e; z++) if (b[z] != '\n') b[z] = ' ';
    }
}

static void ud_apply_one(unsigned prog, const ud_ent* u) {
    int loc = RP(glGetUniformLocation, CC_gul)(prog, u->name);
    if (loc < 0) return;
    float f[4] = {0, 0, 0, 0}; int nf = 0;
    const char* p = strchr(u->val, '(');
    p = p ? p + 1 : u->val;
    if (!strncmp(u->val, " true", 5) || strstr(u->val, "true")) f[nf++] = 1;
    else for (; *p && nf < 4; ) {
        if ((*p >= '0' && *p <= '9') || *p == '.' || *p == '-') {
            char* e; f[nf++] = strtof(p, &e); p = e > p ? e : p + 1;
        } else p++;
    }
    if (!nf) return;
    if (nf == 1) f[1] = f[2] = f[3] = f[0];
    const char* t = u->type;
    if (!strcmp(t, "float"))       RP(glUniform1f, UD_f1)(loc, f[0]);
    else if (!strcmp(t, "int") || !strcmp(t, "bool")) RP(glUniform1i, UD_i1)(loc, (int)f[0]);
    else if (!strcmp(t, "uint"))   RP(glUniform1ui, UD_u1)(loc, (unsigned)f[0]);
    else if (!strcmp(t, "vec2"))   RP(glUniform2f, CC_u2f)(loc, f[0], f[1]);
    else if (!strcmp(t, "vec3"))   RP(glUniform3f, UD_f3)(loc, f[0], f[1], f[2]);
    else if (!strcmp(t, "vec4"))   RP(glUniform4f, UD_f4)(loc, f[0], f[1], f[2], f[3]);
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

static void ud_apply(unsigned prog) {
    if (!ud_n || prog >= sizeof ud_done || ud_done[prog]) return;
    ud_done[prog] = 1;
    unsigned sh[8]; int cnt = 0;
    RP(glGetAttachedShaders, UD_gas)(prog, 8, &cnt, sh);
    for (int i = 0; i < cnt; i++)
        for (int k = 0; k < ud_n; k++)
            if (ud_tab[k].sh == sh[i]) ud_apply_one(prog, &ud_tab[k]);
}
  
GLC void glShaderSource(unsigned sh, int n, const char* const* str, const int* len) {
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
    if (sh < sizeof df_flag) df_flag[sh] = 0;
    if (getenv("GLX_SRC_DUMP"))
        fprintf(stderr, "[src] sh=%u n=%d len=%zu has_def=%d\n", sh, n, k,
                strstr(j, "window_shader()") && strstr(j, "window_shader() {") ? 1 : 0);
    for (int i = 0; i < n; i++)
        if (getenv("GLX_SRC_DUMP"))
            fprintf(stderr, "[src] part %d: %.80s...\n", i, str[i]);

    gl_last_cd = 0;
    gl_last_dsb = 0;

    char* t = (emu_ver() >= 2) ? glsl_to_es(j) : NULL;
    if (t) {
        char* px = gl_expand_paste(t);
        if (px) { free(t); t = px; }
        t = gl_es_rename_normalize(t);
        t = gl_es_wrap_mod(t);
        t = gl_es_fix_macros(t);
    }
    if (t) {
        for (int idx = 0; idx < ud_n; ) {
            if (ud_tab[idx].sh == sh) ud_tab[idx] = ud_tab[--ud_n];
            else idx++;
        }
        ud_strip(sh, t);
    }

    cd_note(sh, t ? gl_last_cd : 0);
    dsb_note(sh, t ? gl_last_dsb : 0);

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
    if (t) { sh_store(sh, j); sh_tr_store(sh, t); }
    else   { sh_store(sh, NULL); sh_tr_store(sh, NULL); free(j); }
}

static void ad_install(void);

GLC void glDeleteProgram(unsigned p) {
    if (p < sizeof ud_done) ud_done[p] = 0;
    cc_forget(p); dsb_on_delete(p); RP(glDeleteProgram, F_ui)(p);
}
GLC void glUseProgram(unsigned p) {
    cc_prog = p; ad_install(); dl_install();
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
GLC void glGenerateMipmap(unsigned t)                             { RP(glGenerateMipmap, T1_gm)(t1d(t)); }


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

GLC void glGetTexImage(unsigned target, int level, unsigned fmt, unsigned type, void* px) {
    unsigned bq;
    target = t1d(target);
    if (target == 0x0DE1) bq = 0x8069;
    else if (target >= 0x8515 && target <= 0x851A) bq = 0x8514;
    else {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glGetTexImage: Unsupported target 0x%x\n", target);
        }
        return;
    }

    int tex = 0, w = 0, h = 0, rfb = 0, pack = 4;
    RP(glGetIntegerv, F_geti)(bq, &tex);
    RP(glGetIntegerv, F_geti)(0x8CAA, &rfb);
    RP(glGetIntegerv, F_geti)(0x0D05, &pack);
    RP(glGetTexLevelParameteriv, F_gtlp)(target, level, 0x1000, &w);
    RP(glGetTexLevelParameteriv, F_gtlp)(target, level, 0x1001, &h);
    if (!tex || w <= 0 || h <= 0 || !px) return;

    unsigned fbo = 0;
    RP(glGenFramebuffers, F_genfb)(1, &fbo);
    glBindFramebuffer(0x8CA8, fbo);
    RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, target, (unsigned)tex, level);
    if (RP(glCheckFramebufferStatus, F_chkfb)(0x8CA8) != 0x8CD5) {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glGetTexImage: Incomplete FBO\n");
        }
    } else if (fmt == 0x1908 && (type == 0x1401 || type == 0x1406)) {
        RP(glReadPixels, F_rdpx)(0, 0, w, h, fmt, type, px);
    } else if (type == 0x1401) {
        int n = (fmt == 0x1907 || fmt == 0x80E0) ? 3 : (fmt == 0x80E1 ? 4 : (fmt == 0x8227 ? 2 : (fmt == 0x1903 ? 1 : 0)));
        if (!n) {
            if (gl_emul_debug_enabled()) {
                fprintf(stderr, "[gl_emul] glGetTexImage: Unsupported format 0x%x\n", fmt);
            }
        } else {
            uint8_t* t = malloc((size_t)w * (size_t)h * 4);
            if (t) {
                RP(glPixelStorei, F_pstore)(0x0D05, 1);
                RP(glReadPixels, F_rdpx)(0, 0, w, h, 0x1908, 0x1401, t);
                RP(glPixelStorei, F_pstore)(0x0D05, pack);
                size_t stride = (((size_t)w * (size_t)n + (size_t)pack - 1) / (size_t)pack) * (size_t)pack;
                int bgr = (fmt == 0x80E0 || fmt == 0x80E1);
                for (int y = 0; y < h; y++) {
                    const uint8_t* s = t + (size_t)y * (size_t)w * 4;
                    uint8_t* d = (uint8_t*)px + (size_t)y * stride;
                    for (int x = 0; x < w; x++, s += 4, d += n) {
                        if (n == 1) d[0] = s[0];
                        else if (n == 2) { d[0] = s[0]; d[1] = s[1]; }
                        else { d[0] = s[bgr ? 2 : 0]; d[1] = s[1]; d[2] = s[bgr ? 0 : 2]; if (n == 4) d[3] = s[3]; }
                    }
                }
                free(t);
            }
        }
    } else {
        if (gl_emul_debug_enabled()) {
            fprintf(stderr, "[gl_emul] glGetTexImage: Unsupported type 0x%x\n", type);
        }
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
}

GLC void glClearBufferData(unsigned target, unsigned ifmt, unsigned fmt, unsigned type, const void* data) {
    cb_fill(target, ifmt, 0, 0, fmt, type, data, 1);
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
    for (int i = 0; i < count; i++)
        RP(glBindVertexBuffer, M_bvb)(first + (unsigned)i, b ? b[i] : 0, b ? off[i] : 0, b ? stride[i] : 0);
}

GLC void glBindTextures(unsigned first, int count, const unsigned* textures) {
    for (int i = 0; i < count; i++) {
        unsigned tex = textures ? textures[i] : 0;
        RP(glActiveTexture, M_at)(0x84C0 + first + i);
        RP(glBindTexture, M_bt)(0x0DE1, tex);
    }
    RP(glActiveTexture, M_at)(0x84C0);
}

GLC void glBindImageTextures(unsigned first, int count, const unsigned* textures) {
    for (int i = 0; i < count; i++) {
        unsigned tex = textures ? textures[i] : 0;
        RP(glBindImageTexture, M_bit)(first + i, tex, 0, 0, 0, 0x8B8C, 0x8814);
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
}

GLC void glDrawTransformFeedback(unsigned mode, unsigned id) {
    xs_sync_all();
    unsigned n = 0;
    if (id < TFO_MAX && tfo_q[id]) {
        RP(glGetQueryObjectuiv, N_gqo)(tfo_q[id], 0x8866, &n);
        n *= (unsigned)tfo_vpp[id];
    }
    RP(glDrawArrays, N_da)(mode, 0, (int)n);
}

GLC void glDrawTransformFeedbackStream(unsigned mode, unsigned id, unsigned stream) {
    xs_sync_all();
    (void)stream; glDrawTransformFeedback(mode, id);
}

GLC void glDrawTransformFeedbackInstanced(unsigned mode, unsigned id, int inst) {
    xs_sync_all();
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
      
#include "gl_dsa.c"     

/* ===== P) GL_ARB_base_instance emulated via vertex binding offsets (Mali has no EXT_base_instance) ===== */
typedef void (*P_dai0)(unsigned, int, int, int);
typedef void (*P_dei0)(unsigned, int, unsigned, const void*, int);
typedef void (*P_deibv0)(unsigned, int, unsigned, const void*, int, int);

typedef int  (*XB_gul)(unsigned, const char*);
typedef void (*XB_u1i)(int, int);

static void xb_set(const char* name, int v) {
    int p = 0;
    RP(glGetIntegerv, F_geti)(0x8B8D, &p);              /* CURRENT_PROGRAM */
    if (!p) return;
    int loc = RP(glGetUniformLocation, XB_gul)((unsigned)p, name);
    if (loc >= 0) RP(glUniform1i, XB_u1i)(loc, v);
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

GLC void glDrawArraysInstancedBaseInstance(unsigned mode, int first, int count, int inst, unsigned bi) {
    xs_sync_all();
    bi_sv s; bi_shift(bi, &s);
    xb_set("xl_BaseInstance", (int)bi);
    DP(glDrawArraysInstanced, P_dai0)(mode, first, count, inst);
    xb_set("xl_BaseInstance", 0);
    bi_restore(&s);
}
      
GLC void glDrawElementsInstancedBaseInstance(unsigned mode, int count, unsigned type, const void* idx,
                                             int inst, unsigned bi) {
    xs_sync_all();
    bi_sv s; bi_shift(bi, &s);
    DP(glDrawElementsInstanced, P_dei0)(mode, count, type, idx, inst);
    bi_restore(&s);
}
GLC void glDrawElementsInstancedBaseVertexBaseInstance(unsigned mode, int count, unsigned type, const void* idx,
                                                       int inst, int bv, unsigned bi) {
    xs_sync_all();
    bi_sv s; bi_shift(bi, &s);
    DP(glDrawElementsInstancedBaseVertex, P_deibv0)(mode, count, type, idx, inst, bv);
    bi_restore(&s);
}

typedef void (*F_drawbufs)(int, const unsigned*);

GLC void glDrawBuffers(int n, const unsigned* b) {
    int fb = 0, mx = 4;
    RP(glGetIntegerv, F_geti)(0x8CA6, &fb);
    RP(glGetIntegerv, F_geti)(0x8824, &mx);
    unsigned def = shim_x11_default_fbo();
    int is_def = (!fb || (def && (unsigned)fb == def));
    unsigned t[16];
    if (n > mx) n = mx;
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++) {
        unsigned m = b[i];
        if (is_def && m >= 0x0400 /*FRONT_LEFT*/ && m <= 0x0408 /*FRONT_AND_BACK*/)
            m = 0x8CE0;
        t[i] = m;
    }
    RP(glDrawBuffers, F_drawbufs)(n, t);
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
    if (target == 0x80EE) { glx_param_buf = buf; return; }      /* GL_PARAMETER_BUFFER */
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
        RP(glDrawArraysIndirect, G46_dai)(mode, (const char*)indirect + (size_t)i * st);
}

GLC void glMultiDrawElementsIndirectCount(unsigned mode, unsigned type, const void* indirect,
                                          long drawcount, int maxdraw, int stride) {
    unsigned n = 0;
    if (maxdraw <= 0 || !g46_read_count(drawcount, &n)) return;
    if (n > (unsigned)maxdraw) n = (unsigned)maxdraw;
    size_t st = stride ? (size_t)stride : 20;                    /* DrawElementsIndirectCommand */
    for (unsigned i = 0; i < n; i++)
        RP(glDrawElementsIndirect, G46_dei)(mode, type, (const char*)indirect + (size_t)i * st);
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
    if (fmt != 0x1908 || (type != 0x1401 && type != 0x1406)) {
        if (gl_emul_debug_enabled())
            fprintf(stderr, "[gl_emul] glGetTextureSubImage: only RGBA/UNSIGNED_BYTE|FLOAT (got 0x%x/0x%x)\n", fmt, type);
        return;
    }
    size_t slice = (size_t)w * (size_t)h * (type == 0x1406 ? 16u : 4u);
    unsigned tg = (tex < DSA_MAXTEX && dsa_tt[tex]) ? dsa_tt[tex] : 0x0DE1;   /* from gl_dsa.c */

    int rfb = 0, pack = 4;
    RP(glGetIntegerv, F_geti)(0x8CAA, &rfb);
    RP(glGetIntegerv, F_geti)(0x0D05, &pack);
    RP(glPixelStorei, F_pstore)(0x0D05, 1);

    unsigned fbo = 0;
    RP(glGenFramebuffers, F_genfb)(1, &fbo);
    glBindFramebuffer(0x8CA8, fbo);

    for (int z = 0; z < d; z++) {
        if (tg == 0x0DE1)                                   /* 2D */
            RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, 0x0DE1, tex, level);
        else if (tg == 0x8513)                              /* cubemap: zo = face */
            RP(glFramebufferTexture2D, F_fbtex)(0x8CA8, 0x8CE0, 0x8515 + (unsigned)(zo + z), tex, level);
        else                                                /* 3D / 2D array */
            RP(glFramebufferTextureLayer, G46_fbl)(0x8CA8, 0x8CE0, tex, level, zo + z);
        if (RP(glCheckFramebufferStatus, F_chkfb)(0x8CA8) != 0x8CD5) {
            if (gl_emul_debug_enabled())
                fprintf(stderr, "[gl_emul] glGetTextureSubImage: incomplete FBO\n");
            break;
        }
        RP(glReadPixels, F_rdpx)(xo, yo, w, h, fmt, type, (uint8_t*)px + (size_t)z * slice);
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
    else if (RP(glIsShader, Q_is)(h)) RP(glDeleteShader, Q_u)(h);
}

GLC unsigned glGetHandleARB(unsigned pname) {
    int p = 0;
    if (pname != QA_PROGRAM_OBJECT) return 0;
    RP(glGetIntegerv, F_geti)(0x8B8D, &p);            /* CURRENT_PROGRAM */
    return (unsigned)p;
}

GLC void glAttachObjectARB(unsigned c, unsigned o) { RP(glAttachShader, Q_uu)(c, o); }
GLC void glDetachObjectARB(unsigned c, unsigned o) { RP(glDetachShader, Q_uu)(c, o); }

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
    gx_fn_i4 fn = (gx_fn_i4)glc_resolve_gl_sym("glViewport");
    if (fn) fn((int)x, (int)y, (int)w, (int)h);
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
    if (gx_idx_ok("glViewportIndexedf", index)) gx_viewport(x, y, w, h);
}
GLC void glViewportIndexedfv(unsigned index, const float* v) {
    if (v && gx_idx_ok("glViewportIndexedfv", index)) gx_viewport(v[0], v[1], v[2], v[3]);
}
GLC void glViewportArrayv(unsigned first, int count, const float* v) {
    if (v && gx_range_has0("glViewportArrayv", first, count)) gx_viewport(v[0], v[1], v[2], v[3]);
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
    if (!data || !gx_idx_ok("glGetFloati_v", index)) return;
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
    xs_sync_all();
    if (drawcount <= 0 || stride < 0) return;
    size_t st = stride ? (size_t)stride : 16;                    /* DrawArraysIndirectCommand */
    for (int i = 0; i < drawcount; i++)
        RP(glDrawArraysIndirect, G46_dai)(mode, (const char*)indirect + (size_t)i * st);
}
GLC void glMultiDrawElementsIndirect(unsigned mode, unsigned type, const void* indirect,
                                     int drawcount, int stride) {
    xs_sync_all();
    if (drawcount <= 0 || stride < 0) return;
    size_t st = stride ? (size_t)stride : 20;                    /* DrawElementsIndirectCommand */
    for (int i = 0; i < drawcount; i++)
        RP(glDrawElementsIndirect, G46_dei)(mode, type, (const char*)indirect + (size_t)i * st);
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

#include "gl_extmem.c"
#include "gl_es_alias.c"
