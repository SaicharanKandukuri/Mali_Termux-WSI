/*
 * gl_spirv.c - included by gl_es_emul.c, AFTER the `static void cd_note(...)`
 * declaration and BEFORE `GLC void glShaderSource`.
 *
 * GL_ARB_gl_spirv emulated over Mali ES 3.2 (SPIRV-Cross C API):
 *   glShaderBinary(GL_SHADER_BINARY_FORMAT_SPIR_V)  -> stores the SPIR-V module
 *   glSpecializeShader / glSpecializeShaderARB      -> SPIR-V -> ESSL 3.20 + glCompileShader
 *   Other binary formats are forwarded to the native driver.
 * Debug: GLX_SHADER_DUMP=1 prints the generated ESSL on stderr.
 */

#include <spirv_cross/spirv_cross_c.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

/* defined elsewhere in the shim; forward declaration so include order is irrelevant */
static void cd_note(unsigned sh, int n);

#define SPV_FMT_SPIRV 0x9551
#define SPV_MAGIC     0x07230203u

typedef void (*F_shbin)(int, const unsigned*, unsigned, const void*, int);
typedef void (*F_spv_gsiv)(unsigned, unsigned, int*);

/* ---------- Per-shader SPIR-V storage ---------- */
typedef struct { unsigned id; uint32_t* w; size_t n; } spv_ent;
static spv_ent*        spv_tab;
static int             spv_cnt, spv_cap;
static pthread_mutex_t spv_mu = PTHREAD_MUTEX_INITIALIZER;

static void spv_put(unsigned id, const void* bin, size_t bytes) {
    uint32_t* w = malloc(bytes);
    if (!w) return;
    memcpy(w, bin, bytes);
    pthread_mutex_lock(&spv_mu);
    int i;
    for (i = 0; i < spv_cnt; i++) if (spv_tab[i].id == id) break;
    if (i == spv_cnt) {
        if (spv_cnt == spv_cap) {
            int nc = spv_cap ? spv_cap * 2 : 64;
            spv_ent* t = realloc(spv_tab, (size_t)nc * sizeof *t);
            if (!t) { pthread_mutex_unlock(&spv_mu); free(w); return; }
            spv_tab = t; spv_cap = nc;
        }
        spv_cnt++;
    } else {
        free(spv_tab[i].w);
    }
    spv_tab[i].id = id; spv_tab[i].w = w; spv_tab[i].n = bytes / 4;
    pthread_mutex_unlock(&spv_mu);
}

/* Returns a malloc'd copy (or NULL). */
static uint32_t* spv_get(unsigned id, size_t* n) {
    uint32_t* r = NULL;
    pthread_mutex_lock(&spv_mu);
    for (int i = 0; i < spv_cnt; i++)
        if (spv_tab[i].id == id) {
            r = malloc(spv_tab[i].n * 4);
            if (r) { memcpy(r, spv_tab[i].w, spv_tab[i].n * 4); *n = spv_tab[i].n; }
            break;
        }
    pthread_mutex_unlock(&spv_mu);
    return r;
}

/* Optional: call from your glDeleteShader to free the stored module. */
__attribute__((unused))
static void spv_forget(unsigned id) {
    pthread_mutex_lock(&spv_mu);
    for (int i = 0; i < spv_cnt; i++)
        if (spv_tab[i].id == id) {
            free(spv_tab[i].w);
            spv_tab[i] = spv_tab[--spv_cnt];
            break;
        }
    pthread_mutex_unlock(&spv_mu);
}

/* ---------- SPIRV-Cross helpers ---------- */
typedef struct { char* buf; size_t size; } spv_err;

static void spv_err_cb(void* ud, const char* msg) {
    spv_err* e = (spv_err*)ud;
    if (e && e->buf && e->size) snprintf(e->buf, e->size, "%s", msg ? msg : "unknown error");
}

static void spv_strip_type(spvc_compiler c, spvc_resources r, spvc_resource_type t) {
    const spvc_reflected_resource* l = NULL; size_t n = 0;
    if (spvc_resources_get_resource_list_for_type(r, t, &l, &n) != SPVC_SUCCESS) return;
    for (size_t i = 0; i < n; i++)
        spvc_compiler_unset_decoration(c, l[i].id, SpvDecorationDescriptorSet);
}

static void spv_strip_sets(spvc_compiler c) {
    spvc_resources r = NULL;
    if (spvc_compiler_create_shader_resources(c, &r) != SPVC_SUCCESS) return;
    spv_strip_type(c, r, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER);
    spv_strip_type(c, r, SPVC_RESOURCE_TYPE_STORAGE_BUFFER);
    spv_strip_type(c, r, SPVC_RESOURCE_TYPE_SAMPLED_IMAGE);
    spv_strip_type(c, r, SPVC_RESOURCE_TYPE_SEPARATE_IMAGE);
    spv_strip_type(c, r, SPVC_RESOURCE_TYPE_SEPARATE_SAMPLERS);
    spv_strip_type(c, r, SPVC_RESOURCE_TYPE_STORAGE_IMAGE);
}

/* GL shader type enum -> SPIR-V execution model (-1 = unknown) */
static int spv_model_for(int gltype) {
    switch (gltype) {
    case 0x8B31: return SpvExecutionModelVertex;
    case 0x8B30: return SpvExecutionModelFragment;
    case 0x91B9: return SpvExecutionModelGLCompute;
    case 0x8DD9: return SpvExecutionModelGeometry;
    case 0x8E88: return SpvExecutionModelTessellationControl;
    case 0x8E87: return SpvExecutionModelTessellationEvaluation;
    default:     return -1;
    }
}

/* SPIR-V -> ESSL 3.20. Returns malloc'd string or NULL (message in err). */
static char* spv_to_es(const uint32_t* w, size_t n, int model, const char* entry,
                       unsigned nsc, const unsigned* idx, const unsigned* val,
                       char* err, size_t es) {
    spvc_context          ctx = NULL;
    spvc_parsed_ir        ir  = NULL;
    spvc_compiler         comp = NULL;
    spvc_compiler_options opt = NULL;
    const char*           src = NULL;
    char*                 out = NULL;
    spv_err               ec  = { err, es };

    if (err && es) err[0] = 0;
    if (spvc_context_create(&ctx) != SPVC_SUCCESS) return NULL;
    spvc_context_set_error_callback(ctx, spv_err_cb, &ec);

    if (spvc_context_parse_spirv(ctx, (const SpvId*)w, n, &ir) != SPVC_SUCCESS) goto done;
    if (spvc_context_create_compiler(ctx, SPVC_BACKEND_GLSL, ir,
                                     SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &comp) != SPVC_SUCCESS)
        goto done;

    if (model < 0) model = (int)spvc_compiler_get_execution_model(comp);
    if (spvc_compiler_set_entry_point(comp, entry ? entry : "main", (SpvExecutionModel)model)
        != SPVC_SUCCESS)
        goto done;

    /* Specialization constants: raw 32-bit values (float/int/bool) */
    if (nsc && idx && val) {
        const spvc_specialization_constant* sc = NULL; size_t scn = 0;
        spvc_compiler_get_specialization_constants(comp, &sc, &scn);
        for (unsigned k = 0; k < nsc; k++)
            for (size_t j = 0; j < scn; j++)
                if (sc[j].constant_id == idx[k]) {
                    spvc_constant c = spvc_compiler_get_constant_handle(comp, sc[j].id);
                    if (c) spvc_constant_set_scalar_u32(c, 0, 0, val[k]);
                }
    }

    if (spvc_compiler_create_compiler_options(comp, &opt) != SPVC_SUCCESS) goto done;
    spvc_compiler_options_set_uint(opt, SPVC_COMPILER_OPTION_GLSL_VERSION, 320);
    spvc_compiler_options_set_bool(opt, SPVC_COMPILER_OPTION_GLSL_ES, SPVC_TRUE);
    spvc_compiler_options_set_bool(opt, SPVC_COMPILER_OPTION_GLSL_ES_DEFAULT_FLOAT_PRECISION_HIGHP, SPVC_TRUE);
    spvc_compiler_options_set_bool(opt, SPVC_COMPILER_OPTION_GLSL_ES_DEFAULT_INT_PRECISION_HIGHP, SPVC_TRUE);
    /* GL clip space already [-1,1]; clip-control is handled by the shim (xl_clip) */
    spvc_compiler_options_set_bool(opt, SPVC_COMPILER_OPTION_FLIP_VERTEX_Y, SPVC_FALSE);
    spvc_compiler_options_set_bool(opt, SPVC_COMPILER_OPTION_FIXUP_DEPTH_CONVENTION, SPVC_FALSE);
    spvc_compiler_options_set_bool(opt, SPVC_COMPILER_OPTION_GLSL_ENABLE_420PACK_EXTENSION, SPVC_FALSE);
    if (spvc_compiler_install_compiler_options(comp, opt) != SPVC_SUCCESS) goto done;

    if (spvc_compiler_build_combined_image_samplers(comp) != SPVC_SUCCESS) goto done;
    spv_strip_sets(comp);

    if (spvc_compiler_compile(comp, &src) != SPVC_SUCCESS) goto done;

    size_t l = strlen(src);
    out = malloc(l + 1);
    if (out) memcpy(out, src, l + 1);

done:
    spvc_context_destroy(ctx);
    return out;
}

/* ---------- GL entry points ---------- */
GLC void glShaderBinary(int count, const unsigned* shaders, unsigned fmt, const void* bin, int len) {
    if (fmt != SPV_FMT_SPIRV) {
        RP(glShaderBinary, F_shbin)(count, shaders, fmt, bin, len);
        return;
    }
    if (!bin || len < 20 || (len & 3) || *(const uint32_t*)bin != SPV_MAGIC) {
        if (gl_emul_debug_enabled())
            fprintf(stderr, "[spirv] glShaderBinary: invalid SPIR-V module (len=%d)\n", len);
        return;
    }
    for (int i = 0; i < count; i++) spv_put(shaders[i], bin, (size_t)len);
    if (gl_emul_debug_enabled())
        fprintf(stderr, "[spirv] stored %d byte module for %d shader(s)\n", len, count);
}

GLC void glSpecializeShader(unsigned sh, const char* entry, unsigned nsc,
                            const unsigned* idx, const unsigned* val) {
    size_t n = 0;
    uint32_t* w = spv_get(sh, &n);
    char err[1024];
    char* src = NULL;

    if (w) {
        int type = 0;
        RP(glGetShaderiv, F_spv_gsiv)(sh, 0x8B4F, &type);   /* GL_SHADER_TYPE */
        src = spv_to_es(w, n, spv_model_for(type), entry, nsc, idx, val, err, sizeof err);
        free(w);
        if (!src)
            fprintf(stderr, "[spirv] shader %u: SPIRV-Cross failed: %s\n", sh, err[0] ? err : "unknown");
    } else {
        fprintf(stderr, "[spirv] glSpecializeShader(%u): no SPIR-V module loaded\n", sh);
    }

    /* On failure the driver gets an #error source, so COMPILE_STATUS = false */
    const char* s = src ? src : "#version 320 es\n#error spirv_conversion_failed\n";

    if (getenv("GLX_SHADER_DUMP")) fprintf(stderr, "[glsl] spirv-cross\n%s\n", s);

    cd_note(sh, 0);
    dsb_note(sh, 0);
    sh_store(sh, NULL);
    sh_tr_store(sh, NULL);

    RP(glShaderSource, F_shsrc)(sh, 1, &s, NULL);
    RP(glCompileShader, F_ui)(sh);
    free(src);
}

GLC void glSpecializeShaderARB(unsigned sh, const char* entry, unsigned nsc,
                               const unsigned* idx, const unsigned* val) {
    glSpecializeShader(sh, entry, nsc, idx, val);
}



/* -------------------------------------------------------------------------
 * Fast desktop-GLSL -> SPIR-V -> ESSL 3.20 path for Blender-style shaders.
 * glslang does real preprocessing/type checking and dead-code elimination;
 * SPIRV-Cross emits explicit casts, avoiding dozens of litfix retries.
 * glslang C++ wrapper is in gl_glslang.cpp; this file remains plain C.
 * Returns NULL on unsupported input so the legacy text translator handles it.
 * ------------------------------------------------------------------------- */
extern int glslang_compile_glsl(const char* src, int stage_kind,
                                unsigned** out_words, size_t* out_count,
                                char* err, size_t errsz);
extern int shader_spirv_optimize(const unsigned* words, size_t count,
                                 unsigned** out_words, size_t* out_count);

static int spv_idch_c(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static int spv_has_word_n(const char* s, size_t n, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= n; i++) {
        if (memcmp(s + i, w, wl)) continue;
        if (i && spv_idch_c(s[i - 1])) continue;
        if (i + wl < n && spv_idch_c(s[i + wl])) continue;
        return 1;
    }
    return 0;
}
static void spv_sb_id(gl_sb* b, const char* s, size_t l) {
    if (!l) return;
    if (l == 18 && !memcmp(s, "gl_BaseInstanceARB", 18)) { sb_put(b, "xl_BaseInstance", 15); return; }
    if (l == 16 && !memcmp(s, "gl_BaseVertexARB", 16)) { sb_put(b, "xl_BaseVertex", 13); return; }
    if (l == 12 && !memcmp(s, "gl_DrawIDARB", 12)) { sb_put(b, "0", 1); return; }
    sb_put(b, s, l);
}
static char* spv_prepare_source(const char* src, size_t n, int* need_bi, int* need_bv) {
    *need_bi = spv_has_word_n(src, n, "gl_BaseInstanceARB");
    *need_bv = spv_has_word_n(src, n, "gl_BaseVertexARB");
    gl_sb b = {0};
    for (size_t i = 0; i < n; ) {
        if (!spv_idch_c(src[i]) || (i && spv_idch_c(src[i - 1])) ||
            (src[i] >= '0' && src[i] <= '9')) {
            sb_put(&b, src + i, 1); i++; continue;
        }
        size_t j = i;
        while (j < n && spv_idch_c(src[j])) j++;
        spv_sb_id(&b, src + i, j - i);
        i = j;
    }
    if (!b.p) return NULL;
    char* a = b.p;
    size_t an = b.n;
    /* Insert uniform declarations after #version + leading #extension lines. */
    gl_sb o = {0};
    size_t pos = 0;
    if (an > 0) {
        while (pos < an && a[pos] != '\n') pos++;
        if (pos < an) pos++;
        size_t scan = pos;
        for (;;) {
            size_t e = scan;
            while (e < an && a[e] != '\n') e++;
            size_t q = scan;
            while (q < e && (a[q] == ' ' || a[q] == '\t')) q++;
            if (q + 10 <= e && !memcmp(a + q, "#extension", 10)) {
                scan = (e < an) ? e + 1 : an;
                continue;
            }
            pos = scan;
            break;
        }
    }
    sb_put(&o, a, pos);
    if (*need_bi) sb_put(&o, "uniform int xl_BaseInstance;\n", 29);
    if (*need_bv) sb_put(&o, "uniform int xl_BaseVertex;\n", 27);
    sb_put(&o, a + pos, an - pos);
    free(a);
    if (!o.p) return NULL;
    /* Map desktop image formats to formats accepted by SPIRV-Cross/ES. */
    size_t mn = 0;
    char* mapped = gl_fix_image_format_tokens(o.p, o.n, &mn);
    if (mapped) { free(o.p); return mapped; }
    return o.p;
}
/* SPIRV-Cross 0.68 maps sampler1DArray to sampler2DArray (matching the
 * shim's 1D_ARRAY -> 2D_ARRAY texture mapping) and correctly pads texelFetch/
 * texture coordinates, but its OpImageQuerySizeLod lowering for 1D arrays is
 * wrong: it emits `textureSize(s, lod).x` for the whole ivec2 result and then
 * appends the original swizzle, producing `.x.x` / `.x.y` (not valid ESSL) or
 * a scalar where an ivec2 was expected.  For a mapped sampler2DArray,
 * textureSize returns ivec3(width, 1, layers), so rewrite those patterns to
 * use width=.x and layers=.z. */
static int spv_collect_1darray_names(const char* raw, char names[][48], int max) {
    static const char* types[] = { "usampler1DArray", "isampler1DArray", "sampler1DArray" };
    int nn = 0;
    if (!raw) return 0;
    size_t n = strlen(raw);
    for (int t = 0; t < 3; t++) {
        size_t tl = strlen(types[t]);
        for (size_t i = 0; i + tl <= n; i++) {
            if (memcmp(raw + i, types[t], tl)) continue;
            if (i && spv_idch_c(raw[i - 1])) continue;
            if (i + tl < n && spv_idch_c(raw[i + tl])) continue;
            size_t j = i + tl;
            while (j < n && (raw[j] == ' ' || raw[j] == '\t' || raw[j] == '\n' || raw[j] == '\r')) j++;
            size_t b = j;
            while (j < n && spv_idch_c(raw[j])) j++;
            size_t l = j - b;
            if (l && l < 48) {
                int dup = 0;
                for (int k = 0; k < nn; k++)
                    if (strlen(names[k]) == l && !memcmp(names[k], raw + b, l)) { dup = 1; break; }
                if (!dup && nn < max) {
                    memcpy(names[nn], raw + b, l);
                    names[nn][l] = 0;
                    nn++;
                }
            }
            i = j;
        }
    }
    return nn;
}
static char* spv_fix_1darray_texsize(const char* es, const char* raw) {
    if (!es || !raw || !strstr(raw, "sampler1DArray")) return NULL;
    char names[64][48];
    int nn = spv_collect_1darray_names(raw, names, 64);
    if (!nn) return NULL;
    gl_sb o = {0};
    size_t n = strlen(es), last = 0;
    for (size_t i = 0; i + 11 <= n; ) {
        if (memcmp(es + i, "textureSize", 11) || (i && spv_idch_c(es[i - 1])) ||
            (i + 11 < n && spv_idch_c(es[i + 11]))) { i++; continue; }
        size_t j = i + 11;
        while (j < n && (es[j] == ' ' || es[j] == '\t')) j++;
        if (j >= n || es[j] != '(') { i = j; continue; }
        int depth = 0; size_t close = 0;
        for (size_t p = j; p < n; p++) {
            if (es[p] == '(') depth++;
            else if (es[p] == ')') { if (--depth == 0) { close = p; break; } }
        }
        if (!close) { i++; continue; }
        size_t ab = j + 1;
        while (ab < n && (es[ab] == ' ' || es[ab] == '\t')) ab++;
        size_t ae = ab;
        while (ae < n && spv_idch_c(es[ae])) ae++;
        int hit = 0;
        for (int k = 0; k < nn; k++) {
            size_t al = ae - ab;
            if (al == strlen(names[k]) && !memcmp(names[k], es + ab, al)) { hit = 1; break; }
        }
        if (!hit) { i = close + 1; continue; }
        size_t p = close + 1;
        if (p + 1 < n && es[p] == '.' && es[p + 1] == 'x') {
            size_t q = p + 2;
            if (q < n && es[q] == '.') {
                size_t sw = q + 1, swe = sw;
                while (swe < n && (es[swe] == 'x' || es[swe] == 'y' || es[swe] == 'z' || es[swe] == 'w')) swe++;
                int ok = swe > sw;
                for (size_t k = sw; ok && k < swe; k++)
                    if (es[k] != 'x' && es[k] != 'y') ok = 0;
                if (ok) {
                    sb_put(&o, es + last, close + 1 - last);
                    sb_put(&o, ".", 1);
                    for (size_t k = sw; k < swe; k++) sb_put(&o, es[k] == 'x' ? "x" : "z", 1);
                    last = swe;
                    i = swe;
                    continue;
                }
            } else if (q >= n || !spv_idch_c(es[q])) {
                /* Whole ivec2 result (no original swizzle): (width, layers). */
                sb_put(&o, es + last, close + 1 - last);
                sb_put(&o, ".xz", 3);
                last = q;
                i = q;
                continue;
            }
        }
        i = close + 1;
    }
    if (o.n == 0 && last == 0) { free(o.p); return NULL; }
    sb_put(&o, es + last, n - last);
    return o.p;
}

/* SPIRV-Cross emits const arrays as e.g. `const float a[16] = float[1](...)`;
 * Mali requires the constructor dimension to match the declared size. */
static char* spv_fix_array_ctors(const char* src) {
    size_t n = strlen(src);
    gl_sb o = {0};
    size_t last = 0;
    for (size_t i = 0; i < n; ) {
        if (src[i] != '[' || i + 2 >= n || src[i + 1] != '1' || src[i + 2] != ']') { i++; continue; }
        size_t p = i + 3;
        while (p < n && (src[p] == ' ' || src[p] == '\t')) p++;
        if (p >= n || src[p] != '(' || i == 0 || !spv_idch_c(src[i - 1])) { i++; continue; }
        size_t ts = i;
        while (ts > 0 && spv_idch_c(src[ts - 1])) ts--;
        if (ts == i) { i++; continue; }
        size_t eq = ts;
        while (eq > 0 && src[eq - 1] != '=' && src[eq - 1] != ';' &&
               src[eq - 1] != '{' && src[eq - 1] != '}') eq--;
        if (eq == 0 || src[eq - 1] != '=') { i++; continue; }
        size_t d = eq - 1;
        while (d > 0 && (src[d - 1] == ' ' || src[d - 1] == '\t' ||
                         src[d - 1] == '\n' || src[d - 1] == '\r')) d--;
        if (d == 0 || src[d - 1] != ']') { i++; continue; }
        size_t ds = d - 1;
        while (ds > 0 && src[ds - 1] != '[') ds--;
        if (ds == 0 || src[ds - 1] != '[') { i++; continue; }
        int okdig = 1;
        for (size_t k = ds; k + 1 < d; k++)
            if (!(src[k] >= '0' && src[k] <= '9')) { okdig = 0; break; }
        if (!okdig || d - ds - 1 == 0) { i++; continue; }
        if (d - ds - 1 == 1 && src[ds] == '1') { i += 3; continue; }
        sb_put(&o, src + last, i - last);
        sb_put(&o, "[", 1);
        sb_put(&o, src + ds, d - ds - 1);
        sb_put(&o, "]", 1);
        i += 3;
        last = i;
    }
    if (o.n == 0 && last == 0) { free(o.p); return strdup(src); }
    sb_put(&o, src + last, n - last);
    return o.p ? o.p : strdup("");
}

static char* spv_strip_block_instances_c(const char* src) {
    size_t n = strlen(src);
    char* work = strdup(src);
    if (!work) return NULL;
    char insts[64][48]; int ninst = 0;
    for (size_t i = 0; i < n; ) {
        int isu = i + 7 <= n && !memcmp(work + i, "uniform", 7) &&
                  (!i || !spv_idch_c(work[i - 1])) && (i + 7 == n || !spv_idch_c(work[i + 7]));
        int isb = i + 6 <= n && !memcmp(work + i, "buffer", 6) &&
                  (!i || !spv_idch_c(work[i - 1])) && (i + 6 == n || !spv_idch_c(work[i + 6]));
        if (!isu && !isb) { i++; continue; }
        size_t kw = isu ? 7 : 6;
        size_t b = i;
        while (b < n && work[b] != '{' && work[b] != ';') b++;
        if (b >= n || work[b] != '{') { i += kw; continue; }
        int depth = 0; size_t e = b;
        for (; e < n; e++) {
            if (work[e] == '{') depth++;
            else if (work[e] == '}' && --depth == 0) { e++; break; }
        }
        if (depth != 0) { i += kw; continue; }
        size_t p = e;
        while (p < n && (work[p] == ' ' || work[p] == '\t' || work[p] == '\n' || work[p] == '\r')) p++;
        size_t st = p;
        while (p < n && spv_idch_c(work[p])) p++;
        size_t il = p - st;
        size_t q = p;
        while (q < n && (work[q] == ' ' || work[q] == '\t' || work[q] == '\n' || work[q] == '\r')) q++;
        if (il && il < 48 && q < n && work[q] == ';' && ninst < 64) {
            memcpy(insts[ninst], work + st, il); insts[ninst][il] = 0;
            int dup = 0;
            for (int k = 0; k < ninst; k++) if (!strcmp(insts[k], insts[ninst])) dup = 1;
            if (!dup) ninst++;
            memset(work + st, ' ', il);
        }
        i = e;
    }
    gl_sb out = {0};
    size_t i = 0;
    while (i < n) {
        int hit = 0;
        for (int k = 0; k < ninst; k++) {
            size_t il = strlen(insts[k]);
            if (i + il <= n && !memcmp(work + i, insts[k], il) &&
                (!i || !spv_idch_c(work[i - 1])) &&
                (i + il == n || !spv_idch_c(work[i + il]))) {
                size_t p = i + il;
                while (p < n && (work[p] == ' ' || work[p] == '\t')) p++;
                if (p < n && work[p] == '.') { i = p + 1; hit = 1; break; }
            }
        }
        if (hit) continue;
        sb_put(&out, work + i, 1);
        i++;
    }
    free(work);
    return out.p ? out.p : strdup("");
}
static char* spv_insert_after_ext(const char* src, const char* decl) {
    size_t n = strlen(src), pos = 0;
    if (n > 0) {
        while (pos < n && src[pos] != '\n') pos++;
        if (pos < n) pos++;
        size_t scan = pos;
        for (;;) {
            size_t e = scan;
            while (e < n && src[e] != '\n') e++;
            size_t q = scan;
            while (q < e && (src[q] == ' ' || src[q] == '\t')) q++;
            if (q + 10 <= e && !memcmp(src + q, "#extension", 10)) {
                scan = (e < n) ? e + 1 : n;
                continue;
            }
            pos = scan;
            break;
        }
    }
    size_t dl = strlen(decl);
    char* out = malloc(n + dl + 8);
    if (!out) return NULL;
    memcpy(out, src, pos);
    memcpy(out + pos, decl, dl);
    memcpy(out + pos + dl, src + pos, n - pos + 1);
    return out;
}

static void spv_strip_vclip_layout(char* b, size_t n) {
    for (size_t ls = 0; ls < n; ) {
        size_t le = ls;
        while (le < n && b[le] != '\n') le++;
        int has = 0;
        for (size_t i = ls; i + 14 <= le; i++)
            if (!memcmp(b + i, "vClipDistance_x", 15)) { has = 1; break; }
        if (has) {
            for (size_t i = ls; i + 6 <= le; i++) {
                if (!memcmp(b + i, "layout", 6)) {
                    size_t q = i + 6;
                    while (q < le && (b[q] == ' ' || b[q] == '\t')) q++;
                    if (q < le && b[q] == '(') {
                        size_t e = q + 1;
                        while (e < le && b[e] != ')') e++;
                        if (e < le) e++;
                        for (size_t z = i; z < e; z++) b[z] = ' ';
                    }
                    break;
                }
            }
        }
        ls = le < n ? le + 1 : le;
    }
}

static char* glsl_try_spirv_path(const char* src) {
    const char* dbg = getenv("GLX_SPIRV_DEBUG");
    int stage_kind = -1, model = -1;
    double pf_a = pf_on() ? pf_now_ms() : 0.0;
    for (const char* p = src; *p; ) {
        const char* e = strchr(p, '\n');
        const char* q = p;
        while (q < (e ? e : p + strlen(p)) && (*q == ' ' || *q == '\t')) q++;
        if (*q == '#') {
            q++;
            while (*q == ' ' || *q == '\t') q++;
            if (!strncmp(q, "define", 6)) {
                q += 6;
                while (*q == ' ' || *q == '\t') q++;
                if (!strncmp(q, "GPU_VERTEX_SHADER", 17) && !spv_idch_c(q[17])) { stage_kind = 0; model = SpvExecutionModelVertex; break; }
                if (!strncmp(q, "GPU_FRAGMENT_SHADER", 19) && !spv_idch_c(q[19])) { stage_kind = 1; model = SpvExecutionModelFragment; break; }
                if (!strncmp(q, "GPU_COMPUTE_SHADER", 18) && !spv_idch_c(q[18])) { stage_kind = 2; model = SpvExecutionModelGLCompute; break; }
            }
        }
        if (!e) break;
        p = e + 1;
    }
    pf_stage_kind = stage_kind;
    if (stage_kind < 0) return NULL;
    size_t n = strlen(src);
    int cd_n = 0;
    double pf_d = 0.0;
    const char* optenv = getenv("GLX_SPIRV_OPT");
    int do_opt = !(optenv && optenv[0] == '0');
    int maximg = gl_max_image_uniforms_for(src);
    char cache_dir[384] = {0};
    const char* cenv = getenv("MALI_GLSL_CACHE");
    if (!(cenv && cenv[0] == '0')) {
        const char* cd = getenv("MALI_GLSL_CACHE_DIR");
        if (!cd || !cd[0]) {
            const char* home = getenv("HOME");
            if (home && home[0]) { snprintf(cache_dir, sizeof cache_dir, "%s/.cache/mali-shader-cache", home); cd = cache_dir; }
        }
        if (cd && cd[0]) {
            static int mk;
            if (!mk) { mkdir(cd, 0700); mk = 1; }
            snprintf(cache_dir, sizeof cache_dir, "%s", cd);
        } else cache_dir[0] = 0;
    }
    /* Cache the final SPIRV-Cross ESSL text keyed by the raw shader source.
     * This skips source preparation, glslang, optimization and cross on warm
     * starts while the post-translation metadata (image decls, clip distance,
     * dual-source blending) is still rebuilt below as on a cold translate. */
    static const unsigned CROSS_CACHE_VER = 4;
    unsigned long long hraw = 1469598103934665603ULL;
    for (const unsigned char* q = (const unsigned char*)src; *q; q++) { hraw ^= *q; hraw *= 1099511628211ULL; }
    hraw ^= (unsigned long long)stage_kind * 1099511628211ULL;
    hraw ^= (unsigned long long)do_opt * 0x9e3779b97f4a7c15ULL;
    hraw ^= (unsigned long long)maximg * 0xbf58476d1ce4e5b9ULL;
    hraw ^= (unsigned long long)CROSS_CACHE_VER * 0x94d049bb133111ebULL;
    char cross_path[520] = {0};
    if (cache_dir[0])
        snprintf(cross_path, sizeof cross_path, "%s/%016llx_%d.cch", cache_dir, hraw, stage_kind);
    char* es = NULL;
    if (cross_path[0]) {
        FILE* cf = fopen(cross_path, "rb");
        if (cf) {
            uint32_t hd[8];
            if (fread(hd, sizeof hd, 1, cf) == 1 &&
                hd[0] == 0x47534331u && hd[1] == (uint32_t)stage_kind &&
                hd[2] == (uint32_t)do_opt && hd[3] == (uint32_t)maximg &&
                hd[4] == CROSS_CACHE_VER && hd[5] > 0 && hd[5] < (1u << 28)) {
                size_t ln = hd[5];
                char* buf = malloc(ln + 1);
                if (buf && fread(buf, 1, ln, cf) == ln) { buf[ln] = 0; es = buf; cd_n = (int)hd[6]; }
                else free(buf);
            }
            fclose(cf);
        }
        if (es) {
            char* fx = spv_fix_1darray_texsize(es, src);
            if (fx) { free(es); es = fx; }
        }
    }
    double pf_b = 0.0, pf_c = 0.0;
    if (!es) {
        int need_bi = 0, need_bv = 0;
        char* prep = spv_prepare_source(src, n, &need_bi, &need_bv);
        if (!prep) return NULL;
        if (stage_kind == 0 && spv_has_word_n(prep, strlen(prep), "gl_ClipDistance")) {
            cd_n = cd_apply(prep, strlen(prep));
            if (cd_n > 0) {
                char decl[80];
                snprintf(decl, sizeof decl, "out float vClipDistance_x[%d];\n", cd_n);
                char* ins = spv_insert_after_ext(prep, decl);
                free(prep);
                prep = ins;
                if (!prep) return NULL;
            }
        }
        pf_b = pf_on() ? pf_now_ms() : 0.0;
        if (pf_on()) pf_prep_ms = pf_b - pf_a;
        /* Persistent cache of optimized SPIR-V modules keyed by prepared source. */
        unsigned long long h = 1469598103934665603ULL;
        for (const unsigned char* q = (const unsigned char*)prep; *q; q++) { h ^= *q; h *= 1099511628211ULL; }
        h ^= (unsigned long long)stage_kind + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        /* Bump when the SPIR-V optimization pass list changes. */
        h ^= 3ULL * 0xbf58476d1ce4e5b9ULL;
        char cache_path[512] = {0};
        if (cache_dir[0])
            snprintf(cache_path, sizeof cache_path, "%s/%016llx_%d.spv", cache_dir, h, stage_kind);
        unsigned* words = NULL; size_t nw = 0; char err[1024] = {0};
        int cache_hit = 0;
        if (cache_path[0]) {
            FILE* cf = fopen(cache_path, "rb");
            if (cf) {
                uint32_t hd[4];
                if (fread(hd, sizeof hd, 1, cf) == 1 && hd[0] == 0x47534c31u && hd[1] == (uint32_t)stage_kind && hd[2] == (uint32_t)do_opt && hd[3] > 0) {
                    nw = hd[3];
                    words = (unsigned*)malloc(nw * 4);
                    if (words && fread(words, 4, nw, cf) == nw) cache_hit = 1;
                    else { free(words); words = NULL; nw = 0; }
                }
                fclose(cf);
            }
        }
        pf_c = pf_on() ? pf_now_ms() : 0.0;
        if (!cache_hit) {
            int rc = glslang_compile_glsl(prep, stage_kind, &words, &nw, err, sizeof err);
            pf_c = pf_on() ? pf_now_ms() : 0.0;
            if (pf_on()) pf_glslang_ms = pf_c - pf_b;
            if (rc != 0 || !words || !nw) {
                free(prep);
                if (dbg) fprintf(stderr, "[spirv-src] glslang failed: %s\n", err);
                return NULL;
            }
        } else {
            pf_c = pf_b;
        }
        free(prep);
        if (pf_on()) pf_glslang_ms = cache_hit ? 0.0 : (pf_c - pf_b);
        double pf_o0 = pf_on() ? pf_now_ms() : 0.0;
        if (do_opt && !cache_hit) {
            unsigned* ow = NULL; size_t onw = 0;
            if (shader_spirv_optimize(words, nw, &ow, &onw) == 0 && ow && onw) {
                free(words); words = ow; nw = onw;
            } else {
                free(ow);
            }
        }
        double pf_o1 = pf_on() ? pf_now_ms() : 0.0;
        if (pf_on()) pf_opt_ms = cache_hit ? 0.0 : (pf_o1 - pf_o0);
        if (!cache_hit && cache_path[0] && words && nw) {
            char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp%d", cache_path, (int)getpid());
            FILE* cf = fopen(tmp, "wb");
            if (cf) {
                uint32_t hd[4] = {0x47534c31u, (uint32_t)stage_kind, (uint32_t)do_opt, (uint32_t)nw};
                int ok = fwrite(hd, sizeof hd, 1, cf) == 1 && fwrite(words, 4, nw, cf) == nw;
                if (fclose(cf) == 0 && ok) rename(tmp, cache_path); else remove(tmp);
            }
        }
        es = spv_to_es(words, nw, model, "main", 0, NULL, NULL, err, sizeof err);
        free(words);
        pf_d = pf_on() ? pf_now_ms() : 0.0;
        if (pf_on()) pf_cross_ms = pf_d - pf_o1;
        if (!es) { if (dbg) fprintf(stderr, "[spirv-src] cross failed: %s\n", err); return NULL; }
        {
            char* fx = spv_fix_1darray_texsize(es, src);
            if (fx) { free(es); es = fx; }
        }
        if (cross_path[0]) {
            size_t ln = strlen(es);
            if (ln < (1u << 28)) {
                char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp%d", cross_path, (int)getpid());
                FILE* cf = fopen(tmp, "wb");
                if (cf) {
                    uint32_t hd[8] = {0x47534331u, (uint32_t)stage_kind, (uint32_t)do_opt,
                                      (uint32_t)maximg, CROSS_CACHE_VER, (uint32_t)ln,
                                      (uint32_t)cd_n, 0};
                    int ok = fwrite(hd, sizeof hd, 1, cf) == 1 && fwrite(es, 1, ln, cf) == ln;
                    if (fclose(cf) == 0 && ok) rename(tmp, cross_path); else remove(tmp);
                }
            }
        }
    } else {
        pf_d = pf_on() ? pf_now_ms() : 0.0;
    }
    if (strstr(es, "gl_ClipDistance") || strstr(es, "gl_CullDistance") ||
        strstr(es, "gl_ViewportIndex") || strstr(es, "gl_FragData") ||
        strstr(es, "gl_FragColor") || strstr(es, "gl_SecondaryFragColor") ||
        strstr(es, "sampler1D") || strstr(es, "sampler2DRect") ||
        strstr(es, "texture2DRect") || strstr(es, "texture1D")) {
        if (dbg) fprintf(stderr, "[spirv-src] unsupported output -> fallback\n");
        free(es); return NULL;
    }
    const char* nl = strchr(es, '\n');
    char* body = strdup(nl ? nl + 1 : "");
    free(es);
    if (!body) return NULL;
    char* canon = spv_strip_block_instances_c(body);
    free(body);
    if (!canon) return NULL;
    body = canon;
    size_t bn = strlen(body);
    if (cd_n > 0) spv_strip_vclip_layout(body, bn);
    gl_sb ext = {0}, keep = {0};
    for (size_t i = 0; i < bn; ) {
        size_t e = i;
        while (e < bn && body[e] != '\n') e++;
        size_t line_end = (e < bn) ? e + 1 : e;
        size_t q = i;
        while (q < e && (body[q] == ' ' || body[q] == '\t')) q++;
        if (q + 10 <= e && !memcmp(body + q, "#extension", 10)) {
            if (memmem(body + q, e - q, "GL_NV_shader_noperspective_interpolation", 40) ||
                memmem(body + q, e - q, "GL_EXT_conservative_depth", 25))
                ; /* unsupported by Mali; noperspective is blanked below */
            else
                sb_put(&ext, body + i, line_end - i);
        } else if (q + 9 <= e && !memcmp(body + q, "precision", 9)) {
            ; /* our header sets highp defaults for every type */
        } else sb_put(&keep, body + i, line_end - i);
        i = line_end;
    }
    if (keep.p) {
        free(body);
        body = keep.p;
        bn = keep.n;
    } else {
        free(keep.p);
        body[0] = 0;
        bn = 0;
    }
    gl_blank_word(body, bn, "noperspective");
    gl_blank_word(body, bn, "smooth");
    gl_blank_word(body, bn, "highp");
    gl_blank_word(body, bn, "mediump");
    gl_blank_word(body, bn, "lowp");
    gl_strip_depth_layout(body, bn);
    bn = gl_strip_offset_layout(body, bn);
    { size_t vn = 0; char* vb = gv_virtualize_compute(body, bn, &vn); if (vb) { free(body); body = vb; bn = vn; } }
    { size_t ifn = 0; char* ifb = gl_fix_image_format_tokens(body, bn, &ifn);
      if (ifb) { free(body); body = ifb; bn = ifn; } }
    { size_t dfn = 0; char* df = gl_add_default_image_formats(body, bn, &dfn);
      if (df) { free(body); body = df; bn = dfn; } }
    { size_t fmn = 0; char* fm = gl_fix_image_memory(body, bn, &fmn);
      if (fm) { free(body); body = fm; bn = fmn; }
      gl_record_image_decls(body, bn);
      int maximg2 = gl_max_image_uniforms_for(src);
      for (int pass = 0; pass < 32; pass++) {
          int icnt = gl_count_image_uniforms(body, bn);
          if (icnt <= maximg2) break;
          size_t cvn = 0; char* cv = gl_convert_image_to_sampler(body, bn, &cvn);
          if (!cv) break;
          if (gl_emul_debug_enabled()) fprintf(stderr, "[img-limit] images=%d -> lowered readonly image to sampler\n", icnt);
          free(body); body = cv; bn = cvn;
          gl_record_image_decls(body, bn);
      }
      if (gl_is_vertex_source(src)) bn = gl_strip_image_decls(body, bn);
      else { size_t ibn = 0; char* ib = gl_assign_image_bindings(body, bn, &ibn);
             if (ib) { free(body); body = ib; bn = ibn; } }
      size_t ain = 0; char* ai = gl_fix_array_initializers(body, bn, &ain);
      if (ai) { free(body); body = ai; bn = ain; }
      size_t uan = 0; char* ua = gl_fix_unsized_arrays(body, bn, &uan);
      if (ua) { free(body); body = ua; bn = uan; }
      size_t acn = 0; char* ac = gl_rewrite_atomic_counters(body, bn, &acn);
      if (ac) { free(body); body = ac; bn = acn; }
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
        }
    }
    if (gl_is_vertex_source(src)) bn = gl_strip_ssbo_vertex(body, bn);
    s1d_apply(body, bn);
    sx_apply(body, bn, sx_t2r, 3, sx_f2r, 0);
    sx_apply(body, bn, sx_t1a, 3, sx_f1a, 4);
    int cd = cd_apply(body, bn);
    if (cd) { if (dbg) fprintf(stderr, "[spirv-src] clip output -> fallback\n"); free(body); return NULL; }
    int dsb = 0;
    char dn0[48] = {0}, dn1[48] = {0};
    if (stage_kind == 1) {
        int dsb_ok = !strstr(src, "#define WR_VERTEX_SHADER");
        if (dsb_ok && strstr(src, "WR_FEATURE_DUAL_SOURCE_BLENDING") &&
            !strstr(src, "#define WR_FEATURE_DUAL_SOURCE_BLENDING"))
            dsb_ok = 0;
        if (dsb_ok) dsb = dsb_find(body, bn, dn0, dn1);
    }
    /* Emulate glClipControl (or the default desktop GL clip convention when
     * apps have already converted shaders for ZERO_TO_ONE) exactly like the
     * legacy translator: wrap vertex main() and apply the xl_clip uniform. */
    int cc_wrap = (stage_kind == 0 && gl_word(body, bn, "gl_Position") && gl_word(body, bn, "main"));
    if (cc_wrap) gl_rep_word(body, bn, "main", "xcc_");
    gl_last_cd = cd_n;
    gl_last_dsb = dsb;
    static const char prec[] =
        "#version 320 es\n"
        "precision highp float;\nprecision highp int;\n"
        "precision highp sampler2D;\nprecision highp samplerCube;\nprecision highp sampler3D;\n"
        "precision highp sampler2DArray;\nprecision highp sampler2DShadow;\nprecision highp samplerCubeShadow;\n"
        "precision highp sampler2DArrayShadow;\nprecision highp samplerCubeArray;\nprecision highp samplerCubeArrayShadow;\n"
        "precision highp samplerBuffer;\nprecision highp sampler2DMS;\nprecision highp sampler2DMSArray;\n"
        "precision highp isampler2D;\nprecision highp isampler3D;\nprecision highp isamplerCube;\n"
        "precision highp isampler2DArray;\nprecision highp isamplerBuffer;\nprecision highp isampler2DMS;\nprecision highp isampler2DMSArray;\n"
        "precision highp usampler2D;\nprecision highp usampler3D;\nprecision highp usamplerCube;\nprecision highp usampler2DArray;\n"
        "precision highp usamplerBuffer;\nprecision highp usampler2DMS;\nprecision highp usampler2DMSArray;\n"
        "precision highp image2D;\nprecision highp iimage2D;\nprecision highp uimage2D;\n"
        "precision highp image3D;\nprecision highp iimage3D;\nprecision highp uimage3D;\n"
        "precision highp image2DArray;\nprecision highp iimage2DArray;\nprecision highp uimage2DArray;\n"
        "precision highp imageCube;\nprecision highp iimageCube;\nprecision highp uimageCube;\n"
        "precision highp imageBuffer;\nprecision highp iimageBuffer;\nprecision highp uimageBuffer;\n";
    size_t pl = sizeof prec - 1;
    size_t en = ext.p ? ext.n : 0;
    const char vl[] = "#version 320 es\n";
    size_t vll = sizeof vl - 1;
    const char dsbext[] = "#extension GL_EXT_shader_framebuffer_fetch : require\n";
    const char dsbdef[] = "#define out inout\n";
    size_t exl = dsb ? sizeof dsbext - 1 : 0;
    size_t dfl = dsb ? sizeof dsbdef - 1 : 0;
    char cdinit[96] = {0};
    if (cd_n > 0)
        snprintf(cdinit, sizeof cdinit,
                 "for(int cdi=0;cdi<%d;cdi++)vClipDistance_x[cdi]=1.0;", cd_n);
    char cctail[384];
    size_t ccl = 0;
    if (cc_wrap) {
        char tmp[256];
        snprintf(tmp, sizeof tmp,
                 "\nuniform vec2 xl_clip;\n"
                 "void main(){%sxcc_();gl_Position.y*=1.0-2.0*xl_clip.x;"
                 "gl_Position.z+=xl_clip.y*(gl_Position.z-gl_Position.w);}\n", cdinit);
        ccl = strlen(tmp);
        if (ccl >= sizeof cctail) ccl = sizeof cctail - 1;
        memcpy(cctail, tmp, ccl);
    }
    size_t extra = (dsb ? 4096 : 0) + ccl;
    char* out = malloc(pl + en + bn + exl + dfl + extra + 64);
    if (!out) { free(body); free(ext.p); return NULL; }
    size_t on = 0;
    memcpy(out + on, vl, vll); on += vll;
    if (exl) { memcpy(out + on, dsbext, exl); on += exl; }
    if (en) { memcpy(out + on, ext.p, en); on += en; }
    memcpy(out + on, prec + vll, pl - vll); on += pl - vll;
    if (dfl) { memcpy(out + on, dsbdef, dfl); on += dfl; }
    memcpy(out + on, body, bn); on += bn;
    if (dsb) on += dsb_emit(out + on, dn0, dn1);
    if (cc_wrap) { memcpy(out + on, cctail, ccl); on += ccl; }
    out[on] = 0;
    free(ext.p);
    free(body);
    if (pf_on()) pf_post_ms = pf_now_ms() - pf_d;
    if (dbg) fprintf(stderr, "[spirv-src] translated %s %zu -> %zu bytes\n",
                      stage_kind == 0 ? "vert" : stage_kind == 1 ? "frag" : "comp", n, on);
    return out;
}
