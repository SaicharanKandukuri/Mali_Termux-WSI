#ifndef ZF_EXT_MULTI_DRAW_INDIRECT_H
#define ZF_EXT_MULTI_DRAW_INDIRECT_H
#include <GLES3/gl32.h>

/* GL_EXT_multi_draw_indirect
 * Loop over gl*Indirect (ES 3.1). stride 0 = 16 bytes (arrays) / 20 (elements).
 */
#define ZF_EXT_MULTI_DRAW_INDIRECT_NAME "GL_EXT_multi_draw_indirect"


#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glMultiDrawArraysIndirectEXT(GLenum mode, const void *indirect, GLsizei drawcount, GLsizei stride);
GL_APICALL void GL_APIENTRY glMultiDrawElementsIndirectEXT(GLenum mode, GLenum type, const void *indirect, GLsizei drawcount, GLsizei stride);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_MULTI_DRAW_INDIRECT_H */
