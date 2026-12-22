/* GL_EXT_blend_func_extended on top of GL_ARM_shader_framebuffer_fetch.
 * Limits: ESSL 3.00+ with layout(index = N) outputs; no gl_SecondaryFragColorEXT,
 * glBindFragDataLocation*, program pipelines or indexed blending; one context per thread. */
#ifdef GLES_CM_SHIM
static int zf_fl_enabled(void) { return 0; }
static int zf_fl_param(unsigned a, unsigned b, int c) { (void)a; (void)b; (void)c; return 0; }
static void zf_fl_bind(void) {}
static void zf_fl_delete(int n, const unsigned *t) { (void)n; (void)t; }
static void zf_fl_format(unsigned t, unsigned f) { (void)t; (void)f; }
static void *zf_blend_hook(const char *n) { (void)n; return NULL; }
static int zf_get(unsigned p, int *v) { (void)p; (void)v; return 0; }
static int zf_clip_enabled(void) { return 0; }
#else
#include <ctype.h>
static char *body_start(char *s) { /* first byte after the #version line */
    char *v = strstr(s, "#version");
    char *nl = v ? strchr(v, '\n') : NULL;
    return nl ? nl + 1 : NULL;
}
static int rename_main(char **src) {
    for (char *p = *src; (p = strstr(p, "void")); p += 4) {
        char *q = p + 4;
        if (!isspace((unsigned char)*q)) continue;
        while (isspace((unsigned char)*q)) q++;
        if (strncmp(q, "main", 4)) continue;
        char *e = q + 4;
        while (isspace((unsigned char)*e)) e++;
        if (*e != '(') continue;
        char *out = malloc(strlen(*src) + 16);
        sprintf(out, "%.*szf_user_main%s", (int)(q - *src), *src, q + 4);
        free(*src); *src = out;
        return 1;
    }
    return 0;
}
static char *join(char *src, const char *head, const char *tail) {
    char *b = body_start(src);
    char *out = malloc(strlen(src) + strlen(head) + strlen(tail) + 1);
    sprintf(out, "%.*s%s%s%s", (int)(b - src), src, head, b, tail);
    free(src);
    return out;
}
static const char *BLEND_GLSL =
"\nuniform bool zf_on; uniform highp int zf_srgb, zf_sa, zf_drgb, zf_da, zf_ergb, zf_ea; uniform mediump vec4 zf_cc;\n"
"layout(location = 0) out mediump vec4 zf_out;\n"
"mediump vec4 zf_f(highp int f, mediump vec4 s, mediump vec4 s1, mediump vec4 d) {\n"
"  if (f == 0) return vec4(0);\n  if (f == 1) return vec4(1);\n"
"  if (f == 0x300) return s;\n  if (f == 0x301) return 1.0 - s;\n"
"  if (f == 0x302) return s.aaaa;\n  if (f == 0x303) return 1.0 - s.aaaa;\n"
"  if (f == 0x304) return d.aaaa;\n  if (f == 0x305) return 1.0 - d.aaaa;\n"
"  if (f == 0x306) return d;\n  if (f == 0x307) return 1.0 - d;\n"
"  if (f == 0x308) return vec4(vec3(min(s.a, 1.0 - d.a)), 1.0);\n"
"  if (f == 0x8001) return zf_cc;\n  if (f == 0x8002) return 1.0 - zf_cc;\n"
"  if (f == 0x8003) return zf_cc.aaaa;\n  if (f == 0x8004) return 1.0 - zf_cc.aaaa;\n"
"  if (f == 0x88F9) return s1;\n  if (f == 0x88FA) return 1.0 - s1;\n"
"  if (f == 0x8589) return s1.aaaa;\n  if (f == 0x88FB) return 1.0 - s1.aaaa;\n"
"  return vec4(1);\n}\n"
"mediump vec4 zf_eq(highp int e, mediump vec4 s, mediump vec4 d, mediump vec4 sf, mediump vec4 df) {\n"
"  if (e == 0x8007) return min(s, d);\n  if (e == 0x8008) return max(s, d);\n"
"  if (e == 0x800A) return s * sf - d * df;\n  if (e == 0x800B) return d * df - s * sf;\n"
"  return s * sf + d * df;\n}\n";

static char *zf_rewrite_fs(const char *in) {
    char *s = strdup(in), name[2][64] = {"", ""};
    if (!body_start(s)) { free(s); return NULL; }
    for (char *p = s; (p = strstr(p, "layout")); p += 6) {
        char *close = strchr(p, ')'), *semi = close ? strchr(close, ';') : NULL;
        if (!semi) break;
        char *ix = strstr(p, "index");
        if (!ix || ix > close) continue;
        char *eq = strchr(ix, '=');
        if (!eq || eq > close) continue;
        int idx = atoi(eq + 1) != 0;
        char *e = semi;
        while (isspace((unsigned char)e[-1])) e--;
        char *b = e;
        while (isalnum((unsigned char)b[-1]) || b[-1] == '_') b--;
        if (e - b > 63) continue;
        snprintf(name[idx], 64, "%.*s", (int)(e - b), b);
        char decl[96]; /* replace in place with a global, so later #extension lines stay valid */
        int n = snprintf(decl, sizeof decl, "mediump vec4 %s;", name[idx]);
        memset(p, ' ', semi - p + 1);
        if (n <= semi - p + 1) memcpy(p, decl, n);
    }
    char *x = strstr(s, "#extension GL_EXT_blend_func_extended");
    if (x) while (*x && *x != '\n') *x++ = ' ';
    if (!name[0][0] || !name[1][0] || !rename_main(&s)) { free(s); return NULL; }
    char head[256], tail[1024];
    snprintf(head, sizeof head, "#extension GL_ARM_shader_framebuffer_fetch : require\n");
    snprintf(tail, sizeof tail, "%s"
        "void main() {\n  zf_user_main();\n"
        "  mediump vec4 s = clamp(%s, 0.0, 1.0), s1 = clamp(%s, 0.0, 1.0), d = gl_LastFragColorARM;\n"
        "  if (!zf_on) { zf_out = %s; return; }\n"
        "  zf_out.rgb = zf_eq(zf_ergb, s, d, zf_f(zf_srgb, s, s1, d), zf_f(zf_drgb, s, s1, d)).rgb;\n"
        "  zf_out.a = zf_eq(zf_ea, s, d, zf_f(zf_sa, s, s1, d), zf_f(zf_da, s, s1, d)).a;\n}\n",
        "", name[0], name[1], name[0]);
    char *t = malloc(strlen(BLEND_GLSL) + strlen(tail) + 1);
    strcat(strcpy(t, BLEND_GLSL), tail);
    s = join(s, head, t); /* assumes unorm target: inputs are clamped */
    free(t);
    return s;
}

/* ---- state tracking and wrappers ---- */
#define ZF_MAXPROG 8192
#define ZF_BLEND 0x0BE2
struct zf_samp { int loc, fl, last; };
typedef struct { int linked, clip, applied; int on, srgb, drgb, sa, da, ergb, ea, cc; int ns; struct zf_samp *s; } zf_locs;
static zf_locs zf_prog[ZF_MAXPROG]; /* linked != 0: emulated program */
static __thread struct {
    int enabled, sc, dc, sa, da, ec, ea;
    float cc[4];
    unsigned prog;
} zf_st = {0, 1, 0, 1, 0, 0x8006, 0x8006, {0, 0, 0, 0}, 0};

#define ZF_P(n, ret, args) ((ret (*) args)p_##n)

static int zf_emulated(void) { return zf_st.prog < ZF_MAXPROG && zf_prog[zf_st.prog].linked; }

/* Driver blending is off while an emulated program is bound; uniforms follow the app state. */
static void zf_sync(void) {
    int emu = zf_emulated();
    if (zf_st.enabled && !emu) ZF_P(glEnable, void, (unsigned))(ZF_BLEND);
    else ZF_P(glDisable, void, (unsigned))(ZF_BLEND);
    if (!emu) return;
    const zf_locs *l = &zf_prog[zf_st.prog];
    void (*u)(unsigned, int, int) = ZF_P(glProgramUniform1i, void, (unsigned, int, int));
    u(zf_st.prog, l->on, zf_st.enabled);
    u(zf_st.prog, l->srgb, zf_st.sc); u(zf_st.prog, l->drgb, zf_st.dc);
    u(zf_st.prog, l->sa, zf_st.sa);   u(zf_st.prog, l->da, zf_st.da);
    u(zf_st.prog, l->ergb, zf_st.ec); u(zf_st.prog, l->ea, zf_st.ea);
    if (l->cc >= 0)
        ZF_P(glProgramUniform4fv, void, (unsigned, int, int, const float *))(zf_st.prog, l->cc, 1, zf_st.cc);
}

/* ---- clip control ---- */
static __thread struct { unsigned origin, depth, front; } zf_clip = {0x8CA1, 0x935E, 0x0901};

static int zf_clip_enabled(void) { return !getenv("ZF_NO_CLIP_CONTROL"); }
static void zf_strip_comments(char *s) {
    while (*s) {
        if (s[0] == '/' && s[1] == '/') { while (*s && *s != '\n') *s++ = ' '; }
        else if (s[0] == '/' && s[1] == '*') {
            *s++ = ' '; *s++ = ' ';
            while (*s && !(s[0] == '*' && s[1] == '/')) { if (*s != '\n') *s = ' '; s++; }
            if (*s) { *s++ = ' '; *s++ = ' '; }
        } else s++;
    }
}
/* Offset after #version and every #extension line, outside any #if block. */
static size_t zf_decl_point(const char *s) {
    const char *last = strstr(s, "#version"), *p = s;
    while ((p = strstr(p, "#extension"))) { last = p; p += 10; }
    if (!last) return 0;
    int depth = 0;
    for (p = s; *p; ) {
        const char *nl = strchr(p, '\n'), *next = nl ? nl + 1 : p + strlen(p), *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '#') {
            q++;
            while (*q == ' ' || *q == '\t') q++;
            if (!strncmp(q, "if", 2)) depth++;
            else if (!strncmp(q, "endif", 5)) depth--;
        }
        if (next > last && depth <= 0) return next - s;
        p = next;
    }
    return 0;
}
/* The uniform defaults to 0 = no change, so only the last vertex stage is ever set. */
static char *zf_rewrite_clip(const char *in, const char *sfx, int gs) {
    char *s = strdup(in);
    zf_strip_comments(s);
    if (gs) {
        if (!strstr(s, "EmitVertex")) { free(s); return NULL; }
        for (char *p = s; (p = strstr(p, "EmitVertex")); p += 10) memcpy(p, "zf_EmitVtx", 10);
    } else if (!rename_main(&s)) { free(s); return NULL; }
    char *out = malloc(strlen(s) + 768);
    size_t at = gs ? zf_decl_point(s) : 0;
    int n = sprintf(out, "%.*s%s%s", (int)at, s, gs ? "void zf_EmitVtx();\n" : "", s + at);
    sprintf(out + n,
        "\nuniform highp vec2 zf_clip_%s;\n"
        "void zf_fix() {\n"
        "  gl_Position.y *= 1.0 - 2.0 * zf_clip_%s.x;\n"
        "  gl_Position.z = gl_Position.z * (1.0 + zf_clip_%s.y) - gl_Position.w * zf_clip_%s.y;\n}\n%s",
        sfx, sfx, sfx, sfx,
        gs ? "void zf_EmitVtx() { zf_fix(); EmitVertex(); }\n" : "void main() { zf_user_main(); zf_fix(); }\n");
    free(s);
    return out;
}
static void zf_clip_push(void) {
    if (zf_st.prog >= ZF_MAXPROG || !zf_prog[zf_st.prog].clip) return;
    zf_locs *l = &zf_prog[zf_st.prog];
    int up = zf_clip.origin == 0x8CA2, zto = zf_clip.depth == 0x935F, v = up | zto << 1;
    if (v == l->applied) return;
    ZF_P(glProgramUniform2f, void, (unsigned, int, float, float))(zf_st.prog, l->clip - 1, up, zto);
    l->applied = v;
}
static void zf_set_front(void) {
    unsigned m = zf_clip.front;
    if (zf_clip.origin == 0x8CA2) m = m == 0x0901 ? 0x0900 : 0x0901; /* CCW <-> CW */
    ZF_P(glFrontFace, void, (unsigned))(m);
}
EXPORT void glFrontFace(unsigned mode) {
    if (mode != 0x0900 && mode != 0x0901) { ZF_P(glFrontFace, void, (unsigned))(mode); return; }
    zf_clip.front = mode;
    zf_set_front();
}
EXPORT void glClipControlEXT(unsigned origin, unsigned depth) {
    if ((origin != 0x8CA1 && origin != 0x8CA2) || (depth != 0x935E && depth != 0x935F)) {
        ZF_P(glEnable, void, (unsigned))(0xFFFFFFFFu); /* raises GL_INVALID_ENUM */
        return;
    }
    zf_clip.origin = origin;
    zf_clip.depth = depth;
    zf_set_front();
    zf_clip_push();
}
static int zf_get(unsigned pname, int *v) {
    switch (pname) {
    case 0x935C: *v = zf_clip.origin; return 1;
    case 0x935D: *v = zf_clip.depth; return 1;
    case 0x0B46: *v = zf_clip.front; return 1;
    default: return 0;
    }
}

#include "zf_flin.inc"
static void zf_scan_program(unsigned p) {
    if (p >= ZF_MAXPROG) return;
    int ok = 0;
    free(zf_prog[p].s);
    zf_prog[p].s = NULL;
    zf_prog[p].ns = 0;
    zf_prog[p].linked = zf_prog[p].clip = 0;
    ZF_P(glGetProgramiv, void, (unsigned, unsigned, int *))(p, 0x8B82 /* LINK_STATUS */, &ok);
    if (!ok) return;
    int (*loc)(unsigned, const char *) = ZF_P(glGetUniformLocation, int, (unsigned, const char *));
    zf_locs l = {0, 0, 0, loc(p, "zf_on"), loc(p, "zf_srgb"), loc(p, "zf_drgb"), loc(p, "zf_sa"),
                 loc(p, "zf_da"), loc(p, "zf_ergb"), loc(p, "zf_ea"), loc(p, "zf_cc")};
    l.linked = l.on >= 0;
    int c = loc(p, "zf_clip_gs");
    if (c < 0) c = loc(p, "zf_clip_tes");
    if (c < 0) c = loc(p, "zf_clip_vs");
    l.clip = c + 1; /* 0 = none */
    zf_flin_scan(p, &l.ns, &l.s);
    zf_prog[p] = l;
    zf_dirty = 1;
    if (p == zf_st.prog) { zf_sync(); zf_clip_push(); }
}

EXPORT void glCompileShader(unsigned sh) {
    void (*get)(unsigned, unsigned, int *) = ZF_P(glGetShaderiv, void, (unsigned, unsigned, int *));
    int type = 0, len = 0;
    get(sh, 0x8B4F /* SHADER_TYPE */, &type);
    const char *sfx = type == 0x8B31 ? "vs" : type == 0x8DD9 ? "gs" : type == 0x8E87 ? "tes" : NULL;
    if (type == 0x8B30 /* FRAGMENT */ || (sfx && zf_clip_enabled())) get(sh, 0x8B88 /* SOURCE_LENGTH */, &len);
    char *src = len > 0 ? malloc(len) : NULL, *out = NULL;
    void (*set)(unsigned, int, const char *const *, const int *) =
        ZF_P(glShaderSource, void, (unsigned, int, const char *const *, const int *));
    if (src) {
        ZF_P(glGetShaderSource, void, (unsigned, int, int *, char *))(sh, len, NULL, src);
        if (sfx) out = zf_rewrite_clip(src, sfx, type == 0x8DD9);
        else {
            char *f1 = zf_fl_enabled() && strstr(src, "sampler2D") ? zf_rewrite_flin(src) : NULL;
            const char *base = f1 ? f1 : src;
            char *f2 = strstr(base, "index") ? zf_rewrite_fs(base) : NULL;
            if (f2) { free(f1); out = f2; } else out = f1;
        }
        if (out) { const char *c = out; set(sh, 1, &c, NULL); }
    }
    ZF_P(glCompileShader, void, (unsigned))(sh);
    if (out) {
        int ok = 0;
        get(sh, 0x8B81 /* COMPILE_STATUS */, &ok);
        if (!ok) { /* keep the application's own shader and error log */
            const char *c = src;
            set(sh, 1, &c, NULL);
            ZF_P(glCompileShader, void, (unsigned))(sh);
        }
    }
    free(out);
    free(src);
}
EXPORT void glLinkProgram(unsigned p) {
    ZF_P(glLinkProgram, void, (unsigned))(p);
    zf_scan_program(p);
}
EXPORT void glProgramBinary(unsigned p, unsigned fmt, const void *bin, int len) {
    ZF_P(glProgramBinary, void, (unsigned, unsigned, const void *, int))(p, fmt, bin, len);
    zf_scan_program(p);
}
EXPORT void glUseProgram(unsigned p) {
    ZF_P(glUseProgram, void, (unsigned))(p);
    int was = zf_emulated();
    zf_st.prog = p;
    zf_dirty = 1;
    if (was || zf_emulated()) zf_sync();
    zf_clip_push();
}
EXPORT void glEnable(unsigned cap) {
    if (cap == ZF_BLEND) { zf_st.enabled = 1; zf_sync(); return; }
    ZF_P(glEnable, void, (unsigned))(cap);
}
EXPORT void glDisable(unsigned cap) {
    if (cap == ZF_BLEND) { zf_st.enabled = 0; zf_sync(); return; }
    ZF_P(glDisable, void, (unsigned))(cap);
}
EXPORT unsigned char glIsEnabled(unsigned cap) {
    if (cap == ZF_BLEND) return zf_st.enabled;
    return ZF_P(glIsEnabled, unsigned char, (unsigned))(cap);
}
static int zf_src1(int f) { return f == 0x88F9 || f == 0x88FA || f == 0x8589 || f == 0x88FB; }
EXPORT void glBlendFuncSeparate(unsigned sc, unsigned dc, unsigned sa, unsigned da) {
    zf_st.sc = sc; zf_st.dc = dc; zf_st.sa = sa; zf_st.da = da;
    if (!zf_src1(sc) && !zf_src1(dc) && !zf_src1(sa) && !zf_src1(da)) /* driver rejects SRC1 */
        ZF_P(glBlendFuncSeparate, void, (unsigned, unsigned, unsigned, unsigned))(sc, dc, sa, da);
    if (zf_emulated()) zf_sync();
}
EXPORT void glBlendFunc(unsigned s, unsigned d) { glBlendFuncSeparate(s, d, s, d); }
EXPORT void glBlendEquationSeparate(unsigned c, unsigned a) {
    zf_st.ec = c; zf_st.ea = a;
    ZF_P(glBlendEquationSeparate, void, (unsigned, unsigned))(c, a);
    if (zf_emulated()) zf_sync();
}
EXPORT void glBlendEquation(unsigned m) { glBlendEquationSeparate(m, m); }
EXPORT void glBlendColor(float r, float g, float b, float a) {
    zf_st.cc[0] = r; zf_st.cc[1] = g; zf_st.cc[2] = b; zf_st.cc[3] = a;
    ZF_P(glBlendColor, void, (float, float, float, float))(r, g, b, a);
    if (zf_emulated()) zf_sync();
}
static void *zf_blend_hook(const char *n) {
#define H(f) if (!strcmp(n, #f)) return (void *)f;
    H(glCompileShader) H(glLinkProgram) H(glProgramBinary) H(glUseProgram) H(glEnable) H(glDisable)
    H(glIsEnabled) H(glBlendFunc) H(glBlendFuncSeparate) H(glBlendEquation)
    H(glBlendEquationSeparate) H(glBlendColor) H(glFrontFace) H(glClipControlEXT) H(glBindSampler) H(glSamplerParameteri) H(glSamplerParameterf)
    H(glSamplerParameteriv) H(glSamplerParameterfv) H(glDeleteSamplers) H(glUniform1i) H(glUniform1iv)
    H(glDrawArrays) H(glDrawElements) H(glDrawArraysInstanced) H(glDrawElementsInstanced) H(glDrawRangeElements)
    H(glDrawArraysIndirect) H(glDrawElementsIndirect) H(glDrawElementsBaseVertex) H(glDrawRangeElementsBaseVertex)
    H(glDrawElementsInstancedBaseVertex)
#undef H
    return NULL;
}
#endif
