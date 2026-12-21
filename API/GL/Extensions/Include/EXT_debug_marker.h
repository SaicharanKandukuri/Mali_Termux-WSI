#ifndef ZF_EXT_DEBUG_MARKER_H
#define ZF_EXT_DEBUG_MARKER_H
#include <GLES3/gl32.h>

/* GL_EXT_debug_marker
 * Maps to KHR_debug. length 0 = NUL-terminated.
 */
#define ZF_EXT_DEBUG_MARKER_NAME "GL_EXT_debug_marker"


#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glInsertEventMarkerEXT(GLsizei length, const GLchar *marker);
GL_APICALL void GL_APIENTRY glPushGroupMarkerEXT(GLsizei length, const GLchar *marker);
GL_APICALL void GL_APIENTRY glPopGroupMarkerEXT(void);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_DEBUG_MARKER_H */
