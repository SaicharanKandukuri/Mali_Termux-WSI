/* Unix side: runs in the Wine process (Bionic) and calls libd3dc10.so. */
#include <string.h>
#include "d3dc_so.h"
#include "bridge.h"

static int adapter_info(void* args) {
    struct mali_adapter_info* out = args;
    d3dc_info i;
    d3dc_device dev = d3dc_create();
    if (!dev) return (int)0xC0000001;           /* STATUS_UNSUCCESSFUL */
    const int ok = d3dc_get_info(dev, &i);
    d3dc_destroy(dev);
    if (!ok) return (int)0xC0000001;
    memcpy(out->name, i.adapter_name, sizeof out->name);
    out->vendor_id = i.vendor_id; out->device_id = i.device_id; out->revision = i.revision;
    out->dedicated_video_memory = i.dedicated_video_memory;
    out->shared_system_memory = i.shared_system_memory;
    return 0;
}

static int format_caps(void* args) {
    struct mali_format_caps* out = args;
    d3dc_device dev = d3dc_create();
    if (!dev) return (int)0xC0000001;
    for (uint32_t f = 0; f < MALI_FORMATS; f++) {
        out->support[f] = f ? d3dc_format_support(dev, f) : 0;
        for (int i = 0; i < 4; i++)
            out->msaa[f][i] = out->support[f] ? d3dc_check_multisample_quality_levels(dev, f, 2u << i) : 0;
    }
    d3dc_destroy(dev);
    return 0;
}

typedef int (*unix_call)(void*);
__attribute__((visibility("default"))) const unix_call __wine_unix_call_funcs[] = { adapter_info, format_caps };
