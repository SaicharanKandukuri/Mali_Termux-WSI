/* Data shared by the PE side (dxgi.dll, malibridge.dll) and the Unix side (malibridge.so). Fixed-size fields only. */
#pragma once
#include <stdint.h>
enum { MALI_CALL_ADAPTER_INFO = 0, MALI_CALL_FORMAT_CAPS = 1 };
#define MALI_FORMATS 128
struct mali_format_caps {
    uint32_t support[MALI_FORMATS];      /* D3D10_FORMAT_SUPPORT bits */
    uint32_t msaa[MALI_FORMATS][4];      /* quality levels for 2, 4, 8, 16 samples */
};
struct mali_adapter_info {
    char     name[128];
    uint32_t vendor_id, device_id, revision;
    uint64_t dedicated_video_memory, shared_system_memory;
};
