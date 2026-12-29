/* LocalSizeId (maintenance4) -> LocalSize plus a WorkgroupSize constant, valid on Vulkan 1.1.
 * Spec constants keep working: the composite becomes a spec constant composite. */
#ifndef WSI_VK_M4_SPIRV_H
#define WSI_VK_M4_SPIRV_H
#include "vk_fill_spirv.h"

/* NULL = nothing to change, or unsupported (several different sizes) */
static uint32_t* wsi_m4_rewrite(const uint32_t* code, size_t len, size_t* out_len) {
    if (len < 5 || code[0] != 0x07230203) return NULL;
    const uint32_t* mode = NULL;
    FS_EACH(i) {
        const uint32_t* in = code + i;
        if ((in[0] & 0xffff) != 331 || (in[0] >> 16) != 6 || in[2] != 38) continue;
        if (mode && memcmp(mode + 3, in + 3, 12)) return NULL;
        mode = in;
    }
    if (!mode) return NULL;

    uint32_t type = 0, vec = 0, wgs = 0;
    int spec = 0, found = 0;
    size_t first_fn = len;
    FS_EACH(i) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16;
        if (op == 54) { first_fn = i; break; }
        if (op == 71 && wc > 3 && in[2] == 11 && in[3] == 25) wgs = in[1];
        if ((op == 43 || op == 50 || op == 52) && wc > 3)
            for (int k = 0; k < 3; k++)
                if (in[2] == mode[3 + k]) {
                    if (type && type != in[1]) return NULL;
                    type = in[1]; found |= 1 << k; spec |= op != 43;
                }
    }
    if (found != 7) return NULL;
    FS_EACH(i) {
        const uint32_t* in = code + i;
        if ((in[0] & 0xffff) == 23 && (in[0] >> 16) == 4 && in[2] == type && in[3] == 3) vec = in[1];
    }

    fs_buf b = {0};
    uint32_t next = code[3], size_id = 0;
    int decorated = 0;
    for (int k = 0; k < 5; k++) fs_put(&b, code[k]);
    if (!wgs) size_id = next++;
    for (size_t i = 5; i < len && (code[i] >> 16) && i + (code[i] >> 16) <= len; i += code[i] >> 16) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff;
        if (op == 331 && (in[0] >> 16) == 6 && in[2] == 38) {
            FS(&b, 16, in[1], 17, 1, 1, 1);
            continue;
        }
        if (!wgs && !decorated && op >= 19 && op <= 59) {
            FS(&b, 71, size_id, 11, 25);             /* BuiltIn WorkgroupSize */
            decorated = 1;
        }
        if (!wgs && i == first_fn) {
            if (!vec) { vec = next++; FS(&b, 23, vec, type, 3); }
            FS(&b, spec ? 51 : 44, vec, size_id, mode[3], mode[4], mode[5]);
        }
        fs_copy(&b, in);
    }
    if (b.bad || (!wgs && (!decorated || first_fn == len))) { free(b.w); return NULL; }
    b.w[3] = next;
    *out_len = b.n;
    return b.w;
}
#endif
