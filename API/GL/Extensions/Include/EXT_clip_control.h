#ifndef ZF_EXT_CLIP_CONTROL_H
#define ZF_EXT_CLIP_CONTROL_H
#include <GLES3/gl32.h>

/* GL_EXT_clip_control
 * Rewrites gl_Position; UPPER_LEFT flips the winding.
 */
#define ZF_EXT_CLIP_CONTROL_NAME "GL_EXT_clip_control"

#ifndef GL_LOWER_LEFT_EXT
#define GL_LOWER_LEFT_EXT 0x8CA1
#endif
#ifndef GL_UPPER_LEFT_EXT
#define GL_UPPER_LEFT_EXT 0x8CA2
#endif
#ifndef GL_NEGATIVE_ONE_TO_ONE_EXT
#define GL_NEGATIVE_ONE_TO_ONE_EXT 0x935E
#endif
#ifndef GL_ZERO_TO_ONE_EXT
#define GL_ZERO_TO_ONE_EXT 0x935F
#endif
#ifndef GL_CLIP_ORIGIN_EXT
#define GL_CLIP_ORIGIN_EXT 0x935C
#endif
#ifndef GL_CLIP_DEPTH_MODE_EXT
#define GL_CLIP_DEPTH_MODE_EXT 0x935D
#endif

#ifdef __cplusplus
extern "C" {
#endif
GL_APICALL void GL_APIENTRY glClipControlEXT(GLenum origin, GLenum depth);
#ifdef __cplusplus
}
#endif

#endif /* ZF_EXT_CLIP_CONTROL_H */
