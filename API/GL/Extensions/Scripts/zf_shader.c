/* Shader-based emulation: EXT_blend_func_extended and EXT_clip_control.
 * Hook from your wrappers:
 *   glShaderSource            -> zf_rewrite_fs / zf_rewrite_vs (NULL = keep original)
 *   glBlendFunc*, glBlendEquation*, glEnable/Disable(GL_BLEND) -> update zf_blend
 *   glClipControlEXT          -> provided here; glFrontFace -> zf_front_face
 *   before every draw         -> zf_apply(program) for each active program
 * Limits: ESSL 3.00+, simple text parsing (no macros/comments inside the matched
 * declarations), layout(index = N) outputs only (no gl_SecondaryFragColorEXT). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "zf_shader.h"

struct zf_blend_state zf_blend = {0, GL_ONE, GL_ZERO, GL_ONE, GL_ZERO, GL_FUNC_ADD, GL_FUNC_ADD};
static GLenum clip_origin = GL_LOWER_LEFT_EXT, clip_depth = GL_NEGATIVE_ONE_TO_ONE_EXT, front = GL_CCW;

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
"\nuniform bool zf_on; uniform int zf_srgb, zf_sa, zf_drgb, zf_da, zf_ergb, zf_ea; uniform mediump vec4 zf_cc;\n"
"layout(location = 0) out mediump vec4 zf_out;\n"
"mediump vec4 zf_f(int f, mediump vec4 s, mediump vec4 s1, mediump vec4 d) {\n"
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
"mediump vec4 zf_eq(int e, mediump vec4 s, mediump vec4 d, mediump vec4 sf, mediump vec4 df) {\n"
"  if (e == 0x8007) return min(s, d);\n  if (e == 0x8008) return max(s, d);\n"
"  if (e == 0x800A) return s * sf - d * df;\n  if (e == 0x800B) return d * df - s * sf;\n"
"  return s * sf + d * df;\n}\n";

char *zf_rewrite_fs(const char *in) {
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
char *zf_rewrite_vs(const char *in) {
    char *s = strdup(in);
    if (!body_start(s) || !rename_main(&s)) { free(s); return NULL; }
    return join(s, "", "\nuniform highp vec2 zf_clip;\nvoid main() {\n  zf_user_main();\n"
        "  if (zf_clip.x > 0.5) gl_Position.y = -gl_Position.y;\n"
        "  if (zf_clip.y > 0.5) gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;\n}\n");
}
static void set_front(void) {
    glFrontFace(clip_origin == GL_UPPER_LEFT_EXT ? (front == GL_CCW ? GL_CW : GL_CCW) : front);
}
void zf_front_face(GLenum mode) { front = mode; set_front(); }
void glClipControlEXT(GLenum origin, GLenum depth) { clip_origin = origin; clip_depth = depth; set_front(); }

static void seti(GLuint p, const char *n, GLint v) {
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glProgramUniform1i(p, l, v);
}
void zf_apply(GLuint p) {
    GLint l = glGetUniformLocation(p, "zf_clip");
    if (l >= 0) glProgramUniform2f(p, l, clip_origin == GL_UPPER_LEFT_EXT, clip_depth == GL_ZERO_TO_ONE_EXT);
    l = glGetUniformLocation(p, "zf_on");
    if (l < 0) { /* not an emulated program: hand blending back to the driver */
        if (zf_blend.enabled) glEnable(GL_BLEND);
        return;
    }
    glDisable(GL_BLEND);
    glProgramUniform1i(p, l, zf_blend.enabled);
    seti(p, "zf_srgb", zf_blend.src_rgb); seti(p, "zf_drgb", zf_blend.dst_rgb);
    seti(p, "zf_sa", zf_blend.src_a); seti(p, "zf_da", zf_blend.dst_a);
    seti(p, "zf_ergb", zf_blend.eq_rgb); seti(p, "zf_ea", zf_blend.eq_a);
    GLfloat c[4];
    glGetFloatv(GL_BLEND_COLOR, c);
    l = glGetUniformLocation(p, "zf_cc");
    if (l >= 0) glProgramUniform4f(p, l, c[0], c[1], c[2], c[3]);
}
