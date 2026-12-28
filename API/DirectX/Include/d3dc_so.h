/* d3dc_so.h - C API of libd3dc10.so (flat C wrapper over d3dc::Device).
 * NOT the COM d3d10.dll ABI. Handles are uint32_t (0 = invalid); the device handle is an opaque pointer.
 * Context: d3dc_create() uses the GLES context already current on the thread; if there is none it creates its own
 * (EGL pbuffer, ES 3.2 or 3.1) and makes it current. Either way a context must be current on the calling thread for
 * EVERY call (see d3dc_make_current for other threads). The API is not thread safe.
 * Numeric enum values are the D3D10 ones (DXGI_FORMAT, D3D10_BLEND, D3D10_COMPARISON_FUNC, ...), see d3d_core.h.
 * Bool-like fields are int32_t (0 / non-zero). Functions returning int: 1 = ok, 0 = failed, unless stated otherwise.
 */
#ifndef D3DC_SO_H
#define D3DC_SO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void*    d3dc_device;
typedef uint32_t d3dc_handle;

/* bind flags */
enum { D3DC_BIND_VERTEX_BUFFER = 1, D3DC_BIND_INDEX_BUFFER = 2, D3DC_BIND_CONSTANT_BUFFER = 4, D3DC_BIND_SHADER_RESOURCE = 8,
       D3DC_BIND_STREAM_OUTPUT = 16, D3DC_BIND_RENDER_TARGET = 32, D3DC_BIND_DEPTH_STENCIL = 64 };
/* usage */
enum { D3DC_USAGE_DEFAULT = 0, D3DC_USAGE_IMMUTABLE = 1, D3DC_USAGE_DYNAMIC = 2, D3DC_USAGE_STAGING = 3 };
/* map types */
enum { D3DC_MAP_READ = 1, D3DC_MAP_WRITE = 2, D3DC_MAP_READ_WRITE = 3, D3DC_MAP_WRITE_DISCARD = 4, D3DC_MAP_WRITE_NO_OVERWRITE = 5 };
/* query types */
enum { D3DC_QUERY_EVENT = 0, D3DC_QUERY_OCCLUSION = 1, D3DC_QUERY_TIMESTAMP = 2, D3DC_QUERY_TIMESTAMP_DISJOINT = 3,
       D3DC_QUERY_PIPELINE_STATISTICS = 4, D3DC_QUERY_OCCLUSION_PREDICATE = 5 };
typedef struct d3dc_pipeline_statistics {            /* data of D3DC_QUERY_PIPELINE_STATISTICS */
    uint64_t ia_vertices, ia_primitives, vs_invocations, gs_invocations, gs_primitives, c_invocations, c_primitives, ps_invocations;
} d3dc_pipeline_statistics;
/* D3D10_APPEND_ALIGNED_ELEMENT */
#define D3DC_APPEND_ALIGNED 0xFFFFFFFFu
/* feature levels */
enum { D3DC_FEATURE_LEVEL_NONE = 0, D3DC_FEATURE_LEVEL_10_0 = 0xa000, D3DC_FEATURE_LEVEL_10_1 = 0xa100 };

typedef struct d3dc_buffer_desc    { uint32_t byte_width, bind_flags; int32_t dynamic; } d3dc_buffer_desc;
typedef struct d3dc_texture1d_desc {
    uint32_t width, mip_levels /* 0 = full chain */, array_size;
    int32_t  array_view;                 /* shaders declare Texture1DArray (needed when array_size == 1) */
    uint32_t format, bind_flags, usage;
} d3dc_texture1d_desc;
typedef struct d3dc_texture2d_desc {
    uint32_t width, height, mip_levels /* 0 = full chain */, array_size;
    int32_t  cube;                       /* array_size must be 6, width == height */
    uint32_t format, bind_flags, usage, sample_count;
} d3dc_texture2d_desc;
typedef struct d3dc_texture3d_desc {
    uint32_t width, height, depth, mip_levels, format, bind_flags, usage;
} d3dc_texture3d_desc;
typedef struct d3dc_subresource_data { const void* data; uint32_t row_pitch, depth_pitch; } d3dc_subresource_data;
typedef struct d3dc_box      { uint32_t left, top, front, right, bottom, back; } d3dc_box;
typedef struct d3dc_viewport { float x, y, width, height, min_depth, max_depth; } d3dc_viewport;
typedef struct d3dc_rect     { int32_t left, top, right, bottom; } d3dc_rect;
typedef struct d3dc_mapped   { void* data; uint32_t row_pitch, depth_pitch; } d3dc_mapped;

typedef struct d3dc_sampler_desc {
    uint32_t filter, address_u, address_v, address_w;   /* D3D10_FILTER, D3D10_TEXTURE_ADDRESS_MODE (1..5) */
    float    mip_lod_bias;
    uint32_t max_anisotropy, compare_func;
    float    border[4];
    float    min_lod, max_lod;
} d3dc_sampler_desc;

typedef struct d3dc_input_element {
    const char* semantic;
    uint32_t semantic_index, format, slot, aligned_byte_offset;
    int32_t  per_instance;
    uint32_t step_rate;
} d3dc_input_element;

typedef struct d3dc_rasterizer_desc {
    int32_t  wireframe;
    uint32_t cull;                       /* 1 none, 2 front, 3 back */
    int32_t  front_ccw, depth_bias;
    float    depth_bias_clamp, slope_scaled_depth_bias;
    int32_t  depth_clip, scissor_enable;
} d3dc_rasterizer_desc;

typedef struct d3dc_stencil_op { uint32_t fail_op, depth_fail_op, pass_op, func; } d3dc_stencil_op;
typedef struct d3dc_depth_stencil_desc {
    int32_t  depth_enable, depth_write;
    uint32_t depth_func;
    int32_t  stencil_enable;
    uint32_t stencil_read_mask, stencil_write_mask;   /* low 8 bits used */
    d3dc_stencil_op front, back;
} d3dc_depth_stencil_desc;

typedef struct d3dc_rt_blend {
    int32_t  enable;
    uint32_t src, dst, op, src_alpha, dst_alpha, op_alpha, write_mask;
} d3dc_rt_blend;
typedef struct d3dc_blend_desc { int32_t alpha_to_coverage; d3dc_rt_blend rt[8]; } d3dc_blend_desc;

typedef struct d3dc_caps { int32_t float_blend, float_linear, astc_3d; } d3dc_caps;

typedef struct d3dc_info {
    char     adapter_name[128];
    uint32_t vendor_id, device_id, revision;
    uint64_t dedicated_video_memory, shared_system_memory;
    uint32_t claimed_level, honest_level;               /* D3DC_FEATURE_LEVEL_* */
    uint32_t texture2d, texture3d, texture_cube, array_size, render_targets;
    uint32_t constant_buffer_bytes, vertex_inputs, anisotropy, max_samples, viewport_max;
} d3dc_info;

/* ---- lifecycle / caps ---- */
d3dc_device d3dc_create(void);                                 /* = d3dc_create_ex(2, 1, 1) */
d3dc_device d3dc_create_ex(int minor /* 2 = try 3.2 then 3.1, 1 = 3.1 */, int pbuffer_w, int pbuffer_h);  /* pbuffer = default framebuffer size, used only for an own context */
void        d3dc_destroy(d3dc_device);                         /* an own context is destroyed too; a foreign one is left alone */
int         d3dc_owns_context(d3dc_device);                    /* 1 = the library created the EGL context */
int         d3dc_make_current(d3dc_device);                    /* own context: bind to this thread; foreign: 1 if one is current */
void        d3dc_release_current(d3dc_device);                 /* own context: unbind from this thread */
int         d3dc_report(d3dc_device);                          /* prints; 1 = meets D3D10.0, 0 = not, -1 bad handle */
int         d3dc_get_info(d3dc_device, d3dc_info* out);
int         d3dc_get_caps(d3dc_device, d3dc_caps* out);
uint32_t    d3dc_format_support(d3dc_device, uint32_t dxgi_format);      /* D3D10_FORMAT_SUPPORT bits */
uint32_t    d3dc_check_multisample_quality_levels(d3dc_device, uint32_t dxgi_format, uint32_t sample_count);
uint32_t    d3dc_max_sample_count(d3dc_device, uint32_t dxgi_format);

/* ---- default descriptors (D3D10 defaults) ---- */
void d3dc_sampler_desc_default(d3dc_sampler_desc*);
void d3dc_rasterizer_desc_default(d3dc_rasterizer_desc*);
void d3dc_depth_stencil_desc_default(d3dc_depth_stencil_desc*);
void d3dc_blend_desc_default(d3dc_blend_desc*);

/* ---- resources (init may be NULL; otherwise one entry per subresource) ---- */
d3dc_handle d3dc_create_buffer(d3dc_device, const d3dc_buffer_desc*, const void* init_data);
int         d3dc_update_buffer(d3dc_device, d3dc_handle buf, uint32_t offset, const void* data, uint32_t size);
d3dc_handle d3dc_create_texture1d(d3dc_device, const d3dc_texture1d_desc*, const d3dc_subresource_data* init);
d3dc_handle d3dc_create_texture2d(d3dc_device, const d3dc_texture2d_desc*, const d3dc_subresource_data* init);
d3dc_handle d3dc_create_texture3d(d3dc_device, const d3dc_texture3d_desc*, const d3dc_subresource_data* init);
d3dc_handle d3dc_create_srv(d3dc_device, d3dc_handle tex, uint32_t most_detailed_mip, uint32_t mip_levels, uint32_t first_slice, uint32_t slice_count);
d3dc_handle d3dc_create_rtv(d3dc_device, d3dc_handle tex, uint32_t mip, uint32_t first_slice, uint32_t slice_count);
d3dc_handle d3dc_create_dsv(d3dc_device, d3dc_handle tex, uint32_t first_slice, uint32_t slice_count);
d3dc_handle d3dc_create_sampler(d3dc_device, const d3dc_sampler_desc*);

void        d3dc_destroy_view(d3dc_device, d3dc_handle view);          /* SRV / RTV / DSV; unbind it first */

/* ---- shaders (DXBC) / input layout ---- */
d3dc_handle d3dc_create_vertex_shader(d3dc_device, const void* dxbc, size_t size);
d3dc_handle d3dc_create_pixel_shader(d3dc_device, const void* dxbc, size_t size);
d3dc_handle d3dc_create_geometry_shader(d3dc_device, const void* dxbc, size_t size);
d3dc_handle d3dc_create_input_layout(d3dc_device, const d3dc_input_element* elems, uint32_t count);

/* ---- state objects ---- */
d3dc_handle d3dc_create_rasterizer_state(d3dc_device, const d3dc_rasterizer_desc*);
d3dc_handle d3dc_create_depth_stencil_state(d3dc_device, const d3dc_depth_stencil_desc*);
d3dc_handle d3dc_create_blend_state(d3dc_device, const d3dc_blend_desc*);

/* ---- input assembler ---- */
void d3dc_ia_set_input_layout(d3dc_device, d3dc_handle layout);
void d3dc_ia_set_vertex_buffers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle* bufs, const uint32_t* strides, const uint32_t* offsets);
void d3dc_ia_set_index_buffer(d3dc_device, d3dc_handle buf, uint32_t dxgi_format, uint32_t offset);
void d3dc_ia_set_primitive_topology(d3dc_device, uint32_t topology);   /* D3D10_PRIMITIVE_TOPOLOGY */

/* ---- shader stages (vs / gs / ps) ---- */
void d3dc_vs_set_shader(d3dc_device, d3dc_handle);
void d3dc_gs_set_shader(d3dc_device, d3dc_handle);                     /* 0 = no GS */
void d3dc_ps_set_shader(d3dc_device, d3dc_handle);
void d3dc_vs_set_constant_buffers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_gs_set_constant_buffers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_ps_set_constant_buffers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_vs_set_shader_resources(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_gs_set_shader_resources(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_ps_set_shader_resources(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_vs_set_samplers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_gs_set_samplers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);
void d3dc_ps_set_samplers(d3dc_device, uint32_t start, uint32_t n, const d3dc_handle*);

/* ---- rasterizer / output merger ---- */
void d3dc_rs_set_state(d3dc_device, d3dc_handle);
void d3dc_rs_set_viewport(d3dc_device, const d3dc_viewport*);
void d3dc_rs_set_scissor_rects(d3dc_device, uint32_t n, const d3dc_rect*);
void d3dc_om_set_depth_stencil_state(d3dc_device, d3dc_handle, uint32_t stencil_ref);
void d3dc_om_set_blend_state(d3dc_device, d3dc_handle, const float blend_factor[4] /* may be NULL */, uint32_t sample_mask);
void d3dc_om_set_render_targets(d3dc_device, uint32_t n, const d3dc_handle* rtvs, d3dc_handle dsv);
void d3dc_set_depth_bias_clamp_emulation(d3dc_device, int ulps);

/* ---- clears / draws ---- */
void d3dc_clear_render_target_view(d3dc_device, d3dc_handle rtv, const float color[4]);
void d3dc_clear_depth_stencil_view(d3dc_device, d3dc_handle dsv, uint32_t flags /* 1 depth, 2 stencil */, float depth, uint8_t stencil);
void d3dc_draw(d3dc_device, uint32_t vertex_count, uint32_t start_vertex);
void d3dc_draw_instanced(d3dc_device, uint32_t vertex_count_per_instance, uint32_t instance_count, uint32_t start_vertex, uint32_t start_instance);
void d3dc_draw_indexed(d3dc_device, uint32_t index_count, uint32_t start_index, int32_t base_vertex);
void d3dc_draw_indexed_instanced(d3dc_device, uint32_t index_count_per_instance, uint32_t instance_count, uint32_t start_index, int32_t base_vertex, uint32_t start_instance);

/* ---- resource operations ---- */
int  d3dc_update_subresource(d3dc_device, d3dc_handle res, uint32_t sub, const d3dc_box* box, const void* data, uint32_t row_pitch, uint32_t depth_pitch);
int  d3dc_map(d3dc_device, d3dc_handle res, uint32_t sub, uint32_t map_type, d3dc_mapped* out);
void d3dc_unmap(d3dc_device, d3dc_handle res, uint32_t sub);
int  d3dc_copy_subresource_region(d3dc_device, d3dc_handle dst, uint32_t dst_sub, uint32_t dx, uint32_t dy, uint32_t dz,
                                  d3dc_handle src, uint32_t src_sub, const d3dc_box* src_box /* may be NULL */);
int  d3dc_copy_resource(d3dc_device, d3dc_handle dst, d3dc_handle src);
int  d3dc_resolve_subresource(d3dc_device, d3dc_handle dst, uint32_t dst_sub, d3dc_handle src, uint32_t src_sub);
int  d3dc_generate_mips(d3dc_device, d3dc_handle srv);
int  d3dc_present(d3dc_device, d3dc_handle back_buffer, uint32_t w, uint32_t h);   /* Y-flipped blit into framebuffer 0 */
/* Two-call readback: with out == NULL only *needed is filled. Returns 1 on success. */
int  d3dc_readback_texture(d3dc_device, d3dc_handle tex, uint32_t sub, uint32_t wslice,
                           uint8_t* out, size_t capacity, size_t* needed, uint32_t* w, uint32_t* h);
void d3dc_flush(d3dc_device);
void d3dc_finish(d3dc_device);

/* ---- queries ---- */
d3dc_handle d3dc_create_query(d3dc_device, uint32_t query_type);
void        d3dc_destroy_query(d3dc_device, d3dc_handle);
void        d3dc_query_begin(d3dc_device, d3dc_handle);
void        d3dc_query_end(d3dc_device, d3dc_handle);
void        d3dc_set_predication(d3dc_device, d3dc_handle predicate /* 0 = off */, int predicate_value);
int         d3dc_query_get_data(d3dc_device, d3dc_handle, void* data, uint32_t size, int flush);   /* Device::QueryGetData: 1 ready, 0 not ready, -1 invalid/unissued */

#ifdef __cplusplus
}
#endif
#endif /* D3DC_SO_H */
