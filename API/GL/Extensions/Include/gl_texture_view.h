/* gl_texture_view.h - OES_texture_view emulation (TexStore + TexView).
 * Independent of the shim: all GL access goes through tv_hooks.
 * One tv_ctx per share group. Caller holds the GL lock. */
#ifndef GL_TEXTURE_VIEW_H
#define GL_TEXTURE_VIEW_H

#include <stdint.h>
#ifdef TV_NO_GL_HEADER
#include "gl_texture_view_tokens.h"
#else
#include <GLES3/gl32.h>
#endif

#ifndef GL_TEXTURE_VIEW_MIN_LEVEL_OES
#define GL_TEXTURE_VIEW_MIN_LEVEL_OES  0x82DB
#define GL_TEXTURE_VIEW_NUM_LEVELS_OES 0x82DC
#define GL_TEXTURE_VIEW_MIN_LAYER_OES  0x82DD
#define GL_TEXTURE_VIEW_NUM_LAYERS_OES 0x82DE
#endif
#ifndef GL_TEXTURE_IMMUTABLE_LEVELS
#define GL_TEXTURE_IMMUTABLE_LEVELS    0x82DF
#endif

/* How the shader must treat sRGB mismatch (view vs store format). */
enum {
  TV_SRGB_NONE = 0,
  TV_SRGB_SKIP_DECODE,        /* store sRGB, view linear: done via EXT_texture_sRGB_decode */
  TV_SRGB_SHADER_TO_LINEAR,   /* store sRGB, view linear, no ext: shader variant */
  TV_SRGB_SHADER_TO_SRGB      /* store linear, view sRGB: shader variant */
};

typedef struct tv_hooks {
  void (*GenTextures)(GLsizei, GLuint *);
  void (*DeleteTextures)(GLsizei, const GLuint *);
  void (*BindTexture)(GLenum, GLuint);
  void (*TexParameteri)(GLenum, GLenum, GLint);
  void (*TexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
  void (*TexStorage3D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei);
  void (*CopyImageSubData)(GLuint, GLenum, GLint, GLint, GLint, GLint,
                           GLuint, GLenum, GLint, GLint, GLint, GLint,
                           GLsizei, GLsizei, GLsizei);
  GLenum (*RealFormat)(GLenum app_fmt);   /* BCn -> ASTC equivalent; identity otherwise */
  GLint max_tex, max_cube, max_3d, max_layers;
  unsigned has_srgb_decode : 1, has_cube_array : 1, has_ms_array : 1, has_buffer : 1;
  /* 1 = never ask the shader for help: views that would need a layerOffset or an sRGB
   * conversion in the shader are served by a Tier 2 proxy instead (no shader changes). */
  unsigned avoid_shader_variants : 1;
  /* 1 = a texture name unknown to tv (glGenTextures not tracked) is accepted as a fresh name
   * in TextureView instead of INVALID_OPERATION. Recommended for shims. */
  unsigned lenient_names : 1;
} tv_hooks;

typedef struct tv_ctx tv_ctx;

/* Result of resolving an app texture name to what must really be bound. */
typedef struct tv_bound {
  GLuint real;        /* real GL name to bind */
  GLenum target;      /* real GL target to bind it to */
  int tier;           /* 0 = store/tier0, 1 = image reinterpretation, 2 = proxy, -1 = unsupported */
  int level_off;      /* add to level in TexSubImage*, FBO attach, BindImageTexture */
  int layer_off;      /* add to layer in the same calls; also the shader layerOffset uniform */
  int num_levels, num_layers;   /* view extent (layerCount uniform for textureSize().z) */
  int srgb_mode;      /* TV_SRGB_* */
  int shared;         /* store is used by more than one texture object */
} tv_bound;

tv_ctx *tv_create(const tv_hooks *h);
void    tv_destroy(tv_ctx *c);

/* Lifetime / state tracking: call from the shim's wrappers. */
void   tv_on_gen(tv_ctx *c, GLuint name);
GLuint tv_on_delete(tv_ctx *c, GLuint name);   /* returns the REAL name to delete, or 0 */
void   tv_on_bind(tv_ctx *c, GLenum target, GLuint name);
void   tv_on_storage(tv_ctx *c, GLuint name, GLenum target, GLenum app_fmt,
                     GLsizei levels, GLsizei w, GLsizei h, GLsizei depth);

/* glTextureViewOES: returns 0 or the GL error to raise. */
GLenum tv_texture_view(tv_ctx *c, GLuint texture, GLenum target, GLuint origtexture,
                       GLenum internalformat, GLuint minlevel, GLuint numlevels,
                       GLuint minlayer, GLuint numlayers);

/* Returns 1 if tv owns the texture (bind o->real to o->target), 0 = plain pass-through. */
int  tv_resolve(tv_ctx *c, GLuint name, int for_image, tv_bound *o);

/* TexParameter: records the value; returns 1 when the call must NOT be forwarded to GL. */
int  tv_on_param(tv_ctx *c, GLuint name, GLenum pname, GLint v);
/* GetTexParameter for TEXTURE_VIEW_* and TEXTURE_IMMUTABLE_LEVELS; returns 1 if handled. */
int  tv_get_param(tv_ctx *c, GLuint name, GLenum pname, GLint *out);

/* Call after any write (TexSubImage, FBO draw) that went through this texture's resolved
 * object (store for plain/tier0, proxy for tier 2). */
void tv_mark_written(tv_ctx *c, GLuint name);
/* Same, but for writes that landed in the STORE even though `name` is a tier-2 view
 * (image stores/compute through a tier-1 binding). Never marks the proxy dirty. */
void tv_mark_store_written(tv_ctx *c, GLuint name);

/* Draw-time revalidation. tv_epoch() changes whenever a write may have made some proxy or
 * store stale. tv_sync() only moves DATA (write-back / forward copy): it never binds
 * textures or touches GL state, so it is safe to call right before a draw. */
uint64_t tv_epoch(tv_ctx *c);
void     tv_sync(tv_ctx *c, GLuint name);

#endif
