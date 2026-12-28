// d3d_core.h - native D3D10-style device on top of GLES 3.1/3.2 (Mali-G52).
//
// Plain C++ (no COM, no Windows headers). The COM/PE layer will wrap these calls 1:1:
//   ID3D10Device::CreateBuffer      -> Device::CreateBuffer      ... and so on.
// Handles are small integers (0 = invalid) so they can cross a PE <-> unixlib boundary unchanged.
//
// v0.1 scope: buffers, Texture2D (+ formats from d3d_format_map.h, BGRA swap), RTV/DSV/SRV (2D),
//           VS/PS (DXBC), input layout, samplers, rasterizer/depth-stencil/blend state, scissor,
//           Draw/DrawIndexed(+Instanced), clears, readback.
// BCn (BC1-5, BC7) textures: transcoded on the GPU to ASTC 4x4 (gl_desktop_astc.h), per mip level.
// Resource ops: UpdateSubresource, Map/Unmap, CopyResource/CopySubresourceRegion, STAGING textures, GenerateMips.
// MSAA: Texture2D with sampleCount > 1 (GL_TEXTURE_2D_MULTISAMPLE, GLES 3.1), RTV/DSV/SRV (Texture2DMS.Load needs
//       ps_4_1: SM4.0 only allows a literal sample index), ResolveSubresource (glBlitFramebuffer).
// Present: PresentToDefaultFramebuffer (Y-flipped blit of the back buffer into framebuffer 0).
// Texture1D (+ arrays): a Texture2D of height 1 (SPIRV-Cross fakes 1D as 2D on ES). No BCn, no MSAA (as in D3D10).
// Texture2D arrays: arraySize > 1 -> GL_TEXTURE_2D_ARRAY. Subresource = layer * mips + mip (D3D10CalcSubresource).
//   SRV: a mip range (TEXTURE_BASE_LEVEL / MAX_LEVEL) but ALL slices (GLES has no texture views).
//   RTV/DSV: exactly ONE slice (glFramebufferTextureLayer); several slices need a GS / SV_RenderTargetArrayIndex.
// Texture3D: CreateTexture3D (subresource = mip). SRV (sampler3D, mip range), RTV on one W slice or on ALL slices (layered,
//   a GS picks the slice with gl_Layer), UpdateSubresource with a front/back box + depthPitch, Map, CopySubresourceRegion
//   (dstZ + box front/back), CopyResource, GenerateMips, staging. BCn in 3D: ASTC 4x4 slices, needs
//   GL_KHR_texture_compression_astc_sliced_3d (CreateTexture3D fails cleanly when the driver refuses the storage);
//   BC4/BC5_SNORM 3D use native R8_SNORM / RG8_SNORM and need no extension. Not yet: depth formats in 3D.
// TextureCube: Texture2DDesc::cube (arraySize == 6, width == height) -> GL_TEXTURE_CUBE_MAP; faces +X -X +Y -Y +Z -Z are the
//   6 array slices (subresource = face * mips + mip). An RTV on one face attaches that face, on all 6 it is layered
//   (a GS then picks the face with SV_RenderTargetArrayIndex = gl_Layer).
// Geometry shaders (GLES 3.2: create the context with minor = 2): CreateGeometryShader / GSSet*, programs VS+GS+PS,
//   adjacency topologies, SV_RenderTargetArrayIndex -> gl_Layer. An RTV/DSV that covers ALL slices of an array is
//   attached layered (glFramebufferTexture). Partial slice ranges stay refused (GL attaches whole arrays only).
// Queries: EVENT, OCCLUSION / OCCLUSION_PREDICATE (overlapping allowed; the count is 0 or 1), TIMESTAMP(_DISJOINT),
//   PIPELINE_STATISTICS (CPU-counted; PSInvocations = 0), SetPredication (CPU wait, ES has no conditional render).
// Not yet: stream output (and its queries), SV_ViewportArrayIndex, multisampled arrays (MSAA on 2D_ARRAY).
//
// Needs: d3d_format_map.h, d3d_shader_xlat.h (+ shader_xlat.h, gles_ctx.h for getProc).
#pragma once

#ifndef DXT1_GLES
#define DXT1_GLES              // GLES flavour of the desktop-texture codec headers
#endif
#include "gl_desktop_astc.h"   // DesktopTexCodec + DesktopToAstc (API/GL/Include)
#include "gl_bc_snorm.h"       // BcSnormTranscoder: BC4/BC5_SNORM -> native R8_SNORM / RG8_SNORM
#include "d3d_format_map.h"
#include "d3d_shader_xlat.h"
#ifndef DECAL_BIAS_GL_HEADER
#define DECAL_BIAS_GL_HEADER <GLES3/gl32.h>
#endif
#include "decal_depth_bias.h"   // decal_bias_init(): DepthBiasClamp approximation (math only, GL goes through gl.*)

#include <cfloat>
#include <cstdarg>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#ifndef GL_TEXTURE_2D_MULTISAMPLE
#define GL_TEXTURE_2D_MULTISAMPLE 0x9100
#endif
#ifndef GL_GEOMETRY_SHADER
#define GL_GEOMETRY_SHADER 0x8DD9
#endif
#ifndef GL_LINES_ADJACENCY
#define GL_LINES_ADJACENCY 0x000A
#define GL_LINE_STRIP_ADJACENCY 0x000B
#define GL_TRIANGLES_ADJACENCY 0x000C
#define GL_TRIANGLE_STRIP_ADJACENCY 0x000D
#endif
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif

#ifndef GL_SAMPLE_MASK
#define GL_SAMPLE_MASK 0x8E51
#endif
#ifndef GL_TIMESTAMP_EXT
#define GL_TIMESTAMP_EXT 0x8E28
#define GL_GPU_DISJOINT_EXT 0x8FBB
#define GL_QUERY_RESULT_EXT 0x8866
#endif

#ifndef GL_PRIMITIVES_GENERATED
#define GL_PRIMITIVES_GENERATED 0x8C87
#endif

#include <algorithm>

namespace d3dc {

// D3D10_QUERY values. The stream-output queries are not available.
enum QueryType : uint32_t {
    QUERY_EVENT = 0, QUERY_OCCLUSION = 1, QUERY_TIMESTAMP = 2, QUERY_TIMESTAMP_DISJOINT = 3,
    QUERY_PIPELINE_STATISTICS = 4, QUERY_OCCLUSION_PREDICATE = 5,
};
// Same layout as D3D10_QUERY_DATA_TIMESTAMP_DISJOINT (UINT64 Frequency; BOOL Disjoint;), 16 bytes.
struct QueryDataTimestampDisjoint { uint64_t frequency; int32_t disjoint; int32_t pad; };
// D3D10_QUERY_DATA_PIPELINE_STATISTICS. Counted on the CPU from the draw arguments, except GSPrimitives
// (GL_PRIMITIVES_GENERATED). VSInvocations = IAVertices (no vertex-cache reuse), CPrimitives = CInvocations
// (clipping is not visible on ES), PSInvocations = 0 (no ES counter).
struct QueryDataPipelineStatistics {
    uint64_t iaVertices, iaPrimitives, vsInvocations, gsInvocations, gsPrimitives, cInvocations, cPrimitives, psInvocations;
};

// D3D10_FORMAT_SUPPORT values, returned by Device::FormatSupport (ID3D10Device::CheckFormatSupport).
enum FormatSupportFlag : uint32_t {
    FS_BUFFER = 0x1, FS_IA_VERTEX_BUFFER = 0x2, FS_IA_INDEX_BUFFER = 0x4, FS_SO_BUFFER = 0x8,
    FS_TEXTURE1D = 0x10, FS_TEXTURE2D = 0x20, FS_TEXTURE3D = 0x40, FS_TEXTURECUBE = 0x80,
    FS_SHADER_LOAD = 0x100, FS_SHADER_SAMPLE = 0x200, FS_SHADER_SAMPLE_COMPARISON = 0x400, FS_SHADER_SAMPLE_MONO_TEXT = 0x800,
    FS_MIP = 0x1000, FS_MIP_AUTOGEN = 0x2000, FS_RENDER_TARGET = 0x4000, FS_BLENDABLE = 0x8000,
    FS_DEPTH_STENCIL = 0x10000, FS_CPU_LOCKABLE = 0x20000, FS_MULTISAMPLE_RESOLVE = 0x40000, FS_DISPLAY = 0x80000,
    FS_CAST_WITHIN_BIT_LAYOUT = 0x100000, FS_MULTISAMPLE_RENDERTARGET = 0x200000, FS_MULTISAMPLE_LOAD = 0x400000,
    FS_SHADER_GATHER = 0x800000, FS_BACK_BUFFER_CAST = 0x1000000,
};

// What the driver REALLY does, measured by small draws at the first FormatSupport()/Caps() call (extension strings can
// be wrong in both directions: on Mali-G52 EXT_float_blend is not advertised but blending on fp32 targets works).
struct DeviceCaps {
    bool floatBlend = false;     // blending into R32F / RG32F / RGBA32F render targets
    bool floatLinear = false;    // linear filtering of 32-bit float textures (OES_texture_float_linear)
    bool astc3d = false;         // ASTC 4x4 storage on GL_TEXTURE_3D (needed for BC1-5/7 UNORM volume textures)
};

using Handle = uint32_t;   // 0 = invalid

enum BindFlag : uint32_t {
    BIND_VERTEX_BUFFER = 1, BIND_INDEX_BUFFER = 2, BIND_CONSTANT_BUFFER = 4, BIND_SHADER_RESOURCE = 8,
    BIND_STREAM_OUTPUT = 16, BIND_RENDER_TARGET = 32, BIND_DEPTH_STENCIL = 64,
};
constexpr uint32_t kAppendAligned = 0xFFFFFFFFu;   // D3D10_APPEND_ALIGNED_ELEMENT

enum Topology : uint32_t {                          // same numeric values as D3D10_PRIMITIVE_TOPOLOGY
    TOPO_POINTLIST = 1, TOPO_LINELIST = 2, TOPO_LINESTRIP = 3, TOPO_TRIANGLELIST = 4, TOPO_TRIANGLESTRIP = 5,
    TOPO_LINELIST_ADJ = 10, TOPO_LINESTRIP_ADJ = 11, TOPO_TRIANGLELIST_ADJ = 12, TOPO_TRIANGLESTRIP_ADJ = 13,   // need a GS
};

enum class AddressMode : uint8_t { Wrap = 1, Mirror = 2, Clamp = 3, Border = 4, MirrorOnce = 5 };   // D3D10_TEXTURE_ADDRESS_MODE

enum Usage : uint32_t { USAGE_DEFAULT = 0, USAGE_IMMUTABLE = 1, USAGE_DYNAMIC = 2, USAGE_STAGING = 3 };
enum MapType : uint32_t { MAP_READ = 1, MAP_WRITE = 2, MAP_READ_WRITE = 3, MAP_WRITE_DISCARD = 4, MAP_WRITE_NO_OVERWRITE = 5 };

struct Box {                                 // buffers: left/right = byte range; textures: texels (BCn: whole mip only)
    uint32_t left = 0, top = 0, front = 0, right = 0, bottom = 0, back = 1;
};
struct MappedSubresource { void* data = nullptr; uint32_t rowPitch = 0; uint32_t depthPitch = 0; };

struct BufferDesc { uint32_t byteWidth = 0; uint32_t bindFlags = 0; bool dynamic = false; };

struct Texture2DDesc {
    uint32_t width = 0, height = 0;
    uint32_t mipLevels = 1;     // 0 = full chain
    uint32_t arraySize = 1;     // >1: GL_TEXTURE_2D_ARRAY; init[] / subresource index = layer * mips + mip
    bool cube = false;          // TextureCube (D3D10_RESOURCE_MISC_TEXTURECUBE): arraySize must be 6, width == height
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t bindFlags = BIND_SHADER_RESOURCE;
    uint32_t usage = USAGE_DEFAULT;   // USAGE_STAGING: CPU-only memory, used with CopyResource/Map
    uint32_t sampleCount = 1;         // >1: multisampled (needs BIND_RENDER_TARGET or BIND_DEPTH_STENCIL, 1 mip, no init data)
    bool forceArray = false;          // GL_TEXTURE_2D_ARRAY even with arraySize == 1
};
struct Texture1DDesc {
    uint32_t width = 0;
    uint32_t mipLevels = 1;     // 0 = full chain
    uint32_t arraySize = 1;
    bool arrayView = false;     // set it if shaders declare Texture1DArray and arraySize == 1
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t bindFlags = BIND_SHADER_RESOURCE;
    uint32_t usage = USAGE_DEFAULT;
};

struct SubresourceData { const void* data = nullptr; uint32_t rowPitch = 0; uint32_t depthPitch = 0; };   // depthPitch: 3D only (0 = tight)
struct Texture3DDesc {
    uint32_t width = 0, height = 0, depth = 0;
    uint32_t mipLevels = 1;     // 0 = full chain
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t bindFlags = BIND_SHADER_RESOURCE;
    uint32_t usage = USAGE_DEFAULT;   // USAGE_STAGING: CPU-only memory
};

struct SamplerDesc {
    uint32_t filter = 0x15;     // D3D10_FILTER_MIN_MAG_MIP_LINEAR (bit0 mip, bit2 mag, bit4 min, bit7 compare, 0x55 aniso)
    AddressMode u = AddressMode::Clamp, v = AddressMode::Clamp, w = AddressMode::Clamp;
    float mipLodBias = 0.f;     // not expressible on GLES samplers: ignored
    uint32_t maxAnisotropy = 1;
    uint32_t compareFunc = 8;   // D3D10_COMPARISON_ALWAYS (1..8 = NEVER..ALWAYS)
    float border[4] = { 0, 0, 0, 0 };
    float minLod = -FLT_MAX, maxLod = FLT_MAX;
};

struct InputElementDesc {
    std::string semantic;
    uint32_t semanticIndex = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t slot = 0;
    uint32_t alignedByteOffset = kAppendAligned;
    bool perInstance = false;
    uint32_t stepRate = 0;
};

struct Viewport { float x = 0, y = 0, width = 0, height = 0, minDepth = 0, maxDepth = 1; };
struct Rect { int32_t left = 0, top = 0, right = 0, bottom = 0; };

enum class CullMode : uint8_t { None = 1, Front = 2, Back = 3 };      // D3D10_CULL_MODE

struct RasterizerDesc {                      // defaults = D3D10 defaults
    bool wireframe = false;                  // not available in ES: drawn solid
    CullMode cull = CullMode::Back;
    bool frontCCW = false;
    int32_t depthBias = 0;
    float depthBiasClamp = 0.f;              // no polygon_offset_clamp in ES: ignored unless Device::SetDepthBiasClampEmulation(ulps > 0)
    float slopeScaledDepthBias = 0.f;
    bool depthClip = true;                   // FALSE needs EXT_depth_clamp (absent on this GPU): ignored
    bool scissorEnable = false;
};

struct StencilOpDesc {                       // D3D10_STENCIL_OP: KEEP=1 ZERO=2 REPLACE=3 INCR_SAT=4 DECR_SAT=5 INVERT=6 INCR=7 DECR=8
    uint32_t failOp = 1, depthFailOp = 1, passOp = 1;
    uint32_t func = 8;                       // D3D10_COMPARISON_*: NEVER=1 LESS=2 EQUAL=3 LESS_EQUAL=4 GREATER=5 NOT_EQUAL=6 GREATER_EQUAL=7 ALWAYS=8
};

struct DepthStencilDesc {
    bool depthEnable = true;
    bool depthWrite = true;
    uint32_t depthFunc = 2;                  // LESS
    bool stencilEnable = false;
    uint8_t stencilReadMask = 0xFF, stencilWriteMask = 0xFF;
    StencilOpDesc front, back;
};

struct RTBlendDesc {                         // D3D10_BLEND: ZERO=1 ONE=2 SRC_COLOR=3 INV_SRC_COLOR=4 SRC_ALPHA=5 INV_SRC_ALPHA=6
    bool enable = false;                     //   DEST_ALPHA=7 INV_DEST_ALPHA=8 DEST_COLOR=9 INV_DEST_COLOR=10 SRC_ALPHA_SAT=11
    uint32_t src = 2, dst = 1, op = 1;       //   BLEND_FACTOR=14 INV_BLEND_FACTOR=15 (SRC1_* = dual-source: not supported)
    uint32_t srcAlpha = 2, dstAlpha = 1, opAlpha = 1;   // D3D10_BLEND_OP: ADD=1 SUBTRACT=2 REV_SUBTRACT=3 MIN=4 MAX=5
    uint8_t writeMask = 0xF;
};

struct BlendDesc {                           // D3D10: fill rt[i] with the shared ops + per-RT enable/mask
    bool alphaToCoverage = false;
    RTBlendDesc rt[8];                       // only the first 4 can be bound on this GPU
};

inline void log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fputs("[d3dc] ", stderr);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}

// ----------------------------------------------------------------------------
// GL function table
// ----------------------------------------------------------------------------
#define D3DC_GLFUNCS(X) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, UseProgram, (GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint*)) \
    X(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    X(void, BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void*)) \
    X(void*, MapBufferRange, (GLenum, GLintptr, GLsizeiptr, GLbitfield)) \
    X(GLboolean, UnmapBuffer, (GLenum)) \
    X(void, CopyBufferSubData, (GLenum, GLenum, GLintptr, GLintptr, GLsizeiptr)) \
    X(void, CopyImageSubData, (GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei)) \
    X(void, GenerateMipmap, (GLenum)) \
    X(void, BindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, BindBufferRange, (GLenum, GLuint, GLuint, GLintptr, GLsizeiptr)) \
    X(void, GenTextures, (GLsizei, GLuint*)) \
    X(void, DeleteTextures, (GLsizei, const GLuint*)) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexStorage2D, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, TexStorage2DMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, TexStorage3D, (GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei)) \
    X(void, TexSubImage3D, (GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
    X(void, CompressedTexSubImage3D, (GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLsizei, const void*)) \
    X(void, FramebufferTextureLayer, (GLenum, GLenum, GLuint, GLint, GLint)) \
    X(void, FramebufferTexture, (GLenum, GLenum, GLuint, GLint)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
    X(void, CompressedTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void*)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, GenSamplers, (GLsizei, GLuint*)) \
    X(void, DeleteSamplers, (GLsizei, const GLuint*)) \
    X(void, SamplerParameteri, (GLuint, GLenum, GLint)) \
    X(void, SamplerParameterf, (GLuint, GLenum, GLfloat)) \
    X(void, SamplerParameterfv, (GLuint, GLenum, const GLfloat*)) \
    X(void, BindSampler, (GLuint, GLuint)) \
    X(void, GenFramebuffers, (GLsizei, GLuint*)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, DrawBuffers, (GLsizei, const GLenum*)) \
    X(void, ClearBufferfv, (GLenum, GLint, const GLfloat*)) \
    X(void, ClearBufferfi, (GLenum, GLint, GLfloat, GLint)) \
    X(void, GenVertexArrays, (GLsizei, GLuint*)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DisableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribFormat, (GLuint, GLint, GLenum, GLboolean, GLuint)) \
    X(void, VertexAttribIFormat, (GLuint, GLint, GLenum, GLuint)) \
    X(void, VertexAttribBinding, (GLuint, GLuint)) \
    X(void, BindVertexBuffer, (GLuint, GLuint, GLintptr, GLsizei)) \
    X(void, VertexBindingDivisor, (GLuint, GLuint)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, DrawArraysInstanced, (GLenum, GLint, GLsizei, GLsizei)) \
    X(void, DrawElementsBaseVertex, (GLenum, GLsizei, GLenum, const void*, GLint)) \
    X(void, DrawElementsInstancedBaseVertex, (GLenum, GLsizei, GLenum, const void*, GLsizei, GLint)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, DepthRangef, (GLfloat, GLfloat)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar*)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform4fv, (GLint, GLsizei, const GLfloat*)) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, Enablei, (GLenum, GLuint)) \
    X(void, Disablei, (GLenum, GLuint)) \
    X(void, CullFace, (GLenum)) \
    X(void, FrontFace, (GLenum)) \
    X(void, PolygonOffset, (GLfloat, GLfloat)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, DepthFunc, (GLenum)) \
    X(void, DepthMask, (GLboolean)) \
    X(void, StencilFuncSeparate, (GLenum, GLenum, GLint, GLuint)) \
    X(void, StencilOpSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, StencilMaskSeparate, (GLenum, GLuint)) \
    X(void, StencilMask, (GLuint)) \
    X(void, BlendFuncSeparatei, (GLuint, GLenum, GLenum, GLenum, GLenum)) \
    X(void, BlendEquationSeparatei, (GLuint, GLenum, GLenum)) \
    X(void, BlendColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, ColorMaski, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)) \
    X(void, Finish, (void)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint*)) \
    X(void, GetInternalformativ, (GLenum, GLenum, GLenum, GLsizei, GLint*)) \
    X(void, Flush, (void)) \
    X(void, GetIntegerv, (GLenum, GLint*)) \
    X(const GLubyte*, GetString, (GLenum)) \
    X(void, GenQueries, (GLsizei, GLuint*)) \
    X(void, DeleteQueries, (GLsizei, const GLuint*)) \
    X(void, BeginQuery, (GLenum, GLuint)) \
    X(void, EndQuery, (GLenum)) \
    X(void, GetQueryObjectuiv, (GLuint, GLenum, GLuint*)) \
    X(GLsync, FenceSync, (GLenum, GLbitfield)) \
    X(GLenum, ClientWaitSync, (GLsync, GLbitfield, GLuint64)) \
    X(void, DeleteSync, (GLsync)) \
    X(void, SampleMaski, (GLuint, GLbitfield)) \
    X(GLenum, GetError, (void))

struct CoreGL {
#define D3DC_DECL(r, n, a) r (GL_APIENTRY *n) a = nullptr;
    D3DC_GLFUNCS(D3DC_DECL)
#undef D3DC_DECL
    bool load() {
        bool ok = true;
#define D3DC_LOAD(r, n, a) n = reinterpret_cast<decltype(n)>(GlesCtx::getProc("gl" #n)); \
                           if (!n) { log("missing gl%s", #n); ok = false; }
        D3DC_GLFUNCS(D3DC_LOAD)
#undef D3DC_LOAD
        return ok;
    }
};

// ----------------------------------------------------------------------------
// helpers
// ----------------------------------------------------------------------------
struct VFmt { int size; GLenum type; bool norm; bool intg; };

inline bool vertexFormat(DXGI_FORMAT f, VFmt& o) {
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: o = { 4, GL_FLOAT, false, false }; return true;
    case DXGI_FORMAT_R32G32B32_FLOAT:    o = { 3, GL_FLOAT, false, false }; return true;
    case DXGI_FORMAT_R32G32_FLOAT:       o = { 2, GL_FLOAT, false, false }; return true;
    case DXGI_FORMAT_R32_FLOAT:          o = { 1, GL_FLOAT, false, false }; return true;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: o = { 4, GL_HALF_FLOAT, false, false }; return true;
    case DXGI_FORMAT_R16G16_FLOAT:       o = { 2, GL_HALF_FLOAT, false, false }; return true;
    case DXGI_FORMAT_R16G16B16A16_UNORM: o = { 4, GL_UNSIGNED_SHORT, true, false }; return true;
    case DXGI_FORMAT_R16G16B16A16_SNORM: o = { 4, GL_SHORT, true, false }; return true;
    case DXGI_FORMAT_R16G16_UNORM:       o = { 2, GL_UNSIGNED_SHORT, true, false }; return true;
    case DXGI_FORMAT_R16G16_SNORM:       o = { 2, GL_SHORT, true, false }; return true;
    case DXGI_FORMAT_R8G8B8A8_UNORM:     o = { 4, GL_UNSIGNED_BYTE, true, false }; return true;
    case DXGI_FORMAT_R8G8B8A8_SNORM:     o = { 4, GL_BYTE, true, false }; return true;
    case DXGI_FORMAT_R8G8_UNORM:         o = { 2, GL_UNSIGNED_BYTE, true, false }; return true;
    case DXGI_FORMAT_R8_UNORM:           o = { 1, GL_UNSIGNED_BYTE, true, false }; return true;
    case DXGI_FORMAT_R10G10B10A2_UNORM:  o = { 4, GL_UNSIGNED_INT_2_10_10_10_REV, true, false }; return true;
    case DXGI_FORMAT_R8G8B8A8_UINT:      o = { 4, GL_UNSIGNED_BYTE, false, true }; return true;
    case DXGI_FORMAT_R8G8B8A8_SINT:      o = { 4, GL_BYTE, false, true }; return true;
    case DXGI_FORMAT_R16G16B16A16_UINT:  o = { 4, GL_UNSIGNED_SHORT, false, true }; return true;
    case DXGI_FORMAT_R16G16B16A16_SINT:  o = { 4, GL_SHORT, false, true }; return true;
    case DXGI_FORMAT_R16G16_UINT:        o = { 2, GL_UNSIGNED_SHORT, false, true }; return true;
    case DXGI_FORMAT_R16G16_SINT:        o = { 2, GL_SHORT, false, true }; return true;
    case DXGI_FORMAT_R32G32B32A32_UINT:  o = { 4, GL_UNSIGNED_INT, false, true }; return true;
    case DXGI_FORMAT_R32G32B32A32_SINT:  o = { 4, GL_INT, false, true }; return true;
    case DXGI_FORMAT_R32G32B32_UINT:     o = { 3, GL_UNSIGNED_INT, false, true }; return true;
    case DXGI_FORMAT_R32G32B32_SINT:     o = { 3, GL_INT, false, true }; return true;
    case DXGI_FORMAT_R32G32_UINT:        o = { 2, GL_UNSIGNED_INT, false, true }; return true;
    case DXGI_FORMAT_R32G32_SINT:        o = { 2, GL_INT, false, true }; return true;
    case DXGI_FORMAT_R32_UINT:           o = { 1, GL_UNSIGNED_INT, false, true }; return true;
    case DXGI_FORMAT_R32_SINT:           o = { 1, GL_INT, false, true }; return true;
    default: return false;
    }
}

inline bool dxgiToDt(DXGI_FORMAT f, DtFormat& o) {
    switch (f) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: o = DT_BC1; return true;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB: o = DT_BC2; return true;
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB: o = DT_BC3; return true;
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM: o = DT_BC4; return true;   // SNORM: same block layout (used for sizes only)
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM: o = DT_BC5; return true;
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB: o = DT_BC7; return true;
    default: return false;
    }
}

// R32_TYPELESS / R16_TYPELESS are stored as colour by default; with BIND_DEPTH_STENCIL they must be depth textures
// (shadow maps: DSV as D32_FLOAT / D16_UNORM, SRV as R32_FLOAT / R16_UNORM).
inline const FormatInfo* depthVariant(DXGI_FORMAT f, const FormatInfo* fi) {
    switch (f) {
    case DXGI_FORMAT_R32_TYPELESS: return LookupFormat(DXGI_FORMAT_D32_FLOAT);
    case DXGI_FORMAT_R16_TYPELESS: return LookupFormat(DXGI_FORMAT_D16_UNORM);
    default: return fi;
    }
}

inline uint32_t fullMipCount(uint32_t w, uint32_t h) {
    uint32_t n = 1, m = w > h ? w : h;
    while (m > 1) { m >>= 1; n++; }
    return n;
}

inline GLint glAddress(AddressMode m) {
    switch (m) {
    case AddressMode::Wrap:       return GL_REPEAT;
    case AddressMode::Mirror:     return GL_MIRRORED_REPEAT;
    case AddressMode::Clamp:      return GL_CLAMP_TO_EDGE;
    case AddressMode::Border:     return GL_CLAMP_TO_BORDER;
    case AddressMode::MirrorOnce: return GL_MIRRORED_REPEAT;   // MIRROR_CLAMP_TO_EDGE does not exist in ES
    }
    return GL_CLAMP_TO_EDGE;
}

inline GLenum glCompare(uint32_t f) { return GL_NEVER + (f >= 1 && f <= 8 ? f - 1 : 7); }

inline GLenum glStencilOp(uint32_t o) {
    switch (o) {
    case 1: return GL_KEEP;     case 2: return GL_ZERO;    case 3: return GL_REPLACE;
    case 4: return GL_INCR;     case 5: return GL_DECR;    case 6: return GL_INVERT;
    case 7: return GL_INCR_WRAP; case 8: return GL_DECR_WRAP;
    }
    return GL_KEEP;
}

inline GLenum glBlendOp(uint32_t o) {
    switch (o) {
    case 2: return GL_FUNC_SUBTRACT;
    case 3: return GL_FUNC_REVERSE_SUBTRACT;
    case 4: return GL_MIN;
    case 5: return GL_MAX;
    default: return GL_FUNC_ADD;
    }
}

// alphaSlot: factor used for the alpha channel (D3D forbids *_COLOR there; BLEND_FACTOR then means its alpha)
inline GLenum glBlendFactor(uint32_t b, bool alphaSlot) {
    switch (b) {
    case 1:  return GL_ZERO;
    case 2:  return GL_ONE;
    case 3:  return alphaSlot ? GL_SRC_ALPHA : GL_SRC_COLOR;
    case 4:  return alphaSlot ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE_MINUS_SRC_COLOR;
    case 5:  return GL_SRC_ALPHA;
    case 6:  return GL_ONE_MINUS_SRC_ALPHA;
    case 7:  return GL_DST_ALPHA;
    case 8:  return GL_ONE_MINUS_DST_ALPHA;
    case 9:  return alphaSlot ? GL_DST_ALPHA : GL_DST_COLOR;
    case 10: return alphaSlot ? GL_ONE_MINUS_DST_ALPHA : GL_ONE_MINUS_DST_COLOR;
    case 11: return GL_SRC_ALPHA_SATURATE;
    case 14: return alphaSlot ? GL_CONSTANT_ALPHA : GL_CONSTANT_COLOR;
    case 15: return alphaSlot ? GL_ONE_MINUS_CONSTANT_ALPHA : GL_ONE_MINUS_CONSTANT_COLOR;
    default:
        log("blend factor %u (dual-source) is not supported on this GPU: using ONE", b);
        return GL_ONE;
    }
}

// SRC1_COLOR/INV_SRC1_COLOR/SRC1_ALPHA/INV_SRC1_ALPHA (D3D10_BLEND 16..19): needs the framebuffer-fetch emulation
inline bool usesDualSource(const RTBlendDesc& b) {
    auto s1 = [](uint32_t f) { return f >= 16 && f <= 19; };
    return b.enable && (s1(b.src) || s1(b.dst) || s1(b.srcAlpha) || s1(b.dstAlpha));
}

// ----------------------------------------------------------------------------
// Device
// ----------------------------------------------------------------------------
class Device {
public:
    // A GLES 3.1+ context must be current on the calling thread.
    bool init() {
        if (!gl.load()) return false;
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl.GenVertexArrays(1, &vao_);
        gl.BindVertexArray(vao_);
        gl.GenFramebuffers(1, &fbo_);
        gl.GenFramebuffers(1, &scratchFbo_);
        gl.GenFramebuffers(1, &resolveFbo_);

        SamplerDesc def;
        defaultSampler_ = makeGlSampler(def);
        SamplerDesc pt;
        pt.filter = 0;                                // D3D10_FILTER_MIN_MAG_MIP_POINT
        pointSampler_ = makeGlSampler(pt);

        gl.GenTextures(1, &nullTex_);                 // unbound SRVs read as (0,0,0,0), like D3D
        gl.BindTexture(GL_TEXTURE_2D, nullTex_);
        gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
        const uint8_t z[4] = { 0, 0, 0, 0 };
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, z);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        return gl.GetError() == GL_NO_ERROR;
    }

    // ---------------- resources ----------------
    Handle CreateBuffer(const BufferDesc& d, const void* initData) {
        if (d.byteWidth == 0) return 0;
        Buffer b;
        b.size = d.byteWidth;
        b.bindFlags = d.bindFlags;
        gl.GenBuffers(1, &b.gl);
        gl.BindBuffer(GL_COPY_WRITE_BUFFER, b.gl);     // neutral target: does not touch VAO / UBO state
        gl.BufferData(GL_COPY_WRITE_BUFFER, d.byteWidth, initData, d.dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
        return add(buffers_, std::move(b));
    }

    bool UpdateBuffer(Handle h, uint32_t offset, const void* data, uint32_t size) {
        if (predicatedOut()) return true;
        Buffer* b = find(buffers_, h);
        if (!b || offset + size > b->size) return false;
        gl.BindBuffer(GL_COPY_WRITE_BUFFER, b->gl);
        gl.BufferSubData(GL_COPY_WRITE_BUFFER, offset, size, data);
        return true;
    }

    // init: one SubresourceData per subresource (mipLevels * arraySize entries, layer * mips + mip), or nullptr.
    Handle CreateTexture2D(const Texture2DDesc& d, const SubresourceData* init) {
        const FormatInfo* fi = LookupFormat(d.format);
        if (fi && (d.bindFlags & BIND_DEPTH_STENCIL)) fi = depthVariant(d.format, fi);
        if (!fi || fi->path == FmtPath::Unsupported) { log("CreateTexture2D: unsupported format %d", int(d.format)); return 0; }
        if (d.cube && (d.arraySize != 6 || d.width != d.height)) { log("CreateTexture2D: a cube needs arraySize == 6 and width == height"); return 0; }
        const bool ms = d.sampleCount > 1;
        if (ms) {
            if (d.usage == USAGE_STAGING || fi->path == FmtPath::Transcode || IsBlockCompressed(d.format)) { log("CreateTexture2D: multisampled staging/BCn textures are not allowed"); return 0; }
            if (!(d.bindFlags & (BIND_RENDER_TARGET | BIND_DEPTH_STENCIL))) { log("CreateTexture2D: multisampled textures need BIND_RENDER_TARGET or BIND_DEPTH_STENCIL"); return 0; }
            if (d.mipLevels > 1) { log("CreateTexture2D: multisampled textures have exactly one mip"); return 0; }
            if (d.arraySize > 1) { log("CreateTexture2D: multisampled arrays are not implemented yet"); return 0; }
            if (init) { log("CreateTexture2D: multisampled textures cannot have initial data"); return 0; }
        }
        if (d.usage == USAGE_STAGING) return createStagingTexture(d, fi, init);
        if (fi->path == FmtPath::Emulated && !(fi->flags & FF_DEPTH)) haveNorm16Emu_ = true;     // R16 / RG16 / RGBA16 _UNORM / _SNORM
        if (fi->path == FmtPath::Transcode) return createBcTexture(d, fi, init);
        if (!d.arraySize || !d.width || !d.height) return 0;

        Texture2D t;
        t.w = d.width; t.h = d.height; t.fmt = d.format; t.fi = fi; t.bindFlags = d.bindFlags;
        t.samples = ms ? d.sampleCount : 1;
        t.layers = d.arraySize;
        t.target = ms ? GL_TEXTURE_2D_MULTISAMPLE : d.cube ? GL_TEXTURE_CUBE_MAP : (d.arraySize > 1 || d.forceArray ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D);
        t.mips = ms ? 1 : (d.mipLevels ? d.mipLevels : fullMipCount(d.width, d.height));
        while (gl.GetError() != GL_NO_ERROR) {}
        gl.GenTextures(1, &t.gl);
        gl.BindTexture(t.target, t.gl);
        if (ms) gl.TexStorage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, GLsizei(d.sampleCount), fi->internalFmt, d.width, d.height, GL_TRUE);
        else if (t.target == GL_TEXTURE_2D_ARRAY) gl.TexStorage3D(GL_TEXTURE_2D_ARRAY, t.mips, fi->internalFmt, d.width, d.height, t.layers);
        else    gl.TexStorage2D(t.target, t.mips, fi->internalFmt, d.width, d.height);   // 2D or cube

        if (fi->flags & FF_ALPHA1) gl.TexParameteri(t.target, GL_TEXTURE_SWIZZLE_A, GL_ONE);
        if (fi->flags & FF_ALPHA_SW) {                 // A8: (0,0,0,R)
            gl.TexParameteri(t.target, GL_TEXTURE_SWIZZLE_A, GL_RED);
            gl.TexParameteri(t.target, GL_TEXTURE_SWIZZLE_R, GL_ZERO);
            gl.TexParameteri(t.target, GL_TEXTURE_SWIZZLE_G, GL_ZERO);
            gl.TexParameteri(t.target, GL_TEXTURE_SWIZZLE_B, GL_ZERO);
        }
        if (init) {
            if (fi->flags & FF_DEPTH) log("CreateTexture2D: initial data for depth formats ignored");
            else for (uint32_t sub = 0; sub < subCount(t); sub++)
                if (init[sub].data) uploadMip(t, sub, init[sub]);
        }
        if (gl.GetError() != GL_NO_ERROR) { log("CreateTexture2D: GL error for %s (samples=%u)", fi->name, t.samples); gl.DeleteTextures(1, &t.gl); return 0; }
        return add(textures_, std::move(t));
    }

    // init: one SubresourceData per subresource (layer * mips + mip); pitches are ignored, as in D3D10.
    Handle CreateTexture1D(const Texture1DDesc& d, const SubresourceData* init = nullptr) {
        if (!d.width || !d.arraySize) return 0;
        if (IsBlockCompressed(d.format)) { log("CreateTexture1D: block-compressed formats are not allowed"); return 0; }
        Texture2DDesc t;
        t.width = d.width; t.height = 1; t.arraySize = d.arraySize; t.format = d.format;
        t.mipLevels = d.mipLevels ? d.mipLevels : fullMipCount(d.width, 1);
        t.bindFlags = d.bindFlags; t.usage = d.usage;
        t.forceArray = d.arrayView;
        std::vector<SubresourceData> tight;
        if (init) {
            tight.assign(init, init + size_t(t.mipLevels) * t.arraySize);
            for (SubresourceData& s : tight) s.rowPitch = s.depthPitch = 0;
        }
        const Handle h = CreateTexture2D(t, init ? tight.data() : nullptr);
        if (Texture2D* tex = find(textures_, h)) tex->is1d = true;
        return h;
    }

    // init: one SubresourceData per mip (rowPitch / depthPitch as in D3D10; 0 = tight).
    Handle CreateTexture3D(const Texture3DDesc& d, const SubresourceData* init = nullptr) {
        const FormatInfo* fi = LookupFormat(d.format);
        if (!fi || fi->path == FmtPath::Unsupported) { log("CreateTexture3D: unsupported format %d", int(d.format)); return 0; }
        if (!d.width || !d.height || !d.depth) return 0;
        // BCn: transcoded to ASTC 4x4, one 2D transcode per W slice (needs GL_KHR_texture_compression_astc_sliced_3d)
        const bool bc = fi->path == FmtPath::Transcode;
        DtFormat df = DT_BC1;
        if (IsBlockCompressed(d.format) && !bc) { log("CreateTexture3D: %s has no ASTC transcoder path: 3D is not supported", fi->name); return 0; }
        if (bc && !dxgiToDt(d.format, df)) { log("CreateTexture3D: %s has no BCn transcoder mapping", fi->name); return 0; }
        if (bc && init && !ensureTranscoder()) return 0;
        if (fi->flags & FF_DEPTH) { log("CreateTexture3D: depth formats cannot be 3D"); return 0; }

        Texture2D t;
        t.w = d.width; t.h = d.height; t.depth = d.depth; t.is3d = true; t.layers = 1;
        t.fmt = d.format; t.fi = fi; t.bindFlags = d.bindFlags;
        t.target = GL_TEXTURE_3D;
        t.mips = d.mipLevels ? d.mipLevels : fullMipCount(d.width > d.height ? d.width : d.height, d.depth);
        if (d.usage == USAGE_STAGING) {
            t.staging = true; t.bindFlags = 0;
            t.cpu.resize(t.mips);
            for (uint32_t m = 0; m < t.mips; m++) {
                const SubInfo si = subInfo(t, m);
                t.cpu[m].assign(si.size, 0);
                if (init && init[m].data) {
                    const uint32_t row = init[m].rowPitch ? init[m].rowPitch : si.rowBytes;
                    const uint32_t slice = init[m].depthPitch ? init[m].depthPitch : row * si.rows;
                    if (bc) copyCpuBlocks3D(static_cast<const uint8_t*>(init[m].data), row, slice, t.cpu[m].data(), si.rowBytes,
                                            uint32_t(si.sliceBytes), 0, si.rows, si.d, si.rowBytes);
                    else    copyCpuBox3D(static_cast<const uint8_t*>(init[m].data), row, slice, t.cpu[m].data(), si.rowBytes, uint32_t(si.sliceBytes),
                                         0, 0, 0, 0, 0, 0, si.w, si.h, si.d, fi->bytes);
                }
            }
            return add(textures_, std::move(t));
        }
        while (gl.GetError() != GL_NO_ERROR) {}
        gl.GenTextures(1, &t.gl);
        gl.BindTexture(GL_TEXTURE_3D, t.gl);
        gl.TexStorage3D(GL_TEXTURE_3D, t.mips, fi->internalFmt, d.width, d.height, d.depth);
        if (bc) {
            if (gl.GetError() != GL_NO_ERROR) {
                log("CreateTexture3D: driver refused ASTC 3D storage for %s (GL_KHR_texture_compression_astc_sliced_3d missing?)", fi->name);
                gl.DeleteTextures(1, &t.gl);
                return 0;
            }
            applyBcSwizzle(GL_TEXTURE_3D, fi);
        }
        if (fi->flags & FF_ALPHA1) gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
        if (fi->flags & FF_ALPHA_SW) {
            gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_A, GL_RED);
            gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_R, GL_ZERO);
            gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_G, GL_ZERO);
            gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_SWIZZLE_B, GL_ZERO);
        }
        if (init)
            for (uint32_t m = 0; m < t.mips; m++)
                if (init[m].data) {
                    const SubInfo si = subInfo(t, m);
                    if (bc) {
                        if (!transcodeVolume(t, df, m, 0, si.d, init[m].data, init[m].rowPitch, init[m].depthPitch)) {
                            log("CreateTexture3D: transcode of %s mip %u failed", fi->name, m);
                            gl.DeleteTextures(1, &t.gl);
                            return 0;
                        }
                    } else uploadRegion3D(t, m, 0, 0, 0, si.w, si.h, si.d, init[m].data, init[m].rowPitch, init[m].depthPitch);
                }
        if (gl.GetError() != GL_NO_ERROR) { log("CreateTexture3D: GL error for %s", fi->name); gl.DeleteTextures(1, &t.gl); return 0; }
        return add(textures_, std::move(t));
    }

    // mostDetailedMip / mipLevels: mip range via TEXTURE_BASE/MAX_LEVEL (mipLevels 0 or 0xFFFFFFFF = all remaining).
    // Slice subsets are not possible (no texture views on this GPU): an SRV of an array covers every slice.
    Handle CreateSRV(Handle tex, uint32_t mostDetailedMip = 0, uint32_t mipLevels = 0, uint32_t firstSlice = 0, uint32_t sliceCount = 0) {
        Texture2D* t = find(textures_, tex);
        if (!t || !(t->bindFlags & BIND_SHADER_RESOURCE)) { log("CreateSRV: texture lacks BIND_SHADER_RESOURCE"); return 0; }
        if (mostDetailedMip >= t->mips) { log("CreateSRV: MostDetailedMip %u out of range (%u mips)", mostDetailedMip, t->mips); return 0; }
        const uint32_t avail = t->mips - mostDetailedMip;
        if (mipLevels == 0 || mipLevels == 0xFFFFFFFFu) mipLevels = avail;
        if (mipLevels > avail) { log("CreateSRV: MipLevels %u exceeds the %u available", mipLevels, avail); return 0; }
        if (firstSlice >= t->layers) { log("CreateSRV: FirstArraySlice %u out of range", firstSlice); return 0; }
        if (sliceCount == 0 || sliceCount == 0xFFFFFFFFu) sliceCount = t->layers - firstSlice;
        if (firstSlice != 0 || sliceCount != t->layers) { log("CreateSRV: array slice subsets are not supported (no texture views on GLES)"); return 0; }
        View v;
        v.tex = tex; v.mip = mostDetailedMip; v.mipCount = mipLevels;
        return add(views_, std::move(v));
    }
    // One mip and one slice, or all slices (layered, for a GS that writes SV_RenderTargetArrayIndex).
    // Array/cube: one mip and one slice, or all slices (layered). Texture3D: firstSlice / sliceCount are W slices of that mip.
    Handle CreateRTV(Handle tex, uint32_t mip = 0, uint32_t firstSlice = 0, uint32_t sliceCount = 1) {
        Texture2D* t = find(textures_, tex);
        if (!t || !(t->bindFlags & BIND_RENDER_TARGET) || mip >= t->mips) { log("CreateRTV: invalid texture/mip"); return 0; }
        const uint32_t n = t->is3d ? ((t->depth >> mip) ? (t->depth >> mip) : 1) : t->layers;
        if (firstSlice >= n) { log("CreateRTV: first slice %u out of range (%u)", firstSlice, n); return 0; }
        if (sliceCount == 0xFFFFFFFFu) sliceCount = n - firstSlice;
        if (sliceCount != 1 && !(firstSlice == 0 && sliceCount == n)) {
            log("CreateRTV: a view is one slice or ALL slices (GL attaches whole arrays / volumes only)"); return 0;
        }
        View v;
        v.tex = tex; v.mip = mip; v.firstLayer = firstSlice; v.layerCount = sliceCount;
        return add(views_, std::move(v));
    }
    Handle CreateDSV(Handle tex, uint32_t firstSlice = 0, uint32_t sliceCount = 1) {
        Texture2D* t = find(textures_, tex);
        if (!t || !(t->bindFlags & BIND_DEPTH_STENCIL) || !(t->fi->flags & FF_DEPTH)) { log("CreateDSV: invalid texture"); return 0; }
        if (firstSlice >= t->layers) { log("CreateDSV: FirstArraySlice %u out of range", firstSlice); return 0; }
        if (sliceCount == 0xFFFFFFFFu) sliceCount = t->layers - firstSlice;
        if (sliceCount != 1 && !(firstSlice == 0 && sliceCount == t->layers)) {
            log("CreateDSV: a view is one slice or ALL slices (GL attaches whole arrays only)"); return 0;
        }
        View v;
        v.tex = tex; v.firstLayer = firstSlice; v.layerCount = sliceCount;
        return add(views_, std::move(v));
    }

    Handle CreateSampler(const SamplerDesc& d) {
        Sampler s;
        s.gl = makeGlSampler(d);
        s.desc = d;
        return add(samplers_, std::move(s));
    }

    // ---------------- shaders / input layout ----------------
    Handle CreateVertexShader(const void* dxbc, size_t size) { return createShader(dxbc, size, XlatStage::Vertex); }
    Handle CreatePixelShader(const void* dxbc, size_t size)  { return createShader(dxbc, size, XlatStage::Pixel); }
    Handle CreateGeometryShader(const void* dxbc, size_t size) { return createShader(dxbc, size, XlatStage::Geometry); }   // needs a GLES 3.2 context

    Handle CreateInputLayout(const InputElementDesc* e, uint32_t n) {
        Layout l;
        uint32_t slotOffset[16] = {};
        for (uint32_t i = 0; i < n; i++) {
            VFmt vf;
            const FormatInfo* fi = LookupFormat(e[i].format);
            if (!fi || !vertexFormat(e[i].format, vf) || e[i].slot >= 16) {
                log("CreateInputLayout: unsupported element %s%u (format %d)", e[i].semantic.c_str(), e[i].semanticIndex, int(e[i].format));
                return 0;
            }
            Layout::Elem el;
            el.name = e[i].semantic;
            el.index = e[i].semanticIndex;
            el.size = vf.size; el.type = vf.type; el.norm = vf.norm; el.intg = vf.intg;
            el.slot = e[i].slot;
            el.offset = e[i].alignedByteOffset == kAppendAligned ? slotOffset[el.slot] : e[i].alignedByteOffset;
            slotOffset[el.slot] = el.offset + fi->bytes;
            el.perInstance = e[i].perInstance;
            el.rate = e[i].stepRate;
            l.elems.push_back(el);
        }
        return add(layouts_, std::move(l));
    }

    // ---------------- input assembler ----------------
    void IASetInputLayout(Handle l) { layout_ = l; layoutDirty_ = true; }
    void IASetVertexBuffers(uint32_t start, uint32_t n, const Handle* bufs, const uint32_t* strides, const uint32_t* offsets) {
        for (uint32_t i = 0; i < n && start + i < 16; i++) {
            vb_[start + i] = { bufs[i], strides[i], offsets[i] };
        }
        vbDirty_ = true;
    }
    void IASetIndexBuffer(Handle buf, DXGI_FORMAT fmt, uint32_t offset) {
        ib_ = buf; ibFmt_ = fmt; ibOffset_ = offset;
        Buffer* b = find(buffers_, buf);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, b ? b->gl : 0);     // lives in our single VAO
    }
    void IASetPrimitiveTopology(Topology t) { topo_ = t; }

    // ---------------- shader stages ----------------
    void VSSetShader(Handle s) { vs_.shader = s; layoutDirty_ = true; }
    void PSSetShader(Handle s) { ps_.shader = s; }
    void GSSetShader(Handle s) { gs_.shader = s; }   // 0 = no geometry shader
    void GSSetConstantBuffers(uint32_t start, uint32_t n, const Handle* b) { setCbs(XlatStage::Geometry, gs_, start, n, b); }
    void GSSetShaderResources(uint32_t start, uint32_t n, const Handle* v) { for (uint32_t i = 0; i < n && start + i < 128; i++) gs_.srv[start + i] = v[i]; }
    void GSSetSamplers(uint32_t start, uint32_t n, const Handle* s) { for (uint32_t i = 0; i < n && start + i < 16; i++) gs_.smp[start + i] = s[i]; }
    void VSSetConstantBuffers(uint32_t start, uint32_t n, const Handle* b) { setCbs(XlatStage::Vertex, vs_, start, n, b); }
    void PSSetConstantBuffers(uint32_t start, uint32_t n, const Handle* b) { setCbs(XlatStage::Pixel, ps_, start, n, b); }
    void VSSetShaderResources(uint32_t start, uint32_t n, const Handle* v) { for (uint32_t i = 0; i < n && start + i < 128; i++) vs_.srv[start + i] = v[i]; }
    void PSSetShaderResources(uint32_t start, uint32_t n, const Handle* v) { for (uint32_t i = 0; i < n && start + i < 128; i++) ps_.srv[start + i] = v[i]; }
    void VSSetSamplers(uint32_t start, uint32_t n, const Handle* s) { for (uint32_t i = 0; i < n && start + i < 16; i++) vs_.smp[start + i] = s[i]; }
    void PSSetSamplers(uint32_t start, uint32_t n, const Handle* s) { for (uint32_t i = 0; i < n && start + i < 16; i++) ps_.smp[start + i] = s[i]; }

    // ---------------- state objects ----------------
    Handle CreateRasterizerState(const RasterizerDesc& d) {
        if (d.wireframe) log("rasterizer: wireframe is not available on ES, drawing solid");
        return add(rasters_, RasterizerDesc(d));
    }
    Handle CreateDepthStencilState(const DepthStencilDesc& d) { return add(depths_, DepthStencilDesc(d)); }
    Handle CreateBlendState(const BlendDesc& d) { return add(blends_, BlendDesc(d)); }

    void RSSetState(Handle s) { raster_ = s; pipeDirty_ = true; }
    // Opt-in approximation of D3D10 DepthBiasClamp (decal_depth_bias.h): when a rasterizer state has depthBiasClamp != 0
    // and a non-zero bias, the far end of glDepthRangef is pulled back by `ulps` depth-buffer ulps. 0 = off (default).
    void SetDepthBiasClampEmulation(int ulps) { depthBiasClampUlps_ = ulps > 0 ? ulps : 0; pipeDirty_ = true; }
    void OMSetDepthStencilState(Handle s, uint32_t stencilRef) { depth_ = s; stencilRef_ = stencilRef; pipeDirty_ = true; }
    void OMSetBlendState(Handle s, const float blendFactor[4], uint32_t sampleMask) {
        blend_ = s;
        for (int i = 0; i < 4; i++) blendFactor_[i] = blendFactor ? blendFactor[i] : 1.f;
        sampleMask_ = sampleMask;
        pipeDirty_ = true;
    }
    void RSSetScissorRects(uint32_t n, const Rect* r) {   // ES has no scissor arrays: only rect 0
        scissor_ = n ? r[0] : Rect();
        pipeDirty_ = true;
    }

    // ---------------- output merger / rasterizer ----------------
    void OMSetRenderTargets(uint32_t n, const Handle* rtvs, Handle dsv) {
        if (n > 4) { log("OMSetRenderTargets: %u render targets requested, Mali-G52 supports 4; extra ones ignored", n); n = 4; }
        for (uint32_t i = 0; i < 4; i++) rtv_[i] = (i < n && rtvs) ? rtvs[i] : 0;
        dsv_ = dsv;
        rtDirty_ = true;
        if (depthBiasClampUlps_ > 0) pipeDirty_ = true;   // depth-range pull-back depends on the DSV's bit depth
    }
    void RSSetViewport(const Viewport& v) {   // ES has no viewport arrays: only viewport 0
        vp_ = v;
        gl.Viewport(GLint(v.x), GLint(v.y), GLsizei(v.width), GLsizei(v.height));
        pipeDirty_ = true;                    // glDepthRangef is issued in applyPipelineState (needs the raster state)
    }

    void ClearRenderTargetView(Handle rtv, const float color[4]) {
        if (predicatedOut()) return;
        View* v = find(views_, rtv);
        Texture2D* t = v ? find(textures_, v->tex) : nullptr;
        if (!t) return;
        gl.BindFramebuffer(GL_FRAMEBUFFER, scratchFbo_);
        attachView(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, *t, *v);
        const GLenum buf = GL_COLOR_ATTACHMENT0;
        gl.DrawBuffers(1, &buf);
        gl.Disable(GL_SCISSOR_TEST);                   // D3D clears ignore scissor and write masks
        gl.ColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl.ClearBufferfv(GL_COLOR, 0, color);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        rtDirty_ = true;                               // main FBO must be rebound before the next draw
        pipeDirty_ = true;                             // masks / scissor were overridden
    }

    // flags: 1 = depth, 2 = stencil (D3D10_CLEAR_*)
    void ClearDepthStencilView(Handle dsv, uint32_t flags, float depth, uint8_t stencil) {
        if (predicatedOut()) return;
        View* v = find(views_, dsv);
        Texture2D* t = v ? find(textures_, v->tex) : nullptr;
        if (!t) return;
        const bool hasStencil = t->fi->internalFmt == GL_DEPTH24_STENCIL8 || t->fi->internalFmt == GL_DEPTH32F_STENCIL8;
        const GLenum att = hasStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
        gl.BindFramebuffer(GL_FRAMEBUFFER, scratchFbo_);
        attachView(GL_FRAMEBUFFER, att, *t, *v);
        gl.Disable(GL_SCISSOR_TEST);
        gl.DepthMask(GL_TRUE);
        gl.StencilMask(0xFF);
        if (hasStencil && (flags & 3) == 3) gl.ClearBufferfi(GL_DEPTH_STENCIL, 0, depth, stencil);
        else if (flags & 1) gl.ClearBufferfv(GL_DEPTH, 0, &depth);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, att, GL_TEXTURE_2D, 0, 0);
        rtDirty_ = true;
        pipeDirty_ = true;
    }

    // ---------------- resource operations ----------------
    // depthPitch: Texture3D only (0 = rowPitch * box height).
    bool UpdateSubresource(Handle res, uint32_t sub, const Box* box, const void* data, uint32_t rowPitch, uint32_t depthPitch = 0) {
        if (predicatedOut()) return true;
        if (Buffer* b = find(buffers_, res)) {
            const uint32_t off = box ? box->left : 0;
            const uint32_t size = box ? box->right - box->left : b->size;
            if (off + size > b->size) { log("UpdateSubresource: range outside the buffer"); return false; }
            gl.BindBuffer(GL_COPY_WRITE_BUFFER, b->gl);
            gl.BufferSubData(GL_COPY_WRITE_BUFFER, off, size, data);
            return true;
        }
        Texture2D* t = find(textures_, res);
        if (!t || sub >= subCount(*t)) { log("UpdateSubresource: invalid resource"); return false; }
        if (t->samples > 1) { log("UpdateSubresource: multisampled textures cannot be updated"); return false; }
        return texUpdate(*t, sub, box, data, rowPitch, depthPitch);
    }

    // Buffers: mapped directly. GPU textures: a CPU copy is returned and uploaded by Unmap (READ fills it by readback,
    // supported for 8-bit and 32-bit float colour formats). STAGING textures: the CPU memory itself.
    bool Map(Handle res, uint32_t sub, uint32_t type, MappedSubresource& out) {
        out = MappedSubresource();
        if (Buffer* b = find(buffers_, res)) {
            if (b->mapped) { log("Map: buffer is already mapped"); return false; }
            GLbitfield f = 0;
            switch (type) {
            case MAP_READ:                 f = GL_MAP_READ_BIT; break;
            case MAP_WRITE:                f = GL_MAP_WRITE_BIT; break;
            case MAP_READ_WRITE:           f = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT; break;
            case MAP_WRITE_DISCARD:        f = GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT; break;
            case MAP_WRITE_NO_OVERWRITE:   f = GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT; break;
            default: return false;
            }
            gl.BindBuffer(GL_COPY_WRITE_BUFFER, b->gl);
            void* p = gl.MapBufferRange(GL_COPY_WRITE_BUFFER, 0, b->size, f);
            if (!p) { log("Map: glMapBufferRange failed"); return false; }
            b->mapped = true;
            out.data = p; out.rowPitch = out.depthPitch = b->size;
            return true;
        }
        Texture2D* t = find(textures_, res);
        if (!t || sub >= subCount(*t)) { log("Map: invalid resource"); return false; }
        if (t->samples > 1) { log("Map: multisampled textures cannot be mapped"); return false; }
        if (t->mapped) { log("Map: texture is already mapped"); return false; }
        const SubInfo si = subInfo(*t, subMip(*t, sub));
        if (t->staging) {
            out.data = t->cpu[sub].data();
        } else {
            t->shadow.assign(si.size, 0);
            if ((type == MAP_READ || type == MAP_READ_WRITE) && !readbackMip(*t, sub, t->shadow)) {
                log("Map: reading back %s from the GPU is not supported", t->fi->name);
                return false;
            }
            out.data = t->shadow.data();
        }
        out.rowPitch = si.rowBytes;
        out.depthPitch = uint32_t(si.sliceBytes);          // 3D: bytes per W slice
        t->mapped = true; t->mapSub = sub; t->mapType = type;
        return true;
    }

    void Unmap(Handle res, uint32_t sub) {
        (void)sub;
        if (Buffer* b = find(buffers_, res)) {
            if (!b->mapped) return;
            gl.BindBuffer(GL_COPY_WRITE_BUFFER, b->gl);
            gl.UnmapBuffer(GL_COPY_WRITE_BUFFER);
            b->mapped = false;
            return;
        }
        Texture2D* t = find(textures_, res);
        if (!t || !t->mapped) return;
        t->mapped = false;
        if (t->staging) return;
        if (t->mapType != MAP_READ) texUpdate(*t, t->mapSub, nullptr, t->shadow.data(), 0);
        std::vector<uint8_t>().swap(t->shadow);
    }

    // Texture boxes are in texels (BCn: whole subresource only); buffer boxes are byte ranges.
    // Texture3D: dz = destination W offset, box->front/back = source W range.
    bool CopySubresourceRegion(Handle dst, uint32_t dstSub, uint32_t dx, uint32_t dy,
                               Handle src, uint32_t srcSub, const Box* box, uint32_t dz = 0) {
        if (predicatedOut()) return true;
        Buffer* sb = find(buffers_, src);
        Buffer* db = find(buffers_, dst);
        if (sb || db) {
            if (!sb || !db) { log("CopySubresourceRegion: buffer/texture mix"); return false; }
            const uint32_t so = box ? box->left : 0;
            const uint32_t size = box ? box->right - box->left : sb->size;
            if (so + size > sb->size || dx + size > db->size) { log("CopySubresourceRegion: range outside the buffers"); return false; }
            gl.BindBuffer(GL_COPY_READ_BUFFER, sb->gl);
            gl.BindBuffer(GL_COPY_WRITE_BUFFER, db->gl);
            gl.CopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, so, dx, size);
            return true;
        }
        Texture2D* st = find(textures_, src);
        Texture2D* dt = find(textures_, dst);
        if (!st || !dt || srcSub >= subCount(*st) || dstSub >= subCount(*dt)) { log("CopySubresourceRegion: invalid resource"); return false; }
        if (st->samples != dt->samples) { log("CopySubresourceRegion: sample counts differ (use ResolveSubresource)"); return false; }
        if (st->is3d != dt->is3d) { log("CopySubresourceRegion: 2D and 3D textures cannot be mixed"); return false; }
        if (st->is1d != dt->is1d) { log("CopySubresourceRegion: 1D and 2D textures cannot be mixed"); return false; }
        Box line;
        if (st->is1d && box) { line.left = box->left; line.right = box->right; line.bottom = 1; box = &line; }
        const uint32_t sMip = subMip(*st, srcSub), dMip = subMip(*dt, dstSub), sLayer = subLayer(*st, srcSub), dLayer = subLayer(*dt, dstSub);
        const SubInfo ss = subInfo(*st, sMip), ds = subInfo(*dt, dMip);
        const bool bc = IsBlockCompressed(st->fmt);
        const uint32_t sx = box ? box->left : 0, sy = box ? box->top : 0, sz = box ? box->front : 0;
        const uint32_t w = box ? box->right - box->left : ss.w, h = box ? box->bottom - box->top : ss.h;
        const uint32_t d = st->is3d ? (box ? box->back - box->front : ss.d) : 1;
        if (sx + w > ss.w || sy + h > ss.h || dx + w > ds.w || dy + h > ds.h) { log("CopySubresourceRegion: region outside a subresource"); return false; }
        if (st->is3d && (sz + d > ss.d || dz + d > ds.d)) { log("CopySubresourceRegion: depth range outside a subresource"); return false; }
        if (bc && (w != ss.w || h != ss.h || dx || dy)) { log("CopySubresourceRegion: BCn copies must cover the whole mip"); return false; }
        const uint32_t bpt = st->fi->bytes;

        if (!st->staging && !dt->staging) {                                      // GPU -> GPU
            while (gl.GetError() != GL_NO_ERROR) {}
            gl.CopyImageSubData(st->gl, st->target, GLint(sMip), sx, sy, GLint(st->is3d ? sz : sLayer),
                                dt->gl, dt->target, GLint(dMip), dx, dy, GLint(dt->is3d ? dz : dLayer), w, h, d);
            return gl.GetError() == GL_NO_ERROR;
        }
        if (!st->staging && dt->staging) {                                       // GPU -> staging (readback)
            std::vector<uint8_t> tmp;
            if (!readbackMip(*st, srcSub, tmp)) { log("CopySubresourceRegion: cannot read back %s", st->fi->name); return false; }
            copyCpuBox3D(tmp.data(), ss.rowBytes, uint32_t(ss.sliceBytes), dt->cpu[dstSub].data(), ds.rowBytes, uint32_t(ds.sliceBytes),
                         dx, dy, dz, sx, sy, sz, w, h, d, bpt);
            return true;
        }
        if (st->staging && !dt->staging) {                                       // staging -> GPU (upload)
            const uint8_t* base = st->cpu[srcSub].data();
            Box b;
            b.left = dx; b.top = dy; b.front = dz; b.right = dx + w; b.bottom = dy + h; b.back = dz + d;
            return texUpdate(*dt, dstSub, &b, base + size_t(sz) * ss.sliceBytes + size_t(sy) * ss.rowBytes + size_t(sx) * bpt,
                             ss.rowBytes, uint32_t(ss.sliceBytes));
        }
        if (bc) dt->cpu[dstSub] = st->cpu[srcSub];                               // staging -> staging
        else copyCpuBox3D(st->cpu[srcSub].data(), ss.rowBytes, uint32_t(ss.sliceBytes), dt->cpu[dstSub].data(), ds.rowBytes, uint32_t(ds.sliceBytes),
                          dx, dy, dz, sx, sy, sz, w, h, d, bpt);
        return true;
    }

    bool CopyResource(Handle dst, Handle src) {
        if (predicatedOut()) return true;
        if (Buffer* sb = find(buffers_, src)) {
            Buffer* db = find(buffers_, dst);
            if (!db) { log("CopyResource: buffer/texture mix"); return false; }
            Box b;
            b.right = sb->size < db->size ? sb->size : db->size;
            return CopySubresourceRegion(dst, 0, 0, 0, src, 0, &b);
        }
        Texture2D* st = find(textures_, src);
        Texture2D* dt = find(textures_, dst);
        if (!st || !dt) { log("CopyResource: invalid resource"); return false; }
        if (st->layers != dt->layers) { log("CopyResource: array sizes differ"); return false; }
        const uint32_t n = st->mips < dt->mips ? st->mips : dt->mips;
        bool ok = true;
        for (uint32_t l = 0; l < st->layers; l++)
            for (uint32_t m = 0; m < n; m++)
                if (!CopySubresourceRegion(dst, l * dt->mips + m, 0, 0, src, l * st->mips + m, nullptr)) ok = false;
        return ok;
    }

    // D3D10 ResolveSubresource: multisampled colour texture -> single-sample texture of the same format and size.
    bool ResolveSubresource(Handle dst, uint32_t dstSub, Handle src, uint32_t srcSub) {
        if (predicatedOut()) return true;
        Texture2D* st = find(textures_, src);
        Texture2D* dt = find(textures_, dst);
        if (!st || !dt || st->staging || dt->staging) { log("ResolveSubresource: invalid resource"); return false; }
        if (st->samples < 2 || dt->samples != 1) { log("ResolveSubresource: source must be multisampled and destination single-sample"); return false; }
        if (srcSub != 0 || dstSub >= subCount(*dt)) { log("ResolveSubresource: invalid subresource"); return false; }
        if ((st->fi->flags | dt->fi->flags) & FF_DEPTH) { log("ResolveSubresource: depth formats cannot be resolved"); return false; }
        if (st->fi->internalFmt != dt->fi->internalFmt || (st->fi->flags & FF_SWAP_RB) != (dt->fi->flags & FF_SWAP_RB)) {
            log("ResolveSubresource: source and destination formats differ"); return false;
        }
        const SubInfo ds = subInfo(*dt, subMip(*dt, dstSub));
        if (st->w != ds.w || st->h != ds.h) { log("ResolveSubresource: size mismatch"); return false; }

        while (gl.GetError() != GL_NO_ERROR) {}
        const GLenum att = GL_COLOR_ATTACHMENT0;
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, scratchFbo_);
        gl.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, st->target, st->gl, 0);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFbo_);
        attachTex(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, *dt, subMip(*dt, dstSub), subLayer(*dt, dstSub));
        gl.DrawBuffers(1, &att);
        bool ok = gl.CheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                  gl.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (!ok) log("ResolveSubresource: framebuffer incomplete");
        else {
            gl.Disable(GL_SCISSOR_TEST);                // blits are clipped by the scissor test
            gl.BlitFramebuffer(0, 0, GLint(st->w), GLint(st->h), 0, 0, GLint(ds.w), GLint(ds.h), GL_COLOR_BUFFER_BIT, GL_NEAREST);
            ok = gl.GetError() == GL_NO_ERROR;
            if (!ok) log("ResolveSubresource: glBlitFramebuffer failed");
        }
        gl.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        rtDirty_ = true;
        pipeDirty_ = true;
        return ok;
    }

    // Copies a (single-sample) back buffer into the default framebuffer (window surface) of size w x h.
    // D3D row 0 is the top; GL window row 0 is the bottom, so the blit flips Y.
    bool PresentToDefaultFramebuffer(Handle backBuffer, uint32_t w, uint32_t h) {
        Texture2D* t = find(textures_, backBuffer);
        if (!t || t->staging || t->samples > 1 || (t->fi->flags & FF_DEPTH) || !w || !h) { log("Present: invalid back buffer"); return false; }
        while (gl.GetError() != GL_NO_ERROR) {}
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, scratchFbo_);
        attachTex(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, *t, 0, 0);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        bool ok = gl.CheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (!ok) log("Present: back buffer framebuffer incomplete");
        else {
            gl.Disable(GL_SCISSOR_TEST);
            gl.ColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            const bool same = t->w == w && t->h == h;
            const GLenum filter = (same || !(t->fi->flags & FF_FILTER)) ? GL_NEAREST : GL_LINEAR;
            gl.BlitFramebuffer(0, 0, GLint(t->w), GLint(t->h), 0, GLint(h), GLint(w), 0, GL_COLOR_BUFFER_BIT, filter);
            ok = gl.GetError() == GL_NO_ERROR;
            if (!ok) log("Present: glBlitFramebuffer failed");
        }
        gl.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        rtDirty_ = true;
        pipeDirty_ = true;
        return ok;
    }

    bool HasViews(Handle tex) const {
        for (const auto& v : views_) if (v.second.tex == tex) return true;
        return false;
    }
    // Deletes a single-sample GPU texture (swap chain back buffers). dropViews: also forget its views.
    void DestroyTexture2D(Handle h, bool dropViews) {
        Texture2D* t = find(textures_, h);
        if (!t) return;
        if (dropViews)
            for (auto it = views_.begin(); it != views_.end();) it = it->second.tex == h ? views_.erase(it) : std::next(it);
        gl.DeleteTextures(1, &t->gl);
        textures_.erase(h);
        rtDirty_ = true;
        pipeDirty_ = true;
    }
    // A view is only a description (no GL object).
    void DestroyView(Handle h) { if (views_.erase(h)) { rtDirty_ = true; pipeDirty_ = true; } }

    // Needs a filterable + renderable format (not BCn, not depth).
    bool GenerateMips(Handle srv) {
        if (predicatedOut()) return true;
        View* v = find(views_, srv);
        Texture2D* t = v ? find(textures_, v->tex) : nullptr;
        if (!t || t->staging || t->samples > 1 || IsBlockCompressed(t->fmt) || (t->fi->flags & FF_DEPTH) || !(t->fi->flags & FF_FILTER) || !(t->fi->flags & FF_RENDER)) {
            log("GenerateMips: not possible for this resource/format");
            return false;
        }
        while (gl.GetError() != GL_NO_ERROR) {}
        const uint32_t cnt = v->mipCount ? v->mipCount : t->mips - v->mip;   // D3D: mips of the view, from its most detailed one
        gl.BindTexture(t->target, t->gl);
        setMipRange(*t, v->mip, v->mip + cnt - 1);
        gl.GenerateMipmap(t->target);                                        // all slices of an array
        return gl.GetError() == GL_NO_ERROR;
    }

    // ---------------- queries (ID3D10Query / ID3D10Predicate) ----------------
    // EVENT: GL fence. OCCLUSION / OCCLUSION_PREDICATE: GL_ANY_SAMPLES_PASSED - GLES has no sample counter, so the
    // occlusion count is reported as 1 when any sample passed and 0 otherwise. TIMESTAMP / TIMESTAMP_DISJOINT:
    // GL_EXT_disjoint_timer_query, nanosecond ticks (frequency 1e9). Returns 0 for unsupported types.
    Handle CreateQuery(uint32_t type) {
        Query q;
        q.type = type;
        switch (type) {
        case QUERY_EVENT:
        case QUERY_TIMESTAMP_DISJOINT:
        case QUERY_OCCLUSION:              // GL query objects are created per segment
        case QUERY_OCCLUSION_PREDICATE:
        case QUERY_PIPELINE_STATISTICS:
            break;
        case QUERY_TIMESTAMP:
            if (!loadTimerExt()) { log("CreateQuery: GL_EXT_disjoint_timer_query is not available"); return 0; }
            gl.GenQueries(1, &q.id);
            break;
        default:
            log("CreateQuery: query type %u is not supported", type);
            return 0;
        }
        return add(queries_, std::move(q));
    }

    void DestroyQuery(Handle h) {
        Query* q = find(queries_, h);
        if (!q) return;
        if (q->id) gl.DeleteQueries(1, &q->id);
        if (q->sync) gl.DeleteSync(q->sync);
        const bool wasActive = deactivate(h);
        if (predQuery_ == h) predQuery_ = 0;
        queries_.erase(h);
        if (wasActive) restartOcclusion();
    }

    // ID3D10Device::SetPredication: draws, clears, copies and updates are skipped while the predicate's result
    // equals `value`. ES has no conditional rendering, so the CPU waits for the result. 0 = no predication.
    void SetPredication(Handle h, bool value) {
        Query* q = find(queries_, h);
        if (h && (!q || q->type != QUERY_OCCLUSION_PREDICATE)) { log("SetPredication: not an occlusion predicate"); return; }
        predQuery_ = h; predValue_ = value;
    }

    // ID3D10Asynchronous::Begin (occlusion, statistics and disjoint queries; EVENT and TIMESTAMP only have End).
    void QueryBegin(Handle h) {
        Query* q = find(queries_, h);
        if (!q) return;
        if (q->type == QUERY_OCCLUSION || q->type == QUERY_OCCLUSION_PREDICATE || q->type == QUERY_PIPELINE_STATISTICS) {
            deactivate(h);                                  // Begin on an active query starts it over
            q->segments.clear(); q->acc = 0; q->active = true; q->issued = false;
            if (q->type == QUERY_PIPELINE_STATISTICS) { q->stats = stats_; activeStats_.push_back(h); }
            else { activeOcc_.push_back(h); restartOcclusion(); }
        } else if (q->type == QUERY_TIMESTAMP_DISJOINT && loadTimerExt()) {
            GLint clear = 0;
            gl.GetIntegerv(GL_GPU_DISJOINT_EXT, &clear);        // reading the flag resets it
            q->issued = false;
        }
    }

    void QueryEnd(Handle h) {
        Query* q = find(queries_, h);
        if (!q) return;
        switch (q->type) {
        case QUERY_OCCLUSION:
        case QUERY_OCCLUSION_PREDICATE:
            if (!deactivate(h)) return;                     // End without Begin
            restartOcclusion();
            break;
        case QUERY_PIPELINE_STATISTICS:
            if (!deactivate(h)) return;
            q->stats.iaVertices = stats_.iaVertices - q->stats.iaVertices;
            q->stats.iaPrimitives = stats_.iaPrimitives - q->stats.iaPrimitives;
            q->stats.gsInvocations = stats_.gsInvocations - q->stats.gsInvocations;
            q->stats.cInvocations = stats_.cInvocations - q->stats.cInvocations;   // primitives of draws without GS
            break;
        case QUERY_EVENT:
            if (q->sync) gl.DeleteSync(q->sync);
            q->sync = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            gl.Flush();                                         // make sure the fence reaches the GPU
            break;
        case QUERY_TIMESTAMP:
            // Mali-G52: glQueryCounterEXT right after a Clear* (no draw since) fails with GL_OUT_OF_MEMORY; an
            // empty draw first avoids it (verified on device with probes, root cause inside the driver is unknown).
            Draw(0, 0);
            queryCounterEXT_(q->id, GL_TIMESTAMP_EXT);
            break;
        case QUERY_TIMESTAMP_DISJOINT: {
            GLint d = 0;
            if (loadTimerExt()) gl.GetIntegerv(GL_GPU_DISJOINT_EXT, &d);
            q->disjoint = d ? 1 : 0;
            break;
        }
        }
        q->issued = true;
    }

    // ID3D10Asynchronous::GetData: 1 = data written, 0 = not ready yet (S_FALSE), -1 = error / query not ended.
    // Sizes: EVENT / PREDICATE = BOOL (4), OCCLUSION / TIMESTAMP = UINT64 (8), TIMESTAMP_DISJOINT = 16.
    int QueryGetData(Handle h, void* data, uint32_t size, bool flush) {
        Query* q = find(queries_, h);
        if (!q || !q->issued) return -1;
        switch (q->type) {
        case QUERY_EVENT: {
            const GLenum r = gl.ClientWaitSync(q->sync, flush ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, 0);
            if (r != GL_ALREADY_SIGNALED && r != GL_CONDITION_SATISFIED) return r == GL_WAIT_FAILED ? -1 : 0;
            if (data && size >= 4) *static_cast<int32_t*>(data) = 1;
            return 1;
        }
        case QUERY_OCCLUSION:
        case QUERY_OCCLUSION_PREDICATE: {
            if (!collect(*q, false)) { if (flush) gl.Flush(); return 0; }
            const uint64_t result = q->acc;
            if (q->type == QUERY_OCCLUSION) { if (data && size >= 8) *static_cast<uint64_t*>(data) = result ? 1 : 0; }
            else                            { if (data && size >= 4) *static_cast<int32_t*>(data) = result ? 1 : 0; }
            return 1;
        }
        case QUERY_PIPELINE_STATISTICS:
            if (!collect(*q, false)) { if (flush) gl.Flush(); return 0; }
            if (data && size >= sizeof(QueryDataPipelineStatistics)) {
                QueryDataPipelineStatistics d = q->stats;
                d.vsInvocations = d.iaVertices;
                d.gsPrimitives = q->acc;
                d.cInvocations += q->acc;
                d.cPrimitives = d.cInvocations;
                d.psInvocations = 0;
                *static_cast<QueryDataPipelineStatistics*>(data) = d;
            }
            return 1;
        case QUERY_TIMESTAMP: {
            GLuint avail = 0;
            gl.GetQueryObjectuiv(q->id, GL_QUERY_RESULT_AVAILABLE, &avail);
            if (!avail) return 0;
            GLuint64 ns = 0;
            getQueryObjectui64vEXT_(q->id, GL_QUERY_RESULT_EXT, &ns);
            if (data && size >= 8) *static_cast<uint64_t*>(data) = ns;
            return 1;
        }
        case QUERY_TIMESTAMP_DISJOINT:
            if (data && size >= sizeof(QueryDataTimestampDisjoint)) {
                QueryDataTimestampDisjoint d;
                d.frequency = 1000000000ull; d.disjoint = q->disjoint; d.pad = 0;
                *static_cast<QueryDataTimestampDisjoint*>(data) = d;
            }
            return 1;
        }
        return -1;
    }

    // ---------------- capabilities (CheckFormatSupport / CheckMultisampleQualityLevels) ----------------
    const DeviceCaps& Caps() { probeCaps(); return caps_; }

    // D3D10_FORMAT_SUPPORT bit mask for a format, 0 when it cannot be used at all. Built from the format table
    // (d3d_format_map.h) and the measured DeviceCaps. Notes: SHADER_SAMPLE means HARDWARE FILTERING (fp32 and the
    // emulated norm16 formats can only be Load()ed or point sampled); BCn are transcoded to ASTC, so they are sampleable
    // textures but never render targets; 1D textures, buffer SRVs and stream output are not implemented.
    uint32_t FormatSupport(DXGI_FORMAT f) {
        const FormatInfo* fi = LookupFormat(f);
        if (!fi || fi->path == FmtPath::Unsupported) return 0;
        probeCaps();
        const bool bc = fi->path == FmtPath::Transcode;
        const bool depth = (fi->flags & FF_DEPTH) != 0;
        const bool dsv = depth && std::strncmp(fi->name, "DXGI_FORMAT_D", 13) == 0;     // D32_FLOAT, D24_UNORM_S8_UINT, ...
        const bool typeless = (fi->flags & FF_TYPELESS) != 0;
        const bool integer = fi->uploadFmt == GL_RED_INTEGER || fi->uploadFmt == GL_RG_INTEGER ||
                             fi->uploadFmt == GL_RGB_INTEGER || fi->uploadFmt == GL_RGBA_INTEGER;
        const bool msaa = maxSampleCount(*fi) > 1;

        uint32_t s = FS_TEXTURE2D | FS_MIP;
        if (!bc) s |= FS_TEXTURE1D;
        VFmt vf;
        if (!bc && !depth && vertexFormat(f, vf)) s |= FS_IA_VERTEX_BUFFER;
        if (f == DXGI_FORMAT_R16_UINT || f == DXGI_FORMAT_R32_UINT) s |= FS_IA_INDEX_BUFFER;
        if (!depth) s |= FS_TEXTURECUBE;
        // BC4/5_SNORM are native R8/RG8_SNORM; other BCn need ASTC sliced 3D (same rule as CreateTexture3D)
        DtFormat dt = DT_BC1;
        const bool bc3d = bc && dxgiToDt(f, dt) && ((fi->flags & FF_BC_SNORM) || caps_.astc3d);
        if (!depth && (!bc || bc3d)) s |= FS_TEXTURE3D;
        if (typeless) return s | FS_CAST_WITHIN_BIT_LAYOUT;
        if (dsv) {
            s |= FS_DEPTH_STENCIL;
            if (msaa) s |= FS_MULTISAMPLE_RENDERTARGET | FS_MULTISAMPLE_LOAD;
            return s;
        }

        s |= FS_SHADER_LOAD;
        if (fi->flags & FF_FILTER) s |= FS_SHADER_SAMPLE;
        if (depth) s |= FS_SHADER_SAMPLE | FS_SHADER_SAMPLE_COMPARISON;                // SRV of a depth buffer
        if (fi->flags & FF_RENDER) {
            s |= FS_RENDER_TARGET;
            const bool fp32 = fi->internalFmt == GL_R32F || fi->internalFmt == GL_RG32F || fi->internalFmt == GL_RGBA32F;
            const bool blendable = !integer && !(fi->flags & FF_SNORM) && (!fp32 || caps_.floatBlend);
            if (blendable) s |= FS_BLENDABLE;
            if (fi->flags & FF_FILTER) s |= FS_MIP_AUTOGEN;
            if (msaa) {
                s |= FS_MULTISAMPLE_RENDERTARGET | FS_MULTISAMPLE_LOAD;
                if (!integer) s |= FS_MULTISAMPLE_RESOLVE;
            }
        }
        switch (f) {                                                                    // formats a swap chain can present
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT:
            s |= FS_DISPLAY;
            break;
        default: break;
        }
        return s;
    }

    // Number of quality levels for a sample count (D3D10: 0 = unsupported, 1 = supported). 1 sample is always supported
    // for usable formats; multisampling uses the driver's own list for the format (Mali-G52: 4x).
    uint32_t CheckMultisampleQualityLevels(DXGI_FORMAT f, uint32_t sampleCount) {
        if (!FormatSupport(f)) return 0;
        if (sampleCount <= 1) return 1;
        const FormatInfo* fi = LookupFormat(f);
        GLint counts[16] = {};
        const int n = sampleCounts(*fi, counts);
        for (int i = 0; i < n; i++)
            if (uint32_t(counts[i]) == sampleCount) return 1;
        return 0;
    }

    uint32_t MaxSampleCount(DXGI_FORMAT f) {
        const FormatInfo* fi = LookupFormat(f);
        return fi ? maxSampleCount(*fi) : 0;
    }

    // ---------------- draws ----------------
    void Draw(uint32_t vertexCount, uint32_t startVertex) {
        if (vertexCount && predicatedOut()) return;          // Draw(0, 0) is also used internally
        if (!prepareDraw()) return;
        submit(vertexCount, 1, [&] { gl.DrawArrays(glTopology(), startVertex, vertexCount); });
    }
    void DrawInstanced(uint32_t vertexCountPerInstance, uint32_t instanceCount, uint32_t startVertex, uint32_t startInstance) {
        if (startInstance) log("DrawInstanced: StartInstanceLocation not available on ES (ignored)");
        if (predicatedOut() || !prepareDraw()) return;
        submit(vertexCountPerInstance, instanceCount, [&] { gl.DrawArraysInstanced(glTopology(), startVertex, vertexCountPerInstance, instanceCount); });
    }
    void DrawIndexed(uint32_t indexCount, uint32_t startIndex, int32_t baseVertex) {
        if (predicatedOut() || !prepareDraw()) return;
        const bool is32 = ibFmt_ == DXGI_FORMAT_R32_UINT;
        const uintptr_t off = ibOffset_ + uintptr_t(startIndex) * (is32 ? 4 : 2);
        submit(indexCount, 1, [&] { gl.DrawElementsBaseVertex(glTopology(), indexCount, is32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
                                                              reinterpret_cast<const void*>(off), baseVertex); });
    }
    void DrawIndexedInstanced(uint32_t indexCountPerInstance, uint32_t instanceCount, uint32_t startIndex,
                              int32_t baseVertex, uint32_t startInstance) {
        if (startInstance) log("DrawIndexedInstanced: StartInstanceLocation not available on ES (ignored)");
        if (predicatedOut() || !prepareDraw()) return;
        const bool is32 = ibFmt_ == DXGI_FORMAT_R32_UINT;
        const uintptr_t off = ibOffset_ + uintptr_t(startIndex) * (is32 ? 4 : 2);
        submit(indexCountPerInstance, instanceCount, [&] {
            gl.DrawElementsInstancedBaseVertex(glTopology(), indexCountPerInstance, is32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
                                               reinterpret_cast<const void*>(off), instanceCount, baseVertex);
        });
    }

    // Readback of 4-byte-per-texel RGBA-like formats, returned in D3D memory order (BGRA formats are swapped back).
    // wslice: Texture3D only (which W slice of the mip to read).
    bool ReadbackTexture(Handle tex, uint32_t sub, std::vector<uint8_t>& out, uint32_t* w = nullptr, uint32_t* h = nullptr, uint32_t wslice = 0) {
        Texture2D* t = find(textures_, tex);
        if (t && t->samples > 1) { log("ReadbackTexture: multisampled texture, ResolveSubresource it first"); return false; }
        if (!t || sub >= subCount(*t) || t->fi->bytes != 4 || t->fi->uploadFmt != GL_RGBA || t->fi->uploadType != GL_UNSIGNED_BYTE) {
            log("ReadbackTexture: only 4-byte RGBA8-like formats supported");
            return false;
        }
        const uint32_t mip = subMip(*t, sub), layer = subLayer(*t, sub);
        const uint32_t mw = t->w >> mip ? t->w >> mip : 1, mh = t->h >> mip ? t->h >> mip : 1;
        out.assign(size_t(mw) * mh * 4, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, scratchFbo_);
        attachTex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, *t, mip, t->is3d ? wslice : layer);
        const GLenum buf = GL_COLOR_ATTACHMENT0;
        gl.DrawBuffers(1, &buf);
        gl.Finish();
        gl.ReadPixels(0, 0, mw, mh, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        rtDirty_ = true;
        if (t->fi->flags & FF_SWAP_RB)
            for (size_t i = 0; i + 3 < out.size(); i += 4) std::swap(out[i], out[i + 2]);
        if (w) *w = mw;
        if (h) *h = mh;
        return true;
    }

    // Call while the GL context is still current (the transcoder owns GL programs/textures).
    void shutdown() { activeOcc_.clear(); activeStats_.clear(); occSegment_.reset(); queries_.clear(); snorm_.reset(); toAstc_.reset(); codec_.reset(); }
    ~Device() { shutdown(); }

    CoreGL gl;

private:
    struct Buffer    { GLuint gl = 0; uint32_t size = 0; uint32_t bindFlags = 0; bool mapped = false; };
    struct Texture2D {
        GLuint gl = 0; uint32_t w = 0, h = 0, mips = 1;
        uint32_t samples = 1; GLenum target = GL_TEXTURE_2D;   // MSAA: GL_TEXTURE_2D_MULTISAMPLE, arrays: GL_TEXTURE_2D_ARRAY
        uint32_t layers = 1;                          // array size (subresource = layer * mips + mip)
        uint32_t depth = 1; bool is3d = false;        // Texture3D (target GL_TEXTURE_3D; subresource = mip)
        bool is1d = false;                            // Texture1D: h == 1
        int32_t baseLevel = 0, maxLevel = 1000;       // cached GL_TEXTURE_BASE_LEVEL / MAX_LEVEL (GL defaults)
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; const FormatInfo* fi = nullptr; uint32_t bindFlags = 0;
        bool staging = false;                         // CPU-only: data lives in cpu[], no GL object
        std::vector<std::vector<uint8_t>> cpu;        // staging: one tightly packed array per subresource
        std::vector<uint8_t> shadow;                  // Map() on GPU textures: CPU copy, uploaded on Unmap
        bool mapped = false; uint32_t mapSub = 0, mapType = 0;
    };
    struct SubInfo { uint32_t w = 0, h = 0, d = 1, rowBytes = 0, rows = 0; size_t sliceBytes = 0, size = 0; };   // size = sliceBytes * d
    // SRV: mip = most detailed mip, mipCount = levels (0 = all remaining). RTV/DSV: mip = mip slice, firstLayer = array slice.
    // RTV/DSV: layerCount 1 = one slice (firstLayer); layerCount > 1 = ALL slices, attached layered (a GS picks the slice via gl_Layer).
    struct View      { Handle tex = 0; uint32_t mip = 0, mipCount = 0, firstLayer = 0, layerCount = 1; };
    struct Sampler   { GLuint gl = 0; GLuint glPoint = 0; SamplerDesc desc; GLuint gl1d[2] = {}; };   // glPoint: lazily built point variant
    struct Shader    { XlatShader xs; };
    struct Layout {
        struct Elem { std::string name; uint32_t index = 0; int size = 0; GLenum type = 0; bool norm = false, intg = false;
                      uint32_t slot = 0, offset = 0; bool perInstance = false; uint32_t rate = 0; };
        std::vector<Elem> elems;
    };
    struct Program   { GLuint gl = 0; XlatProgramSource src; GLint blendFactorLoc = -1; };
    struct StageState { Handle shader = 0; Handle cb[14] = {}; Handle srv[128] = {}; Handle smp[16] = {}; };
    struct VBSlot    { Handle buf = 0; uint32_t stride = 0, offset = 0; };

    template <class T> Handle add(std::unordered_map<Handle, T>& m, T&& v) { Handle h = nextId_++; m.emplace(h, std::move(v)); return h; }
    template <class T> static T* find(std::unordered_map<Handle, T>& m, Handle h) {
        if (!h) return nullptr;
        auto it = m.find(h);
        return it == m.end() ? nullptr : &it->second;
    }

    static uint32_t subMip(const Texture2D& t, uint32_t sub)   { return sub % t.mips; }
    static uint32_t subLayer(const Texture2D& t, uint32_t sub) { return sub / t.mips; }
    static uint32_t subCount(const Texture2D& t)               { return t.mips * t.layers; }

    // Attach one mip (and for arrays one slice) of a texture to the framebuffer bound at fb.
    void attachTex(GLenum fb, GLenum att, const Texture2D& t, uint32_t mip, uint32_t layer) {
        if (t.target == GL_TEXTURE_2D_ARRAY || t.target == GL_TEXTURE_3D) gl.FramebufferTextureLayer(fb, att, t.gl, GLint(mip), GLint(layer));   // 3D: layer = W slice
        else if (t.target == GL_TEXTURE_CUBE_MAP) gl.FramebufferTexture2D(fb, att, GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, t.gl, GLint(mip));   // one face
        else                                      gl.FramebufferTexture2D(fb, att, t.target, t.gl, GLint(mip));
    }

    void attachView(GLenum fb, GLenum att, const Texture2D& t, const View& v) {
        if (v.layerCount > 1) gl.FramebufferTexture(fb, att, t.gl, GLint(v.mip));      // layered attachment
        else                  attachTex(fb, att, t, v.mip, v.firstLayer);
    }

    // SRV mip range = TEXTURE_BASE_LEVEL..MAX_LEVEL of the texture. The texture must be bound to t.target on the active unit.
    // (State of the texture object, not of the view: two SRVs with different ranges on one texture in one draw conflict.)
    void setMipRange(Texture2D& t, uint32_t base, uint32_t last) {
        if (int32_t(base) != t.baseLevel) { gl.TexParameteri(t.target, GL_TEXTURE_BASE_LEVEL, GLint(base)); t.baseLevel = int32_t(base); }
        if (int32_t(last) != t.maxLevel)  { gl.TexParameteri(t.target, GL_TEXTURE_MAX_LEVEL, GLint(last)); t.maxLevel = int32_t(last); }
    }

    static SubInfo subInfo(const Texture2D& t, uint32_t mip) {
        SubInfo s;
        s.w = (t.w >> mip) ? (t.w >> mip) : 1;
        s.h = (t.h >> mip) ? (t.h >> mip) : 1;
        if (IsBlockCompressed(t.fmt)) { s.rowBytes = ((s.w + 3) / 4) * t.fi->bytes; s.rows = (s.h + 3) / 4; }
        else                          { s.rowBytes = s.w * t.fi->bytes;             s.rows = s.h; }
        s.sliceBytes = size_t(s.rowBytes) * s.rows;
        s.d = t.is3d ? ((t.depth >> mip) ? (t.depth >> mip) : 1) : 1;
        s.size = s.sliceBytes * s.d;
        return s;
    }

    static void copyCpuRegion(const uint8_t* src, uint32_t srcPitch, uint32_t sx, uint32_t sy,
                              uint8_t* dst, uint32_t dstPitch, uint32_t dx, uint32_t dy,
                              uint32_t w, uint32_t h, uint32_t bpt) {
        for (uint32_t r = 0; r < h; r++)
            std::memcpy(dst + size_t(dy + r) * dstPitch + size_t(dx) * bpt,
                        src + size_t(sy + r) * srcPitch + size_t(sx) * bpt, size_t(w) * bpt);
    }

    Handle createStagingTexture(const Texture2DDesc& d, const FormatInfo* fi, const SubresourceData* init) {
        if (!d.arraySize || !d.width || !d.height) return 0;
        Texture2D t;
        t.w = d.width; t.h = d.height; t.fmt = d.format; t.fi = fi; t.bindFlags = 0; t.staging = true;
        t.layers = d.arraySize;
        t.mips = d.mipLevels ? d.mipLevels : fullMipCount(d.width, d.height);
        t.cpu.resize(size_t(subCount(t)));
        for (uint32_t sub = 0; sub < subCount(t); sub++) {
            const SubInfo si = subInfo(t, subMip(t, sub));
            t.cpu[sub].assign(si.size, 0);
            if (init && init[sub].data) {
                const uint32_t pitch = init[sub].rowPitch ? init[sub].rowPitch : si.rowBytes;
                for (uint32_t r = 0; r < si.rows; r++)
                    std::memcpy(&t.cpu[sub][size_t(r) * si.rowBytes], static_cast<const uint8_t*>(init[sub].data) + size_t(r) * pitch, si.rowBytes);
            }
        }
        return add(textures_, std::move(t));
    }

    // Update a texture subresource (or a texel box of it) from CPU memory.
    bool texUpdate3D(Texture2D& t, uint32_t mip, const Box* box, const void* data, uint32_t rowPitch, uint32_t depthPitch) {
        const SubInfo si = subInfo(t, mip);
        const uint32_t x = box ? box->left : 0, y = box ? box->top : 0, z = box ? box->front : 0;
        const uint32_t w = box ? box->right - box->left : si.w, h = box ? box->bottom - box->top : si.h;
        const uint32_t d = box ? box->back - box->front : si.d;
        if (x + w > si.w || y + h > si.h || z + d > si.d) { log("texture update: box outside the 3D subresource"); return false; }
        if (IsBlockCompressed(t.fmt)) {
            if (x != 0 || y != 0 || w != si.w || h != si.h) { log("texture update: partial updates of BCn textures are not supported"); return false; }
            const uint32_t brow = rowPitch ? rowPitch : si.rowBytes;
            const uint32_t bslice = depthPitch ? depthPitch : brow * si.rows;
            if (t.staging) {
                copyCpuBlocks3D(static_cast<const uint8_t*>(data), brow, bslice, t.cpu[mip].data(), si.rowBytes, uint32_t(si.sliceBytes),
                                z, si.rows, d, si.rowBytes);
                return true;
            }
            DtFormat df;
            if (!dxgiToDt(t.fmt, df) || !ensureTranscoder()) return false;
            while (gl.GetError() != GL_NO_ERROR) {}
            return transcodeVolume(t, df, mip, z, d, data, brow, bslice);
        }
        const uint32_t row = rowPitch ? rowPitch : w * t.fi->bytes;
        const uint32_t slice = depthPitch ? depthPitch : row * h;
        if (t.staging) {
            copyCpuBox3D(static_cast<const uint8_t*>(data), row, slice, t.cpu[mip].data(), si.rowBytes, uint32_t(si.sliceBytes),
                         x, y, z, 0, 0, 0, w, h, d, t.fi->bytes);
            return true;
        }
        while (gl.GetError() != GL_NO_ERROR) {}
        uploadRegion3D(t, mip, x, y, z, w, h, d, data, row, slice);
        return gl.GetError() == GL_NO_ERROR;
    }
    // Repacks to a tight buffer (also swaps R/B for BGRA formats), then one glTexSubImage3D.
    void uploadRegion3D(const Texture2D& t, uint32_t level, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t d,
                        const void* data, uint32_t rowPitch, uint32_t depthPitch) {
        const FormatInfo& fi = *t.fi;
        const uint32_t rowBytes = w * fi.bytes;
        const uint32_t row = rowPitch ? rowPitch : rowBytes;
        const uint32_t slice = depthPitch ? depthPitch : row * h;
        const uint8_t* src = static_cast<const uint8_t*>(data);
        std::vector<uint8_t> tmp(size_t(rowBytes) * h * d);
        const bool swap = (fi.flags & FF_SWAP_RB) != 0;
        for (uint32_t k = 0; k < d; k++)
            for (uint32_t r = 0; r < h; r++) {
                uint8_t* o = &tmp[(size_t(k) * h + r) * rowBytes];
                std::memcpy(o, src + size_t(k) * slice + size_t(r) * row, rowBytes);
                if (swap) for (uint32_t c = 0; c < w; c++) std::swap(o[c * 4], o[c * 4 + 2]);
            }
        gl.BindTexture(GL_TEXTURE_3D, t.gl);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        gl.PixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
        gl.TexSubImage3D(GL_TEXTURE_3D, GLint(level), GLint(x), GLint(y), GLint(z), w, h, d, fi.uploadFmt, fi.uploadType, tmp.data());
    }
    static void copyCpuBox3D(const uint8_t* src, uint32_t srcRow, uint32_t srcSlice, uint8_t* dst, uint32_t dstRow, uint32_t dstSlice,
                             uint32_t dx, uint32_t dy, uint32_t dz, uint32_t sx, uint32_t sy, uint32_t sz,
                             uint32_t w, uint32_t h, uint32_t d, uint32_t bpt) {
        for (uint32_t k = 0; k < d; k++)
            for (uint32_t r = 0; r < h; r++)
                std::memcpy(dst + size_t(dz + k) * dstSlice + size_t(dy + r) * dstRow + size_t(dx) * bpt,
                            src + size_t(sz + k) * srcSlice + size_t(sy + r) * srcRow + size_t(sx) * bpt, size_t(w) * bpt);
    }

    bool texUpdate(Texture2D& t, uint32_t sub, const Box* box, const void* data, uint32_t rowPitch, uint32_t depthPitch = 0) {
        if (t.is3d) return texUpdate3D(t, sub, box, data, rowPitch, depthPitch);
        Box line;
        if (t.is1d) {                      // only left/right matter; the source pitch is ignored
            rowPitch = 0;
            if (box) { line.left = box->left; line.right = box->right; line.bottom = 1; box = &line; }
        }
        const uint32_t mip = subMip(t, sub), layer = subLayer(t, sub);
        const SubInfo si = subInfo(t, mip);
        const bool bc = IsBlockCompressed(t.fmt);
        const uint32_t x = box ? box->left : 0, y = box ? box->top : 0;
        const uint32_t w = box ? box->right - box->left : si.w, h = box ? box->bottom - box->top : si.h;
        if (x + w > si.w || y + h > si.h) { log("texture update: box outside the subresource"); return false; }
        if (bc && (w != si.w || h != si.h)) { log("texture update: partial updates of BCn textures are not supported"); return false; }
        const uint32_t srcPitch = rowPitch ? rowPitch : (bc ? si.rowBytes : w * t.fi->bytes);
        const uint8_t* src = static_cast<const uint8_t*>(data);

        if (t.staging) {
            if (bc) { for (uint32_t r = 0; r < si.rows; r++) std::memcpy(&t.cpu[sub][size_t(r) * si.rowBytes], src + size_t(r) * srcPitch, si.rowBytes); }
            else copyCpuRegion(src, srcPitch, 0, 0, t.cpu[sub].data(), si.rowBytes, x, y, w, h, t.fi->bytes);
            return true;
        }
        if (bc) {
            DtFormat df;
            if (!dxgiToDt(t.fmt, df) || !ensureTranscoder()) return false;
            SubresourceData sd;
            sd.data = data; sd.rowPitch = srcPitch;
            return transcodeMip(t, df, mip, layer, sd);
        }
        if (t.fi->flags & FF_DEPTH) { log("texture update: depth formats cannot be updated from the CPU"); return false; }
        while (gl.GetError() != GL_NO_ERROR) {}
        uploadRegion(t, mip, layer, x, y, w, h, data, srcPitch);
        return gl.GetError() == GL_NO_ERROR;
    }

    // GPU -> CPU for one mip, tightly packed, in D3D memory order. Supports 1/2/4-channel 8-bit UNORM-like
    // formats and 32-bit float formats that are colour-renderable (not sRGB, not BCn, not depth).
    bool readbackMip(const Texture2D& t, uint32_t sub, std::vector<uint8_t>& out) {
        const FormatInfo& fi = *t.fi;
        const uint32_t mip = subMip(t, sub), layer = subLayer(t, sub);
        if (t.staging || t.samples > 1 || IsBlockCompressed(t.fmt) || (fi.flags & (FF_DEPTH | FF_SRGB)) || !(fi.flags & FF_RENDER)) return false;
        const int comps = fi.uploadFmt == GL_RGBA ? 4 : fi.uploadFmt == GL_RG ? 2 : fi.uploadFmt == GL_RED ? 1 : 0;
        const bool isByte = fi.uploadType == GL_UNSIGNED_BYTE, isFloat = fi.uploadType == GL_FLOAT;
        if (!comps || (!isByte && !isFloat)) return false;

        const SubInfo si = subInfo(t, mip);
        const size_t texels = size_t(si.w) * si.h;
        out.assign(si.size, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, scratchFbo_);
        const GLenum att = GL_COLOR_ATTACHMENT0;
        gl.DrawBuffers(1, &att);
        gl.Finish();
        for (uint32_t z = 0; z < si.d; z++) {                           // 3D: one read per W slice
            attachTex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, mip, t.is3d ? z : layer);
            uint8_t* dstSlice = out.data() + size_t(z) * si.sliceBytes;
            if (isByte) {
                std::vector<uint8_t> tmp(texels * 4);
                gl.ReadPixels(0, 0, si.w, si.h, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
                for (size_t i = 0; i < texels; i++)
                    for (int c = 0; c < comps; c++) dstSlice[i * comps + c] = tmp[i * 4 + c];
                if (comps == 4 && (fi.flags & FF_SWAP_RB))
                    for (size_t i = 0; i < texels; i++) std::swap(dstSlice[i * 4], dstSlice[i * 4 + 2]);
            } else {
                std::vector<float> tmp(texels * 4);
                gl.ReadPixels(0, 0, si.w, si.h, GL_RGBA, GL_FLOAT, tmp.data());
                float* o = reinterpret_cast<float*>(dstSlice);
                for (size_t i = 0; i < texels; i++)
                    for (int c = 0; c < comps; c++) o[i * comps + c] = tmp[i * 4 + c];
            }
        }
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        rtDirty_ = true;
        return gl.GetError() == GL_NO_ERROR;
    }

    // ---- BCn -> ASTC 4x4 ---------------------------------------------------------------------
    bool ensureTranscoder() {
        if (toAstc_) return true;
        codec_ = std::make_unique<DesktopTexCodec>();
        if (!codec_->init(GlesCtx::getProc)) { log("BCn transcoder: GL function loading failed"); codec_.reset(); return false; }
        toAstc_ = std::make_unique<DesktopToAstc>(*codec_);
        snorm_ = std::make_unique<BcSnormTranscoder>(*codec_);
        return true;
    }

    // One mip level: CPU blocks -> SSBO -> (BCn decode + ASTC encode, compute) -> PBO -> CompressedTexSubImage2D.
    bool transcodeMip(const Texture2D& t, DtFormat df, uint32_t level, uint32_t layer, const SubresourceData& sd) {
        const int mw = int((t.w >> level) ? (t.w >> level) : 1), mh = int((t.h >> level) ? (t.h >> level) : 1);
        const size_t need = DesktopTexCodec::compressedSize(df, mw, mh);
        const uint32_t rowBytes = uint32_t((mw + 3) / 4) * uint32_t(dtBlockBytes(df));
        const uint32_t blockRows = uint32_t((mh + 3) / 4);
        const uint8_t* src = static_cast<const uint8_t*>(sd.data);
        std::vector<uint8_t> tmp;
        if (sd.rowPitch && sd.rowPitch != rowBytes) {          // padded rows: repack tightly
            tmp.resize(need);
            for (uint32_t r = 0; r < blockRows; r++) std::memcpy(&tmp[size_t(r) * rowBytes], src + size_t(r) * sd.rowPitch, rowBytes);
            src = tmp.data();
        }
        GLuint in = codec_->createCompressedBuffer(df, mw, mh);
        gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, in);
        gl.BufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(need), src, GL_DYNAMIC_COPY);
        gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        const bool sn = (t.fi->flags & FF_BC_SNORM) != 0;           // BC4/BC5_SNORM: int8 texels for R8_SNORM / RG8_SNORM
        const int snCh = df == DT_BC5 ? 2 : 1;
        GLuint out = sn ? snorm_->createBuffer(mw, mh, snCh) : toAstc_->createAstcBuffer(mw, mh);

        bool ok = sn ? snorm_->transcode(snCh, in, mw, mh, out) : toAstc_->transcode(df, in, mw, mh, out);
        if (ok) {
            while (gl.GetError() != GL_NO_ERROR) {}
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, out);
            gl.BindTexture(t.target, t.gl);
            if (sn) {
                // rows are padded to 4 bytes; the context keeps GL_UNPACK_ALIGNMENT 1, so describe the pitch in texels
                const GLenum upFmt = snCh == 2 ? GL_RG : GL_RED;
                gl.PixelStorei(GL_UNPACK_ROW_LENGTH, GLint(BcSnormTranscoder::rowLengthTexels(mw, snCh)));
                if (t.target == GL_TEXTURE_2D_ARRAY || t.target == GL_TEXTURE_3D)
                    gl.TexSubImage3D(t.target, GLint(level), 0, 0, GLint(layer), mw, mh, 1, upFmt, GL_BYTE, nullptr);
                else
                    gl.TexSubImage2D(t.target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : GL_TEXTURE_2D,
                                     GLint(level), 0, 0, mw, mh, upFmt, GL_BYTE, nullptr);
                gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            } else if (t.target == GL_TEXTURE_2D_ARRAY || t.target == GL_TEXTURE_3D)       // 3D: `layer` is the W slice (ASTC sliced 3D)
                gl.CompressedTexSubImage3D(t.target, GLint(level), 0, 0, GLint(layer), mw, mh, 1, t.fi->internalFmt,
                                           GLsizei(DesktopToAstc::astcSize(mw, mh)), nullptr);
            else
                gl.CompressedTexSubImage2D(t.target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : GL_TEXTURE_2D,
                                           GLint(level), 0, 0, mw, mh, t.fi->internalFmt,
                                           GLsizei(DesktopToAstc::astcSize(mw, mh)), nullptr);
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            ok = gl.GetError() == GL_NO_ERROR;
        }
        gl.DeleteBuffers(1, &out);
        gl.DeleteBuffers(1, &in);
        usedProgram_ = 0;                                       // the transcoder switched the current program
        return ok;
    }

    // BC4/BC5 are transcoded to ASTC luminance (CEM 0) / luminance+alpha (CEM 4): restore the D3D channel layout.
    // The texture must be bound to `target` on the active unit.
    void applyBcSwizzle(GLenum target, const FormatInfo* fi) {
#if DT_ASTC_BC45_LA
        if (fi->flags & FF_SWZ_R) {          // sampled as (L, L, L, 1) -> D3D (r, 0, 0, 1)
            gl.TexParameteri(target, GL_TEXTURE_SWIZZLE_G, GL_ZERO);
            gl.TexParameteri(target, GL_TEXTURE_SWIZZLE_B, GL_ZERO);
            gl.TexParameteri(target, GL_TEXTURE_SWIZZLE_A, GL_ONE);
        } else if (fi->flags & FF_SWZ_RG) {  // sampled as (L, L, L, A) -> D3D (r, g, 0, 1)
            gl.TexParameteri(target, GL_TEXTURE_SWIZZLE_G, GL_ALPHA);
            gl.TexParameteri(target, GL_TEXTURE_SWIZZLE_B, GL_ZERO);
            gl.TexParameteri(target, GL_TEXTURE_SWIZZLE_A, GL_ONE);
        }
#else
        (void)target; (void)fi;
#endif
    }

    // Texture3D with a BCn format: one 2D transcode per W slice. data/pitches as in D3D10 (0 = tight).
    bool transcodeVolume(const Texture2D& t, DtFormat df, uint32_t level, uint32_t z0, uint32_t d,
                         const void* data, uint32_t rowPitch, uint32_t depthPitch) {
        const SubInfo si = subInfo(t, level);
        const uint32_t row = rowPitch ? rowPitch : si.rowBytes;
        const uint32_t slice = depthPitch ? depthPitch : row * si.rows;
        for (uint32_t k = 0; k < d; k++) {
            SubresourceData sd;
            sd.data = static_cast<const uint8_t*>(data) + size_t(k) * slice;
            sd.rowPitch = row;
            if (!transcodeMip(t, df, level, z0 + k, sd)) return false;     // `layer` = W slice for a 3D target
        }
        return true;
    }
    // Block rows (not texels) of d slices, for BCn staging copies.
    static void copyCpuBlocks3D(const uint8_t* src, uint32_t srcRow, uint32_t srcSlice, uint8_t* dst, uint32_t dstRow, uint32_t dstSlice,
                                uint32_t dz, uint32_t rows, uint32_t d, uint32_t rowBytes) {
        for (uint32_t k = 0; k < d; k++)
            for (uint32_t r = 0; r < rows; r++)
                std::memcpy(dst + size_t(dz + k) * dstSlice + size_t(r) * dstRow, src + size_t(k) * srcSlice + size_t(r) * srcRow, rowBytes);
    }

    Handle createBcTexture(const Texture2DDesc& d, const FormatInfo* fi, const SubresourceData* init) {
        DtFormat df;
        if (!dxgiToDt(d.format, df)) { log("CreateTexture2D: %s has no BCn transcoder mapping", fi->name); return 0; }
        if (!d.arraySize || !d.width || !d.height) return 0;
        if (init && !ensureTranscoder()) return 0;

        Texture2D t;
        t.w = d.width; t.h = d.height; t.fmt = d.format; t.fi = fi; t.bindFlags = d.bindFlags;
        t.mips = d.mipLevels ? d.mipLevels : fullMipCount(d.width, d.height);
        t.layers = d.arraySize;
        t.target = d.cube ? GL_TEXTURE_CUBE_MAP : (d.arraySize > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D);
        gl.GenTextures(1, &t.gl);
        gl.BindTexture(t.target, t.gl);
        while (gl.GetError() != GL_NO_ERROR) {}
        if (t.target == GL_TEXTURE_2D_ARRAY) gl.TexStorage3D(GL_TEXTURE_2D_ARRAY, t.mips, fi->internalFmt, d.width, d.height, t.layers);   // immutable ASTC 4x4 storage
        else                                 gl.TexStorage2D(t.target, t.mips, fi->internalFmt, d.width, d.height);
        if (gl.GetError() != GL_NO_ERROR) { log("CreateTexture2D: driver refused ASTC storage for %s", fi->name); gl.DeleteTextures(1, &t.gl); return 0; }
        applyBcSwizzle(t.target, fi);
        if (init)
            for (uint32_t sub = 0; sub < subCount(t); sub++)
                if (init[sub].data && !transcodeMip(t, df, subMip(t, sub), subLayer(t, sub), init[sub])) {
                    log("CreateTexture2D: transcode of %s subresource %u failed", fi->name, sub);
                    gl.DeleteTextures(1, &t.gl);
                    return 0;
                }
        return add(textures_, std::move(t));
    }

    Handle createShader(const void* dxbc, size_t size, XlatStage stage) {
        std::vector<uint8_t> bytes(static_cast<const uint8_t*>(dxbc), static_cast<const uint8_t*>(dxbc) + size);
        Shader s;
        if (!xlatCreateShader(bytes, stage, s.xs)) return 0;
        return add(shaders_, std::move(s));
    }

    GLuint makeGlSampler(const SamplerDesc& d) {
        GLuint s = 0;
        gl.GenSamplers(1, &s);
        const bool aniso = (d.filter & 0x7F) == 0x55;
        const bool minL = (d.filter >> 4) & 1, magL = (d.filter >> 2) & 1, mipL = d.filter & 1;
        GLint minF = minL ? (mipL ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST)
                          : (mipL ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
        GLint magF = magL ? GL_LINEAR : GL_NEAREST;
        if (aniso) { minF = GL_LINEAR_MIPMAP_LINEAR; magF = GL_LINEAR; }
        gl.SamplerParameteri(s, GL_TEXTURE_MIN_FILTER, minF);
        gl.SamplerParameteri(s, GL_TEXTURE_MAG_FILTER, magF);
        if (aniso) gl.SamplerParameterf(s, 0x84FE /*GL_TEXTURE_MAX_ANISOTROPY_EXT*/, float(d.maxAnisotropy));
        gl.SamplerParameteri(s, GL_TEXTURE_WRAP_S, glAddress(d.u));
        gl.SamplerParameteri(s, GL_TEXTURE_WRAP_T, glAddress(d.v));
        gl.SamplerParameteri(s, GL_TEXTURE_WRAP_R, glAddress(d.w));
        gl.SamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR, d.border);
        gl.SamplerParameterf(s, GL_TEXTURE_MIN_LOD, d.minLod < -1000.f ? -1000.f : d.minLod);
        gl.SamplerParameterf(s, GL_TEXTURE_MAX_LOD, d.maxLod > 1000.f ? 1000.f : d.maxLod);
        if (d.filter & 0x80) {
            gl.SamplerParameteri(s, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            gl.SamplerParameteri(s, GL_TEXTURE_COMPARE_FUNC, GL_NEVER + GLint(d.compareFunc ? d.compareFunc - 1 : 7));
        }
        return s;
    }

    // Uploads a w x h region (texels) of an uncompressed format; swaps R/B for BGRA formats.
    void uploadRegion(const Texture2D& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      const void* data, uint32_t rowPitch) {
        const FormatInfo& fi = *t.fi;
        const uint32_t rowBytes = w * fi.bytes;
        const uint32_t pitch = rowPitch ? rowPitch : rowBytes;
        const uint8_t* src = static_cast<const uint8_t*>(data);
        std::vector<uint8_t> tmp;
        uint32_t srcPitch = pitch;
        const bool swap = (fi.flags & FF_SWAP_RB) != 0;
        if (swap || (pitch % fi.bytes) != 0) {         // repack: swap R/B and/or make rows texel-aligned
            tmp.resize(size_t(rowBytes) * h);
            for (uint32_t r = 0; r < h; r++) {
                std::memcpy(&tmp[size_t(r) * rowBytes], src + size_t(r) * pitch, rowBytes);
                if (swap)
                    for (uint32_t c = 0; c < w; c++) std::swap(tmp[size_t(r) * rowBytes + c * 4], tmp[size_t(r) * rowBytes + c * 4 + 2]);
            }
            src = tmp.data();
            srcPitch = rowBytes;
        }
        gl.BindTexture(t.target, t.gl);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcPitch / fi.bytes);
        if (t.target == GL_TEXTURE_2D_ARRAY) gl.TexSubImage3D(GL_TEXTURE_2D_ARRAY, GLint(level), GLint(x), GLint(y), GLint(layer), w, h, 1, fi.uploadFmt, fi.uploadType, src);
        else gl.TexSubImage2D(t.target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : GL_TEXTURE_2D,
                              GLint(level), GLint(x), GLint(y), w, h, fi.uploadFmt, fi.uploadType, src);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }

    void uploadMip(const Texture2D& t, uint32_t sub, const SubresourceData& sd) {
        const uint32_t level = subMip(t, sub), layer = subLayer(t, sub);
        const uint32_t mw = (t.w >> level) ? (t.w >> level) : 1, mh = (t.h >> level) ? (t.h >> level) : 1;
        uploadRegion(t, level, layer, 0, 0, mw, mh, sd.data, sd.rowPitch);
    }

    void setCbs(XlatStage st, StageState& ss, uint32_t start, uint32_t n, const Handle* b) {
        for (uint32_t i = 0; i < n && start + i < 14; i++) {
            ss.cb[start + i] = b[i];
            Buffer* buf = find(buffers_, b[i]);
            const GLuint binding = kUboBase[int(st)] + start + i;
            if (buf) gl.BindBufferRange(GL_UNIFORM_BUFFER, binding, buf->gl, 0, buf->size);
            else     gl.BindBufferBase(GL_UNIFORM_BUFFER, binding, 0);
        }
    }

    GLenum glTopology() const {
        switch (topo_) {
        case TOPO_POINTLIST: return GL_POINTS;
        case TOPO_LINELIST: return GL_LINES;
        case TOPO_LINESTRIP: return GL_LINE_STRIP;
        case TOPO_TRIANGLESTRIP: return GL_TRIANGLE_STRIP;
        case TOPO_LINELIST_ADJ: return GL_LINES_ADJACENCY;
        case TOPO_LINESTRIP_ADJ: return GL_LINE_STRIP_ADJACENCY;
        case TOPO_TRIANGLELIST_ADJ: return GL_TRIANGLES_ADJACENCY;
        case TOPO_TRIANGLESTRIP_ADJ: return GL_TRIANGLE_STRIP_ADJACENCY;
        default: return GL_TRIANGLES;
        }
    }

    Program* getProgram() {
        Shader* vs = find(shaders_, vs_.shader);
        Shader* ps = find(shaders_, ps_.shader);
        if (!vs || !ps) { log("draw: vertex or pixel shader not set"); return nullptr; }
        Shader* gs = gs_.shader ? find(shaders_, gs_.shader) : nullptr;
        if (gs_.shader && !gs) { log("draw: invalid geometry shader"); return nullptr; }
        // dual-source blend on RT0 => this VS/PS pair needs a variant that blends inside the pixel shader
        XlatBlendEmu emu;
        uint64_t emuKey = 0;
        {
            BlendDesc bd;
            if (BlendDesc* b = find(blends_, blend_)) bd = *b;
            const RTBlendDesc& r = bd.rt[0];
            if (usesDualSource(r)) {
                emu.enable = true;
                emu.src = r.src; emu.dst = r.dst; emu.op = r.op;
                emu.srcAlpha = r.srcAlpha; emu.dstAlpha = r.dstAlpha; emu.opAlpha = r.opAlpha;
                emuKey = (1ull << 40) | uint64_t(r.src) | (uint64_t(r.dst) << 5) | (uint64_t(r.op) << 10) |
                         (uint64_t(r.srcAlpha) << 15) | (uint64_t(r.dstAlpha) << 20) | (uint64_t(r.opAlpha) << 25);
            }
        }
        // emulated norm16 SRVs (isampler2D / usampler2D + manual filtering): the program depends on the bound formats
        XlatSnormEmu snormEmu;
        std::string snormKey;
        if (haveNorm16Emu_) {
            const StageState* stages[3] = { &vs_, &gs_, &ps_ };
            for (int st = 0; st < 3; st++) {
                if (st == 1 && !gs) continue;
                for (unsigned slot = 0; slot < 128; slot++) {
                    if (!stages[st]->srv[slot]) continue;
                    View* sv = find(views_, stages[st]->srv[slot]);
                    Texture2D* stex = sv ? find(textures_, sv->tex) : nullptr;
                    if (!stex || !stex->fi || stex->fi->path != FmtPath::Emulated || stex->target != GL_TEXTURE_2D) continue;
                    const GLenum f = stex->fi->internalFmt;
                    const bool sgn = f == GL_R16I || f == GL_RG16I || f == GL_RGBA16I;
                    const bool uns = f == GL_R16UI || f == GL_RG16UI || f == GL_RGBA16UI;
                    if (!sgn && !uns) continue;                       // other integer-backed formats: not norm16
                    XlatSnormSlot ns;
                    ns.texSlot = slot;
                    ns.channels = stex->fi->bytes / 2;
                    ns.isSigned = sgn;
                    snormEmu.stage[st].push_back(ns);
                    snormKey += char('0' + st);
                    snormKey += std::to_string(slot) + (sgn ? "s" : "u") + std::to_string(ns.channels) + ";";
                }
            }
        }
        const auto key = std::make_tuple(vs_.shader, gs ? gs_.shader : Handle(0), ps_.shader, emuKey, snormKey);
        auto it = programs_.find(key);
        if (it != programs_.end()) return it->second.get();

        auto prog = std::make_unique<Program>();
        if (!xlatLinkStages(vs->xs, gs ? &gs->xs : nullptr, ps->xs, XlatOptions(), prog->src, emu.enable ? &emu : nullptr,
                            snormEmu.any() ? &snormEmu : nullptr)) { log("draw: shader translation failed"); return nullptr; }
        for (const std::string& w : prog->src.warnings) log("link warning: %s", w.c_str());
        GLuint v = compile(GL_VERTEX_SHADER, prog->src.vsEssl);
        GLuint g = prog->src.hasGs ? compile(GL_GEOMETRY_SHADER, prog->src.gsEssl) : 0;
        GLuint f = compile(GL_FRAGMENT_SHADER, prog->src.psEssl);
        if (!v || !f || (prog->src.hasGs && !g)) {
            if (v) gl.DeleteShader(v);
            if (g) gl.DeleteShader(g);
            if (f) gl.DeleteShader(f);
            return nullptr;
        }
        prog->gl = gl.CreateProgram();
        gl.AttachShader(prog->gl, v);
        if (g) gl.AttachShader(prog->gl, g);
        gl.AttachShader(prog->gl, f);
        gl.LinkProgram(prog->gl);
        gl.DeleteShader(v);
        if (g) gl.DeleteShader(g);
        gl.DeleteShader(f);
        GLint ok = 0;
        gl.GetProgramiv(prog->gl, GL_LINK_STATUS, &ok);
        if (!ok) {
            char logbuf[2048] = {};
            gl.GetProgramInfoLog(prog->gl, sizeof(logbuf) - 1, nullptr, logbuf);
            log("program link failed: %s", logbuf);
            return nullptr;
        }
        prog->blendFactorLoc = prog->src.usesBlendFactor ? gl.GetUniformLocation(prog->gl, "d3d_blend_factor") : -1;
        Program* p = prog.get();
        programs_[key] = std::move(prog);
        return p;
    }

    GLuint compile(GLenum type, const std::string& src) {
        GLuint s = gl.CreateShader(type);
        const char* p = src.c_str();
        gl.ShaderSource(s, 1, &p, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char logbuf[2048] = {};
            gl.GetShaderInfoLog(s, sizeof(logbuf) - 1, nullptr, logbuf);
            log("%s shader compile failed: %s", type == GL_VERTEX_SHADER ? "vertex" : type == GL_GEOMETRY_SHADER ? "geometry" : "fragment", logbuf);
            gl.DeleteShader(s);
            return 0;
        }
        return s;
    }

    void applyRenderTargets() {
        if (!rtDirty_) return;
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo_);
        GLenum bufs[4];
        for (int i = 0; i < 4; i++) {
            View* v = find(views_, rtv_[i]);
            Texture2D* t = v ? find(textures_, v->tex) : nullptr;
            if (t) attachView(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, *t, *v);
            else   gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, 0, 0);
            bufs[i] = t ? GL_COLOR_ATTACHMENT0 + i : GL_NONE;
        }
        gl.DrawBuffers(4, bufs);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        View* dv = find(views_, dsv_);
        Texture2D* dt = dv ? find(textures_, dv->tex) : nullptr;
        if (dt) {
            const bool st = dt->fi->internalFmt == GL_DEPTH24_STENCIL8 || dt->fi->internalFmt == GL_DEPTH32F_STENCIL8;
            attachView(GL_FRAMEBUFFER, st ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, *dt, *dv);
        }
        rtDirty_ = false;
    }

    // D3D10: on a single-sample target the sample mask acts on the whole pixel (bit 0; from the D3D10 docs, not
    // re-checked here). GL_SAMPLE_MASK has no effect on a single-sample framebuffer on Mali-G52 (measured with
    // test_core_samplemask), so a draw whose bit 0 is clear is skipped instead. MSAA targets use GL_SAMPLE_MASK.
    bool singleSampleMaskedOut() {
        if (sampleMask_ & 1u) return false;
        for (int i = 0; i < 4; i++) {
            View* v = find(views_, rtv_[i]);
            Texture2D* t = v ? find(textures_, v->tex) : nullptr;
            if (t) return t->samples <= 1;
        }
        View* dv = find(views_, dsv_);
        Texture2D* dt = dv ? find(textures_, dv->tex) : nullptr;
        return dt && dt->samples <= 1;
    }

    void applyInputLayout() {
        if (!layoutDirty_) return;
        for (GLuint i = 0; i < 16; i++) gl.DisableVertexAttribArray(i);
        Layout* l = find(layouts_, layout_);
        Shader* vs = find(shaders_, vs_.shader);
        if (l && vs) {
            for (const Layout::Elem& e : l->elems) {
                const int loc = xlatFindInputReg(vs->xs, e.name.c_str(), e.index);
                if (loc < 0 || loc >= 16) continue;     // element not consumed by this VS
                gl.EnableVertexAttribArray(loc);
                if (e.intg) gl.VertexAttribIFormat(loc, e.size, e.type, e.offset);
                else        gl.VertexAttribFormat(loc, e.size, e.type, e.norm ? GL_TRUE : GL_FALSE, e.offset);
                gl.VertexAttribBinding(loc, e.slot);
                gl.VertexBindingDivisor(e.slot, e.perInstance ? (e.rate ? e.rate : 1) : 0);
            }
        }
        layoutDirty_ = false;
    }

    void applyVertexBuffers() {
        if (!vbDirty_) return;
        for (GLuint i = 0; i < 16; i++) {
            Buffer* b = find(buffers_, vb_[i].buf);
            gl.BindVertexBuffer(i, b ? b->gl : 0, vb_[i].offset, vb_[i].stride);
        }
        vbDirty_ = false;
    }

    // Point-sampled copy of a sampler (keeps the comparison bit): used for formats GLES cannot filter.
    GLuint pointVariant(Sampler& s) {
        if (!s.glPoint) {
            SamplerDesc pd = s.desc;
            pd.filter = s.desc.filter & 0x80;
            s.glPoint = makeGlSampler(pd);
        }
        return s.glPoint;
    }

    // 1D textures have no V axis: a Border V mode must not blend the border colour into the single row.
    GLuint variant1d(Sampler& s, bool point) {
        GLuint& out = s.gl1d[point];
        if (!out) {
            SamplerDesc d = s.desc;
            d.v = AddressMode::Clamp;
            if (point) d.filter &= 0x80;
            out = makeGlSampler(d);
        }
        return out;
    }

    // Texture + sampler per unit. On GLES a texture whose format is not texture-filterable (depth, 32-bit float,
    // integer-backed emulated formats) is INCOMPLETE - and samples as zero - unless its min/mag filters are NEAREST,
    // so those get a point sampler. Depth + comparison sampler stays filterable (hardware PCF). Load() has no
    // sampler in D3D: it gets the point sampler too, which is what keeps the texture complete.
    void bindStageTextures(GLuint program, const std::vector<XlatCombo>& combos, const StageState& ss) {
        for (const XlatCombo& c : combos) {
            GLuint tex = nullTex_;
            Texture2D* t = nullptr;
            View* v = nullptr;
            if (c.texSlot < 128) {
                v = find(views_, ss.srv[c.texSlot]);
                t = v ? find(textures_, v->tex) : nullptr;
                if (t) tex = t->gl;
            }
            gl.ActiveTexture(GL_TEXTURE0 + c.unit);
            gl.BindTexture(t ? t->target : GL_TEXTURE_2D, tex);
            if (t && !t->staging && t->samples == 1) {                       // SRV mip range (MostDetailedMip / MipLevels)
                const uint32_t cnt = v->mipCount ? v->mipCount : t->mips - v->mip;
                setMipRange(*t, v->mip, v->mip + cnt - 1);
            }
            GLuint smp = pointSampler_;
            if (c.samplerSlot != kNoSampler) {
                Sampler* s = c.samplerSlot < 16 ? find(samplers_, ss.smp[c.samplerSlot]) : nullptr;
                const bool compares = s && (s->desc.filter & 0x80);
                const bool filterable = !t || ((t->fi->flags & FF_DEPTH) ? compares : (t->fi->flags & FF_FILTER) != 0);
                if (!s) smp = filterable ? defaultSampler_ : pointSampler_;
                else if (t && t->is1d && s->desc.v == AddressMode::Border) smp = variant1d(*s, !filterable);
                else    smp = filterable ? s->gl : pointVariant(*s);
            }
            gl.BindSampler(c.unit, smp);
            if (!c.mipsUniform.empty()) {                                     // resinfo mip count (0 = no SRV)
                if (c.mipsLoc == -2) c.mipsLoc = gl.GetUniformLocation(program, c.mipsUniform.c_str());
                uint32_t levels = 0;
                if (t) levels = t->samples > 1 ? 1 : (v->mipCount ? v->mipCount : t->mips - v->mip);
                if (c.mipsLoc >= 0) gl.Uniform1i(c.mipsLoc, GLint(levels));
            }
        }
    }

    // Bit depth of the bound DSV for decal_bias_init() (D32F -> 24: float32 mantissa; no DSV -> 24).
    int boundDepthBits() {
        View* dv = find(views_, dsv_);
        Texture2D* dt = dv ? find(textures_, dv->tex) : nullptr;
        if (dt && dt->fi && dt->fi->internalFmt == GL_DEPTH_COMPONENT16) return 16;
        return 24;
    }

    // Rasterizer / depth-stencil / blend -> GL. D3D defaults are used while no state object is bound.
    // Winding: the VS output is Y-flipped (see XlatOptions::flipY), which mirrors the triangle in window space,
    // so D3D "front = clockwise" (FrontCounterClockwise = FALSE) becomes GL_CCW.
    void applyPipelineState() {
        if (!pipeDirty_) return;
        RasterizerDesc rd;      if (RasterizerDesc* p = find(rasters_, raster_)) rd = *p;
        DepthStencilDesc dd;    if (DepthStencilDesc* p = find(depths_, depth_)) dd = *p;
        BlendDesc bd;           if (BlendDesc* p = find(blends_, blend_)) bd = *p;

        // rasterizer
        if (rd.cull == CullMode::None) gl.Disable(GL_CULL_FACE);
        else { gl.Enable(GL_CULL_FACE); gl.CullFace(rd.cull == CullMode::Front ? GL_FRONT : GL_BACK); }
        gl.FrontFace(rd.frontCCW ? GL_CW : GL_CCW);
        float rangeMin = vp_.minDepth, rangeMax = vp_.maxDepth;
        if (rd.depthBias != 0 || rd.slopeScaledDepthBias != 0.f) {
            gl.Enable(GL_POLYGON_OFFSET_FILL);
            gl.PolygonOffset(rd.slopeScaledDepthBias, float(rd.depthBias));
            if (rd.depthBiasClamp != 0.f && depthBiasClampUlps_ > 0) {   // DepthBiasClamp approximation (not a true clamp)
                DecalBias b;
                decal_bias_init(&b, boundDepthBits(), rd.slopeScaledDepthBias, float(rd.depthBias), depthBiasClampUlps_);
                rangeMax = rangeMin + (rangeMax - rangeMin) * b.rangeFar;
            }
        } else gl.Disable(GL_POLYGON_OFFSET_FILL);
        gl.DepthRangef(rangeMin, rangeMax);
        if (rd.scissorEnable) {
            gl.Enable(GL_SCISSOR_TEST);
            const int w = scissor_.right > scissor_.left ? scissor_.right - scissor_.left : 0;
            const int h = scissor_.bottom > scissor_.top ? scissor_.bottom - scissor_.top : 0;
            gl.Scissor(scissor_.left, scissor_.top, w, h);   // rows == D3D rows because of the Y flip
        } else gl.Disable(GL_SCISSOR_TEST);

        // depth / stencil
        if (dd.depthEnable) { gl.Enable(GL_DEPTH_TEST); gl.DepthFunc(glCompare(dd.depthFunc)); }
        else gl.Disable(GL_DEPTH_TEST);
        gl.DepthMask(dd.depthWrite ? GL_TRUE : GL_FALSE);
        if (dd.stencilEnable) {
            gl.Enable(GL_STENCIL_TEST);
            const StencilOpDesc* ops[2] = { &dd.front, &dd.back };
            const GLenum faces[2] = { GL_FRONT, GL_BACK };
            for (int i = 0; i < 2; i++) {
                gl.StencilFuncSeparate(faces[i], glCompare(ops[i]->func), GLint(stencilRef_), dd.stencilReadMask);
                gl.StencilOpSeparate(faces[i], glStencilOp(ops[i]->failOp), glStencilOp(ops[i]->depthFailOp), glStencilOp(ops[i]->passOp));
                gl.StencilMaskSeparate(faces[i], dd.stencilWriteMask);
            }
        } else gl.Disable(GL_STENCIL_TEST);

        // blend (per render target)
        gl.BlendColor(blendFactor_[0], blendFactor_[1], blendFactor_[2], blendFactor_[3]);
        for (GLuint i = 0; i < 4; i++) {
            const RTBlendDesc& b = bd.rt[i];
            const bool emulated = (i == 0) && usesDualSource(b);   // blended inside the pixel shader
            if (b.enable && !emulated) {
                gl.Enablei(GL_BLEND, i);
                gl.BlendFuncSeparatei(i, glBlendFactor(b.src, false), glBlendFactor(b.dst, false),
                                         glBlendFactor(b.srcAlpha, true), glBlendFactor(b.dstAlpha, true));
                gl.BlendEquationSeparatei(i, glBlendOp(b.op), glBlendOp(b.opAlpha));
            } else gl.Disablei(GL_BLEND, i);
            gl.ColorMaski(i, (b.writeMask & 1) ? GL_TRUE : GL_FALSE, (b.writeMask & 2) ? GL_TRUE : GL_FALSE,
                             (b.writeMask & 4) ? GL_TRUE : GL_FALSE, (b.writeMask & 8) ? GL_TRUE : GL_FALSE);
        }
        for (int i = 4; i < 8; i++)
            if (bd.rt[i].enable) log("blend: render target %d is beyond the 4 available on this GPU", i);
        if (bd.alphaToCoverage) gl.Enable(GL_SAMPLE_ALPHA_TO_COVERAGE); else gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        if (sampleMask_ != 0xFFFFFFFFu) { gl.Enable(GL_SAMPLE_MASK); gl.SampleMaski(0, sampleMask_); }
        else gl.Disable(GL_SAMPLE_MASK);
        pipeDirty_ = false;
    }

    bool prepareDraw() {
        Program* p = getProgram();
        if (!p) return false;
        if (p->gl != usedProgram_) { gl.UseProgram(p->gl); usedProgram_ = p->gl; }
        if (p->blendFactorLoc >= 0) gl.Uniform4fv(p->blendFactorLoc, 1, blendFactor_);
        applyPipelineState();
        applyRenderTargets();
        applyInputLayout();
        applyVertexBuffers();
        bindStageTextures(p->gl, p->src.vsCombos, vs_);
        if (p->src.hasGs) bindStageTextures(p->gl, p->src.gsCombos, gs_);
        bindStageTextures(p->gl, p->src.psCombos, ps_);
        return true;
    }

    // ---- query bookkeeping. GL allows one active query per target, D3D10 any number of overlapping ones: a GL
    // query covers a "segment", and every D3D query sums the segments issued while it was active.
    struct Query;                                           // defined below; collect() takes it by reference
    struct Segment { GLuint id = 0; bool ready = false; GLuint value = 0; };
    using SegmentPtr = std::shared_ptr<Segment>;
    SegmentPtr newSegment() {
        SegmentPtr s(new Segment(), [this](Segment* p) { gl.DeleteQueries(1, &p->id); delete p; });
        gl.GenQueries(1, &s->id);
        return s;
    }
    void restartOcclusion() {
        if (occSegment_) { gl.EndQuery(GL_ANY_SAMPLES_PASSED); occSegment_.reset(); }
        if (activeOcc_.empty()) return;
        occSegment_ = newSegment();
        gl.BeginQuery(GL_ANY_SAMPLES_PASSED, occSegment_->id);
        for (Handle h : activeOcc_)
            if (Query* q = find(queries_, h)) { collect(*q, false); q->segments.push_back(occSegment_); }
    }
    bool deactivate(Handle h) {
        Query* q = find(queries_, h);
        if (!q || !q->active) return false;
        q->active = false;
        std::vector<Handle>& v = q->type == QUERY_PIPELINE_STATISTICS ? activeStats_ : activeOcc_;
        v.erase(std::remove(v.begin(), v.end(), h), v.end());
        return true;
    }
    // Folds finished segments into q.acc, oldest first. true = none left.
    bool collect(Query& q, bool wait) {
        size_t n = 0;
        for (; n < q.segments.size(); n++) {
            Segment& s = *q.segments[n];
            if (!s.ready) {
                if (&s == occSegment_.get()) break;                 // still running
                GLuint avail = 0;
                if (!wait) { gl.GetQueryObjectuiv(s.id, GL_QUERY_RESULT_AVAILABLE, &avail); if (!avail) break; }
                gl.GetQueryObjectuiv(s.id, GL_QUERY_RESULT, &s.value);
                s.ready = true;
            }
            q.acc += s.value;
        }
        q.segments.erase(q.segments.begin(), q.segments.begin() + std::ptrdiff_t(n));
        return q.segments.empty();
    }
    bool predicatedOut() {
        Query* q = find(queries_, predQuery_);
        if (!q || !q->issued) return false;
        if (!q->segments.empty()) { gl.Flush(); collect(*q, true); }
        return (q->acc != 0) == predValue_;
    }
    uint64_t primitiveCount(uint64_t n) const {
        switch (topo_) {
        case TOPO_POINTLIST:         return n;
        case TOPO_LINELIST:          return n / 2;
        case TOPO_LINESTRIP:         return n >= 2 ? n - 1 : 0;
        case TOPO_TRIANGLESTRIP:     return n >= 3 ? n - 2 : 0;
        case TOPO_LINELIST_ADJ:      return n / 4;
        case TOPO_LINESTRIP_ADJ:     return n >= 4 ? n - 3 : 0;
        case TOPO_TRIANGLELIST_ADJ:  return n / 6;
        case TOPO_TRIANGLESTRIP_ADJ: return n >= 6 ? (n - 4) / 2 : 0;
        default:                     return n / 3;
        }
    }
    // Every draw goes through here: statistics counters, then the GL call (unless the sample mask kills it).
    template <class F> void submit(uint32_t vertices, uint32_t instances, F&& draw) {
        const bool counting = !activeStats_.empty() && vertices && instances;
        const bool hasGs = gs_.shader != 0;
        if (counting) {
            const uint64_t prims = primitiveCount(vertices) * instances;
            stats_.iaVertices += uint64_t(vertices) * instances;
            stats_.iaPrimitives += prims;
            if (hasGs) stats_.gsInvocations += prims;
            else       stats_.cInvocations += prims;
        }
        if (singleSampleMaskedOut()) return;
        if (!counting || !hasGs) { draw(); return; }
        SegmentPtr s = newSegment();
        gl.BeginQuery(GL_PRIMITIVES_GENERATED, s->id);
        draw();
        gl.EndQuery(GL_PRIMITIVES_GENERATED);
        for (Handle h : activeStats_)
            if (Query* q = find(queries_, h)) { collect(*q, false); q->segments.push_back(s); }
    }

    Handle nextId_ = 1;
    std::unordered_map<Handle, Buffer> buffers_;
    std::unordered_map<Handle, Texture2D> textures_;
    std::unordered_map<Handle, View> views_;
    std::unordered_map<Handle, Sampler> samplers_;
    std::unordered_map<Handle, Shader> shaders_;
    std::unordered_map<Handle, Layout> layouts_;
    std::map<std::tuple<Handle, Handle, Handle, uint64_t, std::string>, std::unique_ptr<Program>> programs_;   // (VS, GS or 0, PS, blend-emulation key, norm16 SRV key)
    bool haveNorm16Emu_ = false;                 // a norm16-emulated texture was created: getProgram() then looks at the bound SRVs
    std::unordered_map<Handle, RasterizerDesc> rasters_;
    std::unordered_map<Handle, DepthStencilDesc> depths_;
    std::unordered_map<Handle, BlendDesc> blends_;
    std::unique_ptr<DesktopTexCodec> codec_;     // created on the first BCn texture; destroyed after toAstc_ and snorm_
    std::unique_ptr<DesktopToAstc> toAstc_;
    std::unique_ptr<BcSnormTranscoder> snorm_;

    struct Query {
        uint32_t type = 0; GLuint id = 0; GLsync sync = nullptr; bool issued = false; int disjoint = 0;
        bool active = false;                                // between Begin and End
        uint64_t acc = 0;                                   // sum of the collected segments
        std::vector<std::shared_ptr<struct Segment>> segments;
        QueryDataPipelineStatistics stats = {};             // active: counters at Begin; ended: the deltas
    };
    std::unordered_map<Handle, Query> queries_;
    std::vector<Handle> activeOcc_, activeStats_;
    std::shared_ptr<struct Segment> occSegment_;
    QueryDataPipelineStatistics stats_ = {};                // running totals (counted while a statistics query is active)
    Handle predQuery_ = 0;
    bool predValue_ = false;

    // ---- capability probing -------------------------------------------------------------------
    DeviceCaps caps_;
    bool capsProbed_ = false;

    // Sample counts the driver offers for a colour/depth format, largest first (renderbuffer list: ES 3.0+).
    int sampleCounts(const FormatInfo& fi, GLint (&counts)[16]) {
        if (fi.path == FmtPath::Transcode || !(fi.flags & (FF_RENDER | FF_DEPTH))) return 0;
        GLint n = 0;
        while (gl.GetError() != GL_NO_ERROR) {}
        gl.GetInternalformativ(GL_RENDERBUFFER, fi.internalFmt, GL_NUM_SAMPLE_COUNTS, 1, &n);
        if (n <= 0 || gl.GetError() != GL_NO_ERROR) return 0;
        if (n > 16) n = 16;
        GLint raw[16] = {};
        gl.GetInternalformativ(GL_RENDERBUFFER, fi.internalFmt, GL_SAMPLES, n, raw);
        int m = 0;                                       // Mali-G52 lists up to 16x here although GL_MAX_SAMPLES is 4:
        for (int i = 0; i < n; i++)                      // only report what the spec limit (and a tile GPU) allows
            if (raw[i] <= glMaxSamples()) counts[m++] = raw[i];
        return m;
    }

    GLint glMaxSamples_ = 0;
    GLint glMaxSamples() {
        if (!glMaxSamples_) {
            gl.GetIntegerv(GL_MAX_SAMPLES, &glMaxSamples_);
            if (glMaxSamples_ < 1) glMaxSamples_ = 1;
        }
        return glMaxSamples_;
    }
    uint32_t maxSampleCount(const FormatInfo& fi) {
        GLint counts[16] = {};
        const int n = sampleCounts(fi, counts);
        return n > 0 ? uint32_t(counts[0]) : (fi.flags & (FF_RENDER | FF_DEPTH) ? 1u : 0u);
    }

    bool probeAstc3d() {
        GLint prev = 0;
        gl.GetIntegerv(0x806A /* GL_TEXTURE_BINDING_3D */, &prev);
        while (gl.GetError() != GL_NO_ERROR) {}
        GLuint tex = 0;
        gl.GenTextures(1, &tex);
        gl.BindTexture(GL_TEXTURE_3D, tex);
        gl.TexStorage3D(GL_TEXTURE_3D, 1, GL_COMPRESSED_RGBA_ASTC_4x4_KHR, 4, 4, 4);
        const bool ok = gl.GetError() == GL_NO_ERROR;
        gl.BindTexture(GL_TEXTURE_3D, GLuint(prev));
        gl.DeleteTextures(1, &tex);
        return ok;
    }

    void probeCaps() {
        if (capsProbed_) return;
        capsProbed_ = true;
        caps_.floatBlend = probeFloatBlend();
        caps_.astc3d = probeAstc3d();
        caps_.floatLinear = probeFloatLinear();
        log("caps probe: float_blend=%s float_linear=%s", caps_.floatBlend ? "yes" : "no", caps_.floatLinear ? "yes" : "no");
    }

    GLuint probeProgram(const char* vsSrc, const char* psSrc) {
        GLuint v = compile(GL_VERTEX_SHADER, vsSrc), f = compile(GL_FRAGMENT_SHADER, psSrc);
        if (!v || !f) return 0;
        GLuint prog = gl.CreateProgram();
        gl.AttachShader(prog, v);
        gl.AttachShader(prog, f);
        gl.LinkProgram(prog);
        gl.DeleteShader(v);
        gl.DeleteShader(f);
        GLint ok = 0;
        gl.GetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) { gl.DeleteProgram(prog); return 0; }
        return prog;
    }

    // A probe draws a full-screen triangle (gl_VertexID, no attributes) into a 1x1 target, on its own VAO and with all
    // fixed-function state forced to neutral; the device's own state is marked dirty afterwards.
    template <class Fn> bool runProbe(GLuint prog, Fn&& body) {
        if (!prog) return false;
        GLuint probeVao = 0;
        gl.GenVertexArrays(1, &probeVao);
        gl.BindVertexArray(probeVao);
        gl.Disable(GL_SCISSOR_TEST); gl.Disable(GL_DEPTH_TEST); gl.Disable(GL_STENCIL_TEST); gl.Disable(GL_CULL_FACE);
        gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        gl.ColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        while (gl.GetError() != GL_NO_ERROR) {}
        gl.UseProgram(prog);
        const bool ok = body();
        gl.Disablei(GL_BLEND, 0);
        gl.BindVertexArray(vao_);
        gl.DeleteVertexArrays(1, &probeVao);
        gl.DeleteProgram(prog);
        usedProgram_ = 0; rtDirty_ = true; pipeDirty_ = true; layoutDirty_ = true; vbDirty_ = true;
        while (gl.GetError() != GL_NO_ERROR) {}
        return ok;
    }

    static constexpr const char* kProbeVs =
        "#version 310 es\n"
        "void main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

    static float absf(float v) { return v < 0.f ? -v : v; }

    bool probeFloatBlend() {
        const GLuint prog = probeProgram(kProbeVs,
            "#version 310 es\nprecision highp float;\nlayout(location = 0) out vec4 c;\nvoid main() { c = vec4(0.5, 0.25, 0.0, 0.0); }\n");
        return runProbe(prog, [&]() {
            GLuint tex = 0;
            gl.GenTextures(1, &tex);
            gl.BindTexture(GL_TEXTURE_2D, tex);
            gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 1, 1);
            bool ok = gl.GetError() == GL_NO_ERROR;
            if (ok) {
                gl.BindFramebuffer(GL_FRAMEBUFFER, scratchFbo_);
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
                const GLenum buf = GL_COLOR_ATTACHMENT0;
                gl.DrawBuffers(1, &buf);
                ok = gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
                if (ok) {
                    const float clear[4] = { 0.5f, 0.5f, 0.f, 0.f };
                    gl.ClearBufferfv(GL_COLOR, 0, clear);
                    gl.Viewport(0, 0, 1, 1);
                    gl.Enablei(GL_BLEND, 0);
                    gl.BlendFuncSeparatei(0, GL_ONE, GL_ONE, GL_ONE, GL_ONE);
                    gl.BlendEquationSeparatei(0, GL_FUNC_ADD, GL_FUNC_ADD);
                    gl.DrawArrays(GL_TRIANGLES, 0, 3);
                    float px[4] = {};
                    gl.ReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, px);
                    ok = gl.GetError() == GL_NO_ERROR && absf(px[0] - 1.0f) < 1e-3f && absf(px[1] - 0.75f) < 1e-3f;
                }
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            }
            gl.DeleteTextures(1, &tex);
            return ok;
        });
    }

    bool probeFloatLinear() {
        const GLuint prog = probeProgram(kProbeVs,
            "#version 310 es\nprecision highp float;\nlayout(binding = 0) uniform highp sampler2D t;\n"
            "layout(location = 0) out vec4 c;\nvoid main() { c = texture(t, vec2(0.5, 0.5)); }\n");
        return runProbe(prog, [&]() {
            GLuint src = 0, dst = 0;
            gl.GenTextures(1, &src);
            gl.ActiveTexture(GL_TEXTURE0);
            gl.BindTexture(GL_TEXTURE_2D, src);
            gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 2, 1);
            const float texels[8] = { 0.f, 0.f, 0.f, 1.f,  1.f, 0.f, 0.f, 1.f };         // r = 0 | 1 -> 0.5 when filtered
            gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, GL_FLOAT, texels);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.BindSampler(0, 0);
            gl.GenTextures(1, &dst);
            gl.BindTexture(GL_TEXTURE_2D, dst);
            gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
            bool ok = gl.GetError() == GL_NO_ERROR;
            if (ok) {
                gl.BindFramebuffer(GL_FRAMEBUFFER, scratchFbo_);
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
                const GLenum buf = GL_COLOR_ATTACHMENT0;
                gl.DrawBuffers(1, &buf);
                gl.BindTexture(GL_TEXTURE_2D, src);                // sampled texture on unit 0 (dst is the attachment)
                gl.Viewport(0, 0, 1, 1);
                gl.Disablei(GL_BLEND, 0);
                gl.DrawArrays(GL_TRIANGLES, 0, 3);
                uint8_t px[4] = {};
                gl.ReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
                ok = gl.GetError() == GL_NO_ERROR && px[0] > 100 && px[0] < 156;      // 0 = incomplete texture (no filtering)
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            }
            gl.DeleteTextures(1, &src);
            gl.DeleteTextures(1, &dst);
            return ok;
        });
    }
    void (GL_APIENTRY *queryCounterEXT_)(GLuint, GLenum) = nullptr;
    void (GL_APIENTRY *getQueryObjectui64vEXT_)(GLuint, GLenum, GLuint64*) = nullptr;
    bool loadTimerExt() {                                        // GL_EXT_disjoint_timer_query, loaded on first use
        if (!queryCounterEXT_)
            queryCounterEXT_ = reinterpret_cast<decltype(queryCounterEXT_)>(GlesCtx::getProc("glQueryCounterEXT"));
        if (!getQueryObjectui64vEXT_)
            getQueryObjectui64vEXT_ = reinterpret_cast<decltype(getQueryObjectui64vEXT_)>(GlesCtx::getProc("glGetQueryObjectui64vEXT"));
        return queryCounterEXT_ && getQueryObjectui64vEXT_;
    }

    GLuint vao_ = 0, fbo_ = 0, scratchFbo_ = 0, nullTex_ = 0, defaultSampler_ = 0, pointSampler_ = 0, usedProgram_ = 0, resolveFbo_ = 0;
    StageState vs_, gs_, ps_;
    Handle layout_ = 0, ib_ = 0, rtv_[4] = {}, dsv_ = 0;
    DXGI_FORMAT ibFmt_ = DXGI_FORMAT_R16_UINT;
    uint32_t ibOffset_ = 0;
    Topology topo_ = TOPO_TRIANGLELIST;
    VBSlot vb_[16];
    Handle raster_ = 0, depth_ = 0, blend_ = 0;
    uint32_t stencilRef_ = 0;
    float blendFactor_[4] = { 1.f, 1.f, 1.f, 1.f };
    uint32_t sampleMask_ = 0xFFFFFFFFu;
    Rect scissor_;
    Viewport vp_;                       // last RSSetViewport (defaults = GL default depth range 0..1)
    int depthBiasClampUlps_ = 0;        // 0 = DepthBiasClamp ignored (default)
    bool layoutDirty_ = true, vbDirty_ = true, rtDirty_ = true, pipeDirty_ = true;
};

} // namespace d3dc
