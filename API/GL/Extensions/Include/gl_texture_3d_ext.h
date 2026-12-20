/*
 * gl_texture_3d_ext.h  --  GL_EXT_texture3D (legacy desktop GL) over OpenGL ES 3.2
 *
 * Requires gl_texture_ext.h (EXT_texture), which it includes automatically.
 *     #define GL_TEXTURE_3D_EXT_IMPLEMENTATION   // in a single .c/.cpp
 *     #include "gl_texture_3d_ext.h"             // also enables the EXT_texture implementation
 *
 * GL_OES_texture_3D is not needed: on ES >= 3.0 3D textures are core, and the
 * enumerations are identical (TEXTURE_3D_EXT == GL_TEXTURE_3D == GL_TEXTURE_3D_OES = 0x806F,
 * TEXTURE_WRAP_R_EXT, MAX_3D_TEXTURE_SIZE_EXT, UNPACK_SKIP_IMAGES_EXT, UNPACK_IMAGE_HEIGHT_EXT).
 * So glTexParameteri / glGetIntegerv / glPixelStorei can be called directly with _EXT tokens.
 *
 *   - glTexImage3DEXT: legacy formats (ALPHA, LUMINANCE, ...) -> R8/RG8 + swizzle, as in 2D;
 *     CPU conversion respects UNPACK_ROW_LENGTH / SKIP_* / IMAGE_HEIGHT / SKIP_IMAGES.
 *   - glTexParameteriEXT: converts GL_CLAMP -> GL_CLAMP_TO_EDGE (GLES has no CLAMP).
 *   - Proxy: PROXY_TEXTURE_3D_EXT; query: glGetTexLevelParameteriv*EXT (from gl_texture_ext.h)
 *     with TEXTURE_3D_EXT / PROXY_TEXTURE_3D_EXT and TEXTURE_DEPTH_EXT.
 *   - Texture env + sampler3D: same GL_TEXTURE_EXT_GLSL (texExtApply) with texture(sampler3D, ..).
 *
 * Limitations: border != 0 is not supported (INVALID_VALUE); no GetTexImage;
 *             source types UNSIGNED_BYTE / UNSIGNED_SHORT / FLOAT for conversion.
 */
#ifndef GL_TEXTURE_3D_EXT_H
#define GL_TEXTURE_3D_EXT_H

#ifndef GL_UNPACK_SKIP_IMAGES_EXT
#define GL_UNPACK_SKIP_IMAGES_EXT 0x806D
#endif
#ifndef GL_UNPACK_IMAGE_HEIGHT_EXT
#define GL_UNPACK_IMAGE_HEIGHT_EXT 0x806E
#endif
#ifndef GL_TEXTURE_3D_EXT
#define GL_TEXTURE_3D_EXT 0x806F
#endif
#ifndef GL_PROXY_TEXTURE_3D_EXT
#define GL_PROXY_TEXTURE_3D_EXT 0x8070
#endif
#ifndef GL_TEXTURE_WRAP_R_EXT
#define GL_TEXTURE_WRAP_R_EXT 0x8072
#endif
#ifndef GL_MAX_3D_TEXTURE_SIZE_EXT
#define GL_MAX_3D_TEXTURE_SIZE_EXT 0x8073
#endif
#ifndef GL_CLAMP
#define GL_CLAMP 0x2900
#endif
#ifndef GL_TEXTURE_DEPTH_EXT
#define GL_TEXTURE_DEPTH_EXT 0x8071
#endif
#ifdef GL_TEXTURE_3D_EXT_IMPLEMENTATION
#ifndef GL_TEXTURE_EXT_IMPLEMENTATION
#define GL_TEXTURE_EXT_IMPLEMENTATION
#endif
#endif
#include "gl_texture_ext.h"

#ifdef __cplusplus
extern "C" {
#endif

void glTexImage3DEXT(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                     GLsizei depth, GLint border, GLenum format, GLenum type, const void *pixels);
void glTexParameteriEXT(GLenum target, GLenum pname, GLint param);
void glGetTexParameterivEXT(GLenum target, GLenum pname, GLint *params);

#ifdef __cplusplus
}
#endif
#endif /* GL_TEXTURE_3D_EXT_H */

#if defined(GL_TEXTURE_3D_EXT_IMPLEMENTATION) && !defined(GL_TEXTURE_3D_EXT_IMPL_DONE)
#define GL_TEXTURE_3D_EXT_IMPL_DONE

void glTexImage3DEXT(GLenum target, GLint level, GLenum internalformat, GLsizei w, GLsizei h, GLsizei d,
                     GLint border, GLenum format, GLenum type, const void *pixels) {
  int proxy = (target == GL_PROXY_TEXTURE_3D_EXT);
  texext_fmt f; GLint maxsz = 0, bound = 0; int tooLarge; texext_rec *rec;

  if (!proxy && target != GL_TEXTURE_3D_EXT) { texext_err(GL_INVALID_ENUM); return; }
  if ((GLint)internalformat >= 1 && (GLint)internalformat <= 4) { texext_err(GL_INVALID_ENUM); return; }
  if (!texext_resolve((GLint)internalformat, &f)) { texext_err(GL_INVALID_ENUM); return; }
  if (level < 0 || level >= TEXEXT_MAX_LEVELS || w < 0 || h < 0 || d < 0) { texext_err(GL_INVALID_VALUE); return; }
  if (border != 0 && border != 1) { texext_err(GL_INVALID_VALUE); return; }
#ifdef GL_TEXTURE_EXT_ENFORCE_POT
  if (!texext_pot(w - 2 * border) || !texext_pot(h - 2 * border) || !texext_pot(d - 2 * border)) {
    texext_err(GL_INVALID_VALUE); return;
  }
#endif
  glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &maxsz);
  if (proxy)
    tooLarge = (((long long)w << level) > maxsz) || (((long long)h << level) > maxsz) || (((long long)d << level) > maxsz);
  else
    tooLarge = (w > maxsz) || (h > maxsz) || (d > maxsz);

  if (proxy) {
    texext_pl *p = &texext_st.proxy[2][level];
    memset(p, 0, sizeof *p);
    if (!tooLarge) { p->w = w; p->h = h; p->d = d; p->b = border; p->comp = (GLint)internalformat; memcpy(p->size, f.size, 6); }
    return;
  }
  if (tooLarge) { texext_err(GL_TEXTURE_TOO_LARGE_EXT); return; }
  if (border != 0) { texext_err(GL_INVALID_VALUE); return; }   /* GLES limitation */

  glGetIntegerv(GL_TEXTURE_BINDING_3D, &bound);
  rec = bound ? texext_find((GLuint)bound, 1) : NULL;
  if (rec && rec->base != f.base) {
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_R, f.swz[0]);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_G, f.swz[1]);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_B, f.swz[2]);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_A, f.swz[3]);
    rec->base = f.base;
  }

  {
    GLenum outType = (f.bits == 8) ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT;
    const void *data = pixels; unsigned char *tmp = NULL;
    GLint al = 4, rl = 0, sr = 0, sp = 0, ih = 0, si = 0;
    if (pixels && !texext_passthru(&f, format, type)) {
      GLint pbo = 0; GLsizei k;
      size_t nsrc, ts, bpp, rowlen, stride, sliceIn, sliceOut, ob;
      if (!texext_nsrc(format) || !texext_tsize(type)) { texext_err(GL_INVALID_ENUM); return; }
      glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
      if (pbo) { texext_err(GL_INVALID_OPERATION); return; }
      glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
      glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
      glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
      glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
      glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT_EXT, &ih);
      glGetIntegerv(GL_UNPACK_SKIP_IMAGES_EXT, &si);
      nsrc = (size_t)texext_nsrc(format); ts = texext_tsize(type); bpp = nsrc * ts;
      rowlen = rl > 0 ? (size_t)rl : (size_t)w;
      stride = ((rowlen * bpp + (size_t)(al > 0 ? al : 1) - 1) / (size_t)(al > 0 ? al : 1)) * (size_t)(al > 0 ? al : 1);
      sliceIn = (size_t)(ih > 0 ? ih : h) * stride;
      ob = (size_t)f.bits / 8;
      sliceOut = (size_t)w * (size_t)h * (size_t)f.nch * ob;
      tmp = (unsigned char *)malloc(sliceOut * (size_t)d + 1);
      if (!tmp) { texext_err(GL_OUT_OF_MEMORY); return; }
      for (k = 0; k < d; k++) {
        unsigned char *sl = texext_convert(&f, format, type, w, h,
                                           (const unsigned char *)pixels + (size_t)(si + k) * sliceIn, al, rl, sr, sp);
        if (!sl) { free(tmp); texext_err(GL_OUT_OF_MEMORY); return; }
        memcpy(tmp + (size_t)k * sliceOut, sl, sliceOut);
        free(sl);
      }
      data = tmp;
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
      glPixelStorei(GL_UNPACK_IMAGE_HEIGHT_EXT, 0); glPixelStorei(GL_UNPACK_SKIP_IMAGES_EXT, 0);
    }
    glTexImage3D(GL_TEXTURE_3D, level, (GLint)f.glInternal, w, h, d, 0, f.glFormat, outType, data);
    if (tmp) {
      glPixelStorei(GL_UNPACK_ALIGNMENT, al); glPixelStorei(GL_UNPACK_ROW_LENGTH, rl);
      glPixelStorei(GL_UNPACK_SKIP_ROWS, sr); glPixelStorei(GL_UNPACK_SKIP_PIXELS, sp);
      glPixelStorei(GL_UNPACK_IMAGE_HEIGHT_EXT, ih); glPixelStorei(GL_UNPACK_SKIP_IMAGES_EXT, si);
      free(tmp);
    }
  }
  if (rec) { rec->comp[level] = (GLint)internalformat; memcpy(rec->size[level], f.size, 6); }
}

void glTexParameteriEXT(GLenum target, GLenum pname, GLint param) {
  if (target == GL_PROXY_TEXTURE_1D_EXT || target == GL_PROXY_TEXTURE_2D_EXT || target == GL_PROXY_TEXTURE_3D_EXT) {
    texext_err(GL_INVALID_ENUM); return;
  }
  if ((pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T || pname == GL_TEXTURE_WRAP_R_EXT) &&
      param == (GLint)GL_CLAMP)
    param = (GLint)GL_CLAMP_TO_EDGE;
  if (target == GL_TEXTURE_1D) target = GL_TEXTURE_2D;
  glTexParameteri(target, pname, param);
}

void glGetTexParameterivEXT(GLenum target, GLenum pname, GLint *params) {
  if (target == GL_PROXY_TEXTURE_1D_EXT || target == GL_PROXY_TEXTURE_2D_EXT || target == GL_PROXY_TEXTURE_3D_EXT) {
    texext_err(GL_INVALID_ENUM); return;
  }
  if (target == GL_TEXTURE_1D) target = GL_TEXTURE_2D;
  glGetTexParameteriv(target, pname, params);
}
#endif /* GL_TEXTURE_3D_EXT_IMPLEMENTATION */
