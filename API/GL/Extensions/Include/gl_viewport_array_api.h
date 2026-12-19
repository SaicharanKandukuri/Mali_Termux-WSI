/* gl_viewport_array_api.h
 * API layer for GL_OES_viewport_array, on top of gl_viewport_array_emu.h (GS emulation, verified on Mali-G52).
 * It handles: OES entry points, interception of core calls (glViewport / glScissor / glDepthRangef /
 * GL_SCISSOR_TEST / state queries), patching shaders at link time, framebuffer size, and syncing the REAL GL
 * state (viewport / scissor / depth range) before draw/clear.
 *
 * NOT compiled against a real shim yet: only syntax-checked. See "WIRING" at the end of the file.
 *
 * Model:
 *   - Programs whose GS uses gl_ViewportIndex are "emulated": the GS+FS are patched at link time,
 *     the real viewport is (0,0,fbW,fbH), the real scissor is off, and the real depth range is 0..1.
 *   - All other programs are "native": the real state = viewport/scissor/depth of index 0.
 *   PreDraw/PreClear switch between the two modes (with a cache, so redundant calls are avoided).
 */
#ifndef GL_VIEWPORT_ARRAY_API_H
#define GL_VIEWPORT_ARRAY_API_H

/* Real GL calls go through VPAPI_R(fn). In a shim that exports the same names, define e.g.
 *   #define VPEMU_R(fn) real_##fn     (before the include) */
#ifndef VPEMU_R
#define VPEMU_R(fn) fn
#endif
#ifndef VPAPI_R
#define VPAPI_R(fn) VPEMU_R(fn)
#endif

#define VPEMU_NO_REAL_VIEWPORT
#include "gl_viewport_array_emu.h"
#include <stdio.h>

#ifndef VPAPI_NO_EGL
#include <EGL/egl.h>      /* default framebuffer size via eglQuerySurface */
#endif

/* tokens (OES values; GLES headers do not always have them) */
#ifndef GL_MAX_VIEWPORTS_OES
#define GL_MAX_VIEWPORTS_OES                  0x825B
#define GL_VIEWPORT_SUBPIXEL_BITS_OES         0x825C
#define GL_VIEWPORT_BOUNDS_RANGE_OES          0x825D
#define GL_VIEWPORT_INDEX_PROVOKING_VERTEX_OES 0x825F
#endif
#ifndef GL_UNDEFINED_VERTEX
#define GL_UNDEFINED_VERTEX                   0x8260
#endif

#define VPAPI_EXT_NAME "GL_OES_viewport_array"
#define VPAPI_MAXOBJ   65536

static char*         vpApi_src[VPAPI_MAXOBJ];      /* original source of each shader (from glShaderSource) */
static unsigned char vpApi_emu[VPAPI_MAXOBJ];      /* program uses emulation (GS patched) */
static unsigned      vpApi_applied[VPAPI_MAXOBJ];  /* state generation uploaded into the program's uniforms */

static struct {
    GLuint   prog;                 /* program in use (vpApi_OnUseProgram) */
    unsigned gen;                  /* state generation (increments on any change) */
    int      fbW, fbH, fbKnown;    /* framebuffer size; fbKnown=0 => learned from the app's glViewport */
    int      rvOk, rscOk, rstOk, rdOk;      /* validity of the real-state cache */
    GLint    rv[4], rsc[4];
    GLboolean rst;
    GLfloat  rd[2];
} vpApi = { 0, 1, 0, 0, 0, 0, 0, 0, 0, {0}, {0}, 0, {0} };

#define VPAPI_LOG(...) do { if (getenv("VPAPI_DEBUG")) { fprintf(stderr, "[vpapi] " __VA_ARGS__); } } while (0)

/* ================= initialization / framebuffer size ================= */

static void vpApi_InvalidateRealCache(void) { vpApi.rvOk = vpApi.rscOk = vpApi.rstOk = vpApi.rdOk = 0; }

/* Call once when the context is created/made current for the first time (initial state = window size). */
static void vpApi_Init(int W, int H)
{
    vpEmu_Init(W, H);
    vpApi.fbW = W; vpApi.fbH = H; vpApi.fbKnown = 1;
    vpApi.gen++;
    vpApi_InvalidateRealCache();
}

/* Real size of the current target (resize, glBindFramebuffer, attachment change). Does NOT reset the viewports. */
static void vpApi_SetFramebufferSize(int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (w != vpApi.fbW || h != vpApi.fbH) {
        vpApi.fbW = w; vpApi.fbH = h;
        vpEmu.fbW = (float)w; vpEmu.fbH = (float)h;
        vpApi.gen++;
    }
    vpApi.fbKnown = 1;
}

static void vpApi_LearnSize(int w, int h)     /* heuristic when the real size cannot be queried */
{
    if (w <= 0 || h <= 0) return;
    if (w != vpApi.fbW || h != vpApi.fbH) {
        vpApi.fbW = w; vpApi.fbH = h;
        vpEmu.fbW = (float)w; vpEmu.fbH = (float)h;
        vpApi.gen++;
    }
}

/* Queries the size of the current DRAW framebuffer. Returns 1 if determined.
 * Default FB: eglQuerySurface. FBO: renderbuffer on COLOR_ATTACHMENT0. Texture: not queried here (returns 0
 * and the size is learned from the app's glViewport(0,0,w,h) call). */
static int vpApi_RefreshFramebufferSize(void)
{
    GLint fb = 0;
    int w = 0, h = 0;
    VPAPI_R(glGetIntegerv)(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
    if (!fb) {
#ifndef VPAPI_NO_EGL
        EGLDisplay d = eglGetCurrentDisplay();
        EGLSurface s = eglGetCurrentSurface(EGL_DRAW);
        EGLint ew = 0, eh = 0;
        if (d != EGL_NO_DISPLAY && s != EGL_NO_SURFACE &&
            eglQuerySurface(d, s, EGL_WIDTH, &ew) && eglQuerySurface(d, s, EGL_HEIGHT, &eh)) { w = ew; h = eh; }
#endif
    } else {
        GLint type = 0, name = 0, old = 0;
        VPAPI_R(glGetFramebufferAttachmentParameteriv)(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                                       GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
        if (type == GL_RENDERBUFFER) {
            GLint rw = 0, rh = 0;
            VPAPI_R(glGetFramebufferAttachmentParameteriv)(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                                           GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
            VPAPI_R(glGetIntegerv)(GL_RENDERBUFFER_BINDING, &old);
            VPAPI_R(glBindRenderbuffer)(GL_RENDERBUFFER, (GLuint)name);
            VPAPI_R(glGetRenderbufferParameteriv)(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &rw);
            VPAPI_R(glGetRenderbufferParameteriv)(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &rh);
            VPAPI_R(glBindRenderbuffer)(GL_RENDERBUFFER, (GLuint)old);
            w = rw; h = rh;
        }
    }
    if (w > 0 && h > 0) { vpApi_SetFramebufferSize(w, h); return 1; }
    vpApi.fbKnown = 0;
    return 0;
}

/* call after the REAL glBindFramebuffer / glFramebufferTexture* / glFramebufferRenderbuffer / swap-resize */
static void vpApi_OnFramebufferChanged(void) { vpApi_RefreshFramebufferSize(); }

/* ================= extension advertising ================= */

/* glGetString(GL_EXTENSIONS): pass the real string; returns the string + " GL_OES_viewport_array" */
static const char* vpApi_ExtensionsString(const char* real)
{
    static char* out;
    size_t n;
    if (!real) real = "";
    if (strstr(real, VPAPI_EXT_NAME)) return real;
    n = strlen(real) + sizeof(VPAPI_EXT_NAME) + 2;
    free(out);
    out = (char*)malloc(n);
    if (!out) return real;
    snprintf(out, n, "%s%s%s", real, *real ? " " : "", VPAPI_EXT_NAME);
    return out;
}
/* glGetStringi / GL_NUM_EXTENSIONS: real count N => N+1; index N => our name */
static GLint        vpApi_NumExtensions(GLint realN)             { return realN + 1; }
static const char*  vpApi_ExtensionAt(GLuint i, GLint realN)     { return (GLint)i == realN ? VPAPI_EXT_NAME : NULL; }

/* ================= shaders: sources and patching at link ================= */

static void vpApi_OnShaderSource(GLuint sh, GLsizei count, const GLchar* const* str, const GLint* len)
{
    size_t total = 0; GLsizei i; char* buf; char* p;
    if (sh == 0 || sh >= VPAPI_MAXOBJ || count <= 0 || !str) return;
    for (i = 0; i < count; i++) total += str[i] ? (len && len[i] >= 0 ? (size_t)len[i] : strlen(str[i])) : 0;
    buf = (char*)malloc(total + 1);
    if (!buf) return;
    p = buf;
    for (i = 0; i < count; i++) {
        size_t l = str[i] ? (len && len[i] >= 0 ? (size_t)len[i] : strlen(str[i])) : 0;
        if (l) { memcpy(p, str[i], l); p += l; }
    }
    *p = 0;
    free(vpApi_src[sh]);
    vpApi_src[sh] = buf;
}
static void vpApi_OnDeleteShader(GLuint sh)
{
    if (sh && sh < VPAPI_MAXOBJ) { free(vpApi_src[sh]); vpApi_src[sh] = NULL; }
}
static void vpApi_OnDeleteProgram(GLuint p)
{
    if (p && p < VPAPI_MAXOBJ) { vpApi_emu[p] = 0; vpApi_applied[p] = 0; }
    if (vpApi.prog == p) vpApi.prog = 0;
}
static void vpApi_OnUseProgram(GLuint p) { vpApi.prog = p; }

/* neutralizes '#extension GL_OES_viewport_array : ...' (the driver does not have it) */
static void vpApi_StripExtension(char* s)
{
    char* p = s;
    while (*p) {
        char* line = p; char* q; char save;
        while (*p && *p != '\n') p++;
        q = line;
        while (q < p && (*q == ' ' || *q == '\t')) q++;
        if (p - q >= 10 && !strncmp(q, "#extension", 10)) {
            save = *p; *p = 0;
            if (strstr(q, VPAPI_EXT_NAME)) { q[0] = '/'; q[1] = '/'; }
            *p = save;
        }
        if (*p) p++;
    }
}


/* glCompileShader hook. The driver does not know GL_OES_viewport_array, so the app's original source
 * (#extension ... : require, gl_ViewportIndex) would fail to compile and the app would see
 * GL_COMPILE_STATUS == FALSE. Here the shader object is compiled from the patched source (GS / FS using
 * gl_ViewportIndex) or from the source with the extension line neutralized (any other stage), and afterwards
 * the app's ORIGINAL source text is put back, so glGetShaderSource returns what the app set. The compile
 * status / info log are the driver's real ones for the patched source (log line numbers include the prelude).
 * real_compile = the real glCompileShader. Use it INSTEAD of the real call. */
static void vpApi_CompileShader(GLuint sh, void (*real_compile)(GLuint))
{
    GLint ty = 0; char* dup; char* use; const char* ps; const char* orig; size_t L; int usesIdx;
    if (sh == 0 || sh >= VPAPI_MAXOBJ || !vpApi_src[sh]) { real_compile(sh); return; }
    orig = vpApi_src[sh];
    usesIdx = strstr(orig, "gl_ViewportIndex") != NULL;
    if (!usesIdx && !strstr(orig, VPAPI_EXT_NAME)) { real_compile(sh); return; }   /* nothing of ours */

    L = strlen(orig);
    dup = (char*)malloc(L + 1);
    if (!dup) { real_compile(sh); return; }
    memcpy(dup, orig, L + 1);
    vpApi_StripExtension(dup);

    VPAPI_R(glGetShaderiv)(sh, GL_SHADER_TYPE, &ty);
    use = dup;
    if (usesIdx && (ty == GL_GEOMETRY_SHADER || ty == GL_FRAGMENT_SHADER)) {
        char* patched = vpEmu_PatchShader(dup, ty == GL_GEOMETRY_SHADER ? VPEMU_STAGE_GEOMETRY : VPEMU_STAGE_FRAGMENT);
        if (patched) { free(dup); use = patched; dup = NULL; }
    }
    ps = use;
    VPAPI_R(glShaderSource)(sh, 1, &ps, NULL);
    real_compile(sh);
    VPAPI_R(glShaderSource)(sh, 1, &orig, NULL);       /* compile result stays, the source text goes back */
    free(use);
    (void)dup;
}

static struct { GLuint orig[16], clone[16]; int n; } vpApi_sw;

static void vpApi_RestoreShaders(GLuint prog)
{
    int i;
    for (i = 0; i < vpApi_sw.n; i++) {
        VPAPI_R(glDetachShader)(prog, vpApi_sw.clone[i]);
        VPAPI_R(glAttachShader)(prog, vpApi_sw.orig[i]);
        VPAPI_R(glDeleteShader)(vpApi_sw.clone[i]);
    }
    vpApi_sw.n = 0;
}

/* If a GS of the program uses gl_ViewportIndex: replaces GS and FS with patched clones (the app's originals
 * stay untouched). Returns 1 if replacements were made. */
static int vpApi_BeforeLink(GLuint prog)
{
    GLuint att[16]; GLsizei n = 0; int i, useGS = 0;
    if (prog && prog < VPAPI_MAXOBJ) vpApi_emu[prog] = 0;
    vpApi_sw.n = 0;
    VPAPI_R(glGetAttachedShaders)(prog, 16, &n, att);
    for (i = 0; i < n; i++) {
        GLint ty = 0;
        VPAPI_R(glGetShaderiv)(att[i], GL_SHADER_TYPE, &ty);
        if (ty == GL_GEOMETRY_SHADER && att[i] < VPAPI_MAXOBJ && vpApi_src[att[i]] &&
            strstr(vpApi_src[att[i]], "gl_ViewportIndex")) useGS = 1;
    }
    if (!useGS) return 0;

    for (i = 0; i < n; i++) {
        GLint ty = 0, ok = 0; char* dup; char* patched; GLuint c; const char* ps; size_t L;
        VPAPI_R(glGetShaderiv)(att[i], GL_SHADER_TYPE, &ty);
        if (ty != GL_GEOMETRY_SHADER && ty != GL_FRAGMENT_SHADER) continue;
        if (att[i] >= VPAPI_MAXOBJ || !vpApi_src[att[i]] || vpApi_sw.n >= 16) goto fail;
        L = strlen(vpApi_src[att[i]]);
        dup = (char*)malloc(L + 1);
        if (!dup) goto fail;
        memcpy(dup, vpApi_src[att[i]], L + 1);
        vpApi_StripExtension(dup);
        patched = vpEmu_PatchShader(dup, ty == GL_GEOMETRY_SHADER ? VPEMU_STAGE_GEOMETRY : VPEMU_STAGE_FRAGMENT);
        free(dup);
        if (!patched) goto fail;
        c = VPAPI_R(glCreateShader)((GLenum)ty);
        ps = patched;
        VPAPI_R(glShaderSource)(c, 1, &ps, NULL);
        VPAPI_R(glCompileShader)(c);
        VPAPI_R(glGetShaderiv)(c, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048];
            VPAPI_R(glGetShaderInfoLog)(c, sizeof log, NULL, log);
            VPAPI_LOG("patched shader %u does not compile, no emulation:\n%s\n", att[i], log);
            free(patched);
            VPAPI_R(glDeleteShader)(c);
            goto fail;
        }
        free(patched);
        VPAPI_R(glDetachShader)(prog, att[i]);
        VPAPI_R(glAttachShader)(prog, c);
        vpApi_sw.orig[vpApi_sw.n] = att[i];
        vpApi_sw.clone[vpApi_sw.n] = c;
        vpApi_sw.n++;
    }
    return 1;
fail:
    vpApi_RestoreShaders(prog);
    return 0;
}

/* after the real link: puts the originals back (the program stays linked with the patched code) */
static void vpApi_AfterLink(GLuint prog, int swapped)
{
    GLint ok = 0;
    if (!swapped) return;
    VPAPI_R(glGetProgramiv)(prog, GL_LINK_STATUS, &ok);
    vpApi_RestoreShaders(prog);
    if (ok && prog < VPAPI_MAXOBJ) { vpApi_emu[prog] = 1; vpApi_applied[prog] = 0; }
    VPAPI_LOG("program %u: viewport_array emulation %s\n", prog, ok ? "active" : "link FAILED");
}

/* convenience: replaces the shim's glLinkProgram body */
static void vpApi_LinkProgram(GLuint prog, void (*real_link)(GLuint))
{
    int sw = vpApi_BeforeLink(prog);
    real_link(prog);
    vpApi_AfterLink(prog, sw);
}

/* ================= syncing the real state ================= */

static void vpApi_SyncReal(const GLint v[4], const GLint s[4], GLboolean st, const GLfloat d[2])
{
    if (!vpApi.rvOk || memcmp(v, vpApi.rv, sizeof vpApi.rv)) {
        VPAPI_R(glViewport)(v[0], v[1], v[2], v[3]); memcpy(vpApi.rv, v, sizeof vpApi.rv); vpApi.rvOk = 1;
    }
    if (!vpApi.rscOk || memcmp(s, vpApi.rsc, sizeof vpApi.rsc)) {
        VPAPI_R(glScissor)(s[0], s[1], s[2], s[3]); memcpy(vpApi.rsc, s, sizeof vpApi.rsc); vpApi.rscOk = 1;
    }
    if (!vpApi.rstOk || vpApi.rst != st) {
        if (st) VPAPI_R(glEnable)(GL_SCISSOR_TEST); else VPAPI_R(glDisable)(GL_SCISSOR_TEST);
        vpApi.rst = st; vpApi.rstOk = 1;
    }
    if (!vpApi.rdOk || d[0] != vpApi.rd[0] || d[1] != vpApi.rd[1]) {
        VPAPI_R(glDepthRangef)(d[0], d[1]); vpApi.rd[0] = d[0]; vpApi.rd[1] = d[1]; vpApi.rdOk = 1;
    }
}

/* native: real state = index 0 */
static void vpApi_SyncNative(void)
{
    GLint v[4], s[4]; GLfloat d[2]; int k;
    for (k = 0; k < 4; k++) { v[k] = (GLint)vpEmu.vp[0][k]; s[k] = (GLint)vpEmu.sc[0][k]; }
    d[0] = vpEmu.depth[0][0]; d[1] = vpEmu.depth[0][1];
    vpApi_SyncReal(v, s, (vpEmu.scMask & 1) ? GL_TRUE : GL_FALSE, d);
}

/* emulated: real viewport = entire framebuffer, no real scissor, depth 0..1; uniforms with the emulated state */
static void vpApi_SyncEmulated(GLuint prog)
{
    GLint v[4], s[4]; GLfloat d[2] = { 0.f, 1.f };
    v[0] = 0; v[1] = 0; v[2] = vpApi.fbW; v[3] = vpApi.fbH;
    s[0] = 0; s[1] = 0; s[2] = vpApi.fbW; s[3] = vpApi.fbH;
    vpApi_SyncReal(v, s, GL_FALSE, d);
    if (vpApi_applied[prog] != vpApi.gen) {
        vpEmu.fbW = (float)vpApi.fbW; vpEmu.fbH = (float)vpApi.fbH;
        vpEmu_Apply(prog);
        vpApi_applied[prog] = vpApi.gen;
    }
}

/* call BEFORE the real glDraw* (all variants) */
static void vpApi_PreDraw(void)
{
    GLuint p = vpApi.prog;
    if (p && p < VPAPI_MAXOBJ && vpApi_emu[p]) vpApi_SyncEmulated(p);
    else vpApi_SyncNative();
}
/* call BEFORE the real glClear / glClearBuffer* / glBlitFramebuffer (they use scissor 0) */
static void vpApi_PreClear(void) { vpApi_SyncNative(); }

/* ================= interception of core calls ================= */
/* Each hook returns 1 if it handled the call (the shim does not call the real function) and 0 if it must forward. */

static void vpApi_glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (w < 0 || h < 0) return;                       /* GL_INVALID_VALUE cannot be raised from here */
    vpEmu_Viewport(x, y, w, h);
    vpApi.gen++;
    if (!vpApi.fbKnown && x == 0 && y == 0) vpApi_LearnSize(w, h);
}
static void vpApi_glScissor(GLint l, GLint b, GLsizei w, GLsizei h)
{
    if (w < 0 || h < 0) return;
    vpEmu_Scissor(l, b, w, h); vpApi.gen++;
}
static void vpApi_glDepthRangef(GLfloat n, GLfloat f) { vpEmu_DepthRangef(n, f); vpApi.gen++; }

static int vpApi_glEnable(GLenum cap)  { if (cap != GL_SCISSOR_TEST) return 0; vpEmu_EnableScissor();  vpApi.gen++; return 1; }
static int vpApi_glDisable(GLenum cap) { if (cap != GL_SCISSOR_TEST) return 0; vpEmu_DisableScissor(); vpApi.gen++; return 1; }
static int vpApi_glIsEnabled(GLenum cap, GLboolean* out)
{
    if (cap != GL_SCISSOR_TEST) return 0;
    *out = vpEmu_IsEnablediScissor(0);
    return 1;
}

/* ---- OES entry points ---- */
static void vpApi_glViewportArrayvOES(GLuint first, GLsizei count, const GLfloat* v)
{ vpEmu_ViewportArrayvOES(first, count, v); vpApi.gen++; }
static void vpApi_glViewportIndexedfOES(GLuint i, GLfloat x, GLfloat y, GLfloat w, GLfloat h)
{ vpEmu_ViewportIndexedfOES(i, x, y, w, h); vpApi.gen++; }
static void vpApi_glViewportIndexedfvOES(GLuint i, const GLfloat* v)
{ vpEmu_ViewportIndexedfvOES(i, v); vpApi.gen++; }
static void vpApi_glScissorArrayvOES(GLuint first, GLsizei count, const GLint* v)
{ vpEmu_ScissorArrayvOES(first, count, v); vpApi.gen++; }
static void vpApi_glScissorIndexedOES(GLuint i, GLint l, GLint b, GLsizei w, GLsizei h)
{ vpEmu_ScissorIndexedOES(i, l, b, w, h); vpApi.gen++; }
static void vpApi_glScissorIndexedvOES(GLuint i, const GLint* v)
{ vpEmu_ScissorIndexedvOES(i, v); vpApi.gen++; }
static void vpApi_glDepthRangeArrayfvOES(GLuint first, GLsizei count, const GLfloat* v)
{ vpEmu_DepthRangeArrayfvOES(first, count, v); vpApi.gen++; }
static void vpApi_glDepthRangeIndexedfOES(GLuint i, GLfloat n, GLfloat f)
{ vpEmu_DepthRangeIndexedfOES(i, n, f); vpApi.gen++; }

/* VIEWPORT, DEPTH_RANGE. (SCISSOR_BOX is integer: use glGetIntegeri_v) */
static void vpApi_glGetFloati_vOES(GLenum target, GLuint index, GLfloat* data)
{ vpEmu_GetFloati_vOES(target, index, data); }

/* EnableiOES/DisableiOES/IsEnablediOES (and the ES 3.2 Enablei...): SCISSOR_TEST is emulated, the rest is forwarded */
static void vpApi_glEnableiOES(GLenum target, GLuint index)
{ if (target == GL_SCISSOR_TEST) { vpEmu_EnableiScissor(index); vpApi.gen++; } else VPAPI_R(glEnablei)(target, index); }
static void vpApi_glDisableiOES(GLenum target, GLuint index)
{ if (target == GL_SCISSOR_TEST) { vpEmu_DisableiScissor(index); vpApi.gen++; } else VPAPI_R(glDisablei)(target, index); }
static GLboolean vpApi_glIsEnablediOES(GLenum target, GLuint index)
{ return target == GL_SCISSOR_TEST ? vpEmu_IsEnablediScissor(index) : VPAPI_R(glIsEnabledi)(target, index); }

/* ---- queries ---- */
/* glGetIntegeri_v: handles SCISSOR_BOX (4 ints per index). Returns 1 if handled. */
static int vpApi_glGetIntegeri_v(GLenum target, GLuint index, GLint* data)
{
    int k;
    if (target != GL_SCISSOR_BOX) return 0;
    if (index >= VPEMU_MAX_VIEWPORTS) return 1;
    for (k = 0; k < 4; k++) data[k] = (GLint)vpEmu.sc[index][k];
    return 1;
}
/* glGetFloatv: returns 1 if handled */
static int vpApi_glGetFloatv(GLenum pname, GLfloat* d)
{
    int k;
    switch (pname) {
    case GL_VIEWPORT:    for (k = 0; k < 4; k++) d[k] = vpEmu.vp[0][k]; return 1;
    case GL_SCISSOR_BOX: for (k = 0; k < 4; k++) d[k] = vpEmu.sc[0][k]; return 1;
    case GL_DEPTH_RANGE: d[0] = vpEmu.depth[0][0]; d[1] = vpEmu.depth[0][1]; return 1;
    case GL_MAX_VIEWPORTS_OES:                   d[0] = (float)VPEMU_MAX_VIEWPORTS; return 1;
    case GL_VIEWPORT_SUBPIXEL_BITS_OES:          d[0] = 0.f; return 1;
    case GL_VIEWPORT_BOUNDS_RANGE_OES:           d[0] = -32768.f; d[1] = 32767.f; return 1;
    case GL_VIEWPORT_INDEX_PROVOKING_VERTEX_OES: d[0] = (float)GL_UNDEFINED_VERTEX; return 1;
    default: return 0;
    }
}
/* glGetIntegerv: returns 1 if handled */
static int vpApi_glGetIntegerv(GLenum pname, GLint* d)
{
    int k;
    switch (pname) {
    case GL_VIEWPORT:    for (k = 0; k < 4; k++) d[k] = (GLint)vpEmu.vp[0][k]; return 1;
    case GL_SCISSOR_BOX: for (k = 0; k < 4; k++) d[k] = (GLint)vpEmu.sc[0][k]; return 1;
    case GL_SCISSOR_TEST: d[0] = vpEmu_IsEnablediScissor(0) ? 1 : 0; return 1;
    case GL_MAX_VIEWPORTS_OES:                   d[0] = VPEMU_MAX_VIEWPORTS; return 1;
    case GL_VIEWPORT_SUBPIXEL_BITS_OES:          d[0] = 0; return 1;
    case GL_VIEWPORT_BOUNDS_RANGE_OES:           d[0] = -32768; d[1] = 32767; return 1;
    case GL_VIEWPORT_INDEX_PROVOKING_VERTEX_OES: d[0] = GL_UNDEFINED_VERTEX; return 1;
    default: return 0;
    }
}

/* ---- eglGetProcAddress / glXGetProcAddress ---- */
static void* vpApi_GetProcAddress(const char* name)
{
#define VPAPI_PROC(n) if (!strcmp(name, #n)) return (void*)vpApi_##n
    VPAPI_PROC(glViewportArrayvOES);
    VPAPI_PROC(glViewportIndexedfOES);
    VPAPI_PROC(glViewportIndexedfvOES);
    VPAPI_PROC(glScissorArrayvOES);
    VPAPI_PROC(glScissorIndexedOES);
    VPAPI_PROC(glScissorIndexedvOES);
    VPAPI_PROC(glDepthRangeArrayfvOES);
    VPAPI_PROC(glDepthRangeIndexedfOES);
    VPAPI_PROC(glGetFloati_vOES);
    VPAPI_PROC(glEnableiOES);
    VPAPI_PROC(glDisableiOES);
    VPAPI_PROC(glIsEnablediOES);
#undef VPAPI_PROC
    return NULL;
}

/* ============================== WIRING ==============================
 * In the shim, for each exported/intercepted call:
 *
 *   glShaderSource(s,n,str,len)  : vpApi_OnShaderSource(s,n,str,len); then the real call
 *   glDeleteShader(s)            : vpApi_OnDeleteShader(s); then the real call
 *   glCompileShader(s)           : vpApi_CompileShader(s, real_glCompileShader)   (instead of the real call)
 *   glLinkProgram(p)             : vpApi_LinkProgram(p, real_glLinkProgram)   (instead of the real call)
 *   glUseProgram(p)              : vpApi_OnUseProgram(p); then the real call
 *   glDeleteProgram(p)           : vpApi_OnDeleteProgram(p); then the real call
 *   glDraw*  (all variants)      : vpApi_PreDraw(); then the real call
 *   glClear / glClearBuffer* / glBlitFramebuffer : vpApi_PreClear(); then the real call
 *   glBindFramebuffer / glFramebuffer{Texture*,Renderbuffer} / swap-resize :
 *                                  the real call, then vpApi_OnFramebufferChanged()
 *   first context creation       : vpApi_Init(width, height)
 *
 *   glViewport / glScissor / glDepthRangef : the vpApi_ version (do NOT call the real one: PreDraw does)
 *   glEnable/glDisable(cap)      : if (vpApi_glEnable(cap)) return; else real
 *   glIsEnabled(cap)             : GLboolean r; if (vpApi_glIsEnabled(cap,&r)) return r; else real
 *   glGetIntegerv/glGetFloatv    : if (vpApi_glGetIntegerv(p,d)) return; else real
 *   glGetIntegeri_v              : if (vpApi_glGetIntegeri_v(t,i,d)) return; else real
 *   glEnablei/glDisablei/glIsEnabledi : the vpApi_glEnableiOES ... versions
 *   glGetString(GL_EXTENSIONS)   : vpApi_ExtensionsString(real)
 *   glGetStringi / GL_NUM_EXTENSIONS : vpApi_ExtensionAt / vpApi_NumExtensions
 *   eglGetProcAddress(name)      : void* p = vpApi_GetProcAddress(name); if (p) return p; else real
 *
 * To make the layer call the REAL functions (not the shim's hooks), define before the include:
 *   #define VPEMU_R(fn) real_##fn
 *
 * Limitations: separable programs (glUseProgramStages) and GS+tessellation are not supported; texture-attached
 * FBOs learn their size from the app's glViewport(0,0,w,h); #ifdef GL_OES_viewport_array cannot be defined
 * from GLSL (reserved prefix): the shim must advertise the extension (see vpApi_ExtensionsString) and the app
 * will use the #extension directive, which the layer neutralizes.
 */

#endif /* GL_VIEWPORT_ARRAY_API_H */
