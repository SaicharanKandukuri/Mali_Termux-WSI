// gl_desktop_astc.h
// BCn (BC1..BC5, BC7 -> ASTC LDR; BC6H -> ASTC HDR) 4x4 on the GPU, on-the-fly, with compute shaders.
//
// This is the direction that is useful on Mali: the driver cannot sample BCn, but it samples
// (and renders to, via compute) ASTC. Companion of gl_desktop_texture.h (included here).
// Same philosophy: no direct GL calls, everything goes through the loader of DesktopTexCodec;
// GLES 3.1+ / desktop GL 4.3+.
//
// Pipeline (no CPU copies):
//   BCn blocks (SSBO) --codec.decode--> RGBA8 image --astc encoder--> ASTC blocks (SSBO)
//   --PBO (GL_PIXEL_UNPACK_BUFFER) + glCompressedTexSubImage2D--> ASTC 4x4 hardware texture
//
// Usage:
//   DesktopTexCodec codec;  codec.init(getProc);
//   DesktopToAstc   conv(codec);                       // declare AFTER codec
//
//   // BCn blocks from the CPU (e.g. the payload of a .dds), straight to an ASTC texture:
//   GLuint astcTex = conv.transcodeToTexture(DT_BC7, bc7Data, bc7Size, w, h, /*srgb=*/false);
//
//   // or step by step with buffers you already own:
//   GLuint out = conv.createAstcBuffer(w, h);
//   conv.transcode(DT_BC7, bcBuf, w, h, out);          // BCn buffer -> ASTC buffer
//   GLuint tex = conv.createAstcTexture(w, h, false);
//   conv.uploadToAstcTexture(out, tex, w, h);
//
//   // or from any RGBA8 image (immutable texture, see DesktopTexCodec::createTexture2D):
//   conv.encodeImage(rgbaTex, w, h, out);
//
// ASTC encoder (one thread per 4x4 block, one partition, 4x4 weight grid = 8 bpp, 16 B/block):
//   - flat block (all 16 pixels equal)  -> void-extent block (exact)
//   - opaque block                      -> CEM 8  (RGB direct),  8-bit endpoints, 3-bit weights (8 levels)
//   - block with alpha != 255           -> CEM 12 (RGBA direct), 8-bit endpoints, 2-bit weights (4 levels)
//   - endpoints: PCA (power iteration) + least-squares refinement, ASTC_ITERS rounds, best SSE kept.
//   Only bit-exact ISE ranges are used (no trits/quints), which keeps the bitstream simple.
//
// Limits:
//   - BC6H (HDR): decoded to RGBA16F, then encoded to ASTC HDR (CEM 11, "major component = 3" direct mode, one
//     partition, 3-bit weights). The texture is still GL_COMPRESSED_RGBA_ASTC_4x4 but sampling HDR blocks needs
//     GL_KHR_texture_compression_astc_hdr (check it before using DT_BC6H_*). Endpoints live in ASTC's logarithmic (LNS)
//     domain at 8/8/7 bits (R/G/B): about 9% steps per endpoint level, ~3-5% typical error, more on blocks that span
//     several decades. Negative values (SF16) are clamped to 0, alpha is 1 (as in BC6H), Inf/NaN -> max finite half.
//   - BC4/BC5 go through whatever channel layout DesktopTexCodec::decode writes (RGBA8).
//   - Not a full ASTC encoder: no partitions, no dual plane, no block-size choice. Expect
//     quality in the BC1..BC7 ballpark for UI/albedo content, below astcenc -medium.
//   - Double lossy compression (BCn already lost data). Convert from the original when you can.
//
// BC4 / BC5 (DT_ASTC_BC45_LA, default 1): dedicated encoders instead of the RGB path.
//   BC4 -> CEM 0 (luminance direct), 8-bit endpoints, 5-bit weights (32 levels).
//          Sampling returns (v, v, v, 1): the consumer must swizzle (R, 0, 0, 1) to get the D3D result.
//   BC5 -> CEM 4 (luminance+alpha direct), 8-bit endpoints, 4-bit weights (16 levels), one weight plane.
//          Sampling returns (L, L, L, A) = (r, r, r, g): swizzle (R, A, 0, 1) gives the D3D result (r, g, 0, 1).
//   Set DT_ASTC_BC45_LA to 0 to get the previous behaviour (RGB CEM 8, no swizzle needed).
//   BC4 direct (DT_ASTC_BC4_DIRECT, default 1): BC4 blocks are converted straight to CEM 0 blocks, no decode/encode image.
//     - a0 > a1 (8 levels j/7 on the line a0..a1): the BC index maps to the ASTC 3-bit weight j (levels 0,9,18,...,64
//       ~ 64*j/7, aligned with the BC4 grid, max deviation 0.43/64 of the block range); endpoints = a0/a1 refined by a
//       least-squares + 3x3 neighbourhood search against the exact palette.
//     - any block: also tried with 5-bit weights (generic nearest-weight + least squares); the lower error wins.
//       This is what handles the a0 <= a1 mode (6 levels at 1/5 steps + the absolute values 0 and 255).
//   BC5 direct (DT_ASTC_BC5_DIRECT, default 1): BC5 blocks (two BC4 blocks) are converted straight to CEM 4 blocks, no image.
//     Two candidates per block, the one with the smaller squared error against the exact palettes wins:
//       dual plane  : block mode 0x442, 2-bit weights, plane 2 = alpha (selector 3): L and A get independent weights and
//                     their own 8-bit endpoints (like BC5's two independent index sets, but 4 levels instead of 8)
//       single plane: block mode 0x242, 4-bit weights, one shared weight (PCA line in the (L, A) plane)
//     Bit budget dual plane: 17 header + 32 endpoints + 2 selector + 64 weights = 115 of 128 bits.
//     (BC5 uses the same swizzle as the LA encoder: (R, A, 0, 1).)
//
// Configuration (before including): #define ASTC_ITERS 3   (refinement rounds, 1..6)
//                                   #define DT_ASTC_BC45_LA 1

#pragma once

#include "gl_desktop_texture.h"

#ifndef ASTC_ITERS
#define ASTC_ITERS 3
#endif
#ifndef DT_ASTC_BC45_LA
#define DT_ASTC_BC45_LA 1
#endif
#ifndef DT_ASTC_BC4_DIRECT
#define DT_ASTC_BC4_DIRECT 1   // BC4 blocks -> ASTC blocks without the RGBA8 round trip (needs DT_ASTC_BC45_LA)
#endif
#ifndef DT_ASTC_BC5_DIRECT
#define DT_ASTC_BC5_DIRECT 1   // BC5 blocks -> ASTC blocks, dual plane / single plane best-of (needs DT_ASTC_BC45_LA)
#endif

#ifndef DT_GL_COMPRESSED_RGBA_ASTC_4x4
#define DT_GL_COMPRESSED_RGBA_ASTC_4x4          0x93B0
#endif
#ifndef DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4
#define DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4  0x93D0
#endif
#ifndef DT_GL_PIXEL_BUFFER_BARRIER_BIT
#define DT_GL_PIXEL_BUFFER_BARRIER_BIT          0x00000080
#endif

namespace dt_detail {

// ----------------------------------------------------------------------------
// RGBA8 image -> ASTC 4x4 blocks
// ----------------------------------------------------------------------------
static const char* kAstcEncoder = R"GLSL(
precision highp float;
precision highp int;
layout(local_size_x = 8, local_size_y = 8) in;
layout(location = 0) uniform ivec2 u_imageSizeInBlocks;
layout(rgba8, binding = 0) readonly uniform highp image2D u_inputImage;
layout(std430, binding = 0) writeonly buffer AstcBuffer { uint blocks[]; };

// ASTC unquantized weights (0..64) / 64 for 2-bit and 3-bit weights
const float kW2[4] = float[4](0.0, 0.328125, 0.671875, 1.0);
const float kW3[8] = float[8](0.0, 0.140625, 0.28125, 0.421875, 0.578125, 0.71875, 0.859375, 1.0);

vec4 g_p[16];     // pixels, 0..255 (alpha forced to 0 for opaque blocks)
int  g_idx[16];   // weight indices
uint g_o[4];      // output block
bool g_alpha;     // block has alpha -> CEM 12, 2-bit weights
int  g_nl;        // weight levels

float level(int i) { return g_alpha ? kW2[i] : kW3[i]; }

// write the low n bits of v at bit position pos of the block (LSB first)
void setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    g_o[w] |= v << uint(s);
    if (s + n > 32) g_o[w + 1] |= v >> uint(32 - s);
}

vec4 q8(vec4 v) { return clamp(floor(v + 0.5), 0.0, 255.0); }

// CEM 8 / 12 need sum(e1.rgb) >= sum(e0.rgb), otherwise the decoder applies blue contraction
void orderEnds(inout vec4 e0, inout vec4 e1) {
    if (e0.r + e0.g + e0.b > e1.r + e1.g + e1.b) { vec4 t = e0; e0 = e1; e1 = t; }
}

// choose the nearest weight for every pixel, return the squared error
float assign(vec4 e0, vec4 e1) {
    vec4 d = e1 - e0;
    float dd = dot(d, d);
    float err = 0.0;
    for (int i = 0; i < 16; i++) {
        int bi = 0;
        if (dd > 0.0) {
            float t = clamp(dot(g_p[i] - e0, d) / dd, 0.0, 1.0);
            float bd = 1e9;
            for (int k = 0; k < g_nl; k++) {
                float dk = abs(t - level(k));
                if (dk < bd) { bd = dk; bi = k; }
            }
        }
        g_idx[i] = bi;
        vec4 r = e0 + d * level(bi) - g_p[i];
        err += dot(r, r);
    }
    return err;
}

// least squares endpoints for the current weights
bool refine(out vec4 e0, out vec4 e1) {
    float a = 0.0, b = 0.0, c = 0.0;
    vec4 sa = vec4(0.0);
    vec4 sb = vec4(0.0);
    for (int i = 0; i < 16; i++) {
        float w = level(g_idx[i]);
        float iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * g_p[i];
        sb += w * g_p[i];
    }
    e0 = vec4(0.0);
    e1 = vec4(0.0);
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    ivec2 imgMax = imageSize(u_inputImage) - ivec2(1);
    ivec2 bp = bc * 4;
    bool solid = true;
    bool hasA = false;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = floor(imageLoad(u_inputImage, min(bp + ivec2(x, y), imgMax)) * 255.0 + 0.5);
            g_p[y * 4 + x] = c;
            if (any(notEqual(c, g_p[0]))) solid = false;
            if (c.a < 254.5) hasA = true;
        }
    }

    for (int i = 0; i < 4; i++) g_o[i] = 0u;

    if (solid) {
        // void-extent block: whole block is one 16-bit RGBA colour (value * 257 = exact 8-bit)
        vec4 c = g_p[0] * 257.0;
        g_o[0] = 0xFFFFFDFCu;
        g_o[1] = 0xFFFFFFFFu;
        g_o[2] = uint(c.r) | (uint(c.g) << 16);
        g_o[3] = uint(c.b) | (uint(c.a) << 16);
    } else {
        g_alpha = hasA;
        g_nl = hasA ? 4 : 8;
        if (!hasA) { for (int i = 0; i < 16; i++) g_p[i].a = 0.0; }

        // mean + covariance
        vec4 mean = vec4(0.0);
        for (int i = 0; i < 16; i++) mean += g_p[i];
        mean /= 16.0;
        mat4 cov = mat4(0.0);
        for (int i = 0; i < 16; i++) {
            vec4 d = g_p[i] - mean;
            cov += mat4(d * d.x, d * d.y, d * d.z, d * d.w);
        }

        // principal axis: power iteration, started from the column with the largest variance
        int bj = 0;
        float bm = cov[0][0];
        for (int j = 1; j < 4; j++) { if (cov[j][j] > bm) { bm = cov[j][j]; bj = j; } }
        vec4 v = cov[bj];
        for (int it = 0; it < 6; it++) {
            float l = length(v);
            if (l < 1e-6) break;
            v = cov * (v / l);
        }
        float lv = length(v);
        v = (lv > 1e-6) ? v / lv : vec4(0.5);

        float tmin = 1e9, tmax = -1e9;
        for (int i = 0; i < 16; i++) {
            float t = dot(g_p[i] - mean, v);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
        vec4 e0 = q8(mean + v * tmin);
        vec4 e1 = q8(mean + v * tmax);

        float bestErr = 1e30;
        vec4 b0 = e0;
        vec4 b1 = e1;
        int bestIdx[16];
        for (int i = 0; i < 16; i++) bestIdx[i] = 0;
        for (int it = 0; it < ASTC_ITERS; it++) {
            orderEnds(e0, e1);
            float err = assign(e0, e1);
            if (err < bestErr) {
                bestErr = err; b0 = e0; b1 = e1;
                for (int i = 0; i < 16; i++) bestIdx[i] = g_idx[i];
            } else break;
            vec4 n0, n1;
            if (!refine(n0, n1)) break;
            e0 = q8(n0);
            e1 = q8(n1);
        }

        // block mode: 4x4 grid, single plane. 0x53 = 3-bit weights, 0x42 = 2-bit weights
        int nb = hasA ? 2 : 3;
        setBits(0, 11, hasA ? 0x42u : 0x53u);
        // bits 11..12: partitions - 1 = 0
        setBits(13, 4, hasA ? 12u : 8u);               // CEM: RGBA direct / RGB direct
        float vals[8] = float[8](b0.r, b1.r, b0.g, b1.g, b0.b, b1.b, b0.a, b1.a);
        int nv = hasA ? 8 : 6;
        for (int i = 0; i < nv; i++) setBits(17 + 8 * i, 8, uint(vals[i]));
        // weights are stored bit-reversed from the top of the block
        for (int k = 0; k < 16; k++) {
            uint rev = 0u;
            for (int j = 0; j < nb; j++) rev |= ((uint(bestIdx[k]) >> uint(j)) & 1u) << uint(nb - 1 - j);
            setBits(128 - (k + 1) * nb, nb, rev);
        }
    }

    int base = (bc.y * u_imageSizeInBlocks.x + bc.x) * 4;
    blocks[base + 0] = g_o[0];
    blocks[base + 1] = g_o[1];
    blocks[base + 2] = g_o[2];
    blocks[base + 3] = g_o[3];
}
)GLSL";

// ----------------------------------------------------------------------------
// R8 (BC4) / RG8 (BC5) image -> ASTC 4x4 blocks, luminance (CEM 0) / luminance+alpha (CEM 4)
//   ASTC_LA defined : input .rg -> CEM 4, 4-bit weights (16 levels)    block mode 0x242
//   ASTC_LA missing : input .r  -> CEM 0, 5-bit weights (32 levels)    block mode 0x253 | 0x200 (H = 1)
// Bit budget (single partition, 4x4 grid): CEM at 13..16, endpoints from bit 17, weights from the top.
//   CEM 0 : 2 x 8 bits = 17..32, weights 16 x 5 = 80 bits at 48..127
//   CEM 4 : 4 x 8 bits = 17..48, weights 16 x 4 = 64 bits at 64..127  (5-bit weights would leave 31 bits: no room)
// ----------------------------------------------------------------------------
static const char* kAstcEncoderL = R"GLSL(
precision highp float;
precision highp int;
layout(local_size_x = 8, local_size_y = 8) in;
layout(location = 0) uniform ivec2 u_imageSizeInBlocks;
layout(rgba8, binding = 0) readonly uniform highp image2D u_inputImage;
layout(std430, binding = 0) writeonly buffer AstcBuffer { uint blocks[]; };

#ifdef ASTC_LA
  #define NB 4
  #define NL 16
#else
  #define NB 5
  #define NL 32
#endif

vec2  g_p[16];     // (L, A) 0..255; A = 0 for the single channel variant
int   g_idx[16];
float g_lv[NL];    // unquantized weights / 64
uint  g_o[4];

// ASTC weight unquantization for bits-only ranges: replicate to 6 bits, then +1 above 32
float level(int v) {
    int w = (v << (6 - NB)) | (v >> (2 * NB - 6));
    if (w > 32) w++;
    return float(w) / 64.0;
}

void setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    g_o[w] |= v << uint(s);
    if (s + n > 32) g_o[w + 1] |= v >> uint(32 - s);
}

vec2 q8(vec2 v) { return clamp(floor(v + 0.5), 0.0, 255.0); }

float assign(vec2 e0, vec2 e1) {
    vec2 d = e1 - e0;
    float dd = dot(d, d);
    float err = 0.0;
    for (int i = 0; i < 16; i++) {
        int bi = 0;
        if (dd > 0.0) {
            float t = clamp(dot(g_p[i] - e0, d) / dd, 0.0, 1.0);
            float bd = 1e9;
            for (int k = 0; k < NL; k++) {
                float dk = abs(t - g_lv[k]);
                if (dk < bd) { bd = dk; bi = k; }
            }
        }
        g_idx[i] = bi;
        vec2 r = e0 + d * g_lv[bi] - g_p[i];
        err += dot(r, r);
    }
    return err;
}

bool refine(out vec2 e0, out vec2 e1) {
    float a = 0.0, b = 0.0, c = 0.0;
    vec2 sa = vec2(0.0);
    vec2 sb = vec2(0.0);
    for (int i = 0; i < 16; i++) {
        float w = g_lv[g_idx[i]];
        float iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * g_p[i];
        sb += w * g_p[i];
    }
    e0 = vec2(0.0);
    e1 = vec2(0.0);
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    for (int k = 0; k < NL; k++) g_lv[k] = level(k);

    ivec2 imgMax = imageSize(u_inputImage) - ivec2(1);
    ivec2 bp = bc * 4;
    bool solid = true;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = floor(imageLoad(u_inputImage, min(bp + ivec2(x, y), imgMax)) * 255.0 + 0.5);
#ifdef ASTC_LA
            g_p[y * 4 + x] = c.rg;
#else
            g_p[y * 4 + x] = vec2(c.r, 0.0);
#endif
            if (any(notEqual(g_p[y * 4 + x], g_p[0]))) solid = false;
        }
    }

    for (int i = 0; i < 4; i++) g_o[i] = 0u;

    if (solid) {
        // void-extent block, 16-bit RGBA: rgb = L, a = A (LA) or 1 (single channel)
        float l = g_p[0].x * 257.0;
#ifdef ASTC_LA
        float a = g_p[0].y * 257.0;
#else
        float a = 65535.0;
#endif
        g_o[0] = 0xFFFFFDFCu;
        g_o[1] = 0xFFFFFFFFu;
        g_o[2] = uint(l) | (uint(l) << 16);
        g_o[3] = uint(l) | (uint(a) << 16);
    } else {
        vec2 mean = vec2(0.0);
        for (int i = 0; i < 16; i++) mean += g_p[i];
        mean /= 16.0;
        float sxx = 0.0, syy = 0.0, sxy = 0.0;
        for (int i = 0; i < 16; i++) {
            vec2 d = g_p[i] - mean;
            sxx += d.x * d.x; syy += d.y * d.y; sxy += d.x * d.y;
        }
        // principal axis of the 2x2 covariance (closed form)
        float th = 0.0;
        if (abs(sxy) > 1e-6 || abs(sxx - syy) > 1e-6) th = 0.5 * atan(2.0 * sxy, sxx - syy);
        vec2 v = vec2(cos(th), sin(th));

        float tmin = 1e9, tmax = -1e9;
        for (int i = 0; i < 16; i++) {
            float t = dot(g_p[i] - mean, v);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
        vec2 e0 = q8(mean + v * tmin);
        vec2 e1 = q8(mean + v * tmax);

        float bestErr = 1e30;
        vec2 b0 = e0;
        vec2 b1 = e1;
        int bestIdx[16];
        for (int i = 0; i < 16; i++) bestIdx[i] = 0;
        for (int it = 0; it < ASTC_ITERS; it++) {
            float err = assign(e0, e1);
            if (err < bestErr) {
                bestErr = err; b0 = e0; b1 = e1;
                for (int i = 0; i < 16; i++) bestIdx[i] = g_idx[i];
            } else break;
            vec2 n0, n1;
            if (!refine(n0, n1)) break;
            e0 = q8(n0);
            e1 = q8(n1);
        }

#ifdef ASTC_LA
        setBits(0, 11, 0x242u);                      // 4x4 grid, 4-bit weights (0..15)
        setBits(13, 4, 4u);                          // CEM 4: luminance + alpha, direct
        setBits(17, 8, uint(b0.x));                  // v0 = L0
        setBits(25, 8, uint(b1.x));                  // v1 = L1
        setBits(33, 8, uint(b0.y));                  // v2 = A0
        setBits(41, 8, uint(b1.y));                  // v3 = A1
#else
        setBits(0, 11, 0x253u);                      // 4x4 grid, H = 1, 5-bit weights (0..31)
        setBits(13, 4, 0u);                          // CEM 0: luminance, direct
        setBits(17, 8, uint(b0.x));                  // v0 = L0
        setBits(25, 8, uint(b1.x));                  // v1 = L1
#endif
        // weights are stored bit-reversed from the top of the block
        for (int k = 0; k < 16; k++) {
            uint rev = 0u;
            for (int j = 0; j < NB; j++) rev |= ((uint(bestIdx[k]) >> uint(j)) & 1u) << uint(NB - 1 - j);
            setBits(128 - (k + 1) * NB, NB, rev);
        }
    }

    int base = (bc.y * u_imageSizeInBlocks.x + bc.x) * 4;
    blocks[base + 0] = g_o[0];
    blocks[base + 1] = g_o[1];
    blocks[base + 2] = g_o[2];
    blocks[base + 3] = g_o[3];
}
)GLSL";

// ----------------------------------------------------------------------------
// BC4 blocks (SSBO, 8 B) -> ASTC 4x4 CEM 0 blocks (SSBO, 16 B), no intermediate image.
//   candidate A (a0 > a1): BC index -> 3-bit weight j (0,9,18,27,37,46,55,64 of 64 ~ 64*j/7), block mode 0x53
//   candidate B (always) : 5-bit weights, nearest weight + least squares from the exact palette, block mode 0x253
//   the candidate with the smaller squared error against the exact BC4 palette is written.
// ----------------------------------------------------------------------------
static const char* kBc4ToAstc = R"GLSL(
precision highp float;
precision highp int;
layout(local_size_x = 8, local_size_y = 8) in;
layout(location = 0) uniform ivec2 u_imageSizeInBlocks;
layout(std430, binding = 0) readonly buffer BcBuffer { uint bcw[]; };
layout(std430, binding = 1) writeonly buffer AstcBuffer { uint blocks[]; };

float kL3[8] = float[8](0.0, 0.140625, 0.28125, 0.421875, 0.578125, 0.71875, 0.859375, 1.0);
float g_lv5[32];
float g_p[16];     // exact palette value of every pixel (0..255)
float g_w[16];     // candidate A: weight of every pixel
int   g_ia[16];    // candidate A: weight indices (0..7)
int   g_ib[16];    // candidate B: weight indices (0..31)
uint  g_o[4];

float level5(int v) {
    int w = (v << 1) | (v >> 4);
    if (w > 32) w++;
    return float(w) / 64.0;
}

void setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    g_o[w] |= v << uint(s);
    if (s + n > 32) g_o[w + 1] |= v >> uint(32 - s);
}

float q8(float v) { return clamp(floor(v + 0.5), 0.0, 255.0); }

float evalA(float e0, float e1) {
    float s = 0.0;
    for (int k = 0; k < 16; k++) { float d = e0 + (e1 - e0) * g_w[k] - g_p[k]; s += d * d; }
    return s;
}

bool lsqA(out float e0, out float e1) {
    float a = 0.0, b = 0.0, c = 0.0, sa = 0.0, sb = 0.0;
    for (int k = 0; k < 16; k++) {
        float w = g_w[k], iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * g_p[k]; sb += w * g_p[k];
    }
    e0 = 0.0; e1 = 0.0;
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

// candidate B: assign the nearest 5-bit weight for the endpoints, returns the error
float assignB(float e0, float e1, out int idx[16]) {
    float d = e1 - e0;
    float err = 0.0;
    for (int k = 0; k < 16; k++) {
        int bi = 0;
        if (d != 0.0) {
            float t = clamp((g_p[k] - e0) / d, 0.0, 1.0);
            float bd = 1e9;
            for (int i = 0; i < 32; i++) {
                float dk = abs(t - g_lv5[i]);
                if (dk < bd) { bd = dk; bi = i; }
            }
        }
        idx[k] = bi;
        float r = e0 + d * g_lv5[bi] - g_p[k];
        err += r * r;
    }
    return err;
}

bool lsqB(const int idx[16], out float e0, out float e1) {
    float a = 0.0, b = 0.0, c = 0.0, sa = 0.0, sb = 0.0;
    for (int k = 0; k < 16; k++) {
        float w = g_lv5[idx[k]], iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * g_p[k]; sb += w * g_p[k];
    }
    e0 = 0.0; e1 = 0.0;
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

void main() {
    ivec2 bk = ivec2(gl_GlobalInvocationID.xy);
    if (bk.x >= u_imageSizeInBlocks.x || bk.y >= u_imageSizeInBlocks.y) return;

    int bi = bk.y * u_imageSizeInBlocks.x + bk.x;
    uint w0 = bcw[bi * 2];
    uint w1 = bcw[bi * 2 + 1];
    int a0i = int(w0 & 255u), a1i = int((w0 >> 8) & 255u);
    float a0 = float(a0i), a1 = float(a1i);
    bool eight = a0i > a1i;

    float pal[8];
    pal[0] = a0; pal[1] = a1;
    if (eight) {
        for (int k = 2; k < 8; k++) pal[k] = (float(8 - k) * a0 + float(k - 1) * a1) / 7.0;
    } else {
        for (int k = 2; k < 6; k++) pal[k] = (float(6 - k) * a0 + float(k - 1) * a1) / 5.0;
        pal[6] = 0.0; pal[7] = 255.0;
    }

    uint lo = (w0 >> 16) | (w1 << 16);
    uint hi = w1 >> 16;
    bool solid = true;
    for (int px = 0; px < 16; px++) {
        int pos = 3 * px;
        uint code;
        if (pos + 3 <= 32)  code = (lo >> uint(pos)) & 7u;
        else if (pos >= 32) code = (hi >> uint(pos - 32)) & 7u;
        else                code = ((lo >> 30u) | (hi << 2u)) & 7u;
        int c = int(code);
        g_p[px] = pal[c];
        int j = (c == 0) ? 0 : ((c == 1) ? 7 : c - 1);   // position of the entry on the a0..a1 line (a0 > a1)
        g_ia[px] = j;
        g_w[px] = kL3[j];
        if (g_p[px] != g_p[0]) solid = false;
    }
    for (int i = 0; i < 32; i++) g_lv5[i] = level5(i);
    for (int i = 0; i < 4; i++) g_o[i] = 0u;

    if (solid) {
        float l = floor(g_p[0] * 257.0 + 0.5);
        g_o[0] = 0xFFFFFDFCu;
        g_o[1] = 0xFFFFFFFFu;
        g_o[2] = uint(l) | (uint(l) << 16);
        g_o[3] = uint(l) | (65535u << 16);
    } else {
        // candidate A
        float bestA = 1e30, ea0 = a0, ea1 = a1;
        if (eight) {
            bestA = evalA(a0, a1);
            float l0, l1;
            if (lsqA(l0, l1)) {
                float c0 = q8(l0), c1 = q8(l1);
                for (int d0 = -1; d0 <= 1; d0++)
                    for (int d1 = -1; d1 <= 1; d1++) {
                        float x0 = clamp(c0 + float(d0), 0.0, 255.0), x1 = clamp(c1 + float(d1), 0.0, 255.0);
                        float s = evalA(x0, x1);
                        if (s < bestA) { bestA = s; ea0 = x0; ea1 = x1; }
                    }
            }
        }
        // candidate B
        float mn = g_p[0], mx = g_p[0];
        for (int k = 1; k < 16; k++) { mn = min(mn, g_p[k]); mx = max(mx, g_p[k]); }
        float e0 = q8(mn), e1 = q8(mx);
        float bestB = 1e30, eb0 = e0, eb1 = e1;
        int tmp[16];
        for (int k = 0; k < 16; k++) g_ib[k] = 0;
        for (int it = 0; it < ASTC_ITERS; it++) {
            float err = assignB(e0, e1, tmp);
            if (err < bestB) {
                bestB = err; eb0 = e0; eb1 = e1;
                for (int k = 0; k < 16; k++) g_ib[k] = tmp[k];
            } else break;
            float n0, n1;
            if (!lsqB(tmp, n0, n1)) break;
            e0 = q8(n0); e1 = q8(n1);
        }

        bool useA = eight && bestA <= bestB;
        int nb = useA ? 3 : 5;
        setBits(0, 11, useA ? 0x53u : 0x253u);       // 4x4 grid, 3-bit weights (0..7) / H = 1, 5-bit weights (0..31)
        setBits(13, 4, 0u);                          // CEM 0: luminance, direct
        setBits(17, 8, uint(useA ? ea0 : eb0));
        setBits(25, 8, uint(useA ? ea1 : eb1));
        for (int k = 0; k < 16; k++) {
            uint v = uint(useA ? g_ia[k] : g_ib[k]);
            uint rev = 0u;
            for (int j = 0; j < nb; j++) rev |= ((v >> uint(j)) & 1u) << uint(nb - 1 - j);
            setBits(128 - (k + 1) * nb, nb, rev);
        }
    }

    blocks[bi * 4 + 0] = g_o[0];
    blocks[bi * 4 + 1] = g_o[1];
    blocks[bi * 4 + 2] = g_o[2];
    blocks[bi * 4 + 3] = g_o[3];
}
)GLSL";

// ----------------------------------------------------------------------------
// BC5 blocks (SSBO, 16 B = two BC4 blocks: R then G) -> ASTC 4x4 CEM 4 blocks (SSBO), no intermediate image.
//   candidate D: dual plane, 2-bit weights, plane 2 = alpha        block mode 0x442, selector 3 at bits 62..63
//   candidate S: single plane, 4-bit weights, shared weight line   block mode 0x242
// Weights of a dual plane block are interleaved: weight n = 2 * texel + plane, stored bit-reversed from the top.
// ----------------------------------------------------------------------------
static const char* kBc5ToAstc = R"GLSL(
precision highp float;
precision highp int;
layout(local_size_x = 8, local_size_y = 8) in;
layout(location = 0) uniform ivec2 u_imageSizeInBlocks;
layout(std430, binding = 0) readonly buffer BcBuffer { uint bcw[]; };
layout(std430, binding = 1) writeonly buffer AstcBuffer { uint blocks[]; };

const float kL2[4] = float[4](0.0, 0.328125, 0.671875, 1.0);
float g_l[16];     // exact palette value (0..255) of the first channel (-> ASTC luminance)
float g_a[16];     // exact palette value of the second channel (-> ASTC alpha)
float g_lv4[16];   // 4-bit weights / 64
uint  g_o[4];

float level4(int v) {
    int w = (v << 2) | (v >> 2);
    if (w > 32) w++;
    return float(w) / 64.0;
}

void setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    g_o[w] |= v << uint(s);
    if (s + n > 32) g_o[w + 1] |= v >> uint(32 - s);
}

float q8(float v) { return clamp(floor(v + 0.5), 0.0, 255.0); }
vec2  q8v(vec2 v) { return clamp(floor(v + 0.5), 0.0, 255.0); }

float chv(int ch, int k) { return ch == 0 ? g_l[k] : g_a[k]; }

void decodeChannel(uint w0, uint w1, int ch) {
    int a0i = int(w0 & 255u), a1i = int((w0 >> 8) & 255u);
    float a0 = float(a0i), a1 = float(a1i);
    float pal[8];
    pal[0] = a0; pal[1] = a1;
    if (a0i > a1i) {
        for (int k = 2; k < 8; k++) pal[k] = (float(8 - k) * a0 + float(k - 1) * a1) / 7.0;
    } else {
        for (int k = 2; k < 6; k++) pal[k] = (float(6 - k) * a0 + float(k - 1) * a1) / 5.0;
        pal[6] = 0.0; pal[7] = 255.0;
    }
    uint lo = (w0 >> 16) | (w1 << 16);
    uint hi = w1 >> 16;
    for (int px = 0; px < 16; px++) {
        int pos = 3 * px;
        uint code;
        if (pos + 3 <= 32)  code = (lo >> uint(pos)) & 7u;
        else if (pos >= 32) code = (hi >> uint(pos - 32)) & 7u;
        else                code = ((lo >> 30u) | (hi << 2u)) & 7u;
        if (ch == 0) g_l[px] = pal[int(code)]; else g_a[px] = pal[int(code)];
    }
}

// one channel, own endpoints and 2-bit weights (dual plane); returns the squared error
float enc1d(int ch, out float oe0, out float oe1, out int oidx[16]) {
    float mn = chv(ch, 0), mx = mn;
    for (int k = 1; k < 16; k++) { mn = min(mn, chv(ch, k)); mx = max(mx, chv(ch, k)); }
    float e0 = q8(mn), e1 = q8(mx);
    float best = 1e30;
    oe0 = e0; oe1 = e1;
    int idx[16];
    for (int k = 0; k < 16; k++) { oidx[k] = 0; idx[k] = 0; }
    for (int it = 0; it < ASTC_ITERS; it++) {
        float d = e1 - e0;
        float err = 0.0;
        for (int k = 0; k < 16; k++) {
            int bi = 0;
            if (d != 0.0) {
                float t = clamp((chv(ch, k) - e0) / d, 0.0, 1.0);
                float bd = 1e9;
                for (int i = 0; i < 4; i++) {
                    float dk = abs(t - kL2[i]);
                    if (dk < bd) { bd = dk; bi = i; }
                }
            }
            idx[k] = bi;
            float r = e0 + d * kL2[bi] - chv(ch, k);
            err += r * r;
        }
        if (err < best) {
            best = err; oe0 = e0; oe1 = e1;
            for (int k = 0; k < 16; k++) oidx[k] = idx[k];
        } else break;
        float a = 0.0, b = 0.0, c = 0.0, sa = 0.0, sb = 0.0;
        for (int k = 0; k < 16; k++) {
            float w = kL2[idx[k]], iw = 1.0 - w;
            a += iw * iw; b += iw * w; c += w * w;
            sa += iw * chv(ch, k); sb += w * chv(ch, k);
        }
        float det = a * c - b * b;
        if (abs(det) < 1e-4) break;
        e0 = q8((c * sa - b * sb) / det);
        e1 = q8((a * sb - b * sa) / det);
    }
    return best;
}

// shared weight line in the (L, A) plane, 4-bit weights; returns the squared error
float encSingle(out vec2 oe0, out vec2 oe1, out int oidx[16]) {
    vec2 mean = vec2(0.0);
    for (int k = 0; k < 16; k++) mean += vec2(g_l[k], g_a[k]);
    mean /= 16.0;
    float sxx = 0.0, syy = 0.0, sxy = 0.0;
    for (int k = 0; k < 16; k++) {
        vec2 d = vec2(g_l[k], g_a[k]) - mean;
        sxx += d.x * d.x; syy += d.y * d.y; sxy += d.x * d.y;
    }
    float th = 0.0;
    if (abs(sxy) > 1e-6 || abs(sxx - syy) > 1e-6) th = 0.5 * atan(2.0 * sxy, sxx - syy);
    vec2 v = vec2(cos(th), sin(th));
    float tmin = 1e9, tmax = -1e9;
    for (int k = 0; k < 16; k++) {
        float t = dot(vec2(g_l[k], g_a[k]) - mean, v);
        tmin = min(tmin, t); tmax = max(tmax, t);
    }
    vec2 e0 = q8v(mean + v * tmin);
    vec2 e1 = q8v(mean + v * tmax);
    float best = 1e30;
    oe0 = e0; oe1 = e1;
    int idx[16];
    for (int k = 0; k < 16; k++) { oidx[k] = 0; idx[k] = 0; }
    for (int it = 0; it < ASTC_ITERS; it++) {
        vec2 d = e1 - e0;
        float dd = dot(d, d);
        float err = 0.0;
        for (int k = 0; k < 16; k++) {
            int bi = 0;
            vec2 p = vec2(g_l[k], g_a[k]);
            if (dd > 0.0) {
                float t = clamp(dot(p - e0, d) / dd, 0.0, 1.0);
                float bd = 1e9;
                for (int i = 0; i < 16; i++) {
                    float dk = abs(t - g_lv4[i]);
                    if (dk < bd) { bd = dk; bi = i; }
                }
            }
            idx[k] = bi;
            vec2 r = e0 + d * g_lv4[bi] - p;
            err += dot(r, r);
        }
        if (err < best) {
            best = err; oe0 = e0; oe1 = e1;
            for (int k = 0; k < 16; k++) oidx[k] = idx[k];
        } else break;
        float a = 0.0, b = 0.0, c = 0.0;
        vec2 sa = vec2(0.0), sb = vec2(0.0);
        for (int k = 0; k < 16; k++) {
            float w = g_lv4[idx[k]], iw = 1.0 - w;
            vec2 p = vec2(g_l[k], g_a[k]);
            a += iw * iw; b += iw * w; c += w * w;
            sa += iw * p; sb += w * p;
        }
        float det = a * c - b * b;
        if (abs(det) < 1e-4) break;
        e0 = q8v((c * sa - b * sb) / det);
        e1 = q8v((a * sb - b * sa) / det);
    }
    return best;
}

void main() {
    ivec2 bk = ivec2(gl_GlobalInvocationID.xy);
    if (bk.x >= u_imageSizeInBlocks.x || bk.y >= u_imageSizeInBlocks.y) return;
    int bi = bk.y * u_imageSizeInBlocks.x + bk.x;
    // copy out of the readonly SSBO first: Mali rejects buffer elements passed directly as call arguments
    uint rw0 = bcw[bi * 4 + 0];
    uint rw1 = bcw[bi * 4 + 1];
    uint gw0 = bcw[bi * 4 + 2];
    uint gw1 = bcw[bi * 4 + 3];
    decodeChannel(rw0, rw1, 0);
    decodeChannel(gw0, gw1, 1);
    for (int i = 0; i < 16; i++) g_lv4[i] = level4(i);
    for (int i = 0; i < 4; i++) g_o[i] = 0u;

    bool solid = true;
    for (int k = 1; k < 16; k++) if (g_l[k] != g_l[0] || g_a[k] != g_a[0]) solid = false;

    if (solid) {
        float l = floor(g_l[0] * 257.0 + 0.5);
        float a = floor(g_a[0] * 257.0 + 0.5);
        g_o[0] = 0xFFFFFDFCu;
        g_o[1] = 0xFFFFFFFFu;
        g_o[2] = uint(l) | (uint(l) << 16);
        g_o[3] = uint(l) | (uint(a) << 16);
    } else {
        float l0, l1, a0, a1;
        int il[16];
        int ia[16];
        float errD = enc1d(0, l0, l1, il) + enc1d(1, a0, a1, ia);
        vec2 s0, s1;
        int is[16];
        float errS = encSingle(s0, s1, is);

        if (errD <= errS) {
            setBits(0, 11, 0x442u);                  // 4x4 grid, 2-bit weights, dual plane
            setBits(13, 4, 4u);                      // CEM 4: luminance + alpha, direct
            setBits(17, 8, uint(l0));
            setBits(25, 8, uint(l1));
            setBits(33, 8, uint(a0));
            setBits(41, 8, uint(a1));
            setBits(62, 2, 3u);                      // second plane belongs to component 3 (alpha)
            for (int k = 0; k < 16; k++) {
                uint wl = uint(il[k]);
                uint wa = uint(ia[k]);
                setBits(128 - (2 * k + 1) * 2, 2, ((wl & 1u) << 1) | ((wl >> 1) & 1u));
                setBits(128 - (2 * k + 2) * 2, 2, ((wa & 1u) << 1) | ((wa >> 1) & 1u));
            }
        } else {
            setBits(0, 11, 0x242u);                  // 4x4 grid, 4-bit weights
            setBits(13, 4, 4u);
            setBits(17, 8, uint(s0.x));
            setBits(25, 8, uint(s1.x));
            setBits(33, 8, uint(s0.y));
            setBits(41, 8, uint(s1.y));
            for (int k = 0; k < 16; k++) {
                uint v = uint(is[k]);
                uint rev = ((v & 1u) << 3) | ((v & 2u) << 1) | ((v >> 1) & 2u) | ((v >> 3) & 1u);
                setBits(128 - (k + 1) * 4, 4, rev);
            }
        }
    }

    blocks[bi * 4 + 0] = g_o[0];
    blocks[bi * 4 + 1] = g_o[1];
    blocks[bi * 4 + 2] = g_o[2];
    blocks[bi * 4 + 3] = g_o[3];
}
)GLSL";

// ----------------------------------------------------------------------------
// RGBA16F image -> ASTC 4x4 HDR blocks (CEM 11, majcomp = 3: R0,R1,G0,G1 = 8 bits, B0,B1 = 7 bits, alpha = 1.0)
//   Endpoint values are 16-bit LNS (5-bit exponent + 11-bit mantissa code) = value << 8 (R,G) / << 9 (B); the decoder
//   interpolates them as integers ((c0 * (64 - w) + c1 * w + 32) >> 6) and converts with lns_to_sf16(). So the whole
//   fit (PCA, weights, least squares) is done on LNS values. Block mode 0x53 (4x4 grid, 3-bit weights), CEM at bit 13,
//   endpoints from bit 17, weights from the top: the same layout as the LDR RGB path (CEM 8).
//   Flat blocks -> HDR void-extent block (exact FP16 colour).
// ----------------------------------------------------------------------------
static const char* kAstcEncoderHdr = R"GLSL(
precision highp float;
precision highp int;
layout(local_size_x = 8, local_size_y = 8) in;
layout(location = 0) uniform ivec2 u_imageSizeInBlocks;
layout(rgba16f, binding = 0) readonly uniform highp image2D u_inputImage;
layout(std430, binding = 0) writeonly buffer AstcBuffer { uint blocks[]; };

// ASTC unquantized 3-bit weights (0..64) / 64
const float kW3[8] = float[8](0.0, 0.140625, 0.28125, 0.421875, 0.578125, 0.71875, 0.859375, 1.0);
// largest endpoint codes that still decode to a finite half (exponent code <= 30)
const float kMaxRG = 247.0;   // 247 * 256 = 63232 < 31 * 2048
const float kMaxB  = 123.0;   // 123 * 512 = 62976

vec3 g_p[16];     // pixels in the LNS domain
uint g_h[48];     // half bits (r, g, b) of the 16 pixels
int  g_idx[16];   // weight indices
uint g_o[4];      // output block

void setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    g_o[w] |= v << uint(s);
    if (s + n > 32) g_o[w + 1] |= v >> uint(32 - s);
}

// float -> half bits; negative / NaN -> 0, +Inf / too large -> 0x7BFF (max finite)
uint toHalf(float x) {
    x = (x > 0.0) ? min(x, 65504.0) : 0.0;
    return packHalf2x16(vec2(x, 0.0)) & 0xFFFFu;
}

// exact inverse of ASTC's lns_to_sf16 for every finite non-negative half
float halfToLns(uint h) {
    uint e = h >> 10;
    uint m = h & 1023u;
    uint t = m << 3;
    uint mc;
    if (t < 1536u)      mc = (t + 2u) / 3u;
    else if (t < 5632u) mc = 2u * m + 128u;
    else                mc = (t + 2052u) / 5u;
    return float((e << 11) | mc);
}

vec3 quantEnd(vec3 v) {
    return vec3(clamp(floor(v.r / 256.0 + 0.5), 0.0, kMaxRG),
                clamp(floor(v.g / 256.0 + 0.5), 0.0, kMaxRG),
                clamp(floor(v.b / 512.0 + 0.5), 0.0, kMaxB));
}
vec3 dequantEnd(vec3 q) { return vec3(q.r * 256.0, q.g * 256.0, q.b * 512.0); }

// nearest weight for every pixel, returns the squared error (LNS domain)
float assign(vec3 e0, vec3 e1) {
    vec3 d = e1 - e0;
    float dd = dot(d, d);
    float err = 0.0;
    for (int i = 0; i < 16; i++) {
        int bi = 0;
        if (dd > 0.0) {
            float t = clamp(dot(g_p[i] - e0, d) / dd, 0.0, 1.0);
            float bd = 1e9;
            for (int k = 0; k < 8; k++) {
                float dk = abs(t - kW3[k]);
                if (dk < bd) { bd = dk; bi = k; }
            }
        }
        g_idx[i] = bi;
        vec3 r = e0 + d * kW3[bi] - g_p[i];
        err += dot(r, r);
    }
    return err;
}

// least squares endpoints for the current weights
bool refine(out vec3 e0, out vec3 e1) {
    float a = 0.0, b = 0.0, c = 0.0;
    vec3 sa = vec3(0.0);
    vec3 sb = vec3(0.0);
    for (int i = 0; i < 16; i++) {
        float w = kW3[g_idx[i]];
        float iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * g_p[i];
        sb += w * g_p[i];
    }
    e0 = vec3(0.0);
    e1 = vec3(0.0);
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

void main() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;

    ivec2 imgMax = imageSize(u_inputImage) - ivec2(1);
    ivec2 bp = bc * 4;
    bool solid = true;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = imageLoad(u_inputImage, min(bp + ivec2(x, y), imgMax));
            int i = y * 4 + x;
            uint hr = toHalf(c.r);
            uint hg = toHalf(c.g);
            uint hb = toHalf(c.b);
            g_h[i * 3 + 0] = hr;
            g_h[i * 3 + 1] = hg;
            g_h[i * 3 + 2] = hb;
            g_p[i] = vec3(halfToLns(hr), halfToLns(hg), halfToLns(hb));
            if (hr != g_h[0] || hg != g_h[1] || hb != g_h[2]) solid = false;
        }
    }

    for (int i = 0; i < 4; i++) g_o[i] = 0u;

    if (solid) {
        // HDR void-extent block (bit 9 = 1): one FP16 RGBA colour for the whole block
        g_o[0] = 0xFFFFFFFCu;
        g_o[1] = 0xFFFFFFFFu;
        g_o[2] = g_h[0] | (g_h[1] << 16);
        g_o[3] = g_h[2] | (0x3C00u << 16);
    } else {
        vec3 mean = vec3(0.0);
        for (int i = 0; i < 16; i++) mean += g_p[i];
        mean /= 16.0;
        mat3 cov = mat3(0.0);
        for (int i = 0; i < 16; i++) {
            vec3 d = g_p[i] - mean;
            cov += mat3(d * d.x, d * d.y, d * d.z);
        }

        // principal axis: power iteration, started from the column with the largest variance
        int bj = 0;
        float bm = cov[0][0];
        for (int j = 1; j < 3; j++) { if (cov[j][j] > bm) { bm = cov[j][j]; bj = j; } }
        vec3 v = cov[bj];
        for (int it = 0; it < 6; it++) {
            float l = length(v);
            if (l < 1e-6) break;
            v = cov * (v / l);
        }
        float lv = length(v);
        v = (lv > 1e-6) ? v / lv : vec3(0.57735027);

        float tmin = 1e9, tmax = -1e9;
        for (int i = 0; i < 16; i++) {
            float t = dot(g_p[i] - mean, v);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
        vec3 q0 = quantEnd(mean + v * tmin);
        vec3 q1 = quantEnd(mean + v * tmax);

        float bestErr = 1e30;
        vec3 b0 = q0;
        vec3 b1 = q1;
        int bestIdx[16];
        for (int i = 0; i < 16; i++) bestIdx[i] = 0;
        for (int it = 0; it < ASTC_ITERS; it++) {
            float err = assign(dequantEnd(q0), dequantEnd(q1));
            if (err < bestErr) {
                bestErr = err; b0 = q0; b1 = q1;
                for (int i = 0; i < 16; i++) bestIdx[i] = g_idx[i];
            } else break;
            vec3 n0, n1;
            if (!refine(n0, n1)) break;
            q0 = quantEnd(n0);
            q1 = quantEnd(n1);
        }

        setBits(0, 11, 0x53u);            // 4x4 weight grid, 3-bit weights, single plane
        // bits 11..12: partitions - 1 = 0
        setBits(13, 4, 11u);              // CEM 11: HDR RGB direct
        // majcomp = 3 (top bit of v4 and v5): R and G endpoints are 8-bit LNS codes, B is 7-bit
        setBits(17 + 8 * 0, 8, uint(b0.r));
        setBits(17 + 8 * 1, 8, uint(b1.r));
        setBits(17 + 8 * 2, 8, uint(b0.g));
        setBits(17 + 8 * 3, 8, uint(b1.g));
        setBits(17 + 8 * 4, 8, 0x80u | uint(b0.b));
        setBits(17 + 8 * 5, 8, 0x80u | uint(b1.b));
        // weights are stored bit-reversed from the top of the block
        for (int k = 0; k < 16; k++) {
            uint rev = 0u;
            for (int j = 0; j < 3; j++) rev |= ((uint(bestIdx[k]) >> uint(j)) & 1u) << uint(2 - j);
            setBits(128 - (k + 1) * 3, 3, rev);
        }
    }

    int base = (bc.y * u_imageSizeInBlocks.x + bc.x) * 4;
    blocks[base + 0] = g_o[0];
    blocks[base + 1] = g_o[1];
    blocks[base + 2] = g_o[2];
    blocks[base + 3] = g_o[3];
}
)GLSL";

} // namespace dt_detail

// ----------------------------------------------------------------------------
// Transcoder
// ----------------------------------------------------------------------------
class DesktopToAstc {
public:
    // The codec must outlive this object.
    explicit DesktopToAstc(DesktopTexCodec& codec) : m_c(codec) {}
    ~DesktopToAstc() { shutdown(); }
    DesktopToAstc(const DesktopToAstc&) = delete;
    DesktopToAstc& operator=(const DesktopToAstc&) = delete;

    void shutdown() {
        if (m_prog)   { m_c.gl.DeleteProgram(m_prog);   m_prog = 0; }
        if (m_progL)  { m_c.gl.DeleteProgram(m_progL);  m_progL = 0; }
        if (m_progLA) { m_c.gl.DeleteProgram(m_progLA); m_progLA = 0; }
        if (m_progBc4) { m_c.gl.DeleteProgram(m_progBc4); m_progBc4 = 0; }
        if (m_progBc5) { m_c.gl.DeleteProgram(m_progBc5); m_progBc5 = 0; }
        if (m_progHdr) { m_c.gl.DeleteProgram(m_progHdr); m_progHdr = 0; }
        releaseTemp();
    }

    static size_t astcSize(int w, int h) {
        return size_t(DesktopTexCodec::blocksX(w)) * size_t(DesktopTexCodec::blocksY(h)) * 16u;
    }

    // ---- objects ------------------------------------------------------------
    GLuint createAstcBuffer(int w, int h) const {
        GLuint buf = 0;
        m_c.gl.GenBuffers(1, &buf);
        m_c.gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
        m_c.gl.BufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(astcSize(w, h)), nullptr, GL_DYNAMIC_COPY);
        m_c.gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        return buf;
    }

    // Immutable ASTC 4x4 texture. Returns 0 if the driver refuses the format.
    GLuint createAstcTexture(int w, int h, bool srgb = false) const {
        drainErrors();
        GLuint t = m_c.createTexture2D(w, h, srgb ? DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4
                                                  : DT_GL_COMPRESSED_RGBA_ASTC_4x4);
        if (m_c.gl.GetError() != GL_NO_ERROR) {
            std::fprintf(stderr, "[astc] cannot create ASTC 4x4 texture\n");
            m_c.gl.DeleteTextures(1, &t);
            return 0;
        }
        return t;
    }

    // ---- pipeline -----------------------------------------------------------
    // RGBA8 image (immutable texture) -> ASTC blocks in outBuf (from createAstcBuffer).
    bool encodeImage(GLuint rgbaTex, int w, int h, GLuint outBuf) {
        if (!program()) return false;
        const int bx = DesktopTexCodec::blocksX(w), by = DesktopTexCodec::blocksY(h);
        DtGL& gl = m_c.gl;
        gl.UseProgram(m_prog);
        gl.Uniform2i(0, bx, by);
        gl.BindImageTexture(0, rgbaTex, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, outBuf);
        gl.DispatchCompute(GLuint((bx + 7) / 8), GLuint((by + 7) / 8), 1);
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT |
                         DT_GL_PIXEL_BUFFER_BARRIER_BIT);
        return true;
    }

    // RGBA16F image (immutable texture) -> ASTC HDR blocks (CEM 11). Used for BC6H. Sampling needs GL_KHR_texture_compression_astc_hdr.
    bool encodeImageHdr(GLuint rgba16fTex, int w, int h, GLuint outBuf) {
        if (!m_progHdr) {
            const DtString defs = "#define ASTC_ITERS " + dtToString(ASTC_ITERS) + "\n";
            const char* srcs[3] = { DXT1_GLSL_VERSION, defs.c_str(), dt_detail::kAstcEncoderHdr };
            m_progHdr = m_c.buildComputeProgram(srcs, 3, "astc_encode_hdr");
        }
        if (!m_progHdr) return false;
        const int bx = DesktopTexCodec::blocksX(w), by = DesktopTexCodec::blocksY(h);
        DtGL& gl = m_c.gl;
        gl.UseProgram(m_progHdr);
        gl.Uniform2i(0, bx, by);
        gl.BindImageTexture(0, rgba16fTex, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, outBuf);
        gl.DispatchCompute(GLuint((bx + 7) / 8), GLuint((by + 7) / 8), 1);
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT |
                         DT_GL_PIXEL_BUFFER_BARRIER_BIT);
        return true;
    }

    // Luminance / luminance+alpha encoder (BC4: .r -> CEM 0, BC5: .rg -> CEM 4). Same inputs as encodeImage().
    bool encodeImageL(GLuint rgbaTex, int w, int h, GLuint outBuf, bool twoChannels) {
        GLuint& prog = twoChannels ? m_progLA : m_progL;
        if (!prog) {
            const DtString defs = "#define ASTC_ITERS " + dtToString(ASTC_ITERS) + "\n" +
                                     (twoChannels ? "#define ASTC_LA 1\n" : "");
            const char* srcs[3] = { DXT1_GLSL_VERSION, defs.c_str(), dt_detail::kAstcEncoderL };
            prog = m_c.buildComputeProgram(srcs, 3, twoChannels ? "astc_encode_la" : "astc_encode_l");
        }
        if (!prog) return false;
        const int bx = DesktopTexCodec::blocksX(w), by = DesktopTexCodec::blocksY(h);
        DtGL& gl = m_c.gl;
        gl.UseProgram(prog);
        gl.Uniform2i(0, bx, by);
        gl.BindImageTexture(0, rgbaTex, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, outBuf);
        gl.DispatchCompute(GLuint((bx + 7) / 8), GLuint((by + 7) / 8), 1);
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT |
                         DT_GL_PIXEL_BUFFER_BARRIER_BIT);
        return true;
    }

    // BC4 blocks (SSBO) -> ASTC CEM 0 blocks (SSBO) directly. Same output convention as the L encoder (swizzle R,0,0,1).
    bool transcodeBc4Direct(GLuint bcBuf, int w, int h, GLuint outBuf) {
        if (!m_progBc4) {
            const DtString defs = "#define ASTC_ITERS " + dtToString(ASTC_ITERS) + "\n";
            const char* srcs[3] = { DXT1_GLSL_VERSION, defs.c_str(), dt_detail::kBc4ToAstc };
            m_progBc4 = m_c.buildComputeProgram(srcs, 3, "bc4_to_astc");
        }
        if (!m_progBc4) return false;
        const int bx = DesktopTexCodec::blocksX(w), by = DesktopTexCodec::blocksY(h);
        DtGL& gl = m_c.gl;
        gl.UseProgram(m_progBc4);
        gl.Uniform2i(0, bx, by);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bcBuf);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, outBuf);
        gl.DispatchCompute(GLuint((bx + 7) / 8), GLuint((by + 7) / 8), 1);
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT |
                         DT_GL_PIXEL_BUFFER_BARRIER_BIT);
        return true;
    }

    // BC5 blocks (SSBO) -> ASTC CEM 4 blocks (SSBO) directly: dual plane (independent weights per channel) or single plane,
    // whichever is closer. Same output convention as the LA encoder (swizzle R,A,0,1).
    bool transcodeBc5Direct(GLuint bcBuf, int w, int h, GLuint outBuf) {
        if (!m_progBc5) {
            const DtString defs = "#define ASTC_ITERS " + dtToString(ASTC_ITERS) + "\n";
            const char* srcs[3] = { DXT1_GLSL_VERSION, defs.c_str(), dt_detail::kBc5ToAstc };
            m_progBc5 = m_c.buildComputeProgram(srcs, 3, "bc5_to_astc");
        }
        if (!m_progBc5) return false;
        const int bx = DesktopTexCodec::blocksX(w), by = DesktopTexCodec::blocksY(h);
        DtGL& gl = m_c.gl;
        gl.UseProgram(m_progBc5);
        gl.Uniform2i(0, bx, by);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bcBuf);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, outBuf);
        gl.DispatchCompute(GLuint((bx + 7) / 8), GLuint((by + 7) / 8), 1);
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT |
                         DT_GL_PIXEL_BUFFER_BARRIER_BIT);
        return true;
    }

    // BCn blocks (SSBO) -> ASTC blocks (SSBO). src: DT_BC1..DT_BC5, DT_BC7, and DT_BC6H_UF16 / DT_BC6H_SF16 (HDR ASTC).
    // With DT_ASTC_BC45_LA the output of BC4/BC5 is luminance / luminance+alpha (see the header): the texture that
    // receives it needs the swizzle (R,0,0,1) for BC4 and (R,A,0,1) for BC5.
    bool transcode(DtFormat src, GLuint bcBuf, int w, int h, GLuint outBuf) {
        if (dtIsFloatFormat(src)) {                // BC6H: decode to RGBA16F, encode as ASTC HDR
            if (!m_c.ensureDecoder(src)) return false;
            GLuint tmpF = acquireTempF(w, h);
            if (!tmpF) return false;
            m_c.decode(src, bcBuf, w, h, tmpF);    // ends with an image-access barrier
            return encodeImageHdr(tmpF, w, h, outBuf);
        }
#if DT_ASTC_BC45_LA && DT_ASTC_BC4_DIRECT
        if (src == DT_BC4) return transcodeBc4Direct(bcBuf, w, h, outBuf);
#endif
#if DT_ASTC_BC45_LA && DT_ASTC_BC5_DIRECT
        if (src == DT_BC5) return transcodeBc5Direct(bcBuf, w, h, outBuf);
#endif
        if (!m_c.ensureDecoder(src)) return false;
        GLuint tmp = acquireTemp(w, h);
        if (!tmp) return false;
        m_c.decode(src, bcBuf, w, h, tmp);        // ends with an image-access barrier
#if DT_ASTC_BC45_LA
        if (src == DT_BC4) return encodeImageL(tmp, w, h, outBuf, false);
        if (src == DT_BC5) return encodeImageL(tmp, w, h, outBuf, true);
#endif
        return encodeImage(tmp, w, h, outBuf);
    }

    // ASTC blocks (SSBO) -> hardware ASTC texture, GPU side (PBO), no CPU copy.
    bool uploadToAstcTexture(GLuint astcBuf, GLuint astcTex, int w, int h) const {
        DtGL& gl = m_c.gl;
        drainErrors();
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, astcBuf);
        gl.BindTexture(GL_TEXTURE_2D, astcTex);
        // texture and buffer were created with the same format family: fmt comes from the texture
        gl.CompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, m_texFormat,
                                   GLsizei(astcSize(w, h)), nullptr);
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        return gl.GetError() == GL_NO_ERROR;
    }

    // BCn bytes from the CPU -> ASTC texture (0 on failure). Frees all temporaries.
    GLuint transcodeToTexture(DtFormat src, const void* bc, size_t size, int w, int h, bool srgb = false) {
        const size_t need = DesktopTexCodec::compressedSize(src, w, h);
        if (!bc || size < need) return 0;
        DtGL& gl = m_c.gl;

        GLuint in = m_c.createCompressedBuffer(src, w, h);
        gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, in);
        gl.BufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(need), bc, GL_DYNAMIC_COPY);
        gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

        GLuint out = createAstcBuffer(w, h);
        GLuint tex = 0;
        if (transcode(src, in, w, h, out)) {
            tex = createAstcTexture(w, h, srgb);
            m_texFormat = srgb ? DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4 : DT_GL_COMPRESSED_RGBA_ASTC_4x4;
            if (tex && !uploadToAstcTexture(out, tex, w, h)) {
                std::fprintf(stderr, "[astc] upload to ASTC texture failed\n");
                gl.DeleteTextures(1, &tex);
                tex = 0;
            }
        }
        gl.DeleteBuffers(1, &out);
        gl.DeleteBuffers(1, &in);
        return tex;
    }

    // ASTC blocks to the CPU (e.g. to write a .astc file or to compare with astcenc).
    std::vector<uint8_t> readbackAstc(GLuint astcBuf, int w, int h) const {
        std::vector<uint8_t> out(astcSize(w, h));
        m_c.gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, astcBuf);
        void* p = m_c.gl.MapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(out.size()), GL_MAP_READ_BIT);
        if (p) {
            std::memcpy(out.data(), p, out.size());
            m_c.gl.UnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        }
        m_c.gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        return out;
    }

    // Set before uploadToAstcTexture() when you call it directly with an sRGB texture.
    void setTextureFormat(bool srgb) {
        m_texFormat = srgb ? DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4 : DT_GL_COMPRESSED_RGBA_ASTC_4x4;
    }

private:
    DesktopTexCodec& m_c;
    GLuint m_prog = 0, m_progL = 0, m_progLA = 0, m_progBc4 = 0, m_progBc5 = 0, m_progHdr = 0;
    GLuint m_tmp = 0, m_tmpF = 0;
    int    m_tmpW = 0, m_tmpH = 0, m_tmpFW = 0, m_tmpFH = 0;
    GLenum m_texFormat = DT_GL_COMPRESSED_RGBA_ASTC_4x4;

    void drainErrors() const { for (int i = 0; i < 8 && m_c.gl.GetError() != GL_NO_ERROR; i++) {} }

    GLuint program() {
        if (!m_prog) {
            const DtString defs = "#define ASTC_ITERS " + dtToString(ASTC_ITERS) + "\n";
            const char* srcs[3] = { DXT1_GLSL_VERSION, defs.c_str(), dt_detail::kAstcEncoder };
            m_prog = m_c.buildComputeProgram(srcs, 3, "astc_encode");
        }
        return m_prog;
    }

    // Reused RGBA8 scratch image for the decoded BCn data.
    GLuint acquireTemp(int w, int h) {
        if (m_tmp && m_tmpW == w && m_tmpH == h) return m_tmp;
        releaseTemp();
        m_tmp = m_c.createTexture2D(w, h, GL_RGBA8);
        m_tmpW = w; m_tmpH = h;
        return m_tmp;
    }
    // Reused RGBA16F scratch image for decoded BC6H data.
    GLuint acquireTempF(int w, int h) {
        if (m_tmpF && m_tmpFW == w && m_tmpFH == h) return m_tmpF;
        if (m_tmpF) { m_c.gl.DeleteTextures(1, &m_tmpF); m_tmpF = 0; }
        m_tmpF = m_c.createTexture2D(w, h, GL_RGBA16F);
        m_tmpFW = w; m_tmpFH = h;
        return m_tmpF;
    }
    void releaseTemp() {
        if (m_tmp)  { m_c.gl.DeleteTextures(1, &m_tmp);  m_tmp = 0; }
        if (m_tmpF) { m_c.gl.DeleteTextures(1, &m_tmpF); m_tmpF = 0; }
    }
};
