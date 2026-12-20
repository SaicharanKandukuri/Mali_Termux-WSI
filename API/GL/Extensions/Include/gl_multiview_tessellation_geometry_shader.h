/*
 * gl_multiview_tessellation_geometry_shader.h
 *
 * GL_EXT_multiview_tessellation_geometry_shader (GL ext #538 / GLES ext #319)
 * for the Desktop GL -> OpenGL ES 3.2 shim over ARM Mali Bifrost.
 *
 * The extension does NOT add new tokens or functions. It only lifts
 * restrictions from OVR_multiview:
 *   - tessellation control / tessellation evaluation / geometry stages are
 *     allowed when the FBO is multiview (GLES 3.2 sec. 9.2.2.2 and 11.1.3.11);
 *   - `layout(num_views = N) in;` is also allowed in TCS/TES/GS (GLSL ES
 *     3.20.05 sec. 4.4.1);
 *   - gl_ViewID_OVR is also available in TCS/TES/GS (sec. 7.1);
 *   - all vertex/TCS/TES/GS stages in a program must declare the same
 *     num_views (at link time) or declare none;
 *   - with OVR_multiview2, values dependent on gl_ViewID_OVR are allowed for
 *     outputs other than gl_Position as well, including in TCS/TES/GS;
 *   - reads/writes of gl_Layer are undefined (NOT an error).
 *
 * The module does not call GL. The context passes the extension list once
 * (mvtg_init), and the rest are pure functions callable from gl_es_emul.c /
 * gl_glslang.cpp / the shim's link and draw validation.
 */
#ifndef GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H
#define GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GL_EXT_multiview_tessellation_geometry_shader 1
#define MVTG_EXTENSION_NAME "GL_EXT_multiview_tessellation_geometry_shader"

/* The extension defines no new tokens. */

typedef enum {
    MVTG_STAGE_VERTEX = 0,
    MVTG_STAGE_TESS_CONTROL,
    MVTG_STAGE_TESS_EVAL,
    MVTG_STAGE_GEOMETRY,
    MVTG_STAGE_FRAGMENT,
    MVTG_STAGE_COUNT
} mvtg_stage;

typedef enum {
    MVTG_OK = 0,
    MVTG_ERR_INVALID_ARGUMENT,
    MVTG_ERR_OUT_OF_MEMORY,
    MVTG_ERR_SYNTAX,                /* malformed layout(num_views...)        */
    MVTG_ERR_NUM_VIEWS_VALUE,       /* 0 or above max_views                  */
    MVTG_ERR_NUM_VIEWS_STAGE,       /* num_views in a stage that forbids it  */
    MVTG_ERR_NUM_VIEWS_CONFLICT,    /* conflicting declarations in one stage */
    MVTG_ERR_NUM_VIEWS_MISMATCH,    /* mismatched values across stages       */
    MVTG_ERR_NUM_VIEWS_MISSING,     /* a present stage omits num_views       */
    MVTG_ERR_EXTENSION_DISABLED,    /* feature used without #extension       */
    MVTG_ERR_EXTENSION_UNSUPPORTED, /* #extension ... : require, unsupported */
    MVTG_ERR_EMULATION_UNSUPPORTED  /* shader cannot be emulated (GS+gl_Layer)  */
} mvtg_status;

const char *mvtg_status_string(mvtg_status s);

/* ---------------------------------------------------------------------- */
/* Detection                                                              */
/* ---------------------------------------------------------------------- */

/* Returns 1 if `name` appears as a whole token in the space-separated list. */
int mvtg_ext_list_has(const char *list, const char *name);

typedef enum {
    MVTG_MODE_OFF = 0,   /* extension not offered; `require` is a clean error   */
    MVTG_MODE_NATIVE,    /* driver exposes the extension itself: pass through   */
    MVTG_MODE_EMULATED   /* prerequisites present, driver lacks/blacklisted:    */
                         /* the shim must emulate (GS + gl_Layer); this module  */
                         /* only reports the mode                                */
} mvtg_mode;

/* Decides the mode once per context from the extension list, GL_RENDERER and
 * GL_VERSION (renderer/version may be NULL). Prerequisites: GL_OVR_multiview,
 * GL_OVR_multiview2, GL_EXT_geometry_shader, GL_EXT_tessellation_shader.
 *   auto (default): NATIVE only if the driver itself lists
 *     GL_EXT_multiview_tessellation_geometry_shader and the GPU/driver is not
 *     on the denylist (Mali-G52 + r32p1); EMULATED if only the prerequisites
 *     are present; OFF otherwise.
 * Environment override MALI_MVTG_MODE = auto | native | emulate | off
 * (native/emulate still need the prerequisites). Returns mvtg_is_supported(). */
int mvtg_init_ex(const char *gl_extensions, const char *renderer, const char *version);

/* Same as mvtg_init_ex(gl_extensions, NULL, NULL). */
int mvtg_init(const char *gl_extensions);

mvtg_mode mvtg_get_mode(void);
const char *mvtg_mode_string(mvtg_mode m);

/* 1 only in MVTG_MODE_NATIVE (the extension is advertised and passed through
 * to the driver). EMULATED returns 0 until the shim implements emulation. */
int mvtg_is_supported(void);

/* Appends " GL_EXT_multiview_tessellation_geometry_shader" to an extension
 * buffer ONLY if supported and not already present. Returns the new string
 * length; does not exceed `cap`. */
size_t mvtg_append_extension(char *buf, size_t cap);

/* ---------------------------------------------------------------------- */
/* GLSL analysis / translation                                            */
/* ---------------------------------------------------------------------- */

/* Searches for `layout(... num_views = N ...) in;` (comments are ignored).
 * Sets *num_views = N, or 0 if absent. max_views = 0 -> no max check
 * (otherwise N > max_views is an error; pass GL_MAX_VIEWS_OVR).
 * Returns MVTG_OK or an error above; `log` may be NULL. */
mvtg_status mvtg_shader_has_num_views(const char *src, mvtg_stage stage,
                                      unsigned max_views, unsigned *num_views,
                                      char *log, size_t logsz);

/* Prepares the source for the Mali driver, which does not know the extension:
 *  - `#extension GL_EXT_multiview_tessellation_geometry_shader : B`
 *       -> `#extension GL_OVR_multiview : B`   (B = enable/require/warn)
 *       -> blank line if B = disable, or if the extension is unsupported
 *          and B != require (unsupported require = error)
 *  - TCS/TES/GS: inserts after #version
 *       `#define GL_EXT_multiview_tessellation_geometry_shader 1`
 *    (if the source does not already define it); adds one line.
 *  - TCS/TES/GS using num_views or gl_ViewID_OVR without enabling the
 *    extension -> MVTG_ERR_EXTENSION_DISABLED.
 * The rest of the source (including layout(num_views = N) in;) passes through
 * unchanged. *out is allocated with malloc; free with mvtg_free(). */
mvtg_status mvtg_translate_shader(const char *src, mvtg_stage stage,
                                  char **out, char *log, size_t logsz);
void mvtg_free(void *p);

/* Is gl_ViewID_OVR declared in this stage? (VS/FS: OVR_multiview;
 * TCS/TES/GS: only with the extension). */
int mvtg_viewid_available(mvtg_stage stage);

/* Can a stage output depend on gl_ViewID_OVR?
 * gl_Position: always (in allowed stages). Other outputs: only with
 * OVR_multiview2 (VS) or OVR_multiview2 + this extension (TCS/TES/GS). */
int mvtg_view_dependent_output_allowed(mvtg_stage stage, int output_is_gl_position);

/* NOTE on gl_Layer: reads/writes of gl_Layer are undefined (not an error).
 * The shim must not add any check or error on gl_Layer. */

/* ---------------------------------------------------------------------- */
/* Program / draw validation                                              */
/* ---------------------------------------------------------------------- */

typedef struct {
    int      present;    /* at least one attached/active shader exists     */
    int      declared;   /* at least one declared num_views              */
    unsigned num_views;  /* declared value (0 if none)                   */
    int      conflict;   /* shaders of the same type with different values */
} mvtg_stage_info;

typedef struct {
    mvtg_stage_info stage[MVTG_STAGE_COUNT];
} mvtg_program_info;

void mvtg_program_info_init(mvtg_program_info *pi);

/* At link time: call for each attached shader (num_views = 0 if not
 * declared). Returns MVTG_ERR_NUM_VIEWS_CONFLICT if two shaders of the same
 * type declare different values (and marks the stage). */
mvtg_status mvtg_program_info_add_shader(mvtg_program_info *pi, mvtg_stage stage,
                                         unsigned num_views);

/* For separable programs: directly sets a stage in the active program. */
void mvtg_program_info_set_stage(mvtg_program_info *pi, mvtg_stage stage,
                                 int present, unsigned num_views);

/* Link rule: if any VS/TCS/TES/GS declares num_views, every present stage
 * must declare it, all with the same value. If the extension is inactive
 * (`mvtg_enabled` = 0), num_views in TCS/TES/GS is an error (OVR_multiview
 * only allows it in vertex). Fragment is not checked. Errors: link-time
 * (GL_LINK_STATUS = false) or, for separable pipelines, GL_INVALID_OPERATION
 * at draw time. */
mvtg_status mvtg_validate_program(const mvtg_program_info *pi, int mvtg_enabled,
                                  char *log, size_t logsz);

/* Only the draw-validation part changed by the extension. Returns MVTG_OK or
 * the error to report as GL_INVALID_OPERATION.
 *  - multiview FBO + active TCS/TES/GS: error ONLY if the extension is inactive;
 *  - num_views consistency across stages (mvtg_validate_program).
 * Checking num_views(VS) against the FBO view count stays in the existing
 * OVR_multiview code (unchanged). */
mvtg_status mvtg_validate_draw(int fbo_is_multiview, const mvtg_program_info *pi,
                               int mvtg_enabled, char *log, size_t logsz);


/* ---------------------------------------------------------------------- */
/* Emulation (MVTG_MODE_EMULATED): GS + gl_Layer                           */
/* ---------------------------------------------------------------------- */

#define MVTG_BASE_UNIFORM "_mvtg_base"

/* Rewrites ONE stage of a program that the shim emulates (multiview FBO
 * replaced by a layered FBO, one GS invocation per view). Call it for every
 * attached stage of such a program, never for programs that run on native
 * OVR_multiview (VS+FS only).
 *   VS : `layout(num_views = N) in;` is removed; GL_OVR_multiview(2) and the
 *        mvtg #extension lines are blanked. gl_ViewID_OVR in a VS cannot be
 *        emulated -> MVTG_ERR_EMULATION_UNSUPPORTED.
 *   TCS/TES: num_views / gl_ViewID_OVR -> MVTG_ERR_EMULATION_UNSUPPORTED
 *        (a trailing GS cannot make earlier stages view dependent).
 *   GS : `num_views` -> `invocations`, gl_ViewID_OVR -> uint(gl_InvocationID),
 *        EmitVertex() -> _mvtg_emit() (sets gl_Layer = _mvtg_base +
 *        gl_InvocationID first). One line is inserted before the first token
 *        (line numbers do not change). The shim sets the int uniform
 *        MVTG_BASE_UNIFORM to the framebuffer's baseViewIndex before draws.
 *        A GS that declares its own `invocations` is
 *        MVTG_ERR_EMULATION_UNSUPPORTED.
 *   FS : gl_ViewID_OVR -> MVTG_ERR_EMULATION_UNSUPPORTED; otherwise unchanged
 *        except for the mvtg #extension line.
 * *num_views receives the declared value (0 if none); `num_views` may be NULL.
 * Comments are preserved; removed text is replaced by blanks. *out is
 * allocated with malloc; free with mvtg_free(). */
mvtg_status mvtg_emulate_shader(const char *src, mvtg_stage stage, char **out,
                                unsigned *num_views, char *log, size_t logsz);

/* Workaround for the Mali r32p1 state bug that applies to ordinary apps:
 * removes `#extension GL_OVR_multiview(2)` lines from a shader that neither
 * declares num_views nor uses gl_ViewID_OVR (the directive is then idle).
 * A shader that does use them is returned unchanged. */
mvtg_status mvtg_strip_idle_multiview_ext(const char *src, char **out,
                                          char *log, size_t logsz);

/* ---------------------------------------------------------------------- */
/* Warmup (Mali r32p1: tess + OVR_multiview2 VS draws nothing if the        */
/* process's first draw was GL_POINTS)                                      */
/* ---------------------------------------------------------------------- */

#ifndef MVTG_APIENTRY
#define MVTG_APIENTRY
#endif

/* GLES entry points of the DRIVER (not of the shim's own exports). Types are
 * binary compatible with GLenum/GLuint/GLint/GLsizei/GLboolean/GLchar. */
typedef struct {
    unsigned (MVTG_APIENTRY *CreateShader)(unsigned type);
    void (MVTG_APIENTRY *ShaderSource)(unsigned s, int n, const char *const *str, const int *len);
    void (MVTG_APIENTRY *CompileShader)(unsigned s);
    void (MVTG_APIENTRY *DeleteShader)(unsigned s);
    unsigned (MVTG_APIENTRY *CreateProgram)(void);
    void (MVTG_APIENTRY *AttachShader)(unsigned p, unsigned s);
    void (MVTG_APIENTRY *LinkProgram)(unsigned p);
    void (MVTG_APIENTRY *UseProgram)(unsigned p);
    void (MVTG_APIENTRY *DeleteProgram)(unsigned p);
    void (MVTG_APIENTRY *GenTextures)(int n, unsigned *t);
    void (MVTG_APIENTRY *DeleteTextures)(int n, const unsigned *t);
    void (MVTG_APIENTRY *BindTexture)(unsigned target, unsigned t);
    void (MVTG_APIENTRY *TexStorage2D)(unsigned target, int levels, unsigned fmt, int w, int h);
    void (MVTG_APIENTRY *GenFramebuffers)(int n, unsigned *f);
    void (MVTG_APIENTRY *DeleteFramebuffers)(int n, const unsigned *f);
    void (MVTG_APIENTRY *BindFramebuffer)(unsigned target, unsigned f);
    void (MVTG_APIENTRY *FramebufferTexture2D)(unsigned target, unsigned att, unsigned tex_target,
                                               unsigned tex, int level);
    void (MVTG_APIENTRY *Viewport)(int x, int y, int w, int h);
    void (MVTG_APIENTRY *DrawArrays)(unsigned mode, int first, int count);
    void (MVTG_APIENTRY *Finish)(void);
    void (MVTG_APIENTRY *GetIntegerv)(unsigned pname, int *v);
    void (MVTG_APIENTRY *Enable)(unsigned cap);
    void (MVTG_APIENTRY *Disable)(unsigned cap);
    unsigned char (MVTG_APIENTRY *IsEnabled)(unsigned cap);
    unsigned (MVTG_APIENTRY *GetError)(void);
} mvtg_gles_api;

/* 1 if the current driver needs the warmup (denylisted GPU/driver).
 * MALI_MVTG_WARMUP=0|1 overrides. Valid after mvtg_init/mvtg_init_ex. */
int mvtg_driver_needs_warmup(void);

/* Draws one GL_TRIANGLES triangle into a private 1x1 texture, once per
 * process, only if mvtg_driver_needs_warmup(). Saves and restores program,
 * framebuffer bindings, TEXTURE_2D binding, viewport, scissor test and
 * rasterizer discard. The caller's pending glError (if any) is consumed by
 * the draw's error check and returned in *saved_error so the shim can
 * re-raise it (may be NULL). Returns 1 if the warmup ran in this call. */
int mvtg_warmup_once(const mvtg_gles_api *api, unsigned *saved_error);

/* Forgets that the warmup ran (tests). */
void mvtg_warmup_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H */
