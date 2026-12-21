#ifndef ZF_EXT_INSTANCED_ARRAYS_H
#define ZF_EXT_INSTANCED_ARRAYS_H
#include <GLES3/gl32.h>

/* GL_EXT_instanced_arrays
 * Direct alias of ES 3.0.
 */
#define ZF_EXT_INSTANCED_ARRAYS_NAME "GL_EXT_instanced_arrays"

#ifndef GL_VERTEX_ATTRIB_ARRAY_DIVISOR_EXT
#define GL_VERTEX_ATTRIB_ARRAY_DIVISOR_EXT 0x88FE
#endif

#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glDrawArraysInstancedEXT(GLenum mode, GLint start, GLsizei count, GLsizei primcount);
GL_APICALL void GL_APIENTRY glDrawElementsInstancedEXT(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei primcount);
GL_APICALL void GL_APIENTRY glVertexAttribDivisorEXT(GLuint index, GLuint divisor);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_INSTANCED_ARRAYS_H */
