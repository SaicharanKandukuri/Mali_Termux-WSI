// gl_desktop_astc.h
// BCn (BC1..BC5, BC7) -> ASTC 4x4 (LDR) on the GPU, on-the-fly, with compute shaders.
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
//   - BC6H (HDR) is not supported (LDR ASTC output only).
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

    // Luminance / luminance+alpha encoder (BC4: .r -> CEM 0, BC5: .rg -> CEM 4). Same inputs as encodeImage().
    bool encodeImageL(GLuint rgbaTex, int w, int h, GLuint outBuf, bool twoChannels) {
        GLuint& prog = twoChannels ? m_progLA : m_progL;
        if (!prog) {
            const std::string defs = "#define ASTC_ITERS " + std::to_string(ASTC_ITERS) + "\n" +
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

    // BCn blocks (SSBO) -> ASTC blocks (SSBO). src: DT_BC1..DT_BC5, DT_BC7.
    // With DT_ASTC_BC45_LA the output of BC4/BC5 is luminance / luminance+alpha (see the header): the texture that
    // receives it needs the swizzle (R,0,0,1) for BC4 and (R,A,0,1) for BC5.
    bool transcode(DtFormat src, GLuint bcBuf, int w, int h, GLuint outBuf) {
        if (dtIsFloatFormat(src)) {
            std::fprintf(stderr, "[astc] BC6H (HDR) is not supported by the LDR ASTC encoder\n");
            return false;
        }
        if (!m_c.ensure(src)) return false;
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
    GLuint m_prog = 0, m_progL = 0, m_progLA = 0;
    GLuint m_tmp = 0;
    int    m_tmpW = 0, m_tmpH = 0;
    GLenum m_texFormat = DT_GL_COMPRESSED_RGBA_ASTC_4x4;

    void drainErrors() const { for (int i = 0; i < 8 && m_c.gl.GetError() != GL_NO_ERROR; i++) {} }

    GLuint program() {
        if (!m_prog) {
            const std::string defs = "#define ASTC_ITERS " + std::to_string(ASTC_ITERS) + "\n";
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
    void releaseTemp() {
        if (m_tmp) { m_c.gl.DeleteTextures(1, &m_tmp); m_tmp = 0; }
    }
};
