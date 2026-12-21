#ifndef ZF_EXT_CLEAR_TEXTURE_H
#define ZF_EXT_CLEAR_TEXTURE_H
#include <GLES3/gl32.h>

/* GL_EXT_clear_texture
 * Upload of a repeated texel with glTexSubImage*; uncompressed formats only. data NULL = zero.
 */
#define ZF_EXT_CLEAR_TEXTURE_NAME "GL_EXT_clear_texture"


#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glClearTexImageEXT(GLuint texture, GLint level, GLenum format, GLenum type, const void *data);
GL_APICALL void GL_APIENTRY glClearTexSubImageEXT(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *data);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_CLEAR_TEXTURE_H */
