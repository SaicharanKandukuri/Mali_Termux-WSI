// gl_viewport_multiview.h
// Header-only: viewport/scissor helpers + OVR_multiview2 for OpenGL ES 3.0+
// Requires an active EGL/GLES 3.0 context.
#pragma once

#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <EGL/egl.h>
#include <cstring>
#include <vector>

namespace gl {

// ---------------------------------------------------------------
// Viewport
// ---------------------------------------------------------------
struct Viewport {
    GLint   x = 0, y = 0;
    GLsizei w = 0, h = 0;

    float aspect() const { return h > 0 ? float(w) / float(h) : 1.0f; }

    // Sets viewport + scissor (scissor avoids writing outside the region on clear)
    void apply(bool withScissor = true) const {
        glViewport(x, y, w, h);
        if (withScissor) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(x, y, w, h);
        }
    }

    static void resetScissor() { glDisable(GL_SCISSOR_TEST); }
};

// Splits a surface into two halves (side-by-side) for stereo fallback
inline void splitSideBySide(GLsizei totalW, GLsizei totalH, Viewport& left, Viewport& right) {
    left  = { 0,          0, totalW / 2,           totalH };
    right = { totalW / 2, 0, totalW - totalW / 2,  totalH };
}

// ---------------------------------------------------------------
// Extensions
// ---------------------------------------------------------------
inline bool hasExtension(const char* name) {
    const char* all = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (!all || !name) return false;
    const size_t len = std::strlen(name);
    for (const char* p = all; (p = std::strstr(p, name)); p += len) {
        const bool startOk = (p == all) || (p[-1] == ' ');
        const bool endOk   = (p[len] == ' ') || (p[len] == '\0');
        if (startOk && endOk) return true;
    }
    return false;
}

// ---------------------------------------------------------------
// Driver restrictions (Mali: errors seen in libGLES_mali.so)
// A multiview draw fails if any of these is active.
// ---------------------------------------------------------------
struct DrawState {
    bool tessellation      = false; // program with TCS/TES
    bool geometryShader    = false; // program with GS
    bool transformFeedback = false; // glBeginTransformFeedback active
    bool timerQueryActive  = false; // GL_TIME_ELAPSED_EXT active
};

inline bool multiviewDrawAllowed(const DrawState& s) {
    return !(s.tessellation || s.geometryShader ||
             s.transformFeedback || s.timerQueryActive);
}

// ---------------------------------------------------------------
// Multiview
// ---------------------------------------------------------------
struct Multiview {
    PFNGLFRAMEBUFFERTEXTUREMULTIVIEWOVRPROC fbTexMultiview = nullptr;
    PFNGLFRAMEBUFFERTEXTUREMULTISAMPLEMULTIVIEWOVRPROC fbTexMultiviewMS = nullptr;

    bool supported   = false;  // GL_OVR_multiview2
    bool msSupported = false;  // GL_OVR_multiview_multisampled_render_to_texture
    GLint maxViews   = 0;

    GLuint fbo        = 0;
    GLuint colorArray = 0;     // GL_TEXTURE_2D_ARRAY
    GLuint depthArray = 0;     // GL_TEXTURE_2D_ARRAY
    GLsizei width = 0, height = 0, numViews = 0;

    // Call once after context creation
    bool init() {
        supported = hasExtension("GL_OVR_multiview2");
        if (!supported) return false;

        fbTexMultiview = reinterpret_cast<PFNGLFRAMEBUFFERTEXTUREMULTIVIEWOVRPROC>(
            eglGetProcAddress("glFramebufferTextureMultiviewOVR"));
        if (!fbTexMultiview) { supported = false; return false; }

        msSupported = hasExtension("GL_OVR_multiview_multisampled_render_to_texture");
        if (msSupported) {
            fbTexMultiviewMS = reinterpret_cast<PFNGLFRAMEBUFFERTEXTUREMULTISAMPLEMULTIVIEWOVRPROC>(
                eglGetProcAddress("glFramebufferTextureMultisampleMultiviewOVR"));
            if (!fbTexMultiviewMS) msSupported = false;
        }

        glGetIntegerv(GL_MAX_VIEWS_OVR, &maxViews);
        return true;
    }

    // Creates an FBO with array textures (one layer per view). samples=0 => no MSAA.
    bool createTarget(GLsizei w, GLsizei h, GLsizei views, GLsizei samples = 0) {
        if (!supported || views < 1 || views > maxViews) return false;
        destroyTarget();
        width = w; height = h; numViews = views;

        glGenTextures(1, &colorArray);
        glBindTexture(GL_TEXTURE_2D_ARRAY, colorArray);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, w, h, views);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenTextures(1, &depthArray);
        glBindTexture(GL_TEXTURE_2D_ARRAY, depthArray);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH_COMPONENT24, w, h, views);

        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);

        auto attach = [&](GLsizei s) {
            if (s > 0 && msSupported) {
                fbTexMultiviewMS(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colorArray, 0, s, 0, views);
                fbTexMultiviewMS(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,  depthArray, 0, s, 0, views);
            } else {
                fbTexMultiview(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colorArray, 0, 0, views);
                fbTexMultiview(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,  depthArray, 0, 0, views);
            }
            return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        };

        // "OVR multiview extension is unsupported for this configuration":
        // if MSAA is rejected, retry without MSAA.
        bool ok = attach(samples);
        if (!ok && samples > 0) { glGetError(); ok = attach(0); }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!ok) destroyTarget();
        return ok;
    }

    // A single viewport applies to ALL views (same w x h)
    void begin() const {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        Viewport{ 0, 0, width, height }.apply(false);
    }

    void end() const { glBindFramebuffer(GL_FRAMEBUFFER, 0); }

    void destroyTarget() {
        if (fbo)        glDeleteFramebuffers(1, &fbo);
        if (colorArray) glDeleteTextures(1, &colorArray);
        if (depthArray) glDeleteTextures(1, &depthArray);
        fbo = colorArray = depthArray = 0;
        width = height = numViews = 0;
    }
};

// ---------------------------------------------------------------
// Shader helpers
// ---------------------------------------------------------------
// Vertex shader prefix (before the rest of the source, after #version 300 es)
//   #version 300 es
//   #extension GL_OVR_multiview2 : require
//   layout(num_views = 2) in;
//   uniform mat4 uViewProj[2];
//   void main() { gl_Position = uViewProj[gl_ViewID_OVR] * pos; }
inline std::vector<char> multiviewVertexHeader(int numViews) {
    std::vector<char> buf(256);
    std::snprintf(buf.data(), buf.size(),
        "#extension GL_OVR_multiview2 : require\n"
        "layout(num_views = %d) in;\n", numViews);
    return buf;
}

// A fragment shader using gl_ViewID_OVR needs
// "#extension GL_OVR_multiview2 : require" and highp precision on ViewID.

// ---------------------------------------------------------------
// Usage
// ---------------------------------------------------------------
//   glx::Multiview mv;
//   if (mv.init() && mv.createTarget(1440, 1600, 2)) {
//       mv.begin();
//       glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
//       // draw in a single pass; the shader picks the matrix with gl_ViewID_OVR
//       mv.end();
//       // sample from mv.colorArray (sampler2DArray) or blit/compose to display
//   } else {
//       // fallback: 2 passes with glx::splitSideBySide + Viewport::apply()
//   }

} // namespace glx
