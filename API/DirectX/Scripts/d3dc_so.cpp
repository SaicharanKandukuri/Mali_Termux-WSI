// C API over the D3D10 layer, for building libd3dc10.so. This is NOT the COM d3d10.dll ABI.
// d3dc_create() uses the GLES context current on the thread, or creates its own (EGL pbuffer) if there is none.
// Everything goes through the Mali driver loaded with SPHAL (d3dc_mali_driver.h); the library does not link libEGL/libGLESv2.
// Public declarations: d3dc_so.h
#define D3DC_MALI_DIRECT 1          // GL/EGL come straight from the Mali driver: no libEGL / libGLESv2 (see d3dc_mali_driver.h)

// Code that still calls a gl* function directly (decal_depth_bias.h calls glGetIntegerv) would need libGLESv2 at link
// time. Those calls are renamed here, before any GL header, and defined below as thin forwarders to the Mali driver.
// If the linker reports another "undefined symbol: glXxx" coming from this file, rename it the same way.
#define glGetIntegerv d3dc_glGetIntegerv

#include "d3d10_caps.h"
#include "d3dc_so.h"
#include "d3dc_mali_driver.h"

#undef glGetIntegerv
extern "C" void d3dc_glGetIntegerv(GLenum pname, GLint* data) {
    static void (*fn)(GLenum, GLint*) = reinterpret_cast<void (*)(GLenum, GLint*)>(d3dc_mali::getproc("glGetIntegerv"));
    if (fn) fn(pname, data);
    else if (data) *data = 0;
}
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

#define D3DC_API extern "C" __attribute__((visibility("default")))

using d3dc::Device;
using d3dc::Handle;

// Types that cross the boundary by reinterpret_cast must have the same layout.
static_assert(sizeof(d3dc_subresource_data) == sizeof(d3dc::SubresourceData), "SubresourceData layout");
static_assert(sizeof(d3dc_box) == sizeof(d3dc::Box), "Box layout");
static_assert(sizeof(d3dc_viewport) == sizeof(d3dc::Viewport), "Viewport layout");
static_assert(sizeof(d3dc_rect) == sizeof(d3dc::Rect), "Rect layout");
static_assert(sizeof(d3dc_mapped) == sizeof(d3dc::MappedSubresource), "MappedSubresource layout");
static_assert(sizeof(Handle) == sizeof(d3dc_handle), "Handle size");

namespace {

// What a d3dc_device really points to: the Device plus the EGL context we created for it (if the caller had none).
struct DeviceBox {
    Device dev;
    d3dc_mali::Context mctx;               // mctx.owned: created by the library
};

inline DeviceBox* box_of(d3dc_device h) { return static_cast<DeviceBox*>(h); }
inline Device* dev(d3dc_device h) { return &box_of(h)->dev; }
inline DXGI_FORMAT fmt(uint32_t f) { return static_cast<DXGI_FORMAT>(f); }
inline const d3dc::SubresourceData* sub(const d3dc_subresource_data* p) { return reinterpret_cast<const d3dc::SubresourceData*>(p); }
inline const d3dc::Box* box(const d3dc_box* p) { return reinterpret_cast<const d3dc::Box*>(p); }

d3dc::StencilOpDesc conv(const d3dc_stencil_op& s) {
    d3dc::StencilOpDesc o;
    o.failOp = s.fail_op; o.depthFailOp = s.depth_fail_op; o.passOp = s.pass_op; o.func = s.func;
    return o;
}

}  // namespace

// ============================================================================
// lifecycle / caps
// ============================================================================
// If a GLES context is already current on this thread it is used as is (not owned).
// Otherwise a pbuffer context is created (ES 3.2, falling back to 3.1) and made current on this thread.
D3DC_API d3dc_device d3dc_create_ex(int minor, int pbuffer_w, int pbuffer_h) {
    DeviceBox* b = new (std::nothrow) DeviceBox();
    if (!b) return nullptr;
    if (!d3dc_mali::hasCurrentContext()) {
        bool ok = false;
        if (minor >= 2) ok = d3dc_mali::createContext(b->mctx, 2, pbuffer_w, pbuffer_h);
        if (!ok) { d3dc_mali::destroyContext(b->mctx); ok = d3dc_mali::createContext(b->mctx, 1, pbuffer_w, pbuffer_h); }
        if (!ok) { d3dc_mali::destroyContext(b->mctx); delete b; return nullptr; }
    }
    if (!b->dev.init()) { d3dc_mali::destroyContext(b->mctx); delete b; return nullptr; }
    return b;
}

D3DC_API void* d3dc_create() { return d3dc_create_ex(2, 1, 1); }

D3DC_API int d3dc_owns_context(d3dc_device h) { return h && box_of(h)->mctx.owned ? 1 : 0; }

// For an owned context: make it current on the calling thread (a context is current on one thread at a time).
D3DC_API int d3dc_make_current(d3dc_device h) {
    if (!h) return 0;
    DeviceBox* b = box_of(h);
    if (!b->mctx.owned) return d3dc_mali::hasCurrentContext() ? 1 : 0;
    return d3dc_mali::makeCurrent(b->mctx) ? 1 : 0;
}

D3DC_API void d3dc_release_current(d3dc_device h) {
    if (h && box_of(h)->mctx.owned) d3dc_mali::releaseCurrent(box_of(h)->mctx);
}

// Prints the caps report. Returns 1 if D3D10.0 is met, 0 if not, -1 on bad handle.
D3DC_API int d3dc_report(void* h) {
    if (!h) return -1;
    const d3dc::D3D10Report r = d3dc::BuildD3D10Report(*dev(h));
    d3dc::PrintD3D10Report(r);
    return r.honestLevel == d3dc::FEATURE_LEVEL_10_0 ? 1 : 0;
}

D3DC_API void d3dc_destroy(void* h) {
    if (!h) return;
    DeviceBox* b = box_of(h);
    if (b->mctx.owned) d3dc_mali::makeCurrent(b->mctx);   // GL objects must be freed with their context current
    b->dev.shutdown();
    d3dc_mali::destroyContext(b->mctx);
    delete b;
}

D3DC_API int d3dc_get_info(d3dc_device h, d3dc_info* out) {
    if (!h || !out) return 0;
    const d3dc::D3D10Report r = d3dc::BuildD3D10Report(*dev(h));
    *out = d3dc_info();
    std::memcpy(out->adapter_name, r.adapter.name, sizeof out->adapter_name);
    out->vendor_id = r.adapter.vendorId; out->device_id = r.adapter.deviceId; out->revision = r.adapter.revision;
    out->dedicated_video_memory = r.adapter.dedicatedVideoMemory;
    out->shared_system_memory = r.adapter.sharedSystemMemory;
    out->claimed_level = r.claimedLevel; out->honest_level = r.honestLevel;
    out->texture2d = r.limits.texture2D; out->texture3d = r.limits.texture3D; out->texture_cube = r.limits.textureCube;
    out->array_size = r.limits.arraySize; out->render_targets = r.limits.renderTargets;
    out->constant_buffer_bytes = r.limits.constantBufferBytes; out->vertex_inputs = r.limits.vertexInputs;
    out->anisotropy = r.limits.anisotropy; out->max_samples = r.limits.maxSamples; out->viewport_max = r.limits.viewportMax;
    return 1;
}

D3DC_API int d3dc_get_caps(d3dc_device h, d3dc_caps* out) {
    if (!h || !out) return 0;
    const d3dc::DeviceCaps& c = dev(h)->Caps();
    out->float_blend = c.floatBlend; out->float_linear = c.floatLinear; out->astc_3d = c.astc3d;
    return 1;
}

D3DC_API uint32_t d3dc_format_support(d3dc_device h, uint32_t f) { return h ? dev(h)->FormatSupport(fmt(f)) : 0; }
D3DC_API uint32_t d3dc_check_multisample_quality_levels(d3dc_device h, uint32_t f, uint32_t n) { return h ? dev(h)->CheckMultisampleQualityLevels(fmt(f), n) : 0; }
D3DC_API uint32_t d3dc_max_sample_count(d3dc_device h, uint32_t f) { return h ? dev(h)->MaxSampleCount(fmt(f)) : 0; }

// ============================================================================
// default descriptors
// ============================================================================
D3DC_API void d3dc_sampler_desc_default(d3dc_sampler_desc* o) {
    if (!o) return;
    const d3dc::SamplerDesc d;
    o->filter = d.filter; o->address_u = uint32_t(d.u); o->address_v = uint32_t(d.v); o->address_w = uint32_t(d.w);
    o->mip_lod_bias = d.mipLodBias; o->max_anisotropy = d.maxAnisotropy; o->compare_func = d.compareFunc;
    for (int i = 0; i < 4; i++) o->border[i] = d.border[i];
    o->min_lod = d.minLod; o->max_lod = d.maxLod;
}

D3DC_API void d3dc_rasterizer_desc_default(d3dc_rasterizer_desc* o) {
    if (!o) return;
    const d3dc::RasterizerDesc d;
    o->wireframe = d.wireframe; o->cull = uint32_t(d.cull); o->front_ccw = d.frontCCW; o->depth_bias = d.depthBias;
    o->depth_bias_clamp = d.depthBiasClamp; o->slope_scaled_depth_bias = d.slopeScaledDepthBias;
    o->depth_clip = d.depthClip; o->scissor_enable = d.scissorEnable;
}

D3DC_API void d3dc_depth_stencil_desc_default(d3dc_depth_stencil_desc* o) {
    if (!o) return;
    const d3dc::DepthStencilDesc d;
    o->depth_enable = d.depthEnable; o->depth_write = d.depthWrite; o->depth_func = d.depthFunc;
    o->stencil_enable = d.stencilEnable; o->stencil_read_mask = d.stencilReadMask; o->stencil_write_mask = d.stencilWriteMask;
    o->front = { d.front.failOp, d.front.depthFailOp, d.front.passOp, d.front.func };
    o->back  = { d.back.failOp,  d.back.depthFailOp,  d.back.passOp,  d.back.func };
}

D3DC_API void d3dc_blend_desc_default(d3dc_blend_desc* o) {
    if (!o) return;
    const d3dc::BlendDesc d;
    o->alpha_to_coverage = d.alphaToCoverage;
    for (int i = 0; i < 8; i++) {
        const d3dc::RTBlendDesc& r = d.rt[i];
        o->rt[i] = { r.enable, r.src, r.dst, r.op, r.srcAlpha, r.dstAlpha, r.opAlpha, r.writeMask };
    }
}

// ============================================================================
// resources
// ============================================================================
D3DC_API d3dc_handle d3dc_create_buffer(d3dc_device h, const d3dc_buffer_desc* d, const void* init) {
    if (!h || !d) return 0;
    d3dc::BufferDesc b;
    b.byteWidth = d->byte_width; b.bindFlags = d->bind_flags; b.dynamic = d->dynamic != 0;
    return dev(h)->CreateBuffer(b, init);
}

D3DC_API int d3dc_update_buffer(d3dc_device h, d3dc_handle buf, uint32_t off, const void* data, uint32_t size) {
    return h && data && dev(h)->UpdateBuffer(buf, off, data, size) ? 1 : 0;
}

D3DC_API d3dc_handle d3dc_create_texture1d(d3dc_device h, const d3dc_texture1d_desc* d, const d3dc_subresource_data* init) {
    if (!h || !d) return 0;
    d3dc::Texture1DDesc t;
    t.width = d->width; t.mipLevels = d->mip_levels; t.arraySize = d->array_size ? d->array_size : 1;
    t.arrayView = d->array_view != 0; t.format = fmt(d->format); t.bindFlags = d->bind_flags; t.usage = d->usage;
    return dev(h)->CreateTexture1D(t, sub(init));
}

D3DC_API d3dc_handle d3dc_create_texture2d(d3dc_device h, const d3dc_texture2d_desc* d, const d3dc_subresource_data* init) {
    if (!h || !d) return 0;
    d3dc::Texture2DDesc t;
    t.width = d->width; t.height = d->height; t.mipLevels = d->mip_levels; t.arraySize = d->array_size ? d->array_size : 1;
    t.cube = d->cube != 0; t.format = fmt(d->format); t.bindFlags = d->bind_flags; t.usage = d->usage;
    t.sampleCount = d->sample_count ? d->sample_count : 1;
    return dev(h)->CreateTexture2D(t, sub(init));
}

D3DC_API d3dc_handle d3dc_create_texture3d(d3dc_device h, const d3dc_texture3d_desc* d, const d3dc_subresource_data* init) {
    if (!h || !d) return 0;
    d3dc::Texture3DDesc t;
    t.width = d->width; t.height = d->height; t.depth = d->depth; t.mipLevels = d->mip_levels;
    t.format = fmt(d->format); t.bindFlags = d->bind_flags; t.usage = d->usage;
    return dev(h)->CreateTexture3D(t, sub(init));
}

D3DC_API d3dc_handle d3dc_create_srv(d3dc_device h, d3dc_handle tex, uint32_t mip, uint32_t mips, uint32_t first, uint32_t count) {
    return h ? dev(h)->CreateSRV(tex, mip, mips, first, count) : 0;
}
D3DC_API d3dc_handle d3dc_create_rtv(d3dc_device h, d3dc_handle tex, uint32_t mip, uint32_t first, uint32_t count) {
    return h ? dev(h)->CreateRTV(tex, mip, first, count) : 0;
}
D3DC_API d3dc_handle d3dc_create_dsv(d3dc_device h, d3dc_handle tex, uint32_t first, uint32_t count) {
    return h ? dev(h)->CreateDSV(tex, first, count) : 0;
}

D3DC_API d3dc_handle d3dc_create_sampler(d3dc_device h, const d3dc_sampler_desc* d) {
    if (!h || !d) return 0;
    d3dc::SamplerDesc s;
    s.filter = d->filter;
    s.u = static_cast<d3dc::AddressMode>(d->address_u);
    s.v = static_cast<d3dc::AddressMode>(d->address_v);
    s.w = static_cast<d3dc::AddressMode>(d->address_w);
    s.mipLodBias = d->mip_lod_bias; s.maxAnisotropy = d->max_anisotropy; s.compareFunc = d->compare_func;
    for (int i = 0; i < 4; i++) s.border[i] = d->border[i];
    s.minLod = d->min_lod; s.maxLod = d->max_lod;
    return dev(h)->CreateSampler(s);
}

// ============================================================================
// shaders / input layout
// ============================================================================
D3DC_API d3dc_handle d3dc_create_vertex_shader(d3dc_device h, const void* b, size_t n)   { return h && b && n ? dev(h)->CreateVertexShader(b, n) : 0; }
D3DC_API d3dc_handle d3dc_create_pixel_shader(d3dc_device h, const void* b, size_t n)    { return h && b && n ? dev(h)->CreatePixelShader(b, n) : 0; }
D3DC_API d3dc_handle d3dc_create_geometry_shader(d3dc_device h, const void* b, size_t n) { return h && b && n ? dev(h)->CreateGeometryShader(b, n) : 0; }

D3DC_API d3dc_handle d3dc_create_input_layout(d3dc_device h, const d3dc_input_element* e, uint32_t n) {
    if (!h || (n && !e)) return 0;
    std::vector<d3dc::InputElementDesc> v(n);
    for (uint32_t i = 0; i < n; i++) {
        v[i].semantic = e[i].semantic ? e[i].semantic : "";
        v[i].semanticIndex = e[i].semantic_index;
        v[i].format = fmt(e[i].format);
        v[i].slot = e[i].slot;
        v[i].alignedByteOffset = e[i].aligned_byte_offset;
        v[i].perInstance = e[i].per_instance != 0;
        v[i].stepRate = e[i].step_rate;
    }
    return dev(h)->CreateInputLayout(v.data(), n);
}

// ============================================================================
// state objects
// ============================================================================
D3DC_API d3dc_handle d3dc_create_rasterizer_state(d3dc_device h, const d3dc_rasterizer_desc* d) {
    if (!h || !d) return 0;
    d3dc::RasterizerDesc r;
    r.wireframe = d->wireframe != 0; r.cull = static_cast<d3dc::CullMode>(d->cull); r.frontCCW = d->front_ccw != 0;
    r.depthBias = d->depth_bias; r.depthBiasClamp = d->depth_bias_clamp; r.slopeScaledDepthBias = d->slope_scaled_depth_bias;
    r.depthClip = d->depth_clip != 0; r.scissorEnable = d->scissor_enable != 0;
    return dev(h)->CreateRasterizerState(r);
}

D3DC_API d3dc_handle d3dc_create_depth_stencil_state(d3dc_device h, const d3dc_depth_stencil_desc* d) {
    if (!h || !d) return 0;
    d3dc::DepthStencilDesc s;
    s.depthEnable = d->depth_enable != 0; s.depthWrite = d->depth_write != 0; s.depthFunc = d->depth_func;
    s.stencilEnable = d->stencil_enable != 0;
    s.stencilReadMask = uint8_t(d->stencil_read_mask); s.stencilWriteMask = uint8_t(d->stencil_write_mask);
    s.front = conv(d->front); s.back = conv(d->back);
    return dev(h)->CreateDepthStencilState(s);
}

D3DC_API d3dc_handle d3dc_create_blend_state(d3dc_device h, const d3dc_blend_desc* d) {
    if (!h || !d) return 0;
    d3dc::BlendDesc b;
    b.alphaToCoverage = d->alpha_to_coverage != 0;
    for (int i = 0; i < 8; i++) {
        const d3dc_rt_blend& s = d->rt[i];
        d3dc::RTBlendDesc& r = b.rt[i];
        r.enable = s.enable != 0; r.src = s.src; r.dst = s.dst; r.op = s.op;
        r.srcAlpha = s.src_alpha; r.dstAlpha = s.dst_alpha; r.opAlpha = s.op_alpha; r.writeMask = uint8_t(s.write_mask);
    }
    return dev(h)->CreateBlendState(b);
}

// ============================================================================
// pipeline binding
// ============================================================================
D3DC_API void d3dc_ia_set_input_layout(d3dc_device h, d3dc_handle l) { if (h) dev(h)->IASetInputLayout(l); }
D3DC_API void d3dc_ia_set_vertex_buffers(d3dc_device h, uint32_t start, uint32_t n, const d3dc_handle* b, const uint32_t* st, const uint32_t* off) {
    if (h && b && st && off) dev(h)->IASetVertexBuffers(start, n, b, st, off);
}
D3DC_API void d3dc_ia_set_index_buffer(d3dc_device h, d3dc_handle b, uint32_t f, uint32_t off) { if (h) dev(h)->IASetIndexBuffer(b, fmt(f), off); }
D3DC_API void d3dc_ia_set_primitive_topology(d3dc_device h, uint32_t t) { if (h) dev(h)->IASetPrimitiveTopology(static_cast<d3dc::Topology>(t)); }

D3DC_API void d3dc_vs_set_shader(d3dc_device h, d3dc_handle s) { if (h) dev(h)->VSSetShader(s); }
D3DC_API void d3dc_gs_set_shader(d3dc_device h, d3dc_handle s) { if (h) dev(h)->GSSetShader(s); }
D3DC_API void d3dc_ps_set_shader(d3dc_device h, d3dc_handle s) { if (h) dev(h)->PSSetShader(s); }

D3DC_API void d3dc_vs_set_constant_buffers(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->VSSetConstantBuffers(s, n, p); }
D3DC_API void d3dc_gs_set_constant_buffers(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->GSSetConstantBuffers(s, n, p); }
D3DC_API void d3dc_ps_set_constant_buffers(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->PSSetConstantBuffers(s, n, p); }
D3DC_API void d3dc_vs_set_shader_resources(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->VSSetShaderResources(s, n, p); }
D3DC_API void d3dc_gs_set_shader_resources(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->GSSetShaderResources(s, n, p); }
D3DC_API void d3dc_ps_set_shader_resources(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->PSSetShaderResources(s, n, p); }
D3DC_API void d3dc_vs_set_samplers(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->VSSetSamplers(s, n, p); }
D3DC_API void d3dc_gs_set_samplers(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->GSSetSamplers(s, n, p); }
D3DC_API void d3dc_ps_set_samplers(d3dc_device h, uint32_t s, uint32_t n, const d3dc_handle* p) { if (h && p) dev(h)->PSSetSamplers(s, n, p); }

D3DC_API void d3dc_rs_set_state(d3dc_device h, d3dc_handle s) { if (h) dev(h)->RSSetState(s); }
D3DC_API void d3dc_rs_set_viewport(d3dc_device h, const d3dc_viewport* v) {
    if (h && v) dev(h)->RSSetViewport(*reinterpret_cast<const d3dc::Viewport*>(v));
}
D3DC_API void d3dc_rs_set_scissor_rects(d3dc_device h, uint32_t n, const d3dc_rect* r) {
    if (h && (r || !n)) dev(h)->RSSetScissorRects(n, reinterpret_cast<const d3dc::Rect*>(r));
}
D3DC_API void d3dc_om_set_depth_stencil_state(d3dc_device h, d3dc_handle s, uint32_t ref) { if (h) dev(h)->OMSetDepthStencilState(s, ref); }
D3DC_API void d3dc_om_set_blend_state(d3dc_device h, d3dc_handle s, const float bf[4], uint32_t mask) { if (h) dev(h)->OMSetBlendState(s, bf, mask); }
D3DC_API void d3dc_om_set_render_targets(d3dc_device h, uint32_t n, const d3dc_handle* rtvs, d3dc_handle dsv) { if (h) dev(h)->OMSetRenderTargets(n, rtvs, dsv); }
D3DC_API void d3dc_set_depth_bias_clamp_emulation(d3dc_device h, int ulps) { if (h) dev(h)->SetDepthBiasClampEmulation(ulps); }

// ============================================================================
// clears / draws
// ============================================================================
D3DC_API void d3dc_clear_render_target_view(d3dc_device h, d3dc_handle rtv, const float c[4]) { if (h && c) dev(h)->ClearRenderTargetView(rtv, c); }
D3DC_API void d3dc_clear_depth_stencil_view(d3dc_device h, d3dc_handle dsv, uint32_t flags, float depth, uint8_t stencil) {
    if (h) dev(h)->ClearDepthStencilView(dsv, flags, depth, stencil);
}
D3DC_API void d3dc_draw(d3dc_device h, uint32_t n, uint32_t start) { if (h) dev(h)->Draw(n, start); }
D3DC_API void d3dc_draw_instanced(d3dc_device h, uint32_t n, uint32_t inst, uint32_t sv, uint32_t si) { if (h) dev(h)->DrawInstanced(n, inst, sv, si); }
D3DC_API void d3dc_draw_indexed(d3dc_device h, uint32_t n, uint32_t start, int32_t base) { if (h) dev(h)->DrawIndexed(n, start, base); }
D3DC_API void d3dc_draw_indexed_instanced(d3dc_device h, uint32_t n, uint32_t inst, uint32_t start, int32_t base, uint32_t si) {
    if (h) dev(h)->DrawIndexedInstanced(n, inst, start, base, si);
}

// ============================================================================
// resource operations
// ============================================================================
D3DC_API int d3dc_update_subresource(d3dc_device h, d3dc_handle res, uint32_t s, const d3dc_box* b, const void* data, uint32_t rp, uint32_t dp) {
    return h && data && dev(h)->UpdateSubresource(res, s, box(b), data, rp, dp) ? 1 : 0;
}

D3DC_API int d3dc_map(d3dc_device h, d3dc_handle res, uint32_t s, uint32_t type, d3dc_mapped* out) {
    if (!h || !out) return 0;
    d3dc::MappedSubresource m;
    if (!dev(h)->Map(res, s, type, m)) return 0;
    out->data = m.data; out->row_pitch = m.rowPitch; out->depth_pitch = m.depthPitch;
    return 1;
}

D3DC_API void d3dc_unmap(d3dc_device h, d3dc_handle res, uint32_t s) { if (h) dev(h)->Unmap(res, s); }

D3DC_API int d3dc_copy_subresource_region(d3dc_device h, d3dc_handle dst, uint32_t dsub, uint32_t dx, uint32_t dy, uint32_t dz,
                                          d3dc_handle src, uint32_t ssub, const d3dc_box* b) {
    return h && dev(h)->CopySubresourceRegion(dst, dsub, dx, dy, src, ssub, box(b), dz) ? 1 : 0;
}
D3DC_API int d3dc_copy_resource(d3dc_device h, d3dc_handle dst, d3dc_handle src) { return h && dev(h)->CopyResource(dst, src) ? 1 : 0; }
D3DC_API int d3dc_resolve_subresource(d3dc_device h, d3dc_handle dst, uint32_t dsub, d3dc_handle src, uint32_t ssub) {
    return h && dev(h)->ResolveSubresource(dst, dsub, src, ssub) ? 1 : 0;
}
D3DC_API int d3dc_generate_mips(d3dc_device h, d3dc_handle srv) { return h && dev(h)->GenerateMips(srv) ? 1 : 0; }
D3DC_API int d3dc_present(d3dc_device h, d3dc_handle bb, uint32_t w, uint32_t hh) { return h && dev(h)->PresentToDefaultFramebuffer(bb, w, hh) ? 1 : 0; }

D3DC_API int d3dc_readback_texture(d3dc_device h, d3dc_handle tex, uint32_t s, uint32_t wslice,
                                   uint8_t* out, size_t cap, size_t* needed, uint32_t* w, uint32_t* hh) {
    if (!h) return 0;
    std::vector<uint8_t> v;
    uint32_t mw = 0, mh = 0;
    if (!dev(h)->ReadbackTexture(tex, s, v, &mw, &mh, wslice)) return 0;
    if (needed) *needed = v.size();
    if (w) *w = mw;
    if (hh) *hh = mh;
    if (!out) return 1;                       // size query only
    if (cap < v.size()) return 0;
    std::memcpy(out, v.data(), v.size());
    return 1;
}

D3DC_API void d3dc_flush(d3dc_device h)  { if (h) dev(h)->gl.Flush(); }
D3DC_API void d3dc_finish(d3dc_device h) { if (h) dev(h)->gl.Finish(); }

// ============================================================================
// queries
// ============================================================================
D3DC_API d3dc_handle d3dc_create_query(d3dc_device h, uint32_t type) { return h ? dev(h)->CreateQuery(type) : 0; }
D3DC_API void d3dc_destroy_query(d3dc_device h, d3dc_handle q) { if (h) dev(h)->DestroyQuery(q); }
D3DC_API void d3dc_query_begin(d3dc_device h, d3dc_handle q) { if (h) dev(h)->QueryBegin(q); }
D3DC_API void d3dc_set_predication(d3dc_device h, d3dc_handle q, int v) { if (h) dev(h)->SetPredication(q, v != 0); }
D3DC_API void d3dc_query_end(d3dc_device h, d3dc_handle q) { if (h) dev(h)->QueryEnd(q); }
D3DC_API int d3dc_query_get_data(d3dc_device h, d3dc_handle q, void* data, uint32_t size, int flush) {
    return h ? dev(h)->QueryGetData(q, data, size, flush != 0) : -1;
}

D3DC_API void d3dc_destroy_view(d3dc_device h, d3dc_handle v) { if (h) dev(h)->DestroyView(v); }

#include "dxgi_so.inc"
