/*
 * gl_multiview_tessellation_geometry_shader.c
 * See the header for the module description. No GL dependencies.
 */
#include "gl_multiview_tessellation_geometry_shader.h"

#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ====================================================================== */
/* Utilities                                                              */
/* ====================================================================== */

static void logf_(char *log, size_t n, const char *fmt, ...)
{
    va_list ap;
    if (!log || !n)
        return;
    va_start(ap, fmt);
    vsnprintf(log, n, fmt, ap);
    va_end(ap);
}

static const char *stage_name(mvtg_stage s)
{
    static const char *const names[MVTG_STAGE_COUNT] = {
        "vertex", "tessellation control", "tessellation evaluation",
        "geometry", "fragment"
    };
    return ((unsigned)s < MVTG_STAGE_COUNT) ? names[s] : "unknown";
}

static int stage_is_new(mvtg_stage s) /* TCS/TES/GS: unlocked stages */
{
    return s == MVTG_STAGE_TESS_CONTROL || s == MVTG_STAGE_TESS_EVAL ||
           s == MVTG_STAGE_GEOMETRY;
}

static int stage_allows_num_views(mvtg_stage s)
{
    return s == MVTG_STAGE_VERTEX || stage_is_new(s);
}

const char *mvtg_status_string(mvtg_status s)
{
    switch (s) {
    case MVTG_OK:                        return "ok";
    case MVTG_ERR_INVALID_ARGUMENT:      return "invalid argument";
    case MVTG_ERR_OUT_OF_MEMORY:         return "out of memory";
    case MVTG_ERR_SYNTAX:                return "malformed num_views layout";
    case MVTG_ERR_NUM_VIEWS_VALUE:       return "num_views value out of range";
    case MVTG_ERR_NUM_VIEWS_STAGE:       return "num_views not allowed in this stage";
    case MVTG_ERR_NUM_VIEWS_CONFLICT:    return "conflicting num_views in one stage";
    case MVTG_ERR_NUM_VIEWS_MISMATCH:    return "num_views differs between stages";
    case MVTG_ERR_NUM_VIEWS_MISSING:     return "num_views missing in a stage";
    case MVTG_ERR_EXTENSION_DISABLED:    return "extension not enabled in shader";
    case MVTG_ERR_EXTENSION_UNSUPPORTED: return "extension not supported";
    case MVTG_ERR_EMULATION_UNSUPPORTED: return "shader cannot be emulated";
    }
    return "unknown";
}

void mvtg_free(void *p) { free(p); }

/* ====================================================================== */
/* Detection                                                              */
/* ====================================================================== */

static struct {
    int multiview, multiview2, geometry, tessellation, prereq;
    int listed, denylisted, supported;
    mvtg_mode mode;
} g_ctx;

int mvtg_ext_list_has(const char *list, const char *name)
{
    size_t n;
    const char *p = list;

    if (!list || !name || !*name)
        return 0;
    n = strlen(name);
    while (*p) {
        const char *e;
        while (*p == ' ')
            p++;
        e = p;
        while (*e && *e != ' ')
            e++;
        if ((size_t)(e - p) == n && memcmp(p, name, n) == 0)
            return 1;
        p = e;
    }
    return 0;
}

const char *mvtg_mode_string(mvtg_mode m)
{
    switch (m) {
    case MVTG_MODE_OFF:      return "off";
    case MVTG_MODE_NATIVE:   return "native";
    case MVTG_MODE_EMULATED: return "emulated";
    }
    return "unknown";
}

/* Drivers known to expose or accept the extension but misbehave. */
static int gpu_denylisted(const char *renderer, const char *version)
{
    return renderer && version && strstr(renderer, "Mali-G52") &&
           strstr(version, "r32p1");
}

/* -1 = auto (unset or unknown value), else the forced mode. */
static int env_mode(void)
{
    const char *e = getenv("MALI_MVTG_MODE");

    if (!e)
        return -1;
    if (!strcmp(e, "off"))     return MVTG_MODE_OFF;
    if (!strcmp(e, "native"))  return MVTG_MODE_NATIVE;
    if (!strcmp(e, "emulate")) return MVTG_MODE_EMULATED;
    return -1;
}

int mvtg_init_ex(const char *gl_extensions, const char *renderer, const char *version)
{
    int forced = env_mode();

    g_ctx.multiview    = mvtg_ext_list_has(gl_extensions, "GL_OVR_multiview");
    g_ctx.multiview2   = mvtg_ext_list_has(gl_extensions, "GL_OVR_multiview2");
    g_ctx.geometry     = mvtg_ext_list_has(gl_extensions, "GL_EXT_geometry_shader");
    g_ctx.tessellation = mvtg_ext_list_has(gl_extensions, "GL_EXT_tessellation_shader");
    g_ctx.prereq = g_ctx.multiview && g_ctx.multiview2 &&
                   g_ctx.geometry && g_ctx.tessellation;
    g_ctx.listed     = mvtg_ext_list_has(gl_extensions, MVTG_EXTENSION_NAME);
    g_ctx.denylisted = gpu_denylisted(renderer, version);

    if (!g_ctx.prereq || forced == MVTG_MODE_OFF)
        g_ctx.mode = MVTG_MODE_OFF;
    else if (forced == MVTG_MODE_NATIVE || forced == MVTG_MODE_EMULATED)
        g_ctx.mode = (mvtg_mode)forced;
    else if (g_ctx.listed && !g_ctx.denylisted)
        g_ctx.mode = MVTG_MODE_NATIVE;
    else
        g_ctx.mode = MVTG_MODE_EMULATED;
    g_ctx.supported = g_ctx.mode == MVTG_MODE_NATIVE;
    return g_ctx.supported;
}

int mvtg_init(const char *gl_extensions)
{
    return mvtg_init_ex(gl_extensions, NULL, NULL);
}

mvtg_mode mvtg_get_mode(void) { return g_ctx.mode; }

int mvtg_is_supported(void) { return g_ctx.supported; }

size_t mvtg_append_extension(char *buf, size_t cap)
{
    size_t len, nlen;

    if (!buf || !cap)
        return 0;
    len = strlen(buf);
    if (!g_ctx.supported || mvtg_ext_list_has(buf, MVTG_EXTENSION_NAME))
        return len;
    nlen = strlen(MVTG_EXTENSION_NAME);
    if (len + (len ? 1 : 0) + nlen + 1 > cap)
        return len;
    if (len)
        buf[len++] = ' ';
    memcpy(buf + len, MVTG_EXTENSION_NAME, nlen + 1);
    return len + nlen;
}

int mvtg_viewid_available(mvtg_stage stage)
{
    /* OVR_multiview: vertex + fragment. Extension: + TCS/TES/GS (sec. 7.1). */
    if (stage == MVTG_STAGE_VERTEX || stage == MVTG_STAGE_FRAGMENT)
        return g_ctx.multiview;
    if (stage_is_new(stage))
        return g_ctx.supported;
    return 0;
}

int mvtg_view_dependent_output_allowed(mvtg_stage stage, int output_is_gl_position)
{
    if (stage == MVTG_STAGE_VERTEX)
        return output_is_gl_position ? g_ctx.multiview : g_ctx.multiview2;
    if (stage_is_new(stage))
        return g_ctx.supported && (output_is_gl_position || g_ctx.multiview2);
    return 0;
}

/* ====================================================================== */
/* Minimal lexer: comments are replaced with spaces (newlines preserved,   */
/* so offsets and line numbers stay identical to the original).            */
/* ====================================================================== */

static char *strip_comments(const char *src, size_t *len_out)
{
    size_t n = strlen(src), i = 0;
    char *o = (char *)malloc(n + 1);

    if (!o)
        return NULL;
    while (i < n) {
        if (src[i] == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') { o[i] = ' '; i++; }
        } else if (src[i] == '/' && i + 1 < n && src[i + 1] == '*') {
            o[i] = ' '; o[i + 1] = ' '; i += 2;
            while (i < n && !(src[i] == '*' && i + 1 < n && src[i + 1] == '/')) {
                o[i] = (src[i] == '\n') ? '\n' : ' ';
                i++;
            }
            if (i < n) { o[i] = ' '; o[i + 1] = ' '; i += 2; }
        } else {
            o[i] = src[i];
            i++;
        }
    }
    o[n] = '\0';
    *len_out = n;
    return o;
}

typedef enum { TK_END, TK_IDENT, TK_NUMBER, TK_PUNCT } tk_type;
typedef struct { tk_type type; char text[64]; } token;
typedef struct { const char *base; const char *p; } lexer;

static int at_line_start(const lexer *lx, const char *p)
{
    const char *q = p;
    while (q > lx->base && (q[-1] == ' ' || q[-1] == '\t' || q[-1] == '\r'))
        q--;
    return q == lx->base || q[-1] == '\n';
}

static void next_token(lexer *lx, token *t)
{
    const char *p = lx->p;
    size_t n = 0;

    for (;;) {
        while (*p && isspace((unsigned char)*p))
            p++;
        if (*p == '#' && at_line_start(lx, p)) { /* preprocessor line */
            while (*p && !(*p == '\n' && p[-1] != '\\'))
                p++;
            continue;
        }
        break;
    }
    t->text[0] = '\0';
    if (!*p) {
        t->type = TK_END;
    } else if (isalpha((unsigned char)*p) || *p == '_') {
        t->type = TK_IDENT;
        while (isalnum((unsigned char)*p) || *p == '_') {
            if (n < sizeof t->text - 1) t->text[n++] = *p;
            p++;
        }
    } else if (isdigit((unsigned char)*p)) {
        t->type = TK_NUMBER;
        while (isalnum((unsigned char)*p) || *p == '_' || *p == '.') {
            if (n < sizeof t->text - 1) t->text[n++] = *p;
            p++;
        }
    } else {
        t->type = TK_PUNCT;
        t->text[n++] = *p++;
    }
    t->text[n] = '\0';
    lx->p = p;
}

static int tk_punct(const token *t, char c) { return t->type == TK_PUNCT && t->text[0] == c; }
static int tk_ident(const token *t, const char *s) { return t->type == TK_IDENT && !strcmp(t->text, s); }

/*
 * Scans the source (without comments). Finds layout(... num_views = N ...) in;
 * and usage of gl_ViewID_OVR. "in;" rule: GLSL ES 3.20.05 sec. 4.4.1
 * (num_views is an input layout qualifier with no declarator).
 */
static mvtg_status scan_source(const char *clean, unsigned *nv, int *uses_viewid,
                               char *log, size_t logsz)
{
    lexer lx = { clean, clean };
    token t;
    int have = 0;

    *nv = 0;
    *uses_viewid = 0;
    for (;;) {
        next_token(&lx, &t);
        if (t.type == TK_END)
            break;
        if (tk_ident(&t, "gl_ViewID_OVR")) { *uses_viewid = 1; continue; }
        if (!tk_ident(&t, "layout"))
            continue;

        next_token(&lx, &t);
        if (!tk_punct(&t, '('))
            continue;

        {
            int found = 0;
            unsigned val = 0;

            for (;;) {
                next_token(&lx, &t);
                if (t.type == TK_END) {
                    logf_(log, logsz, "unterminated layout(...)");
                    return MVTG_ERR_SYNTAX;
                }
                if (tk_punct(&t, ')'))
                    break;
                if (tk_ident(&t, "num_views")) {
                    token e;
                    char *end;
                    unsigned long v;

                    next_token(&lx, &e);
                    if (!tk_punct(&e, '=')) {
                        logf_(log, logsz, "num_views must be followed by '='");
                        return MVTG_ERR_SYNTAX;
                    }
                    next_token(&lx, &e);
                    if (e.type != TK_NUMBER) {
                        logf_(log, logsz, "num_views needs an integer constant");
                        return MVTG_ERR_SYNTAX;
                    }
                    v = strtoul(e.text, &end, 0);
                    if (*end == 'u' || *end == 'U')
                        end++;
                    if (*end) {
                        logf_(log, logsz, "bad num_views value '%s'", e.text);
                        return MVTG_ERR_SYNTAX;
                    }
                    if (v == 0 || v > 0xFFFFu) {
                        logf_(log, logsz, "num_views = %lu is out of range", v);
                        return MVTG_ERR_NUM_VIEWS_VALUE;
                    }
                    if (found && (unsigned)v != val) {
                        logf_(log, logsz, "num_views declared twice with different values");
                        return MVTG_ERR_NUM_VIEWS_CONFLICT;
                    }
                    found = 1;
                    val = (unsigned)v;
                }
            }
            if (found) {
                next_token(&lx, &t);
                if (!tk_ident(&t, "in")) {
                    logf_(log, logsz, "num_views is only valid on 'in'");
                    return MVTG_ERR_SYNTAX;
                }
                next_token(&lx, &t);
                if (!tk_punct(&t, ';')) {
                    logf_(log, logsz, "layout(num_views = N) in; takes no declarator");
                    return MVTG_ERR_SYNTAX;
                }
                if (have && val != *nv) {
                    logf_(log, logsz, "num_views declared twice with different values");
                    return MVTG_ERR_NUM_VIEWS_CONFLICT;
                }
                *nv = val;
                have = 1;
            }
        }
    }
    return MVTG_OK;
}

mvtg_status mvtg_shader_has_num_views(const char *src, mvtg_stage stage,
                                      unsigned max_views, unsigned *num_views,
                                      char *log, size_t logsz)
{
    char *clean;
    size_t n;
    unsigned nv;
    int uses;
    mvtg_status st;

    if (!src || !num_views || (unsigned)stage >= MVTG_STAGE_COUNT)
        return MVTG_ERR_INVALID_ARGUMENT;
    *num_views = 0;
    clean = strip_comments(src, &n);
    if (!clean)
        return MVTG_ERR_OUT_OF_MEMORY;
    st = scan_source(clean, &nv, &uses, log, logsz);
    free(clean);
    if (st != MVTG_OK)
        return st;
    if (nv && !stage_allows_num_views(stage)) {
        logf_(log, logsz, "num_views is not allowed in a %s shader", stage_name(stage));
        return MVTG_ERR_NUM_VIEWS_STAGE;
    }
    if (nv && max_views && nv > max_views) {
        logf_(log, logsz, "num_views = %u exceeds GL_MAX_VIEWS_OVR (%u)", nv, max_views);
        return MVTG_ERR_NUM_VIEWS_VALUE;
    }
    *num_views = nv;
    return MVTG_OK;
}

/* ====================================================================== */
/* Translation (#extension / #define)                                     */
/* ====================================================================== */

static const char *skip_blank(const char *s, const char *e)
{
    while (s < e && (*s == ' ' || *s == '\t' || *s == '\r'))
        s++;
    return s;
}

static const char *read_word(const char *s, const char *e, char *out, size_t cap)
{
    size_t n = 0;
    while (s < e && (isalnum((unsigned char)*s) || *s == '_')) {
        if (n + 1 < cap) out[n++] = *s;
        s++;
    }
    out[n] = '\0';
    return s;
}

/* Is [s,e) a preprocessor line? Writes directive name, *rest = after it. */
static int pp_line(const char *s, const char *e, char *dir, size_t cap, const char **rest)
{
    s = skip_blank(s, e);
    if (s >= e || *s != '#')
        return 0;
    s = skip_blank(s + 1, e);
    s = read_word(s, e, dir, cap);
    *rest = s;
    return 1;
}

/* Parses "#extension NAME : BEHAVIOR". *after = after BEHAVIOR. */
static int parse_extension(const char *rest, const char *e, char *name, size_t ncap,
                           char *beh, size_t bcap, const char **after)
{
    rest = skip_blank(rest, e);
    rest = read_word(rest, e, name, ncap);
    rest = skip_blank(rest, e);
    if (rest >= e || *rest != ':')
        return 0;
    rest = skip_blank(rest + 1, e);
    rest = read_word(rest, e, beh, bcap);
    if (!beh[0])
        return 0;
    *after = rest;
    return 1;
}

typedef struct {
    int ext_seen, ext_on, any_require, version_found, already_defined;
} dir_info;

static void for_each_line_info(const char *clean, size_t n, dir_info *di)
{
    size_t ls = 0;

    memset(di, 0, sizeof *di);
    while (ls < n) {
        size_t le = ls;
        char dir[16], name[96], beh[16];
        const char *rest, *after;

        while (le < n && clean[le] != '\n')
            le++;
        if (pp_line(clean + ls, clean + le, dir, sizeof dir, &rest)) {
            if (!strcmp(dir, "version")) {
                di->version_found = 1;
            } else if (!strcmp(dir, "define")) {
                read_word(skip_blank(rest, clean + le), clean + le, name, sizeof name);
                if (!strcmp(name, MVTG_EXTENSION_NAME))
                    di->already_defined = 1;
            } else if (!strcmp(dir, "extension") &&
                       parse_extension(rest, clean + le, name, sizeof name, beh,
                                       sizeof beh, &after) &&
                       !strcmp(name, MVTG_EXTENSION_NAME)) {
                di->ext_seen = 1;
                di->ext_on = strcmp(beh, "disable") != 0;
                if (!strcmp(beh, "require"))
                    di->any_require = 1;
            }
        }
        ls = le + 1;
    }
}

typedef struct { char *p; size_t len, cap; int oom; } outbuf;

static void emit(outbuf *o, const char *s, size_t n)
{
    if (o->oom)
        return;
    if (o->len + n + 1 > o->cap) { o->oom = 1; return; }
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = '\0';
}

#define EMIT_LIT(o, lit) emit((o), (lit), sizeof(lit) - 1)

mvtg_status mvtg_translate_shader(const char *src, mvtg_stage stage,
                                  char **out, char *log, size_t logsz)
{
    char *clean;
    size_t n, ls = 0;
    unsigned nv;
    int uses, inject, version_done = 0;
    dir_info di;
    mvtg_status st;
    outbuf o;

    if (!src || !out || (unsigned)stage >= MVTG_STAGE_COUNT)
        return MVTG_ERR_INVALID_ARGUMENT;
    *out = NULL;

    clean = strip_comments(src, &n);
    if (!clean)
        return MVTG_ERR_OUT_OF_MEMORY;

    st = scan_source(clean, &nv, &uses, log, logsz);
    if (st != MVTG_OK) { free(clean); return st; }
    if (nv && !stage_allows_num_views(stage)) {
        logf_(log, logsz, "num_views is not allowed in a %s shader", stage_name(stage));
        free(clean);
        return MVTG_ERR_NUM_VIEWS_STAGE;
    }

    for_each_line_info(clean, n, &di);

    if (di.any_require && !g_ctx.supported) {
        logf_(log, logsz, "%s is not supported by this context", MVTG_EXTENSION_NAME);
        free(clean);
        return MVTG_ERR_EXTENSION_UNSUPPORTED;
    }
    if (stage_is_new(stage) && (nv || uses) && !(g_ctx.supported && di.ext_on)) {
        logf_(log, logsz,
              "%s shader uses num_views/gl_ViewID_OVR without enabling %s",
              stage_name(stage), MVTG_EXTENSION_NAME);
        free(clean);
        return g_ctx.supported ? MVTG_ERR_EXTENSION_DISABLED
                               : MVTG_ERR_EXTENSION_UNSUPPORTED;
    }

    inject = g_ctx.supported && stage_is_new(stage) && di.version_found &&
             !di.already_defined;

    o.cap = n + 256;
    o.len = 0;
    o.oom = 0;
    o.p = (char *)malloc(o.cap);
    if (!o.p) { free(clean); return MVTG_ERR_OUT_OF_MEMORY; }
    o.p[0] = '\0';

    while (ls < n) {
        size_t le = ls;
        int has_nl, replaced = 0;
        char dir[16], name[96], beh[16];
        const char *rest, *after;
        int is_pp;

        while (le < n && clean[le] != '\n')
            le++;
        has_nl = le < n;
        is_pp = pp_line(clean + ls, clean + le, dir, sizeof dir, &rest);

        if (is_pp && !strcmp(dir, "extension") &&
            parse_extension(rest, clean + le, name, sizeof name, beh, sizeof beh, &after) &&
            !strcmp(name, MVTG_EXTENSION_NAME)) {
            replaced = 1;
            if (strcmp(beh, "disable") != 0 && g_ctx.supported) {
                EMIT_LIT(&o, "#extension GL_OVR_multiview : ");
                emit(&o, beh, strlen(beh));
            }
            /* preserve the rest of the original line (e.g. a comment that
             * starts here and continues onto following lines) */
            emit(&o, src + (after - clean), le - (size_t)(after - clean));
        }
        if (!replaced)
            emit(&o, src + ls, le - ls);
        if (has_nl)
            EMIT_LIT(&o, "\n");

        if (is_pp && !version_done && !strcmp(dir, "version")) {
            version_done = 1;
            if (inject) {
                if (!has_nl)
                    EMIT_LIT(&o, "\n");
                EMIT_LIT(&o, "#define " MVTG_EXTENSION_NAME " 1\n");
            }
        }
        ls = le + 1;
    }

    free(clean);
    if (o.oom) {
        free(o.p);
        return MVTG_ERR_OUT_OF_MEMORY;
    }
    *out = o.p;
    return MVTG_OK;
}

/* ====================================================================== */
/* Program / draw validation                                              */
/* ====================================================================== */

void mvtg_program_info_init(mvtg_program_info *pi)
{
    if (pi)
        memset(pi, 0, sizeof *pi);
}

mvtg_status mvtg_program_info_add_shader(mvtg_program_info *pi, mvtg_stage stage,
                                         unsigned num_views)
{
    mvtg_stage_info *si;

    if (!pi || (unsigned)stage >= MVTG_STAGE_COUNT)
        return MVTG_ERR_INVALID_ARGUMENT;
    si = &pi->stage[stage];
    si->present = 1;
    if (!num_views)
        return MVTG_OK;
    /* "multiple shaders of the same type ... declarations must be identical" */
    if (si->declared && si->num_views != num_views) {
        si->conflict = 1;
        return MVTG_ERR_NUM_VIEWS_CONFLICT;
    }
    si->declared = 1;
    si->num_views = num_views;
    return MVTG_OK;
}

void mvtg_program_info_set_stage(mvtg_program_info *pi, mvtg_stage stage,
                                 int present, unsigned num_views)
{
    mvtg_stage_info *si;

    if (!pi || (unsigned)stage >= MVTG_STAGE_COUNT)
        return;
    si = &pi->stage[stage];
    memset(si, 0, sizeof *si);
    si->present = present != 0;
    if (si->present && num_views) {
        si->declared = 1;
        si->num_views = num_views;
    }
}

mvtg_status mvtg_validate_program(const mvtg_program_info *pi, int mvtg_enabled,
                                  char *log, size_t logsz)
{
    int s, any_declared = 0;
    unsigned ref = 0;

    if (!pi)
        return MVTG_ERR_INVALID_ARGUMENT;

    for (s = MVTG_STAGE_VERTEX; s <= MVTG_STAGE_GEOMETRY; s++) {
        if (pi->stage[s].conflict) {
            logf_(log, logsz, "%s shaders declare different num_views values",
                  stage_name((mvtg_stage)s));
            return MVTG_ERR_NUM_VIEWS_CONFLICT;
        }
    }

    if (!mvtg_enabled) {
        /* OVR_multiview alone: num_views only in vertex. */
        for (s = MVTG_STAGE_TESS_CONTROL; s <= MVTG_STAGE_GEOMETRY; s++) {
            if (pi->stage[s].present && pi->stage[s].declared) {
                logf_(log, logsz,
                      "num_views in a %s shader requires %s",
                      stage_name((mvtg_stage)s), MVTG_EXTENSION_NAME);
                return MVTG_ERR_NUM_VIEWS_STAGE;
            }
        }
        return MVTG_OK;
    }

    for (s = MVTG_STAGE_VERTEX; s <= MVTG_STAGE_GEOMETRY; s++)
        if (pi->stage[s].present && pi->stage[s].declared)
            any_declared = 1;
    if (!any_declared)
        return MVTG_OK; /* program without multiview */

    /* sec. 4.4.1 (modified): if any stage declares it, every present stage
     * must declare it with the same value. */
    for (s = MVTG_STAGE_VERTEX; s <= MVTG_STAGE_GEOMETRY; s++) {
        const mvtg_stage_info *si = &pi->stage[s];
        if (!si->present)
            continue;
        if (!si->declared) {
            logf_(log, logsz,
                  "%s stage does not declare num_views but another stage does",
                  stage_name((mvtg_stage)s));
            return MVTG_ERR_NUM_VIEWS_MISSING;
        }
        if (!ref) {
            ref = si->num_views;
        } else if (si->num_views != ref) {
            logf_(log, logsz,
                  "%s stage declares num_views = %u, expected %u",
                  stage_name((mvtg_stage)s), si->num_views, ref);
            return MVTG_ERR_NUM_VIEWS_MISMATCH;
        }
    }
    return MVTG_OK;
}

mvtg_status mvtg_validate_draw(int fbo_is_multiview, const mvtg_program_info *pi,
                               int mvtg_enabled, char *log, size_t logsz)
{
    if (!pi)
        return MVTG_ERR_INVALID_ARGUMENT;

    /* 11.1.3.11: the OVR_multiview restriction "TCS/TES/GS active + multiview FBO"
     * remains only when the extension is inactive. With the extension, it is removed. */
    if (fbo_is_multiview && !mvtg_enabled &&
        (pi->stage[MVTG_STAGE_TESS_CONTROL].present ||
         pi->stage[MVTG_STAGE_TESS_EVAL].present ||
         pi->stage[MVTG_STAGE_GEOMETRY].present)) {
        logf_(log, logsz,
              "tessellation/geometry with a multiview framebuffer requires %s",
              MVTG_EXTENSION_NAME);
        return MVTG_ERR_NUM_VIEWS_STAGE;
    }

    /* New condition in 11.1.3.11: num_views declared in one stage, but
     * missing/different in another (especially relevant for separable programs). */
    return mvtg_validate_program(pi, mvtg_enabled, log, logsz);
}

/* ====================================================================== */
/* Emulation rewrite (GS + gl_Layer)                                       */
/* ====================================================================== */

#define MVTG_PRELUDE \
    "uniform int " MVTG_BASE_UNIFORM "; void _mvtg_emit() { gl_Layer = " \
    MVTG_BASE_UNIFORM " + gl_InvocationID; EmitVertex(); } "

typedef struct { size_t a, b; const char *rep; } edit_t; /* rep NULL = blank */
typedef struct { edit_t *v; size_t n, cap; int oom; } edits_t;

static void edit_add(edits_t *E, size_t a, size_t b, const char *rep)
{
    size_t i;

    if (E->oom)
        return;
    if (E->n == E->cap) {
        size_t nc = E->cap ? E->cap * 2 : 16;
        edit_t *nv = (edit_t *)realloc(E->v, nc * sizeof *nv);
        if (!nv) { E->oom = 1; return; }
        E->v = nv;
        E->cap = nc;
    }
    i = E->n++;
    while (i > 0 && E->v[i - 1].a > a) {
        E->v[i] = E->v[i - 1];
        i--;
    }
    E->v[i].a = a;
    E->v[i].b = b;
    E->v[i].rep = rep;
}

static char *edits_apply(const char *src, size_t n, const edits_t *E)
{
    size_t i, k, cap = n + 1, pos = 0, len = 0;
    char *o;

    for (i = 0; i < E->n; i++)
        if (E->v[i].rep)
            cap += strlen(E->v[i].rep);
    o = (char *)malloc(cap);
    if (!o)
        return NULL;
    for (i = 0; i < E->n; i++) {
        const edit_t *e = &E->v[i];

        if (e->a < pos)
            continue; /* overlapping edit: ignore */
        memcpy(o + len, src + pos, e->a - pos);
        len += e->a - pos;
        if (e->rep) {
            size_t rl = strlen(e->rep);
            memcpy(o + len, e->rep, rl);
            len += rl;
        } else {
            for (k = e->a; k < e->b; k++)
                o[len++] = (src[k] == '\n') ? '\n' : ' ';
        }
        pos = e->b;
    }
    memcpy(o + len, src + pos, n - pos);
    len += n - pos;
    o[len] = '\0';
    return o;
}

static int is_id_start(char c) { return isalpha((unsigned char)c) || c == '_'; }
static int is_id_char(char c)  { return isalnum((unsigned char)c) || c == '_'; }

static int id_eq(const char *p, size_t len, const char *id)
{
    return strlen(id) == len && !memcmp(p, id, len);
}

/* Whole-token search for identifier `id` in [s, s+n). */
static int has_ident(const char *s, size_t n, const char *id)
{
    size_t i = 0;

    while (i < n) {
        if (is_id_start(s[i])) {
            size_t b = i;
            while (i < n && is_id_char(s[i]))
                i++;
            if (id_eq(s + b, i - b, id))
                return 1;
        } else if (isdigit((unsigned char)s[i])) {
            while (i < n && is_id_char(s[i]))
                i++;
        } else {
            i++;
        }
    }
    return 0;
}

static int pp_start(const char *clean, size_t i)
{
    while (i > 0 && (clean[i - 1] == ' ' || clean[i - 1] == '\t' || clean[i - 1] == '\r'))
        i--;
    return i == 0 || clean[i - 1] == '\n';
}

static mvtg_status rewrite_shader(const char *src, mvtg_stage stage, int strip_only,
                                  char **out, unsigned *num_views, char *log, size_t logsz)
{
    char *clean;
    size_t n, i = 0, first_tok = 0;
    int have_first = 0, uses, has_inv;
    unsigned nv;
    mvtg_status st;
    edits_t E;

    if (!src || !out || (unsigned)stage >= MVTG_STAGE_COUNT)
        return MVTG_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (num_views)
        *num_views = 0;
    memset(&E, 0, sizeof E);
    clean = strip_comments(src, &n);
    if (!clean)
        return MVTG_ERR_OUT_OF_MEMORY;
    st = scan_source(clean, &nv, &uses, log, logsz);
    if (st != MVTG_OK)
        goto done;
    if (nv && !stage_allows_num_views(stage)) {
        logf_(log, logsz, "num_views is not allowed in a %s shader", stage_name(stage));
        st = MVTG_ERR_NUM_VIEWS_STAGE;
        goto done;
    }
    has_inv = has_ident(clean, n, "invocations");

    if (strip_only) {
        if (nv || uses) { /* directive is in use: leave the shader alone */
            char *cp = (char *)malloc(n + 1);
            if (!cp) { st = MVTG_ERR_OUT_OF_MEMORY; goto done; }
            memcpy(cp, src, n + 1);
            *out = cp;
            goto done;
        }
    } else {
        if (uses && stage != MVTG_STAGE_GEOMETRY) {
            logf_(log, logsz, "gl_ViewID_OVR in a %s shader cannot be emulated", stage_name(stage));
            st = MVTG_ERR_EMULATION_UNSUPPORTED;
            goto done;
        }
        if (nv && (stage == MVTG_STAGE_TESS_CONTROL || stage == MVTG_STAGE_TESS_EVAL)) {
            logf_(log, logsz, "num_views in a %s shader cannot be emulated", stage_name(stage));
            st = MVTG_ERR_EMULATION_UNSUPPORTED;
            goto done;
        }
        if (stage == MVTG_STAGE_GEOMETRY) {
            if (has_inv) {
                logf_(log, logsz, "geometry shader declares its own invocations: cannot be emulated");
                st = MVTG_ERR_EMULATION_UNSUPPORTED;
                goto done;
            }
            if (uses && !nv) {
                logf_(log, logsz, "geometry shader uses gl_ViewID_OVR without num_views");
                st = MVTG_ERR_NUM_VIEWS_MISSING;
                goto done;
            }
        }
    }

    while (i < n) {
        char c = clean[i];

        if (isspace((unsigned char)c)) { i++; continue; }
        if (c == '#' && pp_start(clean, i)) {
            size_t le = i, hash = i;
            char dir[16], name[96], beh[16];
            const char *rest, *after;

            while (le < n && clean[le] != '\n')
                le++;
            if (pp_line(clean + i, clean + le, dir, sizeof dir, &rest) &&
                !strcmp(dir, "extension") &&
                parse_extension(rest, clean + le, name, sizeof name, beh, sizeof beh, &after)) {
                size_t aend = (size_t)(after - clean);
                int mv = !strcmp(name, MVTG_EXTENSION_NAME);
                int ovr = !strcmp(name, "GL_OVR_multiview") || !strcmp(name, "GL_OVR_multiview2");

                if (strip_only ? ovr : (mv || (ovr && stage != MVTG_STAGE_FRAGMENT)))
                    edit_add(&E, hash, aend, NULL);
            }
            i = le;
            continue;
        }
        if (!have_first) {
            first_tok = i;
            have_first = 1;
        }
        if (is_id_start(c)) {
            size_t s = i, e;

            while (i < n && is_id_char(clean[i]))
                i++;
            e = i;
            if (strip_only)
                continue;
            if (id_eq(clean + s, e - s, "gl_ViewID_OVR")) {
                if (stage == MVTG_STAGE_GEOMETRY)
                    edit_add(&E, s, e, "uint(gl_InvocationID)");
            } else if (stage == MVTG_STAGE_GEOMETRY && nv && id_eq(clean + s, e - s, "EmitVertex")) {
                size_t q = e;
                while (q < n && isspace((unsigned char)clean[q]))
                    q++;
                if (q < n && clean[q] == '(')
                    edit_add(&E, s, e, "_mvtg_emit");
            } else if (stage == MVTG_STAGE_GEOMETRY && id_eq(clean + s, e - s, "num_views")) {
                edit_add(&E, s, e, "invocations");
            } else if (stage == MVTG_STAGE_VERTEX && nv && id_eq(clean + s, e - s, "layout")) {
                size_t q = e, open, depth = 0;
                int comma = 0;

                while (q < n && isspace((unsigned char)clean[q]))
                    q++;
                if (q < n && clean[q] == '(') {
                    open = q;
                    for (; q < n; q++) {
                        if (clean[q] == '(') depth++;
                        else if (clean[q] == ')') { if (--depth == 0) break; }
                        else if (clean[q] == ',' && depth == 1) comma = 1;
                    }
                    if (q < n && has_ident(clean + open + 1, q - open - 1, "num_views")) {
                        size_t r = q + 1;
                        while (r < n && isspace((unsigned char)clean[r]))
                            r++;
                        if (comma) {
                            logf_(log, logsz, "num_views combined with other qualifiers: cannot be emulated");
                            st = MVTG_ERR_EMULATION_UNSUPPORTED;
                            goto done;
                        }
                        if (r + 1 < n && clean[r] == 'i' && clean[r + 1] == 'n') {
                            r += 2;
                            while (r < n && isspace((unsigned char)clean[r]))
                                r++;
                            if (r < n && clean[r] == ';') {
                                edit_add(&E, s, r + 1, NULL);
                                i = r + 1;
                            }
                        }
                    }
                }
            }
            continue;
        }
        if (isdigit((unsigned char)c)) {
            while (i < n && is_id_char(clean[i]))
                i++;
            continue;
        }
        i++;
    }

    if (!strip_only && stage == MVTG_STAGE_GEOMETRY && nv && have_first)
        edit_add(&E, first_tok, first_tok, MVTG_PRELUDE);
    if (E.oom) { st = MVTG_ERR_OUT_OF_MEMORY; goto done; }
    *out = edits_apply(src, n, &E);
    if (!*out) { st = MVTG_ERR_OUT_OF_MEMORY; goto done; }
    if (num_views)
        *num_views = nv;
    st = MVTG_OK;
done:
    free(E.v);
    free(clean);
    return st;
}

mvtg_status mvtg_emulate_shader(const char *src, mvtg_stage stage, char **out,
                                unsigned *num_views, char *log, size_t logsz)
{
    return rewrite_shader(src, stage, 0, out, num_views, log, logsz);
}

mvtg_status mvtg_strip_idle_multiview_ext(const char *src, char **out, char *log, size_t logsz)
{
    return rewrite_shader(src, MVTG_STAGE_VERTEX, 1, out, NULL, log, logsz);
}

/* ====================================================================== */
/* Warmup                                                                 */
/* ====================================================================== */

static pthread_mutex_t g_warm_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_warmed;

int mvtg_driver_needs_warmup(void)
{
    const char *e = getenv("MALI_MVTG_WARMUP");

    if (e && e[0] == '0')
        return 0;
    if (e && e[0] == '1')
        return 1;
    return g_ctx.denylisted;
}

void mvtg_warmup_reset(void)
{
    pthread_mutex_lock(&g_warm_mx);
    g_warmed = 0;
    pthread_mutex_unlock(&g_warm_mx);
}

#define W_VERTEX_SHADER    0x8B31
#define W_FRAGMENT_SHADER  0x8B30
#define W_TEXTURE_2D       0x0DE1
#define W_FRAMEBUFFER      0x8D40
#define W_DRAW_FRAMEBUFFER 0x8CA9
#define W_READ_FRAMEBUFFER 0x8CA8
#define W_COLOR_ATT0       0x8CE0
#define W_RGBA8            0x8058
#define W_TRIANGLES        0x0004
#define W_CURRENT_PROGRAM  0x8B8D
#define W_DRAW_FB_BINDING  0x8CA6
#define W_READ_FB_BINDING  0x8CAA
#define W_TEX_BINDING_2D   0x8069
#define W_VIEWPORT         0x0BA2
#define W_RASTER_DISCARD   0x8C89
#define W_SCISSOR_TEST     0x0C11

static void warmup_draw(const mvtg_gles_api *a, unsigned *saved_error)
{
    static const char *const vs =
        "#version 320 es\n"
        "void main() {\n"
        "  vec2 p[3] = vec2[3](vec2(-1.0,-1.0), vec2(3.0,-1.0), vec2(-1.0,3.0));\n"
        "  gl_Position = vec4(p[gl_VertexID], 0.0, 1.0);\n"
        "}\n";
    static const char *const fs =
        "#version 320 es\n"
        "precision mediump float;\n"
        "layout(location = 0) out vec4 o;\n"
        "void main() { o = vec4(1.0, 0.0, 0.0, 1.0); }\n";
    int prog0 = 0, dfb0 = 0, rfb0 = 0, tex0 = 0, vp[4] = { 0, 0, 0, 0 };
    unsigned char discard0, scissor0;
    unsigned sv, sf, prog, tex = 0, fbo = 0, e;

    e = a->GetError();
    if (saved_error)
        *saved_error = e;
    while (a->GetError() != 0) { }

    a->GetIntegerv(W_CURRENT_PROGRAM, &prog0);
    a->GetIntegerv(W_DRAW_FB_BINDING, &dfb0);
    a->GetIntegerv(W_READ_FB_BINDING, &rfb0);
    a->GetIntegerv(W_TEX_BINDING_2D, &tex0);
    a->GetIntegerv(W_VIEWPORT, vp);
    discard0 = a->IsEnabled(W_RASTER_DISCARD);
    scissor0 = a->IsEnabled(W_SCISSOR_TEST);

    sv = a->CreateShader(W_VERTEX_SHADER);
    a->ShaderSource(sv, 1, &vs, NULL);
    a->CompileShader(sv);
    sf = a->CreateShader(W_FRAGMENT_SHADER);
    a->ShaderSource(sf, 1, &fs, NULL);
    a->CompileShader(sf);
    prog = a->CreateProgram();
    a->AttachShader(prog, sv);
    a->AttachShader(prog, sf);
    a->LinkProgram(prog);
    a->DeleteShader(sv);
    a->DeleteShader(sf);

    a->GenTextures(1, &tex);
    a->BindTexture(W_TEXTURE_2D, tex);
    a->TexStorage2D(W_TEXTURE_2D, 1, W_RGBA8, 1, 1);
    a->GenFramebuffers(1, &fbo);
    a->BindFramebuffer(W_FRAMEBUFFER, fbo);
    a->FramebufferTexture2D(W_FRAMEBUFFER, W_COLOR_ATT0, W_TEXTURE_2D, tex, 0);
    a->Viewport(0, 0, 1, 1);
    if (discard0) a->Disable(W_RASTER_DISCARD);
    if (scissor0) a->Disable(W_SCISSOR_TEST);
    a->UseProgram(prog);
    a->DrawArrays(W_TRIANGLES, 0, 3);
    a->Finish();
    while (a->GetError() != 0) { }

    if (scissor0) a->Enable(W_SCISSOR_TEST);
    if (discard0) a->Enable(W_RASTER_DISCARD);
    a->Viewport(vp[0], vp[1], vp[2], vp[3]);
    a->BindFramebuffer(W_DRAW_FRAMEBUFFER, (unsigned)dfb0);
    a->BindFramebuffer(W_READ_FRAMEBUFFER, (unsigned)rfb0);
    a->BindTexture(W_TEXTURE_2D, (unsigned)tex0);
    a->UseProgram((unsigned)prog0);
    a->DeleteFramebuffers(1, &fbo);
    a->DeleteTextures(1, &tex);
    a->DeleteProgram(prog);
}

int mvtg_warmup_once(const mvtg_gles_api *api, unsigned *saved_error)
{
    int ran = 0;

    if (saved_error)
        *saved_error = 0;
    if (!api || !api->DrawArrays || !api->CreateShader || !api->GetError ||
        !api->GetIntegerv || !api->IsEnabled)
        return 0;
    if (!mvtg_driver_needs_warmup())
        return 0;
    pthread_mutex_lock(&g_warm_mx);
    if (!g_warmed) {
        warmup_draw(api, saved_error);
        g_warmed = 1;
        ran = 1;
    }
    pthread_mutex_unlock(&g_warm_mx);
    return ran;
}
