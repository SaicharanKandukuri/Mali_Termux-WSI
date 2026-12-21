#ifndef ZF_EXT_MAP_BUFFER_RANGE_H
#define ZF_EXT_MAP_BUFFER_RANGE_H
#include <GLES3/gl32.h>

/* GL_EXT_map_buffer_range
 * Direct alias of ES 3.0.
 */
#define ZF_EXT_MAP_BUFFER_RANGE_NAME "GL_EXT_map_buffer_range"

#ifndef GL_MAP_READ_BIT_EXT
#define GL_MAP_READ_BIT_EXT 0x0001
#endif
#ifndef GL_MAP_WRITE_BIT_EXT
#define GL_MAP_WRITE_BIT_EXT 0x0002
#endif
#ifndef GL_MAP_INVALIDATE_RANGE_BIT_EXT
#define GL_MAP_INVALIDATE_RANGE_BIT_EXT 0x0004
#endif
#ifndef GL_MAP_INVALIDATE_BUFFER_BIT_EXT
#define GL_MAP_INVALIDATE_BUFFER_BIT_EXT 0x0008
#endif
#ifndef GL_MAP_FLUSH_EXPLICIT_BIT_EXT
#define GL_MAP_FLUSH_EXPLICIT_BIT_EXT 0x0010
#endif
#ifndef GL_MAP_UNSYNCHRONIZED_BIT_EXT
#define GL_MAP_UNSYNCHRONIZED_BIT_EXT 0x0020
#endif

#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void* GL_APIENTRY glMapBufferRangeEXT(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access);
GL_APICALL void GL_APIENTRY glFlushMappedBufferRangeEXT(GLenum target, GLintptr offset, GLsizeiptr length);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_MAP_BUFFER_RANGE_H */
