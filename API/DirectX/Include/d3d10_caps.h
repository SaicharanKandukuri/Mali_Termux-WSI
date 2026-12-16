#pragma once
// d3d10_caps.h - what the D3D10 front-end tells applications: feature level, adapter identity, limits, formats, known gaps.
//
// Plain C++ on top of d3d_core.h (no COM, no Windows headers), so a COM layer (ID3D10Device1::GetFeatureLevel,
// IDXGIAdapter::GetDesc, D3D10CreateDevice1 feature-level negotiation) or a C shim can copy the values 1:1.
//
// Policy: the level that is CLAIMED is FEATURE_LEVEL_10_0. The GL limits and formats D3D10.0 requires are measured and listed;
// requirements that fail are reported in `unmet` (and logged), and `honestLevel` says what the measurements alone would allow
// (0 = below 10_0). Claiming anyway is the default (`claimDespiteGaps`) because most applications only test the level.
// 10_1 is never claimed unless the environment asks for it: D3D10_FEATURE_LEVEL=10_1 (cube map arrays, SM4.1 sample ops and
// MSAA-array features are not complete).
//
// Environment: D3D10_FEATURE_LEVEL=10_0|10_1   D3D10_VRAM_MB=<n> (reported dedicated video memory)
#include "d3d_core.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#if defined(__unix__) || defined(__APPLE__) || defined(__ANDROID__)
#include <unistd.h>
#endif

#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

namespace d3dc {

enum FeatureLevel : uint32_t { FEATURE_LEVEL_NONE = 0, FEATURE_LEVEL_10_0 = 0xa000, FEATURE_LEVEL_10_1 = 0xa100 };   // D3D10_FEATURE_LEVEL1

struct Requirement {
    std::string what;
    int64_t need = 0, have = 0;
    bool required = true;          // true: part of the D3D10.0 contract, false: informational / used by this implementation
    bool met() const { return have >= need; }
};

struct AdapterInfo {
    char     name[128] = {};
    uint32_t vendorId = 0, deviceId = 0, revision = 0;
    uint64_t dedicatedVideoMemory = 0, sharedSystemMemory = 0;
};

struct Limits {                    // D3D10_REQ_* style values, clamped to what GL offers
    uint32_t texture2D = 0, texture3D = 0, textureCube = 0, arraySize = 0, renderTargets = 0;
    uint32_t constantBuffers = 14, constantBufferBytes = 0, vertexInputs = 0, anisotropy = 1, maxSamples = 1;
    uint32_t viewportMax = 0;
};

struct D3D10Report {
    FeatureLevel claimedLevel = FEATURE_LEVEL_10_0;
    FeatureLevel honestLevel = FEATURE_LEVEL_NONE;
    AdapterInfo adapter;
    Limits limits;
    std::vector<Requirement> reqs;
    std::vector<std::string> unmet;     // human readable: required items that are not met
    std::vector<std::string> gaps;      // D3D10 features without an implementation yet
};

inline uint64_t d3d10Fnv(const char* s) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) { h ^= uint8_t(*s); h *= 1099511628211ull; }
    return h;
}

inline uint32_t d3d10VendorFromString(const std::string& s) {
    auto has = [&](const char* k) { return s.find(k) != std::string::npos; };
    if (has("Mali") || has("ARM")) return 0x13B5;
    if (has("Adreno") || has("Qualcomm")) return 0x5143;
    if (has("NVIDIA") || has("GeForce") || has("Tegra")) return 0x10DE;
    if (has("AMD") || has("ATI") || has("Radeon")) return 0x1002;
    if (has("Intel")) return 0x8086;
    if (has("PowerVR") || has("Imagination")) return 0x1010;
    return 0;
}

// GL context must be current. `dev` must be initialised (Device::init()).
inline D3D10Report BuildD3D10Report(Device& dev) {
    D3D10Report r;
    CoreGL& gl = dev.gl;
    auto geti = [&](GLenum pname) { GLint v = 0; gl.GetIntegerv(pname, &v); return int64_t(v); };
    auto req = [&](const char* what, int64_t need, int64_t have, bool required = true) {
        Requirement q; q.what = what; q.need = need; q.have = have; q.required = required;
        r.reqs.push_back(q);
    };

    // ---- adapter identity
    const char* rend = reinterpret_cast<const char*>(gl.GetString(GL_RENDERER));
    const char* vend = reinterpret_cast<const char*>(gl.GetString(GL_VENDOR));
    std::string rs = rend ? rend : "GLES device", vs = vend ? vend : "";
    std::snprintf(r.adapter.name, sizeof r.adapter.name, "%s (GLES D3D10 layer)", rs.c_str());
    r.adapter.vendorId = d3d10VendorFromString(vs + " " + rs);
    r.adapter.deviceId = uint32_t(d3d10Fnv(rs.c_str()) & 0xFFFFu) | 0x1000u;
    r.adapter.revision = 1;
    uint64_t ram = 0;
#if defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
    const long pages = sysconf(_SC_PHYS_PAGES), psz = sysconf(_SC_PAGESIZE);
    if (pages > 0 && psz > 0) ram = uint64_t(pages) * uint64_t(psz);
#endif
    if (!ram) ram = 4ull << 30;
    uint64_t ded = std::min<uint64_t>(std::max<uint64_t>(ram / 4, 512ull << 20), 2048ull << 20);   // unified memory: a quarter of RAM, 0.5..2 GiB
    if (const char* e = std::getenv("D3D10_VRAM_MB")) { const long mb = std::atol(e); if (mb > 0) ded = uint64_t(mb) << 20; }
    r.adapter.dedicatedVideoMemory = ded;
    r.adapter.sharedSystemMemory = ram / 2;

    // ---- GL limits vs the D3D10.0 contract (D3D10_REQ_*) and what this implementation maps onto them
    r.limits.texture2D = uint32_t(geti(GL_MAX_TEXTURE_SIZE));
    r.limits.texture3D = uint32_t(geti(GL_MAX_3D_TEXTURE_SIZE));
    r.limits.textureCube = uint32_t(geti(GL_MAX_CUBE_MAP_TEXTURE_SIZE));
    r.limits.arraySize = uint32_t(geti(GL_MAX_ARRAY_TEXTURE_LAYERS));
    r.limits.renderTargets = uint32_t(std::min(geti(GL_MAX_COLOR_ATTACHMENTS), geti(GL_MAX_DRAW_BUFFERS)));
    r.limits.constantBufferBytes = uint32_t(geti(GL_MAX_UNIFORM_BLOCK_SIZE));
    r.limits.vertexInputs = uint32_t(geti(GL_MAX_VERTEX_ATTRIBS));
    r.limits.maxSamples = uint32_t(geti(GL_MAX_SAMPLES));
    r.limits.anisotropy = uint32_t(std::max<int64_t>(1, geti(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT)));
    GLint vp[2] = { 0, 0 };
    gl.GetIntegerv(GL_MAX_VIEWPORT_DIMS, vp);
    r.limits.viewportMax = uint32_t(vp[0]);
    while (gl.GetError() != GL_NO_ERROR) {}        // unknown pnames (e.g. the anisotropy token) leave an error behind

    req("Texture1D/2D size (D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION)", 8192, r.limits.texture2D);
    req("Texture3D size (D3D10_REQ_TEXTURE3D_U_V_OR_W_DIMENSION)", 2048, r.limits.texture3D);
    req("TextureCube size (D3D10_REQ_TEXTURECUBE_DIMENSION)", 8192, r.limits.textureCube);
    req("Texture array size (D3D10_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION)", 512, r.limits.arraySize);
    req("Simultaneous render targets (D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT)", 8, r.limits.renderTargets);
    req("Constant buffer size in bytes (4096 x float4)", 65536, r.limits.constantBufferBytes);
    req("Vertex input registers (D3D10_VS_INPUT_REGISTER_COUNT)", 16, r.limits.vertexInputs);
    req("Vertex shader outputs: components (16 registers)", 64, geti(GL_MAX_VERTEX_OUTPUT_COMPONENTS));
    req("Pixel shader inputs: components (16 registers from the VS)", 64, geti(GL_MAX_FRAGMENT_INPUT_COMPONENTS));
    req("Pixel shader inputs: components (32 registers, geometry shader output)", 128, geti(GL_MAX_FRAGMENT_INPUT_COMPONENTS), false);
    req("Constant buffers per stage, vertex (D3D10_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)", 14, geti(GL_MAX_VERTEX_UNIFORM_BLOCKS));
    req("Constant buffers per stage, pixel", 14, geti(GL_MAX_FRAGMENT_UNIFORM_BLOCKS));
    req("Constant buffers per stage, geometry", 14, geti(GL_MAX_GEOMETRY_UNIFORM_BLOCKS));
    req("Uniform buffer binding points (core maps VS 0..13, GS 14..27, PS 28..41)", 42, geti(GL_MAX_UNIFORM_BUFFER_BINDINGS), false);
    req("Texture units, vertex stage (core: 8)", 8, geti(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS), false);
    req("Texture units, geometry stage (core: 8)", 8, geti(GL_MAX_GEOMETRY_TEXTURE_IMAGE_UNITS), false);
    req("Texture units, pixel stage (core: 16)", 16, geti(GL_MAX_TEXTURE_IMAGE_UNITS), false);
    req("Texture units, all stages (core: 8 + 8 + 16)", 32, geti(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS), false);
    req("Anisotropic filtering (D3D10_REQ_MAXANISOTROPY)", 16, r.limits.anisotropy, false);
    req("4x multisampling (GL_MAX_SAMPLES)", 4, r.limits.maxSamples);

    // ---- formats D3D10.0 makes mandatory (a representative subset): bit sets from Device::FormatSupport (= D3D10_FORMAT_SUPPORT)
    struct FReq { DXGI_FORMAT f; const char* name; uint32_t bits; };
    const uint32_t RT = FS_RENDER_TARGET, SMP = FS_SHADER_SAMPLE, LD = FS_SHADER_LOAD, BL = FS_BLENDABLE;
    const FReq formats[] = {
        { DXGI_FORMAT_R8G8B8A8_UNORM,      "R8G8B8A8_UNORM",      RT | SMP | BL | FS_TEXTURE2D | FS_TEXTURECUBE | FS_MIP },
        { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "R8G8B8A8_UNORM_SRGB", RT | SMP | BL },
        { DXGI_FORMAT_R16G16B16A16_FLOAT,  "R16G16B16A16_FLOAT",  RT | SMP | BL },
        { DXGI_FORMAT_R32G32B32A32_FLOAT,  "R32G32B32A32_FLOAT",  RT | LD },
        { DXGI_FORMAT_R10G10B10A2_UNORM,   "R10G10B10A2_UNORM",   RT | SMP | BL },
        { DXGI_FORMAT_R11G11B10_FLOAT,     "R11G11B10_FLOAT",     RT | SMP | BL },
        { DXGI_FORMAT_R16_FLOAT,           "R16_FLOAT",           RT | SMP | BL },
        { DXGI_FORMAT_R8_UNORM,            "R8_UNORM",            RT | SMP | BL },
        { DXGI_FORMAT_D24_UNORM_S8_UINT,   "D24_UNORM_S8_UINT",   FS_DEPTH_STENCIL },
        { DXGI_FORMAT_D32_FLOAT,           "D32_FLOAT",           FS_DEPTH_STENCIL },
        { DXGI_FORMAT_BC1_UNORM,           "BC1_UNORM",           SMP | FS_TEXTURE2D | FS_TEXTURE3D },
        { DXGI_FORMAT_BC3_UNORM,           "BC3_UNORM",           SMP | FS_TEXTURE2D },
        { DXGI_FORMAT_BC4_UNORM,           "BC4_UNORM",           SMP | FS_TEXTURE2D | FS_TEXTURE3D },
        { DXGI_FORMAT_BC5_UNORM,           "BC5_UNORM",           SMP | FS_TEXTURE2D | FS_TEXTURE3D },
        { DXGI_FORMAT_BC4_SNORM,           "BC4_SNORM",           SMP | FS_TEXTURE2D | FS_TEXTURE3D },
        { DXGI_FORMAT_BC5_SNORM,           "BC5_SNORM",           SMP | FS_TEXTURE2D | FS_TEXTURE3D },
    };
    for (const FReq& fr : formats) {
        const uint32_t got = dev.FormatSupport(fr.f);
        req((std::string("Format ") + fr.name + " support bits").c_str(), fr.bits, (got & fr.bits) == fr.bits ? fr.bits : (got & fr.bits));
    }
    req("MSAA 4x on R8G8B8A8_UNORM (CheckMultisampleQualityLevels)", 1, dev.CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4));

    bool allReq = true;
    for (const Requirement& q : r.reqs)
        if (!q.met()) {
            r.unmet.push_back(q.what + ": need " + std::to_string(q.need) + ", have " + std::to_string(q.have) + (q.required ? "" : " (not part of the D3D10 contract: this implementation uses it)"));
            if (q.required) allReq = false;
        }
    r.honestLevel = allReq ? FEATURE_LEVEL_10_0 : FEATURE_LEVEL_NONE;

    // ---- D3D10 features that have no implementation yet (kept in sync with the "Not yet" lines of d3d_core.h)
    r.gaps = {
        "stream output (D3D10_BIND_STREAM_OUTPUT, SOSetTargets, DrawAuto)",
        "SV_ViewportArrayIndex / more than one viewport",
        "multisampled Texture2D arrays",
        "pipeline statistics and occlusion predicate queries beyond what Query supports",
        "Texture1D / Texture1D arrays",
        "buffer shader resource views (Buffer<T>)",
        "norm16 formats: no mip filtering, clamp-to-edge only, no render target yet",
        "TextureCubeArray and the other SM4.1 sample operations (D3D10.1)",
    };

    // ---- the level that is claimed
    r.claimedLevel = FEATURE_LEVEL_10_0;
    if (const char* e = std::getenv("D3D10_FEATURE_LEVEL")) {
        if (!std::strcmp(e, "10_1") || !std::strcmp(e, "10.1")) r.claimedLevel = FEATURE_LEVEL_10_1;
    }
    return r;
}

inline void PrintD3D10Report(const D3D10Report& r, std::FILE* out = stdout) {
    std::fprintf(out, "adapter : %s\n  vendor 0x%04X device 0x%04X, dedicated %llu MiB, shared %llu MiB\n", r.adapter.name, r.adapter.vendorId,
                 r.adapter.deviceId, (unsigned long long)(r.adapter.dedicatedVideoMemory >> 20), (unsigned long long)(r.adapter.sharedSystemMemory >> 20));
    std::fprintf(out, "claimed feature level: %s (0x%x)   measured: %s\n", r.claimedLevel == FEATURE_LEVEL_10_1 ? "10_1" : "10_0", unsigned(r.claimedLevel),
                 r.honestLevel == FEATURE_LEVEL_10_0 ? "meets D3D10.0" : "below D3D10.0");
    std::fprintf(out, "limits  : tex2D %u, tex3D %u, cube %u, array %u, RT %u, CB %u B, vertex inputs %u, aniso %u, MSAA max %u\n",
                 r.limits.texture2D, r.limits.texture3D, r.limits.textureCube, r.limits.arraySize, r.limits.renderTargets,
                 r.limits.constantBufferBytes, r.limits.vertexInputs, r.limits.anisotropy, r.limits.maxSamples);
    std::fprintf(out, "requirements (%zu):\n", r.reqs.size());
    for (const Requirement& q : r.reqs)
        std::fprintf(out, "  %-4s %s%s  need %lld have %lld\n", q.met() ? "ok" : (q.required ? "FAIL" : "warn"), q.what.c_str(), q.required ? "" : " [impl]",
                     (long long)q.need, (long long)q.have);
    std::fprintf(out, "not implemented yet (%zu):\n", r.gaps.size());
    for (const std::string& g : r.gaps) std::fprintf(out, "  - %s\n", g.c_str());
}

} // namespace d3dc
