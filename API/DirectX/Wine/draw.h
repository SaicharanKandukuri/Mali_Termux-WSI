/* Drawing commands from d3d10.dll to malibridge.so. One argument block for all of them; pointers travel as uint64_t. */
#pragma once
#include <stdint.h>
enum { MALI_CALL_DRAW = 2 };
enum mali_op {
    OP_CREATE_DEVICE, OP_DESTROY_DEVICE, OP_BUFFER, OP_TEXTURE2D, OP_RTV, OP_DESTROY_VIEW, OP_SHADER, OP_LAYOUT,
    OP_SET_LAYOUT, OP_SET_VB, OP_TOPOLOGY, OP_SET_SHADER, OP_VIEWPORT, OP_SET_RT, OP_CLEAR, OP_DRAW, OP_READBACK,
    OP_UPDATE_BUFFER, OP_UPDATE_TEXTURE, OP_SRV, OP_DSV, OP_SAMPLER, OP_RASTER, OP_DEPTH_STATE, OP_BLEND_STATE,
    OP_SET_IB, OP_SET_CB, OP_SET_SRV, OP_SET_SAMPLER, OP_SET_RASTER, OP_SET_DEPTH, OP_SET_BLEND, OP_SCISSOR,
    OP_CLEAR_DEPTH, OP_DRAW_INDEXED
};
struct mali_args {
    uint32_t op, out;          /* out: new handle, or 1 = ok */
    uint64_t dev;
    uint64_t p, size;          /* data pointer and its size / capacity */
    uint32_t u[6];
    float    f[6];
};
