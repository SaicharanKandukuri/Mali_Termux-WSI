/*
 * decal_depth_bias.h  -  single-header, GLES 3.x
 *
 * Hardware approximation for "DepthBiasClamp" on decals:
 *   glPolygonOffset(factor, units) + glDepthRangef(0, 1 - ulps*ulp)
 *
 * NOT a true mathematical clamp (factor != 0 remains unbounded), but it is free
 * (no GS, no gl_FragDepth, early-Z preserved). Conceptually tested on Mali-G52.
 *
 * Usage:
 *   DecalBias bias;
 *   decal_bias_init(&bias, 0, -0.25f, -1.0f, 8);   // 0 = query GL_DEPTH_BITS
 *   ...
 *   DecalBiasSaved s;
 *   decal_bias_begin(&bias, &s);
 *   drawDecals();                                   // with GL_LEQUAL
 *   decal_bias_end(&s);
 *
 * "Fast" variants (no glGet*): assume default state is
 * offset disabled and depth range (0,1).
 *
 * Override the GL include with: #define DECAL_BIAS_GL_HEADER <GLES3/gl32.h>
 */
#ifndef DECAL_DEPTH_BIAS_H
#define DECAL_DEPTH_BIAS_H

#ifndef DECAL_BIAS_GL_HEADER
#define DECAL_BIAS_GL_HEADER <GLES3/gl3.h>
#endif
#include DECAL_BIAS_GL_HEADER

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DecalBias {
    GLfloat factor;     /* slope component for glPolygonOffset       */
    GLfloat units;      /* constant component (in "r" units)         */
    GLfloat rangeFar;   /* 1 - ulps * ulp                            */
    GLfloat ulp;        /* 1 / (2^bits - 1)                          */
} DecalBias;

typedef struct DecalBiasSaved {
    GLboolean offsetEnabled;
    GLfloat   factor, units;
    GLfloat   range[2];
} DecalBiasSaved;

/*
 * depthBits: 0 = query GL_DEPTH_BITS from the current framebuffer.
 * For bits <= 0 or > 24 (D32F, etc.) 24 is used (float32 mantissa).
 * ulps: how much to pull back the far end of the range (typically 8, 12, or 16).
 */
/* Pure variant: no GL calls (safe where GL is reached through a function table).
 * depthBits <= 0 or > 24 -> 24. */
static inline void decal_bias_make(DecalBias* b, int depthBits,
                                   GLfloat factor, GLfloat units, int ulps)
{
    if (depthBits <= 0 || depthBits > 24) depthBits = 24;

    b->ulp      = 1.0f / (GLfloat)((1u << depthBits) - 1u);
    b->factor   = factor;
    b->units    = units;
    b->rangeFar = 1.0f - (GLfloat)ulps * b->ulp;
}

static inline void decal_bias_init(DecalBias* b, int depthBits,
                                   GLfloat factor, GLfloat units, int ulps)
{
    if (depthBits <= 0) {
        GLint q = 0;
        glGetIntegerv(GL_DEPTH_BITS, &q);
        depthBits = (int)q;
    }
    decal_bias_make(b, depthBits, factor, units, ulps);
}

/* Safe variant: saves and restores previous state. */
static inline void decal_bias_begin(const DecalBias* b, DecalBiasSaved* s)
{
    s->offsetEnabled = glIsEnabled(GL_POLYGON_OFFSET_FILL);
    glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &s->factor);
    glGetFloatv(GL_POLYGON_OFFSET_UNITS,  &s->units);
    glGetFloatv(GL_DEPTH_RANGE, s->range);

    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(b->factor, b->units);
    glDepthRangef(0.0f, b->rangeFar);
}

static inline void decal_bias_end(const DecalBiasSaved* s)
{
    glDepthRangef(s->range[0], s->range[1]);
    glPolygonOffset(s->factor, s->units);
    if (!s->offsetEnabled) glDisable(GL_POLYGON_OFFSET_FILL);
}

/* Fast variant: no state queries. */
static inline void decal_bias_begin_fast(const DecalBias* b)
{
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(b->factor, b->units);
    glDepthRangef(0.0f, b->rangeFar);
}

static inline void decal_bias_end_fast(void)
{
    glDepthRangef(0.0f, 1.0f);
    glDisable(GL_POLYGON_OFFSET_FILL);
}

#ifdef __cplusplus
}
#endif
#endif /* DECAL_DEPTH_BIAS_H */
