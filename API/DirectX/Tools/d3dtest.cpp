// d3dtest.cpp - end-to-end test of libd3dc10.so through its C API.
//   HLSL (vs_4_0 / ps_4_0) --vkd3d--> DXBC --d3dc--> SPIR-V --> ESSL --> Mali
//   draws one colored triangle into a 64x64 RGBA8 render target, reads it back and checks the pixels.
// Build: make d3dtest      Run: ./bin/d3dtest        (exit code = number of failed checks)
#include "d3dc_so.h"

#include <vkd3d_shader.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_fail = 0;
static void check(const char* what, bool ok, const char* extra = "") {
    std::printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what, *extra ? "  " : "", extra);
    if (!ok) g_fail++;
}

// ---- HLSL -> DXBC (vkd3d-shader, same call as xlatHlslToDxbc in shader_xlat.h) ----
static bool hlslToDxbc(const char* src, const char* profile, std::vector<uint8_t>& out) {
    vkd3d_shader_hlsl_source_info hi = {};
    hi.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hi.entry_point = "main";
    hi.profile = profile;

    vkd3d_shader_compile_info ci = {};
    ci.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    ci.next = &hi;
    ci.source.code = src;
    ci.source.size = std::strlen(src);
    ci.source_type = VKD3D_SHADER_SOURCE_HLSL;
    ci.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    ci.log_level = VKD3D_SHADER_LOG_INFO;
    ci.source_name = "d3dtest.hlsl";

    vkd3d_shader_code code = {};
    char* msgs = nullptr;
    const int rc = vkd3d_shader_compile(&ci, &code, &msgs);
    if (msgs && *msgs) std::fprintf(stderr, "[vkd3d %s]\n%s\n", profile, msgs);
    if (msgs) vkd3d_shader_free_messages(msgs);
    if (rc < 0) return false;
    out.assign(static_cast<const uint8_t*>(code.code), static_cast<const uint8_t*>(code.code) + code.size);
    vkd3d_shader_free_shader_code(&code);
    return true;
}

static const char* kVS =
    "struct VSIn  { float2 pos : POSITION; float4 col : COLOR; };\n"
    "struct VSOut { float4 pos : SV_Position; float4 col : COLOR; };\n"
    "VSOut main(VSIn i) { VSOut o; o.pos = float4(i.pos, 0.0, 1.0); o.col = i.col; return o; }\n";
static const char* kPS =
    "float4 main(float4 pos : SV_Position, float4 col : COLOR) : SV_Target { return col; }\n";

struct Vtx { float x, y, r, g, b, a; };

enum { DXGI_R32G32B32A32_FLOAT = 2, DXGI_R32G32_FLOAT = 16, DXGI_R8G8B8A8_UNORM = 28, TOPOLOGY_TRIANGLELIST = 4 };

int main() {
    const uint32_t W = 64, H = 64;
    std::printf("== d3dtest: triangle ==\n");

    d3dc_device dev = d3dc_create();
    check("d3dc_create", dev != nullptr);
    if (!dev) return 1;

    d3dc_info info;
    if (d3dc_get_info(dev, &info))
        std::printf("  adapter: %s | claimed 0x%x | honest 0x%x | own context: %d\n", info.adapter_name, info.claimed_level,
                    info.honest_level, d3dc_owns_context(dev));

    // ---- shaders ----
    std::vector<uint8_t> vsb, psb;
    const bool c1 = hlslToDxbc(kVS, "vs_4_0", vsb);
    const bool c2 = hlslToDxbc(kPS, "ps_4_0", psb);
    check("HLSL -> DXBC (vs_4_0, ps_4_0)", c1 && c2);
    if (!(c1 && c2)) { d3dc_destroy(dev); return 1; }

    const d3dc_handle vs = d3dc_create_vertex_shader(dev, vsb.data(), vsb.size());
    const d3dc_handle ps = d3dc_create_pixel_shader(dev, psb.data(), psb.size());
    check("create vertex shader", vs != 0);
    check("create pixel shader", ps != 0);

    // ---- resources ----
    d3dc_texture2d_desc td = {};
    td.width = W; td.height = H; td.mip_levels = 1; td.array_size = 1;
    td.format = DXGI_R8G8B8A8_UNORM; td.bind_flags = D3DC_BIND_RENDER_TARGET; td.usage = D3DC_USAGE_DEFAULT; td.sample_count = 1;
    const d3dc_handle tex = d3dc_create_texture2d(dev, &td, nullptr);
    const d3dc_handle rtv = tex ? d3dc_create_rtv(dev, tex, 0, 0, 1) : 0;
    check("create render target + RTV", tex != 0 && rtv != 0);

    const Vtx verts[3] = {
        { -0.8f, -0.8f, 1.f, 0.f, 0.f, 1.f },   // red   (bottom left)
        {  0.8f, -0.8f, 0.f, 1.f, 0.f, 1.f },   // green (bottom right)
        {  0.0f,  0.8f, 0.f, 0.f, 1.f, 1.f },   // blue  (top)
    };
    d3dc_buffer_desc bd = {};
    bd.byte_width = sizeof verts; bd.bind_flags = D3DC_BIND_VERTEX_BUFFER;
    const d3dc_handle vb = d3dc_create_buffer(dev, &bd, verts);
    check("create vertex buffer", vb != 0);

    const d3dc_input_element elems[2] = {
        { "POSITION", 0, DXGI_R32G32_FLOAT,       0, 0, 0, 0 },
        { "COLOR",    0, DXGI_R32G32B32A32_FLOAT, 0, 8, 0, 0 },
    };
    const d3dc_handle layout = d3dc_create_input_layout(dev, elems, 2);
    check("create input layout", layout != 0);

    d3dc_rasterizer_desc rd; d3dc_rasterizer_desc_default(&rd); rd.cull = 1;          // no culling
    d3dc_depth_stencil_desc dd; d3dc_depth_stencil_desc_default(&dd); dd.depth_enable = 0; dd.depth_write = 0;
    d3dc_blend_desc bl; d3dc_blend_desc_default(&bl);
    const d3dc_handle rs = d3dc_create_rasterizer_state(dev, &rd);
    const d3dc_handle ds = d3dc_create_depth_stencil_state(dev, &dd);
    const d3dc_handle bs = d3dc_create_blend_state(dev, &bl);
    check("create rasterizer / depth-stencil / blend states", rs && ds && bs);

    if (!(vs && ps && tex && rtv && vb && layout && rs && ds && bs)) { d3dc_destroy(dev); return 1; }

    // ---- draw ----
    const uint32_t stride = sizeof(Vtx), offset = 0;
    const float clear[4] = { 0.f, 0.f, 0.f, 1.f };
    const d3dc_viewport vp = { 0.f, 0.f, float(W), float(H), 0.f, 1.f };

    d3dc_om_set_render_targets(dev, 1, &rtv, 0);
    d3dc_rs_set_viewport(dev, &vp);
    d3dc_rs_set_state(dev, rs);
    d3dc_om_set_depth_stencil_state(dev, ds, 0);
    d3dc_om_set_blend_state(dev, bs, nullptr, 0xFFFFFFFFu);
    d3dc_clear_render_target_view(dev, rtv, clear);
    d3dc_ia_set_input_layout(dev, layout);
    d3dc_ia_set_vertex_buffers(dev, 0, 1, &vb, &stride, &offset);
    d3dc_ia_set_primitive_topology(dev, TOPOLOGY_TRIANGLELIST);
    d3dc_vs_set_shader(dev, vs);
    d3dc_ps_set_shader(dev, ps);
    d3dc_draw(dev, 3, 0);
    d3dc_finish(dev);

    // ---- readback ----
    size_t need = 0; uint32_t rw = 0, rh = 0;
    const bool sz = d3dc_readback_texture(dev, tex, 0, 0, nullptr, 0, &need, &rw, &rh) != 0;
    std::vector<uint8_t> px(need);
    const bool rb = sz && d3dc_readback_texture(dev, tex, 0, 0, px.data(), px.size(), &need, &rw, &rh) != 0;
    check("readback", rb);
    check("readback size is 64x64 RGBA8, tightly packed", rb && rw == W && rh == H && need == size_t(W) * H * 4);
    if (!rb || need != size_t(W) * H * 4) { d3dc_destroy(dev); return 1; }

    auto P = [&](uint32_t x, uint32_t y) { return &px[(size_t(y) * W + x) * 4]; };
    auto lit = [&](uint32_t x, uint32_t y) { const uint8_t* p = P(x, y); return p[0] + p[1] + p[2] > 30; };

    // picture of the result, 32 x 16 characters
    std::printf("\n");
    for (uint32_t r = 0; r < 16; r++) {
        std::printf("  ");
        for (uint32_t c = 0; c < 32; c++) std::putchar(lit(c * 2 + 1, r * 4 + 2) ? '#' : '.');
        std::putchar('\n');
    }
    std::printf("\n");

    // clear color survives in the corners
    char buf[96];
    bool corners = true;
    const uint32_t cx[4] = { 0, W - 1, 0, W - 1 }, cy[4] = { 0, 0, H - 1, H - 1 };
    for (int i = 0; i < 4; i++) corners = corners && !lit(cx[i], cy[i]) && P(cx[i], cy[i])[3] == 255;
    check("corners keep the clear color (black, alpha 255)", corners);

    // the center is inside the triangle: (0,0) has barycentric weights 0.25 / 0.25 / 0.5
    const uint8_t* c = P(W / 2, H / 2);
    std::snprintf(buf, sizeof buf, "center RGBA = %u %u %u %u (expected ~64 64 128 255)", c[0], c[1], c[2], c[3]);
    auto near = [](int a, int b, int tol) { return a - b <= tol && b - a <= tol; };
    check("center is interpolated", near(c[0], 64, 12) && near(c[1], 64, 12) && near(c[2], 128, 12) && c[3] == 255, buf);

    // orientation: the triangle is wide at the bottom (y = -0.7 is row 54 top-down), narrow at the top
    const bool topDown = lit(10, 54) && !lit(10, 9);
    const bool bottomUp = lit(10, 9) && !lit(10, 54);
    std::printf("  orientation of the readback: %s\n", topDown ? "top-down (D3D)" : bottomUp ? "bottom-up (GL, flipped)" : "unclear");
    check("readback orientation is top-down like D3D", topDown);

    // vertex colors: near each corner the dominant channel is the vertex color
    const uint8_t* a = P(12, 55);   // bottom left  -> red
    const uint8_t* b = P(51, 55);   // bottom right -> green
    std::snprintf(buf, sizeof buf, "left %u %u %u | right %u %u %u", a[0], a[1], a[2], b[0], b[1], b[2]);
    check("bottom corners are red (left) and green (right)", a[0] > a[1] && a[0] > a[2] && b[1] > b[0] && b[1] > b[2], buf);

    d3dc_destroy(dev);
    std::printf("\n%s (%d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail;
}
