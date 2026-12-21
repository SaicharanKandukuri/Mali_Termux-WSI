#ifndef ZF_EXT_DEPTH_CLAMP_H
#define ZF_EXT_DEPTH_CLAMP_H
#include <GLES3/gl32.h>

/* GL_EXT_depth_clamp
 * NOT IMPLEMENTED. Needs glEnable hook and shader emulation.
 */
#define ZF_EXT_DEPTH_CLAMP_NAME "GL_EXT_depth_clamp"

#ifndef GL_DEPTH_CLAMP_EXT
#define GL_DEPTH_CLAMP_EXT 0x864F
#endif

#endif /* ZF_EXT_DEPTH_CLAMP_H */
