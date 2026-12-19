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
    MVTG_ERR_EXTENSION_UNSUPPORTED  /* #extension ... : require, unsupported */
} mvtg_status;

const char *mvtg_status_string(mvtg_status s);

/* ---------------------------------------------------------------------- */
/* Detection                                                              */
/* ---------------------------------------------------------------------- */

/* Returns 1 if `name` appears as a whole token in the space-separated list. */
int mvtg_ext_list_has(const char *list, const char *name);

/* Stores support from the context's extension list (glGetString
 * (GL_EXTENSIONS) or the shim's internal list). Supported only if ALL of
 * these are present: GL_OVR_multiview, GL_OVR_multiview2,
 * GL_EXT_geometry_shader, GL_EXT_tessellation_shader. Returns 1 if
 * supported. */
int mvtg_init(const char *gl_extensions);

/* Result of the last mvtg_init (0 before init). */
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

#ifdef __cplusplus
}
#endif

#endif /* GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H */
