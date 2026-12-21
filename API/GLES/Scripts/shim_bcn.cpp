// shim_bcn.cpp - BCn -> ASTC 4x4 transcoding glue for libGLESv2_shim.c
//
// Build: see GLES_BCN_* in the makefile (C++17, libc++, linked into libGLESv2.so / libGLESv1_CM.so).
// Needs gl_desktop_texture.h / gl_desktop_astc.h from API/GL/Extensions/Include and <GLES3/gl31.h>.
//
// Assumptions / limits (v1):
//   - 2D only (TEXTURE_2D and cube-map faces). 3D / 2D-array BC uploads are not handled.
//   - BC1..BC5 and BC7 (incl. sRGB variants), and BC6H (UF16/SF16) when the driver has
//     GL_KHR_texture_compression_astc_hdr (transcoded to ASTC HDR; SF16 negatives clamp to 0).
//     Signed RGTC is not handled.
//   - One GL share group: scratch buffers and compute programs are created in the first context that
//     uploads BC data and are reused by every context.
//   - The transcoder does not touch the GL error flag on the success path.
//
#define DXT1_GLES
#define DT_MINI_STRING 1   // headers: tiny malloc-based DtString instead of std::string (no libc++ import)
#include "gl_desktop_astc.h"
#include "../Include/shim_bcn.h"

#include <pthread.h>
#include <cstdlib>
#include <cstddef>

// ---- No C++ runtime at load time ---------------------------------------------------------------
// This code ends up inside libGLESv2.so, which is loaded by programs that may not have (a matching)
// libc++ (error seen: cannot locate symbol std::__ndk1::mutex::~mutex). So the object must not import
// anything from libc++/libc++abi: DT_MINI_STRING (above) replaces std::string in the headers, the makefile
// compiles with -fno-exceptions -fno-rtti -fno-threadsafe-statics, and the pieces below replace what the
// runtime would have provided. All of them are HIDDEN, so they
// never interpose the host application's own operator new/delete (the makefile checks that too). `make` fails if any C++ runtime
// symbol is still imported.
#define BCN_HIDDEN __attribute__((visibility("hidden")))

// The libc++ headers declare operator new/delete with default visibility, so they cannot be redefined here as
// hidden. Define the same assembler symbols through extern "C" functions with asm labels instead (the headers'
// declarations do not clash with them): the symbols end up hidden, and calls to operator new bind to them.
extern "C" {
BCN_HIDDEN void* bcn_op_new(std::size_t) __asm__("_Znwm");
BCN_HIDDEN void* bcn_op_new(std::size_t n)      { void* p = std::malloc(n ? n : 1); if (!p) std::abort(); return p; }
BCN_HIDDEN void* bcn_op_new_a(std::size_t) __asm__("_Znam");
BCN_HIDDEN void* bcn_op_new_a(std::size_t n)    { void* p = std::malloc(n ? n : 1); if (!p) std::abort(); return p; }
BCN_HIDDEN void  bcn_op_del(void*) __asm__("_ZdlPv");
BCN_HIDDEN void  bcn_op_del(void* p)            { std::free(p); }
BCN_HIDDEN void  bcn_op_del_a(void*) __asm__("_ZdaPv");
BCN_HIDDEN void  bcn_op_del_a(void* p)          { std::free(p); }
BCN_HIDDEN void  bcn_op_del_s(void*, std::size_t) __asm__("_ZdlPvm");
BCN_HIDDEN void  bcn_op_del_s(void* p, std::size_t)   { std::free(p); }
BCN_HIDDEN void  bcn_op_del_as(void*, std::size_t) __asm__("_ZdaPvm");
BCN_HIDDEN void  bcn_op_del_as(void* p, std::size_t)  { std::free(p); }
}

// libc++ (>= 15) reports "throw" in -fno-exceptions mode through std::__libcpp_verbose_abort, which lives in
// its dylib. Define it under both inline-namespace spellings (__ndk1 = Android/Termux, __1 = upstream).
extern "C" {
BCN_HIDDEN __attribute__((used, noreturn)) void bcn_vabort_ndk(const char*, ...)
    __asm__("_ZNSt6__ndk122__libcpp_verbose_abortEPKcz");
BCN_HIDDEN __attribute__((used, noreturn)) void bcn_vabort_ndk(const char*, ...) { std::abort(); }
BCN_HIDDEN __attribute__((used, noreturn)) void bcn_vabort_std(const char*, ...)
    __asm__("_ZNSt3__122__libcpp_verbose_abortEPKcz");
BCN_HIDDEN __attribute__((used, noreturn)) void bcn_vabort_std(const char*, ...) { std::abort(); }
}

#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif
#ifndef GL_EXTENSIONS
#define GL_EXTENSIONS 0x1F03
#endif
#ifndef GL_R32UI
#define GL_R32UI 0x8236
#endif

namespace {

// ---- GL entry points not present in DtGL ------------------------------------------------------
struct Ex {
    void (DT_APIENTRY *GetIntegerv)(GLenum, GLint*) = nullptr;
    const GLubyte* (DT_APIENTRY *GetStringi)(GLenum, GLuint) = nullptr;
    void (DT_APIENTRY *GetIntegeri_v)(GLenum, GLuint, GLint*) = nullptr;
    void (DT_APIENTRY *GetInteger64i_v)(GLenum, GLuint, GLint64*) = nullptr;
    void (DT_APIENTRY *BindBufferRange)(GLenum, GLuint, GLuint, GLintptr, GLsizeiptr) = nullptr;
    void (DT_APIENTRY *CopyBufferSubData)(GLenum, GLenum, GLintptr, GLintptr, GLsizeiptr) = nullptr;
    void (DT_APIENTRY *BufferSubData)(GLenum, GLintptr, GLsizeiptr, const void*) = nullptr;
    void (DT_APIENTRY *CompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*) = nullptr;
};

enum Swz { SWZ_NONE = 0, SWZ_BC4, SWZ_BC5, SWZ_ALPHA1 };

struct Fmt { unsigned bc; DtFormat dt; bool srgb; Swz swz; bool bptc; bool hdr; };

const Fmt kFmts[] = {
    { 0x83F0, DT_BC1, false, SWZ_ALPHA1, false, false },   // COMPRESSED_RGB_S3TC_DXT1_EXT
    { 0x83F1, DT_BC1, false, SWZ_NONE,   false, false },   // COMPRESSED_RGBA_S3TC_DXT1_EXT
    { 0x83F2, DT_BC2, false, SWZ_NONE,   false, false },   // ..._DXT3_EXT
    { 0x83F3, DT_BC3, false, SWZ_NONE,   false, false },   // ..._DXT5_EXT
    { 0x8C4C, DT_BC1, true,  SWZ_ALPHA1, false, false },   // COMPRESSED_SRGB_S3TC_DXT1_EXT
    { 0x8C4D, DT_BC1, true,  SWZ_NONE,   false, false },   // COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT
    { 0x8C4E, DT_BC2, true,  SWZ_NONE,   false, false },
    { 0x8C4F, DT_BC3, true,  SWZ_NONE,   false, false },
    { 0x8DBB, DT_BC4, false, SWZ_BC4,    false, false },   // COMPRESSED_RED_RGTC1
    { 0x8DBD, DT_BC5, false, SWZ_BC5,    false, false },   // COMPRESSED_RG_RGTC2
    { 0x8E8C, DT_BC7, false, SWZ_NONE,   true,  false },   // COMPRESSED_RGBA_BPTC_UNORM
    { 0x8E8D, DT_BC7, true,  SWZ_NONE,   true,  false },   // COMPRESSED_SRGB_ALPHA_BPTC_UNORM
    { 0x8E8E, DT_BC6H_SF16, false, SWZ_NONE, true, true },   // COMPRESSED_RGB_BPTC_SIGNED_FLOAT   (needs ASTC HDR)
    { 0x8E8F, DT_BC6H_UF16, false, SWZ_NONE, true, true },   // COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT (needs ASTC HDR)
};

pthread_mutex_t    g_mx = PTHREAD_MUTEX_INITIALIZER;
struct Lock { Lock() { pthread_mutex_lock(&g_mx); } ~Lock() { pthread_mutex_unlock(&g_mx); } };
Ex                  g_ex;
DesktopTexCodec*    g_codec = nullptr;   // intentionally leaked: no GL calls at process exit
DesktopToAstc*      g_conv  = nullptr;
GLuint              g_in = 0, g_out = 0;
size_t              g_inCap = 0, g_outCap = 0;
bool                g_bptc = true;
bool                g_hdr  = false;   // driver has GL_KHR_texture_compression_astc_hdr

bool bptcEnabled() { return g_bptc; }

const Fmt* findFmt(unsigned bc) {
    for (const Fmt& f : kFmts)
        if (f.bc == bc && (g_bptc || !f.bptc) && (g_hdr || !f.hdr)) return &f;
    return nullptr;
}

bool isCubeFace(GLenum t) { return t >= 0x8515 && t <= 0x851A; }   // GL_TEXTURE_CUBE_MAP_{POSITIVE,NEGATIVE}_{X,Y,Z}

// ---- state save / restore ---------------------------------------------------------------------
struct Saved {
    GLint program = 0, ssbo = 0, unpack = 0, copyR = 0, copyW = 0, tex2d = 0, active = 0;
    GLint bufId[2] = {0, 0};
    GLint64 bufStart[2] = {0, 0}, bufSize[2] = {0, 0};
    GLint img[6] = {0, 0, 0, 0, 0, 0};   // name, level, layered, layer, access, format (unit 0)
};

void save(Saved& s) {
    g_ex.GetIntegerv(GL_CURRENT_PROGRAM, &s.program);
    g_ex.GetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &s.ssbo);
    g_ex.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &s.unpack);
    g_ex.GetIntegerv(GL_COPY_READ_BUFFER_BINDING, &s.copyR);
    g_ex.GetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &s.copyW);
    g_ex.GetIntegerv(GL_ACTIVE_TEXTURE, &s.active);
    g_ex.GetIntegerv(GL_TEXTURE_BINDING_2D, &s.tex2d);
    for (GLuint i = 0; i < 2; i++) {
        g_ex.GetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, i, &s.bufId[i]);
        g_ex.GetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, i, &s.bufStart[i]);
        g_ex.GetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, i, &s.bufSize[i]);
    }
    static const GLenum q[6] = { GL_IMAGE_BINDING_NAME, GL_IMAGE_BINDING_LEVEL, GL_IMAGE_BINDING_LAYERED,
                                 GL_IMAGE_BINDING_LAYER, GL_IMAGE_BINDING_ACCESS, GL_IMAGE_BINDING_FORMAT };
    for (int i = 0; i < 6; i++) g_ex.GetIntegeri_v(q[i], 0, &s.img[i]);
}

void restore(const Saved& s) {
    DtGL& gl = g_codec->gl;
    for (GLuint i = 0; i < 2; i++) {
        if (s.bufId[i] && s.bufSize[i] > 0)
            g_ex.BindBufferRange(GL_SHADER_STORAGE_BUFFER, i, GLuint(s.bufId[i]), GLintptr(s.bufStart[i]), GLsizeiptr(s.bufSize[i]));
        else
            gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, i, GLuint(s.bufId[i]));
    }
    if (s.img[0])
        gl.BindImageTexture(0, GLuint(s.img[0]), s.img[1], GLboolean(s.img[2] != 0), s.img[3], GLenum(s.img[4]), GLenum(s.img[5]));
    else   // unbound: restore the spec default instead of trusting the queried values (some drivers report 0 for the format -> INVALID_VALUE)
        gl.BindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI);
    gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, GLuint(s.ssbo));
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(s.unpack));
    gl.BindBuffer(GL_COPY_READ_BUFFER, GLuint(s.copyR));
    gl.BindBuffer(GL_COPY_WRITE_BUFFER, GLuint(s.copyW));
    gl.UseProgram(GLuint(s.program));
    gl.ActiveTexture(GLenum(s.active));                  // the codec's scratch textures bind on the app's active unit
    gl.BindTexture(GL_TEXTURE_2D, GLuint(s.tex2d));
}

void ensureBuf(GLuint& buf, size_t& cap, size_t need) {
    DtGL& gl = g_codec->gl;
    if (buf && cap >= need) return;
    if (buf) gl.DeleteBuffers(1, &buf);
    size_t n = 4096;
    while (n < need) n <<= 1;                            // power-of-two growth: few reallocations
    gl.GenBuffers(1, &buf);
    gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    gl.BufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(n), nullptr, GL_DYNAMIC_COPY);
    cap = n;
}

// Raises INVALID_VALUE through the driver itself (negative imageSize) so the app sees a normal GL error.
void raiseInvalidValue(bool sub, GLenum tgt, GLint lvl, GLint x, GLint y, GLsizei w, GLsizei h, GLint border, GLenum astc) {
    if (sub) g_codec->gl.CompressedTexSubImage2D(tgt, lvl, x, y, w, h, astc, -1, nullptr);
    else     g_ex.CompressedTexImage2D(tgt, lvl, astc, w, h, border, -1, nullptr);
}

int upload(bool sub, GLenum tgt, int lvl, int x, int y, int w, int h, int border,
           unsigned bcIfmt, int size, const void* data)
{
    const Fmt* F = findFmt(bcIfmt);
    if (!F || !g_codec) return 0;
    const GLenum astc = F->srgb ? DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4 : DT_GL_COMPRESSED_RGBA_ASTC_4x4;

    Lock lk;
    DtGL& gl = g_codec->gl;

    if (w < 0 || h < 0 || size < 0) { raiseInvalidValue(sub, tgt, lvl, x, y, w, h, border, astc); return 1; }
    const size_t need  = DesktopTexCodec::compressedSize(F->dt, w, h);
    const size_t abyte = DesktopToAstc::astcSize(w, h);
    if (size_t(size) != need) { raiseInvalidValue(sub, tgt, lvl, x, y, w, h, border, astc); return 1; }
    if (w == 0 || h == 0) {
        if (!sub) g_ex.CompressedTexImage2D(tgt, lvl, astc, w, h, border, 0, nullptr);
        return 1;
    }

    Saved s;
    save(s);

    const bool havePbo  = s.unpack != 0;
    const bool haveData = havePbo || data != nullptr;
    bool ok = true;

    ensureBuf(g_out, g_outCap, abyte);
    if (haveData) {
        ensureBuf(g_in, g_inCap, need);
        if (havePbo) {   // `data` is an offset into the app's unpack buffer
            gl.BindBuffer(GL_COPY_READ_BUFFER, GLuint(s.unpack));
            gl.BindBuffer(GL_COPY_WRITE_BUFFER, g_in);
            g_ex.CopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER,
                                   GLintptr(reinterpret_cast<uintptr_t>(data)), 0, GLsizeiptr(need));
        } else {
            gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, g_in);
            g_ex.BufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(need), data);
        }
        ok = g_conv->transcode(F->dt, g_in, w, h, g_out);
    } else if (sub) {
        restore(s);      // glCompressedTexSubImage2D(NULL) is a no-op
        return 1;
    }

    if (!ok) {
        static bool warned = false;
        if (!warned) { warned = true; std::fprintf(stderr, "[bcn] transcode %s failed, forwarding unchanged\n", dtFormatName(F->dt)); }
        restore(s);
        return 0;
    }

    // Put the app's state back BEFORE the real upload: creating the codec's scratch image (first use, or a new
    // size) leaves GL_TEXTURE_2D bound to that immutable texture, and the upload below must hit the app's texture.
    restore(s);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, g_out);        // the ASTC blocks are the pixel source
    if (sub) gl.CompressedTexSubImage2D(tgt, lvl, x, y, w, h, astc, GLsizei(abyte), nullptr);
    else     g_ex.CompressedTexImage2D(tgt, lvl, astc, w, h, border, GLsizei(abyte), nullptr);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(s.unpack));

    if (!sub) bcn_apply_swizzle(tgt, bcIfmt);
    return 1;
}

const char* const kExts[] = {
    "GL_EXT_texture_compression_dxt1",
    "GL_EXT_texture_compression_s3tc",
    "GL_EXT_texture_compression_s3tc_srgb",
    "GL_EXT_texture_compression_rgtc",
    "GL_EXT_texture_compression_bptc",     // last: dropped when BPTC is disabled
};

} // namespace

// =================================================================================================
extern "C" {

int bcn_init(void* (*getProc)(const char*)) {
    Lock lk;
    if (g_codec) return 0;

    const char* e = std::getenv("SHIM_BCN_BPTC");
    g_bptc = !(e && e[0] == '0');

    auto* codec = new DesktopTexCodec();
    if (!codec->init(getProc)) { delete codec; return -1; }

#define EXL(field, name) g_ex.field = reinterpret_cast<decltype(g_ex.field)>(getProc(name)); if (!g_ex.field) ok = false;
    bool ok = true;
    EXL(GetIntegerv, "glGetIntegerv")
    EXL(GetStringi, "glGetStringi")
    EXL(GetIntegeri_v, "glGetIntegeri_v")
    EXL(GetInteger64i_v, "glGetInteger64i_v")
    EXL(BindBufferRange, "glBindBufferRange")
    EXL(CopyBufferSubData, "glCopyBufferSubData")
    EXL(BufferSubData, "glBufferSubData")
    EXL(CompressedTexImage2D, "glCompressedTexImage2D")
#undef EXL
    if (!ok) { std::fprintf(stderr, "[bcn] missing GL entry points\n"); delete codec; return -1; }

    // BC6H needs ASTC HDR blocks to be sampleable. SHIM_BCN_HDR=0 turns it off.
    const char* he = std::getenv("SHIM_BCN_HDR");
    if (!(he && he[0] == '0')) {
        GLint n = 0;
        g_ex.GetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n && !g_hdr; i++) {
            const char* x = reinterpret_cast<const char*>(g_ex.GetStringi(GL_EXTENSIONS, GLuint(i)));
            if (x && std::strcmp(x, "GL_KHR_texture_compression_astc_hdr") == 0) g_hdr = true;
        }
    }

    g_codec = codec;
    g_conv  = new DesktopToAstc(*g_codec);
    return 0;
}

int bcn_supported_ifmt(unsigned bc) { return findFmt(bc) != nullptr; }

unsigned bcn_astc_ifmt(unsigned bc) {
    const Fmt* F = findFmt(bc);
    if (!F) return 0;
    return F->srgb ? DT_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4 : DT_GL_COMPRESSED_RGBA_ASTC_4x4;
}

void bcn_apply_swizzle(unsigned tgt, unsigned bc) {
    const Fmt* F = findFmt(bc);
    if (!F || !g_codec) return;
    GLint r = GL_RED, g = GL_GREEN, b = GL_BLUE, a = GL_ALPHA;
    switch (F->swz) {
#if DT_ASTC_BC45_LA
        case SWZ_BC4: r = GL_RED; g = GL_ZERO; b = GL_ZERO; a = GL_ONE; break;   // D3D: (r, 0, 0, 1)
        case SWZ_BC5: r = GL_RED; g = GL_ALPHA; b = GL_ZERO; a = GL_ONE; break;  // D3D: (r, g, 0, 1); ASTC LA gives (L,L,L,A)
#endif
        case SWZ_ALPHA1: a = GL_ONE; break;                                      // DXT1 RGB: alpha is 1
        default: return;
    }
    const GLenum pt = isCubeFace(tgt) ? GLenum(GL_TEXTURE_CUBE_MAP) : tgt;
    DtGL& gl = g_codec->gl;
    gl.TexParameteri(pt, GL_TEXTURE_SWIZZLE_R, r);
    gl.TexParameteri(pt, GL_TEXTURE_SWIZZLE_G, g);
    gl.TexParameteri(pt, GL_TEXTURE_SWIZZLE_B, b);
    gl.TexParameteri(pt, GL_TEXTURE_SWIZZLE_A, a);
}

int bcn_compressed_tex_image2d(unsigned tgt, int lvl, unsigned bc, int w, int h, int border, int size, const void* data) {
    return upload(false, tgt, lvl, 0, 0, w, h, border, bc, size, data);
}

int bcn_compressed_tex_subimage2d(unsigned tgt, int lvl, int x, int y, int w, int h, unsigned bc, int size, const void* data) {
    return upload(true, tgt, lvl, x, y, w, h, 0, bc, size, data);
}

int bcn_ext_count(void) { return int(sizeof kExts / sizeof kExts[0]) - (bptcEnabled() ? 0 : 1); }
const char* bcn_ext_name(int i) { return (i >= 0 && i < bcn_ext_count()) ? kExts[i] : nullptr; }

int bcn_formats(unsigned* out, int max) {
    int n = 0;
    for (const Fmt& f : kFmts) {
        if (f.bptc && !g_bptc) continue;
        if (out && n < max) out[n] = f.bc;
        n++;
    }
    return n;
}

} // extern "C"
