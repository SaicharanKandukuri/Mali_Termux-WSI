/* GL_OES_texture_float_linear emulation (opt-in: ZF_FLOAT_LINEAR=1).
 *
 * The driver treats RGBA32F/RG32F/R32F/RGB32F textures with LINEAR filtering as incomplete.
 * The shim keeps such textures NEAREST in the driver, remembers the filter the application
 * asked for, and filters in the fragment shader instead (4 x texelFetch).
 * Limits: sampler2D only, ESSL 3.00+, fragment shaders, texture()/textureLod() with a
 * declared sampler uniform as first argument; no glGenerateMipmap on 32F textures. */
#define ZF_MAXTEX 65536
typedef struct { unsigned short min, mag, ws, wt; unsigned char init, f32; } zf_tex_t;
typedef struct { unsigned short min, mag, ws, wt; unsigned char init; } zf_smp_t;
typedef struct { int emu, minlin, maglin, mips, miplin, ws, wt; } zf_par;
static zf_tex_t zf_tex[ZF_MAXTEX];
static zf_smp_t zf_smp[4096];
static unsigned zf_unit_smp[32], zf_unit_drv[32], zf_aux[2];
static zf_par zf_eff[32];
static int zf_live, zf_dirty;

static int zf_fl_enabled(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("ZF_FLOAT_LINEAR"); v = e && e[0] == '1'; }
    return v;
}
static zf_tex_t *zf_tx(unsigned n) {
    if (!n || n >= ZF_MAXTEX) return NULL;
    zf_tex_t *t = &zf_tex[n];
    if (!t->init) { t->init = 1; t->min = 0x2702; t->mag = 0x2601; t->ws = t->wt = 0x2901; }
    return t;
}
static zf_smp_t *zf_sm(unsigned n) {
    if (!n || n >= 4096) return NULL;
    zf_smp_t *s = &zf_smp[n];
    if (!s->init) { s->init = 1; s->min = 0x2702; s->mag = 0x2601; s->ws = s->wt = 0x2901; }
    return s;
}
static void zf_params(unsigned minf, unsigned magf, unsigned ws, unsigned wt, zf_par *o) {
    o->minlin = minf == 0x2601 || minf == 0x2701 || minf == 0x2703;
    o->maglin = magf == 0x2601;
    o->mips = minf >= 0x2700 && minf <= 0x2703;
    o->miplin = minf == 0x2702 || minf == 0x2703;
    o->emu = o->minlin || o->maglin || o->miplin;
    o->ws = ws == 0x2901 ? 1 : ws == 0x8370 ? 2 : 0;
    o->wt = wt == 0x2901 ? 1 : wt == 0x8370 ? 2 : 0;
}
/* The texture must be bound (target 2D). Emulated textures get NEAREST filters in the driver. */
static void zf_apply_tex(const zf_tex_t *t) {
    zf_par p;
    void (*tp)(unsigned, unsigned, int) = ZF_P(glTexParameteri, void, (unsigned, unsigned, int));
    zf_params(t->min, t->mag, t->ws, t->wt, &p);
    if (t->f32 && p.emu) { tp(0x0DE1, 0x2801, p.mips ? 0x2700 : 0x2600); tp(0x0DE1, 0x2800, 0x2600); }
    else { tp(0x0DE1, 0x2801, t->min); tp(0x0DE1, 0x2800, t->mag); }
}

/* ---- hooks called from the existing texture wrappers ---- */
static int zf_fl_param(unsigned tgt, unsigned pn, int v) {
    if (!zf_fl_enabled() || tgt != 0x0DE1 || pn < 0x2800 || pn > 0x2803) return 0;
    zf_tex_t *t = zf_tx(tv_cur(tgt));
    if (!t) return 0;
    switch (pn) {
    case 0x2801: t->min = (unsigned short)v; break;
    case 0x2800: t->mag = (unsigned short)v; break;
    case 0x2802: t->ws = (unsigned short)v; break;
    default: t->wt = (unsigned short)v;
    }
    zf_dirty = 1;
    if (!t->f32 || pn >= 0x2802) return 0; /* wrap modes still reach the driver */
    zf_apply_tex(t);
    return 1;
}
static void zf_fl_bind(void) { zf_dirty = 1; }
static void zf_fl_delete(int n, const unsigned *names) {
    if (!zf_fl_enabled()) return;
    for (int i = 0; i < n; i++) if (names[i] < ZF_MAXTEX) memset(&zf_tex[names[i]], 0, sizeof zf_tex[0]);
    zf_dirty = 1;
}
static void zf_fl_format(unsigned tgt, unsigned ifmt) {
    if (!zf_fl_enabled() || tgt != 0x0DE1) return;
    zf_tex_t *t = zf_tx(tv_cur(tgt));
    if (!t) return;
    int was = t->f32;
    t->f32 = ifmt == 0x822E || ifmt == 0x8230 || ifmt == 0x8815 || ifmt == 0x8814;
    if (t->f32) zf_live = 1;
    if (t->f32 || was) { zf_apply_tex(t); zf_dirty = 1; }
}

/* ---- samplers: tracked here, forwarded unchanged ---- */
static void zf_smp_set(unsigned s, unsigned pn, int v) {
    zf_smp_t *p = zf_sm(s);
    if (!p || pn < 0x2800 || pn > 0x2803) return;
    switch (pn) {
    case 0x2801: p->min = (unsigned short)v; break;
    case 0x2800: p->mag = (unsigned short)v; break;
    case 0x2802: p->ws = (unsigned short)v; break;
    default: p->wt = (unsigned short)v;
    }
    zf_dirty = 1;
}
EXPORT void glBindSampler(unsigned u, unsigned s) {
    ZF_P(glBindSampler, void, (unsigned, unsigned))(u, s);
    if (u < 32) zf_unit_smp[u] = zf_unit_drv[u] = s;
    zf_dirty = 1;
}
EXPORT void glSamplerParameteri(unsigned s, unsigned pn, int v) {
    ZF_P(glSamplerParameteri, void, (unsigned, unsigned, int))(s, pn, v); zf_smp_set(s, pn, v);
}
EXPORT void glSamplerParameterf(unsigned s, unsigned pn, float v) {
    ZF_P(glSamplerParameterf, void, (unsigned, unsigned, float))(s, pn, v); zf_smp_set(s, pn, (int)v);
}
EXPORT void glSamplerParameteriv(unsigned s, unsigned pn, const int *v) {
    ZF_P(glSamplerParameteriv, void, (unsigned, unsigned, const int *))(s, pn, v); if (v) zf_smp_set(s, pn, v[0]);
}
EXPORT void glSamplerParameterfv(unsigned s, unsigned pn, const float *v) {
    ZF_P(glSamplerParameterfv, void, (unsigned, unsigned, const float *))(s, pn, v); if (v) zf_smp_set(s, pn, (int)v[0]);
}
EXPORT void glDeleteSamplers(int n, const unsigned *s) {
    ZF_P(glDeleteSamplers, void, (int, const unsigned *))(n, s);
    for (int i = 0; i < n; i++) {
        if (s[i] < 4096) memset(&zf_smp[s[i]], 0, sizeof zf_smp[0]);
        for (int u = 0; u < 32; u++) if (zf_unit_smp[u] == s[i]) zf_unit_smp[u] = zf_unit_drv[u] = 0;
    }
    zf_dirty = 1;
}
EXPORT void glUniform1i(int loc, int v) { ZF_P(glUniform1i, void, (int, int))(loc, v); zf_dirty = 1; }
EXPORT void glUniform1iv(int loc, int n, const int *v) { ZF_P(glUniform1iv, void, (int, int, const int *))(loc, n, v); zf_dirty = 1; }

/* ---- draw time: pick NEAREST aux samplers and push the per-sampler flags ---- */
static unsigned zf_aux_get(int mips) {
    if (!zf_aux[mips]) {
        void (*sp)(unsigned, unsigned, int) = ZF_P(glSamplerParameteri, void, (unsigned, unsigned, int));
        ZF_P(glGenSamplers, void, (int, unsigned *))(1, &zf_aux[mips]);
        sp(zf_aux[mips], 0x2801, mips ? 0x2700 : 0x2600);
        sp(zf_aux[mips], 0x2800, 0x2600);
    }
    return zf_aux[mips];
}
static void zf_flush(void) {
    zf_dirty = 0;
    for (unsigned u = 0; u < 32; u++) {
        zf_tex_t *t = zf_tx(tv_bound_name[u][0]);
        zf_par p;
        unsigned want = zf_unit_smp[u];
        memset(&p, 0, sizeof p);
        if (t && t->f32) {
            zf_smp_t *s = zf_sm(zf_unit_smp[u]);
            if (s) zf_params(s->min, s->mag, s->ws, s->wt, &p);
            else zf_params(t->min, t->mag, t->ws, t->wt, &p);
            if (p.emu && zf_unit_smp[u]) want = zf_aux_get(p.mips);
        }
        zf_eff[u] = p;
        if (want != zf_unit_drv[u]) { ZF_P(glBindSampler, void, (unsigned, unsigned))(u, want); zf_unit_drv[u] = want; }
    }
    unsigned pr = zf_st.prog;
    if (pr >= ZF_MAXPROG) return;
    for (int i = 0; i < zf_prog[pr].ns; i++) {
        struct zf_samp *z = &zf_prog[pr].s[i];
        int unit = 0;
        ZF_P(glGetUniformiv, void, (unsigned, int, int *))(pr, z->loc, &unit);
        if ((unsigned)unit >= 32) continue;
        const zf_par *e = &zf_eff[unit];
        int x = e->emu ? 1 | e->minlin << 1 | e->maglin << 2 | e->mips << 3 | e->miplin << 4 : 0;
        int key = x | e->ws << 8 | e->wt << 12;
        if (key != z->last) {
            ZF_P(glProgramUniform3i, void, (unsigned, int, int, int, int))(pr, z->fl, x, e->ws, e->wt);
            z->last = key;
        }
    }
}
#define ZF_FLUSH() do { if (zf_live && zf_dirty) zf_flush(); } while (0)
#define ZF_DRAW(name, ret_args, decl, call) \
    EXPORT void name decl { ZF_FLUSH(); void (*fn) ret_args = (void (*) ret_args)p_##name; if (fn) fn call; }
ZF_DRAW(glDrawArrays, (unsigned, int, int), (unsigned m, int f, int c), (m, f, c))
ZF_DRAW(glDrawElements, (unsigned, int, unsigned, const void *), (unsigned m, int c, unsigned t, const void *i), (m, c, t, i))
ZF_DRAW(glDrawArraysInstanced, (unsigned, int, int, int), (unsigned m, int f, int c, int n), (m, f, c, n))
ZF_DRAW(glDrawElementsInstanced, (unsigned, int, unsigned, const void *, int),
        (unsigned m, int c, unsigned t, const void *i, int n), (m, c, t, i, n))
ZF_DRAW(glDrawRangeElements, (unsigned, unsigned, unsigned, int, unsigned, const void *),
        (unsigned m, unsigned s, unsigned e, int c, unsigned t, const void *i), (m, s, e, c, t, i))
ZF_DRAW(glDrawArraysIndirect, (unsigned, const void *), (unsigned m, const void *i), (m, i))
ZF_DRAW(glDrawElementsIndirect, (unsigned, unsigned, const void *), (unsigned m, unsigned t, const void *i), (m, t, i))
ZF_DRAW(glDrawElementsBaseVertex, (unsigned, int, unsigned, const void *, int),
        (unsigned m, int c, unsigned t, const void *i, int b), (m, c, t, i, b))
ZF_DRAW(glDrawRangeElementsBaseVertex, (unsigned, unsigned, unsigned, int, unsigned, const void *, int),
        (unsigned m, unsigned s, unsigned e, int c, unsigned t, const void *i, int b), (m, s, e, c, t, i, b))
ZF_DRAW(glDrawElementsInstancedBaseVertex, (unsigned, int, unsigned, const void *, int, int),
        (unsigned m, int c, unsigned t, const void *i, int n, int b), (m, c, t, i, n, b))

/* ---- link time: remember the sampler2D uniforms that got a zf_fl_ flag ---- */
static void zf_flin_scan(unsigned p, int *ns, struct zf_samp **out) {
    int n = 0, k = 0;
    char name[128], flag[160];
    if (!zf_fl_enabled()) return;
    ZF_P(glGetProgramiv, void, (unsigned, unsigned, int *))(p, 0x8B86 /* ACTIVE_UNIFORMS */, &n);
    if (n <= 0) return;
    struct zf_samp *a = calloc(n, sizeof *a);
    for (int i = 0; i < n && a; i++) {
        int len = 0, size = 0;
        unsigned type = 0;
        ZF_P(glGetActiveUniform, void, (unsigned, unsigned, int, int *, int *, unsigned *, char *))(p, i, 128, &len, &size, &type, name);
        if (type != 0x8B5E /* SAMPLER_2D */ || size != 1 || strchr(name, '[') || !strncmp(name, "zf_", 3)) continue;
        snprintf(flag, sizeof flag, "zf_fl_%s", name);
        int loc = ZF_P(glGetUniformLocation, int, (unsigned, const char *))(p, name);
        int fl = ZF_P(glGetUniformLocation, int, (unsigned, const char *))(p, flag);
        if (loc >= 0 && fl >= 0) { a[k].loc = loc; a[k].fl = fl; k++; }
    }
    if (!k) { free(a); return; }
    *ns = k;
    *out = a;
}

/* ---- fragment shader rewrite ---- */
static const char ZF_FL_GLSL[] =
"highp int zf_mod(highp int i, highp int n) { return i - n * int(floor(float(i) / float(n))); }\n"
"highp int zf_wrap(highp int i, highp int n, highp int m) {\n"
"  if (m == 1) return zf_mod(i, n);\n"
"  if (m == 2) { highp int p = 2 * n; highp int k = zf_mod(i, p); return k < n ? k : p - 1 - k; }\n"
"  return clamp(i, 0, n - 1);\n}\n"
"highp vec4 zf_fetch(highp sampler2D s, highp ivec3 f, highp ivec2 i, highp ivec2 sz, highp int lv) {\n"
"  return texelFetch(s, ivec2(zf_wrap(i.x, sz.x, f.y), zf_wrap(i.y, sz.y, f.z)), lv);\n}\n"
"highp vec4 zf_lin(highp sampler2D s, highp ivec3 f, highp vec2 uv, highp int lv, bool lin) {\n"
"  highp ivec2 sz = textureSize(s, lv);\n"
"  highp vec2 p = uv * vec2(sz);\n"
"  if (!lin) return zf_fetch(s, f, ivec2(floor(p)), sz, lv);\n"
"  p -= 0.5;\n"
"  highp vec2 fl = floor(p);\n"
"  highp vec2 fr = p - fl;\n"
"  highp ivec2 i0 = ivec2(fl);\n"
"  return mix(mix(zf_fetch(s, f, i0, sz, lv), zf_fetch(s, f, i0 + ivec2(1, 0), sz, lv), fr.x),\n"
"             mix(zf_fetch(s, f, i0 + ivec2(0, 1), sz, lv), zf_fetch(s, f, i0 + ivec2(1, 1), sz, lv), fr.x), fr.y);\n}\n"
"highp vec4 zf_core(highp sampler2D s, highp ivec3 f, highp vec2 uv, highp float lod) {\n"
"  bool mn = lod > 0.0;\n"
"  bool lin = (f.x & (mn ? 2 : 4)) != 0;\n"
"  if ((f.x & 8) == 0 || !mn) return zf_lin(s, f, uv, 0, lin);\n"
"  highp ivec2 sz0 = textureSize(s, 0);\n"
"  highp int maxl = int(floor(log2(float(max(sz0.x, sz0.y)))));\n"
"  lod = min(lod, float(maxl));\n"
"  if ((f.x & 16) != 0) {\n"
"    highp int l0 = int(floor(lod));\n"
"    return mix(zf_lin(s, f, uv, l0, lin), zf_lin(s, f, uv, min(l0 + 1, maxl), lin), lod - float(l0));\n  }\n"
"  return zf_lin(s, f, uv, int(floor(lod + 0.5)), lin);\n}\n"
"highp vec4 zf_tex(highp sampler2D s, highp ivec3 f, highp vec2 uv) {\n"
"  if ((f.x & 1) == 0) return texture(s, uv);\n"
"  highp vec2 sz = vec2(textureSize(s, 0));\n"
"  highp vec2 dx = dFdx(uv * sz);\n"
"  highp vec2 dy = dFdy(uv * sz);\n"
"  highp float d = max(dot(dx, dx), dot(dy, dy));\n"
"  return zf_core(s, f, uv, d > 0.0 ? 0.5 * log2(d) : -1.0);\n}\n"
"highp vec4 zf_tex(highp sampler2D s, highp ivec3 f, highp vec2 uv, highp float bias) { return zf_tex(s, f, uv); }\n"
"highp vec4 zf_texLod(highp sampler2D s, highp ivec3 f, highp vec2 uv, highp float lod) {\n"
"  if ((f.x & 1) == 0) return textureLod(s, uv, lod);\n"
"  return zf_core(s, f, uv, lod);\n}\n";
static const char ZF_FL_PROTO[] =
"highp vec4 zf_tex(highp sampler2D s, highp ivec3 f, highp vec2 uv);\n"
"highp vec4 zf_tex(highp sampler2D s, highp ivec3 f, highp vec2 uv, highp float bias);\n"
"highp vec4 zf_texLod(highp sampler2D s, highp ivec3 f, highp vec2 uv, highp float lod);\n";

static int zf_isid(int c) { return isalnum((unsigned char)c) || c == '_'; }
static char *zf_rewrite_flin(const char *in) {
    char *s = strdup(in);
    char names[16][48];
    int nn = 0;
    zf_strip_comments(s);
    const char *ver = strstr(s, "#version");
    if (!ver || atoi(ver + 8) < 300) { free(s); return NULL; }
    for (char *p = s; (p = strstr(p, "uniform")); ) {
        char *e = strchr(p, ';'), *w = NULL;
        if ((p > s && zf_isid(p[-1])) || zf_isid(p[7])) { p += 7; continue; }
        if (!e) break;
        for (char *c = p; c < e; c++)
            if (!strncmp(c, "sampler2D", 9) && !zf_isid(c[-1]) && !zf_isid(c[9])) { w = c; break; }
        if (w && !memchr(p, '{', e - p)) {
            char *c = w + 9;
            while (c < e && nn < 16) {
                while (c < e && (isspace((unsigned char)*c) || *c == ',')) c++;
                char *b = c;
                while (c < e && zf_isid(*c)) c++;
                size_t len = c - b;
                if (!len) break;
                while (c < e && isspace((unsigned char)*c)) c++;
                int arr = c < e && *c == '[', dup = 0;
                for (int i = 0; i < nn; i++) if (strlen(names[i]) == len && !strncmp(names[i], b, len)) dup = 1;
                if (!arr && !dup && len < 48 && strncmp(b, "zf_", 3)) { memcpy(names[nn], b, len); names[nn++][len] = 0; }
                while (c < e && *c != ',') c++;
            }
        }
        p = e;
    }
    if (!nn) { free(s); return NULL; }
    size_t cap = strlen(s) * 2 + 4096, o = 0;
    char *r = malloc(cap);
    int hits = 0;
    for (const char *p = s; *p; ) {
        if ((isalpha((unsigned char)*p) || *p == '_') && (p == s || !zf_isid(p[-1]))) {
            const char *b = p;
            while (zf_isid(*p)) p++;
            size_t len = p - b;
            int tex = len == 7 && !strncmp(b, "texture", 7), lod = len == 10 && !strncmp(b, "textureLod", 10);
            if (tex || lod) {
                const char *q = p;
                while (isspace((unsigned char)*q)) q++;
                if (*q == '(') {
                    q++;
                    while (isspace((unsigned char)*q)) q++;
                    const char *nb = q;
                    while (zf_isid(*q)) q++;
                    size_t nl = q - nb;
                    const char *after = q;
                    while (isspace((unsigned char)*after)) after++;
                    int hit = 0;
                    for (int i = 0; i < nn; i++) if (strlen(names[i]) == nl && !strncmp(names[i], nb, nl)) hit = 1;
                    if (hit && *after == ',') {
                        o += sprintf(r + o, "%s(%.*s, zf_fl_%.*s,", lod ? "zf_texLod" : "zf_tex", (int)nl, nb, (int)nl, nb);
                        p = after + 1;
                        hits++;
                        continue;
                    }
                }
            }
            memcpy(r + o, b, len);
            o += len;
            continue;
        }
        r[o++] = *p++;
    }
    r[o] = 0;
    if (!hits) { free(s); free(r); return NULL; }
    size_t at = zf_decl_point(s);
    char decl[16 * 80 + sizeof ZF_FL_PROTO];
    int d = 0;
    for (int i = 0; i < nn; i++) d += sprintf(decl + d, "uniform highp ivec3 zf_fl_%s;\n", names[i]);
    d += sprintf(decl + d, "%s", ZF_FL_PROTO);
    char *out = malloc(o + d + sizeof ZF_FL_GLSL + 4);
    sprintf(out, "%.*s%s%s\n%s", (int)at, r, decl, r + at, ZF_FL_GLSL);
    free(s);
    free(r);
    return out;
}
