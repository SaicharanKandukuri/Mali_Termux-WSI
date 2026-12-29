/* Unix side: runs in the Wine process (Bionic) and calls libd3dc10.so. */
#include <string.h>
#include "d3dc_so.h"
#include "bridge.h"
#include "draw.h"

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

static int draw(void* args) {
    struct mali_args* a = args;
    const void* p = (const void*)(uintptr_t)a->p;
    d3dc_device d = (d3dc_device)(uintptr_t)a->dev;
    a->out = 0;
    if (a->op == OP_CREATE_DEVICE) {
        d = d3dc_create();
        a->dev = (uint64_t)(uintptr_t)d;
        a->out = d != NULL;
        return 0;
    }
    if (!d || !d3dc_make_current(d)) return (int)0xC0000001;
    switch (a->op) {
    case OP_DESTROY_DEVICE: d3dc_destroy(d); break;
    case OP_BUFFER: {
        d3dc_buffer_desc b = { a->u[0], a->u[1], (int32_t)a->u[2] };
        a->out = d3dc_create_buffer(d, &b, p);
        break;
    }
    case OP_TEXTURE2D: {
        d3dc_texture2d_desc t = { 0 };
        t.width = a->u[0]; t.height = a->u[1]; t.format = a->u[2]; t.bind_flags = a->u[3];
        t.mip_levels = a->u[4]; t.array_size = a->u[5] ? a->u[5] : 1; t.sample_count = 1;
        a->out = d3dc_create_texture2d(d, &t, p);      /* p = one entry per subresource, or NULL */
        break;
    }
    case OP_RTV:          a->out = d3dc_create_rtv(d, a->u[0], 0, 0, 1); break;
    case OP_DESTROY_VIEW: d3dc_destroy_view(d, a->u[0]); break;
    case OP_SHADER:       a->out = a->u[0] ? d3dc_create_pixel_shader(d, p, a->size) : d3dc_create_vertex_shader(d, p, a->size); break;
    case OP_LAYOUT:       a->out = d3dc_create_input_layout(d, p, a->u[0]); break;
    case OP_SET_LAYOUT:   d3dc_ia_set_input_layout(d, a->u[0]); break;
    case OP_SET_VB: {     /* slot, buffer, stride, offset */
        d3dc_handle h = a->u[1];
        d3dc_ia_set_vertex_buffers(d, a->u[0], 1, &h, &a->u[2], &a->u[3]);
        break;
    }
    case OP_TOPOLOGY:     d3dc_ia_set_primitive_topology(d, a->u[0]); break;
    case OP_SET_SHADER:   if (a->u[0]) d3dc_ps_set_shader(d, a->u[1]); else d3dc_vs_set_shader(d, a->u[1]); break;
    case OP_VIEWPORT: {
        d3dc_viewport v = { a->f[0], a->f[1], a->f[2], a->f[3], a->f[4], a->f[5] };
        d3dc_rs_set_viewport(d, &v);
        break;
    }
    case OP_SET_RT: {
        d3dc_handle h = a->u[0];
        d3dc_om_set_render_targets(d, h ? 1 : 0, &h, a->u[1]);
        break;
    }
    case OP_CLEAR:        d3dc_clear_render_target_view(d, a->u[0], a->f); break;
    case OP_DRAW:         d3dc_draw(d, a->u[0], a->u[1]); break;
    case OP_READBACK: {
        size_t needed = 0; uint32_t w = 0, h = 0;
        a->out = d3dc_readback_texture(d, a->u[0], 0, 0, (uint8_t*)(uintptr_t)a->p, a->size, &needed, &w, &h);
        break;
    }
    case OP_UPDATE_BUFFER:  a->out = d3dc_update_buffer(d, a->u[0], a->u[1], p, (uint32_t)a->size); break;
    case OP_UPDATE_TEXTURE: a->out = d3dc_update_subresource(d, a->u[0], a->u[1], NULL, p, a->u[2], 0); break;
    case OP_SRV:            a->out = d3dc_create_srv(d, a->u[0], a->u[1], a->u[2], 0, a->u[3]); break;
    case OP_DSV:            a->out = d3dc_create_dsv(d, a->u[0], 0, 1); break;
    case OP_SAMPLER:        a->out = d3dc_create_sampler(d, p); break;
    case OP_RASTER:         a->out = d3dc_create_rasterizer_state(d, p); break;
    case OP_DEPTH_STATE:    a->out = d3dc_create_depth_stencil_state(d, p); break;
    case OP_BLEND_STATE:    a->out = d3dc_create_blend_state(d, p); break;
    case OP_SET_IB:         d3dc_ia_set_index_buffer(d, a->u[0], a->u[1], a->u[2]); break;
    case OP_SET_CB: {       /* stage (0 vs, 1 ps), slot, handle */
        d3dc_handle h = a->u[2];
        if (a->u[0]) d3dc_ps_set_constant_buffers(d, a->u[1], 1, &h); else d3dc_vs_set_constant_buffers(d, a->u[1], 1, &h);
        break;
    }
    case OP_SET_SRV: {
        d3dc_handle h = a->u[2];
        if (a->u[0]) d3dc_ps_set_shader_resources(d, a->u[1], 1, &h); else d3dc_vs_set_shader_resources(d, a->u[1], 1, &h);
        break;
    }
    case OP_SET_SAMPLER: {
        d3dc_handle h = a->u[2];
        if (a->u[0]) d3dc_ps_set_samplers(d, a->u[1], 1, &h); else d3dc_vs_set_samplers(d, a->u[1], 1, &h);
        break;
    }
    case OP_SET_RASTER:     d3dc_rs_set_state(d, a->u[0]); break;
    case OP_SET_DEPTH:      d3dc_om_set_depth_stencil_state(d, a->u[0], a->u[1]); break;
    case OP_SET_BLEND:      d3dc_om_set_blend_state(d, a->u[0], a->f, a->u[1]); break;
    case OP_SCISSOR:        d3dc_rs_set_scissor_rects(d, a->u[0], p); break;
    case OP_CLEAR_DEPTH:    d3dc_clear_depth_stencil_view(d, a->u[0], a->u[1], a->f[0], (uint8_t)a->u[2]); break;
    case OP_DRAW_INDEXED:   d3dc_draw_indexed(d, a->u[0], a->u[1], (int32_t)a->u[2]); break;
    default: return (int)0xC0000001;
    }
    return 0;
}

typedef int (*unix_call)(void*);
__attribute__((visibility("default"))) const unix_call __wine_unix_call_funcs[] = { adapter_info, format_caps, draw };
