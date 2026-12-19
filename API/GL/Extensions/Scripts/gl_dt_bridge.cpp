#define DXT1_GLES
#include "gl_desktop_texture.h"
#include "gl_astc_desktop.h"   // must follow gl_desktop_texture.h

static DesktopTexCodec* g_codec = nullptr;
static AstcToDesktop* g_astc = nullptr;

typedef void (*geti_t)(GLenum, GLint*);
typedef void (*getii_t)(GLenum, GLuint, GLint*);
typedef void (*getiii_t)(GLenum, GLuint, GLint64*);
typedef void (*bbr_t)(GLenum, GLuint, GLuint, GLintptr, GLsizeiptr);
typedef void (*getb_t)(GLenum, GLboolean*);

static geti_t p_geti = nullptr;
static getii_t p_getii = nullptr;
static getiii_t p_getiii = nullptr;
static bbr_t p_bbr = nullptr;

static void imgSave(GLint o[6]) {
    p_getii(GL_IMAGE_BINDING_NAME,    0, &o[0]);
    p_getii(GL_IMAGE_BINDING_LEVEL,   0, &o[1]);
    p_getii(GL_IMAGE_BINDING_LAYERED, 0, &o[2]);
    p_getii(GL_IMAGE_BINDING_LAYER,   0, &o[3]);
    p_getii(GL_IMAGE_BINDING_ACCESS,  0, &o[4]);
    p_getii(GL_IMAGE_BINDING_FORMAT,  0, &o[5]);
}

static void dtb_shutdown() {
    delete g_astc; g_astc = nullptr;   // destroy before codec
    delete g_codec; g_codec = nullptr;
}

extern "C" __attribute__((visibility("hidden")))
int dtb_init(void* (*gp)(const char*)) {
    dtb_shutdown();
    g_codec = new DesktopTexCodec();
    p_geti = (geti_t)gp("glGetIntegerv");
    p_getii = (getii_t)gp("glGetIntegeri_v");
    p_getiii = (getiii_t)gp("glGetInteger64i_v");
    p_bbr = (bbr_t)gp("glBindBufferRange");
    if (!p_geti || !p_getii || !p_getiii || !p_bbr || !g_codec->init(gp)) {
        dtb_shutdown();
        return 0;
    }
    g_astc = new AstcToDesktop(*g_codec);
    return 1;
}

// f = DtFormat. Returns an RGBA8/RGBA16F texture (dimensions rounded up to a multiple of 4) or 0.
extern "C" __attribute__((visibility("hidden")))
unsigned dtb_decode(int f, const void* blocks, int w, int h) {
    if (!g_codec) return 0;
    DtFormat fmt = (DtFormat)f;
    if (!g_codec->ensure(fmt)) return 0;
    DtGL& gl = g_codec->gl;

    GLint prog = 0, t2d = 0, ssbo = 0, ssbo0 = 0;
    GLint64 off = 0, sz = 0;
    p_geti(GL_CURRENT_PROGRAM, &prog);
    p_geti(GL_TEXTURE_BINDING_2D, &t2d);
    p_geti(GL_SHADER_STORAGE_BUFFER_BINDING, &ssbo);
    p_getii(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &ssbo0);
    p_getiii(GL_SHADER_STORAGE_BUFFER_START, 0, &off);
    p_getiii(GL_SHADER_STORAGE_BUFFER_SIZE, 0, &sz);

    GLuint buf = 0;
    gl.GenBuffers(1, &buf);
    gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    gl.BufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)DesktopTexCodec::compressedSize(fmt, w, h), blocks, GL_STREAM_DRAW);
    GLuint dst = g_codec->createTexture2D((w + 3) & ~3, (h + 3) & ~3, dtImageFormat(fmt));
    g_codec->decode(fmt, buf, w, h, dst);

    gl.DeleteBuffers(1, &buf);
    gl.BindTexture(GL_TEXTURE_2D, (GLuint)t2d);
    gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, (GLuint)ssbo);
    if (ssbo0 && sz > 0) p_bbr(GL_SHADER_STORAGE_BUFFER, 0, ssbo0, (GLintptr)off, (GLsizeiptr)sz);
    else gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, (GLuint)ssbo0);
    gl.UseProgram((GLuint)prog);
    return dst;
}

// ASTC (blocks, w x h, footprint bw x bh) -> BCn (DtFormat) into `out`.
// Returns bytes written, or 0 on failure.
extern "C" __attribute__((visibility("hidden")))
size_t dtb_astc_to_bc(int bw, int bh, int srgb, int dtfmt,
                      const void* blocks, int w, int h,
                      void* out, size_t outCap) {
    if (!g_codec || !g_astc || !blocks || !out || dtfmt < 0 || dtfmt >= DT_FORMAT_COUNT) return 0;
    AstcFormat af;
    if (!astcFormatFromBlock(bw, bh, srgb != 0, af)) return 0;
    DtGL& gl = g_codec->gl;
    const DtFormat dst = (DtFormat)dtfmt;
    if (DesktopTexCodec::compressedSize(dst, w, h) > outCap) return 0;

    GLint prog = 0, at = 0, t2d = 0, ssbo = 0, ssbo0 = 0, pub = 0, img[6] = {0};
    GLint64 off = 0, sz = 0;
    p_geti(GL_CURRENT_PROGRAM, &prog);
    p_geti(GL_ACTIVE_TEXTURE, &at);
    p_geti(GL_PIXEL_UNPACK_BUFFER_BINDING, &pub);
    gl.ActiveTexture(GL_TEXTURE0);
    p_geti(GL_TEXTURE_BINDING_2D, &t2d);
    p_geti(GL_SHADER_STORAGE_BUFFER_BINDING, &ssbo);
    p_getii(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &ssbo0);
    p_getiii(GL_SHADER_STORAGE_BUFFER_START, 0, &off);
    p_getiii(GL_SHADER_STORAGE_BUFFER_SIZE, 0, &sz);
    imgSave(img);
    if (pub) gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);

    std::vector<uint8_t> bc;
    bool ok = g_astc->convertData(af, w, h, blocks, astcDataSize(af, w, h), dst, bc);

    if (pub) gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)pub);
    gl.BindImageTexture(0, (GLuint)img[0], img[1], (GLboolean)img[2], img[3],
                        (GLenum)img[4], img[0] ? (GLenum)img[5] : GL_RGBA8);
    gl.BindTexture(GL_TEXTURE_2D, (GLuint)t2d);
    gl.ActiveTexture((GLenum)at);
    gl.BindBuffer(GL_SHADER_STORAGE_BUFFER, (GLuint)ssbo);
    if (ssbo0 && sz > 0) p_bbr(GL_SHADER_STORAGE_BUFFER, 0, ssbo0, (GLintptr)off, (GLsizeiptr)sz);
    else gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, (GLuint)ssbo0);
    gl.UseProgram((GLuint)prog);

    if (!ok || bc.size() > outCap) return 0;
    std::memcpy(out, bc.data(), bc.size());
    return bc.size();
}

extern "C" __attribute__((visibility("hidden")))
void dtb_release(unsigned t) { if (g_codec && t) g_codec->gl.DeleteTextures(1, &t); }
