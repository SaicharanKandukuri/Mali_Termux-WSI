#ifndef ZF_EXT_MULTI_DRAW_ARRAYS_H
#define ZF_EXT_MULTI_DRAW_ARRAYS_H
#include <GLES3/gl32.h>

/* GL_EXT_multi_draw_arrays
 * Loop of draws; skips count == 0.
 */
#define ZF_EXT_MULTI_DRAW_ARRAYS_NAME "GL_EXT_multi_draw_arrays"


#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glMultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count, GLsizei primcount);
GL_APICALL void GL_APIENTRY glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type, const void *const*indices, GLsizei primcount);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_MULTI_DRAW_ARRAYS_H */
