#pragma once
// snorm_emu.h (v3): SNORM8/SNORM16 emulation on GLES 3.x without EXT_render_snorm.
//
// Representation: SNORM => INTEGER texture/RT with the same bit width
//   R8I RG8I RGBA8I  (scale 127)     R16I RG16I RGBA16I  (scale 32767)
// Textures are sampled with texelFetch (isampler2D), so: NEAREST + CLAMP_TO_EDGE.
// Linear filtering is performed manually in the shader (sampleSnormLinear).
//
// Verified on Mali-G52 MC2 (ES 3.2, driver r32p1), see test_snorm_ext.cpp:
//   - decode/encode round-trip across all values, all 6 formats
//   - sampleSnormLinear vs CPU: max 7.8e-6 (8-bit), 1.2e-7 (16-bit)
//   - vs native RGBA8_SNORM (8-bit only): difference up to ~0.012 at hard edges
//     (hardware quantizes weights; emulation is more accurate)
//   - blendSnormN: 11 configurations (D3D factors, ops, writeMask) vs CPU, zero mismatches
//   - glCopyImageSubData RGBA8I/RGBA8 <-> RGBA8_SNORM: bit-for-bit copy (reinterpret)
// UNVERIFIED: mipmaps, wrap modes != clamp-to-edge, 3D/array, native SNORM16,
//   framebuffer fetch on integer RT, BLEND_FACTOR/SAT factors vs a D3D reference.
//
// Usage rules:
//   - Requires highp (mediump = fp16 on Mali, breaks texel coordinates).
//   - -128 can exist RAW in a texture (decodes to -1.0); encode never produces it
//     (-1.0 -> -127). Masked channels during blend must stay RAW (blendSnormN does this).
//   - Missing alpha channel (R/RG): sampleSnormLinear forces alpha = 1.0 (like native SNORM).
//   - Blend = ping-pong: read destination from a copy, write to another texture.
//     Overlapping primitives in the SAME draw do not see each other.
//   - MSAA: integer formats have max 1 sample on this driver (GL_MAX_INTEGER_SAMPLES=1,
//     4 samples => INVALID_OPERATION). Alpha-to-coverage on emulated RT is not possible.
//   - Copies: emulated SNORM <-> native SNORM via glCopyImageSubData (ES 3.2, bit-for-bit).
//     glCopyTexImage2D does NOT work between them; glReadPixels with GL_RGBA/GL_UNSIGNED_BYTE
//     from an integer RT => INVALID_OPERATION, use GL_RGBA_INTEGER/GL_INT.
//   - Clear: glClearBufferiv clamps, but converts color on CPU with
//     snorm_emu::encode() and does not pass raw values.
//   - GLSL round() does not specify exact half-way (.5) results: +-1 possible.
//
// Usage (after "#version 300 es"):
//   std::string fs = snorm_emu::fragmentSource(myBody);

#define SNORM_EMU_VERSION 3

static const char* const SNORM_EMU_GLSL = R"GLSL(
precision highp float;
precision highp int;
precision highp sampler2D;
precision highp isampler2D;

// ---- Decode / encode. s = 127.0 (SNORM8) or 32767.0 (SNORM16) ----
vec4  decodeSnormN(ivec4 v, float s) { return max(vec4(v) / s, vec4(-1.0)); }
ivec4 encodeSnormN(vec4 v, float s)  { return ivec4(round(clamp(v, -1.0, 1.0) * s)); }

vec4  decodeSnorm8(ivec4 v)  { return decodeSnormN(v, 127.0); }
ivec4 encodeSnorm8(vec4 v)   { return encodeSnormN(v, 127.0); }
vec4  decodeSnorm16(ivec4 v) { return decodeSnormN(v, 32767.0); }
ivec4 encodeSnorm16(vec4 v)  { return encodeSnormN(v, 32767.0); }

// ---- Manual linear filtering (clamp-to-edge, no mipmaps) ----
// channels = actual channel count (1 = R, 2 = RG, 4 = RGBA); missing alpha => 1.0
vec4 sampleSnormLinear(isampler2D tex, vec2 uv, vec2 texSize, float s, int channels) {
    vec2 clampedUV = clamp(uv, vec2(0.5) / texSize, vec2(1.0) - vec2(0.5) / texSize);
    vec2 pixel = clampedUV * texSize - 0.5;
    vec2 f = fract(pixel);
    ivec2 i0 = ivec2(floor(pixel));
    ivec2 i1 = min(i0 + ivec2(1), ivec2(texSize) - ivec2(1));

    vec4 t00 = decodeSnormN(texelFetch(tex, i0, 0), s);
    vec4 t10 = decodeSnormN(texelFetch(tex, ivec2(i1.x, i0.y), 0), s);
    vec4 t01 = decodeSnormN(texelFetch(tex, ivec2(i0.x, i1.y), 0), s);
    vec4 t11 = decodeSnormN(texelFetch(tex, i1, 0), s);

    vec4 r = mix(mix(t00, t10, f.x), mix(t01, t11, f.x), f.y);
    if (channels < 4) r.a = 1.0;
    return r;
}

// RGBA wrappers (compatible with v1/v2)
vec4 sampleSnorm8Linear(isampler2D tex, vec2 uv, vec2 texSize) {
    return sampleSnormLinear(tex, uv, texSize, 127.0, 4);
}
vec4 sampleSnorm8Linear(isampler2D tex, vec2 uv) {
    return sampleSnormLinear(tex, uv, vec2(textureSize(tex, 0)), 127.0, 4);
}
vec4 sampleSnorm16Linear(isampler2D tex, vec2 uv, vec2 texSize) {
    return sampleSnormLinear(tex, uv, texSize, 32767.0, 4);
}

// ---- Simple blend (legacy, custom numbering 0..4; use blendSnormN for D3D) ----
const int SNORM_BLEND_ADD = 0;
const int SNORM_BLEND_SUB = 1;
const int SNORM_BLEND_REV_SUB = 2;
const int SNORM_BLEND_MIN = 3;
const int SNORM_BLEND_MAX = 4;

vec4 blendSnorm(vec4 src, vec4 dst, vec4 srcF, vec4 dstF, int op) {
    src = clamp(src, -1.0, 1.0);
    vec4 r;
    if (op == SNORM_BLEND_ADD)          r = src * srcF + dst * dstF;
    else if (op == SNORM_BLEND_SUB)     r = src * srcF - dst * dstF;
    else if (op == SNORM_BLEND_REV_SUB) r = dst * dstF - src * srcF;
    else if (op == SNORM_BLEND_MIN)     r = min(src, dst);
    else                                r = max(src, dst);
    return clamp(r, -1.0, 1.0);
}

// ---- Full D3D11 blend (enum values = D3D11_BLEND / D3D11_BLEND_OP) ----
const int SNORM_BF_ZERO = 1, SNORM_BF_ONE = 2, SNORM_BF_SRC_COLOR = 3, SNORM_BF_INV_SRC_COLOR = 4;
const int SNORM_BF_SRC_ALPHA = 5, SNORM_BF_INV_SRC_ALPHA = 6, SNORM_BF_DEST_ALPHA = 7, SNORM_BF_INV_DEST_ALPHA = 8;
const int SNORM_BF_DEST_COLOR = 9, SNORM_BF_INV_DEST_COLOR = 10, SNORM_BF_SRC_ALPHA_SAT = 11;
const int SNORM_BF_BLEND_FACTOR = 14, SNORM_BF_INV_BLEND_FACTOR = 15;
const int SNORM_OP_ADD = 1, SNORM_OP_SUBTRACT = 2, SNORM_OP_REV_SUBTRACT = 3, SNORM_OP_MIN = 4, SNORM_OP_MAX = 5;

vec3 snormFactorRGB(int f, vec4 s, vec4 d, vec4 bf) {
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
// For alpha, *_COLOR factors map to alpha (as in GL); SRC_ALPHA_SAT => 1.0
float snormFactorA(int f, vec4 s, vec4 d, vec4 bf) {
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
vec3 snormCombine3(int op, vec3 s, vec3 sf, vec3 d, vec3 df) {
    if (op == SNORM_OP_ADD)          return s * sf + d * df;
    if (op == SNORM_OP_SUBTRACT)     return s * sf - d * df;
    if (op == SNORM_OP_REV_SUBTRACT) return d * df - s * sf;
    if (op == SNORM_OP_MIN)          return min(s, d);
    return max(s, d);
}
float snormCombine1(int op, float s, float sf, float d, float df) {
    if (op == SNORM_OP_ADD)          return s * sf + d * df;
    if (op == SNORM_OP_SUBTRACT)     return s * sf - d * df;
    if (op == SNORM_OP_REV_SUBTRACT) return d * df - s * sf;
    if (op == SNORM_OP_MIN)          return min(s, d);
    return max(s, d);
}

// dstRaw = raw integer value from the destination copy.
// mask: bit0=R, bit1=G, bit2=B, bit3=A. Masked channels return RAW
// (without decode/encode), so -128 stays -128. MIN/MAX ignore factors.
// Unverified choices vs D3D: unclamped blend factor; SAT on alpha = 1.0.
ivec4 blendSnormN(ivec4 dstRaw, vec4 src, int opRGB, int sfRGB, int dfRGB,
                  int opA, int sfA, int dfA, vec4 bf, int mask, float s) {
    vec4 d = decodeSnormN(dstRaw, s);
    src = clamp(src, -1.0, 1.0);
    vec3 rgb = clamp(snormCombine3(opRGB, src.rgb, snormFactorRGB(sfRGB, src, d, bf),
                                   d.rgb, snormFactorRGB(dfRGB, src, d, bf)), -1.0, 1.0);
    float a = clamp(snormCombine1(opA, src.a, snormFactorA(sfA, src, d, bf),
                                  d.a, snormFactorA(dfA, src, d, bf)), -1.0, 1.0);
    ivec4 e = encodeSnormN(vec4(rgb, a), s);
    return ivec4((mask & 1) != 0 ? e.x : dstRaw.x,
                 (mask & 2) != 0 ? e.y : dstRaw.y,
                 (mask & 4) != 0 ? e.z : dstRaw.z,
                 (mask & 8) != 0 ? e.w : dstRaw.w);
}
)GLSL";

// ---------------- C++ helpers (no GL headers required) ----------------
#include <algorithm>
#include <cmath>
#include <string>

namespace snorm_emu {

constexpr int maxInt(int bits) { return (1 << (bits - 1)) - 1; }   // 127 / 32767

// For ClearRenderTargetView / float data upload. NaN -> 0 (as in D3D).
inline int encode(float v, int bits) {
    if (v != v) return 0;
    const float c = std::min(std::max(v, -1.0f), 1.0f);
    return (int)std::lround(c * (float)maxInt(bits));
}
inline float decode(int raw, int bits) {
    return std::max((float)raw / (float)maxInt(bits), -1.0f);       // -128 -> -1.0
}

// Complete fragment shader: "#version 300 es" + emulation + your body.
inline std::string fragmentSource(const char* body) {
    return std::string("#version 300 es\n") + SNORM_EMU_GLSL + body;
}

} // namespace snorm_emu
