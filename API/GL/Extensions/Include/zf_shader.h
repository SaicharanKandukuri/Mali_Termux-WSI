#pragma once
#include "zf_ext/all.h"
struct zf_blend_state { int enabled; GLenum src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a; };
extern struct zf_blend_state zf_blend;
char *zf_rewrite_fs(const char *src); /* malloc'd, or NULL if nothing to do */
char *zf_rewrite_vs(const char *src); /* apply only if clip control is exposed */
void zf_front_face(GLenum mode);
void zf_apply(GLuint program);
