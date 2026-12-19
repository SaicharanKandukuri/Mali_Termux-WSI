/*
 * gl_multiview_tessellation_geometry_shader.h
 *
 * GL_EXT_multiview_tessellation_geometry_shader (GL ext #538 / GLES ext #319)
 * pentru shim-ul Desktop GL -> OpenGL ES 3.2 peste ARM Mali Bifrost.
 *
 * Extensia NU adauga tokeni sau functii noi. Ea doar ridica restrictii din
 * OVR_multiview:
 *   - tess control / tess eval / geometry sunt permise cand FBO-ul e multiview
 *     (GLES 3.2 sec. 9.2.2.2 si 11.1.3.11);
 *   - `layout(num_views = N) in;` e permis si in TCS/TES/GS (GLSL ES 3.20.05
 *     sec. 4.4.1);
 *   - gl_ViewID_OVR e disponibil si in TCS/TES/GS (sec. 7.1);
 *   - toate stagiile vertex/TCS/TES/GS din program trebuie sa declare acelasi
 *     num_views (link-time) sau sa nu declare niciunul;
 *   - cu OVR_multiview2, valori dependente de gl_ViewID_OVR sunt permise si
 *     pentru alte iesiri decat gl_Position, inclusiv in TCS/TES/GS;
 *   - citirile/scrierile de gl_Layer sunt nedefinite (NU sunt eroare).
 *
 * Modulul nu apeleaza GL. Contextul ii da lista de extensii o singura data
 * (mvtg_init) iar restul sunt functii pure, apelabile din gl_es_emul.c /
 * gl_glslang.cpp / validarea de link si de draw a shim-ului.
 */
#ifndef GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H
#define GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GL_EXT_multiview_tessellation_geometry_shader 1
#define MVTG_EXTENSION_NAME "GL_EXT_multiview_tessellation_geometry_shader"

/* Extensia nu defineste tokeni noi. */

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
    MVTG_ERR_SYNTAX,                /* layout(num_views...) malformat            */
    MVTG_ERR_NUM_VIEWS_VALUE,       /* 0 sau peste max_views                     */
    MVTG_ERR_NUM_VIEWS_STAGE,       /* num_views intr-un stagiu care nu-l permite*/
    MVTG_ERR_NUM_VIEWS_CONFLICT,    /* declaratii diferite in acelasi stagiu     */
    MVTG_ERR_NUM_VIEWS_MISMATCH,    /* valori diferite intre stagii              */
    MVTG_ERR_NUM_VIEWS_MISSING,     /* un stagiu prezent nu declara num_views    */
    MVTG_ERR_EXTENSION_DISABLED,    /* feature folosit fara #extension           */
    MVTG_ERR_EXTENSION_UNSUPPORTED  /* #extension ... : require, dar nesuportata */
} mvtg_status;

const char *mvtg_status_string(mvtg_status s);

/* ---------------------------------------------------------------------- */
/* Detectare                                                              */
/* ---------------------------------------------------------------------- */

/* 1 daca `name` apare ca token intreg in lista separata prin spatii. */
int mvtg_ext_list_has(const char *list, const char *name);

/* Memoreaza suportul din lista de extensii a contextului (glGetString
 * (GL_EXTENSIONS) sau lista interna a shim-ului). Suportat doar daca sunt
 * prezente TOATE: GL_OVR_multiview, GL_OVR_multiview2, GL_EXT_geometry_shader,
 * GL_EXT_tessellation_shader. Intoarce 1 daca e suportat. */
int mvtg_init(const char *gl_extensions);

/* Rezultatul ultimului mvtg_init (0 inainte de init). */
int mvtg_is_supported(void);

/* Adauga " GL_EXT_multiview_tessellation_geometry_shader" la un buffer de
 * extensii DOAR daca e suportata si nu e deja acolo. Intoarce lungimea noua
 * a sirului; nu depaseste `cap`. */
size_t mvtg_append_extension(char *buf, size_t cap);

/* ---------------------------------------------------------------------- */
/* Analiza / traducere GLSL                                               */
/* ---------------------------------------------------------------------- */

/* Cauta `layout(... num_views = N ...) in;` (comentariile sunt ignorate).
 * *num_views = N, sau 0 daca nu exista. max_views = 0 -> fara verificare de
 * maxim (altfel N > max_views e eroare; trimite GL_MAX_VIEWS_OVR).
 * Intoarce MVTG_OK sau eroarea de mai sus; `log` poate fi NULL. */
mvtg_status mvtg_shader_has_num_views(const char *src, mvtg_stage stage,
                                      unsigned max_views, unsigned *num_views,
                                      char *log, size_t logsz);

/* Pregateste sursa pentru driverul Mali, care nu cunoaste extensia:
 *  - `#extension GL_EXT_multiview_tessellation_geometry_shader : B`
 *       -> `#extension GL_OVR_multiview : B`   (B = enable/require/warn)
 *       -> linie goala daca B = disable, sau daca extensia nu e suportata
 *          si B != require (require nesuportat = eroare)
 *  - TCS/TES/GS: insereaza dupa #version
 *       `#define GL_EXT_multiview_tessellation_geometry_shader 1`
 *    (daca sursa nu il defineste deja); apare cu o linie in plus.
 *  - TCS/TES/GS care folosesc num_views sau gl_ViewID_OVR fara extensia
 *    activata -> MVTG_ERR_EXTENSION_DISABLED.
 * Restul sursei (inclusiv layout(num_views = N) in;) trece neschimbat.
 * *out e alocat cu malloc; elibereaza cu mvtg_free(). */
mvtg_status mvtg_translate_shader(const char *src, mvtg_stage stage,
                                  char **out, char *log, size_t logsz);
void mvtg_free(void *p);

/* gl_ViewID_OVR e declarat in acest stagiu? (VS/FS: OVR_multiview;
 * TCS/TES/GS: doar cu extensia). */
int mvtg_viewid_available(mvtg_stage stage);

/* Poate o iesire a stagiului sa depinda de gl_ViewID_OVR?
 * gl_Position: intotdeauna (in stagiile permise). Alte iesiri: doar cu
 * OVR_multiview2 (VS) sau OVR_multiview2 + extensia asta (TCS/TES/GS). */
int mvtg_view_dependent_output_allowed(mvtg_stage stage, int output_is_gl_position);

/* NOTA gl_Layer: citirile/scrierile de gl_Layer sunt nedefinite (nu eroare).
 * Shim-ul nu trebuie sa adauge nicio verificare/eroare pe gl_Layer. */

/* ---------------------------------------------------------------------- */
/* Validare program / draw                                                */
/* ---------------------------------------------------------------------- */

typedef struct {
    int      present;    /* exista cel putin un shader atasat/activ        */
    int      declared;   /* cel putin unul a declarat num_views            */
    unsigned num_views;  /* valoarea declarata (0 daca nu)                 */
    int      conflict;   /* shadere de acelasi tip cu valori diferite      */
} mvtg_stage_info;

typedef struct {
    mvtg_stage_info stage[MVTG_STAGE_COUNT];
} mvtg_program_info;

void mvtg_program_info_init(mvtg_program_info *pi);

/* La link: apeleaza pentru fiecare shader atasat (num_views = 0 daca nu
 * declara). Intoarce MVTG_ERR_NUM_VIEWS_CONFLICT daca doua shadere de acelasi
 * tip declara valori diferite (si marcheaza stagiul). */
mvtg_status mvtg_program_info_add_shader(mvtg_program_info *pi, mvtg_stage stage,
                                         unsigned num_views);

/* Pentru programe separabile: seteaza direct un stagiu din programul activ. */
void mvtg_program_info_set_stage(mvtg_program_info *pi, mvtg_stage stage,
                                 int present, unsigned num_views);

/* Regula de link: daca vreun VS/TCS/TES/GS declara num_views, fiecare tip
 * prezent trebuie sa declare, toate cu aceeasi valoare. Daca extensia nu e
 * activa (`mvtg_enabled` = 0), num_views in TCS/TES/GS e eroare (OVR_multiview
 * il permite doar in vertex). Fragment nu intra in verificare. Erori:
 * link-time (GL_LINK_STATUS = false) sau, la pipeline separabil, GL_INVALID_OPERATION
 * la draw. */
mvtg_status mvtg_validate_program(const mvtg_program_info *pi, int mvtg_enabled,
                                  char *log, size_t logsz);

/* Doar partea schimbata de extensie in validarea de draw. Intoarce MVTG_OK sau
 * eroarea care trebuie raportata ca GL_INVALID_OPERATION.
 *  - FBO multiview + TCS/TES/GS active: eroare DOAR daca extensia nu e activa;
 *  - coerenta num_views intre stagii (mvtg_validate_program).
 * Verificarea num_views(VS) vs numarul de view-uri ale FBO ramane in codul
 * OVR_multiview existent (neschimbata). */
mvtg_status mvtg_validate_draw(int fbo_is_multiview, const mvtg_program_info *pi,
                               int mvtg_enabled, char *log, size_t logsz);

#ifdef __cplusplus
}
#endif

#endif /* GL_MULTIVIEW_TESSELLATION_GEOMETRY_SHADER_H */
