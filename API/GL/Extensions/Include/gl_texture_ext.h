/*
 * gl_texture_ext.h  --  GL_EXT_texture (legacy desktop GL) over OpenGL ES 3.2 / ESSL 3.20
 *
 * Single-header, stb style:
 *     #define GL_TEXTURE_EXT_IMPLEMENTATION   // in a single .c/.cpp
 *     #include "gl_texture_ext.h"
 *
 * Idea:
 *   - legacy formats (ALPHA, LUMINANCE, LUMINANCE_ALPHA, INTENSITY) become R8/RG8
 *     (or R16/RG16 with GL_EXT_texture_norm16) + TEXTURE_SWIZZLE_{R,G,B,A} (GLES 3.0+ core).
 *   - REPLACE/MODULATE/BLEND/DECAL (Table 3.8) are done in an ESSL 3.20 fragment shader
 *     (see GL_TEXTURE_EXT_GLSL), because GLES2+ has no fixed-function pipeline.
 *   - Proxy textures, TEXTURE_TOO_LARGE_EXT, and *_SIZE_EXT queries are emulated.
 *
 * Limitations:
 *   - TEXTURE_1D = TEXTURE_2D with height 1 (bind with glBindTexture(GL_TEXTURE_2D, ..), t = 0.5)
 *   - border != 0 is not supported (INVALID_VALUE)
 *   - source types: UNSIGNED_BYTE / UNSIGNED_SHORT / FLOAT; PBO only when no conversion is needed
 *   - GetTexImage is not implemented; state is per-process, not thread-safe
 *   - do not define GL_TEXTURE_EXT_ENFORCE_POT if you want NPOT (default: NPOT allowed)
 *
 * Fragment shader example:
 *     #version 320 es
 *     precision highp float;
 *     <GL_TEXTURE_EXT_GLSL>
 *     uniform sampler2D tex; in vec2 uv; in vec4 col; out vec4 outc;
 *     void main(){ outc = texExtApply(col, texture(tex, uv)); }
 *   On CPU: glTexExtSetUniforms(locMode, locFmt, tex);  (with the active program)
 */
#ifndef GL_TEXTURE_EXT_H
#define GL_TEXTURE_EXT_H

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- tokens (guarded: gl2ext.h defines part of them, with the same values) ---- */
#ifndef GL_ALPHA4_EXT
#define GL_ALPHA4_EXT 0x803B
#endif
#ifndef GL_ALPHA8_EXT
#define GL_ALPHA8_EXT 0x803C
#endif
#ifndef GL_ALPHA12_EXT
#define GL_ALPHA12_EXT 0x803D
#endif
#ifndef GL_ALPHA16_EXT
#define GL_ALPHA16_EXT 0x803E
#endif
#ifndef GL_LUMINANCE4_EXT
#define GL_LUMINANCE4_EXT 0x803F
#endif
#ifndef GL_LUMINANCE8_EXT
#define GL_LUMINANCE8_EXT 0x8040
#endif
#ifndef GL_LUMINANCE12_EXT
#define GL_LUMINANCE12_EXT 0x8041
#endif
#ifndef GL_LUMINANCE16_EXT
#define GL_LUMINANCE16_EXT 0x8042
#endif
#ifndef GL_LUMINANCE4_ALPHA4_EXT
#define GL_LUMINANCE4_ALPHA4_EXT 0x8043
#endif
#ifndef GL_LUMINANCE6_ALPHA2_EXT
#define GL_LUMINANCE6_ALPHA2_EXT 0x8044
#endif
#ifndef GL_LUMINANCE8_ALPHA8_EXT
#define GL_LUMINANCE8_ALPHA8_EXT 0x8045
#endif
#ifndef GL_LUMINANCE12_ALPHA4_EXT
#define GL_LUMINANCE12_ALPHA4_EXT 0x8046
#endif
#ifndef GL_LUMINANCE12_ALPHA12_EXT
#define GL_LUMINANCE12_ALPHA12_EXT 0x8047
#endif
#ifndef GL_LUMINANCE16_ALPHA16_EXT
#define GL_LUMINANCE16_ALPHA16_EXT 0x8048
#endif
#ifndef GL_INTENSITY_EXT
#define GL_INTENSITY_EXT 0x8049
#endif
#ifndef GL_INTENSITY4_EXT
#define GL_INTENSITY4_EXT 0x804A
#endif
#ifndef GL_INTENSITY8_EXT
#define GL_INTENSITY8_EXT 0x804B
#endif
#ifndef GL_INTENSITY12_EXT
#define GL_INTENSITY12_EXT 0x804C
#endif
#ifndef GL_INTENSITY16_EXT
#define GL_INTENSITY16_EXT 0x804D
#endif
#ifndef GL_RGB2_EXT
#define GL_RGB2_EXT 0x804E
#endif
#ifndef GL_RGB4_EXT
#define GL_RGB4_EXT 0x804F
#endif
#ifndef GL_RGB5_EXT
#define GL_RGB5_EXT 0x8050
#endif
#ifndef GL_RGB8_EXT
#define GL_RGB8_EXT 0x8051
#endif
#ifndef GL_RGB10_EXT
#define GL_RGB10_EXT 0x8052
#endif
#ifndef GL_RGB12_EXT
#define GL_RGB12_EXT 0x8053
#endif
#ifndef GL_RGB16_EXT
#define GL_RGB16_EXT 0x8054
#endif
#ifndef GL_RGBA2_EXT
#define GL_RGBA2_EXT 0x8055
#endif
#ifndef GL_RGBA4_EXT
#define GL_RGBA4_EXT 0x8056
#endif
#ifndef GL_RGB5_A1_EXT
#define GL_RGB5_A1_EXT 0x8057
#endif
#ifndef GL_RGBA8_EXT
#define GL_RGBA8_EXT 0x8058
#endif
#ifndef GL_RGB10_A2_EXT
#define GL_RGB10_A2_EXT 0x8059
#endif
#ifndef GL_RGBA12_EXT
#define GL_RGBA12_EXT 0x805A
#endif
#ifndef GL_RGBA16_EXT
#define GL_RGBA16_EXT 0x805B
#endif
#ifndef GL_TEXTURE_RED_SIZE_EXT
#define GL_TEXTURE_RED_SIZE_EXT 0x805C
#endif
#ifndef GL_TEXTURE_GREEN_SIZE_EXT
#define GL_TEXTURE_GREEN_SIZE_EXT 0x805D
#endif
#ifndef GL_TEXTURE_BLUE_SIZE_EXT
#define GL_TEXTURE_BLUE_SIZE_EXT 0x805E
#endif
#ifndef GL_TEXTURE_ALPHA_SIZE_EXT
#define GL_TEXTURE_ALPHA_SIZE_EXT 0x805F
#endif
#ifndef GL_TEXTURE_LUMINANCE_SIZE_EXT
#define GL_TEXTURE_LUMINANCE_SIZE_EXT 0x8060
#endif
#ifndef GL_TEXTURE_INTENSITY_SIZE_EXT
#define GL_TEXTURE_INTENSITY_SIZE_EXT 0x8061
#endif
#ifndef GL_REPLACE_EXT
#define GL_REPLACE_EXT 0x8062
#endif
#ifndef GL_PROXY_TEXTURE_1D_EXT
#define GL_PROXY_TEXTURE_1D_EXT 0x8063
#endif
#ifndef GL_PROXY_TEXTURE_2D_EXT
#define GL_PROXY_TEXTURE_2D_EXT 0x8064
#endif
#ifndef GL_TEXTURE_TOO_LARGE_EXT
#define GL_TEXTURE_TOO_LARGE_EXT 0x8065
#endif
#ifndef GL_TEXTURE_1D
#define GL_TEXTURE_1D 0x0DE0
#endif
#ifndef GL_TEXTURE_COMPONENTS
#define GL_TEXTURE_COMPONENTS 0x1003
#endif
#ifndef GL_TEXTURE_BORDER
#define GL_TEXTURE_BORDER 0x1005
#endif
#ifndef GL_TEXTURE_ENV
#define GL_TEXTURE_ENV 0x2300
#endif
#ifndef GL_TEXTURE_ENV_MODE
#define GL_TEXTURE_ENV_MODE 0x2200
#endif
#ifndef GL_MODULATE
#define GL_MODULATE 0x2100
#endif
#ifndef GL_DECAL
#define GL_DECAL 0x2101
#endif
#ifndef GL_BLEND
#define GL_BLEND 0x0BE2
#endif
#ifndef GL_ABGR_EXT
#define GL_ABGR_EXT 0x8000
#endif
#ifndef GL_R16_EXT
#define GL_R16_EXT 0x822A
#endif
#ifndef GL_RG16_EXT
#define GL_RG16_EXT 0x822C
#endif

/* ---- shader constants ---- */
#define TEXEXT_FMT_ALPHA           0
#define TEXEXT_FMT_LUMINANCE       1
#define TEXEXT_FMT_LUMINANCE_ALPHA 2
#define TEXEXT_FMT_INTENSITY       3
#define TEXEXT_FMT_RGB             4
#define TEXEXT_FMT_RGBA            5

#define TEXEXT_MODE_REPLACE  0
#define TEXEXT_MODE_MODULATE 1
#define TEXEXT_MODE_BLEND    2
#define TEXEXT_MODE_DECAL    3

#define TEXEXT_MAX_LEVELS 16
#ifndef GL_TEXTURE_3D_EXT
#define GL_TEXTURE_3D_EXT 0x806F
#endif
#ifndef GL_PROXY_TEXTURE_3D_EXT
#define GL_PROXY_TEXTURE_3D_EXT 0x8070
#endif
#ifndef GL_TEXTURE_DEPTH_EXT
#define GL_TEXTURE_DEPTH_EXT 0x8071
#endif

/* ---- ESSL 3.20: Table 3.8 ---- (T = sampled texture, already swizzled by HW) */
#define GL_TEXTURE_EXT_GLSL \
 "const int TEXEXT_REPLACE=0, TEXEXT_MODULATE=1, TEXEXT_BLEND=2, TEXEXT_DECAL=3;\n" \
 "const int TEXEXT_ALPHA=0, TEXEXT_LUM=1, TEXEXT_LUMALPHA=2, TEXEXT_INTENSITY=3, TEXEXT_RGB=4, TEXEXT_RGBA=5;\n" \
 "uniform int  u_texExtMode;\n" \
 "uniform int  u_texExtFmt;\n" \
 "uniform vec4 u_texExtEnvColor;\n" \
 "vec4 texExtEnv(int mode, int fmt, vec4 Cf, vec4 Cc, vec4 T) {\n" \
 "  vec4 V = Cf;\n" \
 "  bool hasA = (fmt==TEXEXT_ALPHA || fmt==TEXEXT_INTENSITY || fmt==TEXEXT_LUMALPHA || fmt==TEXEXT_RGBA);\n" \
 "  if (fmt == TEXEXT_ALPHA) {\n" \
 "    if (mode == TEXEXT_REPLACE) V.a = T.a;\n" \
 "    else if (mode == TEXEXT_MODULATE || mode == TEXEXT_BLEND) V.a = Cf.a * T.a;\n" \
 "    return V;\n" \
 "  }\n" \
 "  if (mode == TEXEXT_REPLACE) { V.rgb = T.rgb; if (hasA) V.a = T.a; }\n" \
 "  else if (mode == TEXEXT_MODULATE) { V.rgb = Cf.rgb * T.rgb; if (hasA) V.a = Cf.a * T.a; }\n" \
 "  else if (mode == TEXEXT_BLEND) {\n" \
 "    V.rgb = Cf.rgb * (1.0 - T.rgb) + Cc.rgb * T.rgb;\n" \
 "    if (fmt == TEXEXT_INTENSITY) V.a = Cf.a * (1.0 - T.a) + Cc.a * T.a;\n" \
 "    else if (hasA) V.a = Cf.a * T.a;\n" \
 "  } else {\n" \
 "    if (fmt == TEXEXT_RGB) V.rgb = T.rgb;\n" \
 "    else if (fmt == TEXEXT_RGBA) V.rgb = mix(Cf.rgb, T.rgb, T.a);\n" \
 "  }\n" \
 "  return V;\n" \
 "}\n" \
 "vec4 texExtApply(vec4 Cf, vec4 T) { return texExtEnv(u_texExtMode, u_texExtFmt, Cf, u_texExtEnvColor, T); }\n" \
 "vec4 texExtSample1D(sampler2D s, float u) { return texture(s, vec2(u, 0.5)); }\n"

/* ---- API ---- */
void   glTexImage1DEXT(GLenum target, GLint level, GLint components, GLsizei width,
                       GLint border, GLenum format, GLenum type, const void *pixels);
void   glTexImage2DEXT(GLenum target, GLint level, GLint components, GLsizei width, GLsizei height,
                       GLint border, GLenum format, GLenum type, const void *pixels);
void   glGetTexLevelParameterivEXT(GLenum target, GLint level, GLenum pname, GLint *params);
void   glGetTexLevelParameterfvEXT(GLenum target, GLint level, GLenum pname, GLfloat *params);
void   glTexEnviEXT(GLenum target, GLenum pname, GLint param);   /* GL_TEXTURE_ENV / GL_TEXTURE_ENV_MODE */
GLenum glGetErrorEXT(void);                                      /* includes TEXTURE_TOO_LARGE_EXT */
void   glTexExtDeleteTextures(GLsizei n, const GLuint *textures);
int    glTexExtGetShaderFormat(GLuint tex);                      /* TEXEXT_FMT_* */
int    glTexExtGetShaderMode(void);                              /* TEXEXT_MODE_* */
void   glTexExtSetUniforms(GLint locMode, GLint locFmt, GLuint tex);

#ifdef __cplusplus
}
#endif
#endif /* GL_TEXTURE_EXT_H */

/* =====================================================================
 *                           IMPLEMENTATION
 * ===================================================================== */
#ifdef GL_TEXTURE_EXT_IMPLEMENTATION
#include <stdlib.h>
#include <string.h>

typedef struct { GLenum token, base; int wide; } texext_tok;
static const texext_tok texext_toks[] = {
  {GL_ALPHA4_EXT,GL_ALPHA,0},{GL_ALPHA8_EXT,GL_ALPHA,0},{GL_ALPHA12_EXT,GL_ALPHA,1},{GL_ALPHA16_EXT,GL_ALPHA,1},
  {GL_LUMINANCE4_EXT,GL_LUMINANCE,0},{GL_LUMINANCE8_EXT,GL_LUMINANCE,0},
  {GL_LUMINANCE12_EXT,GL_LUMINANCE,1},{GL_LUMINANCE16_EXT,GL_LUMINANCE,1},
  {GL_LUMINANCE4_ALPHA4_EXT,GL_LUMINANCE_ALPHA,0},{GL_LUMINANCE6_ALPHA2_EXT,GL_LUMINANCE_ALPHA,0},
  {GL_LUMINANCE8_ALPHA8_EXT,GL_LUMINANCE_ALPHA,0},{GL_LUMINANCE12_ALPHA4_EXT,GL_LUMINANCE_ALPHA,1},
  {GL_LUMINANCE12_ALPHA12_EXT,GL_LUMINANCE_ALPHA,1},{GL_LUMINANCE16_ALPHA16_EXT,GL_LUMINANCE_ALPHA,1},
  {GL_INTENSITY_EXT,GL_INTENSITY_EXT,0},{GL_INTENSITY4_EXT,GL_INTENSITY_EXT,0},{GL_INTENSITY8_EXT,GL_INTENSITY_EXT,0},
  {GL_INTENSITY12_EXT,GL_INTENSITY_EXT,1},{GL_INTENSITY16_EXT,GL_INTENSITY_EXT,1},
  {GL_RGB2_EXT,GL_RGB,0},{GL_RGB4_EXT,GL_RGB,0},{GL_RGB5_EXT,GL_RGB,0},{GL_RGB8_EXT,GL_RGB,0},
  {GL_RGB10_EXT,GL_RGB,1},{GL_RGB12_EXT,GL_RGB,1},{GL_RGB16_EXT,GL_RGB,1},
  {GL_RGBA2_EXT,GL_RGBA,0},{GL_RGBA4_EXT,GL_RGBA,0},{GL_RGB5_A1_EXT,GL_RGBA,0},{GL_RGBA8_EXT,GL_RGBA,0},
  {GL_RGB10_A2_EXT,GL_RGBA,1},{GL_RGBA12_EXT,GL_RGBA,1},{GL_RGBA16_EXT,GL_RGBA,1},
  {GL_ALPHA,GL_ALPHA,0},{GL_LUMINANCE,GL_LUMINANCE,0},{GL_LUMINANCE_ALPHA,GL_LUMINANCE_ALPHA,0},
  {GL_RGB,GL_RGB,0},{GL_RGBA,GL_RGBA,0}
};

typedef struct {
  GLenum base, glInternal, glFormat;
  int nch, bits;
  GLint swz[4];
  unsigned char size[6];          /* R G B A L I (actual bits) */
} texext_fmt;

typedef struct { GLint w, h, d, b, comp; unsigned char size[6]; } texext_pl;
typedef struct {
  GLuint id; GLenum base;
  GLint comp[TEXEXT_MAX_LEVELS];
  unsigned char size[TEXEXT_MAX_LEVELS][6];
} texext_rec;

static struct { GLenum err; GLenum mode; texext_pl proxy[3][TEXEXT_MAX_LEVELS]; } texext_st = { 0, GL_REPLACE_EXT };
static texext_rec *texext_recs; static size_t texext_nrec, texext_cap;

static void texext_err(GLenum e) { if (!texext_st.err) texext_st.err = e; }

static int texext_has_norm16(void) {
  static int cached = -1;
  if (cached < 0) {
    GLint i, n = 0; cached = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (i = 0; i < n; i++) {
      const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
      if (e && !strcmp(e, "GL_EXT_texture_norm16")) { cached = 1; break; }
    }
  }
  return cached;
}

static int texext_resolve(GLint comp, texext_fmt *f) {
  GLenum base = 0; int wide = 0, b16, bits;
  if (comp >= 1 && comp <= 4) {
    static const GLenum m[4] = { GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_RGB, GL_RGBA };
    base = m[comp - 1];
  } else {
    size_t i;
    for (i = 0; i < sizeof texext_toks / sizeof texext_toks[0]; i++)
      if (texext_toks[i].token == (GLenum)comp) { base = texext_toks[i].base; wide = texext_toks[i].wide; break; }
  }
  if (!base) return 0;
  b16 = wide && texext_has_norm16(); bits = b16 ? 16 : 8;
  memset(f, 0, sizeof *f);
  f->base = base; f->bits = bits;
  f->swz[0] = GL_RED; f->swz[1] = GL_GREEN; f->swz[2] = GL_BLUE; f->swz[3] = GL_ALPHA;
  switch (base) {
    case GL_ALPHA:
      f->nch = 1; f->glInternal = b16 ? GL_R16_EXT : GL_R8; f->glFormat = GL_RED;
      f->swz[0] = GL_ZERO; f->swz[1] = GL_ZERO; f->swz[2] = GL_ZERO; f->swz[3] = GL_RED;
      f->size[3] = (unsigned char)bits; break;
    case GL_LUMINANCE:
      f->nch = 1; f->glInternal = b16 ? GL_R16_EXT : GL_R8; f->glFormat = GL_RED;
      f->swz[0] = GL_RED; f->swz[1] = GL_RED; f->swz[2] = GL_RED; f->swz[3] = GL_ONE;
      f->size[4] = (unsigned char)bits; break;
    case GL_INTENSITY_EXT:
      f->nch = 1; f->glInternal = b16 ? GL_R16_EXT : GL_R8; f->glFormat = GL_RED;
      f->swz[0] = GL_RED; f->swz[1] = GL_RED; f->swz[2] = GL_RED; f->swz[3] = GL_RED;
      f->size[5] = (unsigned char)bits; break;
    case GL_LUMINANCE_ALPHA:
      f->nch = 2; f->glInternal = b16 ? GL_RG16_EXT : GL_RG8; f->glFormat = GL_RG;
      f->swz[0] = GL_RED; f->swz[1] = GL_RED; f->swz[2] = GL_RED; f->swz[3] = GL_GREEN;
      f->size[4] = (unsigned char)bits; f->size[3] = (unsigned char)bits; break;
    case GL_RGB:
      f->nch = 3; f->glInternal = b16 ? GL_RGB16_EXT : GL_RGB8; f->glFormat = GL_RGB;
      f->size[0] = f->size[1] = f->size[2] = (unsigned char)bits; break;
    default: /* GL_RGBA */
      f->nch = 4; f->glInternal = b16 ? GL_RGBA16_EXT : GL_RGBA8; f->glFormat = GL_RGBA;
      f->size[0] = f->size[1] = f->size[2] = f->size[3] = (unsigned char)bits; break;
  }
  return 1;
}

static texext_rec *texext_find(GLuint id, int create) {
  size_t i;
  for (i = 0; i < texext_nrec; i++) if (texext_recs[i].id == id) return &texext_recs[i];
  if (!create) return NULL;
  if (texext_nrec == texext_cap) {
    size_t nc = texext_cap ? texext_cap * 2 : 64;
    texext_rec *n = (texext_rec *)realloc(texext_recs, nc * sizeof *n);
    if (!n) return NULL;
    texext_recs = n; texext_cap = nc;
  }
  memset(&texext_recs[texext_nrec], 0, sizeof(texext_rec));
  texext_recs[texext_nrec].id = id;
  return &texext_recs[texext_nrec++];
}

static int texext_nsrc(GLenum fmt) {
  switch (fmt) {
    case GL_RED: case GL_ALPHA: case GL_LUMINANCE: return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: return 3;
    case GL_RGBA: case GL_ABGR_EXT: return 4;
  }
  return 0;
}
static size_t texext_tsize(GLenum t) {
  switch (t) { case GL_UNSIGNED_BYTE: return 1; case GL_UNSIGNED_SHORT: return 2; case GL_FLOAT: return 4; }
  return 0;
}
static float texext_rd(const unsigned char *p, GLenum t) {
  if (t == GL_UNSIGNED_BYTE) return p[0] / 255.0f;
  if (t == GL_UNSIGNED_SHORT) { unsigned short v; memcpy(&v, p, 2); return v / 65535.0f; }
  { float v; memcpy(&v, p, 4); return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
}

/* same layout + component width => upload directly to GLES */
static int texext_passthru(const texext_fmt *f, GLenum format, GLenum type) {
  if (type != (f->bits == 8 ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT)) return 0;
  switch (f->base) {
    case GL_ALPHA: return format == GL_ALPHA;
    case GL_LUMINANCE: case GL_INTENSITY_EXT: return format == GL_LUMINANCE || format == GL_RED;
    case GL_LUMINANCE_ALPHA: return format == GL_LUMINANCE_ALPHA;
    case GL_RGB: return format == GL_RGB;
    case GL_RGBA: return format == GL_RGBA;
  }
  return 0;
}

/* Table 3.6: extract R,G,B,A from source -> internal format components */
static unsigned char *texext_convert(const texext_fmt *f, GLenum format, GLenum type, GLsizei w, GLsizei h,
                                     const unsigned char *src, GLint al, GLint rl, GLint sr, GLint sp) {
  size_t nsrc = (size_t)texext_nsrc(format), ts = texext_tsize(type), bpp = nsrc * ts;
  size_t rowlen = rl > 0 ? (size_t)rl : (size_t)w;
  size_t a = al > 0 ? (size_t)al : 1;
  size_t stride = ((rowlen * bpp + a - 1) / a) * a;
  const unsigned char *base = src + (size_t)sr * stride + (size_t)sp * bpp;
  size_t ob = (size_t)f->bits / 8, total = (size_t)w * (size_t)h * (size_t)f->nch * ob;
  unsigned char *dst = (unsigned char *)malloc(total ? total : 1), *d = dst;
  GLsizei x, y; size_t k;
  if (!dst) return NULL;
  for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
    const unsigned char *p = base + (size_t)y * stride + (size_t)x * bpp;
    float s[4] = {0, 0, 0, 0}, c[4], o[4] = {0, 0, 0, 0};
    for (k = 0; k < nsrc; k++) s[k] = texext_rd(p + k * ts, type);
    switch (format) {
      case GL_RED:             c[0]=s[0]; c[1]=0;    c[2]=0;    c[3]=1;    break;
      case GL_ALPHA:           c[0]=0;    c[1]=0;    c[2]=0;    c[3]=s[0]; break;
      case GL_LUMINANCE:       c[0]=s[0]; c[1]=s[0]; c[2]=s[0]; c[3]=1;    break;
      case GL_LUMINANCE_ALPHA: c[0]=s[0]; c[1]=s[0]; c[2]=s[0]; c[3]=s[1]; break;
      case GL_RGB:             c[0]=s[0]; c[1]=s[1]; c[2]=s[2]; c[3]=1;    break;
      case GL_ABGR_EXT:        c[0]=s[3]; c[1]=s[2]; c[2]=s[1]; c[3]=s[0]; break;
      default:                 c[0]=s[0]; c[1]=s[1]; c[2]=s[2]; c[3]=s[3]; break;
    }
    switch (f->base) {
      case GL_ALPHA:           o[0]=c[3]; break;
      case GL_LUMINANCE: case GL_INTENSITY_EXT: o[0]=c[0]; break;
      case GL_LUMINANCE_ALPHA: o[0]=c[0]; o[1]=c[3]; break;
      case GL_RGB:             o[0]=c[0]; o[1]=c[1]; o[2]=c[2]; break;
      default:                 o[0]=c[0]; o[1]=c[1]; o[2]=c[2]; o[3]=c[3]; break;
    }
    for (k = 0; k < (size_t)f->nch; k++) {
      if (ob == 1) *d++ = (unsigned char)(o[k] * 255.0f + 0.5f);
      else { unsigned short v = (unsigned short)(o[k] * 65535.0f + 0.5f); memcpy(d, &v, 2); d += 2; }
    }
  }
  return dst;
}

#ifdef GL_TEXTURE_EXT_ENFORCE_POT
static int texext_pot(GLint v) { return v >= 1 && (v & (v - 1)) == 0; }
#endif

static void texext_teximage(int is1d, GLenum target, GLint level, GLint comp, GLsizei w, GLsizei h,
                            GLint border, GLenum format, GLenum type, const void *pixels) {
  int proxy = (target == (is1d ? GL_PROXY_TEXTURE_1D_EXT : GL_PROXY_TEXTURE_2D_EXT));
  texext_fmt f; GLint maxsz = 0, bound = 0;
  int tooLarge; texext_rec *rec;
  if (!proxy && target != (is1d ? GL_TEXTURE_1D : GL_TEXTURE_2D)) { texext_err(GL_INVALID_ENUM); return; }
  if (!texext_resolve(comp, &f)) { texext_err(GL_INVALID_ENUM); return; }
  if (level < 0 || level >= TEXEXT_MAX_LEVELS || w < 0 || h < 0 || border < 0) { texext_err(GL_INVALID_VALUE); return; }
#ifdef GL_TEXTURE_EXT_ENFORCE_POT
  if (!texext_pot(w - 2 * border) || (!is1d && !texext_pot(h - 2 * border))) { texext_err(GL_INVALID_VALUE); return; }
#endif
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxsz);
  if (proxy)
    tooLarge = (((long long)w << level) > maxsz) || (!is1d && (((long long)h << level) > maxsz));
  else
    tooLarge = (w > maxsz) || (h > maxsz);

  if (proxy) {                           /* does not touch the real texture; no TEXTURE_TOO_LARGE */
    texext_pl *p = &texext_st.proxy[is1d ? 0 : 1][level];
    memset(p, 0, sizeof *p);
    if (!tooLarge) { p->w = w; p->h = is1d ? 0 : h; p->b = border; p->comp = comp; memcpy(p->size, f.size, 6); }
    return;
  }
  if (tooLarge) { texext_err(GL_TEXTURE_TOO_LARGE_EXT); return; }
  if (border != 0) { texext_err(GL_INVALID_VALUE); return; }

  glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
  rec = bound ? texext_find((GLuint)bound, 1) : NULL;
  if (rec && rec->base != f.base) {      /* swizzle is per-texture => apply on format change */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, f.swz[0]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, f.swz[1]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, f.swz[2]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, f.swz[3]);
    rec->base = f.base;
  }

  {
    GLenum outType = (f.bits == 8) ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT;
    const void *data = pixels; unsigned char *tmp = NULL;
    GLint al = 4, rl = 0, sr = 0, sp = 0;
    if (pixels && !texext_passthru(&f, format, type)) {
      GLint pbo = 0;
      if (!texext_nsrc(format) || !texext_tsize(type)) { texext_err(GL_INVALID_ENUM); return; }
      glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
      if (pbo) { texext_err(GL_INVALID_OPERATION); return; }
      glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
      glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
      glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
      glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
      tmp = texext_convert(&f, format, type, w, h, (const unsigned char *)pixels, al, rl, sr, sp);
      if (!tmp) { texext_err(GL_OUT_OF_MEMORY); return; }
      data = tmp;
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    }
    glTexImage2D(GL_TEXTURE_2D, level, (GLint)f.glInternal, w, h, 0, f.glFormat, outType, data);
    if (tmp) {
      glPixelStorei(GL_UNPACK_ALIGNMENT, al); glPixelStorei(GL_UNPACK_ROW_LENGTH, rl);
      glPixelStorei(GL_UNPACK_SKIP_ROWS, sr); glPixelStorei(GL_UNPACK_SKIP_PIXELS, sp);
      free(tmp);
    }
  }
  if (rec) { rec->comp[level] = comp; memcpy(rec->size[level], f.size, 6); }
}

void glTexImage1DEXT(GLenum target, GLint level, GLint components, GLsizei width,
                     GLint border, GLenum format, GLenum type, const void *pixels) {
  texext_teximage(1, target, level, components, width, 1, border, format, type, pixels);
}
void glTexImage2DEXT(GLenum target, GLint level, GLint components, GLsizei width, GLsizei height,
                     GLint border, GLenum format, GLenum type, const void *pixels) {
  texext_teximage(0, target, level, components, width, height, border, format, type, pixels);
}

static int texext_sizeidx(GLenum pname) {
  return (pname >= GL_TEXTURE_RED_SIZE_EXT && pname <= GL_TEXTURE_INTENSITY_SIZE_EXT)
         ? (int)(pname - GL_TEXTURE_RED_SIZE_EXT) : -1;
}

void glGetTexLevelParameterivEXT(GLenum target, GLint level, GLenum pname, GLint *params) {
  int p1 = (target == GL_PROXY_TEXTURE_1D_EXT), p2 = (target == GL_PROXY_TEXTURE_2D_EXT),
      p3 = (target == GL_PROXY_TEXTURE_3D_EXT), idx;
  if (level < 0 || level >= TEXEXT_MAX_LEVELS) { texext_err(GL_INVALID_VALUE); return; }
  if (p1 || p2 || p3) {
    const texext_pl *p = &texext_st.proxy[p1 ? 0 : p2 ? 1 : 2][level];
    switch (pname) {
      case GL_TEXTURE_WIDTH:      *params = p->w; return;
      case GL_TEXTURE_HEIGHT:     if (p1) { texext_err(GL_INVALID_ENUM); return; } *params = p->h; return;
      case GL_TEXTURE_DEPTH_EXT:  if (!p3) { texext_err(GL_INVALID_ENUM); return; } *params = p->d; return;
      case GL_TEXTURE_BORDER:     *params = p->b; return;
      case GL_TEXTURE_COMPONENTS: *params = p->comp; return;
      default:
        idx = texext_sizeidx(pname);
        if (idx < 0) { texext_err(GL_INVALID_ENUM); return; }
        *params = p->size[idx]; return;
    }
  }
  if (target != GL_TEXTURE_2D && target != GL_TEXTURE_1D && target != GL_TEXTURE_3D_EXT) { texext_err(GL_INVALID_ENUM); return; }
  {
    GLint bound = 0; texext_rec *rec;
    GLenum gt = (target == GL_TEXTURE_3D_EXT) ? GL_TEXTURE_3D : GL_TEXTURE_2D;
    glGetIntegerv(target == GL_TEXTURE_3D_EXT ? GL_TEXTURE_BINDING_3D : GL_TEXTURE_BINDING_2D, &bound);
    rec = bound ? texext_find((GLuint)bound, 0) : NULL;
    switch (pname) {
      case GL_TEXTURE_BORDER: *params = 0; return;
      case GL_TEXTURE_DEPTH_EXT:
        if (target != GL_TEXTURE_3D_EXT) { texext_err(GL_INVALID_ENUM); return; }
        glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_DEPTH, params); return;
      case GL_TEXTURE_COMPONENTS:
        if (rec && rec->comp[level]) { *params = rec->comp[level]; return; }
        glGetTexLevelParameteriv(gt, level, GL_TEXTURE_INTERNAL_FORMAT, params); return;
      default:
        idx = texext_sizeidx(pname);
        if (idx >= 0) { *params = rec ? rec->size[level][idx] : 0; return; }
        glGetTexLevelParameteriv(gt, level, pname, params); return;
    }
  }
}
void glGetTexLevelParameterfvEXT(GLenum target, GLint level, GLenum pname, GLfloat *params) {
  GLint v = 0; glGetTexLevelParameterivEXT(target, level, pname, &v); *params = (GLfloat)v;
}

void glTexEnviEXT(GLenum target, GLenum pname, GLint param) {
  if (target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_MODE) { texext_err(GL_INVALID_ENUM); return; }
  switch ((GLenum)param) {
    case GL_REPLACE_EXT: case GL_MODULATE: case GL_BLEND: case GL_DECAL: texext_st.mode = (GLenum)param; return;
  }
  texext_err(GL_INVALID_ENUM);
}

GLenum glGetErrorEXT(void) {
  GLenum e = texext_st.err;
  if (e) { texext_st.err = 0; return e; }
  return glGetError();
}

void glTexExtDeleteTextures(GLsizei n, const GLuint *t) {
  GLsizei i; size_t j;
  for (i = 0; i < n; i++)
    for (j = 0; j < texext_nrec; j++)
      if (texext_recs[j].id == t[i]) { texext_recs[j] = texext_recs[--texext_nrec]; break; }
  glDeleteTextures(n, t);
}

int glTexExtGetShaderFormat(GLuint tex) {
  texext_rec *r = texext_find(tex, 0);
  if (!r) return TEXEXT_FMT_RGBA;
  switch (r->base) {
    case GL_ALPHA: return TEXEXT_FMT_ALPHA;
    case GL_LUMINANCE: return TEXEXT_FMT_LUMINANCE;
    case GL_LUMINANCE_ALPHA: return TEXEXT_FMT_LUMINANCE_ALPHA;
    case GL_INTENSITY_EXT: return TEXEXT_FMT_INTENSITY;
    case GL_RGB: return TEXEXT_FMT_RGB;
  }
  return TEXEXT_FMT_RGBA;
}
int glTexExtGetShaderMode(void) {
  switch (texext_st.mode) {
    case GL_MODULATE: return TEXEXT_MODE_MODULATE;
    case GL_BLEND: return TEXEXT_MODE_BLEND;
    case GL_DECAL: return TEXEXT_MODE_DECAL;
  }
  return TEXEXT_MODE_REPLACE;
}
void glTexExtSetUniforms(GLint locMode, GLint locFmt, GLuint tex) {
  if (locMode >= 0) glUniform1i(locMode, glTexExtGetShaderMode());
  if (locFmt >= 0) glUniform1i(locFmt, glTexExtGetShaderFormat(tex));
}
#endif /* GL_TEXTURE_EXT_IMPLEMENTATION */
