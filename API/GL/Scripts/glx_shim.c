/*
 * glx_shim.c - libGL.so.1: GLX 1.4 over EGL (our libEGL.so.1 shim) on Mali.
 *
 * Includes libGLESv2_shim.c: same trampolines gl* -> Mali (+ framebuffer 0), so
 * libGL.so.1 exports gl* functions as well, not just glX*.
 *
 * Build:  sh build_glx.sh          (requires libEGL.so.1 and gles_list.h already generated)
 * Run:    LD_LIBRARY_PATH=$PWD ./glx_application
 *
 * Context: Mali only has GLES. ES version is selected as follows:
 *   GLX_ES=1|2|3 (env)              -> forced
 *   glXCreateContextAttribsARB      -> ES profile (0x4): major 1/2/3; no profile: major>=3 => ES3
 *   glXCreateContext (legacy)       -> ES2 (upgraded to ES3 by EGL shim)
 * Desktop GL 1.x (glBegin/glEnd, display lists, glFrustum...) is emulated over GLES 1.1 in gl_compat.c;
 * run fixed-function applications with GLX_ES=1.
 */
#include <pthread.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#include <xcb/dri3.h>
#include <xcb/damage.h>
#include <xcb/xfixes.h>
#include <xcb/shm.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>
#include <time.h>

#include "../../Vulkan/Include/shim_dl.h"

static unsigned long shim_p_draw, shim_p_draw_t[12], shim_p_use, shim_p_use_native, shim_p_clear, shim_p_texbuf, shim_p_bindfb, shim_p_bindfb_dup, shim_p_texsub, shim_p_texsub_bytes, shim_p_bufdata, shim_p_delbuf, shim_p_membar;
static double shim_p_t0, shim_p_last_enter, shim_p_frame_ms, shim_p_swap_ms;
static unsigned long shim_p_frames, shim_p_total_frames;
static int shim_p_on(void);
static double shim_p_now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}
static int shim_p_on(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("SHIM_PROF"); v = e && e[0] == '1'; }
    return v;
}
static void shim_p_swap_begin(double* enter) {
    if (!shim_p_on()) { *enter = 0; return; }
    double now = shim_p_now_ms();
    if (!shim_p_t0) { shim_p_t0 = now; shim_p_last_enter = now; }
    if (shim_p_last_enter > 0) shim_p_frame_ms += now - shim_p_last_enter;
    shim_p_last_enter = now;
    *enter = now;
}
static void shim_p_swap_end(double enter) {
    if (!shim_p_on() || enter <= 0) return;
    double now = shim_p_now_ms();
    shim_p_swap_ms += now - enter;
    shim_p_frames++;
    shim_p_total_frames++;
    if (now - shim_p_t0 >= 1000.0) {
        double secs = (now - shim_p_t0) / 1000.0;
        double n = shim_p_frames ? (double)shim_p_frames : 1.0;
        fprintf(stderr, "[prof] fps=%.1f frame=%.2fms swap=%.2fms draw=%.1f [%.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f] use=%.1f/%.1f clear=%.1f bindfb=%.1f/dup%.1f texbuf=%.1f texsub=%.1f/%.1fKB bufdata=%.1f delbuf=%.1f membar=%.1f/frame\n",
                shim_p_frames / secs, shim_p_frame_ms / n, shim_p_swap_ms / n,
                shim_p_draw / n,
                shim_p_draw_t[0]/n, shim_p_draw_t[1]/n, shim_p_draw_t[2]/n, shim_p_draw_t[3]/n,
                shim_p_draw_t[4]/n, shim_p_draw_t[5]/n, shim_p_draw_t[6]/n, shim_p_draw_t[7]/n,
                shim_p_draw_t[8]/n, shim_p_draw_t[9]/n, shim_p_draw_t[10]/n, shim_p_draw_t[11]/n,
                shim_p_use / n, shim_p_use_native / n, shim_p_clear / n, shim_p_bindfb / n, shim_p_bindfb_dup / n,
                shim_p_texbuf / n, shim_p_texsub / n, shim_p_texsub_bytes / 1024.0 / n,
                shim_p_bufdata / n, shim_p_delbuf / n, shim_p_membar / n);
        shim_p_draw = shim_p_use = shim_p_use_native = shim_p_clear = shim_p_texbuf = shim_p_bindfb = shim_p_bindfb_dup = 0;
        { const char* tfn = getenv("SHIM_TOTAL_FILE");
          if (tfn) { FILE* tf = fopen(tfn, "w"); if (tf) { fprintf(tf, "%lu\n", shim_p_total_frames); fclose(tf); } } }
        shim_p_texsub = shim_p_texsub_bytes = shim_p_bufdata = shim_p_delbuf = shim_p_membar = 0;
        for (int i = 0; i < 12; i++) shim_p_draw_t[i] = 0;
        shim_p_frames = 0; shim_p_frame_ms = shim_p_swap_ms = 0;
        shim_p_t0 = now; shim_p_last_enter = now;
    }
}

/* Functions overridden by gl_compat.c / gl_es_emul.c / gl_desktop_ext.c (wrapper with display list recording / GL_FRONT_AND_BACK)
   that Mali already exports: their trampolines get an alternative name, pointer p_<name> remains. */
#define glBlendFunc                glx_ovr_glBlendFunc
#define glBlendFuncSeparate        glx_ovr_glBlendFuncSeparate
#define glBlendFunci               glx_ovr_glBlendFunci  
#define glBlendEquation            glx_ovr_glBlendEquation
#define glBlendEquationSeparate    glx_ovr_glBlendEquationSeparate
#define glBlendColor               glx_ovr_glBlendColor
#define glUseProgram               glx_ovr_glUseProgram
#define glUniform1i                glx_ovr_glUniform1i
#define glUniform1iv               glx_ovr_glUniform1iv
#define glGetUniformLocation       glx_ovr_glGetUniformLocation
#define glDeleteProgram            glx_ovr_glDeleteProgram

#define glNormal3f                 glx_ovr_glNormal3f
#define glColor4f                  glx_ovr_glColor4f
#define glColor4ub                 glx_ovr_glColor4ub
#define glMaterialfv               glx_ovr_glMaterialfv
#define glMaterialf                glx_ovr_glMaterialf
#define glLightfv                  glx_ovr_glLightfv
#define glLightf                   glx_ovr_glLightf
#define glShadeModel               glx_ovr_glShadeModel
#define glFrontFace                glx_ovr_glFrontFace
#define glEnable                   glx_ovr_glEnable
#define glDisable                  glx_ovr_glDisable
#define glBindTexture              glx_ovr_glBindTexture
#define glPushMatrix               glx_ovr_glPushMatrix
#define glPopMatrix                glx_ovr_glPopMatrix
#define glLoadIdentity             glx_ovr_glLoadIdentity
#define glTranslatef               glx_ovr_glTranslatef
#define glScalef                   glx_ovr_glScalef
#define glRotatef                  glx_ovr_glRotatef
#define glMultMatrixf              glx_ovr_glMultMatrixf
#define glGetIntegerv              glx_ovr_glGetIntegerv
#define glGetStringi               glx_ovr_glGetStringi
#define glGetString                glx_ovr_glGetString
#define glShaderSource             glx_ovr_glShaderSource
#define glGetShaderiv              glx_ovr_glGetShaderiv
#define glGetShaderSource          glx_ovr_glGetShaderSource
#define glCompressedTexImage2D     glx_ovr_glCompressedTexImage2D
#define glCompressedTexSubImage2D  glx_ovr_glCompressedTexSubImage2D
#define glCompressedTexImage3D     glx_ovr_glCompressedTexImage3D
#define glCompressedTexSubImage3D  glx_ovr_glCompressedTexSubImage3D
#define glFlush                    glx_ovr_glFlush
#define glFinish                   glx_ovr_glFinish
#define glCompileShader            glx_ovr_glCompileShader
#define glDeleteShader             glx_ovr_glDeleteShader
#define glTexParameteri            glx_ovr_glTexParameteri
#define glTexParameterf            glx_ovr_glTexParameterf
#define glTexParameteriv           glx_ovr_glTexParameteriv
#define glTexParameterfv           glx_ovr_glTexParameterfv
#define glGetTexParameteriv        glx_ovr_glGetTexParameteriv
#define glGetTexParameterfv        glx_ovr_glGetTexParameterfv
#define glGenerateMipmap           glx_ovr_glGenerateMipmap
#define glGetTexLevelParameteriv   glx_ovr_glGetTexLevelParameteriv
#define glGetTexLevelParameterfv   glx_ovr_glGetTexLevelParameterfv
#define glIsEnabled                glx_ovr_glIsEnabled
#define glLogicOp                  glx_ovr_glLogicOp
#define glDrawArrays               glx_ovr_glDrawArrays
#define glDrawElements             glx_ovr_glDrawElements
#define glTexImage2D               glx_ovr_glTexImage2D
#define glTexSubImage2D            glx_ovr_glTexSubImage2D
#define glTexSubImage3D            glx_ovr_glTexSubImage3D
#define glAttachShader             glx_ovr_glAttachShader
#define glDetachShader             glx_ovr_glDetachShader
#define glLinkProgram              glx_ovr_glLinkProgram
#define glBindTransformFeedback    glx_ovr_glBindTransformFeedback
#define glBeginTransformFeedback   glx_ovr_glBeginTransformFeedback
#define glEndTransformFeedback     glx_ovr_glEndTransformFeedback
#define glGetFramebufferAttachmentParameteriv glx_ovr_glGetFramebufferAttachmentParameteriv
#define glGetInternalformativ      glx_ovr_glGetInternalformativ
#define glBindBufferBase           glx_ovr_glBindBufferBase
#define glBindBufferRange          glx_ovr_glBindBufferRange
#define glDrawBuffers              glx_ovr_glDrawBuffers
#define glVertexPointer   glx_ovr_glVertexPointer
#define glColorPointer    glx_ovr_glColorPointer
#define glTexCoordPointer glx_ovr_glTexCoordPointer
#define glNormalPointer   glx_ovr_glNormalPointer
#define glShaderBinary glx_ovr_glShaderBinary
#define glBindBuffer glx_ovr_glBindBuffer
#define glBindFramebuffer glx_ovr_glBindFramebuffer
#define glViewport glx_ovr_glViewport
#define glDrawArraysInstanced     glx_ovr_glDrawArraysInstanced
#define glDrawElementsInstanced   glx_ovr_glDrawElementsInstanced
#define glDrawArraysIndirect      glx_ovr_glDrawArraysIndirect
#define glDrawElementsIndirect    glx_ovr_glDrawElementsIndirect
#define glDrawElementsBaseVertex  glx_ovr_glDrawElementsBaseVertex
#define glDispatchCompute         glx_ovr_glDispatchCompute
#define glDispatchComputeIndirect glx_ovr_glDispatchComputeIndirect

#include "libGLESv2_shim.c"

#undef glBindFramebuffer
#undef glViewport
#undef glBindBuffer
#undef glShaderBinary
#undef glVertexPointer
#undef glColorPointer
#undef glTexCoordPointer
#undef glNormalPointer
#undef glDrawBuffers
#undef glBindBufferRange
#undef glBindBufferBase
#undef glGetInternalformativ
#undef glGetFramebufferAttachmentParameteriv
#undef glEndTransformFeedback
#undef glBeginTransformFeedback
#undef glBindTransformFeedback
#undef glBlendFunci
#undef glLinkProgram
#undef glDetachShader
#undef glAttachShader
#undef glTexSubImage2D
#undef glTexSubImage3D
#undef glTexImage2D
#undef glDrawElements
#undef glDrawArrays
#undef glDrawElementsBaseVertex
#undef glDispatchCompute
#undef glDispatchComputeIndirect
#undef glDrawElementsIndirect
#undef glDrawArraysIndirect
#undef glDrawElementsInstanced
#undef glDrawArraysInstanced
#undef glLogicOp
#undef glIsEnabled
#undef glGetTexLevelParameterfv
#undef glGetTexLevelParameteriv
#undef glGenerateMipmap
#undef glGetTexParameterfv
#undef glGetTexParameteriv
#undef glTexParameterfv
#undef glTexParameteriv
#undef glTexParameterf
#undef glTexParameteri
#undef glCompileShader
#undef glDeleteShader
#undef glFinish
#undef glFlush
#undef glCompressedTexSubImage3D
#undef glCompressedTexImage3D
#undef glCompressedTexSubImage2D
#undef glCompressedTexImage2D
#undef glGetShaderSource
#undef glGetShaderiv
#undef glShaderSource
#undef glGetString
#undef glGetStringi
#undef glGetIntegerv
#undef glMultMatrixf
#undef glRotatef
#undef glScalef
#undef glTranslatef
#undef glLoadIdentity
#undef glPopMatrix
#undef glPushMatrix
#undef glBindTexture
#undef glDisable
#undef glEnable
#undef glFrontFace
#undef glShadeModel
#undef glLightf
#undef glLightfv
#undef glMaterialf
#undef glMaterialfv
#undef glColor4ub
#undef glColor4f
#undef glNormal3f
#undef glDeleteProgram
#undef glUseProgram
#undef glUniform1i
#undef glUniform1iv
#undef glGetUniformLocation
#undef glBlendColor
#undef glBlendEquationSeparate
#undef glBlendEquation
#undef glBlendFuncSeparate
#undef glBlendFunc

#define GLX_EXPORT __attribute__((visibility("default")))

/* ---------- Debug Logging Helper ---------- */
static inline int glx_debug_enabled(void) {
    const char* env_gl = getenv("GL_DEBUG");
    const char* env_mali = getenv("MALI_DEBUG");
    const char* env_egl = getenv("EGL_DEBUG");
    return (env_gl && env_gl[0] != '0') || 
           (env_mali && env_mali[0] != '0') || 
           (env_egl && env_egl[0] != '0');
}

/* ---------- EGL (resolved from libEGL.so.1) ---------- */
extern void*    eglGetDisplay(void*);
extern unsigned eglInitialize(void*, int*, int*);
extern unsigned eglBindAPI(unsigned);
extern unsigned eglChooseConfig(void*, const int*, void**, int, int*);
extern unsigned eglGetConfigs(void*, void**, int, int*);
extern unsigned eglGetConfigAttrib(void*, void*, int, int*);
extern void*    eglCreateContext(void*, void*, void*, const int*);
extern unsigned eglDestroyContext(void*, void*);
extern unsigned eglMakeCurrent(void*, void*, void*, void*);
extern void*    eglCreateWindowSurface(void*, void*, unsigned long, const int*);
extern void*    eglCreatePbufferSurface(void*, void*, const int*);
extern unsigned eglDestroySurface(void*, void*);
extern unsigned eglSwapBuffers(void*, void*);
extern unsigned eglSwapInterval(void*, int);
extern unsigned eglQuerySurface(void*, void*, int, int*);
extern unsigned eglWaitClient(void);
extern void*    eglGetProcAddress(const char*);
extern int      eglGetError(void);
extern void*    eglCreateImageKHR(void*, void*, unsigned, void*, const int*);
extern unsigned eglDestroyImageKHR(void*, void*);

typedef unsigned long glx_xid;
typedef struct { void* ectx; void* cfg; int ver; int want4; int want_ver; int es_native;
                 int profile_mask; int flags; int from_egl;
                 int robust; int reset;
                 unsigned shim_fb_draw_d, shim_fb_draw_a, shim_fb_read_d, shim_fb_read_a;
                 unsigned shim_fb_draw_dg, shim_fb_draw_ag, shim_fb_read_dg, shim_fb_read_ag;
                 unsigned long shim_fetch_epoch;
                 unsigned long shim_id;
                 void* shim_es_state; } glx_ctx;   /* reset: 0 = NO_RESET, 0x31BF = LOSE_CONTEXT */
typedef struct { void* visual; unsigned long visualid; int screen, depth, cls;
                 unsigned long red_mask, green_mask, blue_mask;
                 int colormap_size, bits_per_rgb; } glx_xvi;      /* = XVisualInfo */

#define GLX_MAX_FBCONFIGS 512
#define GLX_GLX_WINDOW_BIT 0x00000001
#define GLX_GLX_PIXMAP_BIT 0x00000002
#define GLX_GLX_PBUFFER_BIT 0x00000004

/* A GLXFBConfig is not an EGLConfig: one EGLConfig can back both a root
 * (depth-24) and an ARGB32 (depth-32) GLXFBConfig, with different X visuals.
 * Keep the real EGLConfig and the GLX-visible identity separate. */
typedef struct glx_fbconfig {
    void* egl_config;
    int id;                         /* GLX_FBCONFIG_ID */
    int egl_id;
    int red_size, green_size, blue_size, alpha_size;
    int depth_size, stencil_size;
    int sample_buffers, samples;
    int doublebuffer, stereo;
    int visual_id, visual_depth;
    int x_renderable;
    int drawable_type;
    int bind_rgb, bind_rgba, bind_mipmap;
    int texture_targets;
    int y_inverted;
    int is_argb;
} glx_fbconfig;

static pthread_mutex_t glx_mu = PTHREAD_MUTEX_INITIALIZER;
static void* glx_edpy;
static void* glx_xdpy;
static void* glx_last_cfg;                    /* last configuration selected by glXChooseVisual */
static unsigned long glx_root_masks[3] = {0xff0000, 0xff00, 0xff};
static unsigned long glx_argb_masks[3] = {0xff0000, 0xff00, 0xff};
static glx_fbconfig glx_cfgs[GLX_MAX_FBCONFIGS];
static int glx_ncfgs;
static int glx_cfgs_ready;
static void* glx_cfgs_edpy;
static void* glx_cfgs_xdpy;


static int glx_swap_interval = 1;                        /* current drawable interval */

#define GLX_VMAP_N 16
static struct { unsigned long vid; void* cfg; } glx_vmap[GLX_VMAP_N];
static int glx_vmap_next;
static glx_fbconfig* glx_cfg_for_visual(unsigned long vid, int need_drawable);

static void glx_vmap_put(unsigned long vid, void* cfg) {
    pthread_mutex_lock(&glx_mu);
    int k = -1;
    for (int i = 0; i < GLX_VMAP_N; i++)
        if (glx_vmap[i].vid == vid) { k = i; break; }
    if (k < 0) { k = glx_vmap_next; glx_vmap_next = (k + 1) % GLX_VMAP_N; }
    glx_vmap[k].vid = vid; glx_vmap[k].cfg = cfg;
    glx_last_cfg = cfg;
    pthread_mutex_unlock(&glx_mu);
}

static void* glx_vmap_get(unsigned long vid) {
    void* c = NULL;
    int found = 0;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < GLX_VMAP_N && vid; i++)
        if (glx_vmap[i].vid == vid) { c = glx_vmap[i].cfg; found = 1; break; }
    if (!found) c = glx_last_cfg;          /* fallback actual */
    pthread_mutex_unlock(&glx_mu);
    if (!found && vid) {
        glx_fbconfig* vc = glx_cfg_for_visual(vid, 0);
        if (vc) c = vc;
    }
    return c;
}

typedef struct {
    glx_xid id;
    void* surf;
    void* cfg;              /* GLXFBConfig wrapper used to create the surface */
    int is_pix, is_pb, w, h, depth;
    unsigned gc;
    int swap_interval;      /* requested 0/1 (GLX max interval is 1) */
    int swap_applied;       /* last value pushed to EGL for this surface */
    int preserved;          /* GLX_PRESERVED_CONTENTS */
    int largest;            /* GLX_LARGEST_PBUFFER */
    double last_swap;       /* CLOCK_MONOTONIC seconds, 0 = never swapped */
} glx_surf;
static glx_surf glx_surfs[64];
static glx_xid glx_next_pb = 0x7e000000UL;
static __thread struct { glx_ctx* ctx; glx_xid draw, read; void* dpy; int is_pix; void* rt; } T_glx;
static int glx_fbattr(void* ed, void* cfg, int attr, int* v);
static int glx_tfp_enabled(void);

/* Framebuffer-name generations: deleted names can be reused by the driver
 * while another context still has the old numeric id cached. */
static unsigned glx_fbo_gens[65536];
static unsigned glx_fbo_gen_next = 1;
static unsigned glx_fbo_gen_of(unsigned id) {
    return id < 65536 ? glx_fbo_gens[id] : 0;
}
static void glx_fbo_note_new(unsigned id) {
    if (id && id < 65536) glx_fbo_gens[id] = ++glx_fbo_gen_next;
}

static int glx_tfp_internal_upload;
static int glx_depth_clamp;
static void cc_apply(void);
static void glx_tfp_pre_draw(void);
static void glx_tfp_texture_respecified(unsigned tex);
static void glx_tfp_texture_deleted(unsigned tex);

#include "../Include/glx_autoes.h"  
#include "gl_compat.c"      
#define glNamedRenderbufferStorage glx_ovr_glNamedRenderbufferStorage
#define glNamedRenderbufferStorageMultisample glx_ovr_glNamedRenderbufferStorageMultisample
#include "gl_es_emul.c"     
#undef glNamedRenderbufferStorage
#undef glNamedRenderbufferStorageMultisample
#include "gl_drawlog.c"
#include "gl_atlasdump.c"
#include "gl_desktop_ext.c" 
#include "gl_clipdist.c"
#define GL_ALIAS_IMPL
#define g_mali_handle G_mali
#define glRenderbufferStorageEXT glx_ovr_glRenderbufferStorageEXT
#include "../Include/gl_alias.h"       /* core->OES->EXT->KHR, glMapBuffer, glDrawBuffer, TexGen */
#undef glRenderbufferStorageEXT

static void (*glx_real_renderbuffer_storage)(unsigned, unsigned, int, int);
static void (*glx_real_renderbuffer_storage_oes)(unsigned, unsigned, int, int);
static void (*glx_real_renderbuffer_storage_ms)(unsigned, int, unsigned, int, int);
static void (*glx_real_renderbuffer_storage_ms_ext)(unsigned, int, unsigned, int, int);
static pthread_once_t glx_renderbuffer_once = PTHREAD_ONCE_INIT;
static void (*glx_real_ts2_mem)(unsigned, int, unsigned, int, int);
static void (*glx_real_ts3_mem)(unsigned, int, unsigned, int, int, int);
static void (*glx_real_bd_mem)(unsigned, long, const void*, unsigned);
static void glx_ts2_mem_hook(unsigned t, int l, unsigned f, int w, int h) {
    typedef void (*TS_GI)(unsigned, int*);
    static TS_GI gi;
    if (!gi) gi = (TS_GI)dlsym(G_mali, "glGetIntegerv");
    int tex = 0;
    unsigned bp = tv_bind_pname(t);
    if (gi && bp) gi(bp, &tex);
    { const char* e = getenv("GLX_MEMLOG"); if (e && e[0] && e[0] != '0') fprintf(stderr, "[mem] storage2d tex=%d tgt=0x%x lvl=%d %dx%d ifmt=0x%x rss=%ld\n", tex, t, l, w, h, f, pf_rss_kb()); }
    if (tex) tv_set((unsigned)tex, t, f, l, w, h, 1);
    if (ts_get_limit() > 0 && t == 0x0DE1 && tex) ts_prepare(t, (unsigned)tex, f, &l, &w, &h);
    if (glx_real_ts2_mem) glx_real_ts2_mem(t, l, gl_map_es_storage_format(f), w, h);
}
static void glx_ts3_mem_hook(unsigned t, int l, unsigned f, int w, int h, int d) {
    typedef void (*TS_GI)(unsigned, int*);
    static TS_GI gi;
    if (!gi) gi = (TS_GI)dlsym(G_mali, "glGetIntegerv");
    int tex = 0; unsigned bp = tv_bind_pname(t);
    if (gi && bp) gi(bp, &tex);
    { const char* e = getenv("GLX_MEMLOG"); if (e && e[0] && e[0] != '0') fprintf(stderr, "[mem] storage3d tex=%d tgt=0x%x lvl=%d %dx%dx%d ifmt=0x%x rss=%ld\n", tex, t, l, w, h, d, f, pf_rss_kb()); }
    if (tex) tv_set((unsigned)tex, t, f, l, w, h, d);
    if (glx_real_ts3_mem) glx_real_ts3_mem(t, l, gl_map_es_storage_format(f), w, h, d);
}
/* CPU shadow updates use the Zink indirect-resource shadow/readback pattern
 * (src/gallium/drivers/zink/zink_draw.cpp:103,866;
 * src/gallium/drivers/zink/zink_batch.c:1005): always forward driver storage
 * changes and use driver readback whenever cached contents are unknown. */
static void glx_bd_mem_hook(unsigned tgt, long sz, const void* d, unsigned u) {
    if (shim_p_on()) shim_p_bufdata++;
    unsigned bid = glx_bound_id_for_target(tgt);
    if (bid && glx_buffer_is_immutable(bid)) return;  /* immutable store */
    if (bid) {
        glx_buf_touch(bid);
        glx_buf_note_target(bid, tgt);
        glx_buf_fresh_clear(bid);
    }
    if (tgt == 0x90D2 && bid) glx_ssbo_buf_mark(bid);
    ml_buffer("bufferdata", tgt, sz, u);
    glx_shadow_buffer_data(tgt, sz, d, u);
    if (glx_real_bd_mem) glx_real_bd_mem(tgt, sz, d, u);
}
static void (*glx_real_bsd_mem)(unsigned, long, long, const void*);
static void glx_bsd_mem_hook(unsigned tgt, long off, long sz, const void* d) {
    glx_fresh_reset_bound(tgt);
    glx_shadow_buffer_sub_data(tgt, off, sz, d);
    if (glx_real_bsd_mem) glx_real_bsd_mem(tgt, off, sz, d);
}
static void* (*glx_real_map_range)(unsigned, long, long, unsigned);
static void* glx_map_range_hook(unsigned tgt, long off, long len, unsigned acc) {
    glx_fresh_reset_bound(tgt);
    void* p = glx_real_map_range ? glx_real_map_range(tgt, off, len, acc) : NULL;
    if (p) glx_shadow_buffer_mapped(tgt, (acc & 0x0002u) != 0);
    return p;
}
static void* (*glx_real_map_oes)(unsigned, unsigned);
static void* glx_map_oes_hook(unsigned tgt, unsigned acc) {
    glx_fresh_reset_bound(tgt);
    void* p = glx_real_map_oes ? glx_real_map_oes(tgt, acc) : NULL;
    if (p) glx_shadow_buffer_mapped(tgt, acc != 0x88B8u);
    return p;
}
static unsigned char (*glx_real_unmap)(unsigned);
static unsigned char glx_unmap_hook(unsigned tgt) {
    unsigned char r = glx_real_unmap ? glx_real_unmap(tgt) : 0;
    glx_shadow_buffer_unmapped(tgt);
    return r;
}
static void (*glx_real_bstorage)(unsigned, long, const void*, unsigned);
static void glx_bstorage_hook(unsigned tgt, long sz, const void* d, unsigned fl) {
    glx_fresh_reset_bound(tgt);
    unsigned id = glx_bound_id_for_target(tgt);
    if (id && glx_buffer_is_immutable(id)) return;    /* immutable store */
    if (glx_real_bstorage) glx_real_bstorage(tgt, sz, d, fl);
    if (id) glx_shadow_named_storage(id, sz, d, fl);
    else if (tgt == 0x90D2 && glx_cur_ssbo_bound) glx_shadow_named_storage(glx_cur_ssbo_bound, sz, d, fl);
}
static void (*glx_real_copybuf)(unsigned, unsigned, long, long, long);
static void glx_copybuf_hook(unsigned r, unsigned w, long ro, long wo, long sz) {
    glx_fresh_reset_bound(r);
    glx_fresh_reset_bound(w);
    if (glx_real_copybuf) glx_real_copybuf(r, w, ro, wo, sz);
    unsigned wid = glx_bound_id_for_target(w);
    if (wid) glx_shadow_named_invalidate(wid);
    xs_note_gpu_write();
}
static void (*glx_real_gbp)(unsigned, unsigned, int*);
static void glx_gbp_hook(unsigned tgt, unsigned pname, int* v) {
    glx_fresh_reset_bound(tgt);
    if (glx_real_gbp) glx_real_gbp(tgt, pname, v);
}
static void (*glx_real_gbp64)(unsigned, unsigned, long long*);
static void glx_gbp64_hook(unsigned tgt, unsigned pname, long long* v) {
    glx_fresh_reset_bound(tgt);
    if (glx_real_gbp64) glx_real_gbp64(tgt, pname, v);
}
static unsigned char (*glx_real_isbuf)(unsigned);
static unsigned char glx_isbuf_hook(unsigned id) {
    if (glx_buf_name_hidden(id)) return 0;
    return glx_real_isbuf ? glx_real_isbuf(id) : 0;
}

/* Active texture shadow for glBindTextures/img helpers. */
static void (*glx_real_active_tex)(unsigned);
static void glx_active_tex_hook(unsigned tex) {
    if (glx_real_active_tex) glx_real_active_tex(tex);
    xs_state_set_active(tex);
}
/* Buffer deletions invalidate cached TEXTURE_BUFFER attachments. */
static void (*glx_real_del_buf)(int, const unsigned*);
static void glx_del_buf_hook(int n, const unsigned* ids) {
    if (shim_p_on()) shim_p_delbuf += (unsigned long)n;
    if (!ids || n <= 0) return;
    unsigned real[64];
    int nr = 0;
    for (int i = 0; i < n; i++) {
        unsigned id = ids[i];
        if (!id) continue;
        glx_buf_deleted_notify(id);
        if (glx_bpool_retire(id)) {
            /* Keep the driver object + cached texture-buffer attachment alive;
             * GL-visible bind points and shadow metadata are cleared now. */
            xs_unbind_slots(1, &id);
            glx_shadow_buffers_deleted(1, &id);
            glx_buf_fresh_clear(id);
            continue;
        }
        glx_shadow_buffers_deleted(1, &id);
        xs_forget_buffers(1, &id);
        glx_bpool_drop_state(id);
        real[nr++] = id;
        if (nr == 64) {
            if (glx_real_del_buf) glx_real_del_buf(nr, real);
            nr = 0;
        }
    }
    if (nr && glx_real_del_buf) glx_real_del_buf(nr, real);
}
static void (*glx_real_ti3)(unsigned, int, int, int, int, int, int, unsigned, unsigned, const void*);
static void glx_ti3_hook(unsigned t, int l, int ifmt, int w, int h, int d, int b, unsigned f, unsigned ty, const void* px) {
    typedef void (*TS_GI)(unsigned, int*);
    static TS_GI gi;
    if (!gi) gi = (TS_GI)dlsym(G_mali, "glGetIntegerv");
    int tex = 0; unsigned bp = tv_bind_pname(t);
    if (gi && bp) gi(bp, &tex);
    { const char* e = getenv("GLX_MEMLOG"); if (e && e[0] && e[0] != '0') fprintf(stderr, "[mem] tex3d tex=%d tgt=0x%x lvl=%d %dx%dx%d ifmt=0x%x fmt=0x%x ty=0x%x p=%d rss=%ld\n", tex, t, l, w, h, d, (unsigned)ifmt, f, ty, px != NULL, pf_rss_kb()); }
    if (tex) tv_set((unsigned)tex, t, (unsigned)ifmt, l + 1, w, h, d);
    if (glx_real_ti3) glx_real_ti3(t, l, ifmt, w, h, d, b, f, ty, px);
}
static void (*glx_real_fbt2)(unsigned, unsigned, unsigned, unsigned, int);
static void (*glx_real_fbtl)(unsigned, unsigned, unsigned, int, int);
static void (*glx_real_fbt)(unsigned, unsigned, unsigned, int);
static void (*glx_real_deltex)(int, const unsigned*);
static int glx_tvdbg_n;
static void glx_fbt2_hook(unsigned t, unsigned a, unsigned tt, unsigned tex, int lv) {
    glx_fb_flush_pending();
    if (tex) tv_sync_views_for(tv_orig(tex));
    if (tex) { unsigned nt = tex; int nl = lv; if (tv_tr_fb2(&nt, &tt, &nl)) { const char* tve = getenv("GLX_TEXVIEW"); if (tve && tve[0] && tve[0] != '0' && glx_tvdbg_n++ < 60) fprintf(stderr, "[tvfb] fbt2 view=%u -> orig=%u lv=%d\n", tex, nt, nl); tex = nt; lv = nl; } }
    mrt_fbo_attach_tex(t, a, 1, tt, tex, lv, 0);
    if (mrt_att_shadow(a)) return;
    if (glx_real_fbt2) glx_real_fbt2(t, a, tt, tex, lv);
}
static void glx_fbtl_hook(unsigned t, unsigned a, unsigned tex, int lv, int layer) {
    glx_fb_flush_pending();
    if (tex) tv_sync_views_for(tv_orig(tex));
    if (tex) { unsigned nt = tex; int nl = lv, nla = layer; if (tv_tr_fbl(&nt, &nl, &nla)) { const char* tve = getenv("GLX_TEXVIEW"); if (tve && tve[0] && tve[0] != '0' && glx_tvdbg_n++ < 60) fprintf(stderr, "[tvfb] fbtl view=%u -> orig=%u lv=%d layer=%d\n", tex, nt, nl, nla); tex = nt; lv = nl; layer = nla; } }
    mrt_fbo_attach_tex(t, a, 2, 0, tex, lv, layer);
    if (mrt_att_shadow(a)) return;
    if (glx_real_fbtl) glx_real_fbtl(t, a, tex, lv, layer);
}
static void glx_fbt_hook(unsigned t, unsigned a, unsigned tex, int lv) {
    glx_fb_flush_pending();
    if (tex) tv_sync_views_for(tv_orig(tex));
    if (tex) { unsigned nt = tex; int nl = lv; if (tv_tr_fb2(&nt, NULL, &nl)) { const char* tve = getenv("GLX_TEXVIEW"); if (tve && tve[0] && tve[0] != '0' && glx_tvdbg_n++ < 60) fprintf(stderr, "[tvfb] fbt view=%u -> orig=%u lv=%d\n", tex, nt, nl); tex = nt; lv = nl; } }
    mrt_fbo_attach_tex(t, a, 3, 0x0DE1, tex, lv, 0);
    if (mrt_att_shadow(a)) return;
    if (glx_real_fbt) glx_real_fbt(t, a, tex, lv);
}
static void (*glx_real_fbr)(unsigned, unsigned, unsigned, unsigned);
static void glx_fbr_hook(unsigned t, unsigned a, unsigned rbt, unsigned rb) {
    glx_fb_flush_pending();
    mrt_fbo_attach_rbo(t, a, rbt, rb);
    if (mrt_att_shadow(a)) return;
    if (glx_real_fbr) glx_real_fbr(t, a, rbt, rb);
}
static unsigned glx_p_fb_draw, glx_p_fb_read, glx_a_fb_draw, glx_a_fb_read;
static unsigned glx_p_fb_draw_g, glx_p_fb_read_g, glx_a_fb_draw_g, glx_a_fb_read_g;
static void (*glx_real_gen_fb)(int, unsigned*);
static void glx_gen_fb_hook(int n, unsigned* ids) {
    if (glx_real_gen_fb) glx_real_gen_fb(n, ids);
    if (ids) for (int i = 0; i < n; i++) glx_fbo_note_new(ids[i]);
}
static void (*glx_real_delfb)(int, const unsigned*);
static int glx_id_listed(int n, const unsigned* ids, unsigned id) {
    if (!id || !ids) return 0;
    for (int i = 0; i < n; i++) if (ids[i] == id) return 1;
    return 0;
}
/* Deleting a framebuffer unbinds it only if current in this context, as in
 * Mesa _mesa_DeleteFramebuffers() (src/mesa/main/fbobject.c:3453).  Name
 * generations additionally catch cross-context ABA reuse. */
static void glx_delfb_hook(int n, const unsigned* ids) {
    glx_fb_flush_pending();
    int del_draw = glx_id_listed(n, ids, glx_p_fb_draw);
    int del_read = glx_id_listed(n, ids, glx_p_fb_read);
    int del_actual_draw = glx_id_listed(n, ids, glx_a_fb_draw);
    int del_actual_read = glx_id_listed(n, ids, glx_a_fb_read);
    mrt_fbo_delete(n, ids);
    if (glx_real_delfb) glx_real_delfb(n, ids);
    if (del_draw) { glx_p_fb_draw = 0; glx_p_fb_draw_g = 0; }
    if (del_read) { glx_p_fb_read = 0; glx_p_fb_read_g = 0; }
    if (del_actual_draw) { glx_a_fb_draw = 0; glx_a_fb_draw_g = 0; }
    if (del_actual_read) { glx_a_fb_read = 0; glx_a_fb_read_g = 0; }
}
static void (*glx_real_cbfv)(unsigned, int, const float*);
static void glx_cbfv_hook(unsigned buf, int db, const float* v) {
    glx_fb_flush_pending();
    if (mrt_clear_buffer_color(buf, db, mrt_current_fb(), 0, v)) return;
    if (glx_real_cbfv) glx_real_cbfv(buf, db, v);
}
static void (*glx_real_cbiv)(unsigned, int, const int*);
static void glx_cbiv_hook(unsigned buf, int db, const int* v) {
    glx_fb_flush_pending();
    if (mrt_clear_buffer_color(buf, db, mrt_current_fb(), 1, v)) return;
    if (glx_real_cbiv) glx_real_cbiv(buf, db, v);
}
static void (*glx_real_cbuiv)(unsigned, int, const unsigned*);
static void glx_cbuiv_hook(unsigned buf, int db, const unsigned* v) {
    glx_fb_flush_pending();
    if (mrt_clear_buffer_color(buf, db, mrt_current_fb(), 2, v)) return;
    if (glx_real_cbuiv) glx_real_cbuiv(buf, db, v);
}
static void (*glx_real_clear)(unsigned);
static void glx_clear_hook(unsigned mask) {
    glx_fb_flush_pending();
    if (shim_p_on()) shim_p_clear++;
    mrt_gl_clear_hook_impl(mask, glx_real_clear);
}
static void glx_deltex_hook(int n, const unsigned* texs) {
    if (texs) for (int i = 0; i < n; i++) {
        unsigned dead[64]; int nd = 0;
        unsigned tex = texs[i];
        dead[nd++] = tex;
        for (int vi = 0; vi < tv_nviews && nd < 64; vi++)
            if (tv_views[vi].orig == tex) dead[nd++] = tv_views[vi].view;
        for (int k = 0; k < nd; k++) {
            mrt_texture_deleted(dead[k]);
            dsa_texture_deleted(dead[k]);
        }
        gl_texture_deleted_notify(tex);
        for (int k = 1; k < nd; k++) gl_texture_deleted_notify(dead[k]);
        glx_tfp_texture_deleted(tex);
    }
    if (glx_real_deltex) glx_real_deltex(n, texs);
}
static void (*glx_real_readpixels)(int,int,int,int,unsigned,unsigned,void*);
static void glx_readpixels_hook(int x,int y,int w,int h,unsigned f,unsigned t,void* d) {
    glx_fb_flush_pending();
    if (T_glx.ctx && !T_glx.ctx->es_native && (T_glx.ctx->ver >= 2 || f == 0x1908))
        gti_desktop_readpixels(x, y, w, h, f, t, d);
    else if (glx_real_readpixels) glx_real_readpixels(x,y,w,h,f,t,d);
}
static void (*glx_real_blit)(int,int,int,int,int,int,int,int,unsigned,unsigned);
static void glx_blit_hook(int sx0,int sy0,int sx1,int sy1,int dx0,int dy0,int dx1,int dy1,unsigned m,unsigned f) {
    glx_fb_flush_pending();
    if (glx_real_blit) glx_real_blit(sx0,sy0,sx1,sy1,dx0,dy0,dx1,dy1,m,f);
    /* Mali can expose the destination of a just-completed blit as stale
     * texture/overlay fetch data until a fetch barrier follows the blit. */
    if (p_glMemoryBarrier) {
        ((void (*)(unsigned))p_glMemoryBarrier)(0x00000008u); /* GL_TEXTURE_FETCH_BARRIER_BIT */
        if (shim_p_on()) shim_p_membar++;
    }
}
static void (*glx_real_cti2)(unsigned,int,unsigned,int,int,int,int,int);
static void glx_cti2_hook(unsigned t,int l,unsigned i,int x,int y,int w,int h,int b) {
    glx_fb_flush_pending();
    if (glx_real_cti2) glx_real_cti2(t,l,i,x,y,w,h,b);
}
static void (*glx_real_ctsi2)(unsigned,int,int,int,int,int,int,int);
static void glx_ctsi2_hook(unsigned t,int l,int xo,int yo,int x,int y,int w,int h) {
    glx_fb_flush_pending();
    if (glx_real_ctsi2) glx_real_ctsi2(t,l,xo,yo,x,y,w,h);
}
static void (*glx_real_cbfi)(unsigned,int,float,int);
static void glx_cbfi_hook(unsigned buf,int db,float d,int st) {
    glx_fb_flush_pending();
    if (glx_real_cbfi) glx_real_cbfi(buf,db,d,st);
}
static void (*glx_real_readbuffer)(unsigned);
static void glx_readbuffer_hook(unsigned m) {
    glx_fb_flush_pending();
    if (glx_real_readbuffer) glx_real_readbuffer(m);
}
static int (*glx_real_chkfb)(unsigned);
static int glx_chkfb_hook(unsigned t) {
    glx_fb_flush_pending();
    return glx_real_chkfb ? glx_real_chkfb(t) : 0;
}
static void (*glx_real_invfb)(unsigned,int,const unsigned*);
static void glx_invfb_hook(unsigned t,int n,const unsigned* a) {
    glx_fb_flush_pending();
    if (glx_real_invfb) glx_real_invfb(t,n,a);
}
static void glx_install_mem_hooks(void) {
    if (p_glFramebufferTexture2D && !glx_real_fbt2) {
        *(void**)&glx_real_fbt2 = p_glFramebufferTexture2D; p_glFramebufferTexture2D = (void*)glx_fbt2_hook;
    }
    if (p_glFramebufferTextureLayer && !glx_real_fbtl) {
        *(void**)&glx_real_fbtl = p_glFramebufferTextureLayer; p_glFramebufferTextureLayer = (void*)glx_fbtl_hook;
    }
    if (p_glFramebufferTexture && !glx_real_fbt) {
        *(void**)&glx_real_fbt = p_glFramebufferTexture; p_glFramebufferTexture = (void*)glx_fbt_hook;
    }
    if (p_glDeleteTextures && !glx_real_deltex) {
        *(void**)&glx_real_deltex = p_glDeleteTextures; p_glDeleteTextures = (void*)glx_deltex_hook;
    }
    if (p_glFramebufferRenderbuffer && !glx_real_fbr) {
        *(void**)&glx_real_fbr = p_glFramebufferRenderbuffer;
        p_glFramebufferRenderbuffer = (void*)glx_fbr_hook;
    }
    if (p_glDeleteFramebuffers && !glx_real_delfb) {
        *(void**)&glx_real_delfb = p_glDeleteFramebuffers;
        p_glDeleteFramebuffers = (void*)glx_delfb_hook;
    }
    if (p_glGenFramebuffers && !glx_real_gen_fb) {
        *(void**)&glx_real_gen_fb = p_glGenFramebuffers;
        p_glGenFramebuffers = (void*)glx_gen_fb_hook;
    }
    if (p_glClearBufferfv && !glx_real_cbfv) {
        *(void**)&glx_real_cbfv = p_glClearBufferfv;
        p_glClearBufferfv = (void*)glx_cbfv_hook;
    }
    if (p_glClearBufferiv && !glx_real_cbiv) {
        *(void**)&glx_real_cbiv = p_glClearBufferiv;
        p_glClearBufferiv = (void*)glx_cbiv_hook;
    }
    if (p_glClearBufferuiv && !glx_real_cbuiv) {
        *(void**)&glx_real_cbuiv = p_glClearBufferuiv;
        p_glClearBufferuiv = (void*)glx_cbuiv_hook;
    }
    if (p_glClear && !glx_real_clear) {
        *(void**)&glx_real_clear = p_glClear;
        p_glClear = (void*)glx_clear_hook;
    }
    if (p_glTexStorage2D && !glx_real_ts2_mem) {
        *(void**)&glx_real_ts2_mem = p_glTexStorage2D;
        p_glTexStorage2D = (void*)glx_ts2_mem_hook;
    }
    if (p_glGenBuffers && !glx_real_gen_buffers) {
        *(void**)&glx_real_gen_buffers = p_glGenBuffers;
        p_glGenBuffers = (void*)glx_gen_buffers_hook;
    }
    if (p_glBufferData && !glx_real_bd_mem) {
        *(void**)&glx_real_bd_mem = p_glBufferData;
        p_glBufferData = (void*)glx_bd_mem_hook;
    }
    if (p_glBufferSubData && !glx_real_bsd_mem) {
        *(void**)&glx_real_bsd_mem = p_glBufferSubData;
        p_glBufferSubData = (void*)glx_bsd_mem_hook;
    }
    if (p_glMapBufferRange && !glx_real_map_range) {
        *(void**)&glx_real_map_range = p_glMapBufferRange;
        p_glMapBufferRange = (void*)glx_map_range_hook;
    }
    if (p_glUnmapBuffer && !glx_real_unmap) {
        *(void**)&glx_real_unmap = p_glUnmapBuffer;
        p_glUnmapBuffer = (void*)glx_unmap_hook;
    }
    if (p_glMapBufferOES && !glx_real_map_oes) {
        *(void**)&glx_real_map_oes = p_glMapBufferOES;
        p_glMapBufferOES = (void*)glx_map_oes_hook;
    }
    if (p_glBufferStorageEXT && !glx_real_bstorage) {
        *(void**)&glx_real_bstorage = p_glBufferStorageEXT;
        p_glBufferStorageEXT = (void*)glx_bstorage_hook;
    }
    if (p_glCopyBufferSubData && !glx_real_copybuf) {
        *(void**)&glx_real_copybuf = p_glCopyBufferSubData;
        p_glCopyBufferSubData = (void*)glx_copybuf_hook;
    }
    if (p_glGetBufferParameteriv && !glx_real_gbp) {
        *(void**)&glx_real_gbp = p_glGetBufferParameteriv;
        p_glGetBufferParameteriv = (void*)glx_gbp_hook;
    }
    if (p_glGetBufferParameteri64v && !glx_real_gbp64) {
        *(void**)&glx_real_gbp64 = p_glGetBufferParameteri64v;
        p_glGetBufferParameteri64v = (void*)glx_gbp64_hook;
    }
    if (p_glIsBuffer && !glx_real_isbuf) {
        *(void**)&glx_real_isbuf = p_glIsBuffer;
        p_glIsBuffer = (void*)glx_isbuf_hook;
    }
    if (p_glReadPixels && !glx_real_readpixels) {
        *(void**)&glx_real_readpixels = p_glReadPixels; p_glReadPixels = (void*)glx_readpixels_hook;
    }
    if (glx_real_readpixels) gti_raw_readpixels = glx_real_readpixels;
    if (p_glBlitFramebuffer && !glx_real_blit) {
        *(void**)&glx_real_blit = p_glBlitFramebuffer; p_glBlitFramebuffer = (void*)glx_blit_hook;
    }
    if (p_glCopyTexImage2D && !glx_real_cti2) {
        *(void**)&glx_real_cti2 = p_glCopyTexImage2D; p_glCopyTexImage2D = (void*)glx_cti2_hook;
    }
    if (p_glCopyTexSubImage2D && !glx_real_ctsi2) {
        *(void**)&glx_real_ctsi2 = p_glCopyTexSubImage2D; p_glCopyTexSubImage2D = (void*)glx_ctsi2_hook;
    }
    if (p_glClearBufferfi && !glx_real_cbfi) {
        *(void**)&glx_real_cbfi = p_glClearBufferfi; p_glClearBufferfi = (void*)glx_cbfi_hook;
    }
    if (p_glReadBuffer && !glx_real_readbuffer) {
        *(void**)&glx_real_readbuffer = p_glReadBuffer; p_glReadBuffer = (void*)glx_readbuffer_hook;
    }
    if (p_glCheckFramebufferStatus && !glx_real_chkfb) {
        *(void**)&glx_real_chkfb = p_glCheckFramebufferStatus; p_glCheckFramebufferStatus = (void*)glx_chkfb_hook;
    }
    if (p_glInvalidateFramebuffer && !glx_real_invfb) {
        *(void**)&glx_real_invfb = p_glInvalidateFramebuffer; p_glInvalidateFramebuffer = (void*)glx_invfb_hook;
    }
    if (p_glActiveTexture && !glx_real_active_tex) {
        *(void**)&glx_real_active_tex = p_glActiveTexture;
        p_glActiveTexture = (void*)glx_active_tex_hook;
    }
    if (p_glDeleteBuffers && !glx_real_del_buf) {
        *(void**)&glx_real_del_buf = p_glDeleteBuffers;
        p_glDeleteBuffers = (void*)glx_del_buf_hook;
    }
    if (p_glTexStorage3D && !glx_real_ts3_mem) {
        *(void**)&glx_real_ts3_mem = p_glTexStorage3D;
        p_glTexStorage3D = (void*)glx_ts3_mem_hook;
    }
    if (p_glTexImage3D && !glx_real_ti3) {
        *(void**)&glx_real_ti3 = p_glTexImage3D;
        p_glTexImage3D = (void*)glx_ti3_hook;
    }
}

static unsigned glx_renderbuffer_format(unsigned format) {
    /* Desktop GL accepts these base formats; GLES requires sized renderbuffer formats. */
    if (format == 0x1902) return 0x81A5; /* DEPTH_COMPONENT -> DEPTH_COMPONENT16 */
    if (format == 0x1901) return 0x8D48; /* STENCIL_INDEX -> STENCIL_INDEX8 */
    return format;
}

GLC void glNamedRenderbufferStorage(unsigned rb, unsigned format, int width, int height) {
    glx_ovr_glNamedRenderbufferStorage(rb, glx_renderbuffer_format(format), width, height);
}

GLC void glNamedRenderbufferStorageMultisample(unsigned rb, int samples, unsigned format, int width, int height) {
    glx_ovr_glNamedRenderbufferStorageMultisample(rb, samples, glx_renderbuffer_format(format), width, height);
}

static void glx_renderbuffer_storage(unsigned target, unsigned format, int width, int height) {
    { const char* e = getenv("GLX_MEMLOG"); if (e && e[0] && e[0] != '0') fprintf(stderr, "[mem] rbo_storage tgt=0x%x %dx%d fmt=0x%x\n", target, width, height, format); }
    glx_real_renderbuffer_storage(target, glx_renderbuffer_format(format), width, height);
}

GLC void glRenderbufferStorageEXT(unsigned target, unsigned format, int width, int height) {
    glx_ovr_glRenderbufferStorageEXT(target, glx_renderbuffer_format(format), width, height);
}

static void glx_renderbuffer_storage_oes(unsigned target, unsigned format, int width, int height) {
    glx_real_renderbuffer_storage_oes(target, glx_renderbuffer_format(format), width, height);
}

static void glx_renderbuffer_storage_ms(unsigned target, int samples, unsigned format, int width, int height) {
    glx_real_renderbuffer_storage_ms(target, samples, glx_renderbuffer_format(format), width, height);
}

static void glx_renderbuffer_storage_ms_ext(unsigned target, int samples, unsigned format, int width, int height) {
    glx_real_renderbuffer_storage_ms_ext(target, samples, glx_renderbuffer_format(format), width, height);
}

static void glx_install_renderbuffer_formats(void) {
    if (p_glRenderbufferStorage && !glx_real_renderbuffer_storage) {
        *(void**)&glx_real_renderbuffer_storage = p_glRenderbufferStorage;
        p_glRenderbufferStorage = (void*)glx_renderbuffer_storage;
    }
    if (p_glRenderbufferStorageOES && !glx_real_renderbuffer_storage_oes) {
        *(void**)&glx_real_renderbuffer_storage_oes = p_glRenderbufferStorageOES;
        p_glRenderbufferStorageOES = (void*)glx_renderbuffer_storage_oes;
    }
    if (p_glRenderbufferStorageMultisample && !glx_real_renderbuffer_storage_ms) {
        *(void**)&glx_real_renderbuffer_storage_ms = p_glRenderbufferStorageMultisample;
        p_glRenderbufferStorageMultisample = (void*)glx_renderbuffer_storage_ms;
    }
    if (p_glRenderbufferStorageMultisampleEXT && !glx_real_renderbuffer_storage_ms_ext) {
        *(void**)&glx_real_renderbuffer_storage_ms_ext = p_glRenderbufferStorageMultisampleEXT;
        p_glRenderbufferStorageMultisampleEXT = (void*)glx_renderbuffer_storage_ms_ext;
    }
}

/* ---------- Xlib via dlsym (no direct libX11 linking) ---------- */
static struct {
    void* (*XDefaultVisual)(void*, int);
    unsigned long (*XVisualIDFromVisual)(void*);
    void* (*XGetVisualInfo)(void*, long, void*, int*);
    int (*XDefaultScreen)(void*);
    int (*XSync)(void*, int);
    int (*XFree)(void*);          
    int ok;
} GX;

static int glx_xlib(void) {
    if (GX.ok) return 1;
    void* h = dlopen("libX11.so", RTLD_NOW);
    if (!h) h = dlopen("libX11.so.6", RTLD_NOW);
    if (!h) return 0;
    *(void**)&GX.XDefaultVisual       = dlsym(h, "XDefaultVisual");
    *(void**)&GX.XVisualIDFromVisual  = dlsym(h, "XVisualIDFromVisual");
    *(void**)&GX.XGetVisualInfo       = dlsym(h, "XGetVisualInfo");
    *(void**)&GX.XDefaultScreen       = dlsym(h, "XDefaultScreen");
    *(void**)&GX.XSync                = dlsym(h, "XSync");
    *(void**)&GX.XFree = dlsym(h, "XFree");  
    GX.ok = GX.XDefaultVisual && GX.XVisualIDFromVisual && GX.XGetVisualInfo && GX.XDefaultScreen;
    return GX.ok;
}

/* ---------- X11 visual / GLX FBConfig table ---------- */
static void* glx_root_vi(void* xdpy, int screen) {
    if (!glx_xlib()) return NULL;
    if (screen < 0) screen = GX.XDefaultScreen(xdpy);
    glx_xvi t; memset(&t, 0, sizeof t);
    t.visualid = GX.XVisualIDFromVisual(GX.XDefaultVisual(xdpy, screen));
    int n = 0;
    return GX.XGetVisualInfo(xdpy, 1 /*VisualIDMask*/, &t, &n);
}

static glx_xvi* glx_visual_by_id(void* xdpy, unsigned long vid)
{
    if (!glx_xlib() || !vid) return NULL;
    glx_xvi t; memset(&t, 0, sizeof t);
    t.visualid = vid;
    int n = 0;
    glx_xvi* l = GX.XGetVisualInfo(xdpy, 1 /*VisualIDMask*/, &t, &n);
    if (!l || n < 1) {
        if (l && GX.XFree) GX.XFree(l);
        return NULL;
    }
    return l;
}

static glx_fbconfig* glx_find_cfg(void* cfg)
{
    if (!cfg) return NULL;
    for (int i = 0; i < glx_ncfgs; i++)
        if ((void*)&glx_cfgs[i] == cfg) return &glx_cfgs[i];
    return NULL;
}

/* Underlying EGLConfig for a GLXFBConfig wrapper.  Internal EGL calls must
 * use this, never the wrapper pointer itself. */
static void* glx_egl_config(void* ed, void* cfg)
{
    (void)ed;
    glx_fbconfig* c = glx_find_cfg(cfg);
    return c ? c->egl_config : NULL;
}

static int glx_cfg_id(void* cfg)
{
    glx_fbconfig* c = glx_find_cfg(cfg);
    return c ? c->id : 0;
}

static glx_fbconfig* glx_cfg_for_visual(unsigned long vid, int need_drawable)
{
    glx_fbconfig* best = NULL;
    if (!vid) return NULL;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < glx_ncfgs; i++) {
        glx_fbconfig* c = &glx_cfgs[i];
        if ((unsigned long)c->visual_id != vid) continue;
        if (need_drawable && !(c->drawable_type & need_drawable)) continue;
        if (!best) best = c;
        if (!c->is_argb && (c->drawable_type & need_drawable)) { best = c; break; }
    }
    pthread_mutex_unlock(&glx_mu);
    return best;
}

static int glx_cfg_has_drawable(void* cfg, int bit)
{
    glx_fbconfig* c = glx_find_cfg(cfg);
    return c && (c->drawable_type & bit);
}

static void glx_clear_vmap_locked(void)
{
    memset(glx_vmap, 0, sizeof glx_vmap);
    glx_vmap_next = 0;
}

/* Build GLXFBConfig wrappers from EGLConfigs.  Each EGLConfig gets a root
 * (default X visual) GLXFBConfig; alpha-capable configs also get an ARGB32
 * variant bound to the depth-32 TrueColor visual.  This is what lets one GLX
 * process expose both root depth-24 and ARGB depth-32 window configs. */
static void glx_build_configs(void* ed, void* xdpy)
{
    glx_clear_vmap_locked();
    glx_ncfgs = 0;
    glx_cfgs_ready = 0;
    glx_cfgs_edpy = ed;
    glx_cfgs_xdpy = xdpy;

    glx_xvi root; memset(&root, 0, sizeof root);
    int have_root = 0;
    glx_xvi* rv = glx_root_vi(xdpy, -1);
    if (rv) {
        root = *(glx_xvi*)rv; have_root = 1;
        glx_root_masks[0] = root.red_mask; glx_root_masks[1] = root.green_mask;
        glx_root_masks[2] = root.blue_mask;
        if (GX.XFree) GX.XFree(rv);
    }
    if (!have_root) {
        /* Minimal fallback if the Xlib lookup is unavailable: keep EGL
         * context/surfaceless paths working, but no X visual is claimed. */
        root.screen = 0;
        root.depth = 0;
        root.red_mask = 0xff0000; root.green_mask = 0xff00; root.blue_mask = 0xff;
    }

    glx_xvi argb; memset(&argb, 0, sizeof argb);
    int have_argb = 0;
    if (have_root && !getenv("GLX_FORCE_DEPTH24") && glx_xlib()) {
        glx_xvi t; memset(&t, 0, sizeof t);
        t.screen = root.screen; t.depth = 32; t.cls = 4;
        int n = 0;
        glx_xvi* vs = GX.XGetVisualInfo(xdpy, 2 /*screen*/ | 4 /*depth*/ | 8 /*class*/, &t, &n);
        if (vs && n > 0) {
            const char* e = getenv("GLX_ARGB_VISUAL");
            unsigned long want = e ? strtoul(e, NULL, 0) : 0;
            int best = -1, fallback = -1;
            for (int i = 0; i < n; i++) {
                if (want) {
                    if (vs[i].visualid == want) { best = i; break; }
                } else if (vs[i].red_mask == root.red_mask &&
                           vs[i].green_mask == root.green_mask &&
                           vs[i].blue_mask == root.blue_mask) {
                    best = i; break;
                } else if (fallback < 0 &&
                           vs[i].red_mask == 0xff0000 &&
                           vs[i].green_mask == 0xff00 &&
                           vs[i].blue_mask == 0x0000ff) {
                    fallback = i;
                }
            }
            if (best < 0 && !want) best = fallback;
            if (best >= 0) {
                argb = vs[best]; have_argb = 1;
                glx_argb_masks[0] = argb.red_mask; glx_argb_masks[1] = argb.green_mask;
                glx_argb_masks[2] = argb.blue_mask;
            }
            if (GX.XFree) GX.XFree(vs);
        }
    }

    void* ecfgs[256];
    int ne = 0;
    if (!eglGetConfigs(ed, ecfgs, 256, &ne) || ne <= 0)
        return;

    const int tfp = glx_tfp_enabled();
    for (int ei = 0; ei < ne && glx_ncfgs < GLX_MAX_FBCONFIGS; ei++) {
        void* ec = ecfgs[ei];
        int eid = 0, st = 0, r = 0, g = 0, b = 0, a = 0, d = 0, s = 0;
        int sb = 0, ss = 0;
        eglGetConfigAttrib(ed, ec, 0x3028 /*EGL_CONFIG_ID*/, &eid);
        eglGetConfigAttrib(ed, ec, 0x3033 /*EGL_SURFACE_TYPE*/, &st);
        eglGetConfigAttrib(ed, ec, 0x3024 /*EGL_RED_SIZE*/, &r);
        eglGetConfigAttrib(ed, ec, 0x3023 /*EGL_GREEN_SIZE*/, &g);
        eglGetConfigAttrib(ed, ec, 0x3022 /*EGL_BLUE_SIZE*/, &b);
        eglGetConfigAttrib(ed, ec, 0x3021 /*EGL_ALPHA_SIZE*/, &a);
        eglGetConfigAttrib(ed, ec, 0x3025 /*EGL_DEPTH_SIZE*/, &d);
        eglGetConfigAttrib(ed, ec, 0x3026 /*EGL_STENCIL_SIZE*/, &s);
        eglGetConfigAttrib(ed, ec, 0x3032 /*EGL_SAMPLE_BUFFERS*/, &sb);
        eglGetConfigAttrib(ed, ec, 0x3031 /*EGL_SAMPLES*/, &ss);

        int drawable = 0;
        if (st & 0x4) drawable |= GLX_GLX_WINDOW_BIT;      /* EGL_WINDOW_BIT */
        if (st & 0x1) drawable |= GLX_GLX_PBUFFER_BIT | GLX_GLX_PIXMAP_BIT;
        if (tfp && (st & 0x4)) drawable |= GLX_GLX_PIXMAP_BIT; /* TFP pixmaps */
        if (!drawable) continue;

        int vis = (have_root && (drawable & GLX_GLX_WINDOW_BIT)) ? (int)root.visualid : 0;
        int vdepth = vis ? root.depth : 0;

        glx_fbconfig* c = &glx_cfgs[glx_ncfgs++];
        memset(c, 0, sizeof *c);
        c->egl_config = ec;
        c->id = glx_ncfgs;             /* unique GLX_FBCONFIG_ID */
        c->egl_id = eid;
        c->red_size = r; c->green_size = g; c->blue_size = b; c->alpha_size = a;
        c->depth_size = d; c->stencil_size = s;
        c->sample_buffers = sb; c->samples = ss;
        c->doublebuffer = 1; c->stereo = 0;
        c->visual_id = vis;
        c->visual_depth = vdepth;
        c->x_renderable = vis ? 1 : 0;
        c->drawable_type = drawable;
        c->bind_rgb = tfp && vis && (vdepth == 24);
        c->bind_rgba = tfp && vis && (vdepth == 32);
        c->bind_mipmap = tfp ? 1 : 0;
        c->texture_targets = tfp ? (2 /* GLX_TEXTURE_2D_BIT_EXT */ | 4 /* GLX_TEXTURE_RECTANGLE_BIT_EXT */) : 0;
        c->y_inverted = tfp ? 1 : 0;
        c->is_argb = 0;

        if (have_argb && (a > 0) && (drawable & GLX_GLX_WINDOW_BIT) &&
            glx_ncfgs < GLX_MAX_FBCONFIGS) {
            c = &glx_cfgs[glx_ncfgs++];
            memset(c, 0, sizeof *c);
            c->egl_config = ec;
            c->id = glx_ncfgs;
            c->egl_id = eid;
            c->red_size = r; c->green_size = g; c->blue_size = b; c->alpha_size = a;
            c->depth_size = d; c->stencil_size = s;
            c->sample_buffers = sb; c->samples = ss;
            c->doublebuffer = 1; c->stereo = 0;
            c->visual_id = (int)argb.visualid;
            c->visual_depth = 32;
            c->x_renderable = 1;
            c->drawable_type = drawable;
            c->bind_rgb = 0;
            c->bind_rgba = tfp ? 1 : 0;
            c->bind_mipmap = tfp ? 1 : 0;
            c->texture_targets = tfp ? (2 | 4) : 0;
            c->y_inverted = tfp ? 1 : 0;
            c->is_argb = 1;
        }
    }
    if (!glx_ncfgs) return;

    glx_cfgs_ready = 1;
    /* Default selection: prefer a root-visual, window+pbuffer, RGB8 config. */
    glx_last_cfg = &glx_cfgs[0];
    for (int i = 0; i < glx_ncfgs; i++) {
        glx_fbconfig* c = &glx_cfgs[i];
        if (!c->is_argb && c->visual_id && (c->drawable_type & GLX_GLX_WINDOW_BIT) &&
            c->red_size >= 8 && c->green_size >= 8 && c->blue_size >= 8 &&
            (c->drawable_type & GLX_GLX_PBUFFER_BIT)) {
            glx_last_cfg = c;
            break;
        }
    }
    if (glx_edpy && glx_xdpy && glx_debug_enabled())
        fprintf(stderr, "[glx] built %d GLXFBConfigs (root=0x%lx depth=%d, argb=0x%lx%s)\n",
                glx_ncfgs, (unsigned long)root.visualid, root.depth,
                (unsigned long)argb.visualid, have_argb ? "" : " absent");
}

static void glx_ensure_configs(void* ed)
{
    pthread_mutex_lock(&glx_mu);
    if (!(glx_cfgs_ready && glx_cfgs_edpy == ed && glx_cfgs_xdpy == glx_xdpy))
        glx_build_configs(ed, glx_xdpy);
    pthread_mutex_unlock(&glx_mu);
}

/* ---------- Display / Configurations ---------- */
static void* glx_display(void* xdpy) {
    pthread_mutex_lock(&glx_mu);
    if (glx_edpy && glx_xdpy == xdpy) { void* d = glx_edpy; pthread_mutex_unlock(&glx_mu); return d; }
    void* d = eglGetDisplay(xdpy);
    int a, b;
    if (d && eglInitialize(d, &a, &b)) {
        eglBindAPI(0x30A0);                       /* OPENGL_ES_API */
        glx_edpy = d; glx_xdpy = xdpy;
        glx_build_configs(d, xdpy);
    } else d = NULL;
    pthread_mutex_unlock(&glx_mu);
    return d;
}

/* GLX_OML_swap_method */
#ifndef GLX_SWAP_METHOD_OML
#define GLX_SWAP_METHOD_OML     0x8060
#define GLX_SWAP_EXCHANGE_OML   0x8061
#define GLX_SWAP_COPY_OML       0x8062
#define GLX_SWAP_UNDEFINED_OML  0x8063
#endif

/* ---------- GLX FBConfig selection (spec/GLX 1.4 matching + sorting) ---------- */
static int glx_is_dont_care(int v)
{
    return (unsigned)v == 0xFFFFFFFFu;
}

static int glx_cfg_attr_match(const glx_fbconfig* c, int k, int v)
{
    if (glx_is_dont_care(v)) return 1;
    switch (k) {
    case 2:  return (c->red_size + c->green_size + c->blue_size + c->alpha_size) >= v; /* GLX_BUFFER_SIZE */
    case 3:  return v == 0;                             /* GLX_LEVEL */
    case 5:  return c->doublebuffer == (v != 0);        /* GLX_DOUBLEBUFFER */
    case 6:  return c->stereo == (v != 0);              /* GLX_STEREO */
    case 7:  return v <= 0;                             /* GLX_AUX_BUFFERS */
    case 8:  return c->red_size >= v;
    case 9:  return c->green_size >= v;
    case 10: return c->blue_size >= v;
    case 11: return c->alpha_size >= v;
    case 12: return c->depth_size >= v;
    case 13: return c->stencil_size >= v;
    case 14: case 15: case 16: case 17: return v <= 0;  /* GLX_ACCUM_* */
    case 0x20: return v == 0x8000;                      /* GLX_CONFIG_CAVEAT == GLX_NONE */
    case 0x22: return v == 0x8002;                      /* GLX_X_VISUAL_TYPE == TRUE_COLOR */
    case 0x23: return v == 0x8000 || v == 0;            /* GLX_TRANSPARENT_TYPE == NONE */
    case 0x8010:                                        /* GLX_DRAWABLE_TYPE */
        return (v == 0) || ((v & ~c->drawable_type) == 0);
    case 0x8011: return (v & ~1) == 0;                  /* GLX_RENDER_TYPE: RGBA_BIT only */
    case 0x8012: return c->x_renderable == (v != 0);    /* GLX_X_RENDERABLE */
    case 0x8013: return c->id == v;                     /* GLX_FBCONFIG_ID */
    /* Exact match: EGL does not promise exchange or copy semantics, so every
     * config reports UNDEFINED (GLX_DONT_CARE is handled above). */
    case GLX_SWAP_METHOD_OML: return v == GLX_SWAP_UNDEFINED_OML;
    case 0x20B2: return v == 0;                         /* sRGB capable: unsupported */
    case 0x20D0: return v ? (c->bind_rgb != 0) : 1;     /* GLX_BIND_TO_TEXTURE_RGB_EXT */
    case 0x20D1: return v ? (c->bind_rgba != 0) : 1;    /* GLX_BIND_TO_TEXTURE_RGBA_EXT */
    case 0x20D2: return v ? (c->bind_mipmap != 0) : 1;  /* GLX_BIND_TO_MIPMAP_TEXTURE_EXT */
    case 0x20D3: return (v & ~c->texture_targets) == 0; /* GLX_BIND_TO_TEXTURE_TARGETS_EXT */
    case 0x20D4: return v ? (c->y_inverted != 0) : 1;   /* GLX_Y_INVERTED_EXT */
    case 100000: return c->sample_buffers >= v;
    case 100001: return c->samples >= v;
    default: return 1;
    }
}

static int glx_cfg_match_list(const glx_fbconfig* c, const int* a, int fb)
{
    if (!a) return 1;
    for (int i = 0; a[i]; ) {
        int k = a[i++];
        if (!fb) {
            if (k == 1 || k == 4) continue;             /* GLX_USE_GL, GLX_RGBA tokens */
            if (k == 5) { if (!c->doublebuffer) return 0; continue; } /* GLX_DOUBLEBUFFER token */
            if (k == 6) { if (!c->stereo) return 0; continue; }       /* GLX_STEREO token */
        }
        int v = a[i++];
        if (!glx_cfg_attr_match(c, k, v)) return 0;
    }
    return 1;
}

/* GLX 1.4 best-match ordering (mirrors mesa/src/glx/glxcmds.c:fbconfig_compare
 * precedence order; ties keep build order so root configs stay before ARGB). */
static int glx_prefer_larger_or_zero(int a, int b)
{
    if (a == b) return 0;
    if (a == 0) return -1;
    if (b == 0) return 1;
    return a > b ? -1 : 1;
}

static int glx_cfg_cmp(const glx_fbconfig* a, const glx_fbconfig* b)
{
    int r, ga, gb;
    r = glx_prefer_larger_or_zero(a->red_size, b->red_size);   if (r) return r;
    r = glx_prefer_larger_or_zero(a->green_size, b->green_size); if (r) return r;
    r = glx_prefer_larger_or_zero(a->blue_size, b->blue_size); if (r) return r;
    r = glx_prefer_larger_or_zero(a->alpha_size, b->alpha_size); if (r) return r;
    ga = a->red_size + a->green_size + a->blue_size;
    gb = b->red_size + b->green_size + b->blue_size;
    if (ga != gb) return ga < gb ? -1 : 1;
    if (a->doublebuffer != b->doublebuffer) return a->doublebuffer ? 1 : -1;
    if (a->sample_buffers != b->sample_buffers)
        return a->sample_buffers < b->sample_buffers ? -1 : 1;
    if (a->samples != b->samples) return a->samples < b->samples ? -1 : 1;
    r = glx_prefer_larger_or_zero(a->depth_size, b->depth_size); if (r) return r;
    if (a->stencil_size != b->stencil_size)
        return a->stencil_size < b->stencil_size ? -1 : 1;
    return 0;
}

/* GLX_ATTR_DEBUG=1: log what the application asks for and what it gets. */
static int glx_attr_debug(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("GLX_ATTR_DEBUG"); v = e && e[0] && e[0] != '0'; }
    return v;
}

static void glx_log_attribs(const char* what, const int* a, int fb) {
    if (!glx_attr_debug()) return;
    fprintf(stderr, "[glx-attr] %s:", what);
    for (int i = 0; a && a[i]; ) {
        int k = a[i++];
        /* glXChooseVisual: USE_GL, RGBA, DOUBLEBUFFER, STEREO have no value */
        if (!fb && (k == 1 || k == 4 || k == 5 || k == 6)) { fprintf(stderr, " 0x%x", k); continue; }
        int v = a[i++];
        fprintf(stderr, " 0x%x=%d(0x%x)", k, v, (unsigned)v);
    }
    fprintf(stderr, "\n");
}

static int glx_choose(void* ed, const int* a, int fb, void** out, int max)
{
    glx_ensure_configs(ed);
    if (!out || max <= 0 || !glx_cfgs_ready) return 0;
    glx_log_attribs(fb ? "ChooseFBConfig" : "ChooseVisual", a, fb);

    int only_id = -1;
    if (a) {
        for (int i = 0; a[i]; ) {
            int k = a[i++];
            if (!fb && (k == 1 || k == 4 || k == 5 || k == 6)) continue;
            int v = a[i++];
            if (k == 0x8013) { only_id = v; break; }    /* GLX_FBCONFIG_ID ignores other attrs */
        }
    }

    glx_fbconfig* m[GLX_MAX_FBCONFIGS];
    int n = 0, ncfgs = 0;
    pthread_mutex_lock(&glx_mu);
    if (glx_cfgs_ready) ncfgs = glx_ncfgs;
    for (int i = 0; i < ncfgs; i++) {
        glx_fbconfig* c = &glx_cfgs[i];
        if (!fb && !c->visual_id) continue;              /* glXChooseVisual needs a visual */
        if (only_id >= 0) {
            if (c->id != only_id) continue;
        } else if (a && !glx_cfg_match_list(c, a, fb)) {
            continue;
        }
        m[n++] = c;
    }
    pthread_mutex_unlock(&glx_mu);
    if (!n) return 0;

    if (a) {
        for (int i = 1; i < n; i++) {
            glx_fbconfig* key = m[i];
            int j = i - 1;
            while (j >= 0 && glx_cfg_cmp(m[j], key) > 0) {
                m[j + 1] = m[j];
                j--;
            }
            m[j + 1] = key;
        }
    }
    int cnt = n < max ? n : max;
    for (int i = 0; i < cnt; i++) out[i] = m[i];
    return cnt;
}

/* GLX_* (attribute) -> value, from the per-config wrapper. 0 = ok, 2 = BAD_ATTRIBUTE */
static int glx_fbattr_raw(void* ed, void* cfg, int attr, int* v) {
    (void)ed;
    glx_fbconfig* c = glx_find_cfg(cfg);
    if (!c || !v) return 2;
    switch (attr) {
    case 1: *v = 1; return 0;                            /* USE_GL */
    case 2: *v = c->red_size + c->green_size + c->blue_size + c->alpha_size; return 0;
    case 3: *v = 0; return 0;                            /* LEVEL */
    case 4: *v = 1; return 0;                            /* RGBA */
    case 5: *v = c->doublebuffer; return 0;
    case 6: *v = c->stereo; return 0;
    case 7: *v = 0; return 0;                            /* AUX_BUFFERS */
    case 8: *v = c->red_size; return 0;
    case 9: *v = c->green_size; return 0;
    case 10: *v = c->blue_size; return 0;
    case 11: *v = c->alpha_size; return 0;
    case 12: *v = c->depth_size; return 0;
    case 13: *v = c->stencil_size; return 0;
    case 14: case 15: case 16: case 17: *v = 0; return 0;        /* ACCUM_* */
    case 0x20: *v = 0x8000; return 0;                    /* CONFIG_CAVEAT = GLX_NONE */
    case 0x22: *v = 0x8002; return 0;                    /* X_VISUAL_TYPE = TRUE_COLOR */
    case 0x23: *v = 0x8000; return 0;                    /* TRANSPARENT_TYPE = NONE */
    case 0x800B: *v = c->visual_id; return 0;            /* GLX_VISUAL_ID */
    case 0x800C: *v = 0; return 0;                       /* GLX_SCREEN */
    case 0x24: case 0x25: case 0x26: case 0x27: case 0x28: *v = 0; return 0;  /* TRANSPARENT_*_VALUE */
    case 0x8010: *v = c->drawable_type; return 0;
    case 0x8011: *v = 1; return 0;                       /* RENDER_TYPE = RGBA_BIT */
    case 0x8012: *v = c->x_renderable; return 0;
    case GLX_SWAP_METHOD_OML: *v = GLX_SWAP_UNDEFINED_OML; return 0;
    case 0x8013: *v = c->id; return 0;                   /* GLX_FBCONFIG_ID */
    case 0x8016: case 0x8017: *v = 4096; return 0;
    case 0x8018: *v = 4096 * 4096; return 0;
    case 0x20B2: *v = 0; return 0;                       /* FRAMEBUFFER_SRGB_CAPABLE */
    case 0x20D0: *v = c->bind_rgb; return 0;             /* BIND_TO_TEXTURE_RGB */
    case 0x20D1: *v = c->bind_rgba; return 0;            /* BIND_TO_TEXTURE_RGBA */
    case 0x20D2: *v = c->bind_mipmap; return 0;
    case 0x20D3: *v = c->texture_targets; return 0;
    case 0x20D4: *v = c->y_inverted; return 0;
    case 100000: *v = c->sample_buffers; return 0;
    case 100001: *v = c->samples; return 0;
    default: if (glx_debug_enabled()) fprintf(stderr,"[glx] FBattr 0x%x unsupported\n",attr); return 2;
    }
}

static int glx_fbattr(void* ed, void* cfg, int attr, int* v) {
    int r = glx_fbattr_raw(ed, cfg, attr, v);
    if (glx_attr_debug()) {
        glx_fbconfig* c = glx_find_cfg(cfg);
        if (!r && v)
            fprintf(stderr, "[glx-attr] get cfg=%d attr=0x%x -> %d(0x%x)\n",
                    c ? c->id : -1, attr, *v, (unsigned)*v);
        else
            fprintf(stderr, "[glx-attr] get cfg=%d attr=0x%x -> error %d\n",
                    c ? c->id : -1, attr, r);
    }
    return r;
}

static void* glx_default_cfg(void* ed) {
    glx_ensure_configs(ed);
    if (!glx_cfgs_ready) return NULL;
    glx_fbconfig* best = NULL;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < glx_ncfgs; i++) {
            glx_fbconfig* c = &glx_cfgs[i];
            if (c->is_argb || !c->visual_id || !(c->drawable_type & GLX_GLX_WINDOW_BIT))
                continue;
            if (pass == 0 && c->depth_size < 24) continue;
            if (c->red_size >= 8 && c->green_size >= 8 && c->blue_size >= 8 &&
                (c->drawable_type & GLX_GLX_PBUFFER_BIT)) {
                return c;
            }
            if (!best) best = c;
        }
        if (best) return best;
    }
    for (int i = 0; i < glx_ncfgs; i++)
        if (glx_cfgs[i].drawable_type & GLX_GLX_WINDOW_BIT) return &glx_cfgs[i];
    return &glx_cfgs[0];
}

static void glx_surface_apply_interval(void* ed, glx_xid id)
{
    if (!ed || !id) return;
    void* surf = NULL;
    int want = 1, cur = 1;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) {
        if (glx_surfs[i].id != id) continue;
        want = glx_surfs[i].swap_interval;
        cur = glx_surfs[i].swap_applied;
        surf = glx_surfs[i].surf;
        break;
    }
    pthread_mutex_unlock(&glx_mu);
    if (!surf || want == cur) return;
    if (eglSwapInterval(ed, want)) {
        pthread_mutex_lock(&glx_mu);
        for (int i = 0; i < 64; i++)
            if (glx_surfs[i].id == id || glx_surfs[i].surf == surf) {
                glx_surfs[i].swap_applied = want;
                if (glx_surfs[i].id == id) break;
            }
        pthread_mutex_unlock(&glx_mu);
        glx_swap_interval = want;
    }
}

/* Mesa-compatible vblank_mode=0: new windows start with swap interval 0.
 * glXSwapInterval* can still change it afterwards. */
static int glx_default_interval(void) {
    const char* e = getenv("vblank_mode");
    return (e && strcmp(e, "0") == 0) ? 0 : 1;
}

/* ---------- Drawables: Window XID -> EGLSurface (created on first use) ---------- */
static void* glx_surface(void* ed, glx_xid id, void* cfg) {
    void* s = NULL;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == id) { s = glx_surfs[i].surf; break; }
    pthread_mutex_unlock(&glx_mu);
    if (s) return s;
    if (!cfg) cfg = glx_default_cfg(ed);
    void* ecfg = glx_egl_config(ed, cfg);
    if (!ecfg) return NULL;
    s = eglCreateWindowSurface(ed, ecfg, id, NULL);
    if (!s) return NULL;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (!glx_surfs[i].id) {
        glx_surfs[i] = (glx_surf){0};
        glx_surfs[i].id = id; glx_surfs[i].surf = s; glx_surfs[i].cfg = cfg;
        glx_surfs[i].swap_interval = glx_default_interval();
        glx_surfs[i].swap_applied = 1;   /* EGL default: push 0 on first apply */
        break;
    }
    pthread_mutex_unlock(&glx_mu);
    return s;
}

static void* glx_surface_find(glx_xid id) {
    void* s = NULL;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == id) { s = glx_surfs[i].surf; break; }
    pthread_mutex_unlock(&glx_mu);
    return s;
}

static double glx_mono_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* Phase reference for glXDelayBeforeSwapNV. */
static void glx_surface_mark_swap(glx_xid id) {
    double now = glx_mono_seconds();
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == id) { glx_surfs[i].last_swap = now; break; }
    pthread_mutex_unlock(&glx_mu);
}

static void* glx_surface_drop(glx_xid id) {
    void* s = NULL;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == id) {
        s = glx_surfs[i].surf;
        memset(&glx_surfs[i], 0, sizeof glx_surfs[i]);
        break;
    }
    pthread_mutex_unlock(&glx_mu);
    return s;
}

/* ---------- GLX Pixmaps: EGL pbuffer + read back to X pixmap ----------
   Mali lacks native pixmap surfaces. We render into a pbuffer, and on glFlush/glFinish/glXWaitGL/glXSwapBuffers/
   context switch we copy pixels back to the X pixmap via xcb_put_image (slow, but accurate). */
static xcb_connection_t* glx_xcb(void* xdpy) {
    static xcb_connection_t* (*f)(void*);
    if (!f) {
        void* h = dlopen("libX11-xcb.so", RTLD_NOW);
        if (!h) h = dlopen("libX11-xcb.so.1", RTLD_NOW);
        if (h) *(void**)&f = dlsym(h, "XGetXCBConnection");
    }
    return f ? f(xdpy) : NULL;
}

/* Lorie's private DRI3 request exports the backing AHardwareBuffer to a socket FD. */
typedef struct { unsigned char major, minor; unsigned short length; unsigned pixmap; } glx_ahb_request;
/* GLX_EXT_texture_from_pixmap does not restrict a color buffer to one GL
 * texture.  Track every texture that bound the pixmap so release detaches
 * all of them and destroys the shared EGLImage once. */
#define GLX_TFP_MAX_BINDS 16
#define GLX_TFP_MAX_RECTS 16
typedef struct {
    glx_ctx* ctx;
    unsigned texture, unit;
    unsigned long seen_seq;      /* damage generation uploaded */
    unsigned long seen_frame;    /* fallback frame when damage is unavailable */
    int uploaded;                /* full width x height storage allocated */
    int raw_alloc;               /* storage allocated as GL_BGRA_EXT */
    int swz_saved;               /* swizzle state below is the app's pre-TFP state */
    int swz[4];
} glx_tfp_bind;
typedef struct { int x, y, w, h; } glx_tfp_rect;
typedef struct {
    glx_xid id, pixmap;
    void* dpy;
    void* ahb;
    void* image;
    int width, height, depth, format, cfg_id;
    int target, mipmap;
    glx_tfp_bind binds[GLX_TFP_MAX_BINDS];
    int nbind;
    unsigned char* pixels;       /* persistent w*h*4 cache (RGBA or raw BGRA) */
    size_t pixels_cap;
    int pixels_valid;
    int cache_raw;               /* pixels hold native 32bpp BGRX/BGRA */
    xcb_shm_seg_t shm_seg;
    xcb_connection_t* shm_conn;
    int shm_fd, shm_tried, shm_ok;
    unsigned char* shm_map;
    size_t shm_cap;
    int shm_inflight, inf_x, inf_y, inf_w, inf_h, inf_force;
    xcb_shm_get_image_cookie_t shm_cookie;
    xcb_damage_damage_t damage;
    xcb_xfixes_region_t damage_region;
    int damage_tried, damage_ok, damage_pending;
    int dmg_x1, dmg_y1, dmg_x2, dmg_y2, dmg_have;
    unsigned long damage_checked_frame;
    unsigned long damage_seq;
    int ndrects;
    glx_tfp_rect drects[GLX_TFP_MAX_RECTS];
    int damage_full;
    int release_pending;
} glx_texpix;
static glx_texpix glx_texpixmaps[64];
static unsigned long glx_tfp_frame = 1;
static int glx_tfp_used;
static double glx_tfp_stat_upload_ms, glx_tfp_stat_batch_ms, glx_tfp_stat_t0;
static unsigned long glx_tfp_stat_fetches, glx_tfp_stat_uploads, glx_tfp_stat_batches;
static unsigned long glx_tfp_stat_fetch_bytes, glx_tfp_stat_upload_bytes;
static double glx_tfp_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}
static int glx_tfp_stats_on(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("GLX_TFP_STATS");
        v = e && e[0] == '1';
        if (v) glx_tfp_stat_t0 = glx_tfp_now_ms();
    }
    return v;
}
static void glx_tfp_stats_tick(void) {
    if (!glx_tfp_stats_on()) return;
    double now = glx_tfp_now_ms();
    if (now - glx_tfp_stat_t0 < 1000.0) return;
    double secs = (now - glx_tfp_stat_t0) / 1000.0;
    if (glx_tfp_stat_fetches || glx_tfp_stat_uploads)
        fprintf(stderr,
                "[tfp-stats] fetch %.1f/s %.0f KB/s | upload %.1f/s %.0f us ea %.0f KB/s | pre-draw %.0f us x %.1f/s\n",
                glx_tfp_stat_fetches / secs,
                glx_tfp_stat_fetch_bytes / 1024.0 / secs,
                glx_tfp_stat_uploads / secs,
                glx_tfp_stat_uploads ? glx_tfp_stat_upload_ms * 1000.0 / glx_tfp_stat_uploads : 0.0,
                glx_tfp_stat_upload_bytes / 1024.0 / secs,
                glx_tfp_stat_batches ? glx_tfp_stat_batch_ms * 1000.0 / glx_tfp_stat_batches : 0.0,
                glx_tfp_stat_batches / secs);
    glx_tfp_stat_fetches = glx_tfp_stat_uploads = glx_tfp_stat_batches = 0;
    glx_tfp_stat_fetch_bytes = glx_tfp_stat_upload_bytes = 0;
    glx_tfp_stat_upload_ms = glx_tfp_stat_batch_ms = 0;
    glx_tfp_stat_t0 = now;
}
static xcb_connection_t* glx_tfp_harvest_conn;
static unsigned long glx_tfp_harvest_frame;
static int (*glx_ahb_recv)(int, void**);
static void* (*glx_native_client_buffer)(const void*);
static void (*glx_image_target)(unsigned, void*);

static int glx_tfp_enabled(void) {                       /* CPU fallback: always active */
    const char* d = getenv("GLX_NO_TFP");
    return !(d && d[0] && d[0] != '0');
}
static int glx_tfp_ahb_mode(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("GLX_LORIE_AHB");
        /* DRI3 AHardwareBufferFromPixmap (opcode 200) is a private Lorie
         * extension.  Stock Termux:X11 rejects it with BadRequest before
         * reading the passed fd, which leaves a stray fd in the connection's
         * fd queue and desynchronises every later DRI3 pixmap (black frames
         * after a resize).  Only use it when explicitly requested against a
         * server that implements it. */
        v = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return v;
}
static int glx_tfp_ahb_wanted(void) { return glx_tfp_ahb_mode() != 0; }
static int glx_lore_ahb_supported;   /* 0 = unknown, 1 = yes, -1 = server rejects */

static int glx_tfp_ready(void) {
    static void* android_egl;
    if (!glx_tfp_ahb_wanted() || ahb_init()) {
        if (glx_debug_enabled()) fprintf(stderr, "[glx] TFP AHB init unavailable (wanted=%d)\n", glx_tfp_ahb_wanted());
        return 0;
    }
    if (!glx_ahb_recv)
        *(void**)&glx_ahb_recv = shim_dlsym(ahb_lib, "AHardwareBuffer_recvHandleFromUnixSocket");
    if (!glx_native_client_buffer)
        *(void**)&glx_native_client_buffer = eglGetProcAddress("eglGetNativeClientBufferANDROID");
    if (!glx_native_client_buffer) {
        if (!android_egl) android_egl = shim_dlopen("/system/lib64/libEGL.so", RTLD_NOW | RTLD_LOCAL);
        if (android_egl)
            *(void**)&glx_native_client_buffer = shim_dlsym(android_egl, "eglGetNativeClientBufferANDROID");
    }
    if (!glx_image_target)
        *(void**)&glx_image_target = eglGetProcAddress("glEGLImageTargetTexture2DOES");
    int ok = glx_ahb_recv && ahb_desc && ahb_release && glx_native_client_buffer && glx_image_target;
    if (!ok && glx_debug_enabled())
        fprintf(stderr, "[glx] TFP AHB ready=%d recv=%p desc=%p release=%p native=%p target=%p\n",
                ok, (void*)glx_ahb_recv, (void*)ahb_desc, (void*)ahb_release,
                (void*)glx_native_client_buffer, (void*)glx_image_target);
    return ok;
}

/* The private AHardwareBuffer export request carries an fd.  If the server does
 * not know that opcode (stock Termux:X11 returns BadRequest before reading the
 * fd), the fd stays in the connection's recv queue and shifts every following
 * DRI3 fd by one (stale/black pixmaps after resize).  Consume the stray fd with
 * a raw PixmapFromBuffer request that sends no fd of its own. */
static void glx_tfp_drain_fd_queue(xcb_connection_t* conn) {
    if (!conn || xcb_connection_has_error(conn)) return;
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
    xcb_window_t root = it.rem ? it.data->root : 0;
    if (!root) return;
    struct {
        uint8_t major, minor;
        uint16_t length;
        uint32_t pixmap, drawable, size;
        uint16_t width, height, stride;
        uint8_t depth, bpp;
    } req = {
        .pixmap = xcb_generate_id(conn),
        .drawable = root,
        .size = 4,
        .width = 1, .height = 1, .stride = 4,
        .depth = 24, .bpp = 32,
    };
    struct iovec vec = { &req, sizeof(req) };
    static const xcb_protocol_request_t protocol = {
        .count = 1, .ext = &xcb_dri3_id, .opcode = 2, .isvoid = 1
    };
    xcb_void_cookie_t cookie = {.sequence = xcb_send_request_with_fds(conn,
        XCB_REQUEST_CHECKED, &vec, &protocol, 0, NULL)};
    xcb_flush(conn);
    xcb_generic_error_t* err = xcb_request_check(conn, cookie);
    free(err);
    if (!err) { xcb_free_pixmap(conn, req.pixmap); xcb_flush(conn); }
    if (glx_debug_enabled())
        fprintf(stderr, "[glx] drained stray fd on X connection\n");
}

static void* glx_tfp_export(void* dpy, glx_xid pixmap) {
    if (!glx_tfp_ahb_wanted() || glx_lore_ahb_supported < 0) return NULL;
    xcb_connection_t* conn = glx_xcb(dpy);
    int sockets[2] = {-1, -1};
    void* buffer = NULL;
    if (!conn || socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) return NULL;
    struct timeval timeout = {.tv_sec = 2};
    setsockopt(sockets[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    int transfer = dup(sockets[0]);
    if (transfer >= 0) {
        glx_ahb_request request = {.pixmap = (unsigned)pixmap};
        struct iovec parts[4] = {{0}, {0}, {&request, sizeof(request)}, {NULL, 0}};
        static const xcb_protocol_request_t protocol = {
            .count = 2, .ext = &xcb_dri3_id, .opcode = 200, .isvoid = 1
        };
        xcb_void_cookie_t cookie = {.sequence = xcb_send_request_with_fds(conn,
            XCB_REQUEST_CHECKED, parts + 2, &protocol, 1, &transfer)};
        xcb_flush(conn);
        xcb_generic_error_t* error = xcb_request_check(conn, cookie);
        if (!error) glx_ahb_recv(sockets[1], &buffer);
        else {
            glx_lore_ahb_supported = -1;
            glx_tfp_drain_fd_queue(conn);
            if (glx_debug_enabled())
                fprintf(stderr, "[glx] AHB export of pixmap 0x%lx failed: X error %u\n",
                        (unsigned long)pixmap, error->error_code);
        }
        free(error);
    }
    close(sockets[0]);
    close(sockets[1]);
    return buffer;
}

static glx_texpix* glx_tfp_find(glx_xid id) {
    if (!id) return NULL;
    for (int i = 0; i < 64; i++)
        if (glx_texpixmaps[i].id == id) return &glx_texpixmaps[i];
    return NULL;
}

static glx_tfp_bind* glx_tfp_add_bind(glx_texpix* t, glx_ctx* ctx, unsigned tex, unsigned unit)
{
    for (int i = 0; i < t->nbind; i++) {
        if (t->binds[i].ctx == ctx && t->binds[i].texture == tex &&
            t->binds[i].unit == unit)
            return &t->binds[i];
    }
    if (t->nbind >= GLX_TFP_MAX_BINDS) {
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] TFP bind limit (%d) reached for pixmap 0x%lx\n",
                    GLX_TFP_MAX_BINDS, (unsigned long)t->pixmap);
        return NULL;
    }
    glx_tfp_bind* b = &t->binds[t->nbind++];
    memset(b, 0, sizeof *b);
    b->ctx = ctx; b->texture = tex; b->unit = unit;
    return b;
}

static glx_xid glx_tfp_create(void* dpy, void* cfgb, glx_xid pixmap, const int* attrs) {
    void* ed = glx_display(dpy);
    xcb_connection_t* conn = glx_xcb(dpy);
    if (!ed || !conn || !glx_tfp_enabled()) return 0;
    glx_fbconfig* fbc = glx_find_cfg(cfgb);
    if (!fbc) return 0;
    int format = 0, target = 0, mipmap = 0;
    for (const int* a = attrs; a && a[0]; a += 2) {
        if (a[0] == 0x20D5) format = a[1];
        else if (a[0] == 0x20D6) target = a[1];
        else if (a[0] == 0x20D7) mipmap = a[1] ? 1 : 0;
        else return 0;
    }
    if (target == 0) target = 0x20DC;
    if (target != 0x20DC && target != 0x20DD) return 0; /* 2D and rectangle targets */
    if (mipmap && !fbc->bind_mipmap) return 0;
    if (target == 0x20DD && !(fbc->texture_targets & 4)) return 0;
    xcb_get_geometry_reply_t* geometry = xcb_get_geometry_reply(conn,
        xcb_get_geometry(conn, (xcb_drawable_t)pixmap), NULL);
    if (!geometry) return 0;
    int width = geometry->width, height = geometry->height, depth = geometry->depth;
    free(geometry);
    if (!width || !height) return 0;
    if (!format) format = depth == 24 ? 0x20D9 : depth == 32 ? 0x20DA : 0;
    if (format != 0x20D9 && format != 0x20DA) return 0;
    if (fbc) {
        if (format == 0x20D9 && !fbc->bind_rgb) return 0;
        if (format == 0x20DA && !fbc->bind_rgba) return 0;
        if (target == 0x20DC && !(fbc->texture_targets & 2)) return 0;
    }
    if (!(depth == 24 ? format == 0x20D9 : depth == 32 ? format == 0x20DA : 0))
        return 0;
    int cfg_id = fbc ? fbc->id : 0;

    void* buffer = NULL;                                
    if (glx_tfp_ahb_wanted() && glx_lore_ahb_supported >= 0 && glx_tfp_ready()) {
        buffer = glx_tfp_export(dpy, pixmap);
        if (buffer) glx_lore_ahb_supported = 1;
        if (buffer) {
            AHBDesc desc = {0};
            ahb_desc(buffer, &desc);
            if (desc.width != (unsigned)width || desc.height != (unsigned)height ||
                desc.layers != 1 || desc.format != (depth == 24 ? 2u : 5u)) {
                if (glx_debug_enabled())
                    fprintf(stderr, "[glx] TFP AHB desc mismatch %ux%u fmt=%u depth=%d expected %dx%d fmt=%u\n",
                            desc.width, desc.height, desc.format, depth, width, height,
                            depth == 24 ? 2u : 5u);
                ahb_release(buffer);
                buffer = NULL;
            }
        }
    }
    glx_xid id = 0;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (!glx_texpixmaps[i].id) {
        id = glx_next_pb++;
        glx_texpixmaps[i] = (glx_texpix){.id = id, .pixmap = pixmap, .dpy = dpy, .ahb = buffer,
            .shm_fd = -1,
            .width = width, .height = height, .depth = depth, .format = format,
            .cfg_id = cfg_id, .target = target, .mipmap = mipmap};
        break;
    }
    pthread_mutex_unlock(&glx_mu);
    if (!id && buffer) ahb_release(buffer);
    if (id) glx_tfp_used = 1;
    return id;
}

static int glx_is_pixmap(glx_xid id) {
    int r = 0;
    if (!id) return 0;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == id) { r = glx_surfs[i].is_pix; break; }
    pthread_mutex_unlock(&glx_mu);
    return r;
}

static unsigned glx_pix_gc(glx_xid id) {
    unsigned g = 0;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == id) { g = glx_surfs[i].gc; break; }
    pthread_mutex_unlock(&glx_mu);
    return g;
}

static glx_xid glx_pixmap_create(void* dpy, void* cfg, glx_xid pix) {
    void* ed = glx_display(dpy);
    xcb_connection_t* c = glx_xcb(dpy);
    if (!ed || !c) {
        if (glx_debug_enabled()) {
            fprintf(stderr, "[glx] glXCreatePixmap: No EGL display (%p) or xcb connection (%p; libX11-xcb.so missing?)\n", ed, (void*)c);
        }
        return 0;
    }
    xcb_get_geometry_reply_t* g = xcb_get_geometry_reply(c, xcb_get_geometry(c, (xcb_drawable_t)pix), NULL);
    if (!g) {
        if (glx_debug_enabled()) {
            fprintf(stderr, "[glx] glXCreatePixmap: xcb_get_geometry failed for 0x%lx (invalid pixmap?)\n", (unsigned long)pix);
        }
        return 0;
    }
    int w = g->width, h = g->height, pd = g->depth;
    free(g);

    if (glx_debug_enabled() && glx_tfp_ahb_wanted() && glx_tfp_ready()) {
        void* ab = glx_tfp_export(dpy, pix);
        if (ab) {
            AHBDesc d = {0}; ahb_desc(ab, &d);
            fprintf(stderr, "[glx] pixmap AHB %ux%u fmt=%u usage=0x%llx color_out=%d\n",
                    d.width, d.height, d.format, (unsigned long long)d.usage,
                    (d.usage & 0x200) != 0);
            ahb_release(ab);
        }
    }

    if (!cfg) {
        glx_ensure_configs(ed);
        pthread_mutex_lock(&glx_mu);
        glx_fbconfig* pick = NULL;
        for (int i = 0; i < glx_ncfgs; i++) {
            glx_fbconfig* c = &glx_cfgs[i];
            if (!(c->drawable_type & GLX_GLX_PBUFFER_BIT)) continue;
            if (c->red_size < 8 || c->green_size < 8 || c->blue_size < 8) continue;
            if (c->visual_depth != pd) continue;
            if (!pick || ((c->is_argb && pd == 32) || (!c->is_argb && pd == 24)))
                pick = c;
            if ((c->is_argb && pd == 32) || (!c->is_argb && pd == 24)) break;
        }
        if (pick) { cfg = pick; pthread_mutex_unlock(&glx_mu); }
        else { pthread_mutex_unlock(&glx_mu); cfg = glx_default_cfg(ed); }
    }
    glx_fbconfig* fbc = glx_find_cfg(cfg);
    if (!fbc) return 0;
    if (!(fbc->drawable_type & GLX_GLX_PBUFFER_BIT)) {
        /* The application FBConfig lacks EGL_PBUFFER_BIT; render through a
         * pbuffer-capable EGLConfig while preserving the drawable identity. */
        glx_fbconfig* alt = NULL;
        pthread_mutex_lock(&glx_mu);
        for (int i = 0; i < glx_ncfgs; i++) {
            glx_fbconfig* c = &glx_cfgs[i];
            if ((c->drawable_type & GLX_GLX_PBUFFER_BIT) &&
                c->red_size >= 8 && c->green_size >= 8 && c->blue_size >= 8) {
                alt = c;
                break;
            }
        }
        pthread_mutex_unlock(&glx_mu);
        if (!alt) return 0;
        cfg = alt;
    }
    void* ecfg = glx_egl_config(ed, cfg);
    if (!ecfg) return 0;
    const int ea[] = { 0x3057, w, 0x3056, h, 0x3038 };
    void* s = eglCreatePbufferSurface(ed, ecfg, ea);
    if (!s) {
        int e1 = eglGetError();
        /* Application config might lack EGL_PBUFFER_BIT: try one that has it */
        static const int pa[] = { 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3033, 1 /*PBUFFER*/, 0x3040, 0x5, 0x3038 };
        void* pc = NULL; int n = 0;
        if (eglChooseConfig(ed, pa, &pc, 1, &n) && n) s = eglCreatePbufferSurface(ed, pc, ea);
        if (!s) {
            if (glx_debug_enabled()) {
                fprintf(stderr, "[glx] glXCreatePixmap: eglCreatePbufferSurface %dx%d failed (EGL 0x%x, then 0x%x with PBUFFER config)\n",
                        w, h, e1, eglGetError());
            }
            return 0;
        }
        if (glx_debug_enabled()) {
            fprintf(stderr, "[glx] glXCreatePixmap: Application config does not support pbuffer (EGL 0x%x); falling back\n", e1);
        }
    }
    unsigned gc = xcb_generate_id(c);
    xcb_create_gc(c, gc, (xcb_drawable_t)pix, 0, NULL);
    xcb_flush(c);
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++)
        if (!glx_surfs[i].id) {
            glx_surfs[i] = (glx_surf){0};
            glx_surfs[i].id = pix; glx_surfs[i].surf = s; glx_surfs[i].is_pix = 1;
            glx_surfs[i].w = w; glx_surfs[i].h = h; glx_surfs[i].gc = gc;
            glx_surfs[i].depth = pd; glx_surfs[i].cfg = cfg;
            glx_surfs[i].swap_interval = 1; glx_surfs[i].preserved = 1;
            break;
        }
    pthread_mutex_unlock(&glx_mu);
    return pix;
}

typedef struct { glx_xid id; int tried, ok, w, h;
                 void *ahb, *img; unsigned dst_tex, dst_fbo, app_tex, app_fbo, rbo; } glx_rt;
static glx_rt glx_rts[64];

/* GL functions fetched directly from the Mali driver (via eglGetProcAddress; the GLX context is not "GL mapped") */
static struct {
    int ok;
    void (*genTex)(int, unsigned*);
    void (*genFbo)(int, unsigned*);
    void (*genRbo)(int, unsigned*);
    void (*bindFbo)(unsigned, unsigned);
    void (*bindRbo)(unsigned, unsigned);
    void (*fbTex2D)(unsigned, unsigned, unsigned, unsigned, int);
    void (*fbRbo)(unsigned, unsigned, unsigned, unsigned);
    void (*rboStorage)(unsigned, unsigned, int, int);
    unsigned (*fbStatus)(unsigned);
    void (*blit)(int, int, int, int, int, int, int, int, unsigned, unsigned);
} RT;

static int glx_rt_load(void) {
    if (RT.ok) return RT.ok > 0;
#define LD(f, n) do { *(void**)&RT.f = eglGetProcAddress(n); if (!RT.f) miss++; } while (0)
    int miss = 0;
    LD(genTex, "glGenTextures");       LD(genFbo, "glGenFramebuffers");
    LD(genRbo, "glGenRenderbuffers");  LD(bindFbo, "glBindFramebuffer");
    LD(bindRbo, "glBindRenderbuffer"); LD(fbTex2D, "glFramebufferTexture2D");
    LD(fbRbo, "glFramebufferRenderbuffer"); LD(rboStorage, "glRenderbufferStorage");
    LD(fbStatus, "glCheckFramebufferStatus"); LD(blit, "glBlitFramebuffer");
#undef LD
    RT.ok = miss ? -1 : 1;
    if (miss && glx_debug_enabled()) fprintf(stderr, "[glx] direct AHB path: %d GL functions missing\n", miss);
    return RT.ok > 0;
}

static void glx_fb_state_save(glx_ctx* c) {
    if (!c) return;
    c->shim_fb_draw_d = glx_p_fb_draw; c->shim_fb_draw_a = glx_a_fb_draw;
    c->shim_fb_draw_dg = glx_p_fb_draw_g; c->shim_fb_draw_ag = glx_a_fb_draw_g;
    c->shim_fb_read_d = glx_p_fb_read; c->shim_fb_read_a = glx_a_fb_read;
    c->shim_fb_read_dg = glx_p_fb_read_g; c->shim_fb_read_ag = glx_a_fb_read_g;
}
static void glx_fb_state_load(glx_ctx* c) {
    if (!c) return;
    glx_p_fb_draw = c->shim_fb_draw_d; glx_a_fb_draw = c->shim_fb_draw_a;
    glx_p_fb_draw_g = c->shim_fb_draw_dg; glx_a_fb_draw_g = c->shim_fb_draw_ag;
    glx_p_fb_read = c->shim_fb_read_d; glx_a_fb_read = c->shim_fb_read_a;
    glx_p_fb_read_g = c->shim_fb_read_dg; glx_a_fb_read_g = c->shim_fb_read_ag;
}
static void glx_fb_apply(unsigned t, unsigned fb, unsigned gen) {
    if (!RT.bindFbo) return;
    RT.bindFbo(t, fb);
    if (t == 0x8D40) { glx_a_fb_draw = glx_a_fb_read = fb; glx_a_fb_draw_g = glx_a_fb_read_g = gen; }
    else if (t == 0x8CA9) { glx_a_fb_draw = fb; glx_a_fb_draw_g = gen; }
    else if (t == 0x8CA8) { glx_a_fb_read = fb; glx_a_fb_read_g = gen; }
}
static void glx_fb_flush_pending(void) {
    int same_d = glx_p_fb_draw == glx_a_fb_draw && glx_p_fb_draw_g == glx_a_fb_draw_g;
    int same_r = glx_p_fb_read == glx_a_fb_read && glx_p_fb_read_g == glx_a_fb_read_g;
    if (same_d && same_r) return;
    if (!RT.bindFbo) return;
    if (glx_p_fb_draw == glx_p_fb_read && glx_p_fb_draw_g == glx_p_fb_read_g) {
        glx_fb_apply(0x8D40, glx_p_fb_draw, glx_p_fb_draw_g);
    } else {
        if (!same_d) glx_fb_apply(0x8CA9, glx_p_fb_draw, glx_p_fb_draw_g);
        if (!same_r) glx_fb_apply(0x8CA8, glx_p_fb_read, glx_p_fb_read_g);
    }
}
static void glx_fb_dsa_save(int* d, int* r) {
    glx_fb_flush_pending();
    if (d) *d = (int)glx_p_fb_draw;
    if (r) *r = (int)glx_p_fb_read;
}
static void glx_fb_dsa_bind(unsigned draw, unsigned read) {
    glx_p_fb_draw = draw; glx_p_fb_draw_g = glx_fbo_gen_of(draw);
    glx_p_fb_read = read; glx_p_fb_read_g = glx_fbo_gen_of(read);
    glx_fb_flush_pending();
}
static void glx_fb_dsa_restore(int d, int r) {
    glx_p_fb_draw = (unsigned)d; glx_p_fb_draw_g = glx_fbo_gen_of((unsigned)d);
    glx_p_fb_read = (unsigned)r; glx_p_fb_read_g = glx_fbo_gen_of((unsigned)r);
    glx_fb_flush_pending();
}
static void glx_rt_bind_raw(unsigned t, unsigned fb) {
    if (!RT.bindFbo) return;
    RT.bindFbo(t, fb);
    unsigned g = glx_fbo_gen_of(fb);
    if (t == 0x8D40) {
        glx_p_fb_draw = glx_p_fb_read = glx_a_fb_draw = glx_a_fb_read = fb;
        glx_p_fb_draw_g = glx_p_fb_read_g = glx_a_fb_draw_g = glx_a_fb_read_g = g;
    } else if (t == 0x8CA9) {
        glx_p_fb_draw = glx_a_fb_draw = fb; glx_p_fb_draw_g = glx_a_fb_draw_g = g;
    } else if (t == 0x8CA8) {
        glx_p_fb_read = glx_a_fb_read = fb; glx_p_fb_read_g = glx_a_fb_read_g = g;
    }
}
/* Redirect framebuffer 0 -> app FBO while a pixmap/window is current */
extern unsigned shim_x11_default_fbo(void);
GLC void glBindFramebuffer(unsigned t, unsigned fb) {
    if (shim_p_on()) shim_p_bindfb++;
    if (!glx_rt_load()) return;
    glx_rt* r = (glx_rt*)T_glx.rt;
    if (!fb) {
        if (r) fb = r->app_fbo;
        else {
            unsigned edf = shim_x11_default_fbo();
            if (edf) fb = edf;
        }
    }
    int dup = 0;
    unsigned gen = glx_fbo_gen_of(fb);
    if (t == 0x8D40) {
        dup = (fb == glx_p_fb_draw && fb == glx_p_fb_read &&
               gen == glx_p_fb_draw_g && gen == glx_p_fb_read_g);
        glx_p_fb_draw = glx_p_fb_read = fb;
        glx_p_fb_draw_g = glx_p_fb_read_g = gen;
    } else if (t == 0x8CA9) {
        dup = (fb == glx_p_fb_draw && gen == glx_p_fb_draw_g);
        glx_p_fb_draw = fb; glx_p_fb_draw_g = gen;
    } else if (t == 0x8CA8) {
        dup = (fb == glx_p_fb_read && gen == glx_p_fb_read_g);
        glx_p_fb_read = fb; glx_p_fb_read_g = gen;
    }
    if (shim_p_on() && dup) shim_p_bindfb_dup++;
    /* Apply immediately. Deferring the native bind until a hooked operation
     * misses GL paths that bypass the shim wrappers (aliases, multi-draw,
     * read/draw-buffer state), leaving overlay passes on the wrong FBO.
     * Per-context draw/read tracking follows Mesa's framebuffer state
     * (src/mesa/main/fbobject.c:3453); only identical same-generation binds
     * are elided (cf. bind_buffer_object() dedup in bufferobj.c:1338). */
    glx_fb_flush_pending();
}

static glx_rt* glx_rt_get(glx_xid id, int w, int h, int depth) {
    glx_rt* r = NULL;
    for (int i = 0; i < 64; i++) if (glx_rts[i].id == id) { r = &glx_rts[i]; break; }
    if (!r) for (int i = 0; i < 64; i++) if (!glx_rts[i].id) { r = &glx_rts[i]; r->id = id; break; }
    if (!r) return NULL;
    if (r->tried) return r->ok ? r : NULL;
    r->tried = 1;
    if (!T_glx.ctx || T_glx.ctx->ver < 3 || depth != 32) return NULL;
    if (!glx_tfp_ahb_wanted() || !glx_tfp_ready() || !glx_rt_load()) return NULL;

    r->ahb = glx_tfp_export(T_glx.dpy, id);
    if (!r->ahb) return NULL;
    AHBDesc d = {0}; ahb_desc(r->ahb, &d);
    if ((int)d.width != w || (int)d.height != h || d.format != 5 || !(d.usage & 0x200)) goto fail;

    void* cb = glx_native_client_buffer(r->ahb);
    static const int at[] = { 0x30D2, 1, 0x3038 };
    r->img = cb ? eglCreateImageKHR(glx_edpy, NULL, 0x3140, cb, at) : NULL;
    if (!r->img) goto fail;

    int old_tex = 0, old_fb = 0;
    glGetIntegerv(0x8069, &old_tex);
    glGetIntegerv(0x8CA6, &old_fb);

    RT.genTex(1, &r->dst_tex);
    glBindTexture(0x0DE1, r->dst_tex);
    glx_image_target(0x0DE1, r->img);
    RT.genFbo(1, &r->dst_fbo);
    glx_rt_bind_raw(0x8D40, r->dst_fbo);
    RT.fbTex2D(0x8D40, 0x8CE0, 0x0DE1, r->dst_tex, 0);
    int ok = RT.fbStatus(0x8D40) == 0x8CD5;

    RT.genTex(1, &r->app_tex);
    glBindTexture(0x0DE1, r->app_tex);
    glTexImage2D(0x0DE1, 0, 0x8058, w, h, 0, 0x1908, 0x1401, NULL);
    RT.genRbo(1, &r->rbo);
    RT.bindRbo(0x8D41, r->rbo);
    RT.rboStorage(0x8D41, 0x88F0, w, h);
    RT.genFbo(1, &r->app_fbo);
    glx_rt_bind_raw(0x8D40, r->app_fbo);
    RT.fbTex2D(0x8D40, 0x8CE0, 0x0DE1, r->app_tex, 0);
    RT.fbRbo(0x8D40, 0x821A, 0x8D41, r->rbo);
    ok = ok && RT.fbStatus(0x8D40) == 0x8CD5;

    glx_rt_bind_raw(0x8D40, old_fb);
    glBindTexture(0x0DE1, old_tex);
    if (!ok) goto fail;
    r->w = w; r->h = h; r->ok = 1;
    return r;
fail:
    if (glx_debug_enabled()) fprintf(stderr, "[glx] pixmap 0x%lx: direct AHB path unavailable, CPU readback\n", (unsigned long)id);
    if (r->img) eglDestroyImageKHR(glx_edpy, r->img);
    if (r->ahb) ahb_release(r->ahb);
    r->img = r->ahb = NULL;
    return NULL;
}

static void glx_rt_present(glx_rt* r) {
    int rd = 0, dr = 0, sc = glIsEnabled(0x0C11);
    glGetIntegerv(0x8CAA, &rd);
    glGetIntegerv(0x8CA6, &dr);
    if (sc) glDisable(0x0C11);
    glx_rt_bind_raw(0x8CA8, r->app_fbo);
    glx_rt_bind_raw(0x8CA9, r->dst_fbo);
    RT.blit(0, 0, r->w, r->h, 0, r->h, r->w, 0, 0x4000, 0x2600);
    glx_rt_bind_raw(0x8CA8, rd);
    glx_rt_bind_raw(0x8CA9, dr);
    if (sc) glEnable(0x0C11);
    ((F_v)p_glFinish)();
}


/* Copies current pbuffer contents into X pixmap (requires current context on this thread) */
static void glx_pixmap_sync_current(void) {
    glx_xid id = T_glx.draw;
    int w = 0, h = 0, depth = 24;
    unsigned gc = 0;
    if (!id || !T_glx.is_pix || !T_glx.dpy) return;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++)
        if (glx_surfs[i].id == id && glx_surfs[i].is_pix) {
    w = glx_surfs[i].w; h = glx_surfs[i].h; gc = glx_surfs[i].gc;
    depth = glx_surfs[i].depth ? glx_surfs[i].depth : 24;
    break;
        }
    pthread_mutex_unlock(&glx_mu);
    xcb_connection_t* c = glx_xcb(T_glx.dpy);
    if (!c || !gc || w <= 0 || h <= 0) return;

    if (glx_debug_enabled()) {
        static int dbg_done;
        if (!dbg_done) {
            dbg_done = 1;
            int vp[4] = { 0, 0, 0, 0 };
            ((F_geti)p_glGetIntegerv)(0x0BA2, vp);
            int ver = T_glx.ctx ? T_glx.ctx->ver : 0;
            fprintf(stderr, "[glx-debug] Pixmap 0x%lx %dx%d, ES%d, viewport=%d,%d,%d,%d\n",
                    (unsigned long)id, w, h, ver, vp[0], vp[1], vp[2], vp[3]);
            if (ver == 1) {
                float m[16];
                ((F_getf)p_glGetFloatv)(0x0BA7, m);
                fprintf(stderr, "[glx-debug] Projection matrix:");
                for (int i = 0; i < 16; i++) fprintf(stderr, " %.3g", m[i]);
                fprintf(stderr, "\n");
            }
        }
    }
    size_t stride = (size_t)w * 4;
    unsigned char* px  = malloc(stride * h);
    unsigned char* out = malloc(stride * h);
    if (!px || !out) { free(px); free(out); return; }
    ((void (*)(int, int, int, int, unsigned, unsigned, void*))p_glReadPixels)(0, 0, w, h, 0x1908 /*RGBA*/, 0x1401 /*UBYTE*/, px);
for (int y = 0; y < h; y++) {
    const unsigned char* src = px + (size_t)(h - 1 - y) * stride;
    unsigned char* dst = out + (size_t)y * stride;
    for (int x = 0; x < w; x++) {
        dst[4 * x]     = src[4 * x + 2];
        dst[4 * x + 1] = src[4 * x + 1];
        dst[4 * x + 2] = src[4 * x];
        dst[4 * x + 3] = (depth == 32) ? src[4 * x + 3] : 0xff;
    }
}
    size_t maxb = (size_t)xcb_get_maximum_request_length(c) * 4;
    maxb = maxb > 128 ? maxb - 128 : maxb;
    size_t rows = maxb / stride;
    if (rows < 1) rows = 1;
    for (size_t y0 = 0; y0 < (size_t)h; y0 += rows) {
        size_t r = (y0 + rows > (size_t)h) ? (size_t)h - y0 : rows;
        xcb_put_image(c, XCB_IMAGE_FORMAT_Z_PIXMAP, (xcb_drawable_t)id, gc, (uint16_t)w, (uint16_t)r,
              0, (int16_t)y0, 0, (uint8_t)depth, (uint32_t)(r * stride), out + y0 * stride);
    }
    xcb_flush(c);
    free(px); free(out);
}

/* ---------- Contexts ---------- */
/* Select ES version: GLX_ES (env) > requested by app at creation > imported by app > default ES3 */
static int glx_es_version_ex(int major, int profile, int have_attribs,
                             int robust, int reset) {
    const char* e = getenv("GLX_ES");
    if (e && *e) { int v = atoi(e); return v < 1 ? 1 : (v > 3 ? 3 : v); }          /* manual override */
    int v = 2, a = 0;
    const char* why = "";
    const char* eg = getenv("GLX_GL");
    int envgl = eg ? atoi(eg) : 0;
    if (envgl == 121 || (envgl > 0 && envgl < 20)) {
        v = 1; why = "GLX_GL < 2.0 forces ES1 (fixed-function)";
    } else if (envgl >= 30) {
        v = 3; why = "GLX_GL >= 3.0 forces ES3";
    } else if (have_attribs && (profile & 0x4)) {
        int mj = major ? major : 1;
        v = mj >= 3 ? 3 : (mj == 1 ? 1 : 2); why = "explicit ES profile requested";
    } else if (have_attribs && major == 1) {
        v = 1; why = "app requested GL 1.x";
    } else if (have_attribs && major >= 3) {
        v = 3; why = "app requested GL 3.x+";
    } else if ((a = ae_detect()) == 1 &&
               !(have_attribs && major >= 2 && (robust || reset))) {
        v = 1; why = "app imports fixed-function calls only";
    } else if (a == 2) {
        v = 3; why = "app imports shader functions";
} else {
    const char* d = getenv("GLX_DEFAULT_ES");
    v = (d && atoi(d) == 2) ? 2 : 3;
    why = "default fallback, app analysis inconclusive";
}
    if (glx_debug_enabled()) {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[glx-auto] ES%d context (%s)\n", v, why); }
    }
    return v;
}

static int glx_es_version(int major, int profile, int have_attribs) {
    return glx_es_version_ex(major, profile, have_attribs, 0, 0);
}

static void* glx_make_ctx_ex(void* xdpy, void* cfg, void* share, int ver,
                             int robust, int reset, int flags) {
    void* ed = glx_display(xdpy);
    if (!ed) return NULL;
    if (!cfg) cfg = glx_default_cfg(ed);
    if (!cfg) return NULL;
    void* ecfg = glx_egl_config(ed, cfg);
    if (!ecfg) return NULL;
    glx_ctx* sh = (glx_ctx*)share;
    if (sh && sh->reset != reset) {                      /* spec: BadMatch */
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] share_context has a different reset notification strategy\n");
        return NULL;
    }
    int at[17], n = 0;
    at[n++] = 0x3098; at[n++] = ver;
    if (flags & 0x1) { at[n++] = 0x31B0; at[n++] = 1; }  /* EGL_CONTEXT_OPENGL_DEBUG */
    if (flags & 0x2) { at[n++] = 0x31B1; at[n++] = 1; }  /* EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE */
    if (robust) { at[n++] = 0x30BF; at[n++] = 1; }       /* EGL_CONTEXT_OPENGL_ROBUST_ACCESS_EXT */
    if (reset)  { at[n++] = 0x3138; at[n++] = reset; }   /* EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT */
    at[n] = 0x3038;
    void* ec = eglCreateContext(ed, ecfg, sh ? sh->ectx : NULL, at);
    int accepted = flags;
    if (!ec && (robust || reset || flags)) {             /* driver refuses attrs: continue without them */
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] context attrs 0x%x refused (EGL 0x%x), retrying base ES%d\n",
                    flags | (robust ? 4 : 0), eglGetError(), ver);
        robust = reset = 0; accepted = 0;
        const int at2[] = { 0x3098, ver, 0x3038 };
        ec = eglCreateContext(ed, ecfg, sh ? sh->ectx : NULL, at2);
    }
    if (!ec) return NULL;
    glx_ctx* c = calloc(1, sizeof *c);
    static unsigned long glx_ctx_next_id = 2;
    c->shim_id = glx_ctx_next_id++;
    c->profile_mask = 2;
    c->ectx = ec; c->cfg = cfg; c->ver = ver;
    c->robust = robust; c->reset = reset; c->flags = accepted;
    c->es_native = ae_is_es();
    return c;
}

static void* glx_make_ctx(void* xdpy, void* cfg, void* share, int ver) {
    return glx_make_ctx_ex(xdpy, cfg, share, ver, 0, 0, 0);
}

/* ================= GLX API ================= */
GLX_EXPORT void* glXChooseVisual(void* dpy, int screen, int* attribs) {
    void* ed = glx_display(dpy);
    if (!ed) return NULL;
    glx_fbconfig* cfgs[256];
    int n = glx_choose(ed, attribs, 0, (void**)cfgs, 256);
    if (!n) return NULL;
    glx_xvi* vi = glx_visual_by_id(dpy, (unsigned long)cfgs[0]->visual_id);
    if (!vi) return NULL;
    glx_vmap_put(vi->visualid, cfgs[0]);
    return vi;
}

GLX_EXPORT void* glXCreateContext(void* dpy, void* vis, void* share, int direct) {
    (void)vis; (void)direct;
    unsigned long vid = vis ? ((glx_xvi*)vis)->visualid : 0;
return glx_make_ctx(dpy, glx_vmap_get(vid), share, glx_es_version(1, 0, 0));
}

GLX_EXPORT void* glXCreateNewContext(void* dpy, void* cfg, int render_type, void* share, int direct) {
    (void)render_type; (void)direct;
    return glx_make_ctx(dpy, cfg, share, glx_es_version(1, 0, 0));
}

GLX_EXPORT void* glXCreateContextAttribsARB(void* dpy, void* cfg, void* share, int direct, const int* at) {
    (void)direct;
    glx_log_attribs("CreateContextAttribs", at, 1);
    int major = 0, minor = 0, profile = 0, flags = 0, strat = 0;
    for (; at && *at; at += 2) {
        if (at[0] == 0x2091) major = at[1];              /* CONTEXT_MAJOR_VERSION_ARB */
        else if (at[0] == 0x2092) minor = at[1];         /* CONTEXT_MINOR_VERSION_ARB */
        else if (at[0] == 0x9126) profile = at[1];       /* CONTEXT_PROFILE_MASK_ARB */
        else if (at[0] == 0x2094) flags = at[1];         /* CONTEXT_FLAGS_ARB */
        else if (at[0] == 0x8256)                        /* CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB */
            strat = (at[1] == 0x8252) ? 0x31BF : 0;      /* LOSE_CONTEXT_ON_RESET_ARB -> EGL_LOSE_CONTEXT_ON_RESET; NO_RESET_NOTIFICATION_ARB -> 0 */
    }
    int robust = (flags & 0x4) != 0;
    glx_ctx* gc = glx_make_ctx_ex(dpy, cfg, share,
                                  glx_es_version_ex(major, profile, 1, robust, strat != 0),
                                  robust, strat, flags);
    if (gc && (profile & 0x4)) gc->es_native = 1;       /* explicit ES profile requested */
    if (gc) {
        gc->want4 = (major >= 4) && !gc->es_native;
        gc->want_ver = (major > 0) ? (major * 10 + minor) : 0;
        if (profile & 1)      gc->profile_mask = 1;
        else if (profile & 2) gc->profile_mask = 2;
        else                  gc->profile_mask = 0;
    }
    return gc;
}

GLX_EXPORT void glXDestroyContext(void* dpy, void* ctx) {
    void* ed = glx_display(dpy);
    glx_ctx* c = ctx;
    if (!ed || !c) return;
    if (T_glx.ctx == c) { eglMakeCurrent(ed, NULL, NULL, NULL); T_glx.ctx = NULL; }
    eglDestroyContext(ed, c->ectx);
    if (c->shim_es_state) free(c->shim_es_state);
    free(c);
}

GLX_EXPORT int glXMakeContextCurrent(void* dpy, glx_xid draw, glx_xid read, void* ctx) {
    /* Same current context/drawables fast path as Mesa MakeContextCurrent()
     * (src/glx/glxcurrent.c:106): skip redundant EGL make-current. */
    if (ctx && T_glx.ctx == ctx && T_glx.dpy == dpy && T_glx.draw == draw &&
        T_glx.read == (read ? read : draw))
        return 1;   /* same context/drawables: avoid a full EGL make-current flush */
    void* ed = glx_display(dpy);
    if (!ed) return 0;
    if (T_glx.is_pix) glx_pixmap_sync_current();           /* finish previous pixmap before switching */
    glx_ctx* c = ctx;
    if (T_glx.ctx) {
        glx_fb_state_save(T_glx.ctx);
        glx_es_state_save(T_glx.ctx);
    }
    if (!c) {
        if (!eglMakeCurrent(ed, NULL, NULL, NULL)) return 0;
        memset(&T_glx, 0, sizeof T_glx);
        return 1;
    }
    void* s = NULL;
    if (draw) {
        s = glx_surface(ed, draw, c->cfg);
        if (!s) {
            if (glx_debug_enabled() || getenv("WGL_DEBUG"))
                fprintf(stderr, "[glx] eglCreateWindowSurface(win=0x%lx cfg=%p) failed, EGL err 0x%x\n",
                        (unsigned long)draw, c->cfg, eglGetError());
            return 0;
        }
    }
    if (!eglMakeCurrent(ed, s, s, c->ectx)) {
        if (glx_debug_enabled() || getenv("WGL_DEBUG"))
            fprintf(stderr, "[glx] eglMakeCurrent(surf=%p ctx=%p cfg=%p) failed, EGL err 0x%x\n",
                    s, c->ectx, c->cfg, eglGetError());
        return 0;
    }
    T_glx.ctx = c; T_glx.draw = draw; T_glx.read = read ? read : draw; T_glx.dpy = dpy;
    T_glx.is_pix = glx_is_pixmap(draw);
    T_glx.rt = NULL;
    glx_surface_apply_interval(ed, draw);
    glx_fb_state_load(c);
    glx_es_state_load(c);
    if (T_glx.is_pix) {
        int w = 0, h = 0, dp = 24;
        pthread_mutex_lock(&glx_mu);
        for (int i = 0; i < 64; i++) {
            if (glx_surfs[i].id == draw) {
                w = glx_surfs[i].w;
                h = glx_surfs[i].h;
                dp = glx_surfs[i].depth;
                break;
            }
        }
        pthread_mutex_unlock(&glx_mu);
        glx_rt* r = glx_rt_get(draw, w, h, dp);
        T_glx.rt = r;
        if (r) glx_rt_bind_raw(0x8D40, r->app_fbo);
    }
    pthread_once(&glx_renderbuffer_once, glx_install_renderbuffer_formats);
    glx_install_mem_hooks();
    { const char* le = getenv("GLX_LIMITS");
      if (le && le[0] && le[0] != '0' && G_mali) {
        typedef void (*LG)(unsigned, int*);
        LG lg = (LG)dlsym(G_mali, "glGetIntegerv");
        struct { unsigned e; const char* n; } ls[] = {
          {0x8F38,"MAX_IMAGE_UNITS"},{0x90CF,"MAX_COMBINED_IMAGE_UNIFORMS"},
          {0x90CE,"MAX_FRAGMENT_IMAGE_UNIFORMS"},{0x90CA,"MAX_VERTEX_IMAGE_UNIFORMS"},
          {0x91BD,"MAX_COMPUTE_IMAGE_UNIFORMS"},{0x8872,"MAX_TEXTURE_IMAGE_UNITS"},
          {0x8B4C,"MAX_COMBINED_TEXTURE_IMAGE_UNITS"},{0x886E,"MAX_COMBINED_STAGE_UNIFORMS?"},
          {0x90DA,"MAX_FRAGMENT_SSBO"},{0x90D6,"MAX_VERTEX_SSBO"},{0x90DD,"MAX_COMBINED_SSBO"},
          {0x8B4D,"MAX_FRAGMENT_UNIFORM_COMPONENTS"},{0x8B86,"MAX_FRAGMENT_UNIFORM_COMPONENTS?"},
          {0x8DFD,"MAX_FRAGMENT_UNIFORM_VECTORS"},{0x8B8C,"MAX_FRAGMENT_UNIFORM_VECTORS?"},
          {0x0D33,"MAX_TEXTURE_SIZE"},{0x8073,"MAX_3D_TEXTURE_SIZE"},{0x88FF,"MAX_ARRAY_TEXTURE_LAYERS"},
          {0x8D57,"MAX_COLOR_ATTACHMENTS"},{0x8CDF,"MAX_COLOR_ATTACHMENTS?"}
        };
        for (unsigned k = 0; k < sizeof ls/sizeof ls[0]; k++) { int v = -1; lg(ls[k].e, &v); fprintf(stderr, "[lim] %s(0x%x)=%d\n", ls[k].n, ls[k].e, v); }
      }
    }
    gl_crash_install();
    return 1;
}

GLX_EXPORT int glXMakeCurrent(void* dpy, glx_xid draw, void* ctx) {
    return glXMakeContextCurrent(dpy, draw, draw, ctx);
}

static void dl_swap(void);

GLX_EXPORT void glXSwapBuffers(void* dpy, glx_xid draw) {
    double p_enter;
    shim_p_swap_begin(&p_enter);
    void* ed = glx_display(dpy);
    void* s = glx_surface_find(draw);
    if (glx_is_pixmap(draw)) { if (T_glx.draw == draw) glx_pixmap_sync_current(); shim_p_swap_end(p_enter); return; }
    if (ed && s) {
        glx_surface_apply_interval(ed, draw);
        dl_swap();
        eglSwapBuffers(ed, s);
        glx_surface_mark_swap(draw);
        glx_tfp_frame++;
    }
    shim_p_swap_end(p_enter);
}

GLX_EXPORT void* glXGetCurrentContext(void)          { return T_glx.ctx; }
GLX_EXPORT glx_xid glXGetCurrentDrawable(void)       { return T_glx.draw; }
GLX_EXPORT glx_xid glXGetCurrentReadDrawable(void)   { return T_glx.read; }
GLX_EXPORT void* glXGetCurrentDisplay(void)          { return T_glx.dpy; }
GLX_EXPORT int glXIsDirect(void* dpy, void* ctx)     { (void)dpy; (void)ctx; return 1; }
GLX_EXPORT void glXWaitGL(void)                      { eglWaitClient(); if (T_glx.is_pix) glx_pixmap_sync_current(); }
GLX_EXPORT void glXWaitX(void) {
    /* GLX 1.4: prior X rendering calls must execute before subsequent GL
     * calls; ignored when no GLX context is current.  WSI has one XCB
     * connection shared with Xlib (XGetXCBConnection), so flush the Xlib
     * queue and round-trip through XSync. */
    if (!T_glx.ctx || !T_glx.dpy) return;
    if (glx_xlib() && GX.XSync) {
        GX.XSync(T_glx.dpy, 0);
        return;
    }
    xcb_connection_t* c = glx_xcb(T_glx.dpy);
    if (c) xcb_flush(c);
}
GLX_EXPORT void glXCopyContext(void* d, void* s, void* t, unsigned long m) { (void)d; (void)s; (void)t; (void)m; }
GLX_EXPORT void glXUseXFont(unsigned long font, int first, int count, int list) {
    (void)font; (void)first; (void)count; (void)list;
    if (glx_debug_enabled()) {
        fprintf(stderr, "[glx] glXUseXFont: Display lists are unsupported on GLES\n");
    }
}

GLX_EXPORT int glXQueryExtension(void* dpy, int* errb, int* evb) {
    (void)dpy; if (errb) *errb = 0; if (evb) *evb = 0; return 1;
}
GLX_EXPORT int glXQueryVersion(void* dpy, int* maj, int* min) {
    (void)dpy; if (maj) *maj = 1; if (min) *min = 4; return 1;
}
#define GLX_EXTS "GLX_ARB_get_proc_address GLX_ARB_create_context GLX_ARB_create_context_profile " \
    "GLX_EXT_create_context_es_profile GLX_EXT_create_context_es2_profile GLX_EXT_swap_control " \
    "GLX_SGI_swap_control GLX_MESA_swap_control GLX_EXT_visual_info GLX_ARB_multisample " \
    "GLX_MESA_query_renderer GLX_EXT_buffer_age GLX_ARB_create_context_robustness GLX_SGI_video_sync " \
    "GLX_OML_swap_method GLX_MESA_pixmap_colormap GLX_NV_delay_before_swap"

static const char* glx_extensions(void) {
    return glx_tfp_enabled() ? GLX_EXTS " GLX_EXT_texture_from_pixmap" : GLX_EXTS;
}
GLX_EXPORT const char* glXQueryExtensionsString(void* dpy, int screen) { (void)dpy; (void)screen; return glx_extensions(); }

GLX_EXPORT const char* glXQueryServerString(void* dpy, int screen, int name) {
    (void)dpy; (void)screen;
    return name == 1 ? "ARM" : (name == 2 ? "1.4" : glx_extensions());
}
GLX_EXPORT const char* glXGetClientString(void* dpy, int name) { return glXQueryServerString(dpy, 0, name); }

GLX_EXPORT int glXGetConfig(void* dpy, void* vis, int attrib, int* value) {
    void* ed = glx_display(dpy);
    if (!ed) return 1;                                   /* GLX_BAD_SCREEN-ish */
    glx_xvi* vi = (glx_xvi*)vis;
    if (vi && glx_xlib() &&
        vi->visualid != GX.XVisualIDFromVisual(GX.XDefaultVisual(dpy, vi->screen))) {
    
        if (vi->depth != 32) {
            if (attrib == 1) { *value = 0; return 0; }       /* GLX_USE_GL = False */
            return 4;                                        /* GLX_BAD_VISUAL */
        }
    }
    void* cfg = glx_vmap_get(vi ? vi->visualid : 0);
    if (!cfg) cfg = glx_default_cfg(ed);
    if (!cfg) return 1;
    return glx_fbattr(ed, cfg, attrib, value);
}

GLX_EXPORT void** glXGetFBConfigs(void* dpy, int screen, int* n) {
    (void)screen;
    void* ed = glx_display(dpy);
    if (n) *n = 0;
    if (!ed) return NULL;
    glx_ensure_configs(ed);
    pthread_mutex_lock(&glx_mu);
    int cnt = glx_cfgs_ready ? glx_ncfgs : 0;
    void** r = cnt ? malloc((size_t)cnt * sizeof(void*)) : NULL;
    if (r) for (int i = 0; i < cnt; i++) r[i] = &glx_cfgs[i];
    pthread_mutex_unlock(&glx_mu);
    if (r && n) *n = cnt;
    return r;
}

GLX_EXPORT void** glXChooseFBConfig(void* dpy, int screen, const int* attribs, int* n) {
    (void)screen;
    void* ed = glx_display(dpy);
    if (n) *n = 0;
    if (!ed) return NULL;
    void* tmp[GLX_MAX_FBCONFIGS];
    int cnt = glx_choose(ed, attribs, 1, tmp, GLX_MAX_FBCONFIGS);
    if (!cnt) return NULL;
    void** r = malloc((size_t)cnt * sizeof(void*));
    if (!r) return NULL;
    memcpy(r, tmp, (size_t)cnt * sizeof(void*));
    if (n) *n = cnt;
    return r;
}

GLX_EXPORT int glXGetFBConfigAttrib(void* dpy, void* cfg, int attr, int* v) {
    void* ed = glx_display(dpy);
    return ed ? glx_fbattr(ed, cfg, attr, v) : 1;
}

GLX_EXPORT void* glXGetVisualFromFBConfig(void* dpy, void* cfg) {
    glx_fbconfig* c = glx_find_cfg(cfg);
    if (glx_debug_enabled())
        fprintf(stderr, "[glx] GetVisualFromFBConfig cfg=%p found=%d vid=0x%x\n",
                cfg, c != NULL, c ? c->visual_id : 0);
    if (!c || !c->visual_id) return NULL;
    glx_xvi* vi = glx_visual_by_id(dpy, (unsigned long)c->visual_id);
    if (!vi && glx_debug_enabled())
        fprintf(stderr, "[glx] GetVisualFromFBConfig: XGetVisualInfo failed for 0x%x\n",
                c->visual_id);
    if (!vi) return NULL;
    glx_vmap_put(vi->visualid, cfg);
    return vi;
}

GLX_EXPORT glx_xid glXCreateWindow(void* dpy, void* cfg, glx_xid win, const int* at) {
    (void)at;
    void* ed = glx_display(dpy);
    if (!ed || !win || !glx_cfg_has_drawable(cfg, GLX_GLX_WINDOW_BIT)) return 0;
    return glx_surface(ed, win, cfg) ? win : 0;
}
GLX_EXPORT void glXDestroyWindow(void* dpy, glx_xid win) {
    void* ed = glx_display(dpy);
    unsigned gc = glx_is_pixmap(win) ? glx_pix_gc(win) : 0;
    if (gc && T_glx.draw == win) glx_pixmap_sync_current();
    void* s = glx_surface_drop(win);
    if (ed && s) eglDestroySurface(ed, s);
    if (gc) { xcb_connection_t* c = glx_xcb(dpy); if (c) { xcb_free_gc(c, gc); xcb_flush(c); } }
}

GLX_EXPORT glx_xid glXCreatePbuffer(void* dpy, void* cfg, const int* at) {
    void* ed = glx_display(dpy);
    if (!ed) return 0;
    if (!cfg) cfg = glx_default_cfg(ed);
    if (!glx_cfg_has_drawable(cfg, GLX_GLX_PBUFFER_BIT)) return 0;
    void* ecfg = glx_egl_config(ed, cfg);
    if (!ecfg) return 0;
    int w = 1, h = 1, preserved = 1, largest = 0;
    for (; at && *at; at += 2) {
        if (at[0] == 0x8041) w = at[1];                  /* PBUFFER_WIDTH */
        else if (at[0] == 0x8040) h = at[1];             /* PBUFFER_HEIGHT */
        else if (at[0] == 0x801B) preserved = at[1] != 0; /* PRESERVED_CONTENTS */
        else if (at[0] == 0x801C) largest = at[1] != 0;   /* LARGEST_PBUFFER */
    }
    if (w <= 0 || h <= 0) return 0;
    const int ea[] = { 0x3057, w, 0x3056, h, 0x3038 };
    void* s = eglCreatePbufferSurface(ed, ecfg, ea);
    if (!s) return 0;
    pthread_mutex_lock(&glx_mu);
    glx_xid id = glx_next_pb++;
    for (int i = 0; i < 64; i++) if (!glx_surfs[i].id) {
        glx_surfs[i] = (glx_surf){0};
        glx_surfs[i].id = id; glx_surfs[i].surf = s; glx_surfs[i].cfg = cfg;
        glx_surfs[i].is_pb = 1; glx_surfs[i].w = w; glx_surfs[i].h = h;
        glx_surfs[i].swap_interval = 1; glx_surfs[i].preserved = preserved;
        glx_surfs[i].largest = largest;
        break;
    }
    pthread_mutex_unlock(&glx_mu);
    return id;
}
GLX_EXPORT void glXDestroyPbuffer(void* dpy, glx_xid pb) { glXDestroyWindow(dpy, pb); }

GLX_EXPORT glx_xid glXCreateGLXPixmap(void* d, void* v, unsigned long p) {
    if (!v) return 0;
    void* ed = glx_display(d);
    if (!ed) return 0;
    glx_ensure_configs(ed);      /* the visual may come straight from Xlib */
    glx_xvi* vi = (glx_xvi*)v;
    void* cfg = glx_cfg_for_visual(vi->visualid, GLX_GLX_PIXMAP_BIT);
    if (!cfg) return 0;
    return glx_pixmap_create(d, cfg, p);
}

/* GLX_MESA_pixmap_colormap: the colormap only matters for color-index and
 * grayscale visuals. All of our configs are TrueColor, so it is ignored. */
GLX_EXPORT glx_xid glXCreateGLXPixmapMESA(void* d, void* v, unsigned long p,
                                          unsigned long cmap) {
    (void)cmap;
    return glXCreateGLXPixmap(d, v, p);
}

GLX_EXPORT glx_xid glXCreatePixmap(void* d, void* c, unsigned long p, const int* a) {
    int has_tfp = 0;
    for (const int* attr = a; attr && attr[0]; attr += 2)
        if (attr[0] == 0x20D5 || attr[0] == 0x20D6 || attr[0] == 0x20D7) has_tfp = 1;
    if (a && a[0]) return has_tfp ? glx_tfp_create(d, c, p, a) : 0;
    return glx_pixmap_create(d, c, p);
}

GLX_EXPORT void glXDestroyGLXPixmap(void* d, glx_xid p) { glXDestroyWindow(d, p); }

/* Release the GL texture's image, not just the EGLImage handle.  GLX TFP makes
 * all bound texture images NULL at Release; eglDestroyImageKHR alone leaves
 * the texture image live.  Multiple textures may bind one color buffer. */
static int glx_tfp_damage_env(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("GLX_TFP_DAMAGE");
        v = !(e && e[0] == '0');
    }
    return v;
}

static xcb_connection_t* glx_tfp_dconn(void* xdpy) {
    static struct { void* dpy; xcb_connection_t* c; } cache[4];
    static int n;
    if (!xdpy) return NULL;
    for (int i = 0; i < n; i++)
        if (cache[i].dpy == xdpy) return cache[i].c;
    const char* name = NULL;
    static const char* (*xds)(void*);
    if (!xds) *(void**)&xds = dlsym(RTLD_DEFAULT, "XDisplayString");
    if (xds) name = xds(xdpy);
    if (!name || !*name) name = getenv("DISPLAY");
    if (!name || !*name) return NULL;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", name);
    int scr = 0;
    xcb_connection_t* c = xcb_connect(buf, &scr);
    if (!c || xcb_connection_has_error(c)) {
        if (c) xcb_disconnect(c);
        return NULL;
    }
    if (n >= 4) { xcb_disconnect(c); return NULL; }
    cache[n].dpy = xdpy;
    cache[n].c = c;
    n++;
    return c;
}

static void glx_tfp_harvest_events(xcb_connection_t* c) {
    if (!c) return;
    const xcb_query_extension_reply_t* de = xcb_get_extension_data(c, &xcb_damage_id);
    int base = (de && de->present) ? de->first_event : -1;
    if (base < 0) return;
    xcb_generic_event_t* ev;
    while ((ev = xcb_poll_for_event(c)) != NULL) {
        if ((ev->response_type & 0x7f) == base + XCB_DAMAGE_NOTIFY) {
            xcb_damage_notify_event_t* dn = (xcb_damage_notify_event_t*)ev;
            for (int i = 0; i < 64; i++) {
                glx_texpix* t = &glx_texpixmaps[i];
                if (!t->id || t->damage != dn->damage) continue;
                int x1 = dn->area.x, y1 = dn->area.y;
                int x2 = x1 + dn->area.width, y2 = y1 + dn->area.height;
                if (x1 < 0) x1 = 0;
                if (y1 < 0) y1 = 0;
                if (x2 > t->width) x2 = t->width;
                if (y2 > t->height) y2 = t->height;
                if (x2 <= x1 || y2 <= y1) { x1 = 0; y1 = 0; x2 = t->width; y2 = t->height; }
                if (!t->dmg_have) {
                    t->dmg_x1 = x1; t->dmg_y1 = y1; t->dmg_x2 = x2; t->dmg_y2 = y2;
                    t->dmg_have = 1;
                } else {
                    if (x1 < t->dmg_x1) t->dmg_x1 = x1;
                    if (y1 < t->dmg_y1) t->dmg_y1 = y1;
                    if (x2 > t->dmg_x2) t->dmg_x2 = x2;
                    if (y2 > t->dmg_y2) t->dmg_y2 = y2;
                }
                t->damage_pending = 1;
                break;
            }
        }
        free(ev);
    }
}

static int glx_damage_supported(xcb_connection_t* c) {
    static struct { xcb_connection_t* c; int v; } cache[8];
    static int n;
    if (!c) return 0;
    for (int i = 0; i < n; i++)
        if (cache[i].c == c) return cache[i].v;
    int v = 0;
    if (glx_tfp_damage_env()) {
        const xcb_query_extension_reply_t* de = xcb_get_extension_data(c, &xcb_damage_id);
        const xcb_query_extension_reply_t* xe = xcb_get_extension_data(c, &xcb_xfixes_id);
        if (de && de->present && xe && xe->present) {
            xcb_generic_error_t* err = NULL;
            xcb_damage_query_version_reply_t* r =
                xcb_damage_query_version_reply(c,
                    xcb_damage_query_version(c, 1, 1), &err);
            int dok = 0;
            if (r) { if (r->major_version >= 1) dok = 1; free(r); }
            free(err); err = NULL;
            xcb_xfixes_query_version_reply_t* xr =
                xcb_xfixes_query_version_reply(c,
                    xcb_xfixes_query_version(c, 4, 0), &err);
            int xok = 0;
            if (xr) { if (xr->major_version >= 4) xok = 1; free(xr); }
            free(err);
            if (dok && xok) v = 1;
        }
    }
    if (n < 8) { cache[n].c = c; cache[n].v = v; n++; }
    return v;
}

static void glx_tfp_damage_destroy(glx_texpix* t) {
    if (!t->dpy) return;
    xcb_connection_t* c = glx_tfp_dconn(t->dpy);
    if (!c) c = glx_xcb(t->dpy);
    if (c) {
        if (t->damage_region) xcb_xfixes_destroy_region(c, t->damage_region);
        if (t->damage) xcb_damage_destroy(c, t->damage);
    }
    t->damage = 0;
    t->damage_region = 0;
    t->damage_ok = 0;
}

static void glx_tfp_damage_init(glx_texpix* t, xcb_connection_t* c) {
    if (t->damage_ok || t->damage || !c || !glx_damage_supported(c)) return;
    xcb_damage_damage_t d = xcb_generate_id(c);
    xcb_generic_error_t* err = xcb_request_check(c,
        xcb_damage_create_checked(c, d, (xcb_drawable_t)t->pixmap,
                                  XCB_DAMAGE_REPORT_LEVEL_BOUNDING_BOX));
    if (err) { free(err); return; }
    t->damage = d;
    t->damage_region = 0;
    t->damage_ok = 1;
}

static void glx_tfp_damage_clear(glx_texpix* t, xcb_connection_t* c) {
    if (t->damage_ok && c)
        xcb_damage_subtract(c, t->damage, XCB_NONE, XCB_NONE);
}

static int glx_tfp_ensure_pixels(glx_texpix* t) {
    size_t n = (size_t)t->width * (size_t)t->height * 4u;
    if (!n) return 0;
    if (!t->pixels || t->pixels_cap < n) {
        unsigned char* p = realloc(t->pixels, n);
        if (!p) return 0;
        t->pixels = p;
        t->pixels_cap = n;
    }
    return 1;
}

static uint32_t glx_tfp_decode_pixel(const uint8_t* p, int bpp, int msb)
{
    if (bpp == 32)
        return msb ? ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                     ((uint32_t)p[2] << 8) | p[3]
                   : ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
                     ((uint32_t)p[1] << 8) | p[0];
    if (bpp == 24)
        return msb ? ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]
                   : ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
    if (bpp == 16)
        return msb ? ((uint32_t)p[0] << 8) | p[1]
                   : ((uint32_t)p[1] << 8) | p[0];
    if (bpp == 8) return p[0];
    return 0;
}

static uint8_t glx_tfp_channel(uint32_t px, unsigned long mask)
{
    if (!mask) return 0;
    int shift = __builtin_ctzll(mask);
    int bits = __builtin_popcountll(mask);
    uint32_t v = (uint32_t)(((unsigned long)px & mask) >> shift);
    if (bits >= 8) return (uint8_t)(v >> (bits - 8));
    return (uint8_t)((v * 255u) / ((1u << bits) - 1u));
}

static int glx_tfp_shm_supported(xcb_connection_t* c) {
    static struct { xcb_connection_t* c; int v; } cache[8];
    static int n;
    if (!c) return 0;
    for (int i = 0; i < n; i++)
        if (cache[i].c == c) return cache[i].v;
    int v = 0;
    const xcb_query_extension_reply_t* se = xcb_get_extension_data(c, &xcb_shm_id);
    if (se && se->present) {
        xcb_generic_error_t* err = NULL;
        xcb_shm_query_version_reply_t* r =
            xcb_shm_query_version_reply(c, xcb_shm_query_version(c), &err);
        if (r) {
            if (r->major_version > 1 ||
                (r->major_version == 1 && r->minor_version >= 2)) v = 1;
            free(r);
        }
        free(err);
    }
    if (n < 8) { cache[n].c = c; cache[n].v = v; n++; }
    return v;
}

static void glx_tfp_shm_destroy(glx_texpix* t) {
    if (t->shm_conn && t->shm_seg) {
        xcb_shm_detach(t->shm_conn, t->shm_seg);
        xcb_flush(t->shm_conn);
    }
    if (t->shm_map && t->shm_map != MAP_FAILED) munmap(t->shm_map, t->shm_cap);
    if (t->shm_fd > 0) close(t->shm_fd);
    t->shm_seg = 0;
    t->shm_conn = NULL;
    t->shm_fd = -1;
    t->shm_map = NULL;
    t->shm_cap = 0;
    t->shm_ok = 0;
    t->shm_tried = 0;
}

static int glx_tfp_shm_ensure(glx_texpix* t, xcb_connection_t* c) {
    if (t->shm_tried) return t->shm_ok;
    t->shm_tried = 1;
    if (!c || !glx_tfp_shm_supported(c)) return 0;
    size_t n = (size_t)t->width * (size_t)t->height * 4u;
    if (!n) return 0;
    int fd = (int)syscall(SYS_memfd_create, "wsi-tfp", 1 /* MFD_CLOEXEC */);
    if (fd < 0) {
        char path[] = "/tmp/wsi-tfp-XXXXXX";
        fd = mkstemp(path);
        if (fd >= 0) unlink(path);
    }
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)n) != 0) { close(fd); return 0; }
    void* map = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) { close(fd); return 0; }
    xcb_shm_seg_t seg = xcb_generate_id(c);
    xcb_generic_error_t* err = xcb_request_check(c,
        xcb_shm_attach_fd_checked(c, seg, fd, 0));
    if (err) {
        free(err);
        munmap(map, n);
        close(fd);
        return 0;
    }
    t->shm_fd = fd;
    t->shm_seg = seg;
    t->shm_conn = c;
    t->shm_map = (unsigned char*)map;
    t->shm_cap = n;
    t->shm_ok = 1;
    if (glx_debug_enabled())
        fprintf(stderr, "[glx] TFP SHM %dx%d attached\n", t->width, t->height);
    return 1;
}

/* Native 32bpp little-endian BGRX/BGRA pixmap layout can be uploaded directly
 * with GL_BGRA instead of converting every pixel to RGBA on the CPU. */
static int glx_tfp_raw_layout(glx_texpix* t, xcb_connection_t* c, int* force_alpha) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("GLX_TFP_RAW");
        v = !(e && e[0] == '0');
    }
    if (!v || !c) return 0;
    const xcb_setup_t* setup = xcb_get_setup(c);
    if (setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST) return 0;
    int bpp = 0;
    xcb_format_iterator_t fit = xcb_setup_pixmap_formats_iterator(setup);
    for (; fit.rem; xcb_format_next(&fit)) {
        if (fit.data->depth == t->depth) {
            bpp = fit.data->bits_per_pixel;
            break;
        }
    }
    if (bpp != 32) return 0;
    unsigned long rm = t->depth == 32 ? glx_argb_masks[0] : glx_root_masks[0];
    unsigned long gm = t->depth == 32 ? glx_argb_masks[1] : glx_root_masks[1];
    unsigned long bm = t->depth == 32 ? glx_argb_masks[2] : glx_root_masks[2];
    if (rm != 0xff0000UL || gm != 0xff00UL || bm != 0xffUL) return 0;
    if (t->depth == 24) { *force_alpha = 1; return 1; }
    if (t->depth == 32) {
        unsigned long am = 0xffffffffUL & ~(rm | gm | bm);
        if (am == 0) { *force_alpha = 1; return 1; }
        if (am == 0xff000000UL) { *force_alpha = 0; return 1; }
    }
    return 0;
}

static int glx_tfp_shm_copy(glx_texpix* t, int x, int y, int w, int h, int force_alpha) {
    if (!t->shm_ok || !t->shm_map || !t->pixels) return 0;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x + w > t->width || y + h > t->height) return 0;
    size_t need = (size_t)w * (size_t)h * 4u;
    if (need > t->shm_cap) return 0;
    size_t src_row = (size_t)w * 4u;
    for (int yy = 0; yy < h; yy++) {
        uint32_t* d = (uint32_t*)(void*)(t->pixels +
            ((size_t)(y + yy) * (size_t)t->width + (size_t)x) * 4u);
        const uint8_t* s = t->shm_map + (size_t)yy * src_row;
        if (force_alpha) {
            const uint32_t* s32 = (const uint32_t*)(const void*)s;
            for (int xx = 0; xx < w; xx++) d[xx] = s32[xx] | 0xff000000u;
        } else {
            memcpy(d, s, src_row);
        }
    }
    return 1;
}

static int glx_tfp_shm_fetch(glx_texpix* t, xcb_connection_t* c,
                             int x, int y, int w, int h, int force_alpha) {
    if (!t->shm_ok || !t->shm_map || !t->pixels) return 0;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x + w > t->width || y + h > t->height) return 0;
    size_t need = (size_t)w * (size_t)h * 4u;
    if (need > t->shm_cap) return 0;
    xcb_generic_error_t* err = NULL;
    xcb_shm_get_image_reply_t* r = xcb_shm_get_image_reply(c,
        xcb_shm_get_image(c, (xcb_drawable_t)t->pixmap, (int16_t)x, (int16_t)y,
                          (uint16_t)w, (uint16_t)h, ~0u,
                          XCB_IMAGE_FORMAT_Z_PIXMAP, t->shm_seg, 0), &err);
    if (!r || err) {
        free(r);
        free(err);
        t->shm_ok = 0;
        return 0;
    }
    free(r);
    return glx_tfp_shm_copy(t, x, y, w, h, force_alpha);
}

static int glx_tfp_decode_sub(glx_texpix* t, xcb_connection_t* c,
                              xcb_get_image_reply_t* r, int dx, int dy,
                              int rw, int rh) {
    if (!t->pixels || dx < 0 || dy < 0 || rw <= 0 || rh <= 0 ||
        dx + rw > t->width || dy + rh > t->height) return 0;
    const xcb_setup_t* setup = xcb_get_setup(c);
    int bpp = 0, pad = 0;
    xcb_format_iterator_t fit = xcb_setup_pixmap_formats_iterator(setup);
    for (; fit.rem; xcb_format_next(&fit)) {
        if (fit.data->depth == t->depth) {
            bpp = fit.data->bits_per_pixel;
            pad = fit.data->scanline_pad;
            break;
        }
    }
    if (!bpp) { bpp = 32; pad = 32; }
    if (pad < 8) pad = 8;
    size_t row_bits = (size_t)rw * (size_t)bpp;
    size_t stride = ((row_bits + (size_t)pad - 1) / (size_t)pad) * (size_t)(pad / 8);
    const uint8_t* s = xcb_get_image_data(r);
    if (!s || (size_t)xcb_get_image_data_length(r) < stride * (size_t)rh) return 0;
    int msb = setup->image_byte_order == XCB_IMAGE_ORDER_MSB_FIRST;
    unsigned long rm = t->depth == 32 ? glx_argb_masks[0] : glx_root_masks[0];
    unsigned long gm = t->depth == 32 ? glx_argb_masks[1] : glx_root_masks[1];
    unsigned long bm = t->depth == 32 ? glx_argb_masks[2] : glx_root_masks[2];
    uint32_t all = bpp >= 32 ? 0xffffffffu : ((1u << bpp) - 1u);
    unsigned long am = (t->depth == 32) ? (all & ~(rm | gm | bm)) : 0;
    int bytes = bpp / 8;
    if (bytes <= 0) return 0;
    /* Common Xorg/Termux:X11 ZPixmap layout: little-endian 24/32bpp with
     * standard RGB masks (memory order B,G,R[,A]).  Specialize the pixel copy
     * loop; this is the hot path for compositor frame updates. */
    if (!msb && rm == 0xff0000UL && gm == 0xff00UL && bm == 0xffUL &&
        (bytes == 4 || bytes == 3)) {
        int use_a = (t->depth == 32 && am && bytes == 4 && am == 0xff000000UL);
        for (int y = 0; y < rh; y++) {
            const uint8_t* row = s + (size_t)y * stride;
            uint8_t* dst = t->pixels + ((size_t)(dy + y) * (size_t)t->width +
                                        (size_t)dx) * 4u;
            if (bytes == 4) {
                for (int x = 0; x < rw; x++) {
                    dst[0] = row[2]; dst[1] = row[1]; dst[2] = row[0];
                    dst[3] = use_a ? row[3] : 0xff;
                    row += 4; dst += 4;
                }
            } else {
                for (int x = 0; x < rw; x++) {
                    dst[0] = row[2]; dst[1] = row[1]; dst[2] = row[0];
                    dst[3] = 0xff;
                    row += 3; dst += 4;
                }
            }
        }
        return 1;
    }
    for (int y = 0; y < rh; y++) {
        const uint8_t* row = s + (size_t)y * stride;
        for (int x = 0; x < rw; x++) {
            uint32_t px = glx_tfp_decode_pixel(row + (size_t)x * (size_t)bytes, bpp, msb);
            uint8_t* dst = t->pixels + ((size_t)(dy + y) * (size_t)t->width +
                                        (size_t)(dx + x)) * 4u;
            dst[0] = glx_tfp_channel(px, rm);
            dst[1] = glx_tfp_channel(px, gm);
            dst[2] = glx_tfp_channel(px, bm);
            dst[3] = (t->depth == 32 && am) ? glx_tfp_channel(px, am) : 0xff;
        }
    }
    return 1;
}

static int glx_tfp_fetch_full(glx_texpix* t, xcb_connection_t* c) {
    if (!c || !glx_tfp_ensure_pixels(t)) return 0;
    int force_a = 0;
    if (glx_tfp_raw_layout(t, c, &force_a) && glx_tfp_shm_ensure(t, c) &&
        glx_tfp_shm_fetch(t, c, 0, 0, t->width, t->height, force_a)) {
        t->cache_raw = 1;
        t->pixels_valid = 1;
        return 1;
    }
    t->cache_raw = 0;
    xcb_get_image_reply_t* r = xcb_get_image_reply(c,
        xcb_get_image(c, XCB_IMAGE_FORMAT_Z_PIXMAP, (xcb_drawable_t)t->pixmap,
                      0, 0, (uint16_t)t->width, (uint16_t)t->height, ~0u), NULL);
    if (!r) return 0;
    int ok = glx_tfp_decode_sub(t, c, r, 0, 0, t->width, t->height);
    free(r);
    if (ok) t->pixels_valid = 1;
    return ok;
}

static int glx_tfp_fetch_rect(glx_texpix* t, xcb_connection_t* c,
                              int x, int y, int w, int h) {
    if (!c || !glx_tfp_ensure_pixels(t)) return 0;
    if (t->cache_raw) {
        int force_a = 0;
        if (!glx_tfp_raw_layout(t, c, &force_a)) return 0;
        return glx_tfp_shm_fetch(t, c, x, y, w, h, force_a);
    }
    xcb_get_image_reply_t* r = xcb_get_image_reply(c,
        xcb_get_image(c, XCB_IMAGE_FORMAT_Z_PIXMAP, (xcb_drawable_t)t->pixmap,
                      (int16_t)x, (int16_t)y, (uint16_t)w, (uint16_t)h, ~0u), NULL);
    if (!r) return 0;
    int ok = glx_tfp_decode_sub(t, c, r, x, y, w, h);
    free(r);
    return ok;
}

/* Start a damaged-region refresh.  The raw SHM path queues the server request
 * without waiting so several damaged pixmaps can be fetched in one batch;
 * the non-SHM path completes synchronously.  Returns 1 if a request is in
 * flight for glx_tfp_poll_damage_finish(). */
static int glx_tfp_poll_damage_begin(glx_texpix* t, xcb_connection_t* c) {
    if (!t->damage_ok || !c) return 0;
    t->damage_full = 0;
    t->ndrects = 0;
    int x1 = t->dmg_have ? t->dmg_x1 : 0;
    int y1 = t->dmg_have ? t->dmg_y1 : 0;
    int x2 = t->dmg_have ? t->dmg_x2 : t->width;
    int y2 = t->dmg_have ? t->dmg_y2 : t->height;
    t->dmg_have = 0;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > t->width) x2 = t->width;
    if (y2 > t->height) y2 = t->height;
    if (x2 <= x1 || y2 <= y1) { x1 = 0; y1 = 0; x2 = t->width; y2 = t->height; }
    /* Clear the server-side damage region; the event's bounding box is the
     * damage we are about to sample.  No reply is needed. */
    xcb_damage_subtract(c, t->damage, XCB_NONE, XCB_NONE);
    if (!glx_tfp_ensure_pixels(t)) { t->damage_ok = 0; return 0; }
    int rw = x2 - x1, rh = y2 - y1;
    int force_a = 0;
    size_t need = (size_t)rw * (size_t)rh * 4u;
    if (t->cache_raw && t->shm_ok && glx_tfp_raw_layout(t, c, &force_a) &&
        need && need <= t->shm_cap) {
        if (rw == t->width && rh == t->height) {
            t->damage_full = 1;
        } else {
            t->drects[0].x = x1; t->drects[0].y = y1;
            t->drects[0].w = rw; t->drects[0].h = rh;
            t->ndrects = 1;
        }
        t->shm_cookie = xcb_shm_get_image(c, (xcb_drawable_t)t->pixmap,
            (int16_t)x1, (int16_t)y1, (uint16_t)rw, (uint16_t)rh, ~0u,
            XCB_IMAGE_FORMAT_Z_PIXMAP, t->shm_seg, 0);
        t->shm_inflight = 1;
        t->inf_x = x1; t->inf_y = y1;
        t->inf_w = rw; t->inf_h = rh;
        t->inf_force = force_a;
        return 1;
    }
    if (rw == t->width && rh == t->height) {
        t->damage_full = 1;
        if (!glx_tfp_fetch_full(t, c)) { t->damage_ok = 0; return 0; }
    } else if (!glx_tfp_fetch_rect(t, c, x1, y1, rw, rh)) {
        t->damage_ok = 0;
        return 0;
    } else {
        t->drects[0].x = x1; t->drects[0].y = y1;
        t->drects[0].w = rw; t->drects[0].h = rh;
        t->ndrects = 1;
    }
    if (glx_tfp_stats_on()) {
        glx_tfp_stat_fetch_bytes += (unsigned long)rw * (unsigned long)rh * 4ul;
        glx_tfp_stat_fetches++;
    }
    t->damage_seq++;
    return 0;
}

static int glx_tfp_poll_damage_finish(glx_texpix* t, xcb_connection_t* c) {
    if (!t->shm_inflight) return 1;
    t->shm_inflight = 0;
    xcb_generic_error_t* err = NULL;
    xcb_shm_get_image_reply_t* r = xcb_shm_get_image_reply(c, t->shm_cookie, &err);
    int ok = r && !err;
    free(r);
    free(err);
    if (!ok || !glx_tfp_shm_copy(t, t->inf_x, t->inf_y, t->inf_w, t->inf_h,
                                 t->inf_force)) {
        t->shm_ok = 0;
        t->damage_ok = 0;
        return 0;
    }
    if (glx_tfp_stats_on()) {
        glx_tfp_stat_fetch_bytes += (unsigned long)t->inf_w * (unsigned long)t->inf_h * 4ul;
        glx_tfp_stat_fetches++;
    }
    t->damage_seq++;
    return 1;
}

/* Upload t->pixels (full image or a subrect) to the currently bound 2D
 * texture, preserving caller unpack/PBO state.  Internal TFP uploads bypass
 * the application TexImage release hook. */
typedef void (*TFP_teximg)(unsigned,int,int,int,int,int,unsigned,unsigned,const void*);
static void glx_tfp_upload_gl(glx_texpix* t, const unsigned char* data,
                              int x, int y, int w, int h, int allocate) {
    int up[4] = {0, 0, 0, 4}, upbo = 0;
    static const unsigned upn[4] = {0x0CF2, 0x0CF3, 0x0CF4, 0x0CF5};
    for (int k = 0; k < 4; k++) glGetIntegerv(upn[k], &up[k]);
    glGetIntegerv(0x88EF, &upbo);                /* GL_PIXEL_UNPACK_BUFFER_BINDING */
    if (p_glPixelStorei) {
        void (*ps)(unsigned, int) = (void (*)(unsigned, int))p_glPixelStorei;
        ps(0x0CF2, (x == 0 && w == t->width) ? 0 : t->width);
        ps(0x0CF3, 0);
        ps(0x0CF4, 0);
        ps(0x0CF5, 1);
    }
    if (upbo) glBindBuffer(0x88EF, 0);
    static TFP_teximg real_ti, real_tsub;
    if (!real_ti) real_ti = (TFP_teximg)dlsym(G_mali, "glTexImage2D");
    if (!real_tsub) real_tsub = (TFP_teximg)dlsym(G_mali, "glTexSubImage2D");
    unsigned ifmt = t->cache_raw ? 0x80E1u : 0x1908u; /* GL_BGRA_EXT or GL_RGBA */
    unsigned fmt = t->cache_raw ? 0x80E1u : 0x1908u;
    double ut0 = glx_tfp_stats_on() ? glx_tfp_now_ms() : 0.0;
    if (real_ti && real_tsub) {
        if (allocate)
            real_ti(0x0DE1, 0, (int)ifmt, t->width, t->height, 0, fmt, 0x1401, data);
        else
            real_tsub(0x0DE1, 0, x, y, w, h, fmt, 0x1401, data);
    }
    if (ut0 > 0.0) {
        glx_tfp_stat_upload_ms += glx_tfp_now_ms() - ut0;
        glx_tfp_stat_upload_bytes += (unsigned long)w * (unsigned long)h * 4ul;
        glx_tfp_stat_uploads++;
    }
    if (upbo) glBindBuffer(0x88EF, (unsigned)upbo);
    if (p_glPixelStorei) {
        void (*ps)(unsigned, int) = (void (*)(unsigned, int))p_glPixelStorei;
        for (int k = 0; k < 4; k++) ps(upn[k], up[k]);
    }
}

static void (*glx_tfp_img_target)(unsigned, void*);
static int glx_tfp_try_pixmap_image(void* dpy, glx_texpix* t) {
    if (t->ahb || t->image) return t->image != NULL;
    void* ed = glx_display(dpy);
    if (!ed) return 0;
    void* img = eglCreateImageKHR(ed, NULL, 0x30B0 /*EGL_NATIVE_PIXMAP_KHR*/,
                                  (void*)(uintptr_t)t->pixmap, NULL);
    if (!img) { (void)eglGetError(); return 0; }
    t->image = img;
    return 1;
}
static int glx_tfp_bind_egl_image(unsigned target, void* img) {
    if (!glx_tfp_img_target)
        glx_tfp_img_target = (void (*)(unsigned, void*))eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (!glx_tfp_img_target || !img) return 0;
    glx_tfp_img_target(target, img);
    return 1;
}

static int glx_tfp_upload_to_bind(glx_texpix* t, glx_tfp_bind* b, int use_damage) {
    int old_act = 0, old_bind = 0;
    glGetIntegerv(0x84E0, &old_act);
    if (p_glActiveTexture) ((void (*)(unsigned))p_glActiveTexture)(0x84C0);
    glGetIntegerv(0x8069, &old_bind);
    glBindTexture(0x0DE1, b->texture);
    int need_alloc = !b->uploaded || b->raw_alloc != t->cache_raw;
    if (use_damage && t->damage_ok) {
        if (need_alloc || t->damage_full || t->ndrects == 0) {
            glx_tfp_upload_gl(t, t->pixels, 0, 0, t->width, t->height, need_alloc);
        } else {
            for (int i = 0; i < t->ndrects; i++) {
                const glx_tfp_rect* r = &t->drects[i];
                const unsigned char* src = t->pixels +
                    ((size_t)r->y * (size_t)t->width + (size_t)r->x) * 4u;
                glx_tfp_upload_gl(t, src, r->x, r->y, r->w, r->h, 0);
            }
        }
        b->uploaded = 1;
        b->raw_alloc = t->cache_raw;
        b->seen_seq = t->damage_seq;
    } else {
        glx_tfp_upload_gl(t, t->pixels, 0, 0, t->width, t->height, need_alloc);
        b->uploaded = 1;
        b->raw_alloc = t->cache_raw;
        b->seen_seq = t->damage_seq;
        b->seen_frame = glx_tfp_frame;
    }
    if (t->mipmap) glGenerateMipmap(0x0DE1);
    glBindTexture(0x0DE1, (unsigned)old_bind);
    if (p_glActiveTexture) ((void (*)(unsigned))p_glActiveTexture)((unsigned)old_act);
    return 1;
}

static const unsigned glx_tfp_swz_names[4] = { 0x8E42, 0x8E43, 0x8E44, 0x8E45 };
static void glx_tfp_save_swizzle(glx_tfp_bind* b, unsigned target) {
    if (!b || b->swz_saved) return;
    for (int k = 0; k < 4; k++) {
        int v = 0;
        glGetTexParameteriv(target, glx_tfp_swz_names[k], &v);
        b->swz[k] = v;
    }
    b->swz_saved = 1;
}
static void glx_tfp_restore_swizzle(glx_tfp_bind* b, unsigned target) {
    if (!b || !b->swz_saved) return;
    for (int k = 0; k < 4; k++)
        glTexParameteri(target, glx_tfp_swz_names[k], b->swz[k]);
    b->swz_saved = 0;
}
static void glx_tfp_apply_xrgb_swizzle(glx_tfp_bind* b) {
    glx_tfp_save_swizzle(b, 0x0DE1);
    glTexParameteri(0x0DE1, 0x8E42, 0x1905); /* swizzle R <- B */
    glTexParameteri(0x0DE1, 0x8E44, 0x1903); /* swizzle B <- R */
    glTexParameteri(0x0DE1, 0x8E45, 1);      /* XRGB alpha = 1 */
}

/* Detach all TFP bindings belonging to the current context. */
static int glx_tfp_detach_ctx(glx_texpix* t, glx_ctx* ctx) {
    if (!t || !ctx || !p_glActiveTexture) return 0;
    int old_unit = 0;
    glGetIntegerv(0x84E0, &old_unit);       /* GL_ACTIVE_TEXTURE */
    for (int i = t->nbind - 1; i >= 0; i--) {
        glx_tfp_bind* b = &t->binds[i];
        if (b->ctx != ctx) continue;
        if (b->texture && p_glIsTexture &&
            ((unsigned char (*)(unsigned))p_glIsTexture)(b->texture)) {
            ((void (*)(unsigned))p_glActiveTexture)(b->unit);
            int old_texture = 0;
            glGetIntegerv(0x8069, &old_texture);    /* GL_TEXTURE_BINDING_2D */
            if ((unsigned)old_texture != b->texture)
                glBindTexture(0x0DE1, b->texture);
            glx_tfp_restore_swizzle(b, 0x0DE1);
            glx_tfp_internal_upload++;
            glTexImage2D(0x0DE1, 0, 0x1908, 0, 0, 0, 0x1908, 0x1401, NULL);
            glx_tfp_internal_upload--;
            if ((unsigned)old_texture != b->texture)
                glBindTexture(0x0DE1, (unsigned)old_texture);
        }
        t->binds[i] = t->binds[--t->nbind];
    }
    ((void (*)(unsigned))p_glActiveTexture)((unsigned)old_unit);
    return 1;
}

static int glx_tfp_detach(glx_texpix* texture) {
    if (!texture->nbind) return 1;
    if (!T_glx.ctx || !p_glActiveTexture) {
        fprintf(stderr, "[glx] TFP release needs the context used at bind (pixmap 0x%lx)\n",
                (unsigned long)texture->id);
        return 0;
    }
    glx_tfp_detach_ctx(texture, T_glx.ctx);
    return texture->nbind == 0;
}

static void glx_tfp_destroy_image(glx_texpix* t) {
    if (!t->image) return;
    void* ed = t->dpy ? glx_display(t->dpy) : NULL;
    if (ed) eglDestroyImageKHR(ed, t->image);
    t->image = NULL;
}

static void glx_tfp_texture_deleted(unsigned tex) {
    if (!tex) return;
    for (int i = 0; i < 64; i++) {
        glx_texpix* t = &glx_texpixmaps[i];
        if (!t->id) continue;
        int removed = 0;
        for (int j = t->nbind - 1; j >= 0; j--) {
            if (t->binds[j].texture == tex) {
                t->binds[j] = t->binds[--t->nbind];
                removed = 1;
            }
        }
        if (removed && t->nbind == 0) {
            t->release_pending = 0;
            glx_tfp_destroy_image(t);
        }
    }
}

static void glx_tfp_texture_respecified(unsigned tex) {
    if (!tex) return;
    for (int i = 0; i < 64; i++) {
        glx_texpix* t = &glx_texpixmaps[i];
        if (!t->id) continue;
        int hit = 0;
        for (int j = 0; j < t->nbind; j++)
            if (t->binds[j].texture == tex) { hit = 1; break; }
        if (!hit) continue;
        if (T_glx.ctx) glx_tfp_detach_ctx(t, T_glx.ctx);
        if (t->nbind) t->release_pending = 1;
        else { t->release_pending = 0; glx_tfp_destroy_image(t); }
        return;
    }
}

GLX_EXPORT void glXDestroyPixmap(void* d, glx_xid p) {
    glx_texpix* texture = glx_tfp_find(p);
    if (!texture) { glXDestroyWindow(d, p); return; }
    /* Keep the backing AHB alive if the importing context cannot detach it.
     * The caller can retry destruction with that context current. */
    if (!glx_tfp_detach(texture)) return;
    glx_tfp_shm_destroy(texture);
    glx_tfp_damage_destroy(texture);
    glx_tfp_destroy_image(texture);
    if (texture->ahb) ahb_release(texture->ahb);
    free(texture->pixels);
    pthread_mutex_lock(&glx_mu);
    memset(texture, 0, sizeof(*texture));
    pthread_mutex_unlock(&glx_mu);
}

static int glx_tfp_active_for(glx_texpix* t, glx_ctx* ctx) {
    for (int j = 0; j < t->nbind; j++) {
        glx_tfp_bind* b = &t->binds[j];
        if (b->ctx != ctx || !b->texture) continue;
        if (p_glIsTexture &&
            !((unsigned char (*)(unsigned))p_glIsTexture)(b->texture)) continue;
        return 1;
    }
    return 0;
}

static void glx_tfp_pre_draw(void) {
    if (!T_glx.ctx || !T_glx.dpy || !glx_tfp_used) return;
    glx_tfp_stats_tick();
    int stats = glx_tfp_stats_on();
    double pt0 = stats ? glx_tfp_now_ms() : 0.0;
    unsigned long sf0 = glx_tfp_stat_fetches, su0 = glx_tfp_stat_uploads;
    xcb_connection_t* dconn = glx_tfp_dconn(T_glx.dpy);
    if (dconn && (glx_tfp_harvest_conn != dconn || glx_tfp_harvest_frame != glx_tfp_frame)) {
        glx_tfp_harvest_events(dconn);
        glx_tfp_harvest_conn = dconn;
        glx_tfp_harvest_frame = glx_tfp_frame;
    }
    xcb_connection_t* c = dconn ? dconn : glx_xcb(T_glx.dpy);
    int fetched = 0;
    /* Pass 1: queue all damaged SHM pixmaps, or complete synchronous fetches. */
    for (int i = 0; i < 64; i++) {
        glx_texpix* t = &glx_texpixmaps[i];
        if (!t->id || t->ahb || t->image) continue;
        if (t->release_pending) {
            glx_tfp_detach_ctx(t, T_glx.ctx);
            if (t->nbind == 0) {
                t->release_pending = 0;
                glx_tfp_destroy_image(t);
            }
            continue;
        }
        if (!glx_tfp_active_for(t, T_glx.ctx)) continue;
        if (!t->damage_tried) {
            t->damage_tried = 1;
            if (dconn) glx_tfp_damage_init(t, dconn);
        }
        if (t->damage_ok && t->damage_checked_frame != glx_tfp_frame) {
            t->damage_checked_frame = glx_tfp_frame;
            if (t->damage_pending) {
                t->damage_pending = 0;
                if (!t->pixels_valid && c && !glx_tfp_fetch_full(t, c))
                    t->damage_ok = 0;
                else if (c) {
                    glx_tfp_poll_damage_begin(t, c);
                    if (t->damage_ok) fetched = 1;
                }
            }
        }
    }
    /* Pass 2: wait for queued fetches and upload each refreshed binding. */
    for (int i = 0; i < 64; i++) {
        glx_texpix* t = &glx_texpixmaps[i];
        if (!t->id || t->ahb || t->image || t->release_pending) continue;
        if (!glx_tfp_active_for(t, T_glx.ctx)) continue;
        if (t->shm_inflight && c) {
            if (glx_tfp_poll_damage_finish(t, c)) fetched = 1;
        }
        if (t->damage_ok) {
            for (int j = 0; j < t->nbind; j++) {
                glx_tfp_bind* b = &t->binds[j];
                if (b->ctx != T_glx.ctx || !b->texture) continue;
                if (p_glIsTexture &&
                    !((unsigned char (*)(unsigned))p_glIsTexture)(b->texture)) continue;
                if (b->seen_seq != t->damage_seq)
                    glx_tfp_upload_to_bind(t, b, 1);
            }
            continue;
        }
        /* No damage tracking (or damage failed): refresh full pixmap once per
         * frame when any binding in this context has not been refreshed. */
        int need = 0;
        for (int j = 0; j < t->nbind; j++) {
            glx_tfp_bind* b = &t->binds[j];
            if (b->ctx != T_glx.ctx || !b->texture) continue;
            if (p_glIsTexture &&
                !((unsigned char (*)(unsigned))p_glIsTexture)(b->texture)) continue;
            if (b->seen_frame != glx_tfp_frame) { need = 1; break; }
        }
        if (!need) continue;
        if (!c || !glx_tfp_fetch_full(t, c)) continue;
        for (int j = 0; j < t->nbind; j++) {
            glx_tfp_bind* b = &t->binds[j];
            if (b->ctx != T_glx.ctx || !b->texture) continue;
            if (p_glIsTexture &&
                !((unsigned char (*)(unsigned))p_glIsTexture)(b->texture)) continue;
            if (b->seen_frame != glx_tfp_frame)
                glx_tfp_upload_to_bind(t, b, 0);
        }
    }
    if (pt0 > 0.0 &&
        (glx_tfp_stat_fetches != sf0 || glx_tfp_stat_uploads != su0)) {
        glx_tfp_stat_batch_ms += glx_tfp_now_ms() - pt0;
        glx_tfp_stat_batches++;
    }
    if (fetched && c) glx_tfp_harvest_events(c);
}

GLX_EXPORT void glXBindTexImageEXT(void* dpy, glx_xid drawable, int buffer, const int* attrs) {
    glx_texpix* texture = glx_tfp_find(drawable);
    if (!texture || !T_glx.ctx || buffer != 0x20DE || (attrs && attrs[0])) return;

    int unit = 0, name = 0;
    glGetIntegerv(0x84E0, &unit);       /* GL_ACTIVE_TEXTURE */
    glGetIntegerv(0x8069, &name);       /* GL_TEXTURE_BINDING_2D */
    if (!name) return;

retry_bind:
    if (!texture->ahb) {                /* zero-copy X pixmap EGLImage, else CPU */
        if (glx_tfp_try_pixmap_image(dpy, texture) &&
            glx_tfp_bind_egl_image(0x0DE1, texture->image)) {
            glx_tfp_bind* b = glx_tfp_add_bind(texture, T_glx.ctx, (unsigned)name, (unsigned)unit);
            /* EGL_NATIVE_PIXMAP_KHR dmabuf import already preserves channel order. */
            if (texture->mipmap) glGenerateMipmap(0x0DE1);
            int minf = 0;
            glGetTexParameteriv(0x0DE1, 0x2801, &minf);
            if (!texture->mipmap && minf >= 0x2700 && minf <= 0x2703) {
                int nf = (minf == 0x2700 || minf == 0x2702) ? 0x2600 : 0x2601;
                glTexParameteri(0x0DE1, 0x2801, nf);
            }
            if (b) { b->uploaded = 1; b->seen_seq = texture->damage_seq; b->seen_frame = glx_tfp_frame; }
            if (glx_debug_enabled()) fprintf(stderr, "[glx] TFP bind 0x%lx %dx%d tex=%d unit=%d eglimage\n",
                    (unsigned long)drawable, texture->width, texture->height, name, unit - 0x84C0);
            return;
        }
        xcb_connection_t* c = glx_tfp_dconn(dpy);
        if (!c) c = glx_xcb(dpy);
        if (!texture->damage_tried) {
            texture->damage_tried = 1;
            if (c) glx_tfp_damage_init(texture, c);
        }
        texture->damage_pending = 0;
        texture->dmg_have = 0;
        /* Clear prior damage before sampling the pixmap: any X rendering
         * completed before this point is in the sample, and rendering that
         * happens afterwards records fresh damage for the next frame. */
        if (c) glx_tfp_damage_clear(texture, c);
        if (!c || !glx_tfp_fetch_full(texture, c)) {
            if (glx_debug_enabled()) fprintf(stderr, "[glx] TFP upload failed (pixmap 0x%lx)\n", (unsigned long)drawable);
            return;
        }
        glx_tfp_upload_gl(texture, texture->pixels, 0, 0,
                          texture->width, texture->height, 1);
        if (texture->mipmap) glGenerateMipmap(0x0DE1);
        int minf = 0;
        glGetTexParameteriv(0x0DE1, 0x2801, &minf);
        if (!texture->mipmap && minf >= 0x2700 && minf <= 0x2703) {
            int nf = (minf == 0x2700 || minf == 0x2702) ? 0x2600 : 0x2601;
            glTexParameteri(0x0DE1, 0x2801, nf);
        }
        glx_tfp_bind* b = glx_tfp_add_bind(texture, T_glx.ctx, (unsigned)name, (unsigned)unit);
        if (b) {
            b->uploaded = 1;
            b->raw_alloc = texture->cache_raw;
            b->seen_seq = texture->damage_seq;
            b->seen_frame = glx_tfp_frame;
        }
        if (glx_debug_enabled()) fprintf(stderr, "[glx] TFP bind 0x%lx %dx%d tex=%d unit=%d%s\n",
                (unsigned long)drawable, texture->width, texture->height, name, unit - 0x84C0,
                texture->mipmap ? " mipmap" : "");
        return;
    }

    void* ed = glx_display(dpy);
    if (!texture->image) {
        void* client = glx_native_client_buffer(texture->ahb);
        static const int image_attrs[] = {0x3038};
        texture->image = client ? eglCreateImageKHR(ed, NULL, 0x3140, client, image_attrs) : NULL;
        if (!texture->image) {
            if (glx_debug_enabled()) fprintf(stderr, "[glx] EGLImage import failed: 0x%x\n", eglGetError());
            if (texture->ahb) ahb_release(texture->ahb);
            texture->ahb = NULL;
            texture->damage_tried = 0;
            goto retry_bind;
        }
    }
    glx_image_target(0x0DE1, texture->image);
    glx_tfp_bind* b = glx_tfp_add_bind(texture, T_glx.ctx, (unsigned)name, (unsigned)unit);
    if (texture->depth == 24) glx_tfp_apply_xrgb_swizzle(b);
    if (texture->mipmap) glGenerateMipmap(0x0DE1);
    if (b) { b->uploaded = 1; b->seen_seq = texture->damage_seq; b->seen_frame = glx_tfp_frame; }
    if (glx_debug_enabled())
        fprintf(stderr, "[glx] TFP bind 0x%lx %dx%d tex=%d unit=%d ahb\n",
                (unsigned long)drawable, texture->width, texture->height, name, unit - 0x84C0);
}

GLX_EXPORT void glXReleaseTexImageEXT(void* dpy, glx_xid drawable, int buffer) {
    glx_texpix* texture = glx_tfp_find(drawable);
    if (!texture || buffer != 0x20DE) return;
    if (T_glx.ctx) glx_tfp_detach_ctx(texture, T_glx.ctx);
    if (texture->nbind) {
        texture->release_pending = 1;
        return;
    }
    texture->release_pending = 0;
    glx_tfp_destroy_image(texture);
}

/* glFlush/glFinish: if rendering into a GLX pixmap, synchronize it with the X pixmap */
GLX_EXPORT void glFlush(void)  { glx_fb_flush_pending(); ((F_v)p_glFlush)();  if (T_glx.is_pix) glx_pixmap_sync_current(); }
GLX_EXPORT void glFinish(void) { glx_fb_flush_pending(); ((F_v)p_glFinish)(); if (T_glx.is_pix) glx_pixmap_sync_current(); }

GLX_EXPORT void glXQueryDrawable(void* dpy, glx_xid d, int attr, unsigned* v) {
    if (!v) return;
    *v = 0;
    if (!d) return;
    glx_texpix* texture = glx_tfp_find(d);
    if (texture) {
        if (attr == 0x801D) *v = (unsigned)texture->width;       /* GLX_WIDTH */
        else if (attr == 0x801E) *v = (unsigned)texture->height; /* GLX_HEIGHT */
        else if (attr == 0x8013) *v = (unsigned)texture->cfg_id; /* GLX_FBCONFIG_ID */
        else if (attr == 0x20D5) *v = (unsigned)texture->format; /* GLX_TEXTURE_FORMAT_EXT */
        else if (attr == 0x20D6) *v = (unsigned)(texture->target ? texture->target : 0x20DC);
        else if (attr == 0x20D7) *v = texture->mipmap ? 1u : 0u;
        return;
    }
    void* ed = glx_display(dpy);
    void* s = glx_surface_find(d);
    int found = 0;
    glx_surf meta;
    memset(&meta, 0, sizeof meta);
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++)
        if (glx_surfs[i].id == d) {
            meta = glx_surfs[i];
            found = 1;
            break;
        }
    pthread_mutex_unlock(&glx_mu);
    if (!ed || !s || !found) return;
    int e = 0;
    switch (attr) {
    case 0x801D: /* GLX_WIDTH */
        if (eglQuerySurface(ed, s, 0x3057, &e)) *v = (unsigned)e;
        break;
    case 0x801E: /* GLX_HEIGHT */
        if (eglQuerySurface(ed, s, 0x3056, &e)) *v = (unsigned)e;
        break;
    case 0x801B: /* GLX_PRESERVED_CONTENTS (pbuffers) */
        *v = meta.is_pb ? (unsigned)(meta.preserved != 0) : 0;
        break;
    case 0x801C: /* GLX_LARGEST_PBUFFER */
        *v = meta.is_pb ? (unsigned)(meta.largest != 0) : 0;
        break;
    case 0x8013: /* GLX_FBCONFIG_ID */
        *v = (unsigned)glx_cfg_id(meta.cfg);
        break;
    case 0x20F1: /* GLX_SWAP_INTERVAL_EXT */
        *v = (unsigned)(meta.swap_interval < 0 ? -meta.swap_interval : meta.swap_interval);
        break;
    case 0x20F2: /* GLX_MAX_SWAP_INTERVAL_EXT: WSI has one-vblank vsync */
        *v = 1;
        break;
    case 0x20F3: /* GLX_LATE_SWAPS_TEAR_EXT: not supported */
        *v = 0;
        break;
    case 0x20F4: /* GLX_BACK_BUFFER_AGE_EXT */
        /* The EGL shim's dmabuf surface keeps the application back buffer
         * (app_tex) across frames and reports EGL_BUFFER_AGE_EXT=1 once a frame
         * has been rendered; it returns 0 before first render / after resize.
         * Spec requires the drawable to be current for this query. */
        if (T_glx.ctx && (T_glx.draw == d || T_glx.read == d)) {
            int age = 0;
            if (eglQuerySurface(ed, s, 0x313D /*EGL_BUFFER_AGE_EXT*/, &age) && age > 0)
                *v = (unsigned)age;
            else
                *v = 0;
        } else if (glx_debug_enabled())
            fprintf(stderr, "[glx] GLX_BACK_BUFFER_AGE_EXT on non-current drawable 0x%lx\n",
                    (unsigned long)d);
        break;
    default:
        break;
    }
}

GLX_EXPORT int glXQueryContext(void* dpy, void* ctx, int attr, int* v) {
    (void)dpy;
    glx_ctx* c = ctx;
    if (!c || !v) return 2;
    if (attr == 0x8011) { *v = 0x8014; return 0; }       /* RENDER_TYPE = GLX_RGBA_TYPE */
    if (attr == 0x800C) { *v = 0; return 0; }            /* SCREEN */
    if (attr == 0x8013) { *v = glx_cfg_id(c->cfg); return 0; } /* GLX_FBCONFIG_ID */
    if (attr == 0x9126) { *v = c->profile_mask; return 0; }
    return 2;
}
GLX_EXPORT void glXSelectEvent(void* d, glx_xid w, unsigned long m) { (void)d; (void)w; (void)m; }
GLX_EXPORT void glXGetSelectedEvent(void* d, glx_xid w, unsigned long* m) { (void)d; (void)w; if (m) *m = 0; }

/* Swap interval is per drawable, like GLX_EXT_swap_control requires.  WSI's
 * EGL shim supports interval 0 (async/mailbox) and 1 (vsync); larger values
 * are clamped to the advertised maximum of 1.  The tear extension is not
 * advertised, so a negative interval is rejected. */
GLX_EXPORT void glXSwapIntervalEXT(void* dpy, glx_xid d, int interval) {
    if (!d || interval < 0) {
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] glXSwapIntervalEXT invalid drawable/interval (0x%lx, %d)\n",
                    (unsigned long)d, interval);
        return;
    }
    if (interval > 1) interval = 1;
    void* ed = glx_display(dpy);
    if (!ed) return;
    int found = 0, is_other = 0;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++)
        if (glx_surfs[i].id == d) {
            found = 1; is_other = glx_surfs[i].is_pb || glx_surfs[i].is_pix;
            glx_surfs[i].swap_interval = interval;
            break;
        }
    pthread_mutex_unlock(&glx_mu);
    if (!found || is_other) {
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] glXSwapIntervalEXT: drawable 0x%lx is not a GLX window\n",
                    (unsigned long)d);
        return;
    }
    glx_surface_apply_interval(ed, d);
    if (T_glx.ctx && (T_glx.draw == d || T_glx.read == d))
        glx_swap_interval = interval;
}
GLX_EXPORT int glXSwapIntervalMESA(unsigned interval) {
    if (!glx_edpy) return 1;
    if ((int)interval < 0) return 1;
    int iv = interval > 1 ? 1 : (int)interval;
    if (!eglSwapInterval(glx_edpy, iv)) return 1;
    if (T_glx.draw) {
        pthread_mutex_lock(&glx_mu);
        for (int i = 0; i < 64; i++)
            if (glx_surfs[i].id == T_glx.draw) {
                glx_surfs[i].swap_interval = iv;
                glx_surfs[i].swap_applied = iv;
                break;
            }
        pthread_mutex_unlock(&glx_mu);
    }
    glx_swap_interval = iv;
    return 0;
}
GLX_EXPORT int glXGetSwapIntervalMESA(void) { return glx_swap_interval; }
GLX_EXPORT int glXSwapIntervalSGI(int interval) { return glXSwapIntervalMESA((unsigned)interval); }

GLX_EXPORT int glXQueryRendererIntegerMESA(void* dpy, int screen, int renderer, int attr, unsigned* v);
GLX_EXPORT int glXQueryCurrentRendererIntegerMESA(int attr, unsigned* v);
GLX_EXPORT const char* glXQueryRendererStringMESA(void* dpy, int screen, int renderer, int attr);
GLX_EXPORT const char* glXQueryCurrentRendererStringMESA(int attr);

/* EGL_MESA_query_driver: driver name/config comes from the EGL layer */
typedef const char* (*PFN_drv_str)(void*);

static const char glx_driinfo[] =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<driinfo>\n</driinfo>\n";

static const char* glx_egl_drv(void* ed, const char* fn) {
    PFN_drv_str f = (PFN_drv_str)eglGetProcAddress(fn);
    return (f && ed) ? f(ed) : NULL;
}

GLX_EXPORT const char* glXGetScreenDriver(void* dpy, int screen) {
    (void)screen;
    const char* n = glx_egl_drv(glx_display(dpy), "eglGetDisplayDriverName");
    return n ? n : "mali";
}

GLX_EXPORT const char* glXGetDriverConfig(const char* driverName) {
    if (!driverName) return NULL;
    void* ed = glx_edpy;                         /* no dpy parameter in this API */
    const char* en = glx_egl_drv(ed, "eglGetDisplayDriverName");
    if (en && strcmp(driverName, en) != 0) {     /* Mesa: another driver -> NULL */
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] glXGetDriverConfig('%s') != '%s' -> NULL\n", driverName, en);
        return NULL;
    }
    const char* cfg = glx_egl_drv(ed, "eglGetDisplayDriverConfig");
    return cfg ? cfg : glx_driinfo;              /* fallback: empty valid XML */
}

/* ---------- GLX_SGI_video_sync (emulated: frame counter over CLOCK_MONOTONIC) ---------- */
#include <time.h>
#define GLX_BAD_CONTEXT_ 5
#define GLX_BAD_VALUE_   6

static struct timespec glx_vs_t0;
static pthread_once_t  glx_vs_once = PTHREAD_ONCE_INIT;
static double          glx_vs_hz_v = 60.0;

static double glx_vs_x11_hz(void* xdpy) {
    if (!xdpy) return 0;
    void* hx = dlopen("libX11.so.6", RTLD_NOW);
    void* hr = dlopen("libXrandr.so.2", RTLD_NOW);
    if (!hx || !hr) return 0;
    unsigned long (*root)(void*)           = (unsigned long (*)(void*))dlsym(hx, "XDefaultRootWindow");
    void* (*getinfo)(void*, unsigned long) = (void* (*)(void*, unsigned long))dlsym(hr, "XRRGetScreenInfo");
    short (*rate)(void*)                   = (short (*)(void*))dlsym(hr, "XRRConfigCurrentRate");
    void (*freei)(void*)                   = (void (*)(void*))dlsym(hr, "XRRFreeScreenConfigInfo");
    if (!root || !getinfo || !rate || !freei) return 0;
    void* info = getinfo(xdpy, root(xdpy));
    if (!info) return 0;
    double hz = rate(info);
    freei(info);
    return hz;
}

static void glx_vs_init(void) {
    const char* e = getenv("GLX_REFRESH_HZ");
    double hz = e ? atof(e) : 0;                           /* 1. manual override */
    if (!(hz >= 1 && hz <= 1000)) hz = glx_vs_x11_hz(T_glx.dpy ? T_glx.dpy : glx_xdpy); /* 2. X11 */
    if (hz >= 1 && hz <= 1000) glx_vs_hz_v = hz;           /* 3. otherwise 60 remains */
    if (glx_debug_enabled()) fprintf(stderr, "[glx] video_sync: %.2f Hz\n", glx_vs_hz_v);
    clock_gettime(CLOCK_MONOTONIC, &glx_vs_t0);
}

static unsigned long long glx_vs_frames(void) {
    struct timespec n;
    clock_gettime(CLOCK_MONOTONIC, &n);
    double s = (double)(n.tv_sec - glx_vs_t0.tv_sec) +
               (double)(n.tv_nsec - glx_vs_t0.tv_nsec) * 1e-9;
    return (unsigned long long)(s * glx_vs_hz_v);
}

GLX_EXPORT int glXGetVideoSyncSGI(unsigned* count) {
    if (!T_glx.ctx) return GLX_BAD_CONTEXT_;
    pthread_once(&glx_vs_once, glx_vs_init);
    if (count) *count = (unsigned)glx_vs_frames();
    return 0;
}

GLX_EXPORT int glXWaitVideoSyncSGI(int divisor, int remainder, unsigned* count) {
    if (!T_glx.ctx) return GLX_BAD_CONTEXT_;
    if (divisor <= 0 || remainder < 0) return GLX_BAD_VALUE_;
    pthread_once(&glx_vs_once, glx_vs_init);

    unsigned long long d = (unsigned long long)divisor;
    unsigned long long r = (unsigned long long)remainder % d;  /* r>=d: avoid hanging forever */
    unsigned long long c = glx_vs_frames();
    unsigned long long t = c - (c % d) + r;
    if (t <= c) t += d;                                        /* next frame satisfying C mod D = R */

    double secs = (double)t / glx_vs_hz_v;
    struct timespec ts = glx_vs_t0;
    ts.tv_sec  += (time_t)secs;
    ts.tv_nsec += (long)((secs - (double)(time_t)secs) * 1e9);
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}

    if (count) *count = (unsigned)t;
    return 0;
}


/* ---------- GLX_NV_delay_before_swap (estimated) ----------
 * There is no real vblank timestamp here. The swap period is assumed to start
 * when the previous glXSwapBuffers on this window returned, and its length is
 * swap_interval / refresh rate (same rate as GLX_SGI_video_sync).
 * WSI cannot raise X errors, so invalid arguments just return False. */
GLX_EXPORT int glXDelayBeforeSwapNV(void* dpy, glx_xid drawable, float seconds) {
    (void)dpy;
    if (!(seconds >= 0.0f)) return 0;                    /* negative or NaN */

    int interval = 0;
    double last = 0;
    pthread_mutex_lock(&glx_mu);
    for (int i = 0; i < 64; i++) if (glx_surfs[i].id == drawable) {
        if (!glx_surfs[i].is_pix && !glx_surfs[i].is_pb) {
            interval = glx_surfs[i].swap_interval;
            last = glx_surfs[i].last_swap;
        }
        break;
    }
    pthread_mutex_unlock(&glx_mu);
    if (interval <= 0 || last <= 0) return 0;            /* unsynchronized or no reference */

    pthread_once(&glx_vs_once, glx_vs_init);
    double period = (double)interval / glx_vs_hz_v;
    if (seconds > period) return 0;

    double now = glx_mono_seconds();
    double next = last + ((double)(long long)((now - last) / period) + 1.0) * period;
    double wake = next - seconds;
    if (wake <= now) return 0;                           /* too late: do not skip a period */

    struct timespec ts;
    ts.tv_sec  = (time_t)wake;
    ts.tv_nsec = (long)((wake - (double)ts.tv_sec) * 1e9);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
    return 1;
}

/* ---------- glXGetProcAddress ---------- */
GLX_EXPORT void* glXGetProcAddress(const unsigned char* name);
#define GPA(n) { #n, (void*)n }
/* Symbol from our own libGL (wrappers + trampolines), not directly from Mali */
static void* glx_self_sym(const char* n) {
    static void* h;
    if (!h) {
        Dl_info i;
        if (dladdr((void*)&glx_self_sym, &i) && i.dli_fname)
            h = dlopen(i.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    }
    return h ? dlsym(h, n) : NULL;
}

/* ARB names with the same signature and behaviour as the core function */
static void* glx_arb_alias(const char* name) {
    static const char* const arb[] = {
        "glDrawBuffersARB", "glClampColorARB", "glBlendEquationiARB",
        "glBlendEquationSeparateiARB", "glBlendFunciARB", "glBlendFuncSeparateiARB",
        "glProgramParameteriARB", "glFramebufferTextureARB", "glFramebufferTextureLayerARB",
        "glGenQueriesARB", "glDeleteQueriesARB", "glIsQueryARB",
        "glBeginQueryARB", "glEndQueryARB", "glGetQueryivARB",
        "glGetQueryObjectivARB", "glGetQueryObjectuivARB", "glMinSampleShadingARB",
        "glTexBufferARB",
    };
    for (unsigned i = 0; i < sizeof arb / sizeof arb[0]; i++) {
        if (strcmp(name, arb[i])) continue;
        char core[64];
        snprintf(core, sizeof core, "%.*s", (int)(strlen(name) - 3), name);
        void* f = glx_self_sym(core);
        return f ? f : eglGetProcAddress(core);
    }
    return NULL;
}

static void* glx_gpa(const char* name) {
    static const struct { const char* n; void* f; } tab[] = {
        GPA(glXChooseVisual), GPA(glXCreateContext), GPA(glXCreateNewContext),
        GPA(glXCreateContextAttribsARB), GPA(glXDestroyContext), GPA(glXMakeCurrent),
        GPA(glXMakeContextCurrent), GPA(glXSwapBuffers), GPA(glXGetCurrentContext),
        GPA(glXGetCurrentDrawable), GPA(glXGetCurrentReadDrawable), GPA(glXGetCurrentDisplay),
        GPA(glXIsDirect), GPA(glXWaitGL), GPA(glXWaitX), GPA(glXCopyContext), GPA(glXUseXFont),
        GPA(glXQueryExtension), GPA(glXQueryVersion), GPA(glXQueryExtensionsString),
        GPA(glXQueryServerString), GPA(glXGetClientString), GPA(glXGetConfig),
        GPA(glXGetFBConfigs), GPA(glXChooseFBConfig), GPA(glXGetFBConfigAttrib),
        GPA(glXGetVisualFromFBConfig), GPA(glXCreateWindow), GPA(glXDestroyWindow),
        GPA(glXCreatePbuffer), GPA(glXDestroyPbuffer), GPA(glXCreateGLXPixmap), GPA(glXCreateGLXPixmapMESA),
      GPA(glXBindTexImageEXT), GPA(glXReleaseTexImageEXT),
      GPA(glXGetVideoSyncSGI), GPA(glXWaitVideoSyncSGI), GPA(glXDelayBeforeSwapNV),
        GPA(glXCreatePixmap), GPA(glXDestroyGLXPixmap), GPA(glXDestroyPixmap),
        GPA(glXQueryDrawable), GPA(glXQueryContext), GPA(glXSelectEvent), GPA(glXGetSelectedEvent),
        GPA(glXSwapIntervalEXT), GPA(glXSwapIntervalMESA), GPA(glXGetSwapIntervalMESA), GPA(glXSwapIntervalSGI), GPA(glXGetScreenDriver), GPA(glXGetDriverConfig),
        GPA(glXQueryRendererIntegerMESA), GPA(glXQueryCurrentRendererIntegerMESA),
        GPA(glXQueryRendererStringMESA), GPA(glXQueryCurrentRendererStringMESA),
    };
    if (!name) return NULL;
    if (name[0] == 'g' && name[1] == 'l' && name[2] == 'X') {
        if (!strcmp(name, "glXGetProcAddress") || !strcmp(name, "glXGetProcAddressARB"))
            return (void*)glXGetProcAddress;
        for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++)
            if (!strcmp(name, tab[i].n)) return tab[i].f;
        if (glx_debug_enabled())
            fprintf(stderr, "[glx] GetProcAddress('%s') -> NULL\n", name);
        return NULL;
    }
    { void* me = glx_self_sym(name); if (me) return me; }
    void* r = eglGetProcAddress(name);
    if (!r) r = glx_arb_alias(name);
    if (!r && glx_debug_enabled())
        fprintf(stderr, "[glx] GetProcAddress('%s') -> NULL\n", name);
    return r;
}

GLX_EXPORT void* glXGetProcAddress(const unsigned char* name)    { return glx_gpa((const char*)name); }
GLX_EXPORT void* glXGetProcAddressARB(const unsigned char* name) { return glx_gpa((const char*)name); }

/* ---------- GLX_MESA_query_renderer: probed from the driver, cached ---------- */
typedef struct {
    int ok;
    char vendor[128], renderer[128];
    unsigned id[2], ver[3], accel, vram_mb, uma, pref;
    unsigned core[2], compat[2], es1[2], es2[2];
} glx_qr_t;
static glx_qr_t glx_qr;

static void glx_qr_parse_es(const char* v, unsigned* maj, unsigned* min, unsigned* drv) {
    const char* p = v ? strstr(v, "ES") : NULL;
    unsigned a = 0, b = 0;
    int used = 0;
    while (p && *p && (*p < '0' || *p > '9')) p++;
    if (!p || sscanf(p, "%u.%u%n", &a, &b, &used) < 2) return;
    if (maj) *maj = a;
    if (min) *min = b;
    if (drv) {                                    /* "v1.r44p0": first 3 integers */
        int k = 0;
        for (p += used; *p && k < 3; ) {
            if (*p >= '0' && *p <= '9') { drv[k++] = strtoul(p, (char**)&p, 10); }
            else p++;
        }
    }
}

static int glx_qr_probe(void* ed, void* cfg, int ver, char* ve, char* re, char* gv, size_t n) {
    const int at[] = { 0x3098, ver, 0x3038 };
    void* ec = eglCreateContext(ed, cfg, NULL, at);
    void* s = NULL;
    if (!ec) return 0;
    int ok = eglMakeCurrent(ed, NULL, NULL, ec);              /* surfaceless */
    if (!ok) {
        const int ea[] = { 0x3057, 1, 0x3056, 1, 0x3038 };
        if ((s = eglCreatePbufferSurface(ed, cfg, ea))) ok = eglMakeCurrent(ed, s, s, ec);
    }
    if (ok) {
        const char* (*gs)(unsigned) = (const char* (*)(unsigned))p_glGetString;
        const char *a = gs(0x1F00), *b = gs(0x1F01), *c = gs(0x1F02);
        snprintf(ve, n, "%s", a ? a : "");
        snprintf(re, n, "%s", b ? b : "");
        snprintf(gv, n, "%s", c ? c : "");
    }
    eglMakeCurrent(ed, NULL, NULL, NULL);
    if (s) eglDestroySurface(ed, s);
    eglDestroyContext(ed, ec);
    return ok;
}

static unsigned glx_qr_hex(const char* path) {
    FILE* f = fopen(path, "r");
    char b[32] = "";
    if (!f) return 0xFFFFFFFFu;
    if (!fgets(b, sizeof b, f)) b[0] = 0;
    fclose(f);
    return b[0] ? (unsigned)strtoul(b, NULL, 16) : 0xFFFFFFFFu;
}

static void glx_qr_fill(void* ed) {
    void* wcfg = glx_default_cfg(ed);
    void* cfg = wcfg ? glx_egl_config(ed, wcfg) : NULL;
    if (!cfg) return;

    char ve[128], re[128], gv[160], tv[128], tr[128], g1[160];
    glx_qr_t q; memset(&q, 0, sizeof q);

    /* Save thread state so we do not disturb the current context */
    __typeof__(T_glx) sv = T_glx;
    if (sv.is_pix) glx_pixmap_sync_current();

    /* ES2/ES3 (the shim upgrades ES2->ES3 in EGL); the first one is the main renderer */
    int has2 = glx_qr_probe(ed, cfg, 3, ve, re, gv, sizeof ve) ||
               glx_qr_probe(ed, cfg, 2, ve, re, gv, sizeof ve);
    int has1 = glx_qr_probe(ed, cfg, 1, tv, tr, g1, sizeof tv);

    /* Restore the EGL context AND the GLX/emulation state (the probes' eglMakeCurrent
       calls reset T_glx through the EGL shim). Must happen before any return. */
    if (sv.ctx) {
        eglMakeCurrent(ed, glx_surface_find(sv.draw), glx_surface_find(sv.read), sv.ctx->ectx);
    }
    T_glx = sv;

    if (!has2 && !has1) return;
    if (!has2) { snprintf(ve, sizeof ve, "%s", tv); snprintf(re, sizeof re, "%s", tr); snprintf(gv, sizeof gv, "%s", g1); }

    snprintf(q.vendor, sizeof q.vendor, "%s", ve);
    snprintf(q.renderer, sizeof q.renderer, "%s", re);
    if (has2) glx_qr_parse_es(gv, &q.es2[0], &q.es2[1], q.ver);
    if (has1) glx_qr_parse_es(g1, &q.es1[0], &q.es1[1], has2 ? NULL : q.ver);

    /* accelerated: not a software rasterizer */
    static const char* sw[] = { "llvmpipe", "softpipe", "swrast", "SwiftShader", "Software" };
    q.accel = 1;
    for (unsigned i = 0; i < sizeof sw / sizeof *sw; i++)
        if (strstr(re, sw[i])) q.accel = 0;

    /* memory: SoC => unified, size = system RAM */
    q.uma = 1;
    { unsigned long total; um_read(&total, NULL); q.vram_mb = (unsigned)(total / 1024); }

    /* PCI IDs: sysfs DRM if available, otherwise 0xFFFFFFFF (spec, issue 17) */
    q.id[0] = q.id[1] = 0xFFFFFFFFu;
    for (int i = 0; i < 4 && q.id[0] == 0xFFFFFFFFu; i++) {
        char p[96];
        snprintf(p, sizeof p, "/sys/class/drm/card%d/device/vendor", i);
        q.id[0] = glx_qr_hex(p);
        snprintf(p, sizeof p, "/sys/class/drm/card%d/device/device", i);
        q.id[1] = glx_qr_hex(p);
    }
    if (q.id[0] == 0xFFFFFFFFu) {
        static const struct { const char* n; unsigned id; } vt[] = {
            { "ARM", 0x13B5 }, { "Qualcomm", 0x5143 }, { "Imagination", 0x1010 },
            { "NVIDIA", 0x10DE }, { "Intel", 0x8086 }, { "AMD", 0x1002 }, { "Broadcom", 0x14E4 } };
        for (unsigned i = 0; i < sizeof vt / sizeof *vt; i++)
            if (strstr(ve, vt[i].n)) { q.id[0] = vt[i].id; break; }
    }

    /* Versions presented by the shim (single source in gl_es_emul.c) */
    if (has2 && q.es2[0] >= 3) { int g = gl_emu_max_core(); q.core[0] = g / 10; q.core[1] = g % 10; }
    if (has2 && q.es2[0] >= 3)      { q.compat[0] = GL_EMU_COMPAT_ES3 / 10; q.compat[1] = GL_EMU_COMPAT_ES3 % 10; }
    else if (has2)                  { q.compat[0] = GL_EMU_COMPAT_ES2 / 10; q.compat[1] = GL_EMU_COMPAT_ES2 % 10; }
    else if (has1)                  { q.compat[0] = GL_EMU_COMPAT_ES1 / 10; q.compat[1] = GL_EMU_COMPAT_ES1 % 10; }

    /* Preferred profile from what the app imports (glx_autoes.h) */
    int ae = ae_detect();
    if (ae_is_es() && q.es2[0])      q.pref = 0x4;   /* ES-only symbols -> ES */
    else if (ae == 1 && q.compat[0]) q.pref = 0x2;   /* fixed-function only -> compat */
    else if (q.core[0])              q.pref = 0x1;   /* shaders / unknown -> core */
    else                             q.pref = q.compat[0] ? 0x2 : 0x4;

    q.ok = 1;
    glx_qr = q;
}


static const glx_qr_t* glx_qr_get(void* dpy) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    void* ed = glx_display(dpy);
    if (!ed) return NULL;
    pthread_mutex_lock(&mu);
    if (!glx_qr.ok) glx_qr_fill(ed);
    pthread_mutex_unlock(&mu);
    return glx_qr.ok ? &glx_qr : NULL;
}

static int glx_qr_int(const glx_qr_t* q, int attr, unsigned* v) {
    switch (attr) {
    case 0x8183: v[0] = q->id[0]; return 1;
    case 0x8184: v[0] = q->id[1]; return 1;
    case 0x8185: v[0] = q->ver[0]; v[1] = q->ver[1]; v[2] = q->ver[2]; return 1;
    case 0x8186: v[0] = q->accel; return 1;
    case 0x8187: v[0] = q->vram_mb; return 1;
    case 0x8188: v[0] = q->uma; return 1;
    case 0x8189: v[0] = q->pref; return 1;
    case 0x818A: v[0] = q->core[0];   v[1] = q->core[1];   return 1;
    case 0x818B: v[0] = q->compat[0]; v[1] = q->compat[1]; return 1;
    case 0x818C: v[0] = q->es1[0];    v[1] = q->es1[1];    return 1;
    case 0x818D: v[0] = q->es2[0];    v[1] = q->es2[1];    return 1;
    default: return 0;
    }
}

GLX_EXPORT int glXQueryRendererIntegerMESA(void* dpy, int screen, int renderer, int attr, unsigned* v) {
    (void)screen;
    const glx_qr_t* q;
    if (renderer != 0 || !v || !(q = glx_qr_get(dpy))) return 0;
    return glx_qr_int(q, attr, v);
}
GLX_EXPORT int glXQueryCurrentRendererIntegerMESA(int attr, unsigned* v) {
    const glx_qr_t* q;
    if (!T_glx.ctx || !v || !(q = glx_qr_get(T_glx.dpy))) return 0;
    return glx_qr_int(q, attr, v);
}
GLX_EXPORT const char* glXQueryRendererStringMESA(void* dpy, int screen, int renderer, int attr) {
    (void)screen;
    const glx_qr_t* q;
    if (renderer != 0 || !(q = glx_qr_get(dpy))) return NULL;
    return attr == 0x8183 ? q->vendor : (attr == 0x8184 ? q->renderer : NULL);
}
GLX_EXPORT const char* glXQueryCurrentRendererStringMESA(int attr) {
    const glx_qr_t* q;
    if (!T_glx.ctx || !(q = glx_qr_get(T_glx.dpy))) return NULL;
    return attr == 0x8183 ? q->vendor : (attr == 0x8184 ? q->renderer : NULL);
}

GLX_EXPORT int glx_shim_es_version(int major, int profile, int have) {
    return glx_es_version(major, profile, have);
}

GLX_EXPORT void* glx_shim_egl_ctx(int ver, int major, int minor, int profile, int flags) {
    glx_ctx* c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->ver = ver;
    c->es_native = 0;
    c->from_egl = 1;
    c->want4 = major >= 4;
    c->want_ver = major > 0 ? major * 10 + minor : 0;
    c->profile_mask = (profile & 1) ? 1 : (profile & 2) ? 2 : 0;
    c->flags = flags;
    return c;
}
GLX_EXPORT void glx_shim_egl_current(void* c) {
    if (c) T_glx.ctx = (glx_ctx*)c;
    else if (T_glx.ctx && T_glx.ctx->from_egl) T_glx.ctx = NULL;   /* nu atinge contextele GLX */
}
GLX_EXPORT void glx_shim_egl_free(void* c) {
    if (T_glx.ctx == c) T_glx.ctx = NULL;
    free(c);
}

#include "../WGL/wgl_shim.c"

/* Missing symbols added by gl_missing.sh --stub in gl_stubs.h: app launches, call does nothing (with warning).
   If you implement a function, delete its line from gl_stubs.h. */
#if __has_include("gl_stubs.h")
static void gl_stub_warn(const char* n) {
    if (glx_debug_enabled())
        fprintf(stderr, "[gl_stub] %s is not implemented (ignored)\n", n);
}
#define STUB(n) GLX_EXPORT long n(void) { static int w_; if (!w_) { w_ = 1; gl_stub_warn(#n); } return 0; }
#include "gl_stubs.h"
#undef STUB
#endif
