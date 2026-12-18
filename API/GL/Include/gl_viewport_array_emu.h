/* gl_viewport_array_emu.h
 * Emulation of GL_OES_viewport_array over GLES 3.2 (or 3.1 + geometry shader).
 * Single context, single thread. Unverified on hardware.
 */
#ifndef GLES_VIEWPORT_ARRAY_EMU_H
#define GLES_VIEWPORT_ARRAY_EMU_H

#include <GLES3/gl32.h>
#include <stdlib.h>
#include <string.h>

#define VPEMU_MAX_VIEWPORTS 16

enum { VPEMU_STAGE_GEOMETRY = 0, VPEMU_STAGE_FRAGMENT = 1 };

typedef struct {
    float vp[VPEMU_MAX_VIEWPORTS][4];      /* x, y, w, h        */
    float depth[VPEMU_MAX_VIEWPORTS][4];   /* n, f, 0, 0        */
    float sc[VPEMU_MAX_VIEWPORTS][4];      /* left,bottom,w,h   */
    int   scMask;                          /* bit i = scissor on for viewport i */
    float fbW, fbH;
} vpEmuState;

static vpEmuState vpEmu = {0};

/* ---------------- GLSL ---------------- */

static const char* vpEmu_GS_Prelude =
"\nprecision highp float;\nprecision highp int;\n"
"#define VPEMU_MAX 16\n"
"uniform highp vec4 vpEmu_vp[16];\n"
"uniform highp vec4 vpEmu_depth[16];\n"
"uniform highp vec2 vpEmu_fb;\n"
"flat out highp int vpEmu_vIdx;\n"
"/* ATENTIE Mali-G52: un global cu initializator (= 0) ignora scrierile din main, deci NU initializam aici.\n"
"   Valoarea 0 implicita se pune in wrapper-ul de main (vpEmu_Suffix_GS). */\n"
"highp int vpEmu_cur;\n"
"vec4 vpEmu_xform(vec4 p, int idx) {\n"
"    int i = clamp(idx, 0, VPEMU_MAX - 1);\n"
"    vec4 vp = vpEmu_vp[i];\n"
"    vec2 d  = vpEmu_depth[i].xy;\n"
"    p.xy = p.xy * (vp.zw / vpEmu_fb)\n"
"         + p.w * ((2.0 * vp.xy + vp.zw) / vpEmu_fb - 1.0);\n"
"    p.z  = p.z * (d.y - d.x) + p.w * (d.x + d.y - 1.0);\n"
"    return p;\n"
"}\n"
"#define EmitVertex() do { gl_Position = vpEmu_xform(gl_Position, vpEmu_cur); "
"vpEmu_vIdx = clamp(vpEmu_cur, 0, VPEMU_MAX - 1); EmitVertex(); } while (false)\n"
"#define gl_ViewportIndex vpEmu_cur\n"
"#define main vpEmu_userMain\n";

static const char* vpEmu_FS_Prelude =
"\nprecision highp float;\nprecision highp int;\n"
"#define VPEMU_MAX 16\n"
"uniform highp vec4 vpEmu_sc[16];\n"
"uniform highp int  vpEmu_scMask;\n"
"flat in highp int vpEmu_vIdx;\n"
"uniform highp vec4 vpEmu_vp[16];\n"
"void vpEmu_Scissor() {\n"
"    int i = clamp(vpEmu_vIdx, 0, VPEMU_MAX - 1);\n"
"    /* clip la dreptunghiul viewport-ului (hardware taie doar la framebuffer) */\n"
"    vec4 v = vpEmu_vp[i];\n"
"    vec2 fc = gl_FragCoord.xy;\n"
"    if (fc.x < v.x || fc.y < v.y || fc.x >= v.x + v.z || fc.y >= v.y + v.w)\n"
"        discard;\n"
"    if (((vpEmu_scMask >> i) & 1) != 0) {\n"
"        vec4 s = vpEmu_sc[i];\n"
"        vec2 f = gl_FragCoord.xy;\n"
"        if (f.x < s.x || f.y < s.y || f.x >= s.x + s.z || f.y >= s.y + s.w)\n"
"            discard;\n"
"    }\n"
"}\n"
"#define gl_ViewportIndex vpEmu_vIdx\n"
"#define main vpEmu_userMain\n";

static const char* vpEmu_GS_Suffix =
"\n#undef main\n"
"void main() { vpEmu_cur = 0; vpEmu_userMain(); }\n";

static const char* vpEmu_FS_Suffix =
"\n#undef main\n"
"void main() { vpEmu_Scissor(); vpEmu_userMain(); }\n";

/* Inserts the prelude after #version / #extension / comments / blank lines.
 * Does NOT add '#extension GL_OES_viewport_array' to the source shader.
 * Returns a malloc'd string (caller must free()). */
static char* vpEmu_PatchShader(const char* src, int stage)
{
    const char* p = src;
    const char* ins = src;
    while (*p) {
        const char* e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        const char* q = p;
        while (q < p + n && (*q == ' ' || *q == '\t' || *q == '\r')) q++;
        int skip = (q == p + n)
                || !strncmp(q, "#version", 8)
                || !strncmp(q, "#extension", 10)
                || !strncmp(q, "//", 2);
        if (!skip) break;
        p = e ? e + 1 : p + n;
        ins = p;
    }
    const char* pre = stage == VPEMU_STAGE_GEOMETRY ? vpEmu_GS_Prelude : vpEmu_FS_Prelude;
    const char* suf = stage == VPEMU_STAGE_FRAGMENT ? vpEmu_FS_Suffix : vpEmu_GS_Suffix;
    size_t head = (size_t)(ins - src), rest = strlen(ins);
    char* out = (char*)malloc(head + strlen(pre) + rest + strlen(suf) + 1);
    if (!out) return NULL;
    memcpy(out, src, head);
    strcpy(out + head, pre);
    strcat(out, ins);
    strcat(out, suf);
    return out;
}

/* ---------------- Emulated API ---------------- */

static float vpEmu_clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

static void vpEmu_Init(int W, int H)
{
    vpEmu.fbW = (float)W; vpEmu.fbH = (float)H;
    for (int i = 0; i < VPEMU_MAX_VIEWPORTS; i++) {
        float vp[4] = {0, 0, (float)W, (float)H};
        float sc[4] = {0, 0, (float)W, (float)H};
        memcpy(vpEmu.vp[i], vp, sizeof vp);
        memcpy(vpEmu.sc[i], sc, sizeof sc);
        vpEmu.depth[i][0] = 0.f; vpEmu.depth[i][1] = 1.f;
        vpEmu.depth[i][2] = vpEmu.depth[i][3] = 0.f;
    }
    vpEmu.scMask = 0;
    glViewport(0, 0, W, H);   /* real viewport = full framebuffer */
}

/* On resize, call vpEmu_Init again (or update only fbW/fbH). */

static void vpEmu_ViewportArrayvOES(GLuint first, GLsizei count, const GLfloat* v)
{
    /* GL would raise INVALID_VALUE; here we just ignore */
    if (count < 0 || first + (GLuint)count > VPEMU_MAX_VIEWPORTS) return;
    for (GLsizei i = 0; i < count; i++) {
        if (v[4*i+2] < 0.f || v[4*i+3] < 0.f) return;
        memcpy(vpEmu.vp[first + i], &v[4*i], 4 * sizeof(float));
    }
}
static void vpEmu_ViewportIndexedfOES(GLuint idx, GLfloat x, GLfloat y, GLfloat w, GLfloat h)
{ float v[4] = {x, y, w, h}; vpEmu_ViewportArrayvOES(idx, 1, v); }
static void vpEmu_ViewportIndexedfvOES(GLuint idx, const GLfloat* v)
{ vpEmu_ViewportArrayvOES(idx, 1, v); }
static void vpEmu_Viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{ for (GLuint i = 0; i < VPEMU_MAX_VIEWPORTS; i++)
      vpEmu_ViewportIndexedfOES(i, (float)x, (float)y, (float)w, (float)h); }

static void vpEmu_DepthRangeArrayfvOES(GLuint first, GLsizei count, const GLfloat* v)
{
    if (count < 0 || first + (GLuint)count > VPEMU_MAX_VIEWPORTS) return;
    for (GLsizei i = 0; i < count; i++) {
        vpEmu.depth[first + i][0] = vpEmu_clamp01(v[2*i]);
        vpEmu.depth[first + i][1] = vpEmu_clamp01(v[2*i+1]);
    }
}
static void vpEmu_DepthRangeIndexedfOES(GLuint idx, GLfloat n, GLfloat f)
{ float v[2] = {n, f}; vpEmu_DepthRangeArrayfvOES(idx, 1, v); }
static void vpEmu_DepthRangef(GLfloat n, GLfloat f)
{ for (GLuint i = 0; i < VPEMU_MAX_VIEWPORTS; i++) vpEmu_DepthRangeIndexedfOES(i, n, f); }

static void vpEmu_ScissorArrayvOES(GLuint first, GLsizei count, const GLint* v)
{
    if (count < 0 || first + (GLuint)count > VPEMU_MAX_VIEWPORTS) return;
    for (GLsizei i = 0; i < count; i++) {
        if (v[4*i+2] < 0 || v[4*i+3] < 0) return;
        for (int k = 0; k < 4; k++) vpEmu.sc[first + i][k] = (float)v[4*i+k];
    }
}
static void vpEmu_ScissorIndexedOES(GLuint idx, GLint l, GLint b, GLsizei w, GLsizei h)
{ GLint v[4] = {l, b, w, h}; vpEmu_ScissorArrayvOES(idx, 1, v); }
static void vpEmu_ScissorIndexedvOES(GLuint idx, const GLint* v)
{ vpEmu_ScissorArrayvOES(idx, 1, v); }
static void vpEmu_Scissor(GLint l, GLint b, GLsizei w, GLsizei h)
{ for (GLuint i = 0; i < VPEMU_MAX_VIEWPORTS; i++) vpEmu_ScissorIndexedOES(i, l, b, w, h); }

/* Enable/Disable SCISSOR_TEST per viewport (do NOT use real glEnable(GL_SCISSOR_TEST)) */
static void vpEmu_EnableiScissor(GLuint i)  { if (i < VPEMU_MAX_VIEWPORTS) vpEmu.scMask |=  (1 << i); }
static void vpEmu_DisableiScissor(GLuint i) { if (i < VPEMU_MAX_VIEWPORTS) vpEmu.scMask &= ~(1 << i); }
static void vpEmu_EnableScissor(void)  { vpEmu.scMask = (1 << VPEMU_MAX_VIEWPORTS) - 1; }
static void vpEmu_DisableScissor(void) { vpEmu.scMask = 0; }
static GLboolean vpEmu_IsEnablediScissor(GLuint i)
{ return i < VPEMU_MAX_VIEWPORTS ? ((vpEmu.scMask >> i) & 1) : GL_FALSE; }

static void vpEmu_GetFloati_vOES(GLenum target, GLuint idx, GLfloat* data)
{
    if (idx >= VPEMU_MAX_VIEWPORTS) return;
    if (target == GL_VIEWPORT)         memcpy(data, vpEmu.vp[idx],    4 * sizeof(float));
    else if (target == GL_DEPTH_RANGE) memcpy(data, vpEmu.depth[idx], 2 * sizeof(float));
}

/* ---------------- Uniform upload ---------------- */
/* Call before draw, for the GS program and for the FS program (same program if linked together).
 * Uses glProgramUniform (ES 3.1+), does not require the program to be active. */
static void vpEmu_Apply(GLuint program)
{
    GLint l;
    if ((l = glGetUniformLocation(program, "vpEmu_vp[0]"))    >= 0)
        glProgramUniform4fv(program, l, VPEMU_MAX_VIEWPORTS, &vpEmu.vp[0][0]);
    if ((l = glGetUniformLocation(program, "vpEmu_depth[0]")) >= 0)
        glProgramUniform4fv(program, l, VPEMU_MAX_VIEWPORTS, &vpEmu.depth[0][0]);
    if ((l = glGetUniformLocation(program, "vpEmu_fb"))       >= 0)
        glProgramUniform2f(program, l, vpEmu.fbW, vpEmu.fbH);
    if ((l = glGetUniformLocation(program, "vpEmu_sc[0]"))    >= 0)
        glProgramUniform4fv(program, l, VPEMU_MAX_VIEWPORTS, &vpEmu.sc[0][0]);
    if ((l = glGetUniformLocation(program, "vpEmu_scMask"))   >= 0)
        glProgramUniform1i(program, l, vpEmu.scMask);
}

#endif /* GLES_VIEWPORT_ARRAY_EMU_H */
