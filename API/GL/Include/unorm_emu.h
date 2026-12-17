#pragma once
// unorm_emu.h (v1): UNORM16 emulation on GLES 3.x without EXT_texture_norm16.
// Companion to snorm_emu.h (which covers SNORM8/SNORM16). Together they give
// the full set of norm16 formats: R16/RG16/RGBA16 (unorm) + *_SNORM (snorm_emu).
//
// Representation: UNORM16 => UNSIGNED INTEGER texture/RT, same bit width
//   R16UI RG16UI RGBA16UI  (scale 65535)
// Sampled with texelFetch (usampler2D): NEAREST + CLAMP_TO_EDGE.
// Linear filtering is done manually in the shader (sampleUnormLinear).
//
// UNVERIFIED (not tested on device): everything. Same caveats as snorm_emu.h
// (mipmaps, wrap modes != clamp, 3D/array, MSAA = 1 sample on integer formats).
//
// Rules:
//   - Requires highp.
//   - Missing alpha (R/RG): sampleUnormLinear forces alpha = 1.0.
//   - Blend = ping-pong: read destination from a copy, write to another texture.
//   - Clear: glClearBufferuiv (not iv). Readback: GL_RGBA_INTEGER / GL_UNSIGNED_INT.
//   - No -128 equivalent: every raw value 0..65535 is valid.
//   - encodeUnormN: NaN is not mapped to 0 (D3D does); sanitize inputs if needed.
//   - Both emulations in one shader: no name clashes, all names are prefixed.
//       "#version 300 es\n" + SNORM_EMU_GLSL + UNORM_EMU_GLSL + body
//
// Usage: std::string fs = unorm_emu::fragmentSource(myBody);

#define UNORM_EMU_VERSION 1

static const char* const UNORM_EMU_GLSL = R"GLSL(
precision highp float;
precision highp int;
precision highp sampler2D;
precision highp isampler2D;
precision highp usampler2D;

// ---- Decode / encode. s = 65535.0 ----
vec4  decodeUnormN(uvec4 v, float s) { return vec4(v) / s; }
uvec4 encodeUnormN(vec4 v, float s)  { return uvec4(round(clamp(v, 0.0, 1.0) * s)); }

vec4  decodeUnorm16(uvec4 v) { return decodeUnormN(v, 65535.0); }
uvec4 encodeUnorm16(vec4 v)  { return encodeUnormN(v, 65535.0); }

// ---- Manual linear filtering (clamp-to-edge, no mipmaps) ----
// channels = 1 (R), 2 (RG), 4 (RGBA); missing alpha => 1.0
vec4 sampleUnormLinear(usampler2D tex, vec2 uv, vec2 texSize, float s, int channels) {
    vec2 clampedUV = clamp(uv, vec2(0.5) / texSize, vec2(1.0) - vec2(0.5) / texSize);
    vec2 pixel = clampedUV * texSize - 0.5;
    vec2 f = fract(pixel);
    ivec2 i0 = ivec2(floor(pixel));
    ivec2 i1 = min(i0 + ivec2(1), ivec2(texSize) - ivec2(1));

    vec4 t00 = decodeUnormN(texelFetch(tex, i0, 0), s);
    vec4 t10 = decodeUnormN(texelFetch(tex, ivec2(i1.x, i0.y), 0), s);
    vec4 t01 = decodeUnormN(texelFetch(tex, ivec2(i0.x, i1.y), 0), s);
    vec4 t11 = decodeUnormN(texelFetch(tex, i1, 0), s);

    vec4 r = mix(mix(t00, t10, f.x), mix(t01, t11, f.x), f.y);
    if (channels < 4) r.a = 1.0;
    return r;
}

vec4 sampleUnorm16Linear(usampler2D tex, vec2 uv, vec2 texSize) {
    return sampleUnormLinear(tex, uv, texSize, 65535.0, 4);
}
vec4 sampleUnorm16Linear(usampler2D tex, vec2 uv) {
    return sampleUnormLinear(tex, uv, vec2(textureSize(tex, 0)), 65535.0, 4);
}

// ---- Full D3D11 blend (enum values = D3D11_BLEND / D3D11_BLEND_OP) ----
const int UNORM_BF_ZERO = 1, UNORM_BF_ONE = 2, UNORM_BF_SRC_COLOR = 3, UNORM_BF_INV_SRC_COLOR = 4;
const int UNORM_BF_SRC_ALPHA = 5, UNORM_BF_INV_SRC_ALPHA = 6, UNORM_BF_DEST_ALPHA = 7, UNORM_BF_INV_DEST_ALPHA = 8;
const int UNORM_BF_DEST_COLOR = 9, UNORM_BF_INV_DEST_COLOR = 10, UNORM_BF_SRC_ALPHA_SAT = 11;
const int UNORM_BF_BLEND_FACTOR = 14, UNORM_BF_INV_BLEND_FACTOR = 15;
const int UNORM_OP_ADD = 1, UNORM_OP_SUBTRACT = 2, UNORM_OP_REV_SUBTRACT = 3, UNORM_OP_MIN = 4, UNORM_OP_MAX = 5;

vec3 unormFactorRGB(int f, vec4 s, vec4 d, vec4 bf) {
    if (f == 1)  return vec3(0.0);
    if (f == 2)  return vec3(1.0);
    if (f == 3)  return s.rgb;
    if (f == 4)  return 1.0 - s.rgb;
    if (f == 5)  return vec3(s.a);
    if (f == 6)  return vec3(1.0 - s.a);
    if (f == 7)  return vec3(d.a);
    if (f == 8)  return vec3(1.0 - d.a);
    if (f == 9)  return d.rgb;
    if (f == 10) return 1.0 - d.rgb;
    if (f == 11) return vec3(min(s.a, 1.0 - d.a));
    if (f == 14) return bf.rgb;
    return 1.0 - bf.rgb;                       // 15
}
float unormFactorA(int f, vec4 s, vec4 d, vec4 bf) {
    if (f == 1)  return 0.0;
    if (f == 2)  return 1.0;
    if (f == 3 || f == 5)  return s.a;
    if (f == 4 || f == 6)  return 1.0 - s.a;
    if (f == 7 || f == 9)  return d.a;
    if (f == 8 || f == 10) return 1.0 - d.a;
    if (f == 11) return 1.0;
    if (f == 14) return bf.a;
    return 1.0 - bf.a;                         // 15
}
vec3 unormCombine3(int op, vec3 s, vec3 sf, vec3 d, vec3 df) {
    if (op == UNORM_OP_ADD)          return s * sf + d * df;
    if (op == UNORM_OP_SUBTRACT)     return s * sf - d * df;
    if (op == UNORM_OP_REV_SUBTRACT) return d * df - s * sf;
    if (op == UNORM_OP_MIN)          return min(s, d);
    return max(s, d);
}
float unormCombine1(int op, float s, float sf, float d, float df) {
    if (op == UNORM_OP_ADD)          return s * sf + d * df;
    if (op == UNORM_OP_SUBTRACT)     return s * sf - d * df;
    if (op == UNORM_OP_REV_SUBTRACT) return d * df - s * sf;
    if (op == UNORM_OP_MIN)          return min(s, d);
    return max(s, d);
}

// dstRaw = raw value from the destination copy.
// mask: bit0=R, bit1=G, bit2=B, bit3=A. Masked channels return RAW.
// MIN/MAX ignore factors. Same unverified choices vs D3D as blendSnormN
// (unclamped blend factor; SAT on alpha = 1.0).
uvec4 blendUnormN(uvec4 dstRaw, vec4 src, int opRGB, int sfRGB, int dfRGB,
                  int opA, int sfA, int dfA, vec4 bf, int mask, float s) {
    vec4 d = decodeUnormN(dstRaw, s);
    src = clamp(src, 0.0, 1.0);
    vec3 rgb = clamp(unormCombine3(opRGB, src.rgb, unormFactorRGB(sfRGB, src, d, bf),
                                   d.rgb, unormFactorRGB(dfRGB, src, d, bf)), 0.0, 1.0);
    float a = clamp(unormCombine1(opA, src.a, unormFactorA(sfA, src, d, bf),
                                  d.a, unormFactorA(dfA, src, d, bf)), 0.0, 1.0);
    uvec4 e = encodeUnormN(vec4(rgb, a), s);
    return uvec4((mask & 1) != 0 ? e.x : dstRaw.x,
                 (mask & 2) != 0 ? e.y : dstRaw.y,
                 (mask & 4) != 0 ? e.z : dstRaw.z,
                 (mask & 8) != 0 ? e.w : dstRaw.w);
}
)GLSL";

// ---------------- C++ helpers (no GL headers required) ----------------
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace unorm_emu {

constexpr int maxUint(int bits) { return (1 << bits) - 1; }   // 65535 for 16

// For ClearRenderTargetView / float data upload. NaN -> 0 (as in D3D).
inline uint32_t encode(float v, int bits = 16) {
    if (v != v) return 0;
    const float c = std::min(std::max(v, 0.0f), 1.0f);
    return (uint32_t)std::lround(c * (float)maxUint(bits));
}
inline float decode(uint32_t raw, int bits = 16) {
    return (float)raw / (float)maxUint(bits);
}

// Complete fragment shader: "#version 300 es" + emulation + your body.
inline std::string fragmentSource(const char* body) {
    return std::string("#version 300 es\n") + UNORM_EMU_GLSL + body;
}

} // namespace unorm_emu
