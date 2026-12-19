/* gl_texture_view.c - OES_texture_view emulation. See gl_texture_view.h. */
#include "gl_texture_view.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_TEXTURE_SRGB_DECODE_EXT
#define GL_TEXTURE_SRGB_DECODE_EXT 0x8A48
#define GL_DECODE_EXT              0x8A49
#define GL_SKIP_DECODE_EXT         0x8A4A
#endif

#define HASH 1024
static int tvdbg(void) { static int v = -1; if (v < 0) v = getenv("TV_DEBUG") != NULL; return v; }
#define MINI(a, b) ((a) < (b) ? (a) : (b))

enum { K_PLAIN, K_TIER0, K_TIER2, K_UNSUP };

/* Per-view sampler-ish state (lives in the view, not in the shared store). */
static const GLenum k_pn[] = {
  GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T,
  GL_TEXTURE_WRAP_R, GL_TEXTURE_SWIZZLE_R, GL_TEXTURE_SWIZZLE_G, GL_TEXTURE_SWIZZLE_B,
  GL_TEXTURE_SWIZZLE_A, GL_TEXTURE_COMPARE_MODE, GL_TEXTURE_COMPARE_FUNC,
  GL_TEXTURE_MIN_LOD, GL_TEXTURE_MAX_LOD, GL_DEPTH_STENCIL_TEXTURE_MODE,
  GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL
};
#define NP 16
#define P_BASE 14
#define P_MAX 15
static const GLint k_def[NP] = {
  GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT, GL_REPEAT, GL_REPEAT,
  GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA, GL_NONE, GL_LEQUAL, -1000, 1000,
  GL_DEPTH_COMPONENT, 0, 1000
};

typedef struct tv_tex tv_tex;

typedef struct tv_store {
  GLuint real;                 /* real GL texture (the original, immutable) */
  GLenum target, app_fmt, real_fmt;
  int levels, layers, w, h, d;
  int refs;
  uint64_t version;            /* bumped on every write */
  tv_tex *dirty_proxy;         /* proxy view holding the newest data, or NULL */
  tv_tex *bound;               /* last view whose params were applied to the real texture */
} tv_store;

struct tv_tex {
  GLuint name;                 /* app-visible name */
  GLenum target, app_fmt;
  tv_store *st;
  int immutable, immutable_levels;
  int min_level, num_levels, min_layer, num_layers;   /* cumulative w.r.t. the store */
  int kind, srgb;
  GLint p[NP];
  int dirty;                   /* params changed since last apply */
  GLuint proxy; uint64_t proxy_ver;
  tv_tex *next;
};

struct tv_ctx { tv_hooks h; tv_tex *tab[HASH]; uint64_t epoch; };

/* ---------- format tables (spec tables 8.X.2) ---------- */

static int vclass(GLenum f) {
  switch (f) {
  case GL_RGBA32F: case GL_RGBA32UI: case GL_RGBA32I: return 128;
  case GL_RGB32F: case GL_RGB32UI: case GL_RGB32I: return 96;
  case GL_RGBA16F: case GL_RG32F: case GL_RGBA16UI: case GL_RG32UI:
  case GL_RGBA16I: case GL_RG32I: return 64;
  case GL_RGB16F: case GL_RGB16UI: case GL_RGB16I: return 48;
  case GL_RG16F: case GL_R11F_G11F_B10F: case GL_R32F: case GL_RGB10_A2UI:
  case GL_RGBA8UI: case GL_RG16UI: case GL_R32UI: case GL_RGBA8I: case GL_RG16I:
  case GL_R32I: case GL_RGB10_A2: case GL_RGBA8: case GL_RGBA8_SNORM:
  case GL_SRGB8_ALPHA8: case GL_RGB9_E5: return 32;
  case GL_RGB8: case GL_RGB8_SNORM: case GL_SRGB8: case GL_RGB8UI: case GL_RGB8I: return 24;
  case GL_R16F: case GL_RG8UI: case GL_R16UI: case GL_RG8I: case GL_R16I:
  case GL_RG8: case GL_RG8_SNORM: return 16;
  case GL_R8UI: case GL_R8I: case GL_R8: case GL_R8_SNORM: return 8;
  default: break;
  }
  if (f >= 0x83F0 && f <= 0x83F3) return 1000 + f - 0x83F0;      /* S3TC linear */
  if (f >= 0x8C4C && f <= 0x8C4F) return 1000 + f - 0x8C4C;      /* S3TC sRGB */
  if (f == 0x8DBB || f == 0x8DBC) return 1010;                    /* RGTC1 */
  if (f == 0x8DBD || f == 0x8DBE) return 1011;                    /* RGTC2 */
  if (f == 0x8E8C || f == 0x8E8D) return 1012;                    /* BPTC UNORM */
  if (f == 0x8E8E || f == 0x8E8F) return 1013;                    /* BPTC FLOAT */
  if (f >= 0x9270 && f <= 0x9273) return 1020 + ((f - 0x9270) >> 1); /* EAC R11 / RG11 */
  if (f >= 0x9274 && f <= 0x9279) return 1022 + ((f - 0x9274) >> 1); /* ETC2 RGB / RGBA1 / EAC RGBA */
  if (f >= 0x93B0 && f <= 0x93BD) return 2000 + f - 0x93B0;      /* ASTC 2D */
  if (f >= 0x93D0 && f <= 0x93DD) return 2000 + f - 0x93D0;
  if (f >= 0x93C0 && f <= 0x93C9) return 2100 + f - 0x93C0;      /* ASTC 3D */
  if (f >= 0x93E0 && f <= 0x93E9) return 2100 + f - 0x93E0;
  return -1;
}

static int is_compressed(GLenum f) { return vclass(f) >= 1000; }

/* sRGB format -> its linear twin (identity for everything else). */
static GLenum lin(GLenum f) {
  if (f == GL_SRGB8_ALPHA8) return GL_RGBA8;
  if (f == GL_SRGB8) return GL_RGB8;
  if (f >= 0x8C4C && f <= 0x8C4F) return f - 0x8C4C + 0x83F0;
  if (f == 0x8E8D) return 0x8E8C;
  if (f == 0x9275 || f == 0x9277 || f == 0x9279) return f - 1;
  if (f >= 0x93D0 && f <= 0x93DD) return f - 0x93D0 + 0x93B0;
  if (f >= 0x93E0 && f <= 0x93E9) return f - 0x93E0 + 0x93C0;
  return f;
}
static int is_srgb(GLenum f) { return lin(f) != f; }

/* Formats legal for glBindImageTexture in ES 3.1. */
static int img_ok(GLenum f) {
  switch (f) {
  case GL_RGBA32F: case GL_RGBA32I: case GL_RGBA32UI:
  case GL_RGBA16F: case GL_RGBA16I: case GL_RGBA16UI:
  case GL_RGBA8: case GL_RGBA8_SNORM: case GL_RGBA8I: case GL_RGBA8UI:
  case GL_R32F: case GL_R32I: case GL_R32UI: return 1;
  default: return 0;
  }
}

/* Table 8.X.1 */
static int target_ok(const tv_hooks *h, GLenum o, GLenum n) {
  const GLenum none = (GLenum)-1;
  GLenum cube = GL_TEXTURE_CUBE_MAP, arr = GL_TEXTURE_2D_ARRAY, t2 = GL_TEXTURE_2D;
  GLenum ca = h->has_cube_array ? GL_TEXTURE_CUBE_MAP_ARRAY : none;
  GLenum ms = GL_TEXTURE_2D_MULTISAMPLE;
  GLenum ma = h->has_ms_array ? GL_TEXTURE_2D_MULTISAMPLE_ARRAY : none;
  switch (o) {
  case GL_TEXTURE_2D:             return n == t2 || n == arr;
  case GL_TEXTURE_3D:             return n == GL_TEXTURE_3D;
  case GL_TEXTURE_CUBE_MAP:       return n == cube || n == t2 || n == arr || n == ca;
  case GL_TEXTURE_2D_ARRAY:       return n == arr || n == t2 || n == cube || n == ca;
  case GL_TEXTURE_CUBE_MAP_ARRAY: return h->has_cube_array &&
                                         (n == GL_TEXTURE_CUBE_MAP_ARRAY || n == arr || n == t2 || n == cube);
  case GL_TEXTURE_2D_MULTISAMPLE: return n == ms || n == ma;
  case GL_TEXTURE_2D_MULTISAMPLE_ARRAY: return h->has_ms_array && (n == ms || n == ma);
  default: return 0;                /* TEXTURE_BUFFER and unknown: no views */
  }
}

/* ---------- object table ---------- */

GLuint tv_on_delete(tv_ctx *c, GLuint name);
static int lvl(int x, int l) { x >>= l; return x ? x : 1; }

static tv_tex *find(tv_ctx *c, GLuint n) {
  for (tv_tex *t = c->tab[n % HASH]; t; t = t->next) if (t->name == n) return t;
  return NULL;
}
static tv_tex *add(tv_ctx *c, GLuint n) {
  tv_tex *t = find(c, n);
  if (t) return t;
  t = calloc(1, sizeof *t);
  t->name = n;
  memcpy(t->p, k_def, sizeof k_def);
  t->next = c->tab[n % HASH]; c->tab[n % HASH] = t;
  return t;
}

tv_ctx *tv_create(const tv_hooks *h) {
  tv_ctx *c = calloc(1, sizeof *c);
  c->h = *h;
  return c;
}
void tv_destroy(tv_ctx *c) {
  /* Frees bookkeeping only; real GL objects (incl. proxies) die with the GL context. */
  for (int i = 0; i < HASH; i++)
    for (tv_tex *t = c->tab[i], *n; t; t = n) {
      n = t->next;
      if (t->st && --t->st->refs == 0) free(t->st);
      free(t);
    }
  free(c);
}

/* The driver just handed out `name`, so it is a brand-new object: anything tv still remembers
 * under that name is stale (the old texture was deleted through a path tv did not see, e.g.
 * shim-internal code calling the real glDeleteTextures). */
void tv_on_gen(tv_ctx *c, GLuint name) {
  tv_tex *old = find(c, name);
  if (old) {
    if (tvdbg()) fprintf(stderr, "[tv] gen: name %u still registered (target=0x%x st=%d): stale, resetting\n",
                         name, old->target, old->st != NULL);
    (void)tv_on_delete(c, name);          /* detach only: never delete the real object, the name is live again */
  }
  add(c, name);
}

void tv_on_bind(tv_ctx *c, GLenum target, GLuint name) {
  if (!name) return;
  tv_tex *t = add(c, name);
  if (!t->target) {
    t->target = target;
    if (tvdbg()) fprintf(stderr, "[tv] first bind: name=%u target=0x%x\n", name, target);
  }
}

/* ---------- tier 2 proxy ---------- */

static void copy_range(tv_ctx *c, tv_tex *v, int to_proxy) {
  tv_store *s = v->st;
  for (int l = 0; l < v->num_levels; l++) {
    int sl = v->min_level + l;
    int w = lvl(s->w, sl), h = lvl(s->h, sl);
    int is3d = s->target == GL_TEXTURE_3D;
    int d = is3d ? lvl(s->d, sl) : v->num_layers;
    int z = is3d ? 0 : v->min_layer;
    if (to_proxy)
      c->h.CopyImageSubData(s->real, s->target, sl, 0, 0, z,
                            v->proxy, v->target, l, 0, 0, 0, w, h, d);
    else
      c->h.CopyImageSubData(v->proxy, v->target, l, 0, 0, 0,
                            s->real, s->target, sl, 0, 0, z, w, h, d);
  }
}

static void ensure_proxy(tv_ctx *c, tv_tex *v) {
  if (v->proxy) return;
  tv_store *s = v->st;
  GLenum rf = c->h.RealFormat ? c->h.RealFormat(v->app_fmt) : v->app_fmt;
  int w = lvl(s->w, v->min_level), h = lvl(s->h, v->min_level);
  c->h.GenTextures(1, &v->proxy);
  c->h.BindTexture(v->target, v->proxy);
  if (v->target == GL_TEXTURE_2D || v->target == GL_TEXTURE_CUBE_MAP)
    c->h.TexStorage2D(v->target, v->num_levels, rf, w, h);
  else {
    int d = v->target == GL_TEXTURE_3D ? lvl(s->d, v->min_level) : v->num_layers;
    c->h.TexStorage3D(v->target, v->num_levels, rf, w, h, d);
  }
  v->proxy_ver = (uint64_t)-1;          /* force the first forward copy */
  v->dirty = 1;
}

/* Write back the proxy that holds the newest data (unless it is `except`). */
static void flush(tv_ctx *c, tv_store *s, tv_tex *except) {
  tv_tex *d = s->dirty_proxy;
  if (d && d != except) {
    copy_range(c, d, 0);
    s->version++;
    d->proxy_ver = s->version;
    s->dirty_proxy = NULL;
    c->epoch++;
  }
}

/* ---------- storage / delete ---------- */

void tv_on_storage(tv_ctx *c, GLuint name, GLenum target, GLenum app_fmt,
                   GLsizei levels, GLsizei w, GLsizei h, GLsizei depth) {
  tv_tex *t = add(c, name);
  tv_store *s = calloc(1, sizeof *s);
  s->real = name; s->target = target; s->app_fmt = app_fmt;
  s->real_fmt = c->h.RealFormat ? c->h.RealFormat(app_fmt) : app_fmt;
  s->levels = levels; s->w = w; s->h = h;
  s->d = target == GL_TEXTURE_3D ? depth : 1;
  s->refs = 1;
  switch (target) {                      /* spec 8.17 */
  case GL_TEXTURE_2D_ARRAY: case GL_TEXTURE_CUBE_MAP_ARRAY:
  case GL_TEXTURE_2D_MULTISAMPLE_ARRAY: s->layers = depth; break;
  case GL_TEXTURE_CUBE_MAP: s->layers = 6; break;
  default: s->layers = 1;
  }
  t->target = target; t->app_fmt = app_fmt; t->st = s;
  t->immutable = 1; t->immutable_levels = levels;
  t->num_levels = levels; t->num_layers = s->layers;
  t->kind = K_PLAIN;
}

GLuint tv_on_delete(tv_ctx *c, GLuint name) {
  tv_tex **pp = &c->tab[name % HASH], *t;
  while ((t = *pp) && t->name != name) pp = &t->next;
  if (!t) return name;
  *pp = t->next;
  GLuint real = 0;
  if (!t->st) real = name;
  else {
    tv_store *s = t->st;
    flush(c, s, NULL);                   /* never lose data held by a proxy */
    if (s->bound == t) s->bound = NULL;
    if (--s->refs == 0) { real = s->real; free(s); }
  }
  if (t->proxy) c->h.DeleteTextures(1, &t->proxy);
  free(t);
  return real;                           /* caller deletes this real name, if nonzero */
}

/* ---------- TextureViewOES ---------- */

static GLenum tv_texture_view_impl(tv_ctx *c, GLuint tex, GLenum target, GLuint orig, GLenum ifmt,
                       GLuint minlevel, GLuint numlevels, GLuint minlayer, GLuint numlayers) {
  const tv_hooks *h = &c->h;
  if (!tex) return GL_INVALID_VALUE;
  /* lenient_names: tolerate a glGenTextures that was not routed through tv_on_gen */
  tv_tex *v = h->lenient_names ? add(c, tex) : find(c, tex);
  if (!v || v->target || v->st) return GL_INVALID_OPERATION;
  tv_tex *o = find(c, orig);
  if (!o) return GL_INVALID_VALUE;
  if (!o->st || !o->immutable) return GL_INVALID_OPERATION;
  tv_store *s = o->st;
  if (!target_ok(h, o->target, target)) return GL_INVALID_OPERATION;

  int co = vclass(o->app_fmt), cn = vclass(ifmt);
  if (co >= 0 ? co != cn : o->app_fmt != ifmt) return GL_INVALID_OPERATION;

  if (minlevel >= (GLuint)o->num_levels || minlayer >= (GLuint)o->num_layers)
    return GL_INVALID_VALUE;
  GLuint nl = MINI(numlevels, (GLuint)o->num_levels - minlevel);
  GLuint ny = MINI(numlayers, (GLuint)o->num_layers - minlayer);

  if (target == GL_TEXTURE_CUBE_MAP && ny != 6) return GL_INVALID_VALUE;
  if (target == GL_TEXTURE_CUBE_MAP_ARRAY && (ny % 6)) return GL_INVALID_VALUE;
  if ((target == GL_TEXTURE_2D || target == GL_TEXTURE_3D ||
       target == GL_TEXTURE_2D_MULTISAMPLE) && numlayers != 1) return GL_INVALID_VALUE;
  if ((target == GL_TEXTURE_CUBE_MAP || target == GL_TEXTURE_CUBE_MAP_ARRAY) && s->w != s->h)
    return GL_INVALID_OPERATION;
  {
    int lim = target == GL_TEXTURE_CUBE_MAP || target == GL_TEXTURE_CUBE_MAP_ARRAY ? h->max_cube
            : target == GL_TEXTURE_3D ? h->max_3d : h->max_tex;
    if (lim && (s->w > lim || s->h > lim || (target == GL_TEXTURE_3D && s->d > lim)))
      return GL_INVALID_OPERATION;
    if (h->max_layers && target == GL_TEXTURE_2D_ARRAY && (int)ny > h->max_layers)
      return GL_INVALID_OPERATION;
  }

  v->st = s; s->refs++;
  v->target = target; v->app_fmt = ifmt;
  v->immutable = 1; v->immutable_levels = o->immutable_levels;
  v->min_level = (int)minlevel + o->min_level;
  v->min_layer = (int)minlayer + o->min_layer;
  v->num_levels = (int)nl; v->num_layers = (int)ny;
  v->dirty = 1;

  /* Classify against the STORE's creation format/target (chained views stay flat). */
  int same_fmt = lin(ifmt) == lin(s->app_fmt);
  if (target == s->target && same_fmt) {
    v->kind = K_TIER0;
    if (is_srgb(ifmt) != is_srgb(s->app_fmt))
      v->srgb = is_srgb(s->app_fmt)
              ? (h->has_srgb_decode ? TV_SRGB_SKIP_DECODE : TV_SRGB_SHADER_TO_LINEAR)
              : TV_SRGB_SHADER_TO_SRGB;
    if (h->avoid_shader_variants) {
      int partial_layers = !(v->min_layer == 0 && v->num_layers == s->layers);
      int needs_shader = v->srgb == TV_SRGB_SHADER_TO_LINEAR || v->srgb == TV_SRGB_SHADER_TO_SRGB;
      if ((partial_layers || needs_shader) &&
          target != GL_TEXTURE_2D_MULTISAMPLE && target != GL_TEXTURE_2D_MULTISAMPLE_ARRAY) {
        v->kind = K_TIER2;               /* proxy is view-relative and has the right format */
        v->srgb = TV_SRGB_NONE;
      }
    }
  } else if (target == GL_TEXTURE_2D_MULTISAMPLE || target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY ||
             s->target == GL_TEXTURE_2D_MULTISAMPLE || s->target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY) {
    v->kind = K_UNSUP;                   /* MS cannot be copied */
  } else if (is_compressed(ifmt) && !same_fmt) {
    v->kind = K_UNSUP;                   /* e.g. BC4 UNORM <-> SNORM over a transcoded store */
  } else {
    v->kind = K_TIER2;
  }
  return 0;
}

/* TV_DEBUG=1 in the environment: explain every error returned by TextureView on stderr. */
GLenum tv_texture_view(tv_ctx *c, GLuint tex, GLenum target, GLuint orig, GLenum ifmt,
                       GLuint minlevel, GLuint numlevels, GLuint minlayer, GLuint numlayers) {
  GLenum e = tv_texture_view_impl(c, tex, target, orig, ifmt, minlevel, numlevels, minlayer, numlayers);
  if (e && getenv("TV_DEBUG")) {
    tv_tex *v = find(c, tex), *o = find(c, orig);
    fprintf(stderr, "[tv] TextureView -> 0x%x  tex=%u(%s%s%s) target=0x%x ifmt=0x%x lvl=%u+%u lay=%u+%u\n"
            "[tv]   orig=%u(%s) st=%d imm=%d tgt=0x%x fmt=0x%x levels=%d layers=%d size=%dx%d\n",
            e, tex, v ? "known" : "UNKNOWN name", v && v->target ? ",already-bound" : "", v && v->st ? ",has-storage" : "",
            target, ifmt, minlevel, numlevels, minlayer, numlayers,
            orig, o ? "known" : "UNKNOWN name", o && o->st, o ? o->immutable : 0, o ? o->target : 0,
            o ? o->app_fmt : 0, o ? o->num_levels : 0, o ? o->num_layers : 0,
            o && o->st ? o->st->w : 0, o && o->st ? o->st->h : 0);
  }
  return e;
}

/* ---------- params ---------- */

static int pidx(GLenum pn) {
  for (int i = 0; i < NP; i++) if (k_pn[i] == pn) return i;
  return -1;
}

int tv_on_param(tv_ctx *c, GLuint name, GLenum pname, GLint v) {
  tv_tex *t = add(c, name);
  int i = pidx(pname);
  if (i >= 0) { t->p[i] = v; t->dirty = 1; }
  return t->st && i >= 0 && (t->st->refs > 1 || t->kind != K_PLAIN);   /* deferred to bind time */
}

int tv_get_param(tv_ctx *c, GLuint name, GLenum pname, GLint *out) {
  tv_tex *t = find(c, name);
  if (!t) return 0;
  switch (pname) {
  case GL_TEXTURE_VIEW_MIN_LEVEL_OES:  *out = t->min_level; return 1;
  case GL_TEXTURE_VIEW_NUM_LEVELS_OES: *out = t->num_levels; return 1;
  case GL_TEXTURE_VIEW_MIN_LAYER_OES:  *out = t->min_layer; return 1;
  case GL_TEXTURE_VIEW_NUM_LAYERS_OES: *out = t->num_layers; return 1;
  case GL_TEXTURE_IMMUTABLE_LEVELS:    *out = t->immutable_levels; return 1;
  case GL_TEXTURE_BASE_LEVEL: case GL_TEXTURE_MAX_LEVEL:   /* view-relative */
    if (!t->st || (t->st->refs == 1 && t->kind == K_PLAIN)) return 0;
    *out = t->p[pname == GL_TEXTURE_BASE_LEVEL ? P_BASE : P_MAX]; return 1;
  default: return 0;
  }
}

/* Apply a view's own state to the real texture it is about to use. */
static void apply(tv_ctx *c, tv_tex *t, GLuint real, GLenum target, int level_off) {
  const tv_hooks *h = &c->h;
  h->BindTexture(target, real);
  if (target == GL_TEXTURE_2D_MULTISAMPLE || target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY)
    return;                              /* no sampler state on MS textures */
  for (int i = 0; i < NP; i++) {
    GLint v = t->p[i];
    if (i == P_BASE) v += level_off;
    else if (i == P_MAX) v = level_off + MINI(v, t->num_levels - 1);
    h->TexParameteri(target, k_pn[i], v);
  }
  if (h->has_srgb_decode)
    h->TexParameteri(target, GL_TEXTURE_SRGB_DECODE_EXT,
                     t->srgb == TV_SRGB_SKIP_DECODE ? GL_SKIP_DECODE_EXT : GL_DECODE_EXT);
}

/* ---------- resolve / write tracking ---------- */

int tv_resolve(tv_ctx *c, GLuint name, int for_image, tv_bound *o) {
  tv_tex *t = find(c, name);
  if (!t || !t->st) return 0;
  tv_store *s = t->st;
  memset(o, 0, sizeof *o);
  o->real = s->real; o->target = s->target;
  o->level_off = t->min_level; o->layer_off = t->min_layer;
  o->num_levels = t->num_levels; o->num_layers = t->num_layers;
  o->srgb_mode = t->srgb;
  o->shared = s->refs > 1;

  if (s->refs == 1 && t->kind == K_PLAIN) { s->bound = NULL; return 1; }  /* untouched fast path */

  flush(c, s, t->kind == K_TIER2 ? t : NULL);

  /* Tier 1: same-size image formats are reinterpreted natively by glBindImageTexture. */
  if (for_image && t->kind != K_UNSUP && img_ok(s->real_fmt) && img_ok(t->app_fmt) &&
      vclass(s->app_fmt) == vclass(t->app_fmt)) {
    o->tier = 1;                         /* caller: layered=TRUE + layer_off uniform, or layer+layer_off */
    return 1;
  }

  switch (t->kind) {
  case K_UNSUP: {
    static int warned;
    if (!warned) { warned = 1; fprintf(stderr, "gl_texture_view: unsupported view reinterpretation "
                                       "(MS, or signed/unsigned compressed over transcoded store)\n"); }
    o->tier = -1;
    return 1;
  }
  case K_TIER2:
    ensure_proxy(c, t);
    if (t->proxy_ver != s->version && s->dirty_proxy != t) {
      copy_range(c, t, 1);
      t->proxy_ver = s->version;
    }
    o->real = t->proxy; o->target = t->target; o->tier = 2;
    o->level_off = 0; o->layer_off = 0;  /* proxy is already view-relative */
    o->srgb_mode = TV_SRGB_NONE;
    if (t->dirty) { apply(c, t, t->proxy, t->target, 0); t->dirty = 0; }
    return 1;
  default:                               /* K_TIER0 and plain-with-views */
    o->tier = 0;
    if (s->bound != t || t->dirty) {
      apply(c, t, s->real, s->target, t->min_level);
      s->bound = t; t->dirty = 0;
    }
    return 1;
  }
}

void tv_mark_written(tv_ctx *c, GLuint name) {
  tv_tex *t = find(c, name);
  if (!t || !t->st || (t->st->refs == 1 && t->kind == K_PLAIN)) return;
  tv_store *s = t->st;
  c->epoch++;
  if (t->kind == K_TIER2) { flush(c, s, t); s->dirty_proxy = t; }   /* proxy is newest */
  else { flush(c, s, NULL); s->version++; }
}

void tv_mark_store_written(tv_ctx *c, GLuint name) {
  tv_tex *t = find(c, name);
  if (!t || !t->st || (t->st->refs == 1 && t->kind == K_PLAIN)) return;
  tv_store *s = t->st;
  c->epoch++;
  flush(c, s, NULL);                      /* a proxy holding newer data must land first */
  s->version++;                           /* every proxy (including t's own) is now stale */
}

uint64_t tv_epoch(tv_ctx *c) { return c->epoch; }

void tv_sync(tv_ctx *c, GLuint name) {
  tv_tex *t = find(c, name);
  if (!t || !t->st || (t->st->refs == 1 && t->kind == K_PLAIN)) return;
  tv_store *s = t->st;
  flush(c, s, t->kind == K_TIER2 ? t : NULL);
  if (t->kind == K_TIER2 && t->proxy && s->dirty_proxy != t && t->proxy_ver != s->version) {
    copy_range(c, t, 1);
    t->proxy_ver = s->version;
  }
}
