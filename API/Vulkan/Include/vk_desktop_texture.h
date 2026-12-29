// vk_desktop_texture.h
// BCn emulation for Vulkan drivers without textureCompressionBC (e.g. Mali Bifrost),
// built on compute shaders. Port of gl_desktop_texture.h: same GLSL encoders/decoders,
// adapted to Vulkan GLSL (#version 450, push constants, image2DArray).
//
// Formats:
//   BC1, BC2, BC3, BC4 (UNORM), BC5 (UNORM)  - encoder + decoder
//   BC7  - full decoder (8 modes), encoder (mode 6 + mode 1)
//   BC6H - UF16 and SF16, full decoder (14 modes), encoder for single-region modes
//   BC4/BC5 SNORM are NOT supported (the shaders only handle the unsigned variants).
//
// Design:
//   * An app image created with a BC format is created internally with a native format:
//       BC1/2/3/4/5/7 -> R8G8B8A8_UNORM (or _SRGB), BC6H -> R16G16B16A16_SFLOAT.
//     BC4 decodes to (r,0,0,1) and BC5 to (r,g,0,1), so no R8/RG8 storage support is needed.
//   * vkCmdCopyBufferToImage on such an image  -> decoder compute shader (BC blocks -> texels)
//   * vkCmdCopyImageToBuffer on such an image  -> encoder compute shader (texels -> BC blocks)
//     Note: this is a re-encode (lossy), not the original bits.
//   * sRGB: BC sRGB data is already sRGB-encoded. The shaders write it unchanged through a
//     UNORM view of the SRGB image; sampling through the SRGB view then decodes it.
//
// Shader workflow (no runtime GLSL compiler needed):
//   1. Dump the GLSL sources (this needs no Vulkan headers):
//        g++ -std=c++17 -DVKDT_GLSL_ONLY -DVKDT_DUMP_GLSL_MAIN -x c++ vk_desktop_texture.h -o dump
//        ./dump shaders/            # writes bc1_enc.comp, bc1_dec.comp, bc7_dec.comp, ...
//   2. Compile to SPIR-V:
//        for f in shaders/*.comp; do glslc -O --target-env=vulkan1.1 "$f" -o "${f%.comp}.spv"; done
//   3. At runtime: vkdt_load_spirv_dir(dev, "shaders/")  (or vkdt_set_shader per format).
//
// Layer integration (hooks in your libvulkan.so; also return them from
// vkGet{Instance,Device}ProcAddr):
//   vkGetPhysicalDeviceFeatures(2)               -> vkdt_patch_features after the driver call
//   vkCreateDevice                               -> vkdt_strip_features on a COPY of the features
//   vkGetPhysicalDeviceFormatProperties(2)       -> vkdt_patch_format_props
//   vkGetPhysicalDeviceImageFormatProperties(2)  -> query vkdt_native_format() instead, for BC formats
//   vkCreateBuffer                               -> vkdt_patch_buffer_ci
//   vkCreateImage                                -> vkdt_patch_image_ci, call driver, vkdt_track_image
//   vkDestroyImage                               -> vkdt_untrack_image (before calling the driver)
//   vkCreateImageView                            -> vkdt_patch_view_ci
//   vkCmdCopyBufferToImage(2)                    -> vkdt_cmd_copy_buffer_to_image
//   vkCmdCopyImageToBuffer(2)                    -> vkdt_cmd_copy_image_to_buffer
//   vkBeginCommandBuffer / vkResetCommandBuffer  -> vkdt_cmd_reset
//   vkFreeCommandBuffers                         -> vkdt_cmd_free
//
// Configuration (before including):
//   #define BC7_TOPN 4              candidate partitions fully evaluated by the BC7 mode 1 encoder (1..8)
//   #define VKDT_SETS_PER_POOL 64   descriptor sets per internal pool
//   #define VKDT_GLSL_ONLY          only the GLSL generator, no Vulkan code (used by the dump tool)
//   #define VKDT_WITH_GLSL          also compile the GLSL generator next to the Vulkan code
//                                   (needs <string>; leave it out of libvulkan.so, see below)
//
// No C++ standard library: the Vulkan part uses only calloc/pthread/stdio, so a shim built with it
// has no libc++ dependency (build the .cpp with -fno-exceptions -fno-rtti).
//
// STATUS: ported mechanically from the working GL version, but NOT compiled or run yet.
// Known limitations: 3D images, cube-array special cases, vkCmdCopyImage between BC and
// non-BC images, and descriptor pools of destroyed command pools (leaked until device destroy).

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef BC7_TOPN
#define BC7_TOPN 4   // candidate partitions fully evaluated for mode 1 (1..8)
#endif

// ----------------------------------------------------------------------------
// Formats
// ----------------------------------------------------------------------------
enum DtFormat { DT_BC1 = 0, DT_BC2, DT_BC3, DT_BC4, DT_BC5, DT_BC7, DT_BC6H_UF16, DT_BC6H_SF16, DT_FORMAT_COUNT };

inline const char* dtFormatName(DtFormat f) {
    static const char* n[] = { "bc1", "bc2", "bc3", "bc4", "bc5", "bc7", "bc6h_uf16", "bc6h_sf16" };
    return n[f];
}
inline int dtBlockBytes(DtFormat f) { return (f == DT_BC1 || f == DT_BC4) ? 8 : 16; }
// BC6H works with float images (RGBA16F), the other formats use RGBA8
inline bool dtIsFloatFormat(DtFormat f) { return f == DT_BC6H_UF16 || f == DT_BC6H_SF16; }


#if defined(VKDT_GLSL_ONLY) || defined(VKDT_WITH_GLSL)
#include <string>
namespace dt_detail {

// ----------------------------------------------------------------------------
// BC7 Partition Tables
// ----------------------------------------------------------------------------

static const uint32_t kBc7Part2[64] = {
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u,
    0xC800u, 0xFFECu, 0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u,
    0xF710u, 0x008Eu, 0x7100u, 0x08CEu, 0x008Cu, 0x7310u, 0x3100u, 0x8CCEu,
    0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u, 0x718Eu, 0x399Cu,
    0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u,
    0x0272u, 0x04E4u, 0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu,
    0x9336u, 0x9CC6u, 0x817Eu, 0xE718u, 0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u,
};

static const uint32_t kBc7Part3[64] = {
    0xAA685050u, 0x6A5A5040u, 0x5A5A4200u, 0x5450A0A8u, 0xA5A50000u, 0xA0A05050u, 0x5555A0A0u, 0x5A5A5050u,
    0xAA550000u, 0xAA555500u, 0xAAAA5500u, 0x90909090u, 0x94949494u, 0xA4A4A4A4u, 0xA9A59450u, 0x2A0A4250u,
    0xA5945040u, 0x0A425054u, 0xA5A5A500u, 0x55A0A0A0u, 0xA8A85454u, 0x6A6A4040u, 0xA4A45000u, 0x1A1A0500u,
    0x0050A4A4u, 0xAAA59090u, 0x14696914u, 0x69691400u, 0xA08585A0u, 0xAA821414u, 0x50A4A450u, 0x6A5A0200u,
    0xA9A58000u, 0x5090A0A8u, 0xA8A09050u, 0x24242424u, 0x00AA5500u, 0x24924924u, 0x24499224u, 0x50A50A50u,
    0x500AA550u, 0xAAAA4444u, 0x66660000u, 0xA5A0A5A0u, 0x50A050A0u, 0x69286928u, 0x44AAAA44u, 0x66666600u,
    0xAA444444u, 0x54A854A8u, 0x95809580u, 0x96969600u, 0xA85454A8u, 0x80959580u, 0xAA141414u, 0x96960000u,
    0xAAAA1414u, 0xA05050A0u, 0xA0A5A5A0u, 0x96000000u, 0x40804080u, 0xA9A8A9A8u, 0xAAAAAA44u, 0x2A4A5254u,
};

static const uint8_t kBc7Anchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 2, 8, 2, 2, 8, 8, 15,
    2, 8, 2, 2, 8, 8, 2, 2,
    15, 15, 6, 8, 2, 8, 15, 15,
    2, 8, 2, 2, 2, 15, 15, 6,
    6, 2, 6, 8, 15, 15, 2, 2,
    15, 15, 15, 15, 15, 2, 2, 15,
};

static const uint8_t kBc7Anchor3a[64] = {
    3, 3, 15, 15, 8, 3, 15, 15,
    8, 8, 6, 6, 6, 5, 3, 3,
    3, 3, 8, 15, 3, 3, 6, 10,
    5, 8, 8, 6, 8, 5, 15, 15,
    8, 15, 3, 5, 6, 10, 8, 15,
    15, 3, 15, 5, 15, 15, 15, 15,
    3, 15, 5, 5, 5, 8, 5, 10,
    5, 10, 8, 13, 15, 12, 3, 3,
};

static const uint8_t kBc7Anchor3b[64] = {
    15, 8, 8, 3, 15, 15, 3, 8,
    15, 15, 15, 15, 15, 15, 15, 8,
    15, 8, 15, 3, 15, 8, 15, 8,
    3, 15, 6, 10, 15, 15, 10, 8,
    15, 3, 15, 10, 10, 8, 9, 10,
    6, 15, 8, 15, 3, 6, 6, 8,
    15, 3, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 3, 15, 15, 8,
};

inline std::string bc7GlslTables() {
    std::string s;
    char buf[32];
    auto emitU = [&](const char* name, const uint32_t* t) {
        s += "const uint "; s += name; s += "[64] = uint[64](";
        for (int i = 0; i < 64; i++) { std::snprintf(buf, sizeof(buf), "%uu%s", t[i], i < 63 ? "," : ""); s += buf; }
        s += ");\n";
    };
    auto emitI = [&](const char* name, const uint8_t* t) {
        s += "const int "; s += name; s += "[64] = int[64](";
        for (int i = 0; i < 64; i++) { std::snprintf(buf, sizeof(buf), "%d%s", int(t[i]), i < 63 ? "," : ""); s += buf; }
        s += ");\n";
    };
    emitU("kPart2", kBc7Part2);
    emitU("kPart3", kBc7Part3);
    emitI("kAnchor2", kBc7Anchor2);
    emitI("kAnchor3a", kBc7Anchor3a);
    emitI("kAnchor3b", kBc7Anchor3b);
    return s;
}

// ----------------------------------------------------------------------------
// BC1-BC5 Shaders
// ----------------------------------------------------------------------------

static const char* kCommon = R"GLSL(
layout(local_size_x = 8, local_size_y = 8) in;
layout(push_constant) uniform PushConstants {
    uint offX, offY, w, h;
    uint bufOffsetWords, blocksPerRow, blocksPerLayer, baseLayer;
} u_pc;

// Block grid of the region, and helpers that map the shader's image-local texel
// coordinates onto the (offset, layer) of the copy region.
#define u_imageSizeInBlocks ivec2((u_pc.w + 3u) / 4u, (u_pc.h + 3u) / 4u)
#define dtOrigin ivec2(u_pc.offX, u_pc.offY)
#define dtLayer int(u_pc.baseLayer + gl_GlobalInvocationID.z)
#define dtSize ivec2(u_pc.w, u_pc.h)
#define dtStore(p, v) if (all(lessThan((p), dtSize))) imageStore(u_outputImage, ivec3((p) + dtOrigin, dtLayer), (v))
#define dtLoad(p) imageLoad(u_inputImage, ivec3((p) + dtOrigin, dtLayer))
#define dtBase(bc, words) int(u_pc.bufOffsetWords + gl_GlobalInvocationID.z * u_pc.blocksPerLayer * uint(words) \
                              + uint((bc).y) * u_pc.blocksPerRow * uint(words) + uint((bc).x) * uint(words))

uint pack565(vec3 c) {
    uint r = uint(clamp(c.r, 0.0, 1.0) * 31.0 + 0.5);
    uint g = uint(clamp(c.g, 0.0, 1.0) * 63.0 + 0.5);
    uint b = uint(clamp(c.b, 0.0, 1.0) * 31.0 + 0.5);
    return (r << 11) | (g << 5) | b;
}
vec3 unpack565(uint c) {
    return vec3(float((c >> 11) & 31u) / 31.0,
                float((c >> 5)  & 63u) / 63.0,
                float( c        & 31u) / 31.0);
}
)GLSL";

static const char* kEncoder = R"GLSL(
layout(rgba8, set = 0, binding = 1) readonly uniform image2DArray u_inputImage;
layout(std430, set = 0, binding = 0) writeonly buffer CompressedBuffer { uint blocks[]; };

vec3  g_rgb[16];
float g_a[16];
float g_ch[16];

uvec2 encodeColor() {
    vec3 mean = vec3(0.0);
    vec3 mn = vec3(1.0);
    vec3 mx = vec3(0.0);
    for (int i = 0; i < 16; i++) { mean += g_rgb[i]; mn = min(mn, g_rgb[i]); mx = max(mx, g_rgb[i]); }
    mean /= 16.0;

    mat3 cov = mat3(0.0);
    for (int i = 0; i < 16; i++) { vec3 d = g_rgb[i] - mean; cov += outerProduct(d, d); }
    vec3 axis = mx - mn;
    for (int it = 0; it < 4; it++) {
        vec3 r = cov * axis;
        float len = length(r);
        if (len < 1e-8) break;
        axis = r / len;
    }

    vec3 e0 = mx;
    vec3 e1 = mn;
    float alen = length(axis);
    if (alen > 1e-6) {
        axis /= alen;
        float tmin = 1e9;
        float tmax = -1e9;
        for (int i = 0; i < 16; i++) {
            float t = dot(g_rgb[i] - mean, axis);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
        e0 = clamp(mean + axis * tmax, 0.0, 1.0);
        e1 = clamp(mean + axis * tmin, 0.0, 1.0);
    }

    const float kWt[4] = float[4](0.0, 1.0, 1.0 / 3.0, 2.0 / 3.0);

    uint c0 = 0u;
    uint c1 = 0u;
    uint bits = 0u;
    for (int pass = 0; pass < 3; pass++) {
        c0 = pack565(e0);
        c1 = pack565(e1);
        if (c0 < c1) { uint t = c0; c0 = c1; c1 = t; }

        vec3 p[4];
        p[0] = unpack565(c0);
        p[1] = unpack565(c1);
        p[2] = (2.0 * p[0] + p[1]) / 3.0;
        p[3] = (p[0] + 2.0 * p[1]) / 3.0;

        bits = 0u;
        float A = 0.0;
        float B = 0.0;
        float G = 0.0;
        vec3 s0 = vec3(0.0);
        vec3 s1 = vec3(0.0);
        for (int i = 0; i < 16; i++) {
            float best = 1e9;
            uint bi = 0u;
            for (uint j = 0u; j < 4u; j++) {
                vec3 d = g_rgb[i] - p[j];
                float dd = dot(d, d);
                if (dd < best) { best = dd; bi = j; }
            }
            bits |= bi << uint(i * 2);
            float w = kWt[bi];
            float a = 1.0 - w;
            A += a * a; B += a * w; G += w * w;
            s0 += a * g_rgb[i];
            s1 += w * g_rgb[i];
        }
        if (pass == 2) break;
        float det = A * G - B * B;
        if (abs(det) < 1e-6) break;
        e0 = clamp((G * s0 - B * s1) / det, 0.0, 1.0);
        e1 = clamp((A * s1 - B * s0) / det, 0.0, 1.0);
    }
    return uvec2(c0 | (c1 << 16), bits);
}

uvec2 encodeBC4() {
    float mn = 1.0;
    float mx = 0.0;
    for (int i = 0; i < 16; i++) { mn = min(mn, g_ch[i]); mx = max(mx, g_ch[i]); }
    uint a0 = uint(clamp(mx, 0.0, 1.0) * 255.0 + 0.5);
    uint a1 = uint(clamp(mn, 0.0, 1.0) * 255.0 + 0.5);
    float f0 = float(a0);
    float f1 = float(a1);

    float pal[8];
    pal[0] = f0;
    pal[1] = f1;
    for (int k = 2; k < 8; k++) pal[k] = (float(8 - k) * f0 + float(k - 1) * f1) / 7.0;

    uint lo = 0u;
    uint hi = 0u;
    for (int i = 0; i < 16; i++) {
        float v = g_ch[i] * 255.0;
        float best = 1e9;
        uint bi = 0u;
        for (int k = 0; k < 8; k++) {
            float d = abs(v - pal[k]);
            if (d < best) { best = d; bi = uint(k); }
        }
        int pos = 3 * i;
        if (pos < 32) {
            lo |= bi << uint(pos);
            if (pos > 29) hi |= bi >> uint(32 - pos);
        } else {
            hi |= bi << uint(pos - 32);
        }
    }
    return uvec2(a0 | (a1 << 8) | (lo << 16), (lo >> 16) | (hi << 16));
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    ivec2 imgMax = dtSize - ivec2(1);
    ivec2 bp = bc * 4;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = dtLoad( min(bp + ivec2(x, y), imgMax));
            g_rgb[y * 4 + x] = c.rgb;
            g_a[y * 4 + x] = c.a;
        }
    }

    int base = dtBase(bc, BLOCK_WORDS);

#if defined(FMT_BC1)
    uvec2 col = encodeColor();
    blocks[base + 0] = col.x;
    blocks[base + 1] = col.y;
#elif defined(FMT_BC2)
    uint aw0 = 0u;
    uint aw1 = 0u;
    for (int i = 0; i < 8; i++) {
        aw0 |= uint(clamp(g_a[i],     0.0, 1.0) * 15.0 + 0.5) << uint(4 * i);
        aw1 |= uint(clamp(g_a[i + 8], 0.0, 1.0) * 15.0 + 0.5) << uint(4 * i);
    }
    uvec2 col = encodeColor();
    blocks[base + 0] = aw0;
    blocks[base + 1] = aw1;
    blocks[base + 2] = col.x;
    blocks[base + 3] = col.y;
#elif defined(FMT_BC3)
    for (int i = 0; i < 16; i++) g_ch[i] = g_a[i];
    uvec2 al = encodeBC4();
    uvec2 col = encodeColor();
    blocks[base + 0] = al.x;
    blocks[base + 1] = al.y;
    blocks[base + 2] = col.x;
    blocks[base + 3] = col.y;
#elif defined(FMT_BC4)
    for (int i = 0; i < 16; i++) g_ch[i] = g_rgb[i].r;
    uvec2 r = encodeBC4();
    blocks[base + 0] = r.x;
    blocks[base + 1] = r.y;
#elif defined(FMT_BC5)
    for (int i = 0; i < 16; i++) g_ch[i] = g_rgb[i].r;
    uvec2 r = encodeBC4();
    for (int i = 0; i < 16; i++) g_ch[i] = g_rgb[i].g;
    uvec2 g = encodeBC4();
    blocks[base + 0] = r.x;
    blocks[base + 1] = r.y;
    blocks[base + 2] = g.x;
    blocks[base + 3] = g.y;
#endif
}
)GLSL";

static const char* kDecoder = R"GLSL(
layout(std430, set = 0, binding = 0) readonly buffer CompressedBuffer { uint blocks[]; };
layout(rgba8, set = 0, binding = 1) writeonly uniform image2DArray u_outputImage;

vec3 g_pal[4];

void buildPalette(uint c0, uint c1, bool force4) {
    vec3 a = unpack565(c0);
    vec3 b = unpack565(c1);
    g_pal[0] = a;
    g_pal[1] = b;
    if (force4 || c0 > c1) {
        g_pal[2] = (2.0 * a + b) / 3.0;
        g_pal[3] = (a + 2.0 * b) / 3.0;
    } else {
        g_pal[2] = (a + b) * 0.5;
        g_pal[3] = vec3(0.0);
    }
}

float decodeBC4(uint w0, uint w1, int px) {
    float a0 = float(w0 & 255u);
    float a1 = float((w0 >> 8) & 255u);
    uint lo = (w0 >> 16) | (w1 << 16);
    uint hi = w1 >> 16;
    int pos = 3 * px;
    uint idx;
    if (pos + 3 <= 32)  idx = (lo >> uint(pos)) & 7u;
    else if (pos >= 32) idx = (hi >> uint(pos - 32)) & 7u;
    else                idx = ((lo >> 30u) | (hi << 2u)) & 7u;

    float v;
    if (idx == 0u)      v = a0;
    else if (idx == 1u) v = a1;
    else if (a0 > a1)   v = (float(8u - idx) * a0 + float(idx - 1u) * a1) / 7.0;
    else if (idx == 6u) v = 0.0;
    else if (idx == 7u) v = 255.0;
    else                v = (float(6u - idx) * a0 + float(idx - 1u) * a1) / 5.0;
    return v / 255.0;
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    int base = dtBase(bc, BLOCK_WORDS);

#if defined(FMT_BC1) || defined(FMT_BC2) || defined(FMT_BC3)
  #if defined(FMT_BC1)
    int co = 0;
  #else
    int co = 2;
  #endif
    uint cw0 = blocks[base + co];
    uint cw1 = blocks[base + co + 1];
    uint c0 = cw0 & 0xFFFFu;
    uint c1 = cw0 >> 16;
  #if defined(FMT_BC1)
    buildPalette(c0, c1, false);
    bool punch = (c0 <= c1);
  #else
    buildPalette(c0, c1, true);
  #endif
#endif
#if defined(FMT_BC2)
    uint aw0 = blocks[base + 0];
    uint aw1 = blocks[base + 1];
#endif
#if defined(FMT_BC3) || defined(FMT_BC4) || defined(FMT_BC5)
    uint ra0 = blocks[base + 0];
    uint ra1 = blocks[base + 1];
#endif
#if defined(FMT_BC5)
    uint ga0 = blocks[base + 2];
    uint ga1 = blocks[base + 3];
#endif

    ivec2 bp = bc * 4;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            int px = y * 4 + x;
            vec4 o;
#if defined(FMT_BC1)
            uint code = (cw1 >> uint(2 * px)) & 3u;
            o = vec4(g_pal[code], (punch && code == 3u) ? 0.0 : 1.0);
#elif defined(FMT_BC2)
            uint code = (cw1 >> uint(2 * px)) & 3u;
            uint aw = (px < 8) ? aw0 : aw1;
            float al = float((aw >> uint(4 * (px & 7))) & 15u) / 15.0;
            o = vec4(g_pal[code], al);
#elif defined(FMT_BC3)
            uint code = (cw1 >> uint(2 * px)) & 3u;
            o = vec4(g_pal[code], decodeBC4(ra0, ra1, px));
#elif defined(FMT_BC4)
            o = vec4(decodeBC4(ra0, ra1, px), 0.0, 0.0, 1.0);
#elif defined(FMT_BC5)
            o = vec4(decodeBC4(ra0, ra1, px), decodeBC4(ga0, ga1, px), 0.0, 1.0);
#endif
            dtStore( bp + ivec2(x, y), o);
        }
    }
}
)GLSL";

// ----------------------------------------------------------------------------
// BC7 Decoder (all 8 modes)
// ----------------------------------------------------------------------------
static const char* kBc7Decoder = R"GLSL(
layout(std430, set = 0, binding = 0) readonly buffer CompressedBuffer { uint blocks[]; };
layout(rgba8, set = 0, binding = 1) writeonly uniform image2DArray u_outputImage;

const int kW2[4]  = int[4](0, 21, 43, 64);
const int kW3[8]  = int[8](0, 9, 18, 27, 37, 46, 55, 64);
const int kW4[16] = int[16](0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64);

const int kNS[8]  = int[8](3, 2, 3, 2, 1, 1, 1, 2);
const int kPB[8]  = int[8](4, 6, 6, 6, 0, 0, 0, 6);
const int kRB[8]  = int[8](0, 0, 0, 0, 2, 2, 0, 0);
const int kISB[8] = int[8](0, 0, 0, 0, 1, 0, 0, 0);
const int kCB[8]  = int[8](4, 6, 5, 7, 5, 7, 7, 5);
const int kAB[8]  = int[8](0, 0, 0, 0, 6, 8, 7, 5);
const int kEPB[8] = int[8](1, 0, 0, 1, 0, 0, 1, 1);
const int kSPB[8] = int[8](0, 1, 0, 0, 0, 0, 0, 0);
const int kIB[8]  = int[8](3, 3, 2, 2, 2, 2, 4, 2);
const int kIB2[8] = int[8](0, 0, 0, 0, 3, 2, 0, 0);

uint g_b[4];
int  g_pos;

uint rd(int n) {
    int w = g_pos >> 5;
    int o = g_pos & 31;
    uint v = g_b[w] >> uint(o);
    if (o + n > 32) v |= g_b[w + 1] << uint(32 - o);
    g_pos += n;
    return v & ((1u << uint(n)) - 1u);
}

int weightOf(int bits, int idx) {
    return bits == 2 ? kW2[idx] : (bits == 3 ? kW3[idx] : kW4[idx]);
}

int exp8(int v, int n) {
    return n >= 8 ? v : ((v << (8 - n)) | (v >> (2 * n - 8)));
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    int base = dtBase(bc, 4);
    for (int k = 0; k < 4; k++) g_b[k] = blocks[base + k];
    g_pos = 0;
    ivec2 bp = bc * 4;

    int mode = 0;
    while (mode < 8 && rd(1) == 0u) mode++;
    if (mode >= 8) {
        for (int i = 0; i < 16; i++) dtStore( bp + ivec2(i & 3, i >> 2), vec4(0.0));
        return;
    }

    int ns = kNS[mode];
    int cb = kCB[mode];
    int ab = kAB[mode];
    int ib = kIB[mode];
    int ib2 = kIB2[mode];
    int part = int(rd(kPB[mode]));
    int rot  = int(rd(kRB[mode]));
    int isel = int(rd(kISB[mode]));
    int ne = ns * 2;

    ivec4 ep[6];
    for (int e = 0; e < 6; e++) ep[e] = ivec4(0, 0, 0, 255);
    for (int c = 0; c < 3; c++) for (int e = 0; e < ne; e++) ep[e][c] = int(rd(cb));
    if (ab > 0) for (int e = 0; e < ne; e++) ep[e].a = int(rd(ab));

    int pbit[6];
    for (int e = 0; e < 6; e++) pbit[e] = 0;
    if (kEPB[mode] == 1) for (int e = 0; e < ne; e++) pbit[e] = int(rd(1));
    if (kSPB[mode] == 1) for (int s = 0; s < ns; s++) { int b = int(rd(1)); pbit[2 * s] = b; pbit[2 * s + 1] = b; }

    int cbits = cb;
    int abits = ab;
    if (kEPB[mode] == 1 || kSPB[mode] == 1) {
        for (int e = 0; e < ne; e++) {
            for (int c = 0; c < 3; c++) ep[e][c] = (ep[e][c] << 1) | pbit[e];
            if (ab > 0) ep[e].a = (ep[e].a << 1) | pbit[e];
        }
        cbits++;
        if (ab > 0) abits++;
    }
    for (int e = 0; e < ne; e++) {
        for (int c = 0; c < 3; c++) ep[e][c] = exp8(ep[e][c], cbits);
        if (ab > 0) ep[e].a = exp8(ep[e].a, abits);
    }

    int anc1 = -1;
    int anc2 = -1;
    if (ns == 2) anc1 = kAnchor2[part];
    if (ns == 3) { anc1 = kAnchor3a[part]; anc2 = kAnchor3b[part]; }

    int idx[16];
    int idx2[16];
    for (int i = 0; i < 16; i++) {
        bool isA = (i == 0) || (i == anc1) || (i == anc2);
        idx[i] = int(rd(isA ? ib - 1 : ib));
    }
    for (int i = 0; i < 16; i++) idx2[i] = 0;
    if (ib2 > 0) for (int i = 0; i < 16; i++) idx2[i] = int(rd(i == 0 ? ib2 - 1 : ib2));

    for (int i = 0; i < 16; i++) {
        int s = 0;
        if (ns == 2) s = int((kPart2[part] >> uint(i)) & 1u);
        else if (ns == 3) s = int((kPart3[part] >> uint(2 * i)) & 3u);
        ivec4 e0 = ep[2 * s];
        ivec4 e1 = ep[2 * s + 1];
        ivec4 px;
        if (ib2 > 0) {
            int ci  = (isel == 1) ? idx2[i] : idx[i];
            int cbb = (isel == 1) ? ib2 : ib;
            int ai  = (isel == 1) ? idx[i] : idx2[i];
            int abb = (isel == 1) ? ib : ib2;
            int wc = weightOf(cbb, ci);
            int wa = weightOf(abb, ai);
            px.rgb = ((64 - wc) * e0.rgb + wc * e1.rgb + 32) >> 6;
            px.a   = ((64 - wa) * e0.a + wa * e1.a + 32) >> 6;
        } else {
            int w = weightOf(ib, idx[i]);
            px = ((64 - w) * e0 + w * e1 + 32) >> 6;
        }
        if (rot > 0) { int t = px.a; px.a = px[rot - 1]; px[rot - 1] = t; }
        dtStore( bp + ivec2(i & 3, i >> 2), vec4(px) / 255.0);
    }
}
)GLSL";

// ----------------------------------------------------------------------------
// BC7 Encoder (mode 6 + mode 1)
// ----------------------------------------------------------------------------
static const char* kBc7Encoder = R"GLSL(
layout(rgba8, set = 0, binding = 1) readonly uniform image2DArray u_inputImage;
layout(std430, set = 0, binding = 0) writeonly buffer CompressedBuffer { uint blocks[]; };

const int kW2[4]  = int[4](0, 21, 43, 64);
const int kW3[8]  = int[8](0, 9, 18, 27, 37, 46, 55, 64);
const int kW4[16] = int[16](0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64);

int weightOf(int bits, int idx) {
    return bits == 2 ? kW2[idx] : (bits == 3 ? kW3[idx] : kW4[idx]);
}

vec4 g_px[16];
uint g_o[4];
int  g_op;

void putBits(uint v, int n) {
    v &= (1u << uint(n)) - 1u;
    int w = g_op >> 5;
    int o = g_op & 31;
    g_o[w] |= v << uint(o);
    if (o + n > 32) g_o[w + 1] |= v >> uint(32 - o);
    g_op += n;
}

void fitEndpoints(uint mask, bool useA, int bitsIdx, out vec4 e0, out vec4 e1) {
    vec4 chm = useA ? vec4(1.0) : vec4(1.0, 1.0, 1.0, 0.0);
    vec4 mean = vec4(0.0);
    vec4 mn = vec4(255.0);
    vec4 mx = vec4(0.0);
    float cnt = 0.0;
    for (int i = 0; i < 16; i++) {
        if (((mask >> uint(i)) & 1u) != 0u) {
            vec4 p = g_px[i] * chm;
            cnt += 1.0;
            mean += p;
            mn = min(mn, p);
            mx = max(mx, p);
        }
    }
    mean /= cnt;

    mat4 cov = mat4(0.0);
    for (int i = 0; i < 16; i++) {
        if (((mask >> uint(i)) & 1u) != 0u) {
            vec4 d = g_px[i] * chm - mean;
            cov += outerProduct(d, d);
        }
    }
    vec4 axis = mx - mn;
    for (int it = 0; it < 4; it++) {
        vec4 r = cov * axis;
        float len = length(r);
        if (len < 1e-6) break;
        axis = r / len;
    }
    float alen = length(axis);
    if (alen < 1e-6) { e0 = mean; e1 = mean; return; }
    axis /= alen;

    float tmin = 1e9;
    float tmax = -1e9;
    for (int i = 0; i < 16; i++) {
        if (((mask >> uint(i)) & 1u) != 0u) {
            float t = dot(g_px[i] * chm - mean, axis);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
    }
    e0 = clamp(mean + axis * tmin, 0.0, 255.0);
    e1 = clamp(mean + axis * tmax, 0.0, 255.0);

    float maxIdx = float((1 << bitsIdx) - 1);
    for (int it = 0; it < 2; it++) {
        vec4 d = e1 - e0;
        float len2 = dot(d, d);
        if (len2 < 1e-6) break;
        float A = 0.0;
        float B = 0.0;
        float G = 0.0;
        vec4 s0 = vec4(0.0);
        vec4 s1 = vec4(0.0);
        for (int i = 0; i < 16; i++) {
            if (((mask >> uint(i)) & 1u) != 0u) {
                vec4 p = g_px[i] * chm;
                float t = dot(p - e0, d);
                float w = floor(clamp(t / len2, 0.0, 1.0) * maxIdx + 0.5) / maxIdx;
                float a = 1.0 - w;
                A += a * a; B += a * w; G += w * w;
                s0 += a * p;
                s1 += w * p;
            }
        }
        float det = A * G - B * B;
        if (abs(det) < 1e-6) break;
        e0 = clamp((G * s0 - B * s1) / det, 0.0, 255.0);
        e1 = clamp((A * s1 - B * s0) / det, 0.0, 255.0);
    }
}

int deq8(int f, int tb) {
    return tb >= 8 ? f : ((f << (8 - tb)) | (f >> (2 * tb - 8)));
}

int quantField(float t, int bits, int p, out int deqOut) {
    int tb = bits + 1;
    int maxF = (1 << bits) - 1;
    float x = t / 255.0 * float((1 << tb) - 1);
    int f = int(floor((x - float(p)) * 0.5 + 0.5));
    int best = 0;
    float bestErr = 1e9;
    deqOut = 0;
    for (int k = -1; k <= 1; k++) {
        int ff = min(max(f + k, 0), maxF);
        int d = deq8((ff << 1) | p, tb);
        float err = abs(float(d) - t);
        if (err < bestErr) { bestErr = err; best = ff; deqOut = d; }
    }
    return best;
}

struct Fit {
    float err;
    ivec4 f0;
    ivec4 f1;
    ivec4 d0;
    ivec4 d1;
    ivec2 p;
    int idx[16];
};

int bestIndex(vec4 pxv, bool useA, ivec4 e0, ivec4 e1, int bitsIdx, out float errOut) {
    int levels = 1 << bitsIdx;
    int best = 0;
    float be = 1e30;
    for (int k = 0; k < levels; k++) {
        int w = weightOf(bitsIdx, k);
        ivec4 q = ((64 - w) * e0 + w * e1 + 32) >> 6;
        vec4 d = pxv - vec4(q);
        if (!useA) d.a = 0.0;
        float e = dot(d, d);
        if (e < be) { be = e; best = k; }
    }
    errOut = be;
    return best;
}

Fit fitMode6() {
    vec4 e0;
    vec4 e1;
    fitEndpoints(0xFFFFu, true, 4, e0, e1);
    Fit f;
    f.err = 0.0;
    f.p = ivec2(0);
    f.f0 = ivec4(0); f.f1 = ivec4(0); f.d0 = ivec4(0); f.d1 = ivec4(0);
    for (int e = 0; e < 2; e++) {
        vec4 t = (e == 0) ? e0 : e1;
        float bestE = 1e30;
        for (int p = 0; p < 2; p++) {
            ivec4 fld = ivec4(0);
            ivec4 dq = ivec4(0);
            float E = 0.0;
            for (int c = 0; c < 4; c++) {
                int d8;
                fld[c] = quantField(t[c], 7, p, d8);
                dq[c] = d8;
                float d = float(d8) - t[c];
                E += d * d;
            }
            if (E < bestE) {
                bestE = E;
                if (e == 0) { f.f0 = fld; f.d0 = dq; f.p.x = p; }
                else        { f.f1 = fld; f.d1 = dq; f.p.y = p; }
            }
        }
    }
    for (int i = 0; i < 16; i++) {
        float e;
        f.idx[i] = bestIndex(g_px[i], true, f.d0, f.d1, 4, e);
        f.err += e;
    }
    if (f.idx[0] >= 8) {
        ivec4 t = f.f0; f.f0 = f.f1; f.f1 = t;
        t = f.d0; f.d0 = f.d1; f.d1 = t;
        f.p = f.p.yx;
        for (int i = 0; i < 16; i++) f.idx[i] = 15 - f.idx[i];
    }
    return f;
}

Fit fitMode1Subset(uint mask, int anchor) {
    vec4 e0;
    vec4 e1;
    fitEndpoints(mask, false, 3, e0, e1);
    Fit f;
    f.err = 0.0;
    f.p = ivec2(0);
    f.f0 = ivec4(0); f.f1 = ivec4(0); f.d0 = ivec4(0, 0, 0, 255); f.d1 = ivec4(0, 0, 0, 255);
    for (int i = 0; i < 16; i++) f.idx[i] = 0;
    float bestE = 1e30;
    for (int p = 0; p < 2; p++) {
        ivec4 fl0 = ivec4(0);
        ivec4 fl1 = ivec4(0);
        ivec4 dq0 = ivec4(0, 0, 0, 255);
        ivec4 dq1 = ivec4(0, 0, 0, 255);
        float E = 0.0;
        for (int c = 0; c < 3; c++) {
            int d8;
            fl0[c] = quantField(e0[c], 6, p, d8);
            dq0[c] = d8;
            float d = float(d8) - e0[c];
            E += d * d;
            fl1[c] = quantField(e1[c], 6, p, d8);
            dq1[c] = d8;
            d = float(d8) - e1[c];
            E += d * d;
        }
        if (E < bestE) { bestE = E; f.f0 = fl0; f.f1 = fl1; f.d0 = dq0; f.d1 = dq1; f.p = ivec2(p); }
    }
    for (int i = 0; i < 16; i++) {
        if (((mask >> uint(i)) & 1u) != 0u) {
            float e;
            f.idx[i] = bestIndex(g_px[i], false, f.d0, f.d1, 3, e);
            f.err += e;
        }
    }
    if (f.idx[anchor] >= 4) {
        ivec4 t = f.f0; f.f0 = f.f1; f.f1 = t;
        t = f.d0; f.d0 = f.d1; f.d1 = t;
        for (int i = 0; i < 16; i++) if (((mask >> uint(i)) & 1u) != 0u) f.idx[i] = 7 - f.idx[i];
    }
    return f;
}

uint clusterMask() {
    vec4 chm = vec4(1.0, 1.0, 1.0, 0.0);
    vec4 mean = vec4(0.0);
    for (int i = 0; i < 16; i++) mean += g_px[i] * chm / 16.0;
    mat4 cov = mat4(0.0);
    vec4 mn = vec4(255.0);
    vec4 mx = vec4(0.0);
    for (int i = 0; i < 16; i++) {
        vec4 p = g_px[i] * chm;
        vec4 d = p - mean;
        mn = min(mn, p);
        mx = max(mx, p);
        cov += outerProduct(d, d);
    }
    vec4 axis = mx - mn;
    for (int it = 0; it < 4; it++) {
        vec4 r = cov * axis;
        float len = length(r);
        if (len < 1e-6) break;
        axis = r / len;
    }
    float proj[16];
    float pmin = 1e9;
    float pmax = -1e9;
    for (int i = 0; i < 16; i++) {
        proj[i] = dot(g_px[i] * chm - mean, axis);
        pmin = min(pmin, proj[i]);
        pmax = max(pmax, proj[i]);
    }
    float thr = 0.5 * (pmin + pmax);
    for (int it = 0; it < 3; it++) {
        float s0 = 0.0;
        float s1 = 0.0;
        int n0 = 0;
        int n1 = 0;
        for (int i = 0; i < 16; i++) {
            if (proj[i] > thr) { s1 += proj[i]; n1++; } else { s0 += proj[i]; n0++; }
        }
        if (n0 == 0 || n1 == 0) break;
        thr = 0.5 * (s0 / float(n0) + s1 / float(n1));
    }
    uint m = 0u;
    for (int i = 0; i < 16; i++) if (proj[i] > thr) m |= 1u << uint(i);
    return m;
}

void putBlockMode6(Fit f) {
    for (int k = 0; k < 4; k++) g_o[k] = 0u;
    g_op = 0;
    putBits(64u, 7);
    for (int c = 0; c < 4; c++) { putBits(uint(f.f0[c]), 7); putBits(uint(f.f1[c]), 7); }
    putBits(uint(f.p.x), 1);
    putBits(uint(f.p.y), 1);
    for (int i = 0; i < 16; i++) putBits(uint(f.idx[i]), i == 0 ? 3 : 4);
}

void putBlockMode1(int part, Fit s0, Fit s1) {
    for (int k = 0; k < 4; k++) g_o[k] = 0u;
    g_op = 0;
    putBits(2u, 2);
    putBits(uint(part), 6);
    for (int c = 0; c < 3; c++) {
        putBits(uint(s0.f0[c]), 6); putBits(uint(s0.f1[c]), 6);
        putBits(uint(s1.f0[c]), 6); putBits(uint(s1.f1[c]), 6);
    }
    putBits(uint(s0.p.x), 1);
    putBits(uint(s1.p.x), 1);
    int a1 = kAnchor2[part];
    uint pm = kPart2[part];
    for (int i = 0; i < 16; i++) {
        int sub = int((pm >> uint(i)) & 1u);
        int v = (sub == 0) ? s0.idx[i] : s1.idx[i];
        putBits(uint(v), (i == 0 || i == a1) ? 2 : 3);
    }
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    ivec2 imgMax = dtSize - ivec2(1);
    ivec2 bp = bc * 4;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = dtLoad( min(bp + ivec2(x, y), imgMax));
            g_px[y * 4 + x] = floor(c * 255.0 + 0.5);
        }
    }

    Fit f6 = fitMode6();
    float bestErr = f6.err;
    putBlockMode6(f6);
    uvec4 best = uvec4(g_o[0], g_o[1], g_o[2], g_o[3]);

    float aErr = 0.0;
    for (int i = 0; i < 16; i++) { float d = g_px[i].a - 255.0; aErr += d * d; }

    if (aErr < bestErr) {
        uint m = clusterMask();
        uint usedLo = 0u;
        uint usedHi = 0u;
        for (int n = 0; n < BC7_TOPN; n++) {
            int part = -1;
            int bh = 99;
            for (int p = 0; p < 64; p++) {
                bool used = (p < 32) ? (((usedLo >> uint(p)) & 1u) != 0u) : (((usedHi >> uint(p - 32)) & 1u) != 0u);
                if (used) continue;
                int h = int(bitCount(m ^ kPart2[p]));
                h = min(h, 16 - h);
                if (h < bh) { bh = h; part = p; }
            }
            if (part < 0) break;
            if (part < 32) usedLo |= 1u << uint(part); else usedHi |= 1u << uint(part - 32);

            uint pm = kPart2[part];
            Fit s0 = fitMode1Subset(~pm & 0xFFFFu, 0);
            Fit s1 = fitMode1Subset(pm, kAnchor2[part]);
            float E = s0.err + s1.err + aErr;
            if (E < bestErr) {
                bestErr = E;
                putBlockMode1(part, s0, s1);
                best = uvec4(g_o[0], g_o[1], g_o[2], g_o[3]);
            }
        }
    }

    int base = dtBase(bc, 4);
    blocks[base + 0] = best.x;
    blocks[base + 1] = best.y;
    blocks[base + 2] = best.z;
    blocks[base + 3] = best.w;
}
)GLSL";

// ----------------------------------------------------------------------------
// BC6H (HDR, UF16 / SF16): Mode Tables & Shared Code
// ----------------------------------------------------------------------------
struct Bc6Mode {
    int code;
    int two;
    int tr;
    int prec;
    int dr, dg, db;
    const char* fields;
};
static const Bc6Mode kBc6Modes[14] = {
    {  0, 1, 1, 10, 5, 5, 5, "G2.4 B2.4 B3.4 R0.9.0 G0.9.0 B0.9.0 R1.4.0 G3.4 G2.3.0 G1.4.0 B3.0 G3.3.0 B1.4.0 B3.1 B2.3.0 R2.4.0 B3.2 R3.4.0 B3.3 P.4.0" },
    {  1, 1, 1,  7, 6, 6, 6, "G2.5 G3.4 G3.5 R0.6.0 B3.0 B3.1 B2.4 G0.6.0 B2.5 B3.2 G2.4 B0.6.0 B3.3 B3.5 B3.4 R1.5.0 G2.3.0 G1.5.0 G3.3.0 B1.5.0 B2.3.0 R2.5.0 R3.5.0 P.4.0" },
    {  2, 1, 1, 11, 5, 4, 4, "R0.9.0 G0.9.0 B0.9.0 R1.4.0 R0.10 G2.3.0 G1.3.0 G0.10 B3.0 G3.3.0 B1.3.0 B0.10 B3.1 B2.3.0 R2.4.0 B3.2 R3.4.0 B3.3 P.4.0" },
    {  6, 1, 1, 11, 4, 5, 4, "R0.9.0 G0.9.0 B0.9.0 R1.3.0 R0.10 G3.4 G2.3.0 G1.4.0 G0.10 G3.3.0 B1.3.0 B0.10 B3.1 B2.3.0 R2.3.0 B3.0 B3.2 R3.3.0 G2.4 B3.3 P.4.0" },
    { 10, 1, 1, 11, 4, 4, 5, "R0.9.0 G0.9.0 B0.9.0 R1.3.0 R0.10 B2.4 G2.3.0 G1.3.0 G0.10 B3.0 G3.3.0 B1.4.0 B0.10 B2.3.0 R2.3.0 B3.1 B3.2 R3.3.0 B3.4 B3.3 P.4.0" },
    { 14, 1, 1,  9, 5, 5, 5, "R0.8.0 B2.4 G0.8.0 G2.4 B0.8.0 B3.4 R1.4.0 G3.4 G2.3.0 G1.4.0 B3.0 G3.3.0 B1.4.0 B3.1 B2.3.0 R2.4.0 B3.2 R3.4.0 B3.3 P.4.0" },
    { 18, 1, 1,  8, 6, 5, 5, "R0.7.0 G3.4 B2.4 G0.7.0 B3.2 G2.4 B0.7.0 B3.3 B3.4 R1.5.0 G2.3.0 G1.4.0 B3.0 G3.3.0 B1.4.0 B3.1 B2.3.0 R2.5.0 R3.5.0 P.4.0" },
    { 22, 1, 1,  8, 5, 6, 5, "R0.7.0 B3.0 B2.4 G0.7.0 G2.5 G2.4 B0.7.0 G3.5 B3.4 R1.4.0 G3.4 G2.3.0 G1.5.0 G3.3.0 B1.4.0 B3.1 B2.3.0 R2.4.0 B3.2 R3.4.0 B3.3 P.4.0" },
    { 26, 1, 1,  8, 5, 5, 6, "R0.7.0 B3.1 B2.4 G0.7.0 B2.5 G2.4 B0.7.0 B3.5 B3.4 R1.4.0 G3.4 G2.3.0 G1.4.0 B3.0 G3.3.0 B1.5.0 B2.3.0 R2.4.0 B3.2 R3.4.0 B3.3 P.4.0" },
    { 30, 1, 0,  6, 6, 6, 6, "R0.5.0 G3.4 B3.0 B3.1 B2.4 G0.5.0 G2.5 B2.5 B3.2 G2.4 B0.5.0 G3.5 B3.3 B3.5 B3.4 R1.5.0 G2.3.0 G1.5.0 G3.3.0 B1.5.0 B2.3.0 R2.5.0 R3.5.0 P.4.0" },
    {  3, 0, 0, 10,10,10,10, "R0.9.0 G0.9.0 B0.9.0 R1.9.0 G1.9.0 B1.9.0" },
    {  7, 0, 1, 11, 9, 9, 9, "R0.9.0 G0.9.0 B0.9.0 R1.8.0 R0.10 G1.8.0 G0.10 B1.8.0 B0.10" },
    { 11, 0, 1, 12, 8, 8, 8, "R0.9.0 G0.9.0 B0.9.0 R1.7.0 R0.10.11 G1.7.0 G0.10.11 B1.7.0 B0.10.11" },
    { 15, 0, 1, 16, 4, 4, 4, "R0.9.0 G0.9.0 B0.9.0 R1.3.0 R0.10.15 G1.3.0 G0.10.15 B1.3.0 B0.10.15" },
};

inline std::string bc6hGlslTables() {
    const int kStride = 24;
    int fields[14 * kStride];
    int cnt[14], code[14], two[14], tr[14], prec[14], dlt[14 * 3], map[32];
    std::memset(fields, 0, sizeof(fields));
    for (int i = 0; i < 32; i++) map[i] = -1;
    for (int m = 0; m < 14; m++) {
        const Bc6Mode& md = kBc6Modes[m];
        int n = 0;
        const char* p = md.fields;
        while (*p) {
            while (*p == ' ') p++;
            if (!*p) break;
            int var;
            if (*p == 'P') { var = 12; p++; }
            else {
                int ch = (*p == 'R') ? 0 : (*p == 'G') ? 1 : 2;
                p++;
                var = ch * 4 + (*p - '0');
                p++;
            }
            p++;
            char* e = nullptr;
            int a = int(std::strtol(p, &e, 10)); p = e;
            int b = a;
            if (*p == '.') { p++; b = int(std::strtol(p, &e, 10)); p = e; }
            if (n < kStride) fields[m * kStride + n] = (var << 8) | (a << 4) | b;
            n++;
        }
        cnt[m] = n; code[m] = md.code; two[m] = md.two; tr[m] = md.tr; prec[m] = md.prec;
        dlt[m * 3 + 0] = md.dr; dlt[m * 3 + 1] = md.dg; dlt[m * 3 + 2] = md.db;
        if (md.code >= 2) map[md.code] = m;
    }

    std::string s;
    char buf[16];
    auto emit = [&](const char* name, const int* t, int n) {
        s += "const int "; s += name; s += "["; s += std::to_string(n); s += "] = int["; s += std::to_string(n); s += "](";
        for (int i = 0; i < n; i++) { std::snprintf(buf, sizeof(buf), "%d%s", t[i], i < n - 1 ? "," : ""); s += buf; }
        s += ");\n";
    };
    emit("kBc6Fields", fields, 14 * kStride);
    emit("kBc6Cnt", cnt, 14);
    emit("kBc6Code", code, 14);
    emit("kBc6Two", two, 14);
    emit("kBc6Tr", tr, 14);
    emit("kBc6Prec", prec, 14);
    emit("kBc6Dlt", dlt, 14 * 3);
    emit("kBc6Map", map, 32);
    return s;
}

static const char* kBc6Shared = R"GLSL(
#ifdef BC6H_SIGNED
const bool kSigned = true;
#else
const bool kSigned = false;
#endif
const int kW3[8]  = int[8](0, 9, 18, 27, 37, 46, 55, 64);
const int kW4[16] = int[16](0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64);

int asr(int x, int n) { return x >= 0 ? (x >> n) : -((-x + ((1 << n) - 1)) >> n); }

int signExt(int v, int bits) {
    v &= (1 << bits) - 1;
    int m = 1 << (bits - 1);
    return (v ^ m) - m;
}

int unq(int comp, int prec) {
    if (kSigned) {
        if (prec >= 16) return comp;
        int neg = 0;
        if (comp < 0) { neg = 1; comp = -comp; }
        int u;
        if (comp == 0) u = 0;
        else if (comp >= ((1 << (prec - 1)) - 1)) u = 0x7FFF;
        else u = ((comp << 15) + 0x4000) >> (prec - 1);
        return neg != 0 ? -u : u;
    }
    if (prec >= 15) return comp;
    if (comp == 0) return 0;
    if (comp == ((1 << prec) - 1)) return 0xFFFF;
    return ((comp << 16) + 0x8000) >> prec;
}

int finI(int c) {
    if (kSigned) { int m = (abs(c) * 31) >> 5; return c < 0 ? -m : m; }
    return (c * 31) >> 6;
}

uint finBits(int c) {
    int v = finI(c);
    if (kSigned && v < 0) return 0x8000u | uint(-v);
    return uint(v);
}
)GLSL";

// ----------------------------------------------------------------------------
// BC6H Decoder (all 14 modes, UF16 and SF16)
// ----------------------------------------------------------------------------
static const char* kBc6Decoder = R"GLSL(
layout(std430, set = 0, binding = 0) readonly buffer CompressedBuffer { uint blocks[]; };
layout(rgba16f, set = 0, binding = 1) writeonly uniform image2DArray u_outputImage;

uint g_b[4];

uint rdAt(int pos, int n) {
    int w = pos >> 5;
    int o = pos & 31;
    uint x = g_b[w] >> uint(o);
    if (o + n > 32 && w < 3) x |= g_b[w + 1] << uint(32 - o);
    return x & ((1u << uint(n)) - 1u);
}

float h2f(uint h) { return unpackHalf2x16(h).x; }

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    int base = dtBase(bc, 4);
    for (int k = 0; k < 4; k++) g_b[k] = blocks[base + k];
    ivec2 bp = bc * 4;

    int m2 = int(g_b[0] & 3u);
    int mode = (m2 < 2) ? m2 : kBc6Map[int(g_b[0] & 31u)];
    if (mode < 0) {
        for (int i = 0; i < 16; i++) dtStore( bp + ivec2(i & 3, i >> 2), vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }

    int v[13];
    for (int i = 0; i < 13; i++) v[i] = 0;
    int pos = (m2 < 2) ? 2 : 5;
    int cnt = kBc6Cnt[mode];
    for (int f = 0; f < cnt; f++) {
        int d = kBc6Fields[mode * 24 + f];
        int var = d >> 8;
        int a = (d >> 4) & 15;
        int b = d & 15;
        int n = abs(a - b) + 1;
        int bits = int(rdAt(pos, n));
        if (a >= b) v[var] |= bits << b;
        else for (int k = 0; k < n; k++) v[var] |= ((bits >> k) & 1) << (b - k);
        pos += n;
    }

    int prec = kBc6Prec[mode];
    bool two = kBc6Two[mode] == 1;
    bool tr = kBc6Tr[mode] == 1;
    int ne = two ? 4 : 2;

    ivec3 e[4];
    for (int k = 0; k < 4; k++) for (int c = 0; c < 3; c++) e[k][c] = v[c * 4 + k];

    for (int c = 0; c < 3; c++) {
        if (kSigned) e[0][c] = signExt(e[0][c], prec);
        if (tr || kSigned) {
            int dl = kBc6Dlt[mode * 3 + c];
            for (int k = 1; k < ne; k++) e[k][c] = signExt(e[k][c], tr ? dl : prec);
        }
    }
    if (tr) {
        int mask = (1 << prec) - 1;
        for (int c = 0; c < 3; c++) {
            for (int k = 1; k < ne; k++) {
                int s = (e[k][c] + e[0][c]) & mask;
                if (kSigned) s = signExt(s, prec);
                e[k][c] = s;
            }
        }
    }

    ivec3 q[4];
    for (int k = 0; k < 4; k++) for (int c = 0; c < 3; c++) q[k][c] = (k < ne) ? unq(e[k][c], prec) : 0;

    int part = two ? v[12] : 0;
    int anchor = two ? kAnchor2[part] : -1;
    int nb = two ? 3 : 4;
    int ip = two ? 82 : 65;
    uint pm = two ? kPart2[part] : 0u;

    for (int i = 0; i < 16; i++) {
        int ib = (i == 0 || i == anchor) ? nb - 1 : nb;
        int idx = int(rdAt(ip, ib));
        ip += ib;
        int s = two ? int((pm >> uint(i)) & 1u) : 0;
        int w = (nb == 3) ? kW3[idx] : kW4[idx];
        ivec3 ea = q[2 * s];
        ivec3 eb = q[2 * s + 1];
        ivec3 c3;
        for (int c = 0; c < 3; c++) c3[c] = asr(ea[c] * (64 - w) + eb[c] * w + 32, 6);
        vec4 o = vec4(h2f(finBits(c3.x)), h2f(finBits(c3.y)), h2f(finBits(c3.z)), 1.0);
        dtStore( bp + ivec2(i & 3, i >> 2), o);
    }
}
)GLSL";

// ----------------------------------------------------------------------------
// BC6H Encoder (single-region modes only: 3, 7, 11, 15; UF16 and SF16)
// ----------------------------------------------------------------------------
static const char* kBc6Encoder = R"GLSL(
layout(rgba16f, set = 0, binding = 1) readonly uniform image2DArray u_inputImage;
layout(std430, set = 0, binding = 0) writeonly buffer CompressedBuffer { uint blocks[]; };

vec3 g_h[16];
vec3 g_u[16];
int  g_idx[16];
uint g_o[4];
int  g_op;

void putBits(uint v, int n) {
    v &= (1u << uint(n)) - 1u;
    int w = g_op >> 5;
    int o = g_op & 31;
    g_o[w] |= v << uint(o);
    if (o + n > 32) g_o[w + 1] |= v >> uint(32 - o);
    g_op += n;
}

float halfBits(float x) {
    if (isnan(x)) x = 0.0;
    x = clamp(x, -65504.0, 65504.0);
    uint h = packHalf2x16(vec2(x, 0.0)) & 0xFFFFu;
    uint mag = h & 0x7FFFu;
    if (mag > 0x7C00u) mag = 0u;
    mag = min(mag, 0x7BFFu);
    bool neg = (h & 0x8000u) != 0u;
    if (kSigned) return neg ? -float(mag) : float(mag);
    return neg ? 0.0 : float(mag);
}

int quantE(float e, int prec) {
    int lo;
    int hi;
    int q0;
    if (kSigned) {
        hi = (1 << (prec - 1)) - 1;
        lo = -hi;
        q0 = int(floor(e * (float(1 << (prec - 1)) / 32768.0) + 0.5));
    } else {
        hi = (1 << prec) - 1;
        lo = 0;
        q0 = int(floor(e * (float(1 << prec) / 65536.0)));
    }
    int best = 0;
    float bestErr = 1e30;
    for (int k = -1; k <= 1; k++) {
        int q = min(max(q0 + k, lo), hi);
        float err = abs(float(unq(q, prec)) - e);
        if (err < bestErr) { bestErr = err; best = q; }
    }
    return best;
}

void fitEnds(out vec3 e0, out vec3 e1) {
    vec3 mean = vec3(0.0);
    vec3 mn = vec3(1e9);
    vec3 mx = vec3(-1e9);
    for (int i = 0; i < 16; i++) { mean += g_u[i]; mn = min(mn, g_u[i]); mx = max(mx, g_u[i]); }
    mean /= 16.0;
    mat3 cov = mat3(0.0);
    for (int i = 0; i < 16; i++) { vec3 d = g_u[i] - mean; cov += outerProduct(d, d); }
    vec3 axis = mx - mn;
    float al = length(axis);
    if (al < 1e-3) { e0 = mean; e1 = mean; return; }
    axis /= al;
    for (int it = 0; it < 4; it++) {
        vec3 r = cov * axis;
        float len = length(r);
        if (len < 1e-3) break;
        axis = r / len;
    }
    float tmin = 1e9;
    float tmax = -1e9;
    for (int i = 0; i < 16; i++) {
        float t = dot(g_u[i] - mean, axis);
        tmin = min(tmin, t);
        tmax = max(tmax, t);
    }
    float lo = kSigned ? -32767.0 : 0.0;
    float hi = kSigned ? 32767.0 : 65535.0;
    e0 = clamp(mean + axis * tmin, lo, hi);
    e1 = clamp(mean + axis * tmax, lo, hi);
    for (int it = 0; it < 2; it++) {
        vec3 d = e1 - e0;
        float len2 = dot(d, d);
        if (len2 < 1e-6) break;
        float A = 0.0;
        float B = 0.0;
        float G = 0.0;
        vec3 s0 = vec3(0.0);
        vec3 s1 = vec3(0.0);
        for (int i = 0; i < 16; i++) {
            float t = dot(g_u[i] - e0, d);
            float w = floor(clamp(t / len2, 0.0, 1.0) * 15.0 + 0.5) / 15.0;
            float a = 1.0 - w;
            A += a * a; B += a * w; G += w * w;
            s0 += a * g_u[i];
            s1 += w * g_u[i];
        }
        float det = A * G - B * B;
        if (abs(det) < 1e-6) break;
        e0 = clamp((G * s0 - B * s1) / det, lo, hi);
        e1 = clamp((A * s1 - B * s0) / det, lo, hi);
    }
}

void finalizeEnds(int mode, ivec3 qa, inout ivec3 qb) {
    if (kBc6Tr[mode] == 1) {
        for (int c = 0; c < 3; c++) {
            int d = kBc6Dlt[mode * 3 + c];
            int lo = -(1 << (d - 1));
            int hi = (1 << (d - 1)) - 1;
            qb[c] = qa[c] + clamp(qb[c] - qa[c], lo, hi);
        }
    }
}

float scoreEnds(ivec3 qa, ivec3 qb, int prec) {
    ivec3 ua = ivec3(unq(qa.x, prec), unq(qa.y, prec), unq(qa.z, prec));
    ivec3 ub = ivec3(unq(qb.x, prec), unq(qb.y, prec), unq(qb.z, prec));
    ivec3 pal[16];
    for (int k = 0; k < 16; k++) {
        int w = kW4[k];
        pal[k] = ivec3(finI(asr(ua.x * (64 - w) + ub.x * w + 32, 6)),
                       finI(asr(ua.y * (64 - w) + ub.y * w + 32, 6)),
                       finI(asr(ua.z * (64 - w) + ub.z * w + 32, 6)));
    }
    float tot = 0.0;
    for (int i = 0; i < 16; i++) {
        float be = 1e30;
        int bk = 0;
        for (int k = 0; k < 16; k++) {
            vec3 d = g_h[i] - vec3(pal[k]);
            float e = dot(d, d);
            if (e < be) { be = e; bk = k; }
        }
        g_idx[i] = bk;
        tot += be;
    }
    return tot;
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    ivec2 imgMax = dtSize - ivec2(1);
    ivec2 bp = bc * 4;
    float scale = kSigned ? (32.0 / 31.0) : (64.0 / 31.0);
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = dtLoad( min(bp + ivec2(x, y), imgMax));
            vec3 h = vec3(halfBits(c.r), halfBits(c.g), halfBits(c.b));
            g_h[y * 4 + x] = h;
            g_u[y * 4 + x] = h * scale;
        }
    }

    vec3 e0;
    vec3 e1;
    fitEnds(e0, e1);

    int bestMode = 10;
    float bestErr = 1e38;
    ivec3 bestA = ivec3(0);
    ivec3 bestB = ivec3(0);
    int bestIdx[16];
    for (int i = 0; i < 16; i++) bestIdx[i] = 0;

    for (int mi = 10; mi < 14; mi++) {
        int prec = kBc6Prec[mi];
        ivec3 qa = ivec3(quantE(e0.x, prec), quantE(e0.y, prec), quantE(e0.z, prec));
        ivec3 qb = ivec3(quantE(e1.x, prec), quantE(e1.y, prec), quantE(e1.z, prec));
        finalizeEnds(mi, qa, qb);
        float err = scoreEnds(qa, qb, prec);
        if (g_idx[0] >= 8) {
            ivec3 t = qa; qa = qb; qb = t;
            finalizeEnds(mi, qa, qb);
            err = scoreEnds(qa, qb, prec);
            if (g_idx[0] >= 8) g_idx[0] = 7;
        }
        if (err < bestErr) {
            bestErr = err; bestMode = mi; bestA = qa; bestB = qb;
            for (int i = 0; i < 16; i++) bestIdx[i] = g_idx[i];
        }
    }

    for (int k = 0; k < 4; k++) g_o[k] = 0u;
    g_op = 0;
    putBits(uint(kBc6Code[bestMode]), 5);
    int v[13];
    for (int i = 0; i < 13; i++) v[i] = 0;
    bool tr = kBc6Tr[bestMode] == 1;
    for (int c = 0; c < 3; c++) {
        v[c * 4 + 0] = bestA[c];
        v[c * 4 + 1] = tr ? (bestB[c] - bestA[c]) : bestB[c];
    }
    int cnt = kBc6Cnt[bestMode];
    for (int f = 0; f < cnt; f++) {
        int d = kBc6Fields[bestMode * 24 + f];
        int var = d >> 8;
        int a = (d >> 4) & 15;
        int b = d & 15;
        int n = abs(a - b) + 1;
        uint uv = uint(v[var]) & 0xFFFFu;
        uint bits = 0u;
        if (a >= b) bits = (uv >> uint(b)) & ((1u << uint(n)) - 1u);
        else for (int k = 0; k < n; k++) bits |= ((uv >> uint(b - k)) & 1u) << uint(k);
        putBits(bits, n);
    }
    for (int i = 0; i < 16; i++) putBits(uint(bestIdx[i]), i == 0 ? 3 : 4);

    int base = dtBase(bc, 4);
    blocks[base + 0] = g_o[0];
    blocks[base + 1] = g_o[1];
    blocks[base + 2] = g_o[2];
    blocks[base + 3] = g_o[3];
}
)GLSL";

} // namespace dt_detail

// Full GLSL source (Vulkan, #version 450) of the encoder or decoder for a format.
#include "vk_astc_glsl.h"

inline std::string vkdt_glsl_source(DtFormat f, bool encoder) {
    static const char* names[] = { "FMT_BC1", "FMT_BC2", "FMT_BC3", "FMT_BC4", "FMT_BC5", "FMT_BC7",
                                   "FMT_BC6H_UF16", "FMT_BC6H_SF16" };
    std::string defs = std::string("#define ") + names[f] + " 1\n" +
                       "#define BLOCK_WORDS " + (dtBlockBytes(f) == 8 ? "2" : "4") + "\n";
    std::string tables;
    const char* body;
    if (f == DT_BC7) {
        defs += "#define BC7_TOPN " + std::to_string(BC7_TOPN) + "\n";
        tables = dt_detail::bc7GlslTables();
        body = encoder ? dt_detail::kBc7Encoder : dt_detail::kBc7Decoder;
    } else if (dtIsFloatFormat(f)) {
        if (f == DT_BC6H_SF16) defs += "#define BC6H_SIGNED 1\n";
        tables = dt_detail::bc7GlslTables() + dt_detail::bc6hGlslTables() + dt_detail::kBc6Shared;
        body = encoder ? dt_detail::kBc6Encoder : dt_detail::kBc6Decoder;
    } else {
        body = encoder ? dt_detail::kEncoder : dt_detail::kDecoder;
    }
    return std::string("#version 450\n") + defs + dt_detail::kCommon + tables + body;
}

// BC blocks -> ASTC 4x4 blocks in one pass: the BC decoder above fills dtTex[16]
// instead of an image, then the ASTC encoder writes the block to an SSBO (binding 2).
inline std::string vkdt_glsl_astc(DtFormat f) {
    std::string src = vkdt_glsl_source(f, false);
    const std::string common = dt_detail::kCommon;
    const size_t at = src.find(common) + common.size();
    src.insert(at, "\nvec4 dtTex[16];\n#undef dtStore\n"
                   "#define dtStore(p, v) dtTex[((p).y & 3) * 4 + ((p).x & 3)] = (v)\n"
                   "#define main dtDecode\n");
    src += "\n#undef main\n"
           "layout(std430, set = 0, binding = 2) writeonly buffer AstcBuffer { uint astc[]; };\n"
           "#define ASTC_ITERS 3\n";
    src += dtIsFloatFormat(f) ? dt_detail::kVkAstcHdr : dt_detail::kVkAstcLdr;
    src += "\nvoid main() { dtDecode(); astcMain(); }\n";
    return src;
}

#ifdef VKDT_DUMP_GLSL_MAIN
// Writes <dir>/<name>_dec.comp and <dir>/<name>_enc.comp for every format.
int main(int argc, char** argv) {
    const char* dir = argc > 1 ? argv[1] : ".";
    for (int f = 0; f < DT_FORMAT_COUNT; f++) {
        for (int e = 0; e < 2; e++) {
            std::string path = std::string(dir) + "/" + dtFormatName((DtFormat)f) + (e ? "_enc.comp" : "_dec.comp");
            FILE* fp = std::fopen(path.c_str(), "wb");
            if (!fp) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); return 1; }
            std::string s = vkdt_glsl_source((DtFormat)f, e != 0);
            std::fwrite(s.data(), 1, s.size(), fp);
            std::fclose(fp);
            std::printf("%s\n", path.c_str());
        }
    }
    for (int f = 0; f < DT_FORMAT_COUNT; f++) {
        char path[1024];
        std::snprintf(path, sizeof path, "%s/%s_astc.comp", dir, dtFormatName((DtFormat)f));
        FILE* fp = std::fopen(path, "wb");
        if (!fp) { std::fprintf(stderr, "cannot write %s\n", path); return 1; }
        std::string src = vkdt_glsl_astc((DtFormat)f);
        std::fwrite(src.data(), 1, src.size(), fp);
        std::fclose(fp);
    }
    return 0;
}
#endif

#endif // VKDT_GLSL_ONLY || VKDT_WITH_GLSL
#ifndef VKDT_GLSL_ONLY

#include <vulkan/vulkan.h>
#include <pthread.h>

#ifndef VKDT_SETS_PER_POOL
#define VKDT_SETS_PER_POOL 64
#endif
#define VKDT_MAX_MIPS 16

// ----------------------------------------------------------------------------
// Format mapping
// ----------------------------------------------------------------------------
inline bool vkdt_is_bc(VkFormat f) {
    return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK;
}

inline bool vkdt_is_srgb(VkFormat f) {
    return f == VK_FORMAT_BC1_RGB_SRGB_BLOCK || f == VK_FORMAT_BC1_RGBA_SRGB_BLOCK ||
           f == VK_FORMAT_BC2_SRGB_BLOCK || f == VK_FORMAT_BC3_SRGB_BLOCK ||
           f == VK_FORMAT_BC7_SRGB_BLOCK;
}

// Returns false for BC formats the shaders cannot handle (BC4/BC5 SNORM).
inline bool vkdt_to_dt(VkFormat f, DtFormat* out) {
    switch (f) {
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: *out = DT_BC1; return true;
        case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: *out = DT_BC2; return true;
        case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: *out = DT_BC3; return true;
        case VK_FORMAT_BC4_UNORM_BLOCK: *out = DT_BC4; return true;
        case VK_FORMAT_BC5_UNORM_BLOCK: *out = DT_BC5; return true;
        case VK_FORMAT_BC6H_UFLOAT_BLOCK: *out = DT_BC6H_UF16; return true;
        case VK_FORMAT_BC6H_SFLOAT_BLOCK: *out = DT_BC6H_SF16; return true;
        case VK_FORMAT_BC7_UNORM_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK: *out = DT_BC7; return true;
        default: return false;
    }
}

// ASTC transcoding, decided by the layer (vkdtc_set_caps) from the driver features.
static int vkdt_astc_ldr = 0, vkdt_astc_hdr = 0;
inline bool vkdt_uses_astc(DtFormat d) { return vkdt_astc_ldr && (!dtIsFloatFormat(d) || vkdt_astc_hdr); }
inline bool vkdt_is_astc(VkFormat f) {
    return f == VK_FORMAT_ASTC_4x4_UNORM_BLOCK || f == VK_FORMAT_ASTC_4x4_SRGB_BLOCK ||
           f == VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK_EXT;
}

// Real format of the image created for an app BC image (UNDEFINED if unsupported).
inline VkFormat vkdt_native_format(VkFormat f) {
    DtFormat d;
    if (!vkdt_to_dt(f, &d)) return VK_FORMAT_UNDEFINED;
    if (vkdt_uses_astc(d)) {
        if (dtIsFloatFormat(d)) return VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK_EXT;
        return vkdt_is_srgb(f) ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    }
    if (dtIsFloatFormat(d)) return VK_FORMAT_R16G16B16A16_SFLOAT;
    return vkdt_is_srgb(f) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
}

// View format used by the shaders for imageStore/imageLoad (sRGB images use a UNORM view).
inline VkFormat vkdt_storage_format(VkFormat f) {
    VkFormat n = vkdt_native_format(f);
    if (n == VK_FORMAT_ASTC_4x4_SRGB_BLOCK) return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    return n == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : n;
}

// ----------------------------------------------------------------------------
// Query patches
// ----------------------------------------------------------------------------
inline void vkdt_patch_features(VkPhysicalDeviceFeatures* f) { f->textureCompressionBC = VK_TRUE; }
// The real driver does not know BC: clear the flag before vkCreateDevice.
inline void vkdt_strip_features(VkPhysicalDeviceFeatures* f) { f->textureCompressionBC = VK_FALSE; }

inline void vkdt_patch_format_props(VkFormat f, VkFormatProperties* p) {
    if (!vkdt_is_bc(f)) return;
    DtFormat d;
    if (!vkdt_to_dt(f, &d)) { p->linearTilingFeatures = p->optimalTilingFeatures = p->bufferFeatures = 0; return; }
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    p->linearTilingFeatures = 0;
    p->bufferFeatures = 0;
}

// ----------------------------------------------------------------------------
// Device state (no C++ standard library: plain structs, calloc and pthread, so the
// shim does not depend on any libc++ ABI)
// ----------------------------------------------------------------------------
#define VKDT_BUCKETS 1024   // power of two; chained hash tables

struct VkdtImage {
    VkdtImage*        next;
    uint64_t          key;
    VkFormat          origFormat;
    DtFormat          dt;
    VkImageUsageFlags origUsage;
    VkExtent3D        extent;
    uint32_t          mips, layers;
    VkImageView       mipView[VKDT_MAX_MIPS];   // 2D_ARRAY storage views, created lazily
};

// Device-local buffer receiving ASTC blocks; owned by one command buffer.
struct VkdtScratch {
    VkdtScratch*   next;
    VkBuffer       buf;
    VkDeviceMemory mem;
    VkDeviceSize   size, used;
};

struct VkdtCmdPools {
    VkdtScratch*     scratch;
    VkdtCmdPools*    next;
    VkCommandBuffer  cmd;
    VkDescriptorPool* pools;
    uint32_t         count, cap;
    uint32_t         cur;      // pool currently being filled
    uint32_t         used;     // sets allocated from pools[cur]
};

// Must match the push_constant block in the shaders (32 bytes).
struct VkdtPC {
    uint32_t offX, offY, w, h;                       // region in texels (inside the mip)
    uint32_t bufOffsetWords, blocksPerRow, blocksPerLayer, baseLayer;
};

#define VKDT_FUNCS(X) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) \
    X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateComputePipelines) X(DestroyPipeline) X(CreateImageView) X(DestroyImageView) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(ResetDescriptorPool) \
    X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CmdBindPipeline) \
    X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch) X(CmdPipelineBarrier) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) \
    X(FreeMemory) X(BindBufferMemory) X(CmdCopyBufferToImage)

struct VkdtDevice {
    VkDevice dev;
#define X(n) PFN_vk##n n;
    VKDT_FUNCS(X)
#undef X
    VkDescriptorSetLayout setLayout;     // 0: SSBO, 1: storage image 2D_ARRAY
    VkPipelineLayout      pipeLayout;
    VkPipeline            pipe[DT_FORMAT_COUNT][2];   // [format][0 = decoder, 1 = encoder]
    pthread_mutex_t       lock;
    VkdtImage*            images[VKDT_BUCKETS];
    VkdtCmdPools*         cmds[VKDT_BUCKETS];
};

struct VkdtLock {
    pthread_mutex_t* m;
    explicit VkdtLock(pthread_mutex_t* mm) : m(mm) { pthread_mutex_lock(m); }
    ~VkdtLock() { pthread_mutex_unlock(m); }
};

inline uint64_t vkdt_key(VkImage i) { return (uint64_t)i; }

inline uint32_t vkdt_hash(uint64_t k) {
    k ^= k >> 33; k *= 0xff51afd7ed558ccdULL; k ^= k >> 33;
    return (uint32_t)k & (VKDT_BUCKETS - 1);
}

// Caller holds d->lock.
inline VkdtImage* vkdt_image_find(VkdtDevice* d, uint64_t key) {
    for (VkdtImage* t = d->images[vkdt_hash(key)]; t; t = t->next)
        if (t->key == key) return t;
    return nullptr;
}

// Caller holds d->lock. Returns the node of `cmd` (created on demand).
inline VkdtCmdPools* vkdt_cmd_pools(VkdtDevice* d, VkCommandBuffer cmd, bool create) {
    uint32_t h = vkdt_hash((uint64_t)(uintptr_t)cmd);
    for (VkdtCmdPools* p = d->cmds[h]; p; p = p->next)
        if (p->cmd == cmd) return p;
    if (!create) return nullptr;
    VkdtCmdPools* p = (VkdtCmdPools*)calloc(1, sizeof *p);
    if (!p) return nullptr;
    p->cmd = cmd;
    p->next = d->cmds[h];
    d->cmds[h] = p;
    return p;
}

inline VkResult vkdt_device_create(VkdtDevice** out, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    VkdtDevice* d = (VkdtDevice*)calloc(1, sizeof *d);
    if (!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
    d->dev = dev;
    pthread_mutex_init(&d->lock, nullptr);
    bool ok = true;
#define X(n) d->n = (PFN_vk##n)gdpa(dev, "vk" #n); \
             if (!d->n) { std::fprintf(stderr, "[vkdt] missing vk%s\n", #n); ok = false; }
    VKDT_FUNCS(X)
#undef X
    if (!ok) { pthread_mutex_destroy(&d->lock); free(d); return VK_ERROR_INITIALIZATION_FAILED; }

    VkDescriptorSetLayoutBinding b[3] = {};
    b[2].binding = 2; b[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    b[2].descriptorCount = 1; b[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[0].binding = 0; b[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    b[0].descriptorCount = 1; b[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[1].binding = 1; b[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[1].descriptorCount = 1; b[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    sl.bindingCount = 3; sl.pBindings = b;
    VkResult r = d->CreateDescriptorSetLayout(dev, &sl, nullptr, &d->setLayout);
    if (r != VK_SUCCESS) { pthread_mutex_destroy(&d->lock); free(d); return r; }

    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkdtPC) };
    VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pl.setLayoutCount = 1; pl.pSetLayouts = &d->setLayout;
    pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pcr;
    r = d->CreatePipelineLayout(dev, &pl, nullptr, &d->pipeLayout);
    if (r != VK_SUCCESS) {
        d->DestroyDescriptorSetLayout(dev, d->setLayout, nullptr);
        pthread_mutex_destroy(&d->lock); free(d);
        return r;
    }
    *out = d;
    return VK_SUCCESS;
}

inline void vkdt_scratch_free(VkdtDevice* d, VkdtCmdPools* p) {
    while (p->scratch) {
        VkdtScratch* s = p->scratch;
        p->scratch = s->next;
        d->DestroyBuffer(d->dev, s->buf, nullptr);
        d->FreeMemory(d->dev, s->mem, nullptr);
        free(s);
    }
}

// Returns a range of `bytes` usable until the command buffer is reset or freed.
inline bool vkdt_scratch_alloc(VkdtDevice* d, VkCommandBuffer cmd, VkDeviceSize bytes,
                               VkBuffer* buf, VkDeviceSize* off) {
    VkdtLock g(&d->lock);
    VkdtCmdPools* p = vkdt_cmd_pools(d, cmd, true);
    if (!p) return false;
    const VkDeviceSize need = (bytes + 255) & ~VkDeviceSize(255);   // max SSBO offset alignment
    VkdtScratch* s = p->scratch;
    while (s && s->size - s->used < need) s = s->next;
    if (!s) {
        s = (VkdtScratch*)calloc(1, sizeof *s);
        if (!s) return false;
        s->size = need > (4u << 20) ? need : (4u << 20);
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = s->size;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (d->CreateBuffer(d->dev, &bi, nullptr, &s->buf) != VK_SUCCESS) { free(s); return false; }
        VkMemoryRequirements mr;
        d->GetBufferMemoryRequirements(d->dev, s->buf, &mr);
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = (uint32_t)__builtin_ctz(mr.memoryTypeBits);   // first allowed type
        if (d->AllocateMemory(d->dev, &ai, nullptr, &s->mem) != VK_SUCCESS ||
            d->BindBufferMemory(d->dev, s->buf, s->mem, 0) != VK_SUCCESS) {
            d->DestroyBuffer(d->dev, s->buf, nullptr);
            if (s->mem) d->FreeMemory(d->dev, s->mem, nullptr);
            free(s);
            return false;
        }
        s->next = p->scratch;
        p->scratch = s;
    }
    *buf = s->buf; *off = s->used;
    s->used += need;
    return true;
}

// The device must be idle.
inline void vkdt_device_destroy(VkdtDevice* d) {
    if (!d) return;
    for (uint32_t i = 0; i < VKDT_BUCKETS; i++) {
        for (VkdtImage* t = d->images[i]; t;) {
            VkdtImage* n = t->next;
            for (uint32_t m = 0; m < VKDT_MAX_MIPS; m++)
                if (t->mipView[m]) d->DestroyImageView(d->dev, t->mipView[m], nullptr);
            free(t); t = n;
        }
        for (VkdtCmdPools* p = d->cmds[i]; p;) {
            VkdtCmdPools* n = p->next;
            for (uint32_t k = 0; k < p->count; k++) d->DestroyDescriptorPool(d->dev, p->pools[k], nullptr);
            vkdt_scratch_free(d, p);
            free(p->pools); free(p); p = n;
        }
    }
    for (int f = 0; f < DT_FORMAT_COUNT; f++)
        for (int e = 0; e < 2; e++)
            if (d->pipe[f][e]) d->DestroyPipeline(d->dev, d->pipe[f][e], nullptr);
    d->DestroyPipelineLayout(d->dev, d->pipeLayout, nullptr);
    d->DestroyDescriptorSetLayout(d->dev, d->setLayout, nullptr);
    pthread_mutex_destroy(&d->lock);
    free(d);
}

// spv: compiled SPIR-V of the shader from vkdt_glsl_source(f, encoder).
inline VkResult vkdt_set_shader(VkdtDevice* d, DtFormat f, bool encoder, const uint32_t* spv, size_t bytes) {
    VkShaderModuleCreateInfo mi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mi.codeSize = bytes; mi.pCode = spv;
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = d->CreateShaderModule(d->dev, &mi, nullptr, &m);
    if (r != VK_SUCCESS) return r;
    VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = m;
    ci.stage.pName = "main";
    ci.layout = d->pipeLayout;
    VkPipeline p = VK_NULL_HANDLE;
    r = d->CreateComputePipelines(d->dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
    d->DestroyShaderModule(d->dev, m, nullptr);
    if (r != VK_SUCCESS) return r;
    VkPipeline& slot = d->pipe[f][encoder ? 1 : 0];
    if (slot) d->DestroyPipeline(d->dev, slot, nullptr);
    slot = p;
    return VK_SUCCESS;
}

// Loads <dir>/<name>_dec.spv and <dir>/<name>_enc.spv for every format. Returns how many were loaded.
inline int vkdt_load_spirv_dir(VkdtDevice* d, const char* dir) {
    int loaded = 0;
    for (int f = 0; f < DT_FORMAT_COUNT; f++) {
        const bool astc = vkdt_uses_astc((DtFormat)f);
        for (int e = 0; e < (astc ? 1 : 2); e++) {   // ASTC images cannot be re-encoded to BC
            char path[1024];
            std::snprintf(path, sizeof path, "%s/%s%s", dir, dtFormatName((DtFormat)f),
                          e ? "_enc.spv" : astc ? "_astc.spv" : "_dec.spv");
            FILE* fp = std::fopen(path, "rb");
            if (!fp) continue;
            std::fseek(fp, 0, SEEK_END);
            long sz = std::ftell(fp);
            std::fseek(fp, 0, SEEK_SET);
            bool ok = false;
            if (sz > 0) {
                uint32_t* buf = (uint32_t*)malloc((size_t(sz) + 3) & ~size_t(3));
                if (buf && std::fread(buf, 1, size_t(sz), fp) == size_t(sz) &&
                    vkdt_set_shader(d, (DtFormat)f, e != 0, buf, size_t(sz)) == VK_SUCCESS) ok = true;
                free(buf);
            }
            std::fclose(fp);
            if (ok) loaded++; else std::fprintf(stderr, "[vkdt] failed to load %s\n", path);
        }
    }
    return loaded;
}

// ----------------------------------------------------------------------------
// Resource patches
// ----------------------------------------------------------------------------
// Buffers used as copy source/destination must also be bindable as SSBOs.
inline void vkdt_patch_buffer_ci(VkBufferCreateInfo* ci) {
    if (ci->usage & (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        ci->usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
}

// Fills `out` from `in`. Returns false if the format is a BC format we cannot emulate
// (the hook should then return VK_ERROR_FORMAT_NOT_SUPPORTED).
// If the pNext chain has a VkImageFormatListCreateInfo listing BC formats, the hook must
// rewrite it (use vkdt_native_format on each entry); this function does not touch pNext.
inline bool vkdt_patch_image_ci(const VkImageCreateInfo* in, VkImageCreateInfo* out) {
    *out = *in;
    if (!vkdt_is_bc(in->format)) return true;
    VkFormat n = vkdt_storage_format(in->format);   // image itself is always the UNORM/float format
    if (n == VK_FORMAT_UNDEFINED) return false;
    out->format = n;
    if (!vkdt_is_astc(n)) out->usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    out->flags &= ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    // App views may use the SRGB variant (sampling decodes sRGB): that needs a mutable-format image.
    // The app's views are restricted to SAMPLED usage (see vkdt_patch_view_ci), so no EXTENDED_USAGE needed.
    if (n == VK_FORMAT_R8G8B8A8_UNORM || (n == VK_FORMAT_ASTC_4x4_UNORM_BLOCK && vkdt_is_srgb(in->format)))
        out->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    return true;
}

inline void vkdt_track_image(VkdtDevice* d, VkImage img, const VkImageCreateInfo* orig) {
    DtFormat dt;
    if (!vkdt_is_bc(orig->format) || !vkdt_to_dt(orig->format, &dt)) return;
    VkdtLock g(&d->lock);
    uint64_t key = vkdt_key(img);
    VkdtImage* t = vkdt_image_find(d, key);
    if (!t) {
        t = (VkdtImage*)calloc(1, sizeof *t);
        if (!t) return;
        uint32_t h = vkdt_hash(key);
        t->next = d->images[h];
        d->images[h] = t;
    }
    t->key = key; t->origFormat = orig->format; t->dt = dt; t->origUsage = orig->usage;
    t->extent = orig->extent; t->mips = orig->mipLevels; t->layers = orig->arrayLayers;
}

inline void vkdt_untrack_image(VkdtDevice* d, VkImage img) {
    VkdtLock g(&d->lock);
    uint64_t key = vkdt_key(img);
    VkdtImage** pp = &d->images[vkdt_hash(key)];
    for (; *pp; pp = &(*pp)->next) {
        if ((*pp)->key != key) continue;
        VkdtImage* t = *pp;
        *pp = t->next;
        for (uint32_t m = 0; m < VKDT_MAX_MIPS; m++)
            if (t->mipView[m]) d->DestroyImageView(d->dev, t->mipView[m], nullptr);
        free(t);
        return;
    }
}

inline VkComponentSwizzle vkdt_fix_rgb_alpha(VkComponentSwizzle s, VkComponentSwizzle ident) {
    if (s == VK_COMPONENT_SWIZZLE_IDENTITY) s = ident;
    return s == VK_COMPONENT_SWIZZLE_A ? VK_COMPONENT_SWIZZLE_ONE : s;
}

// Returns true if the image is an emulated BC image (then `out`/`usage` must be used for the
// real vkCreateImageView call; `usage` must stay alive during that call).
inline bool vkdt_patch_view_ci(VkdtDevice* d, const VkImageViewCreateInfo* in,
                               VkImageViewCreateInfo* out, VkImageViewUsageCreateInfo* usage) {
    *out = *in;
    VkdtLock g(&d->lock);
    const VkdtImage* t = vkdt_image_find(d, vkdt_key(in->image));
    if (!t) return false;
    out->format = vkdt_native_format(in->format);
    // BC1_RGB has no alpha: the decoder writes alpha 0 for punch-through texels, so force alpha to 1.
    if (in->format == VK_FORMAT_BC1_RGB_UNORM_BLOCK || in->format == VK_FORMAT_BC1_RGB_SRGB_BLOCK) {
        out->components.r = vkdt_fix_rgb_alpha(in->components.r, VK_COMPONENT_SWIZZLE_R);
        out->components.g = vkdt_fix_rgb_alpha(in->components.g, VK_COMPONENT_SWIZZLE_G);
        out->components.b = vkdt_fix_rgb_alpha(in->components.b, VK_COMPONENT_SWIZZLE_B);
        out->components.a = VK_COMPONENT_SWIZZLE_ONE;
    }
    // App views must not inherit STORAGE usage (an SRGB view cannot be a storage view).
    bool appHasUsage = false;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)in->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) appHasUsage = true;
    if (!appHasUsage && (t->origUsage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
        *usage = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
        usage->pNext = in->pNext;
        usage->usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        out->pNext = usage;
    }
    return true;
}

// ----------------------------------------------------------------------------
// Descriptor sets: pools per command buffer, reset when the command buffer is reset
// ----------------------------------------------------------------------------
inline void vkdt_cmd_reset(VkdtDevice* d, VkCommandBuffer cmd) {
    VkdtLock g(&d->lock);
    VkdtCmdPools* p = vkdt_cmd_pools(d, cmd, false);
    if (!p) return;
    for (uint32_t k = 0; k < p->count; k++) d->ResetDescriptorPool(d->dev, p->pools[k], 0);
    p->cur = 0; p->used = 0;
    for (VkdtScratch* s = p->scratch; s; s = s->next) s->used = 0;
}

inline void vkdt_cmd_free(VkdtDevice* d, VkCommandBuffer cmd) {
    VkdtLock g(&d->lock);
    VkdtCmdPools** pp = &d->cmds[vkdt_hash((uint64_t)(uintptr_t)cmd)];
    for (; *pp; pp = &(*pp)->next) {
        if ((*pp)->cmd != cmd) continue;
        VkdtCmdPools* p = *pp;
        *pp = p->next;
        for (uint32_t k = 0; k < p->count; k++) d->DestroyDescriptorPool(d->dev, p->pools[k], nullptr);
        vkdt_scratch_free(d, p);
        free(p->pools); free(p);
        return;
    }
}

// view != null: decode/encode on an image; otherwise `out` receives ASTC blocks.
inline VkDescriptorSet vkdt_acquire_set(VkdtDevice* d, VkCommandBuffer cmd, VkBuffer buf, VkImageView view,
                                        const VkDescriptorBufferInfo* out = nullptr) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    {
        VkdtLock g(&d->lock);
        VkdtCmdPools* cp = vkdt_cmd_pools(d, cmd, true);
        if (!cp) return VK_NULL_HANDLE;
        if (cp->count == 0 || cp->used >= VKDT_SETS_PER_POOL) {
            if (cp->count != 0) { cp->cur++; cp->used = 0; }
            if (cp->cur >= cp->count) {
                VkDescriptorPoolSize ps[2] = {
                    { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * VKDT_SETS_PER_POOL },
                    { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  VKDT_SETS_PER_POOL } };
                VkDescriptorPoolCreateInfo pi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
                pi.maxSets = VKDT_SETS_PER_POOL; pi.poolSizeCount = 2; pi.pPoolSizes = ps;
                VkDescriptorPool np = VK_NULL_HANDLE;
                if (d->CreateDescriptorPool(d->dev, &pi, nullptr, &np) != VK_SUCCESS) return VK_NULL_HANDLE;
                if (cp->count == cp->cap) {
                    uint32_t nc = cp->cap ? cp->cap * 2 : 4;
                    VkDescriptorPool* arr = (VkDescriptorPool*)realloc(cp->pools, nc * sizeof *arr);
                    if (!arr) { d->DestroyDescriptorPool(d->dev, np, nullptr); return VK_NULL_HANDLE; }
                    cp->pools = arr; cp->cap = nc;
                }
                cp->pools[cp->count++] = np;
            }
        }
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = cp->pools[cp->cur]; ai.descriptorSetCount = 1; ai.pSetLayouts = &d->setLayout;
        if (d->AllocateDescriptorSets(d->dev, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
        cp->used++;
    }
    VkDescriptorBufferInfo bi = { buf, 0, VK_WHOLE_SIZE };
    VkDescriptorImageInfo  ii = { VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[2] = {};
    w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[0].dstSet = set; w[0].dstBinding = 0;
    w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[0].pBufferInfo = &bi;
    w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[1].dstSet = set; w[1].dstBinding = 1;
    w[1].descriptorCount = 1; w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[1].pImageInfo = &ii;
    if (out) {
        w[1].dstBinding = 2; w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[1].pImageInfo = nullptr; w[1].pBufferInfo = out;
    }
    d->UpdateDescriptorSets(d->dev, 2, w, 0, nullptr);
    return set;
}

// ----------------------------------------------------------------------------
// Dispatch
// ----------------------------------------------------------------------------
inline VkImageView vkdt_mip_view(VkdtDevice* d, VkImage image, uint32_t mip) {
    if (mip >= VKDT_MAX_MIPS) return VK_NULL_HANDLE;
    VkdtLock g(&d->lock);
    VkdtImage* tp = vkdt_image_find(d, vkdt_key(image));
    if (!tp) return VK_NULL_HANDLE;
    VkdtImage& t = *tp;
    if (t.mipView[mip]) return t.mipView[mip];
    VkImageViewUsageCreateInfo u = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
    u.usage = VK_IMAGE_USAGE_STORAGE_BIT;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.pNext = &u;
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = vkdt_storage_format(t.origFormat);
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, t.layers };
    VkImageView v = VK_NULL_HANDLE;
    if (d->CreateImageView(d->dev, &vi, nullptr, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    t.mipView[mip] = v;
    return v;
}

inline uint32_t vkdt_cdiv(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// BC buffer -> compute -> ASTC blocks in scratch -> vkCmdCopyBufferToImage.
// The image stays in the app's layout, so no image barriers are needed.
inline void vkdt_run_astc(VkdtDevice* d, VkCommandBuffer cmd, const VkdtImage& im, VkImage image,
                          VkImageLayout layout, VkBuffer src, uint32_t n, const VkBufferImageCopy* regions) {
    VkMemoryBarrier in = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    in.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    in.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &in, 0, nullptr, 0, nullptr);
    d->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, d->pipe[im.dt][0]);

    for (uint32_t i = 0; i < n; i++) {
        const VkBufferImageCopy& r = regions[i];
        const uint32_t mip = r.imageSubresource.mipLevel, layers = r.imageSubresource.layerCount;
        uint32_t mw = im.extent.width  >> mip; if (!mw) mw = 1;
        uint32_t mh = im.extent.height >> mip; if (!mh) mh = 1;
        const uint32_t ox = uint32_t(r.imageOffset.x), oy = uint32_t(r.imageOffset.y);
        if (ox >= mw || oy >= mh) continue;
        const uint32_t rowTexels = r.bufferRowLength   ? r.bufferRowLength   : r.imageExtent.width;
        const uint32_t imgTexels = r.bufferImageHeight ? r.bufferImageHeight : r.imageExtent.height;
        VkdtPC pc;
        pc.offX = 0; pc.offY = 0;
        pc.w = r.imageExtent.width  < mw - ox ? r.imageExtent.width  : mw - ox;
        pc.h = r.imageExtent.height < mh - oy ? r.imageExtent.height : mh - oy;
        pc.bufOffsetWords = uint32_t(r.bufferOffset / 4);
        pc.blocksPerRow   = vkdt_cdiv(rowTexels, 4);
        pc.blocksPerLayer = pc.blocksPerRow * vkdt_cdiv(imgTexels, 4);
        pc.baseLayer      = 0;
        const uint32_t nx = vkdt_cdiv(pc.w, 4), ny = vkdt_cdiv(pc.h, 4);

        VkDescriptorBufferInfo out = { VK_NULL_HANDLE, 0, VkDeviceSize(nx) * ny * layers * 16 };
        if (!vkdt_scratch_alloc(d, cmd, out.range, &out.buffer, &out.offset)) {
            std::fprintf(stderr, "[vkdt] ASTC scratch allocation failed\n"); continue;
        }
        VkDescriptorSet set = vkdt_acquire_set(d, cmd, src, VK_NULL_HANDLE, &out);
        if (!set) { std::fprintf(stderr, "[vkdt] descriptor allocation failed\n"); continue; }
        d->CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, d->pipeLayout, 0, 1, &set, 0, nullptr);
        d->CmdPushConstants(cmd, d->pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        d->CmdDispatch(cmd, vkdt_cdiv(nx, 8), vkdt_cdiv(ny, 8), layers);

        VkBufferMemoryBarrier bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        bb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        bb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bb.buffer = out.buffer; bb.offset = out.offset; bb.size = out.range;
        d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, nullptr, 1, &bb, 0, nullptr);
        VkBufferImageCopy c = r;
        c.bufferOffset = out.offset; c.bufferRowLength = 0; c.bufferImageHeight = 0;
        c.imageExtent.width = pc.w; c.imageExtent.height = pc.h;
        d->CmdCopyBufferToImage(cmd, out.buffer, image, layout, 1, &c);
    }
}

// encoder = false: buffer(BC blocks) -> image.  encoder = true: image -> buffer(BC blocks).
// Returns false if `image` is not an emulated BC image (caller must pass the call to the driver).
inline bool vkdt_run(VkdtDevice* d, VkCommandBuffer cmd, VkImage image, VkImageLayout layout,
                     VkBuffer buffer, uint32_t n, const VkBufferImageCopy* regions, bool encoder) {
    VkdtImage im;
    {
        VkdtLock g(&d->lock);
        const VkdtImage* t = vkdt_image_find(d, vkdt_key(image));
        if (!t) return false;
        im = *t;
    }
    if (std::getenv("VKDT_SKIP_DECODE")) return true;
    VkPipeline pipe = d->pipe[im.dt][encoder ? 1 : 0];
    if (!pipe) {
        std::fprintf(stderr, "[vkdt] no %s shader loaded for %s\n", encoder ? "encoder" : "decoder", dtFormatName(im.dt));
        return true;
    }

    if (!encoder && vkdt_uses_astc(im.dt)) {
        vkdt_run_astc(d, cmd, im, image, layout, buffer, n, regions);
        return true;
    }

    // Make the source buffer contents visible (decode) / the destination buffer free to write (encode).
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    if (!encoder) {
        mb.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    } else {
        mb.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    const uint32_t bb = uint32_t(dtBlockBytes(im.dt));
    (void)bb;
    for (uint32_t i = 0; i < n; i++) {
        const VkBufferImageCopy& r = regions[i];
        const uint32_t mip = r.imageSubresource.mipLevel;
        VkImageView view = vkdt_mip_view(d, image, mip);
        if (!view) { std::fprintf(stderr, "[vkdt] cannot create storage view (mip %u)\n", mip); continue; }

        uint32_t mw = im.extent.width  >> mip; if (!mw) mw = 1;
        uint32_t mh = im.extent.height >> mip; if (!mh) mh = 1;
        const uint32_t ox = uint32_t(r.imageOffset.x), oy = uint32_t(r.imageOffset.y);
        if (ox >= mw || oy >= mh) continue;

        const uint32_t rowTexels = r.bufferRowLength   ? r.bufferRowLength   : r.imageExtent.width;
        const uint32_t imgTexels = r.bufferImageHeight ? r.bufferImageHeight : r.imageExtent.height;
        VkdtPC pc;
        pc.offX = ox; pc.offY = oy;
        pc.w = r.imageExtent.width  < mw - ox ? r.imageExtent.width  : mw - ox;
        pc.h = r.imageExtent.height < mh - oy ? r.imageExtent.height : mh - oy;
        pc.bufOffsetWords = uint32_t(r.bufferOffset / 4);
        pc.blocksPerRow   = vkdt_cdiv(rowTexels, 4);
        pc.blocksPerLayer = pc.blocksPerRow * vkdt_cdiv(imgTexels, 4);
        pc.baseLayer      = r.imageSubresource.baseArrayLayer;

        VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        ib.image = image;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1,
                                r.imageSubresource.baseArrayLayer, r.imageSubresource.layerCount };

        // app layout -> GENERAL
        ib.oldLayout = layout; ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcAccessMask = encoder ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.dstAccessMask = encoder ? VK_ACCESS_SHADER_READ_BIT   : VK_ACCESS_SHADER_WRITE_BIT;
        d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &ib);

        VkDescriptorSet set = vkdt_acquire_set(d, cmd, buffer, view);
        if (!set) { std::fprintf(stderr, "[vkdt] descriptor allocation failed\n"); }
        else {
            d->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            d->CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, d->pipeLayout, 0, 1, &set, 0, nullptr);
            d->CmdPushConstants(cmd, d->pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            d->CmdDispatch(cmd, vkdt_cdiv(vkdt_cdiv(pc.w, 4), 8), vkdt_cdiv(vkdt_cdiv(pc.h, 4), 8),
                           r.imageSubresource.layerCount);
        }

        // GENERAL -> app layout
        ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL; ib.newLayout = layout;
        ib.srcAccessMask = encoder ? 0 : VK_ACCESS_SHADER_WRITE_BIT;
        ib.dstAccessMask = encoder ? VK_ACCESS_TRANSFER_READ_BIT
                                   : (VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
        d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0, 0, nullptr, 0, nullptr, 1, &ib);
    }

    if (encoder) {   // make the written blocks visible to later transfer / host / shader reads
        VkMemoryBarrier ob = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        ob.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        ob.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        d->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 1, &ob, 0, nullptr, 0, nullptr);
    }
    return true;
}

// vkCmdCopyBufferToImage hook body. Returns false -> pass the call to the driver.
inline bool vkdt_cmd_copy_buffer_to_image(VkdtDevice* d, VkCommandBuffer cmd, VkBuffer src, VkImage dst,
                                          VkImageLayout dstLayout, uint32_t n, const VkBufferImageCopy* regions) {
    return vkdt_run(d, cmd, dst, dstLayout, src, n, regions, false);
}

// vkCmdCopyImageToBuffer hook body. Returns false -> pass the call to the driver.
inline bool vkdt_cmd_copy_image_to_buffer(VkdtDevice* d, VkCommandBuffer cmd, VkImage src, VkImageLayout srcLayout,
                                          VkBuffer dst, uint32_t n, const VkBufferImageCopy* regions) {
    return vkdt_run(d, cmd, src, srcLayout, dst, n, regions, true);
}

// ----------------------------------------------------------------------------
// C API (for plain-C code such as vulkan_wsi_x11.h). Compile ONE .cpp with
//   #define VKDT_C_API_IMPL
//   #include "vk_desktop_texture.h"
// and include vk_desktop_texture_c.h from the C side. Single device only.
// ----------------------------------------------------------------------------
#ifdef VKDT_C_API_IMPL

#include "vk_desktop_texture_c.h"

#ifndef VKDT_DEFAULT_SHADER_DIR
#define VKDT_DEFAULT_SHADER_DIR "."
#endif

static VkdtDevice*      g_vkdt = nullptr;
static volatile int     g_vkdt_refs = 0;
static volatile int g_vkdt_cmds_used = 0;

static const char* vkdtc_shader_dir() {
    const char* e = std::getenv("VKDT_SHADER_DIR");
    return (e && *e) ? e : VKDT_DEFAULT_SHADER_DIR;
}

static bool vkdtc_cpu_supported_dt(DtFormat dt) {
    return dt == DT_BC1 || dt == DT_BC2 || dt == DT_BC3;
}

static uint8_t vkdtc_cpu_u8(float v) {
    int i = int(v * 255.0f + 0.5f);
    return uint8_t(i < 0 ? 0 : (i > 255 ? 255 : i));
}

static void vkdtc_cpu_unpack565(uint32_t c, float rgb[3]) {
    rgb[0] = float((c >> 11) & 31u) / 31.0f;
    rgb[1] = float((c >> 5) & 63u) / 63.0f;
    rgb[2] = float(c & 31u) / 31.0f;
}

static uint8_t vkdtc_cpu_bc4_alpha(uint32_t w0, uint32_t w1, int px) {
    uint32_t a0 = w0 & 255u, a1 = (w0 >> 8) & 255u;
    uint32_t lo = (w0 >> 16) | (w1 << 16);
    uint32_t hi = w1 >> 16;
    int pos = 3 * px;
    uint32_t idx;
    if (pos + 3 <= 32) idx = (lo >> uint32_t(pos)) & 7u;
    else if (pos >= 32) idx = (hi >> uint32_t(pos - 32)) & 7u;
    else idx = ((lo >> 30u) | (hi << 2u)) & 7u;
    float v;
    if (idx == 0u) v = float(a0);
    else if (idx == 1u) v = float(a1);
    else if (a0 > a1) v = (float(8u - idx) * float(a0) + float(idx - 1u) * float(a1)) / 7.0f;
    else if (idx == 6u) v = 0.0f;
    else if (idx == 7u) v = 255.0f;
    else v = (float(6u - idx) * float(a0) + float(idx - 1u) * float(a1)) / 5.0f;
    return vkdtc_cpu_u8(v / 255.0f);
}

static void vkdtc_cpu_decode_block(DtFormat dt, const uint8_t* src, uint8_t out[16][4]) {
    const uint8_t* color = src;
    const uint8_t* alpha = nullptr;
    if (dt == DT_BC1) color = src;
    else if (dt == DT_BC2) alpha = src, color = src + 8;
    else if (dt == DT_BC3) alpha = src, color = src + 8;

    uint32_t c0 = uint32_t(color[0]) | (uint32_t(color[1]) << 8);
    uint32_t c1 = uint32_t(color[2]) | (uint32_t(color[3]) << 8);
    uint32_t cbits = uint32_t(color[4]) | (uint32_t(color[5]) << 8) |
                     (uint32_t(color[6]) << 16) | (uint32_t(color[7]) << 24);
    float p0[3], p1[3], pal[4][3];
    vkdtc_cpu_unpack565(c0, p0);
    vkdtc_cpu_unpack565(c1, p1);
    for (int k = 0; k < 3; k++) {
        pal[0][k] = p0[k];
        pal[1][k] = p1[k];
        if (dt != DT_BC1 || c0 > c1) {
            pal[2][k] = (2.0f * p0[k] + p1[k]) / 3.0f;
            pal[3][k] = (p0[k] + 2.0f * p1[k]) / 3.0f;
        } else {
            pal[2][k] = (p0[k] + p1[k]) * 0.5f;
            pal[3][k] = 0.0f;
        }
    }
    bool punch = (dt == DT_BC1 && c0 <= c1);
    for (int px = 0; px < 16; px++) {
        uint32_t code = (cbits >> uint32_t(2 * px)) & 3u;
        for (int k = 0; k < 3; k++) out[px][k] = vkdtc_cpu_u8(pal[code][k]);
        if (dt == DT_BC1) {
            out[px][3] = (punch && code == 3u) ? 0u : 255u;
        } else if (dt == DT_BC2) {
            uint32_t aw = (px < 8) ? (uint32_t(alpha[0]) | (uint32_t(alpha[1]) << 8) | (uint32_t(alpha[2]) << 16) | (uint32_t(alpha[3]) << 24))
                                   : (uint32_t(alpha[4]) | (uint32_t(alpha[5]) << 8) | (uint32_t(alpha[6]) << 16) | (uint32_t(alpha[7]) << 24));
            uint32_t nib = (aw >> uint32_t(4 * (px & 7))) & 15u;
            out[px][3] = uint8_t(nib * 17u);
        } else {
            uint32_t w0 = uint32_t(alpha[0]) | (uint32_t(alpha[1]) << 8) | (uint32_t(alpha[2]) << 16) | (uint32_t(alpha[3]) << 24);
            uint32_t w1 = uint32_t(alpha[4]) | (uint32_t(alpha[5]) << 8) | (uint32_t(alpha[6]) << 16) | (uint32_t(alpha[7]) << 24);
            out[px][3] = vkdtc_cpu_bc4_alpha(w0, w1, px);
        }
    }
}

extern "C" {

// 1 if emulation is enabled and every decoder SPIR-V file exists. Encoders are optional.
int vkdtc_available(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    const char* off = std::getenv("VKDT_DISABLE");
    if (off && *off && *off != '0') return cached = 0;
    for (int f = 0; f < DT_FORMAT_COUNT; f++) {
        char p[1024];
        std::snprintf(p, sizeof p, "%s/%s_dec.spv", vkdtc_shader_dir(), dtFormatName((DtFormat)f));
        FILE* fp = std::fopen(p, "rb");
        if (!fp) {
            if (std::getenv("VULKAN_DEBUG"))
                std::fprintf(stderr, "[vkdt] BC emulation disabled: missing %s\n", p);
            return cached = 0;
        }
        std::fclose(fp);
    }
    return cached = 1;
}

int      vkdtc_is_bc(VkFormat f)          { return vkdt_is_bc(f) ? 1 : 0; }
VkFormat vkdtc_native_format(VkFormat f)  { return vkdt_native_format(f); }
VkFormat vkdtc_storage_format(VkFormat f) { return vkdt_storage_format(f); }
void     vkdtc_patch_features(VkPhysicalDeviceFeatures* f) { vkdt_patch_features(f); }
int      vkdtc_is_astc(VkFormat f)         { return vkdt_is_astc(f) ? 1 : 0; }
int      vkdtc_astc_ldr(void)              { return vkdt_astc_ldr; }
int      vkdtc_astc_hdr(void)              { return vkdt_astc_hdr; }

// Driver ASTC support. VKDT_ASTC=0 or a missing *_astc.spv keeps the RGBA8/RGBA16F path.
void vkdtc_set_caps(int ldr, int hdr) {
    const char* e = std::getenv("VKDT_ASTC");
    if (e && *e == '0') ldr = 0;
    for (int f = 0; ldr && f < DT_FORMAT_COUNT; f++) {
        char p[1024];
        std::snprintf(p, sizeof p, "%s/%s_astc.spv", vkdtc_shader_dir(), dtFormatName((DtFormat)f));
        FILE* fp = std::fopen(p, "rb");
        if (fp) std::fclose(fp); else ldr = 0;
    }
    vkdt_astc_ldr = ldr;
    vkdt_astc_hdr = ldr && hdr;
}
void     vkdtc_patch_format_props(VkFormat f, VkFormatProperties* p) { vkdt_patch_format_props(f, p); }

VkResult vkdtc_device_create(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    if (!vkdtc_available()) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (g_vkdt) {
        g_vkdt_refs++;
        return VK_SUCCESS;
    }
    VkResult r = vkdt_device_create(&g_vkdt, dev, gdpa);
    if (r != VK_SUCCESS) { g_vkdt = nullptr; return r; }
    int n = vkdt_load_spirv_dir(g_vkdt, vkdtc_shader_dir());
    if (std::getenv("VULKAN_DEBUG"))
        std::fprintf(stderr, "[vkdt] BC emulation active, %d shaders loaded from %s\n", n, vkdtc_shader_dir());
    g_vkdt_refs = 1;
    return VK_SUCCESS;
}

void vkdtc_device_destroy(void) {
    if (g_vkdt_refs > 0) g_vkdt_refs--;
    if (g_vkdt_refs <= 0 && g_vkdt) { vkdt_device_destroy(g_vkdt); g_vkdt = nullptr; g_vkdt_refs = 0; }
}

void vkdtc_patch_buffer_ci(VkBufferCreateInfo* ci) { vkdt_patch_buffer_ci(ci); }
int  vkdtc_patch_image_ci(const VkImageCreateInfo* in, VkImageCreateInfo* out) {
    return vkdt_patch_image_ci(in, out) ? 1 : 0;
}
void vkdtc_track_image(VkImage img, const VkImageCreateInfo* orig) { if (g_vkdt) vkdt_track_image(g_vkdt, img, orig); }
void vkdtc_untrack_image(VkImage img) { if (g_vkdt) vkdt_untrack_image(g_vkdt, img); }
int vkdtc_has_image(VkImage img) {
    if (!g_vkdt) return 0;
    VkdtLock g(&g_vkdt->lock);
    return vkdt_image_find(g_vkdt, vkdt_key(img)) != nullptr;
}
int vkdtc_cpu_supported(VkImage img) {
    if (!g_vkdt) return 0;
    VkdtLock g(&g_vkdt->lock);
    const VkdtImage* t = vkdt_image_find(g_vkdt, vkdt_key(img));
    return t && vkdtc_cpu_supported_dt(t->dt) ? 1 : 0;
}
int vkdtc_cpu_decode_region(VkImage img, const VkBufferImageCopy* reg, const void* src,
        uint32_t src_row_texels, uint32_t src_image_texels, void* dst,
        uint32_t dst_row_texels, uint32_t dst_layer_stride_bytes) {
    if (!g_vkdt || !reg || !src || !dst) return 0;
    VkdtImage im;
    {
        VkdtLock g(&g_vkdt->lock);
        const VkdtImage* t = vkdt_image_find(g_vkdt, vkdt_key(img));
        if (!t) return 0;
        im = *t;
    }
    if (!vkdtc_cpu_supported_dt(im.dt)) return 0;
    if (reg->imageExtent.depth != 1) return 0;
    if ((reg->imageOffset.x & 3u) || (reg->imageOffset.y & 3u)) return 0;
    uint32_t w = reg->imageExtent.width, h = reg->imageExtent.height;
    uint32_t layers = reg->imageSubresource.layerCount;
    if (!w || !h || !layers || !dst_row_texels) return 0;
    uint32_t blockBytes = uint32_t(dtBlockBytes(im.dt));
    uint32_t srcRowBlocks = (src_row_texels + 3u) / 4u;
    uint32_t srcImgBlocks = (src_image_texels + 3u) / 4u;
    size_t srcRowBytes = size_t(srcRowBlocks) * blockBytes;
    size_t srcLayerBytes = srcRowBytes * srcImgBlocks;
    for (uint32_t l = 0; l < layers; l++) {
        const uint8_t* sl = static_cast<const uint8_t*>(src) + size_t(l) * srcLayerBytes;
        uint8_t* dl = static_cast<uint8_t*>(dst) + size_t(l) * dst_layer_stride_bytes;
        for (uint32_t by = 0; by < h; by += 4u) {
            for (uint32_t bx = 0; bx < w; bx += 4u) {
                const uint8_t* blk = sl + size_t(by / 4u) * srcRowBytes + size_t(bx / 4u) * blockBytes;
                uint8_t pix[16][4];
                vkdtc_cpu_decode_block(im.dt, blk, pix);
                for (uint32_t py = 0; py < 4u && by + py < h; py++) {
                    for (uint32_t px = 0; px < 4u && bx + px < w; px++) {
                        uint8_t* d = dl + (size_t(by + py) * dst_row_texels + (bx + px)) * 4u;
                        const uint8_t* s = pix[py * 4u + px];
                        d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
                    }
                }
            }
        }
    }
    return 1;
}
int  vkdtc_patch_view_ci(const VkImageViewCreateInfo* in, VkImageViewCreateInfo* out,
                         VkImageViewUsageCreateInfo* usage) {
    return (g_vkdt && vkdt_patch_view_ci(g_vkdt, in, out, usage)) ? 1 : 0;
}

int vkdtc_copy_buffer_to_image(VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout layout,
                               uint32_t n, const VkBufferImageCopy* r) {
    if (!g_vkdt) return 0;
    bool h = vkdt_cmd_copy_buffer_to_image(g_vkdt, cmd, src, dst, layout, n, r);
    if (h) __atomic_store_n(&g_vkdt_cmds_used, 1, __ATOMIC_RELAXED);
    return h ? 1 : 0;
}

int vkdtc_copy_image_to_buffer(VkCommandBuffer cmd, VkImage src, VkImageLayout layout, VkBuffer dst,
                               uint32_t n, const VkBufferImageCopy* r) {
    if (!g_vkdt) return 0;
    bool h = vkdt_cmd_copy_image_to_buffer(g_vkdt, cmd, src, layout, dst, n, r);
    if (h) __atomic_store_n(&g_vkdt_cmds_used, 1, __ATOMIC_RELAXED);
    return h ? 1 : 0;
}

void vkdtc_cmd_reset(VkCommandBuffer cmd) {
    if (g_vkdt && __atomic_load_n(&g_vkdt_cmds_used, __ATOMIC_RELAXED)) vkdt_cmd_reset(g_vkdt, cmd);
}
void vkdtc_cmd_free(VkCommandBuffer cmd) {
    if (g_vkdt && __atomic_load_n(&g_vkdt_cmds_used, __ATOMIC_RELAXED)) vkdt_cmd_free(g_vkdt, cmd);
}

} // extern "C"
#endif // VKDT_C_API_IMPL

#endif // VKDT_GLSL_ONLY
