#ifndef ZF_EXT_DEBUG_LABEL_H
#define ZF_EXT_DEBUG_LABEL_H
#include <GLES3/gl32.h>

/* GL_EXT_debug_label
 * Translates types to KHR_debug enums. length 0 = NUL-terminated.
 */
#define ZF_EXT_DEBUG_LABEL_NAME "GL_EXT_debug_label"

#ifndef GL_PROGRAM_PIPELINE_OBJECT_EXT
#define GL_PROGRAM_PIPELINE_OBJECT_EXT 0x8A4F
#endif
#ifndef GL_PROGRAM_OBJECT_EXT
#define GL_PROGRAM_OBJECT_EXT 0x8B40
#endif
#ifndef GL_SHADER_OBJECT_EXT
#define GL_SHADER_OBJECT_EXT 0x8B48
#endif
#ifndef GL_BUFFER_OBJECT_EXT
#define GL_BUFFER_OBJECT_EXT 0x9151
#endif
#ifndef GL_QUERY_OBJECT_EXT
#define GL_QUERY_OBJECT_EXT 0x9153
#endif
#ifndef GL_VERTEX_ARRAY_OBJECT_EXT
#define GL_VERTEX_ARRAY_OBJECT_EXT 0x9154
#endif

#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glLabelObjectEXT(GLenum type, GLuint object, GLsizei length, const GLchar *label);
GL_APICALL void GL_APIENTRY glGetObjectLabelEXT(GLenum type, GLuint object, GLsizei bufSize, GLsizei *length, GLchar *label);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_DEBUG_LABEL_H */
