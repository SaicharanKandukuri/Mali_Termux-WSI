// d3d_format_map.h
// DXGI_FORMAT -> GLES storage mapping for Mali-G52 (ES 3.2), based on tests/test_caps output:
//   no texture_norm16, no render_snorm, no texture_view, no float_linear (probed: 32F is not filterable),
//   EXT_float_blend is not advertised but blending on fp32 targets WORKS (probed; see Device::Caps()),
//   BGRA8888 ext present, ASTC LDR+HDR, EXT_texture_sRGB_decode + EXT_sRGB_write_control present.
//
// Storage convention: the GL texture keeps the LOGICAL D3D channel order (R,G,B,A).
// Formats whose D3D memory layout is BGRA therefore swap R/B on upload/readback (FF_SWAP_RB).
#pragma once

#include <cstdint>
#include <cstddef>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#ifndef COM_NO_WINDOWS_H
#define COM_NO_WINDOWS_H   // dxgiformat.h only needs the enum: do not pull windows.h
#endif
#include <dxgiformat.h>   // from Wine / mingw-w64 headers

enum class FmtPath : uint8_t {
    Unsupported,  // no mapping yet
    Native,       // 1:1 sized GLES internal format
    Transcode,    // BCn -> ASTC 4x4 on the GPU (DesktopToAstc)
    Emulated,     // stored as integer, the shader translator emits decode (and manual filtering)
};

enum FmtFlags : uint16_t {
    FF_RENDER   = 1 << 0,  // usable as render target on this GPU
    FF_FILTER   = 1 << 1,  // hardware linear filtering available
    FF_DEPTH    = 1 << 2,
    FF_SRGB     = 1 << 3,  // the _SRGB view
    FF_SWAP_RB  = 1 << 4,  // D3D memory is BGRA: swap R/B on upload/readback
    FF_TYPELESS = 1 << 5,  // TYPELESS: storage chosen for the most common view
    FF_ALPHA1   = 1 << 6,  // X channel: alpha reads as 1 (texture swizzle A=ONE)
    FF_ALPHA_SW = 1 << 7,  // A8_UNORM: R8 storage + swizzle (0,0,0,R)
    FF_SNORM    = 1 << 8,
    FF_SWZ_R    = 1 << 9,  // BC4 -> ASTC luminance: texture swizzle (R, 0, 0, 1); only with DT_ASTC_BC45_LA
    FF_SWZ_RG   = 1 << 10, // BC5 -> ASTC luminance+alpha: texture swizzle (R, A, 0, 1); only with DT_ASTC_BC45_LA
    FF_BC_SNORM = 1 << 11, // BC4/BC5_SNORM: decoded to int8 and stored as native R8_SNORM / RG8_SNORM (not ASTC)
};

struct FormatInfo {
    DXGI_FORMAT dxgi;
    FmtPath     path;
    GLenum      internalFmt;  // storage format passed to glTexStorage*
    GLenum      uploadFmt;    // glTexSubImage format (0 for compressed)
    GLenum      uploadType;   // glTexSubImage type   (0 for compressed)
    uint8_t     bytes;        // bytes per texel; for BCn: bytes per 4x4 block of the D3D source
    uint16_t    flags;
    const char* note;
    const char* name;         // stringified DXGI_FORMAT_* (for logs/tests)
};

#define FI(d, p, i, f, t, b, fl, n) { d, FmtPath::p, i, f, t, b, (uint16_t)(fl), n, #d }
#define RF (FF_RENDER | FF_FILTER)
#define TL FF_TYPELESS

inline const FormatInfo kFormats[] = {
    // ---- 128 / 96 bit
    FI(DXGI_FORMAT_R32G32B32A32_TYPELESS, Native, GL_RGBA32F,  GL_RGBA,         GL_FLOAT, 16, FF_RENDER | TL, ""),
    FI(DXGI_FORMAT_R32G32B32A32_FLOAT,    Native, GL_RGBA32F,  GL_RGBA,         GL_FLOAT, 16, FF_RENDER, "no linear filter (no float_linear)"),
    FI(DXGI_FORMAT_R32G32B32A32_UINT,     Native, GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 16, FF_RENDER, ""),
    FI(DXGI_FORMAT_R32G32B32A32_SINT,     Native, GL_RGBA32I,  GL_RGBA_INTEGER, GL_INT, 16, FF_RENDER, ""),
    FI(DXGI_FORMAT_R32G32B32_TYPELESS,    Native, GL_RGB32F,   GL_RGB,          GL_FLOAT, 12, TL, "not renderable"),
    FI(DXGI_FORMAT_R32G32B32_FLOAT,       Native, GL_RGB32F,   GL_RGB,          GL_FLOAT, 12, 0, "not renderable"),
    FI(DXGI_FORMAT_R32G32B32_UINT,        Native, GL_RGB32UI,  GL_RGB_INTEGER,  GL_UNSIGNED_INT, 12, 0, "not renderable"),
    FI(DXGI_FORMAT_R32G32B32_SINT,        Native, GL_RGB32I,   GL_RGB_INTEGER,  GL_INT, 12, 0, "not renderable"),

    // ---- 64 bit
    FI(DXGI_FORMAT_R16G16B16A16_TYPELESS, Native,   GL_RGBA16F,  GL_RGBA,         GL_HALF_FLOAT, 8, RF | TL, "view as UNORM/UINT is emulated"),
    FI(DXGI_FORMAT_R16G16B16A16_FLOAT,    Native,   GL_RGBA16F,  GL_RGBA,         GL_HALF_FLOAT, 8, RF, ""),
    FI(DXGI_FORMAT_R16G16B16A16_UNORM,    Emulated, GL_RGBA16UI, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, 8, FF_RENDER, "no norm16: decode + manual bilinear in shader"),
    FI(DXGI_FORMAT_R16G16B16A16_UINT,     Native,   GL_RGBA16UI, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, 8, FF_RENDER, ""),
    FI(DXGI_FORMAT_R16G16B16A16_SNORM,    Emulated, GL_RGBA16I,  GL_RGBA_INTEGER, GL_SHORT, 8, FF_RENDER | FF_SNORM, "no norm16/render_snorm; RT = integer encode in shader, NO blending"),
    FI(DXGI_FORMAT_R16G16B16A16_SINT,     Native,   GL_RGBA16I,  GL_RGBA_INTEGER, GL_SHORT, 8, FF_RENDER, ""),
    FI(DXGI_FORMAT_R32G32_TYPELESS,       Native,   GL_RG32F,    GL_RG,           GL_FLOAT, 8, FF_RENDER | TL, ""),
    FI(DXGI_FORMAT_R32G32_FLOAT,          Native,   GL_RG32F,    GL_RG,           GL_FLOAT, 8, FF_RENDER, "no linear filter"),
    FI(DXGI_FORMAT_R32G32_UINT,           Native,   GL_RG32UI,   GL_RG_INTEGER,   GL_UNSIGNED_INT, 8, FF_RENDER, ""),
    FI(DXGI_FORMAT_R32G32_SINT,           Native,   GL_RG32I,    GL_RG_INTEGER,   GL_INT, 8, FF_RENDER, ""),

    // ---- depth/stencil combos
    FI(DXGI_FORMAT_R32G8X24_TYPELESS,            Native, GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, FF_DEPTH | TL, ""),
    FI(DXGI_FORMAT_D32_FLOAT_S8X24_UINT,         Native, GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, FF_DEPTH, ""),
    FI(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,     Native, GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, FF_DEPTH, "SRV of depth: DEPTH_STENCIL_TEXTURE_MODE=DEPTH"),
    FI(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,      Native, GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, FF_DEPTH, "SRV of stencil: DEPTH_STENCIL_TEXTURE_MODE=STENCIL"),
    FI(DXGI_FORMAT_R24G8_TYPELESS,               Native, GL_DEPTH24_STENCIL8,  GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, FF_DEPTH | TL, ""),
    FI(DXGI_FORMAT_D24_UNORM_S8_UINT,            Native, GL_DEPTH24_STENCIL8,  GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, FF_DEPTH, ""),
    FI(DXGI_FORMAT_R24_UNORM_X8_TYPELESS,        Native, GL_DEPTH24_STENCIL8,  GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, FF_DEPTH, "SRV of depth"),
    FI(DXGI_FORMAT_X24_TYPELESS_G8_UINT,         Native, GL_DEPTH24_STENCIL8,  GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, FF_DEPTH, "SRV of stencil"),

    // ---- 32 bit
    FI(DXGI_FORMAT_R10G10B10A2_TYPELESS,  Native, GL_RGB10_A2,   GL_RGBA,         GL_UNSIGNED_INT_2_10_10_10_REV, 4, RF | TL, ""),
    FI(DXGI_FORMAT_R10G10B10A2_UNORM,     Native, GL_RGB10_A2,   GL_RGBA,         GL_UNSIGNED_INT_2_10_10_10_REV, 4, RF, ""),
    FI(DXGI_FORMAT_R10G10B10A2_UINT,      Native, GL_RGB10_A2UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT_2_10_10_10_REV, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_R11G11B10_FLOAT,       Native, GL_R11F_G11F_B10F, GL_RGB,      GL_UNSIGNED_INT_10F_11F_11F_REV, 4, RF, ""),
    FI(DXGI_FORMAT_R8G8B8A8_TYPELESS,     Native, GL_RGBA8,      GL_RGBA,         GL_UNSIGNED_BYTE, 4, RF | TL, "sRGB view via texture_sRGB_decode / sRGB_write_control"),
    FI(DXGI_FORMAT_R8G8B8A8_UNORM,        Native, GL_RGBA8,      GL_RGBA,         GL_UNSIGNED_BYTE, 4, RF, ""),
    FI(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,   Native, GL_SRGB8_ALPHA8, GL_RGBA,       GL_UNSIGNED_BYTE, 4, RF | FF_SRGB, ""),
    FI(DXGI_FORMAT_R8G8B8A8_UINT,         Native, GL_RGBA8UI,    GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_R8G8B8A8_SNORM,        Native, GL_RGBA8_SNORM, GL_RGBA,        GL_BYTE, 4, FF_FILTER | FF_SNORM, "not renderable (no render_snorm)"),
    FI(DXGI_FORMAT_R8G8B8A8_SINT,         Native, GL_RGBA8I,     GL_RGBA_INTEGER, GL_BYTE, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_R16G16_TYPELESS,       Native, GL_RG16F,      GL_RG,           GL_HALF_FLOAT, 4, RF | TL, ""),
    FI(DXGI_FORMAT_R16G16_FLOAT,          Native, GL_RG16F,      GL_RG,           GL_HALF_FLOAT, 4, RF, ""),
    FI(DXGI_FORMAT_R16G16_UNORM,          Emulated, GL_RG16UI,   GL_RG_INTEGER,   GL_UNSIGNED_SHORT, 4, FF_RENDER, "no norm16"),
    FI(DXGI_FORMAT_R16G16_UINT,           Native, GL_RG16UI,     GL_RG_INTEGER,   GL_UNSIGNED_SHORT, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_R16G16_SNORM,          Emulated, GL_RG16I,    GL_RG_INTEGER,   GL_SHORT, 4, FF_RENDER | FF_SNORM, "no norm16; RT = integer encode in shader, NO blending"),
    FI(DXGI_FORMAT_R16G16_SINT,           Native, GL_RG16I,      GL_RG_INTEGER,   GL_SHORT, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_D32_FLOAT,             Native, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 4, FF_DEPTH, ""),
    FI(DXGI_FORMAT_R32_TYPELESS,          Native, GL_R32F,       GL_RED,          GL_FLOAT, 4, FF_RENDER | TL, "if BindFlags has DEPTH_STENCIL: create as DEPTH_COMPONENT32F instead"),
    FI(DXGI_FORMAT_R32_FLOAT,             Native, GL_R32F,       GL_RED,          GL_FLOAT, 4, FF_RENDER, "no linear filter; depth SRV = sample the depth texture"),
    FI(DXGI_FORMAT_R32_UINT,              Native, GL_R32UI,      GL_RED_INTEGER,  GL_UNSIGNED_INT, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_R32_SINT,              Native, GL_R32I,       GL_RED_INTEGER,  GL_INT, 4, FF_RENDER, ""),
    FI(DXGI_FORMAT_R9G9B9E5_SHAREDEXP,    Native, GL_RGB9_E5,    GL_RGB,          GL_UNSIGNED_INT_5_9_9_9_REV, 4, FF_FILTER, "not renderable"),
    FI(DXGI_FORMAT_B8G8R8A8_TYPELESS,     Native, GL_RGBA8,      GL_RGBA,         GL_UNSIGNED_BYTE, 4, RF | TL | FF_SWAP_RB, ""),
    FI(DXGI_FORMAT_B8G8R8A8_UNORM,        Native, GL_RGBA8,      GL_RGBA,         GL_UNSIGNED_BYTE, 4, RF | FF_SWAP_RB, "swap R/B at upload/readback; Present sees logical RGBA"),
    FI(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,   Native, GL_SRGB8_ALPHA8, GL_RGBA,       GL_UNSIGNED_BYTE, 4, RF | FF_SRGB | FF_SWAP_RB, ""),
    FI(DXGI_FORMAT_B8G8R8X8_TYPELESS,     Native, GL_RGBA8,      GL_RGBA,         GL_UNSIGNED_BYTE, 4, RF | TL | FF_SWAP_RB | FF_ALPHA1, ""),
    FI(DXGI_FORMAT_B8G8R8X8_UNORM,        Native, GL_RGBA8,      GL_RGBA,         GL_UNSIGNED_BYTE, 4, RF | FF_SWAP_RB | FF_ALPHA1, ""),
    FI(DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,   Native, GL_SRGB8_ALPHA8, GL_RGBA,       GL_UNSIGNED_BYTE, 4, RF | FF_SRGB | FF_SWAP_RB | FF_ALPHA1, ""),

    // ---- 16 bit
    FI(DXGI_FORMAT_R8G8_TYPELESS,         Native, GL_RG8,        GL_RG,           GL_UNSIGNED_BYTE, 2, RF | TL, ""),
    FI(DXGI_FORMAT_R8G8_UNORM,            Native, GL_RG8,        GL_RG,           GL_UNSIGNED_BYTE, 2, RF, ""),
    FI(DXGI_FORMAT_R8G8_UINT,             Native, GL_RG8UI,      GL_RG_INTEGER,   GL_UNSIGNED_BYTE, 2, FF_RENDER, ""),
    FI(DXGI_FORMAT_R8G8_SNORM,            Native, GL_RG8_SNORM,  GL_RG,           GL_BYTE, 2, FF_FILTER | FF_SNORM, "not renderable"),
    FI(DXGI_FORMAT_R8G8_SINT,             Native, GL_RG8I,       GL_RG_INTEGER,   GL_BYTE, 2, FF_RENDER, ""),
    FI(DXGI_FORMAT_R16_TYPELESS,          Native, GL_R16F,       GL_RED,          GL_HALF_FLOAT, 2, RF | TL, "if DSV: DEPTH_COMPONENT16"),
    FI(DXGI_FORMAT_R16_FLOAT,             Native, GL_R16F,       GL_RED,          GL_HALF_FLOAT, 2, RF, ""),
    FI(DXGI_FORMAT_D16_UNORM,             Native, GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, 2, FF_DEPTH, ""),
    FI(DXGI_FORMAT_R16_UNORM,             Emulated, GL_R16UI,    GL_RED_INTEGER,  GL_UNSIGNED_SHORT, 2, FF_RENDER, "no norm16 (heightmaps!): manual bilinear in shader"),
    FI(DXGI_FORMAT_R16_UINT,              Native, GL_R16UI,      GL_RED_INTEGER,  GL_UNSIGNED_SHORT, 2, FF_RENDER, ""),
    FI(DXGI_FORMAT_R16_SNORM,             Emulated, GL_R16I,     GL_RED_INTEGER,  GL_SHORT, 2, FF_RENDER | FF_SNORM, "no norm16; RT = integer encode in shader, NO blending"),
    FI(DXGI_FORMAT_R16_SINT,              Native, GL_R16I,       GL_RED_INTEGER,  GL_SHORT, 2, FF_RENDER, ""),

    // ---- 8 bit
    FI(DXGI_FORMAT_R8_TYPELESS,           Native, GL_R8,         GL_RED,          GL_UNSIGNED_BYTE, 1, RF | TL, ""),
    FI(DXGI_FORMAT_R8_UNORM,              Native, GL_R8,         GL_RED,          GL_UNSIGNED_BYTE, 1, RF, ""),
    FI(DXGI_FORMAT_R8_UINT,               Native, GL_R8UI,       GL_RED_INTEGER,  GL_UNSIGNED_BYTE, 1, FF_RENDER, ""),
    FI(DXGI_FORMAT_R8_SNORM,              Native, GL_R8_SNORM,   GL_RED,          GL_BYTE, 1, FF_FILTER | FF_SNORM, "not renderable"),
    FI(DXGI_FORMAT_R8_SINT,               Native, GL_R8I,        GL_RED_INTEGER,  GL_BYTE, 1, FF_RENDER, ""),
    FI(DXGI_FORMAT_A8_UNORM,              Native, GL_R8,         GL_RED,          GL_UNSIGNED_BYTE, 1, RF | FF_ALPHA_SW, "swizzle (0,0,0,R); verified renderable; as RTV the translator writes alpha to R"),

    // ---- BCn: transcoded to ASTC 4x4 (16 B/block) with DesktopToAstc
    FI(DXGI_FORMAT_BC1_TYPELESS,          Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 8,  FF_FILTER | TL, "ASTC is 2x the size of BC1"),
    FI(DXGI_FORMAT_BC1_UNORM,             Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 8,  FF_FILTER, ""),
    FI(DXGI_FORMAT_BC1_UNORM_SRGB,        Transcode, GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR, 0, 0, 8, FF_FILTER | FF_SRGB, ""),
    FI(DXGI_FORMAT_BC2_TYPELESS,          Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER | TL, ""),
    FI(DXGI_FORMAT_BC2_UNORM,             Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER, ""),
    FI(DXGI_FORMAT_BC2_UNORM_SRGB,        Transcode, GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR, 0, 0, 16, FF_FILTER | FF_SRGB, ""),
    FI(DXGI_FORMAT_BC3_TYPELESS,          Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER | TL, ""),
    FI(DXGI_FORMAT_BC3_UNORM,             Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER, ""),
    FI(DXGI_FORMAT_BC3_UNORM_SRGB,        Transcode, GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR, 0, 0, 16, FF_FILTER | FF_SRGB, ""),
    FI(DXGI_FORMAT_BC4_TYPELESS,          Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 8,  FF_FILTER | FF_SWZ_R | TL, "L CEM + swizzle"),
    FI(DXGI_FORMAT_BC4_UNORM,             Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 8,  FF_FILTER | FF_SWZ_R, "L CEM + swizzle"),
    FI(DXGI_FORMAT_BC4_SNORM,             Transcode, GL_R8_SNORM,  0, 0, 8,  FF_FILTER | FF_SNORM | FF_BC_SNORM, "int8 decode -> native R8_SNORM (no bias, no swizzle)"),
    FI(DXGI_FORMAT_BC5_TYPELESS,          Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER | FF_SWZ_RG | TL, "LA CEM + swizzle"),
    FI(DXGI_FORMAT_BC5_UNORM,             Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER | FF_SWZ_RG, "normal maps: LA CEM + swizzle"),
    FI(DXGI_FORMAT_BC5_SNORM,             Transcode, GL_RG8_SNORM, 0, 0, 16, FF_FILTER | FF_SNORM | FF_BC_SNORM, "int8 decode -> native RG8_SNORM (no bias, no swizzle)"),
    FI(DXGI_FORMAT_BC6H_TYPELESS,         Unsupported, 0, 0, 0, 16, TL, "todo: ASTC HDR (astc_hdr is exposed)"),
    FI(DXGI_FORMAT_BC6H_UF16,             Unsupported, 0, 0, 0, 16, 0, "todo: ASTC HDR"),
    FI(DXGI_FORMAT_BC6H_SF16,             Unsupported, 0, 0, 0, 16, 0, "todo: ASTC HDR"),
    FI(DXGI_FORMAT_BC7_TYPELESS,          Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER | TL, ""),
    FI(DXGI_FORMAT_BC7_UNORM,             Transcode, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,        0, 0, 16, FF_FILTER, "measured ~39-41 dB"),
    FI(DXGI_FORMAT_BC7_UNORM_SRGB,        Transcode, GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR, 0, 0, 16, FF_FILTER | FF_SRGB, ""),

    // ---- not planned
    FI(DXGI_FORMAT_R1_UNORM,              Unsupported, 0, 0, 0, 0, 0, "rare"),
    FI(DXGI_FORMAT_R8G8_B8G8_UNORM,       Unsupported, 0, 0, 0, 0, 0, "video/legacy"),
    FI(DXGI_FORMAT_G8R8_G8B8_UNORM,       Unsupported, 0, 0, 0, 0, 0, "video/legacy"),
};

#undef FI
#undef RF
#undef TL

inline const FormatInfo* LookupFormat(DXGI_FORMAT f) {
    for (const FormatInfo& e : kFormats)
        if (e.dxgi == f) return &e;
    return nullptr;
}

inline size_t FormatCount() { return sizeof(kFormats) / sizeof(kFormats[0]); }

// Block-compressed source formats (4x4 blocks)
inline bool IsBlockCompressed(DXGI_FORMAT f) {
    return (f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM)
        || (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB);
}

// D3D memory size of one row (pitch) / of the whole subresource, as the app sees it.
inline uint32_t RowPitch(const FormatInfo& fi, DXGI_FORMAT f, uint32_t width) {
    return IsBlockCompressed(f) ? ((width + 3) / 4) * fi.bytes : width * fi.bytes;
}
