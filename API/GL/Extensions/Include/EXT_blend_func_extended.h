#ifndef ZF_EXT_BLEND_FUNC_EXTENDED_H
#define ZF_EXT_BLEND_FUNC_EXTENDED_H
#include <GLES3/gl32.h>

/* GL_EXT_blend_func_extended
 * Emulated via GL_ARM_shader_framebuffer_fetch, see zf_shader.c. FragDataLocation functions are NOT implemented.
 */
#define ZF_EXT_BLEND_FUNC_EXTENDED_NAME "GL_EXT_blend_func_extended"

#ifndef GL_SRC1_COLOR_EXT
#define GL_SRC1_COLOR_EXT 0x88F9
#endif
#ifndef GL_SRC1_ALPHA_EXT
#define GL_SRC1_ALPHA_EXT 0x8589
#endif
#ifndef GL_ONE_MINUS_SRC1_COLOR_EXT
#define GL_ONE_MINUS_SRC1_COLOR_EXT 0x88FA
#endif
#ifndef GL_ONE_MINUS_SRC1_ALPHA_EXT
#define GL_ONE_MINUS_SRC1_ALPHA_EXT 0x88FB
#endif
#ifndef GL_MAX_DUAL_SOURCE_DRAW_BUFFERS_EXT
#define GL_MAX_DUAL_SOURCE_DRAW_BUFFERS_EXT 0x88FC
#endif
#ifndef GL_LOCATION_INDEX_EXT
#define GL_LOCATION_INDEX_EXT 0x930F
#endif

#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glBindFragDataLocationIndexedEXT(GLuint program, GLuint colorNumber, GLuint index, const GLchar *name);
GL_APICALL void GL_APIENTRY glBindFragDataLocationEXT(GLuint program, GLuint color, const GLchar *name);
GL_APICALL GLint GL_APIENTRY glGetProgramResourceLocationIndexEXT(GLuint program, GLenum programInterface, const GLchar *name);
GL_APICALL GLint GL_APIENTRY glGetFragDataIndexEXT(GLuint program, const GLchar *name);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_BLEND_FUNC_EXTENDED_H */
