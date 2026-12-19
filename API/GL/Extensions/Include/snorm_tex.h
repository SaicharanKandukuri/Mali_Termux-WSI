#pragma once
// snorm_tex.h: GL helpers for emulated textures from snorm_emu.h.
// Requires ES 3.2 (glCopyImageSubData). Functions modify
// GL_TEXTURE_2D (active unit) and GL_FRAMEBUFFER bindings.
#include <GLES3/gl32.h>
#include "snorm_emu.h"

namespace snorm_emu {

struct Format {
    GLenum internal, external, type;
    int channels, bits;
    float scale() const { return (float)maxInt(bits); }
};

constexpr Format R8    {GL_R8I,     GL_RED_INTEGER,  GL_BYTE,  1, 8};
constexpr Format RG8   {GL_RG8I,    GL_RG_INTEGER,   GL_BYTE,  2, 8};
constexpr Format RGBA8 {GL_RGBA8I,  GL_RGBA_INTEGER, GL_BYTE,  4, 8};
constexpr Format R16   {GL_R16I,    GL_RED_INTEGER,  GL_SHORT, 1, 16};
constexpr Format RG16  {GL_RG16I,   GL_RG_INTEGER,   GL_SHORT, 2, 16};
constexpr Format RGBA16{GL_RGBA16I, GL_RGBA_INTEGER, GL_SHORT, 4, 16};

struct Texture {
    GLuint id;
    int w, h;
    Format fmt;
};

// data: CPU pointer or offset if a GL_PIXEL_UNPACK_BUFFER is bound.
// rowTexels: row length in texels (0 = no extra stride).
inline void upload(const Texture& t, const void* data, int rowTexels = 0) {
    GLint align = 4, row = 0;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rowTexels);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h,
                    t.fmt.external, t.fmt.type, data);
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
}

// Without data, contents are undefined until upload, clear, or render.
inline Texture create(const Format& f, int w, int h) {
    Texture t{0, w, h, f};
    glGenTextures(1, &t.id);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glTexStorage2D(GL_TEXTURE_2D, 1, f.internal, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

// Returns 0 if the FBO is not complete.
inline GLuint createFbo(const Texture& t) {
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, t.id, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glDeleteFramebuffers(1, &fbo);
        return 0;
    }
    return fbo;
}

// Respects scissor and color mask state.
inline void clear(GLuint fbo, const Format& f,
                  float r, float g, float b, float a) {
    const GLint v[4] = {encode(r, f.bits), encode(g, f.bits),
                        encode(b, f.bits), encode(a, f.bits)};
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glClearBufferiv(GL_COLOR, 0, v);
}

// Same dimensions and same format.
inline void copy(const Texture& src, const Texture& dst) {
    glCopyImageSubData(src.id, GL_TEXTURE_2D, 0, 0, 0, 0,
                       dst.id, GL_TEXTURE_2D, 0, 0, 0, 0,
                       src.w, src.h, 1);
}

inline void destroy(Texture& t) {
    glDeleteTextures(1, &t.id);
    t.id = 0;
}

// Blend shader: fragmentSource(BLEND_BODY).
// uDst = COPY of destination; render into the original.
// uSrc = emulated source; vUV comes from vertex shader.
static const char* const BLEND_BODY = R"GLSL(
uniform isampler2D uSrc;
uniform isampler2D uDst;
uniform float uScale;      // fmt.scale()
uniform int uChannels;     // fmt.channels, same for src and dst
uniform ivec3 uRGB;        // op, src factor, dst factor
uniform ivec3 uAlpha;      // op, src factor, dst factor
uniform vec4 uBlendFactor;
uniform int uMask;         // 15 = RGBA
in vec2 vUV;
out ivec4 oColor;
void main() {
    vec4 src = sampleSnormLinear(uSrc, vUV, vec2(textureSize(uSrc, 0)),
                                 uScale, uChannels);
    ivec4 dst = texelFetch(uDst, ivec2(gl_FragCoord.xy), 0);
    // For R/RG, read alpha is integer 1; set it to 1.0
    if (uChannels < 4) dst.a = int(uScale);
    oColor = blendSnormN(dst, src, uRGB.x, uRGB.y, uRGB.z,
                         uAlpha.x, uAlpha.y, uAlpha.z,
                         uBlendFactor, uMask, uScale);
}
)GLSL";

} // namespace snorm_emu
