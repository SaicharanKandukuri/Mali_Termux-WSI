/* Reference DRM-AHB sink: logs every frame the fake KMS path presents.
 *
 * Build into libdrm_ahb_log.so and load with:
 *   DRM_AHB_SINK=log DRM_AHB_SINK_LIB=/path/libdrm_ahb_log.so
 *
 * A real host replaces this callback with one that imports the
 * AHardwareBuffer into its display path (for example an Android Surface).
 */
#include <android/hardware_buffer.h>
#include <stdint.h>
#include <stdio.h>

void drm_ahb_sink(AHardwareBuffer* ahb, uint32_t width, uint32_t height, void* user) {
    (void)ahb; (void)user;
    static unsigned long frames;
    fprintf(stderr, "[drm-ahb-log] frame %lu %ux%u\n", ++frames, width, height);
}