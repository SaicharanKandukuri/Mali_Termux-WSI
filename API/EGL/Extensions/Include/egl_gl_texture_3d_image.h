/*
 * EGL_KHR_gl_texture_3D_image helper (header-only).
 *
 * Native path:   used when the driver advertises the extension.
 * Emulated path: copies one Z slice into a private 2D texture and wraps THAT
 *                in an EGLImage. This is NOT a real EGLImage sibling:
 *                  egl3d_pull()  3D slice -> image (after writing the 3D tex)
 *                  egl3d_push()  image -> 3D slice (after writing the image)
 *                The caller handles GPU synchronisation across contexts.
 *
 * Emulation needs: GLES 3.2, EGL_KHR_image_base, EGL_KHR_gl_texture_2D_image,
 * a sized internal format, and the source context current on this thread.
 * egl3d_push() additionally needs a color-renderable format.
 * Texture completeness is not validated exactly as the spec describes.
 * Pending GL errors are discarded by these functions.
 * GL entry points come from eglGetProcAddress (EGL 1.5 or
 * EGL_KHR_get_all_proc_addresses), so only -lEGL is needed.
 */
#ifndef EGL_GL_TEXTURE_3D_IMAGE_H
#define EGL_GL_TEXTURE_3D_IMAGE_H

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <stdint.h>
#include <string.h>

#ifndef EGL_GL_TEXTURE_3D_KHR
#define EGL_GL_TEXTURE_3D_KHR 0x30B2
#endif
#ifndef EGL_GL_TEXTURE_ZOFFSET_KHR
#define EGL_GL_TEXTURE_ZOFFSET_KHR 0x30BD
#endif

/* A loader must define EGL3D_PROC to return the DRIVER's entry points. */
#ifndef EGL3D_PROC
#define EGL3D_PROC(n) eglGetProcAddress(n)
#endif
#define EGL3D_FN(name) ((__typeof__(&name))EGL3D_PROC(#name))
#define EGL3D_GL(name) __typeof__(&name) p_##name = EGL3D_FN(name)

typedef struct {
    EGLDisplay  dpy;
    EGLContext  ctx;
    EGLImageKHR image;
    GLuint      src, shadow;            /* shadow == 0 means native path */
    GLint       level, z, width, height;
} egl3d_image;

static inline int egl3d_has_ext(EGLDisplay dpy, const char *name)
{
    const char *s = EGL3D_FN(eglQueryString)(dpy, EGL_EXTENSIONS);
    size_t n = strlen(name);
    while (s && (s = strstr(s, name))) {
        if (s[n] == ' ' || s[n] == '\0') return 1;
        s += n;
    }
    return 0;
}

/* Copy between the 3D slice and the shadow texture. */
static inline EGLint egl3d_copy(const egl3d_image *im, int to_3d)
{
    if (!im->shadow) return EGL_SUCCESS;      /* native: already shared */
    if (EGL3D_FN(eglGetCurrentContext)() != im->ctx) return EGL_BAD_MATCH;

    EGL3D_GL(glGetIntegerv); EGL3D_GL(glBindTexture); EGL3D_GL(glGetError);
    EGL3D_GL(glGetTexParameteriv); EGL3D_GL(glTexParameteri);
    EGL3D_GL(glCopyImageSubData); EGL3D_GL(glFlush);

    if (to_3d) {
        /* Not glCopyImageSubData: on Mali-G52 (r32p1) a 2D -> 3D copy with
         * dstZ = 1 was observed to land in slice 0. Go through a read FBO
         * instead (color-renderable formats only). */
        EGL3D_GL(glGenFramebuffers); EGL3D_GL(glBindFramebuffer);
        EGL3D_GL(glFramebufferTexture2D); EGL3D_GL(glCheckFramebufferStatus);
        EGL3D_GL(glCopyTexSubImage3D); EGL3D_GL(glDeleteFramebuffers);
        GLint old_fb = 0, old_tex = 0;
        GLuint fb = 0;
        p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_fb);
        p_glGetIntegerv(GL_TEXTURE_BINDING_3D, &old_tex);
        while (p_glGetError() != GL_NO_ERROR) {}

        p_glGenFramebuffers(1, &fb);
        p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
        p_glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                 GL_TEXTURE_2D, im->shadow, 0);
        int ok = p_glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (ok) {
            p_glBindTexture(GL_TEXTURE_3D, im->src);
            p_glCopyTexSubImage3D(GL_TEXTURE_3D, im->level, 0, 0, im->z,
                                  0, 0, im->width, im->height);
            ok = p_glGetError() == GL_NO_ERROR;
        }
        p_glBindTexture(GL_TEXTURE_3D, (GLuint)old_tex);
        p_glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_fb);
        p_glDeleteFramebuffers(1, &fb);
        p_glFlush();
        return ok ? EGL_SUCCESS : EGL_BAD_PARAMETER;
    }

    /* The source must be complete for glCopyImageSubData: narrow it to the
     * requested level for the duration of the copy, then restore. */
    static const GLenum names[4] = { GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL,
                                     GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER };
    const GLint temp[4] = { im->level, im->level, GL_NEAREST, GL_NEAREST };
    GLint saved[4], prev = 0;

    p_glGetIntegerv(GL_TEXTURE_BINDING_3D, &prev);
    p_glBindTexture(GL_TEXTURE_3D, im->src);
    for (int i = 0; i < 4; i++) {
        p_glGetTexParameteriv(GL_TEXTURE_3D, names[i], &saved[i]);
        p_glTexParameteri(GL_TEXTURE_3D, names[i], temp[i]);
    }
    while (p_glGetError() != GL_NO_ERROR) {}

    p_glCopyImageSubData(im->src, GL_TEXTURE_3D, im->level, 0, 0, im->z,
                         im->shadow, GL_TEXTURE_2D, 0, 0, 0, 0,
                         im->width, im->height, 1);
    GLenum err = p_glGetError();

    for (int i = 0; i < 4; i++)
        p_glTexParameteri(GL_TEXTURE_3D, names[i], saved[i]);
    p_glBindTexture(GL_TEXTURE_3D, (GLuint)prev);
    p_glFlush();
    return err == GL_NO_ERROR ? EGL_SUCCESS : EGL_BAD_PARAMETER;
}

static inline EGLint egl3d_pull(const egl3d_image *im) { return egl3d_copy(im, 0); }
static inline EGLint egl3d_push(const egl3d_image *im) { return egl3d_copy(im, 1); }

static inline void egl3d_destroy(egl3d_image *im)
{
    PFNEGLDESTROYIMAGEKHRPROC destroy =
        (PFNEGLDESTROYIMAGEKHRPROC)EGL3D_PROC("eglDestroyImageKHR");
    if (im->image != EGL_NO_IMAGE_KHR && destroy) destroy(im->dpy, im->image);
    /* The source context must be current to free the shadow texture. */
    if (im->shadow && EGL3D_FN(eglGetCurrentContext)() == im->ctx) {
        EGL3D_GL(glDeleteTextures);
        p_glDeleteTextures(1, &im->shadow);
    }
    memset(im, 0, sizeof *im);
}

/* Returns EGL_SUCCESS or an EGL error code (eglGetError cannot be set by us). */
static inline EGLint egl3d_create(EGLDisplay dpy, EGLContext ctx, GLuint tex,
                                  GLint level, GLint z, egl3d_image *out)
{
    memset(out, 0, sizeof *out);
    PFNEGLCREATEIMAGEKHRPROC create =
        (PFNEGLCREATEIMAGEKHRPROC)EGL3D_PROC("eglCreateImageKHR");
    if (!create) return EGL_BAD_ACCESS;
    EGLint version = 0;
    if (!EGL3D_FN(eglQueryString)(dpy, EGL_VENDOR)) {    /* EXTENSIONS works without a display */ EGL3D_FN(eglGetError)(); return EGL_BAD_DISPLAY; }
    if (ctx == EGL_NO_CONTEXT ||
        !EGL3D_FN(eglQueryContext)(dpy, ctx, EGL_CONTEXT_CLIENT_VERSION, &version)) {
        EGL3D_FN(eglGetError)();
        return EGL_BAD_CONTEXT;
    }
    out->dpy = dpy; out->ctx = ctx; out->src = tex;
    out->level = level; out->z = z;

#ifndef EGL3D_FORCE_EMULATION   /* define to skip the driver's native path */
    if (egl3d_has_ext(dpy, "EGL_KHR_gl_texture_3D_image")) {
        const EGLint a[] = { EGL_GL_TEXTURE_LEVEL_KHR, level,
                             EGL_GL_TEXTURE_ZOFFSET_KHR, z, EGL_NONE };
        out->image = create(dpy, ctx, EGL_GL_TEXTURE_3D_KHR,
                            (EGLClientBuffer)(uintptr_t)tex, a);
        return out->image != EGL_NO_IMAGE_KHR ? EGL_SUCCESS : EGL3D_FN(eglGetError)();
    }
#endif

    if (!egl3d_has_ext(dpy, "EGL_KHR_gl_texture_2D_image")) return EGL_BAD_ACCESS;
    if (ctx != EGL3D_FN(eglGetCurrentContext)() || dpy != EGL3D_FN(eglGetCurrentDisplay)())
        return EGL_BAD_MATCH;

    EGL3D_GL(glGetIntegerv); EGL3D_GL(glBindTexture); EGL3D_GL(glGetError);
    EGL3D_GL(glIsTexture); EGL3D_GL(glGetTexLevelParameteriv);
    EGL3D_GL(glGenTextures); EGL3D_GL(glTexStorage2D);
    EGL3D_GL(glTexParameteri); EGL3D_GL(glCopyImageSubData);
    if (!p_glCopyImageSubData || !p_glGetTexLevelParameteriv) return EGL_BAD_ACCESS;

    if (!tex || !p_glIsTexture(tex)) return EGL_BAD_PARAMETER;
    GLint max_size = 0, prev3d = 0, prev2d = 0, w = 0, h = 0, d = 0, fmt = 0;
    p_glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &max_size);
    if (level < 0 || level > 30 || (max_size >> level) == 0) return EGL_BAD_MATCH;
    if (z < 0) return EGL_BAD_PARAMETER;

    p_glGetIntegerv(GL_TEXTURE_BINDING_3D, &prev3d);
    while (p_glGetError() != GL_NO_ERROR) {}
    p_glBindTexture(GL_TEXTURE_3D, tex);
    if (p_glGetError() != GL_NO_ERROR) return EGL_BAD_PARAMETER; /* not 3D */
    p_glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_WIDTH, &w);
    p_glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_HEIGHT, &h);
    p_glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_DEPTH, &d);
    p_glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_INTERNAL_FORMAT, &fmt);

    /* Completeness rules of the spec, for mutable textures. */
    EGL3D_GL(glGetTexParameteriv);
    GLint immutable = 0, max_level = 0, red = 0;
    int complete = 1, others = 0, has_base = 1;
    p_glGetTexParameteriv(GL_TEXTURE_3D, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
    p_glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_RED_SIZE, &red);
    if (!immutable) {
        GLint bw = 0, bh = 0, bd = 0, bf = 0;
        p_glGetTexParameteriv(GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, &max_level);
        p_glGetTexLevelParameteriv(GL_TEXTURE_3D, 0, GL_TEXTURE_WIDTH, &bw);
        p_glGetTexLevelParameteriv(GL_TEXTURE_3D, 0, GL_TEXTURE_HEIGHT, &bh);
        p_glGetTexLevelParameteriv(GL_TEXTURE_3D, 0, GL_TEXTURE_DEPTH, &bd);
        p_glGetTexLevelParameteriv(GL_TEXTURE_3D, 0, GL_TEXTURE_INTERNAL_FORMAT, &bf);
        has_base = bw && bh && bd;
        for (int l = 1; (max_size >> l) != 0; l++) {
            GLint lw = 0, lh = 0, ld = 0, lf = 0;
            p_glGetTexLevelParameteriv(GL_TEXTURE_3D, l, GL_TEXTURE_WIDTH, &lw);
            p_glGetTexLevelParameteriv(GL_TEXTURE_3D, l, GL_TEXTURE_HEIGHT, &lh);
            p_glGetTexLevelParameteriv(GL_TEXTURE_3D, l, GL_TEXTURE_DEPTH, &ld);
            p_glGetTexLevelParameteriv(GL_TEXTURE_3D, l, GL_TEXTURE_INTERNAL_FORMAT, &lf);
            if (lw) others = 1;
            if (l <= max_level && ((bw >> (l - 1)) > 1 || (bh >> (l - 1)) > 1 ||
                                   (bd >> (l - 1)) > 1)) {
                if (lw != ((bw >> l) ? (bw >> l) : 1) || lh != ((bh >> l) ? (bh >> l) : 1) ||
                    ld != ((bd >> l) ? (bd >> l) : 1) || lf != bf)
                    complete = 0;
            }
        }
    }
    p_glBindTexture(GL_TEXTURE_3D, (GLuint)prev3d);
    while (p_glGetError() != GL_NO_ERROR) {}
    if (!has_base) return EGL_BAD_PARAMETER;
    if (!w || !h || !d) return EGL_BAD_MATCH;
    if (!complete && (level != 0 || others)) return EGL_BAD_PARAMETER;
    /* glTexStorage2D needs a sized format. */
    if (fmt == GL_RGBA && red == 8) fmt = GL_RGBA8;
    if (fmt == GL_RGB && red == 8) fmt = GL_RGB8;
    if (z >= d) return EGL_BAD_PARAMETER;
    out->width = w; out->height = h;

    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev2d);
    p_glGenTextures(1, &out->shadow);
    p_glBindTexture(GL_TEXTURE_2D, out->shadow);
    p_glTexStorage2D(GL_TEXTURE_2D, 1, (GLenum)fmt, w, h);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GLenum err = p_glGetError();
    p_glBindTexture(GL_TEXTURE_2D, (GLuint)prev2d);

    EGLint rc = err == GL_NO_ERROR ? egl3d_pull(out) : EGL_BAD_MATCH;
    if (rc == EGL_SUCCESS) {
        const EGLint a[] = { EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_NONE };
        out->image = create(dpy, ctx, EGL_GL_TEXTURE_2D_KHR,
                            (EGLClientBuffer)(uintptr_t)out->shadow, a);
        if (out->image == EGL_NO_IMAGE_KHR) rc = EGL3D_FN(eglGetError)();
    }
    if (rc != EGL_SUCCESS) egl3d_destroy(out);
    return rc;
}
#endif
