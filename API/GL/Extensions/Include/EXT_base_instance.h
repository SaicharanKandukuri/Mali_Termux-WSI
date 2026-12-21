#ifndef ZF_EXT_BASE_INSTANCE_H
#define ZF_EXT_BASE_INSTANCE_H
#include <GLES3/gl32.h>

/* GL_EXT_base_instance
 * Offset += baseinstance * stride for attributes with divisor != 0, then restore.
 */
#define ZF_EXT_BASE_INSTANCE_NAME "GL_EXT_base_instance"


#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glDrawArraysInstancedBaseInstanceEXT(GLenum mode, GLint first, GLsizei count, GLsizei instancecount, GLuint baseinstance);
GL_APICALL void GL_APIENTRY glDrawElementsInstancedBaseInstanceEXT(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount, GLuint baseinstance);
GL_APICALL void GL_APIENTRY glDrawElementsInstancedBaseVertexBaseInstanceEXT(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount, GLint basevertex, GLuint baseinstance);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_BASE_INSTANCE_H */
