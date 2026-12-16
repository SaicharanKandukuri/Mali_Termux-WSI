#pragma once
// gl_bc_snorm.h - BC4_SNORM / BC5_SNORM -> native GL_R8_SNORM / GL_RG8_SNORM (GLES 3.1 compute, no desktop GL).
//
// Why not ASTC like the UNORM formats: ASTC LDR has no signed data. GL_R8_SNORM / GL_RG8_SNORM are core ES 3.0, texture
// filterable (hardware bilinear, mips, anisotropy), and sample as (r,0,0,1) / (r,g,0,1) exactly like D3D, so the shader
// translator needs no change and no bias / swizzle.
//
// Cost: 1 byte/texel (BC4) and 2 bytes/texel (BC5): 2x the BCn size, 1x / 2x the ASTC size. Precision: int8 (127 steps).
//
// Pipeline (same shape as DesktopToAstc): BC blocks (SSBO) --compute--> int8 texels (SSBO, rows padded to 4 bytes)
//   --glTexSubImage2D/3D from a PIXEL_UNPACK_BUFFER (GL_RED / GL_RG, GL_BYTE)--> texture.
//
// BC4_SNORM decode (D3D10 / DirectXTex): r0, r1 = int8 endpoints, value = max(int8 / 127, -1.0).
//   r0 > r1 (signed compare): 6 interpolated values ((8-k) r0 + (k-1) r1) / 7 for k = 2..7
//   r0 <= r1               : 4 interpolated ((6-k) r0 + (k-1) r1) / 5 for k = 2..5, index 6 = -1.0, index 7 = +1.0
//   BC5 = two BC4 blocks (R then G).
// Stored value = round(v * 127) clamped to -127..127 (never -128).
//
// Usage:
//   DesktopTexCodec codec; codec.init(getProc);
//   BcSnormTranscoder snorm(codec);
//   GLuint in  = codec.createCompressedBuffer(DT_BC4 /*or DT_BC5: same block sizes*/, w, h);   // filled with the BC blocks
//   GLuint out = snorm.createBuffer(w, h, 1 /*or 2*/);
//   snorm.transcode(1, in, w, h, out);
//   // upload: PixelStorei(GL_UNPACK_ROW_LENGTH, snorm.rowLengthTexels(w, channels)); BindBuffer(GL_PIXEL_UNPACK_BUFFER, out);
//   //         TexSubImage2D(..., w, h, channels == 2 ? GL_RG : GL_RED, GL_BYTE, nullptr);
#include "gl_desktop_texture.h"

#ifndef DT_GL_PIXEL_BUFFER_BARRIER_BIT
#define DT_GL_PIXEL_BUFFER_BARRIER_BIT 0x00000080
#endif

#include <cstdint>
#include <cstdio>
#include <string>

namespace dt_detail {

static const char* kBcSnormToInt8 = R"GLSL(
precision highp float;
precision highp int;
layout(local_size_x = 8, local_size_y = 8) in;
layout(location = 0) uniform ivec2 u_size;       // texels (w, h)
layout(location = 1) uniform ivec2 u_words;      // output words per row, rows (= h)
layout(std430, binding = 0) readonly buffer BcBuffer { uint bcw[]; };
layout(std430, binding = 1) writeonly buffer OutBuffer { uint outw[]; };

// one texel of a BC4_SNORM block as an int8 value
int snormTexel(uint w0, uint w1, int pix) {
    int r0i = int(w0 & 255u);
    int r1i = int((w0 >> 8) & 255u);
    if (r0i > 127) r0i -= 256;
    if (r1i > 127) r1i -= 256;
    float r0 = max(float(r0i) / 127.0, -1.0);
    float r1 = max(float(r1i) / 127.0, -1.0);
    uint lo = (w0 >> 16) | (w1 << 16);
    uint hi = w1 >> 16;
    int pos = 3 * pix;
    uint code;
    if (pos + 3 <= 32)  code = (lo >> uint(pos)) & 7u;
    else if (pos >= 32) code = (hi >> uint(pos - 32)) & 7u;
    else                code = ((lo >> 30u) | (hi << 2u)) & 7u;
    int c = int(code);
    float v;
    if (c == 0)            v = r0;
    else if (c == 1)       v = r1;
    else if (r0i > r1i)    v = (float(8 - c) * r0 + float(c - 1) * r1) / 7.0;
    else if (c < 6)        v = (float(6 - c) * r0 + float(c - 1) * r1) / 5.0;
    else                   v = (c == 6) ? -1.0 : 1.0;
    float m = floor(abs(v) * 127.0 + 0.5);
    int q = int(v < 0.0 ? -m : m);
    return clamp(q, -127, 127);
}

void main() {
    ivec2 g = ivec2(gl_GlobalInvocationID.xy);   // x = output word, y = texel row
    if (g.x >= u_words.x || g.y >= u_words.y) return;
    int bx = (u_size.x + 3) / 4;
    uint word = 0u;
#ifdef SN_RG
    for (int i = 0; i < 2; i++) {                // 2 texels (R, G bytes) per word
        int x = g.x * 2 + i;
        if (x >= u_size.x) continue;
        int blk = (g.y >> 2) * bx + (x >> 2);
        int pix = ((g.y & 3) << 2) | (x & 3);
        uint r0 = bcw[blk * 4 + 0];
        uint r1 = bcw[blk * 4 + 1];
        uint g0 = bcw[blk * 4 + 2];
        uint g1 = bcw[blk * 4 + 3];
        uint rv = uint(snormTexel(r0, r1, pix)) & 255u;
        uint gv = uint(snormTexel(g0, g1, pix)) & 255u;
        word |= (rv << uint(16 * i)) | (gv << uint(16 * i + 8));
    }
#else
    for (int i = 0; i < 4; i++) {                // 4 texels per word
        int x = g.x * 4 + i;
        if (x >= u_size.x) continue;
        int blk = (g.y >> 2) * bx + (x >> 2);
        int pix = ((g.y & 3) << 2) | (x & 3);
        uint r0 = bcw[blk * 2 + 0];
        uint r1 = bcw[blk * 2 + 1];
        word |= (uint(snormTexel(r0, r1, pix)) & 255u) << uint(8 * i);
    }
#endif
    outw[g.y * u_words.x + g.x] = word;
}
)GLSL";

} // namespace dt_detail

class BcSnormTranscoder {
public:
    // The codec must outlive this object.
    explicit BcSnormTranscoder(DesktopTexCodec& codec) : m_c(codec) {}
    ~BcSnormTranscoder() { shutdown(); }
    BcSnormTranscoder(const BcSnormTranscoder&) = delete;
    BcSnormTranscoder& operator=(const BcSnormTranscoder&) = delete;

    void shutdown() {
        for (GLuint& p : m_prog) if (p) { m_c.gl.DeleteProgram(p); p = 0; }
    }

    // Output rows are padded to 4 bytes. With GL_UNPACK_ALIGNMENT 1 upload with GL_UNPACK_ROW_LENGTH = rowLengthTexels().
    static uint32_t pitchBytes(int w, int channels) { return (uint32_t(w) * uint32_t(channels) + 3u) & ~3u; }
    static uint32_t rowLengthTexels(int w, int channels) { return pitchBytes(w, channels) / uint32_t(channels); }
    static size_t   outSize(int w, int h, int channels) { return size_t(pitchBytes(w, channels)) * size_t(h); }

    GLuint createBuffer(int w, int h, int channels) const {
        GLuint buf = 0;
        m_c.gl.GenBuffers(1, &buf);
        m_c.gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
        m_c.gl.BufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(outSize(w, h, channels)), nullptr, GL_DYNAMIC_COPY);
        m_c.gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        return buf;
    }

    // channels: 1 = BC4_SNORM blocks (8 B), 2 = BC5_SNORM blocks (16 B). bcBuf holds the tightly packed blocks.
    bool transcode(int channels, GLuint bcBuf, int w, int h, GLuint outBuf) {
        if (channels != 1 && channels != 2) return false;
        GLuint& prog = m_prog[channels - 1];
        if (!prog) {
            const char* defs = channels == 2 ? "#define SN_RG 1\n" : "";
            const char* srcs[3] = { DXT1_GLSL_VERSION, defs, dt_detail::kBcSnormToInt8 };
            prog = m_c.buildComputeProgram(srcs, 3, channels == 2 ? "bc5_snorm_to_rg8" : "bc4_snorm_to_r8");
        }
        if (!prog) return false;
        const int words = int(pitchBytes(w, channels) / 4u);
        DtGL& gl = m_c.gl;
        gl.UseProgram(prog);
        gl.Uniform2i(0, w, h);
        gl.Uniform2i(1, words, h);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bcBuf);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, outBuf);
        gl.DispatchCompute(GLuint((words + 7) / 8), GLuint((h + 7) / 8), 1);
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT | DT_GL_PIXEL_BUFFER_BARRIER_BIT);
        return true;
    }

private:
    DesktopTexCodec& m_c;
    GLuint m_prog[2] = { 0, 0 };
};
