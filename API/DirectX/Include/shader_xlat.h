// shader_xlat.h - DXBC/HLSL -> SPIR-V -> ESSL helpers shared by the shader tests.
// Needs: vkd3d-shader (-I<vkd3d>/include, -lvkd3d-shader), SPIRV-Cross C API (-lspirv-cross-c-shared).
#pragma once

#include <GLES3/gl32.h>
#include "gles_ctx.h"

#include <vkd3d_shader.h>
#include <spirv_cross/spirv_cross_c.h>

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

// ----------------------------------------------------------------------------
// vkd3d-shader
// ----------------------------------------------------------------------------
inline bool xlatRunVkd3d(const char* what, vkd3d_shader_compile_info& ci, std::vector<uint8_t>& out) {
    vkd3d_shader_code code = {};
    char* msgs = nullptr;
    int rc = vkd3d_shader_compile(&ci, &code, &msgs);
    if (msgs && *msgs) std::fprintf(stderr, "[vkd3d %s]\n%s\n", what, msgs);
    if (msgs) vkd3d_shader_free_messages(msgs);
    if (rc < 0) { std::fprintf(stderr, "[vkd3d %s] failed rc=%d\n", what, rc); return false; }
    out.assign(static_cast<const uint8_t*>(code.code), static_cast<const uint8_t*>(code.code) + code.size);
    vkd3d_shader_free_shader_code(&code);
    return true;
}

inline bool xlatHlslToDxbc(const char* src, const char* profile, std::vector<uint8_t>& dxbc) {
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
    ci.source_name = "test.hlsl";
    return xlatRunVkd3d("hlsl->dxbc", ci, dxbc);
}

inline bool xlatDxbcToSpirv(const std::vector<uint8_t>& dxbc, std::vector<uint32_t>& spirv) {
    vkd3d_shader_spirv_target_info si = {};
    si.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO;
    si.environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_OPENGL_4_5;

    vkd3d_shader_compile_info ci = {};
    ci.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    ci.next = &si;
    ci.source.code = dxbc.data();
    ci.source.size = dxbc.size();
    ci.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
    ci.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    ci.log_level = VKD3D_SHADER_LOG_INFO;
    ci.source_name = "shader.dxbc";

    std::vector<uint8_t> bytes;
    if (!xlatRunVkd3d("dxbc->spirv", ci, bytes)) return false;
    spirv.resize(bytes.size() / 4);
    std::memcpy(spirv.data(), bytes.data(), spirv.size() * 4);
    return true;
}

// ----------------------------------------------------------------------------
// SPIRV-Cross -> ESSL
// ----------------------------------------------------------------------------
struct XlatOptions {
    unsigned esVersion = 310;
    bool flipY = true;          // D3D top-left origin: render with flipped Y (Present blits flipped)
    bool fixupDepth = true;     // D3D z [0,w] -> GL z [-w,w]
};

struct XlatSampler {            // one combined sampler2D produced from Texture + SamplerState
    unsigned imageBinding = 0;  // binding decoration of the texture (vkd3d numbering)
    unsigned samplerBinding = 0;
    unsigned unit = 0;          // texture unit written into the ESSL (layout(binding = unit))
};

struct XlatResult {
    std::string essl;
    std::vector<XlatSampler> samplers;
};

inline void xlatSpvcError(void*, const char* msg) { std::fprintf(stderr, "[spirv-cross] %s\n", msg); }

inline bool xlatSpirvToEssl(const std::vector<uint32_t>& spirv, const XlatOptions& xo, XlatResult& res) {
    spvc_context ctx = nullptr;
    if (spvc_context_create(&ctx) != SPVC_SUCCESS) return false;
    spvc_context_set_error_callback(ctx, xlatSpvcError, nullptr);

    spvc_parsed_ir ir = nullptr;
    spvc_compiler comp = nullptr;
    spvc_compiler_options opts = nullptr;
    const char* out = nullptr;
    bool ok =
        spvc_context_parse_spirv(ctx, reinterpret_cast<const SpvId*>(spirv.data()), spirv.size(), &ir) == SPVC_SUCCESS &&
        spvc_context_create_compiler(ctx, SPVC_BACKEND_GLSL, ir, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &comp) == SPVC_SUCCESS &&
        spvc_compiler_create_compiler_options(comp, &opts) == SPVC_SUCCESS;
    if (ok) {
        spvc_compiler_options_set_uint(opts, SPVC_COMPILER_OPTION_GLSL_VERSION, xo.esVersion);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_GLSL_ES, SPVC_TRUE);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_GLSL_ES_DEFAULT_FLOAT_PRECISION_HIGHP, SPVC_TRUE);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_FIXUP_DEPTH_CONVENTION, xo.fixupDepth ? SPVC_TRUE : SPVC_FALSE);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_FLIP_VERTEX_Y, xo.flipY ? SPVC_TRUE : SPVC_FALSE);
        ok = spvc_compiler_install_compiler_options(comp, opts) == SPVC_SUCCESS;
    }
    if (ok) {
        // ES has no separate texture/sampler objects: merge them into sampler2D & co.
        ok = spvc_compiler_build_combined_image_samplers(comp) == SPVC_SUCCESS;
    }
    if (ok) {
        const spvc_combined_image_sampler* arr = nullptr;
        size_t n = 0;
        spvc_compiler_get_combined_image_samplers(comp, &arr, &n);
        for (size_t i = 0; i < n; i++) {
            XlatSampler s;
            s.imageBinding   = spvc_compiler_get_decoration(comp, arr[i].image_id, SpvDecorationBinding);
            s.samplerBinding = spvc_compiler_get_decoration(comp, arr[i].sampler_id, SpvDecorationBinding);
            s.unit = s.imageBinding;   // test policy; the real core assigns unique units per (texture,sampler) pair
            spvc_compiler_set_decoration(comp, arr[i].combined_id, SpvDecorationBinding, s.unit);
            res.samplers.push_back(s);
        }
        ok = spvc_compiler_compile(comp, &out) == SPVC_SUCCESS;
    }
    if (ok && out) res.essl = out;
    spvc_context_destroy(ctx);
    return ok && out;
}

inline bool xlatBuild(const char* hlsl, const char* profile, const char* label,
                      const XlatOptions& xo, XlatResult& res) {
    std::vector<uint8_t> dxbc;
    std::vector<uint32_t> spirv;
    if (!xlatHlslToDxbc(hlsl, profile, dxbc)) return false;
    std::printf("[%s] DXBC %zu bytes", label, dxbc.size());
    if (!xlatDxbcToSpirv(dxbc, spirv)) return false;
    std::printf(", SPIR-V %zu words", spirv.size());
    if (!xlatSpirvToEssl(spirv, xo, res)) return false;
    std::printf(", ESSL %zu chars, %zu combined sampler(s)\n", res.essl.size(), res.samplers.size());
    return true;
}

// ----------------------------------------------------------------------------
// GL function table
// ----------------------------------------------------------------------------
#define XLAT_GLFUNCS(X) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, UseProgram, (GLuint)) \
    X(void, DeleteShader, (GLuint)) \
    X(void, GenTextures, (GLsizei, GLuint*)) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexStorage2D, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
    X(void, GenSamplers, (GLsizei, GLuint*)) \
    X(void, SamplerParameteri, (GLuint, GLenum, GLint)) \
    X(void, BindSampler, (GLuint, GLuint)) \
    X(void, GenFramebuffers, (GLsizei, GLuint*)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Clear, (GLbitfield)) \
    X(void, GenVertexArrays, (GLsizei, GLuint*)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint*)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    X(void, GetActiveUniformBlockiv, (GLuint, GLuint, GLenum, GLint*)) \
    X(void, GetActiveUniformBlockName, (GLuint, GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, UniformBlockBinding, (GLuint, GLuint, GLuint)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)) \
    X(void, Finish, (void)) \
    X(GLenum, GetError, (void))

struct XlatGL {
#define XLAT_DECL(r, n, a) r (GL_APIENTRY *n) a = nullptr;
    XLAT_GLFUNCS(XLAT_DECL)
#undef XLAT_DECL
    bool load() {
        bool ok = true;
#define XLAT_LOAD(r, n, a) n = reinterpret_cast<decltype(n)>(GlesCtx::getProc("gl" #n)); \
                           if (!n) { std::fprintf(stderr, "missing gl%s\n", #n); ok = false; }
        XLAT_GLFUNCS(XLAT_LOAD)
#undef XLAT_LOAD
        return ok;
    }
};

inline GLuint xlatCompile(XlatGL& gl, GLenum type, const std::string& src) {
    GLuint s = gl.CreateShader(type);
    const char* p = src.c_str();
    gl.ShaderSource(s, 1, &p, nullptr);
    gl.CompileShader(s);
    GLint ok = 0;
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096] = {};
        gl.GetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "[gl] %s shader compile failed:\n%s\n", type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        gl.DeleteShader(s);
        return 0;
    }
    return s;
}
