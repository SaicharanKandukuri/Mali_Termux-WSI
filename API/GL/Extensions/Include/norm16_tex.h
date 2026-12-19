#pragma once
// norm16_tex.h: unified GL helpers for emulated 16-bit normalized textures
// (EXT_texture_norm16 replacement) on ES 3.2:
//   R16 / RG16 / RGBA16 UNORM  -> R16UI / RG16UI / RGBA16UI  (unorm_emu.h)
//   R16 / RG16 / RGBA16 SNORM  -> R16I  / RG16I  / RGBA16I   (snorm_emu.h)
//
// Requires snorm_tex.h, snorm_emu.h, unorm_tex.h, unorm_emu.h next to it.
// Functions modify GL_TEXTURE_2D (active unit) and GL_FRAMEBUFFER bindings
// (readbackRaw modifies GL_READ_FRAMEBUFFER).
//
// Shader side:
//   unorm: usampler2D, out uvec4, sampleUnormLinear / blendUnormN
//   snorm: isampler2D, out ivec4, sampleSnormLinear / blendSnormN
//   Both libraries in one shader: norm16::fragmentSource(body).
//   Blend shader: norm16::blendFragmentSource(fmt) (uniforms as in
//   snorm_tex.h / unorm_tex.h BLEND_BODY; uScale = fmt.scale()).
//
// norm16::Blender: D3D11-style blending (all factors/ops/write mask) of a
// source texture onto an emulated destination (ping-pong handled internally).
//
// float <-> raw conversion runs on the GPU (norm16::Converter, GLSL ES 3.00),
// not on the CPU. The CPU reference (snorm_emu::encode/decode,
// unorm_emu::encode/decode) stays in the emu headers for tests.
//
// Status: UNORM path never run on a device. SNORM path = existing code.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "snorm_tex.h"
#include "unorm_tex.h"

namespace norm16 {

enum class Kind { Unorm, Snorm };

struct Format {
    Kind kind;
    int channels;                       // 1, 2 or 4
    bool isSnorm() const { return kind == Kind::Snorm; }
    float scale() const { return isSnorm() ? 32767.0f : 65535.0f; }
};

constexpr Format R16_UNORM   {Kind::Unorm, 1};
constexpr Format RG16_UNORM  {Kind::Unorm, 2};
constexpr Format RGBA16_UNORM{Kind::Unorm, 4};
constexpr Format R16_SNORM   {Kind::Snorm, 1};
constexpr Format RG16_SNORM  {Kind::Snorm, 2};
constexpr Format RGBA16_SNORM{Kind::Snorm, 4};

struct Texture {
    GLuint id;
    int w, h;
    Format fmt;
};

// ---- mapping to the underlying emulation formats ----
inline snorm_emu::Format toSnorm(const Format& f) {
    return f.channels == 1 ? snorm_emu::R16
         : f.channels == 2 ? snorm_emu::RG16 : snorm_emu::RGBA16;
}
inline unorm_emu::Format toUnorm(const Format& f) {
    return f.channels == 1 ? unorm_emu::R16
         : f.channels == 2 ? unorm_emu::RG16 : unorm_emu::RGBA16;
}
inline snorm_emu::Texture toSnorm(const Texture& t) { return {t.id, t.w, t.h, toSnorm(t.fmt)}; }
inline unorm_emu::Texture toUnorm(const Texture& t) { return {t.id, t.w, t.h, toUnorm(t.fmt)}; }

inline GLenum internalFormat(const Format& f) {
    return f.isSnorm() ? toSnorm(f).internal : toUnorm(f).internal;
}

// ---- Texture management ----
// Without data, contents are undefined until upload, clear, or render.
inline Texture create(const Format& f, int w, int h) {
    const GLuint id = f.isSnorm() ? snorm_emu::create(toSnorm(f), w, h).id
                                  : unorm_emu::create(toUnorm(f), w, h).id;
    return {id, w, h, f};
}

// raw: CPU pointer to int16_t (SNORM) / uint16_t (UNORM), or offset if a
// GL_PIXEL_UNPACK_BUFFER is bound. rowTexels: row length in texels (0 = tight).
inline void upload(const Texture& t, const void* raw, int rowTexels = 0) {
    if (t.fmt.isSnorm()) snorm_emu::upload(toSnorm(t), raw, rowTexels);
    else                 unorm_emu::upload(toUnorm(t), raw, rowTexels);
}

// Returns 0 if the FBO is not complete.
inline GLuint createFbo(const Texture& t) { return unorm_emu::createFbo(toUnorm(t)); }

// Respects scissor and color mask state. SNORM: glClearBufferiv,
// UNORM: glClearBufferuiv.
inline void clear(GLuint fbo, const Format& f, float r, float g, float b, float a) {
    if (f.isSnorm()) snorm_emu::clear(fbo, toSnorm(f), r, g, b, a);
    else             unorm_emu::clear(fbo, toUnorm(f), r, g, b, a);
}

// Same dimensions, same kind and channels. Returns false (no GL call) otherwise.
inline bool copy(const Texture& src, const Texture& dst) {
    if (src.w != dst.w || src.h != dst.h ||
        src.fmt.kind != dst.fmt.kind || src.fmt.channels != dst.fmt.channels)
        return false;
    glCopyImageSubData(src.id, GL_TEXTURE_2D, 0, 0, 0, 0,
                       dst.id, GL_TEXTURE_2D, 0, 0, 0, 0, src.w, src.h, 1);
    return true;
}

// Bit-for-bit reinterpret copy between emulated and native textures
// (e.g. R16UI <-> R16_EXT, R16I <-> R16_SNORM_EXT). Only usable on drivers
// with native norm16 (e.g. Adreno); Mali has none. Formats must be in the
// same view class; check glGetError().
inline void copyRaw(GLuint srcTex, GLuint dstTex, int w, int h) {
    glCopyImageSubData(srcTex, GL_TEXTURE_2D, 0, 0, 0, 0,
                       dstTex, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
}

inline void destroy(Texture& t) {
    glDeleteTextures(1, &t.id);
    t.id = 0;
}

// Reads raw values from the FBO (GL_RGBA_INTEGER; GL_INT for SNORM,
// GL_UNSIGNED_INT for UNORM). out gets w*h*4 values (R/RG: missing channels
// read as 0, alpha as 1). Returns false on GL error.
inline bool readbackRaw(GLuint fbo, Kind k, int x, int y, int w, int h,
                        std::vector<int32_t>& out) {
    out.assign((size_t)w * h * 4, 0);
    GLint pack = 4, packRow = 0;
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &packRow);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glReadPixels(x, y, w, h, GL_RGBA_INTEGER,
                 k == Kind::Snorm ? GL_INT : GL_UNSIGNED_INT, out.data());
    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    glPixelStorei(GL_PACK_ROW_LENGTH, packRow);
    return glGetError() == GL_NO_ERROR;
}

inline bool hasExtension(const char* name) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i) {
        const GLubyte* e = glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && std::strcmp((const char*)e, name) == 0) return true;
    }
    return false;
}

// True if libGLESv2_shim emulates GL_EXT_texture_norm16 (R16F/R32F storage; it lists
// GL_SHIM_texture_norm16_emulated). Such "norm16" does not clamp on write/blend and
// with half storage has only 11 bits of precision.
inline bool hasShimNorm16() { return hasExtension("GL_SHIM_texture_norm16_emulated"); }

// True only for REAL native GL_EXT_texture_norm16 (e.g. Adreno). Always false on Mali,
// including when a shim lists the extension name for its own emulation.
inline bool hasNativeNorm16() {
    return hasExtension("GL_EXT_texture_norm16") && !hasShimNorm16();
}

// ---- GPU conversion (GLSL ES 3.00): float <-> raw ----
// Encode: float data -> R32F/RG32F/RGBA32F staging texture -> fullscreen pass
//         -> integer render target of the emulated texture.
// Decode: emulated texture -> fullscreen pass -> RGBA32F target -> glReadPixels.
// RGBA32F as a render target is core in ES 3.2 (EXT_color_buffer_float).
// Rounding is half away from zero, same as std::lround in snorm_emu::encode /
// unorm_emu::encode. Decode divides by the scale (1 ulp on GPUs without exact
// division). NaN input is not mapped to 0 (clamp(NaN) is undefined in GLSL).
// Missing alpha (R/RG) decodes to 1.0, like sampleSnormLinear/sampleUnormLinear.
//
// Each call saves and restores: current program, viewport, draw/read FBO,
// active texture + unit 0/1 bindings, pixel unpack buffer, UNPACK/PACK row length,
// GL_SCISSOR_TEST, GL_BLEND, GL_CULL_FACE, GL_RASTERIZER_DISCARD, color mask.
// It drains pending glGetError() errors first. Programs are compiled lazily;
// destroy() while the GL context is current.
namespace detail {

inline void replaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size())
        s.replace(p, from.size(), to);
}

inline const char* convVs() {
    return "#version 300 es\n"
           "void main() {\n"
           "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
           "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
           "}\n";
}

// float texture -> raw integers
inline std::string encodeFs(Kind k) {
    std::string s = R"GLSL(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform sampler2D uSrc;
out @OUT@ oColor;
// Round half away from zero (= std::lround). Not floor(x + 0.5): that is
// wrong in fp32 for x just below .5.
float roundHalfAway(float x) {
    float a = abs(x);
    float f = floor(a);
    return sign(x) * (f + ((a - f) >= 0.5 ? 1.0 : 0.0));
}
void main() {
    vec4 v = clamp(texelFetch(uSrc, ivec2(gl_FragCoord.xy), 0), @LO@, 1.0) * @SCALE@;
    oColor = @OUT@(roundHalfAway(v.x), roundHalfAway(v.y),
                   roundHalfAway(v.z), roundHalfAway(v.w));
}
)GLSL";
    const bool sn = k == Kind::Snorm;
    replaceAll(s, "@OUT@", sn ? "ivec4" : "uvec4");
    replaceAll(s, "@LO@", sn ? "-1.0" : "0.0");
    replaceAll(s, "@SCALE@", sn ? "32767.0" : "65535.0");
    return s;
}

// raw integers -> RGBA32F
inline std::string decodeFs(Kind k) {
    std::string s = R"GLSL(#version 300 es
precision highp float;
precision highp int;
precision highp @SAMPLER@;
uniform @SAMPLER@ uSrc;
uniform int uChannels;
out vec4 oColor;
void main() {
    vec4 v = vec4(texelFetch(uSrc, ivec2(gl_FragCoord.xy), 0));
    oColor = @DEC@;
    if (uChannels < 4) oColor.a = 1.0;
}
)GLSL";
    const bool sn = k == Kind::Snorm;
    replaceAll(s, "@SAMPLER@", sn ? "isampler2D" : "usampler2D");
    replaceAll(s, "@DEC@", sn ? "max(v / 32767.0, vec4(-1.0))" : "v / 65535.0");
    return s;
}

inline void floatFormat(int channels, GLenum& internal, GLenum& external) {
    if (channels == 1)      { internal = GL_R32F;    external = GL_RED;  }
    else if (channels == 2) { internal = GL_RG32F;   external = GL_RG;   }
    else                    { internal = GL_RGBA32F; external = GL_RGBA; }
}

inline void drainErrors() {
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
}

// Saves the state a conversion pass touches and sets what it needs
// (unit 0 active, no scissor/blend/cull/discard, full color mask).
struct StateGuard {
    GLint prog = 0, drawFbo = 0, readFbo = 0, activeTex = 0, tex0 = 0, tex1 = 0, vp[4] = {};
    GLint pbo = 0, unpackRow = 0, packRow = 0;
    GLboolean scissor, blend, cull, discard, mask[4];
    StateGuard() {
        glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        glGetIntegerv(GL_VIEWPORT, vp);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
        glActiveTexture(GL_TEXTURE1);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex1);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &unpackRow);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &packRow);
        scissor = glIsEnabled(GL_SCISSOR_TEST);
        blend   = glIsEnabled(GL_BLEND);
        cull    = glIsEnabled(GL_CULL_FACE);
        discard = glIsEnabled(GL_RASTERIZER_DISCARD);
        glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_RASTERIZER_DISCARD);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    ~StateGuard() {
        glColorMask(mask[0], mask[1], mask[2], mask[3]);
        if (discard) glEnable(GL_RASTERIZER_DISCARD);
        if (cull)    glEnable(GL_CULL_FACE);
        if (blend)   glEnable(GL_BLEND);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        glPixelStorei(GL_PACK_ROW_LENGTH, packRow);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, unpackRow);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)pbo);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, (GLuint)tex1);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
        glActiveTexture((GLenum)activeTex);
        glViewport(vp[0], vp[1], vp[2], vp[3]);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)drawFbo);
        // the caller's program may have been deleted while current: glUseProgram(dead name) = GL_INVALID_VALUE
        glUseProgram(glIsProgram((GLuint)prog) ? (GLuint)prog : 0);
    }
};

// Compiles + links a program; on failure returns 0 and puts the log in err.
inline GLuint buildProgram(const char* vsSrc, const char* fsSrc, std::string& err) {
    auto compile = [&](GLenum type, const char* src) -> GLuint {
        const GLuint sh = glCreateShader(type);
        glShaderSource(sh, 1, &src, nullptr);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048] = {};
            glGetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
            err = std::string(type == GL_VERTEX_SHADER ? "vertex shader: " : "fragment shader: ") + log;
            glDeleteShader(sh);
            return 0;
        }
        return sh;
    };
    const GLuint v = compile(GL_VERTEX_SHADER, vsSrc);
    if (!v) return 0;
    const GLuint f = compile(GL_FRAGMENT_SHADER, fsSrc);
    if (!f) { glDeleteShader(v); return 0; }
    const GLuint prog = glCreateProgram();
    glAttachShader(prog, v);
    glAttachShader(prog, f);
    glLinkProgram(prog);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        err = std::string("link: ") + log;
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

// Fullscreen triangle with vUV in [0,1] over the visible area.
inline const char* blendVs() {
    return "#version 300 es\n"
           "out vec2 vUV;\n"
           "void main() {\n"
           "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
           "    vUV = p;\n"
           "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
           "}\n";
}

} // namespace detail

class Converter {
public:
    Converter() = default;
    Converter(const Converter&) = delete;
    Converter& operator=(const Converter&) = delete;

    // data: CPU pointer, channels interleaved (UNORM 0..1, SNORM -1..1; values
    // outside are clamped). rowTexels = source row stride in texels (0 = tight).
    // Writes the whole texture. Returns false on error (see error()).
    bool uploadFloat(const Texture& dst, const float* data, int rowTexels = 0) {
        err_.clear();
        if (!data) { err_ = "null data"; return false; }
        const GLuint prog = program(false, dst.fmt.kind);
        if (!prog) return false;
        detail::drainErrors();
        bool ok = false;
        {   // scope of the state guard: the caller's state is restored at the closing brace
        detail::StateGuard guard;

        GLenum ifmt, efmt;
        detail::floatFormat(dst.fmt.channels, ifmt, efmt);
        GLuint stage = 0;
        glGenTextures(1, &stage);
        glBindTexture(GL_TEXTURE_2D, stage);
        glTexStorage2D(GL_TEXTURE_2D, 1, ifmt, dst.w, dst.h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rowTexels);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, dst.w, dst.h, efmt, GL_FLOAT, data);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

        const GLuint fbo = unorm_emu::createFbo(toUnorm(dst));  // same for snorm: only the id is used
        ok = fbo != 0;
        if (!ok) err_ = "destination FBO incomplete";
        if (ok) {
            glViewport(0, 0, dst.w, dst.h);
            glUseProgram(prog);
            glUniform1i(glGetUniformLocation(prog, "uSrc"), 0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glDeleteFramebuffers(1, &fbo);
        }
        glDeleteTextures(1, &stage);
        }
        if (ok && glGetError() != GL_NO_ERROR) { err_ = "GL error"; ok = false; }
        return ok;
    }

    // out = w*h*4 floats (RGBA, row 0 = y 0). R/RG: missing channels 0, alpha 1.
    bool readbackFloat(const Texture& src, std::vector<float>& out) {
        err_.clear();
        const GLuint prog = program(true, src.fmt.kind);
        if (!prog) return false;
        detail::drainErrors();
        bool ok = false;
        {   // scope of the state guard
        detail::StateGuard guard;

        GLuint tgt = 0, fbo = 0;
        glGenTextures(1, &tgt);
        glBindTexture(GL_TEXTURE_2D, tgt);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, src.w, src.h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tgt, 0);
        ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (!ok) err_ = "RGBA32F target not renderable";
        if (ok) {
            glBindTexture(GL_TEXTURE_2D, src.id);               // unit 0 = source
            glViewport(0, 0, src.w, src.h);
            glUseProgram(prog);
            glUniform1i(glGetUniformLocation(prog, "uSrc"), 0);
            glUniform1i(glGetUniformLocation(prog, "uChannels"), src.fmt.channels);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            out.assign((size_t)src.w * src.h * 4, 0.0f);
            glReadPixels(0, 0, src.w, src.h, GL_RGBA, GL_FLOAT, out.data());
        }
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &tgt);
        }
        if (ok && glGetError() != GL_NO_ERROR) { err_ = "GL error"; ok = false; }
        return ok;
    }

    void destroy() {
        for (auto& row : prog_)
            for (GLuint& p : row) { if (p) glDeleteProgram(p); p = 0; }
    }
    const std::string& error() const { return err_; }

private:
    GLuint prog_[2][2] = {{0, 0}, {0, 0}};   // [decode][snorm]
    std::string err_;

    GLuint program(bool decode, Kind k) {
        GLuint& p = prog_[decode ? 1 : 0][k == Kind::Snorm ? 1 : 0];
        if (!p) {
            const std::string fs = decode ? detail::decodeFs(k) : detail::encodeFs(k);
            p = detail::buildProgram(detail::convVs(), fs.c_str(), err_);
        }
        return p;
    }
};

// ---- Shaders ----
// "#version 300 es" + SNORM + UNORM libraries + your body.
inline std::string fragmentSource(const char* body) {
    return std::string("#version 300 es\n") + SNORM_EMU_GLSL + UNORM_EMU_GLSL + body;
}
inline const char* blendBody(const Format& f) {
    return f.isSnorm() ? snorm_emu::BLEND_BODY : unorm_emu::BLEND_BODY;
}
inline std::string blendFragmentSource(const Format& f) {
    return f.isSnorm() ? snorm_emu::fragmentSource(snorm_emu::BLEND_BODY)
                       : unorm_emu::fragmentSource(unorm_emu::BLEND_BODY);
}

// ---- Blending (D3D11 semantics) ----
// Enum values = D3D11_BLEND / D3D11_BLEND_OP (same numbers as in the GLSL).
namespace blend {
enum Factor : int {
    ZERO = 1, ONE = 2, SRC_COLOR = 3, INV_SRC_COLOR = 4, SRC_ALPHA = 5, INV_SRC_ALPHA = 6,
    DEST_ALPHA = 7, INV_DEST_ALPHA = 8, DEST_COLOR = 9, INV_DEST_COLOR = 10,
    SRC_ALPHA_SAT = 11, BLEND_FACTOR = 14, INV_BLEND_FACTOR = 15
};
enum Op : int { ADD = 1, SUBTRACT = 2, REV_SUBTRACT = 3, MIN = 4, MAX = 5 };
} // namespace blend

struct BlendDesc {
    // Defaults = D3D11 "no blending" (src * 1 + dst * 0).
    int opRGB = blend::ADD, srcRGB = blend::ONE, dstRGB = blend::ZERO;
    int opA   = blend::ADD, srcA   = blend::ONE, dstA   = blend::ZERO;
    float factor[4] = {1.0f, 1.0f, 1.0f, 1.0f};   // BLEND_FACTOR constant (not clamped)
    int writeMask = 15;                           // bit0=R bit1=G bit2=B bit3=A
};

inline bool validFactor(int f) { return (f >= 1 && f <= 11) || f == 14 || f == 15; }
inline bool validOp(int o) { return o >= 1 && o <= 5; }
inline bool valid(const BlendDesc& d) {
    return validOp(d.opRGB) && validOp(d.opA) && validFactor(d.srcRGB) &&
           validFactor(d.dstRGB) && validFactor(d.srcA) && validFactor(d.dstA);
}

// Composites `src` onto `dst` (same kind and channel count, different textures).
// src is sampled with manual bilinear filtering at (fragCoord / dstSize), so a
// same-size src is read texel-for-texel and a different-size src is scaled
// (interpolation error ~5e-5, i.e. a few LSB at 16 bits). The destination is
// copied to an internal scratch texture first (ping-pong), then rendered into.
// Masked channels keep their RAW destination value (incl. -32768 for SNORM).
// Same save/restore of GL state as Converter (unit 1 is used for the copy).
class Blender {
public:
    Blender() = default;
    Blender(const Blender&) = delete;
    Blender& operator=(const Blender&) = delete;

    bool composite(const Texture& src, const Texture& dst, const BlendDesc& d = BlendDesc()) {
        err_.clear();
        if (src.fmt.kind != dst.fmt.kind || src.fmt.channels != dst.fmt.channels) {
            err_ = "format mismatch"; return false;
        }
        if (src.id == dst.id) { err_ = "src and dst must be different textures"; return false; }
        if (!valid(d)) { err_ = "invalid blend factor or op"; return false; }
        const GLuint prog = program(dst.fmt.kind);
        if (!prog) return false;
        detail::drainErrors();
        bool ok = false;
        { detail::StateGuard guard; ok = draw(src, dst, d, prog); }   // caller's GL state restored here
        if (ok && glGetError() != GL_NO_ERROR) { err_ = "GL error"; ok = false; }
        return ok;
    }

    void destroy() {
        for (GLuint& p : prog_) { if (p) glDeleteProgram(p); p = 0; }
        if (scratch_.id) norm16::destroy(scratch_);
    }
    const std::string& error() const { return err_; }

private:
    GLuint prog_[2] = {0, 0};                    // [snorm]
    Texture scratch_ = {0, 0, 0, R16_UNORM};
    std::string err_;

    bool draw(const Texture& src, const Texture& dst, const BlendDesc& d, GLuint prog) {
        if (!ensureScratch(dst)) return false;
        copy(dst, scratch_);

        const GLuint fbo = unorm_emu::createFbo(toUnorm(dst));   // only the id is used
        if (!fbo) { err_ = "destination FBO incomplete"; return false; }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src.id);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, scratch_.id);
        glActiveTexture(GL_TEXTURE0);
        glViewport(0, 0, dst.w, dst.h);
        glUseProgram(prog);
        glUniform1i(glGetUniformLocation(prog, "uSrc"), 0);
        glUniform1i(glGetUniformLocation(prog, "uDst"), 1);
        glUniform1f(glGetUniformLocation(prog, "uScale"), dst.fmt.scale());
        glUniform1i(glGetUniformLocation(prog, "uChannels"), dst.fmt.channels);
        glUniform3i(glGetUniformLocation(prog, "uRGB"), d.opRGB, d.srcRGB, d.dstRGB);
        glUniform3i(glGetUniformLocation(prog, "uAlpha"), d.opA, d.srcA, d.dstA);
        glUniform4f(glGetUniformLocation(prog, "uBlendFactor"),
                    d.factor[0], d.factor[1], d.factor[2], d.factor[3]);
        glUniform1i(glGetUniformLocation(prog, "uMask"), d.writeMask & 15);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDeleteFramebuffers(1, &fbo);
        if (glGetError() != GL_NO_ERROR) { err_ = "GL error"; return false; }
        return true;
    }

    GLuint program(Kind k) {
        GLuint& p = prog_[k == Kind::Snorm ? 1 : 0];
        if (!p) {   // channel count is a uniform, so one program per kind
            const std::string fs = blendFragmentSource(k == Kind::Snorm ? R16_SNORM : R16_UNORM);
            p = detail::buildProgram(detail::blendVs(), fs.c_str(), err_);
        }
        return p;
    }

    bool ensureScratch(const Texture& like) {
        if (scratch_.id && scratch_.w == like.w && scratch_.h == like.h &&
            scratch_.fmt.kind == like.fmt.kind && scratch_.fmt.channels == like.fmt.channels)
            return true;
        if (scratch_.id) norm16::destroy(scratch_);
        scratch_ = create(like.fmt, like.w, like.h);
        if (!scratch_.id) { err_ = "scratch texture allocation failed"; return false; }
        return true;
    }
};

} // namespace norm16
