/*
 * gl_mrt.c - fragment MRT fallback for Mali devices that expose fewer color
 * attachments than desktop GL requires (Blender EEVEE surface shaders can
 * declare more fragment outputs than the driver draw-buffer limit).
 *
 * Main shader keeps outputs 0..3 (outputs >=4 are demoted to ordinary globals).
 * When a single vec4 extra output targets an RGBA16F 2D-array attachment, the
 * main shader writes it directly with imageStore into a reserved image unit.
 * Otherwise, for each group of four extra outputs a small variant program is
 * linked that emits only that group at locations 0..3; at draw time the same
 * geometry is replayed with the variant into a temporary FBO whose color
 * targets are the real textures attached to the shadowed COLOR4+ attachments.
 * Blending, depth testing, scissor/viewport and image/sampler bindings are
 * preserved.
 *
 * Included by gl_es_emul.c after gl_dsa.c, so all early helpers and the
 * front-end translation/image tables are available.
 */

#include <stdarg.h>

static void* mrt_gp_raw(const char* n) {
    if (!G_mali) return NULL;
    return dlsym(G_mali, n);
}

typedef void (*MRT_gi)(unsigned, int*);
typedef void (*MRT_gbv)(unsigned, unsigned char*);
typedef unsigned char (*MRT_is)(unsigned);
typedef void (*MRT_ui)(unsigned);
typedef void (*MRT_uiui)(unsigned, unsigned);
typedef void (*MRT_genfb)(int, unsigned*);
typedef void (*MRT_delfb)(int, const unsigned*);
typedef void (*MRT_fbt2)(unsigned, unsigned, unsigned, unsigned, int);
typedef void (*MRT_fbtl)(unsigned, unsigned, unsigned, int, int);
typedef void (*MRT_fbt)(unsigned, unsigned, unsigned, int);
typedef void (*MRT_fbr)(unsigned, unsigned, unsigned, unsigned);
typedef unsigned (*MRT_chkfb)(unsigned);
typedef void (*MRT_dbs)(int, const unsigned*);
typedef void (*MRT_clear)(unsigned);
typedef void (*MRT_cbfv)(unsigned, int, const float*);
typedef void (*MRT_cbiv)(unsigned, int, const int*);
typedef void (*MRT_cbuiv)(unsigned, int, const unsigned*);
typedef void (*MRT_cbfi)(unsigned, int, float, int);
typedef void (*MRT_df)(unsigned);
typedef void (*MRT_dm)(unsigned char);
typedef void (*MRT_da)(unsigned, int, int);
typedef void (*MRT_de)(unsigned, int, unsigned, const void*);
typedef void (*MRT_dai)(unsigned, int, int, int);
typedef void (*MRT_dei)(unsigned, int, unsigned, const void*, int);
typedef void (*MRT_da_ind)(unsigned, const void*);
typedef void (*MRT_de_ind)(unsigned, unsigned, const void*);
typedef void (*MRT_debv)(unsigned, int, unsigned, const void*, int);
typedef void (*MRT_deibv)(unsigned, int, unsigned, const void*, int, int);
typedef void (*MRT_dre)(unsigned, int, int, int, unsigned, const void*);
typedef void (*MRT_drebv)(unsigned, int, int, int, unsigned, const void*, int);
typedef unsigned (*MRT_cs)(unsigned);
typedef void (*MRT_ss)(unsigned, int, const char* const*, const int*);
typedef void (*MRT_ui_fn)(unsigned);
typedef void (*MRT_giv)(unsigned, unsigned, int*);
typedef void (*MRT_gil)(unsigned, int, int*, char*);
typedef unsigned (*MRT_cp)(void);
typedef void (*MRT_uiui_t)(unsigned, unsigned);
typedef void (*MRT_link)(unsigned);
typedef void (*MRT_gas)(unsigned, int, int*, unsigned*);
typedef void (*MRT_gau)(unsigned, unsigned, int, int*, int*, unsigned*, char*);
typedef int (*MRT_gul)(unsigned, const char*);
typedef void (*MRT_gufv)(unsigned, int, float*);
typedef void (*MRT_guiv)(unsigned, int, int*);
typedef void (*MRT_guuiv)(unsigned, int, unsigned*);
typedef void (*MRT_u1fv)(int, int, const float*);
typedef void (*MRT_u2fv)(int, int, const float*);
typedef void (*MRT_u3fv)(int, int, const float*);
typedef void (*MRT_u4fv)(int, int, const float*);
typedef void (*MRT_um2fv)(int, int, unsigned char, const float*);
typedef void (*MRT_um3fv)(int, int, unsigned char, const float*);
typedef void (*MRT_um4fv)(int, int, unsigned char, const float*);
typedef void (*MRT_rp)(int, int, int, int, unsigned, unsigned, void*);
typedef void (*MRT_bit)(unsigned, unsigned, int, unsigned char, int, unsigned, unsigned);
typedef void (*MRT_gentex)(int, unsigned*);
typedef void (*MRT_bindtex)(unsigned, unsigned);
typedef void (*MRT_ts3)(unsigned, int, unsigned, int, int, int);

static struct {
    MRT_gi geti;
    MRT_gbv getbv;
    MRT_is isen;
    MRT_ui useprog, delsh, delprog;
    MRT_uiui bindfb;
    MRT_genfb genfb;
    MRT_delfb delfb;
    MRT_fbt2 fbt2;
    MRT_fbtl fbtl;
    MRT_fbt fbt;
    MRT_fbr fbr;
    MRT_chkfb chkfb;
    MRT_dbs dbs;
    MRT_clear clear;
    MRT_cbfv cbfv;
    MRT_cbiv cbiv;
    MRT_cbuiv cbuiv;
    MRT_cbfi cbfi;
    MRT_df depthfunc;
    MRT_dm depthmask;
    MRT_da drawarrays;
    MRT_de drawelements;
    MRT_dai da_inst;
    MRT_dei de_inst;
    MRT_da_ind da_ind;
    MRT_de_ind de_ind;
    MRT_debv debv;
    MRT_deibv deibv;
    MRT_dre dre;
    MRT_drebv drebv;
    MRT_cs cshader;
    MRT_ss shadersource;
    MRT_ui compileshader;
    MRT_giv getshaderiv;
    MRT_gil getshaderlog;
    MRT_cp cprogram;
    MRT_uiui attachshader;
    MRT_link linkprogram;
    MRT_giv getprogramiv;
    MRT_gil getprogramlog;
    MRT_gas getattached;
    MRT_gau getactiveuniform;
    MRT_gul getuniformloc;
    MRT_gufv getuniformfv;
    MRT_guiv getuniformiv;
    MRT_guuiv getuniformuiv;
    MRT_u1fv u1fv; MRT_u2fv u2fv; MRT_u3fv u3fv; MRT_u4fv u4fv;
    MRT_u1fv u1iv; MRT_u2fv u2iv; MRT_u3fv u3iv; MRT_u4fv u4iv;
    MRT_u1fv u1uiv; MRT_u2fv u2uiv; MRT_u3fv u3uiv; MRT_u4fv u4uiv;
    MRT_um2fv um2fv; MRT_um3fv um3fv; MRT_um4fv um4fv;
    MRT_rp readpixels;
    MRT_bit bindimg;
    MRT_gentex gentex;
    MRT_bindtex bindtex;
    MRT_ts3 ts3;
    int loaded;
} MR;

static unsigned mrt_dummy_img;
static unsigned mrt_inj_last_tex, mrt_inj_last_prog;
static int mrt_used;
static int mrt_inj_last_lvl = -1, mrt_inj_last_layer = -999, mrt_inj_last_loc = -999;

static void mrt_load(void) {
    if (MR.loaded) return;
    MR.loaded = 1;
#define L(f, n) *(void**)&MR.f = mrt_gp_raw(n)
    L(geti, "glGetIntegerv");
    L(getbv, "glGetBooleanv");
    L(isen, "glIsEnabled");
    L(useprog, "glUseProgram");
    L(delsh, "glDeleteShader");
    L(delprog, "glDeleteProgram");
    L(bindfb, "glBindFramebuffer");
    L(genfb, "glGenFramebuffers");
    L(delfb, "glDeleteFramebuffers");
    L(fbt2, "glFramebufferTexture2D");
    L(fbtl, "glFramebufferTextureLayer");
    L(fbt, "glFramebufferTexture");
    if (!MR.fbt) *(void**)&MR.fbt = mrt_gp_raw("glFramebufferTextureEXT");
    L(fbr, "glFramebufferRenderbuffer");
    L(chkfb, "glCheckFramebufferStatus");
    L(dbs, "glDrawBuffers");
    L(clear, "glClear");
    L(cbfv, "glClearBufferfv");
    L(cbiv, "glClearBufferiv");
    L(cbuiv, "glClearBufferuiv");
    L(cbfi, "glClearBufferfi");
    L(depthfunc, "glDepthFunc");
    L(depthmask, "glDepthMask");
    L(drawarrays, "glDrawArrays");
    L(drawelements, "glDrawElements");
    L(da_inst, "glDrawArraysInstanced");
    L(de_inst, "glDrawElementsInstanced");
    L(da_ind, "glDrawArraysIndirect");
    L(de_ind, "glDrawElementsIndirect");
    L(debv, "glDrawElementsBaseVertex");
    L(deibv, "glDrawElementsInstancedBaseVertex");
    L(dre, "glDrawRangeElements");
    L(drebv, "glDrawRangeElementsBaseVertex");
    L(cshader, "glCreateShader");
    L(shadersource, "glShaderSource");
    L(compileshader, "glCompileShader");
    L(getshaderiv, "glGetShaderiv");
    L(getshaderlog, "glGetShaderInfoLog");
    L(cprogram, "glCreateProgram");
    L(attachshader, "glAttachShader");
    L(linkprogram, "glLinkProgram");
    L(getprogramiv, "glGetProgramiv");
    L(getprogramlog, "glGetProgramInfoLog");
    L(getattached, "glGetAttachedShaders");
    L(getactiveuniform, "glGetActiveUniform");
    L(getuniformloc, "glGetUniformLocation");
    L(getuniformfv, "glGetUniformfv");
    L(getuniformiv, "glGetUniformiv");
    L(getuniformuiv, "glGetUniformuiv");
    L(u1fv, "glUniform1fv"); L(u2fv, "glUniform2fv"); L(u3fv, "glUniform3fv"); L(u4fv, "glUniform4fv");
    L(u1iv, "glUniform1iv"); L(u2iv, "glUniform2iv"); L(u3iv, "glUniform3iv"); L(u4iv, "glUniform4iv");
    L(u1uiv, "glUniform1uiv"); L(u2uiv, "glUniform2uiv"); L(u3uiv, "glUniform3uiv"); L(u4uiv, "glUniform4uiv");
    L(um2fv, "glUniformMatrix2fv"); L(um3fv, "glUniformMatrix3fv"); L(um4fv, "glUniformMatrix4fv");
    L(readpixels, "glReadPixels");
    L(bindimg, "glBindImageTexture");
    L(gentex, "glGenTextures");
    L(bindtex, "glBindTexture");
    L(ts3, "glTexStorage3D");
#undef L
}

static unsigned mrt_current_fb(void) {
    mrt_load();
    int fb = 0;
    if (MR.geti) MR.geti(0x8CA6, &fb);
    return (unsigned)fb;
}

/* ===================== shader output parsing ===================== */

typedef struct {
    size_t st, en;             /* statement span [st, en), en includes ';' */
    size_t lo, lz;             /* location digits */
    int loc;
    size_t name_s, name_e, tail_s, tail_e;
    char type[128];
} mrt_decl;

static int mrt_idch(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static int mrt_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int mrt_kw(const char* s, size_t a, size_t b, const char* w) {
    size_t l = strlen(w);
    return b - a == l && !memcmp(s + a, w, l);
}
static void mrt_skip_comment(const char* s, size_t n, size_t* i) {
    if (*i + 1 < n && s[*i] == '/' && s[*i + 1] == '/') {
        while (*i < n && s[*i] != '\n') (*i)++;
    } else if (*i + 1 < n && s[*i] == '/' && s[*i + 1] == '*') {
        *i += 2;
        while (*i + 1 < n && !(s[*i] == '*' && s[*i + 1] == '/')) (*i)++;
        *i = *i + 1 < n ? *i + 2 : n;
    }
}

static char* mrt_filter_type(const char* s, size_t a, size_t b) {
    static const char* const quals[] = {
        "flat", "smooth", "noperspective", "centroid", "sample", "patch",
        "invariant", "precise", "out", "in"
    };
    char* o = malloc(b - a + 64);
    if (!o) return NULL;
    size_t n = 0; int first = 1;
    for (size_t i = a; i < b; ) {
        while (i < b && mrt_ws(s[i])) i++;
        if (i >= b) break;
        size_t j = i;
        while (j < b && (mrt_idch(s[j]) || s[j] == '[' || s[j] == ']' ||
                         s[j] == '.' || (s[j] >= '0' && s[j] <= '9'))) j++;
        if (j == i) j = i + 1;
        int skip = 0;
        for (unsigned k = 0; k < sizeof quals / sizeof quals[0]; k++) {
            size_t ql = strlen(quals[k]);
            if (j - i == ql && !memcmp(s + i, quals[k], ql)) { skip = 1; break; }
        }
        if (!skip) {
            if (!first) o[n++] = ' ';
            memcpy(o + n, s + i, j - i); n += j - i;
            first = 0;
        }
        i = j;
    }
    o[n] = 0;
    return o;
}

static int mrt_parse_outputs(const char* s, size_t n, mrt_decl* ds, int max,
                             int* maxloc) {
    int nd = 0, ml = 0;
    for (size_t i = 0; i < n; ) {
        if (s[i] == '/' && i + 1 < n && (s[i + 1] == '/' || s[i + 1] == '*')) {
            mrt_skip_comment(s, n, &i); continue;
        }
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i++]; while (i < n && s[i] != q) { if (s[i] == '\\' && i + 1 < n) i += 2; else i++; }
            if (i < n) i++; continue;
        }
        if (!mrt_idch(s[i]) || (i && mrt_idch(s[i - 1]))) { i++; continue; }
        size_t j = i; while (j < n && mrt_idch(s[j])) j++;
        if (!mrt_kw(s, i, j, "layout")) { i = j; continue; }
        size_t p = j;
        while (p < n && mrt_ws(s[p])) p++;
        if (p >= n || s[p] != '(') { i = j; continue; }
        int dep = 0; size_t lp = p, rp = p;
        for (; rp < n; rp++) {
            if (s[rp] == '(') dep++;
            else if (s[rp] == ')' && --dep == 0) { rp++; break; }
        }
        if (dep != 0) break;
        /* parse location = N inside [lp+1,rp-1) */
        int loc = -1; size_t lo = 0, lz = 0;
        for (size_t k = lp + 1; k < rp - 1; ) {
            if (!mrt_idch(s[k])) { k++; continue; }
            size_t e = k; while (e < rp - 1 && mrt_idch(s[e])) e++;
            if (mrt_kw(s, k, e, "location")) {
                size_t z = e; while (z < rp - 1 && mrt_ws(s[z])) z++;
                if (z < rp - 1 && s[z] == '=') {
                    z++; while (z < rp - 1 && mrt_ws(s[z])) z++;
                    size_t a = z; int v = 0;
                    while (z < rp - 1 && s[z] >= '0' && s[z] <= '9') { v = v * 10 + (s[z] - '0'); z++; }
                    if (z > a) { loc = v; lo = a; lz = z; }
                }
            }
            k = e;
        }
        if (loc < 0) { i = j; continue; }
        /* find statement semicolon */
        size_t semi = rp; int brace = 0;
        for (; semi < n; semi++) {
            if (s[semi] == '/' && semi + 1 < n && (s[semi + 1] == '/' || s[semi + 1] == '*')) {
                mrt_skip_comment(s, n, &semi); if (semi < n) semi--; continue;
            }
            if (s[semi] == ';') break;
            if (s[semi] == '{' || s[semi] == '}') { brace = 1; break; }
        }
        if (brace || semi >= n) { i = j; continue; }
        /* locate 'out' token after closing paren */
        size_t out_s = 0, out_e = 0;
        int has_out = 0, bad = 0;
        for (size_t k = rp; k < semi; ) {
            if (!mrt_idch(s[k])) { k++; continue; }
            size_t e = k; while (e < semi && mrt_idch(s[e])) e++;
            if (mrt_kw(s, k, e, "out")) { has_out = 1; out_s = k; out_e = e; }
            if (mrt_kw(s, k, e, "uniform") || mrt_kw(s, k, e, "buffer")) bad = 1;
            k = e;
        }
        if (!has_out || bad) { i = rp; continue; }
        /* parse type and variable name after out */
        size_t first_id_s = 0, first_id_e = 0;
        size_t name_s = 0, name_e = 0;
        int nid = 0, has_comma = 0;
        for (size_t k = out_e; k < semi; ) {
            if (mrt_ws(s[k])) { k++; continue; }
            if (s[k] == ',') { has_comma = 1; break; }
            if (!mrt_idch(s[k])) { k++; continue; }
            size_t e = k; while (e < semi && mrt_idch(s[e])) e++;
            int prec = mrt_kw(s, k, e, "highp") || mrt_kw(s, k, e, "mediump") || mrt_kw(s, k, e, "lowp");
            int qual = mrt_kw(s, k, e, "flat") || mrt_kw(s, k, e, "smooth") ||
                       mrt_kw(s, k, e, "noperspective") || mrt_kw(s, k, e, "centroid") ||
                       mrt_kw(s, k, e, "sample") || mrt_kw(s, k, e, "patch");
            if (!prec && !qual) {
                if (!nid) { first_id_s = k; first_id_e = e; }
                else { name_s = k; name_e = e; }
                nid++;
            }
            k = e;
        }
        if (has_comma || nid < 2 || !name_s) { i = rp; continue; }
        /* type: from first non-space after out to name_s; includes precision */
        size_t ts = out_e; while (ts < name_s && mrt_ws(s[ts])) ts++;
        size_t te = name_s; while (te > ts && mrt_ws(s[te - 1])) te--;
        char* ty = mrt_filter_type(s, ts, te);
        if (!ty) { i = rp; continue; }
        if (nd < max) {
            mrt_decl* d = &ds[nd++];
            d->st = i; d->en = semi + 1;
            d->lo = lo; d->lz = lz; d->loc = loc;
            d->name_s = name_s; d->name_e = name_e;
            d->tail_s = name_e;
            d->tail_e = semi;
            while (d->tail_s < d->tail_e && mrt_ws(s[d->tail_s])) d->tail_s++;
            while (d->tail_e > d->tail_s && mrt_ws(s[d->tail_e - 1])) d->tail_e--;
            snprintf(d->type, sizeof d->type, "%s", ty);
        }
        free(ty);
        if (loc > ml) ml = loc;
        i = semi + 1;
    }
    *maxloc = ml;
    return nd;
}

typedef struct { char* p; size_t n, cap; } mrt_buf;
static void mrt_bput(mrt_buf* b, const char* s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2 + 256;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void mrt_bstr(mrt_buf* b, const char* s) { mrt_bput(b, s, strlen(s)); }

static char* mrt_transform_source(const char* src, size_t n, int group,
                                  mrt_decl* ds, int nd) {
    mrt_buf out = {0};
    size_t pos = 0;
    for (int k = 0; k < nd; k++) {
        mrt_decl* d = &ds[k];
        if (d->st < pos || d->en > n) continue;
        mrt_bput(&out, src + pos, d->st - pos);
        int keep = (group == 0) ? (d->loc >= 0 && d->loc <= 3)
                                : (d->loc >= 4 * group && d->loc < 4 * group + 4);
        if (keep) {
            if (group == 0) {
                mrt_bput(&out, src + d->st, d->en - d->st);
            } else {
                mrt_bput(&out, src + d->st, d->lo - d->st);
                char nb[16]; int nl = snprintf(nb, sizeof nb, "%d", d->loc - 4 * group);
                mrt_bput(&out, nb, (size_t)nl);
                mrt_bput(&out, src + d->lz, d->en - d->lz);
            }
        } else {
            /* demote to a file-scope variable so assignments still compile */
            mrt_bstr(&out, d->type);
            mrt_bput(&out, " ", 1);
            mrt_bput(&out, src + d->name_s, d->name_e - d->name_s);
            if (d->tail_e > d->tail_s) mrt_bput(&out, src + d->tail_s, d->tail_e - d->tail_s);
            mrt_bput(&out, ";", 1);
        }
        pos = d->en;
    }
    if (pos < n) mrt_bput(&out, src + pos, n - pos);
    if (!out.p) { out.p = strdup(""); }
    return out.p;
}

typedef struct {
    int has_extra, max_loc, nouts;
    int locs[32];
    int inject_img, inj_loc;
    char* full;
} mrt_shader;
static mrt_shader* mrt_shs;
static unsigned mrt_sh_cap;

static mrt_shader* mrt_sh_at(unsigned sh, int create) {
    if (sh == 0 || sh >= (1u << 20)) return NULL;
    if (sh >= mrt_sh_cap) {
        if (!create) return NULL;
        unsigned nc = mrt_sh_cap ? mrt_sh_cap : 64;
        while (nc <= sh) nc *= 2;
        mrt_shader* np = realloc(mrt_shs, (size_t)nc * sizeof *np);
        if (!np) return NULL;
        memset(np + mrt_sh_cap, 0, (size_t)(nc - mrt_sh_cap) * sizeof *np);
        mrt_shs = np; mrt_sh_cap = nc;
    }
    return &mrt_shs[sh];
}

static void mrt_shader_reset(unsigned sh) {
    mrt_shader* si = mrt_sh_at(sh, 0);
    if (!si) return;
    free(si->full);
    memset(si, 0, sizeof *si);
}

static int mrt_src_has_word(const char* b, size_t n, const char* w) {
    size_t wl = strlen(w);
    for (size_t i = 0; i + wl <= n; i++) {
        if (memcmp(b + i, w, wl)) continue;
        if (i && mrt_idch(b[i - 1])) continue;
        if (i + wl < n && mrt_idch(b[i + wl])) continue;
        return 1;
    }
    return 0;
}

static int mrt_shader_prepare_source(unsigned sh, const char* src, char** out) {
    mrt_shader_reset(sh);
    mrt_load();
    if (!src || !MR.getshaderiv) return 0;
    int ty = 0;
    MR.getshaderiv(sh, 0x8B4F, &ty);                /* GL_SHADER_TYPE */
    if (ty != 0x8B30) return 0;                    /* GL_FRAGMENT_SHADER */
    size_t n = strlen(src);
    mrt_decl ds[32];
    int maxloc = 0;
    int nd = mrt_parse_outputs(src, n, ds, 32, &maxloc);
    if (!nd) return 0;
    mrt_shader* si = mrt_sh_at(sh, 1);
    if (!si) return 0;
    int extra = 0, nextra = 0, extra_idx = -1;
    for (int i = 0; i < nd && si->nouts < 32; i++) {
        int loc = ds[i].loc;
        int dup = 0;
        for (int k = 0; k < si->nouts; k++) if (si->locs[k] == loc) dup = 1;
        if (!dup) si->locs[si->nouts++] = loc;
        if (loc > 3) { extra = 1; nextra++; extra_idx = i; }
    }
    if (!extra) { memset(si, 0, sizeof *si); return 0; }
    si->has_extra = 1;
    si->max_loc = maxloc;
    si->full = strdup(src);

    /* Fast path for the common surface-shader case (one vec4 extra output):
     * write it with imageStore into a layered RGBA16F attachment from inside
     * the main shader.  This avoids compiling a second linked program (and a
     * duplicate vertex shader link) for every material in the scene. */
    int inject = 0;
    if (nextra == 1 && extra_idx >= 0) {
        int loc = ds[extra_idx].loc;
        int nslots = gl_count_image_slots(src, n);
        const char* t = ds[extra_idx].type;
        int is_vec4 = strstr(t, "vec4") && !strstr(t, "ivec4") && !strstr(t, "uvec4") && !strstr(t, "dvec4");
        if (loc >= 4 && loc < 8 && is_vec4 && nslots >= 0 && nslots <= 7 &&
            !mrt_src_has_word(src, n, "xs_mrt_img") &&
            !mrt_src_has_word(src, n, "xs_mrt_layer") &&
            !mrt_src_has_word(src, n, "xcc_"))
            inject = 1;
    }
    char* main_src = mrt_transform_source(src, n, 0, ds, nd);
    if (inject) {
        size_t ml = strlen(main_src);
        for (size_t i = 0; i + 4 <= ml; i++) {
            if (!memcmp(main_src + i, "main", 4) &&
                (i == 0 || !mrt_idch(main_src[i - 1])) &&
                (i + 4 == ml || !mrt_idch(main_src[i + 4])))
                memcpy(main_src + i, "xcc_", 4);
        }
        char name[96]; size_t nl = ds[extra_idx].name_e - ds[extra_idx].name_s;
        if (nl >= sizeof name) nl = sizeof name - 1;
        memcpy(name, src + ds[extra_idx].name_s, nl); name[nl] = 0;
        char tail[512];
        int tl = snprintf(tail, sizeof tail,
            "\nlayout(binding = 20, rgba16f) uniform writeonly image2DArray xs_mrt_img;\n"
            "uniform int xs_mrt_layer;\n"
            "void main(){xcc_();imageStore(xs_mrt_img, ivec3(ivec2(gl_FragCoord.xy), xs_mrt_layer), %s);}\n",
            name);
        char* ns = realloc(main_src, ml + (size_t)tl + 2);
        if (ns) {
            memcpy(ns + ml, tail, (size_t)tl + 1);
            main_src = ns;
        }
        si->inject_img = 1;
        si->inj_loc = ds[extra_idx].loc;
    }
    *out = main_src;
    return 1;
}

/* ===================== program variants / uniforms ===================== */

typedef struct {
    char name[80];
    unsigned type;
    int loc_orig, loc_var;
} mrt_uni;

typedef struct {
    int present, group, mask;
    unsigned prog;
    mrt_uni* uni;
    int nuni, capuni;
} mrt_variant;

typedef struct {
    int ngroups;
    int inject, inj_loc, inj_layer_loc;
    unsigned orig;
    mrt_variant var[8];
} mrt_prog;
static mrt_prog* mrt_progs;
static unsigned mrt_prog_cap;

static mrt_prog* mrt_prog_at(unsigned id, int create) {
    if (id == 0 || id >= (1u << 20)) return NULL;
    if (id >= mrt_prog_cap) {
        if (!create) return NULL;
        unsigned nc = mrt_prog_cap ? mrt_prog_cap : 64;
        while (nc <= id) nc *= 2;
        mrt_prog* np = realloc(mrt_progs, (size_t)nc * sizeof *np);
        if (!np) return NULL;
        memset(np + mrt_prog_cap, 0, (size_t)(nc - mrt_prog_cap) * sizeof *np);
        mrt_progs = np; mrt_prog_cap = nc;
    }
    return &mrt_progs[id];
}

static void mrt_sync_images(unsigned orig, unsigned vprog) {
    img_prog* A = img_prog_at(orig, 0);
    img_prog* B = img_prog_at(vprog, 0);
    if (!A || !B) return;
    for (int j = 0; j < B->n; j++) {
        img_uni* b = &B->u[j];
        for (int i = 0; i < A->n; i++) {
            img_uni* a = &A->u[i];
            if (a->kind == b->kind && !strcmp(a->base, b->base) && a->size == b->size) {
                for (int k = 0; k < b->size && k < 32; k++)
                    b->logical[k] = a->logical[k];
                break;
            }
        }
    }
}

static int mrt_uni_comps(unsigned t, int* kind, int* mat) {
    /* kind: 0 float, 1 int/bool, 2 uint, 3 matrix */
    *kind = 0; *mat = 0;
    switch (t) {
    case 0x1406: *kind = 0; return 1;
    case 0x8B50: *kind = 0; return 2;
    case 0x8B51: *kind = 0; return 3;
    case 0x8B52: *kind = 0; return 4;
    case 0x1404: case 0x8B56: *kind = 1; return 1;
    case 0x8B53: case 0x8B57: *kind = 1; return 2;
    case 0x8B54: case 0x8B58: *kind = 1; return 3;
    case 0x8B55: case 0x8B59: *kind = 1; return 4;
    case 0x1405: *kind = 2; return 1;
    case 0x8DC6: *kind = 2; return 2;
    case 0x8DC7: *kind = 2; return 3;
    case 0x8DC8: *kind = 2; return 4;
    case 0x8B5A: *kind = 3; *mat = 2; return 4;
    case 0x8B5B: *kind = 3; *mat = 3; return 9;
    case 0x8B5C: *kind = 3; *mat = 4; return 16;
    default: return 0;
    }
}

static int mrt_uni_add(mrt_variant* v, const char* name, unsigned type,
                       int loc_orig, int loc_var) {
    if (v->nuni >= v->capuni) {
        int nc = v->capuni ? v->capuni * 2 : 8;
        mrt_uni* nu = realloc(v->uni, (size_t)nc * sizeof *nu);
        if (!nu) return 0;
        v->uni = nu; v->capuni = nc;
    }
    mrt_uni* u = &v->uni[v->nuni++];
    memset(u, 0, sizeof *u);
    snprintf(u->name, sizeof u->name, "%s", name);
    u->type = type; u->loc_orig = loc_orig; u->loc_var = loc_var;
    return 1;
}

static void mrt_build_uniforms(unsigned orig, mrt_variant* v) {
    if (!MR.getprogramiv || !MR.getactiveuniform) return;
    int n = 0;
    MR.getprogramiv(v->prog, 0x8B86 /*ACTIVE_UNIFORMS*/, &n);
    for (int i = 0; i < n; i++) {
        char name[256]; int len = 0, size = 0; unsigned type = 0;
        name[0] = 0;
        MR.getactiveuniform(v->prog, (unsigned)i, (int)sizeof name, &len, &size, &type, name);
        int kind = 0, mat = 0;
        if (!mrt_uni_comps(type, &kind, &mat)) continue;
        if (size <= 0) continue;
        if (size > 128) size = 128;
        char base[240];
        snprintf(base, sizeof base, "%s", name);
        char* br = strchr(base, '[');
        if (br) *br = 0;
        for (int e = 0; e < size; e++) {
            char nm[264];
            if (size == 1) snprintf(nm, sizeof nm, "%s", base);
            else snprintf(nm, sizeof nm, "%s[%d]", base, e);
            int lv = MR.getuniformloc ? MR.getuniformloc(v->prog, nm) : -1;
            int lo = MR.getuniformloc ? MR.getuniformloc(orig, nm) : -1;
            if (lv >= 0 && lo >= 0) mrt_uni_add(v, nm, type, lo, lv);
        }
    }
}

/* real sync, separated so the placeholder above stays simple to replace */
static void mrt_sync_uniforms2(unsigned orig, const mrt_variant* v) {
    if (!v->nuni) return;
    for (int i = 0; i < v->nuni; i++) {
        const mrt_uni* u = &v->uni[i];
        int kind = 0, mat = 0, comps = mrt_uni_comps(u->type, &kind, &mat);
        if (!comps) continue;
        if (kind == 0 || kind == 3) {
            float buf[16];
            memset(buf, 0, sizeof buf);
            MR.getuniformfv(orig, u->loc_orig, buf);
            if (kind == 3) {
                if (mat == 2) MR.um2fv(u->loc_var, 1, 0, buf);
                else if (mat == 3) MR.um3fv(u->loc_var, 1, 0, buf);
                else if (mat == 4) MR.um4fv(u->loc_var, 1, 0, buf);
            } else {
                if (comps == 1) MR.u1fv(u->loc_var, 1, buf);
                else if (comps == 2) MR.u2fv(u->loc_var, 1, buf);
                else if (comps == 3) MR.u3fv(u->loc_var, 1, buf);
                else if (comps == 4) MR.u4fv(u->loc_var, 1, buf);
            }
        } else if (kind == 1) {
            int buf[4] = {0,0,0,0};
            MR.getuniformiv(orig, u->loc_orig, buf);
            if (comps == 1) MR.u1iv(u->loc_var, 1, buf);
            else if (comps == 2) MR.u2iv(u->loc_var, 1, buf);
            else if (comps == 3) MR.u3iv(u->loc_var, 1, buf);
            else if (comps == 4) MR.u4iv(u->loc_var, 1, buf);
        } else if (kind == 2) {
            unsigned buf[4] = {0,0,0,0};
            if (MR.getuniformuiv) MR.getuniformuiv(orig, u->loc_orig, buf);
            if (comps == 1) MR.u1uiv(u->loc_var, 1, buf);
            else if (comps == 2) MR.u2uiv(u->loc_var, 1, buf);
            else if (comps == 3) MR.u3uiv(u->loc_var, 1, buf);
            else if (comps == 4) MR.u4uiv(u->loc_var, 1, buf);
        }
    }
}

static void mrt_delete_variant(mrt_variant* v) {
    if (v->prog && MR.delprog) MR.delprog(v->prog);
    free(v->uni);
    memset(v, 0, sizeof *v);
}

static void mrt_program_deleted(unsigned prog) {
    mrt_load();
    mrt_prog* p = mrt_prog_at(prog, 0);
    if (!p) return;
    for (int g = 0; g < 8; g++) if (p->var[g].present) mrt_delete_variant(&p->var[g]);
    memset(p, 0, sizeof *p);
}

static int mrt_compile_variant_shader(const char* src, char* log, int logcap) {
    unsigned sh = MR.cshader ? MR.cshader(0x8B30) : 0;
    if (!sh) return 0;
    const char* s = src;
    MR.shadersource(sh, 1, &s, NULL);
    MR.compileshader(sh);
    int ok = 0;
    MR.getshaderiv(sh, 0x8B81, &ok);
    if (!ok) {
        if (log && logcap > 0) {
            log[0] = 0;
            MR.getshaderlog(sh, logcap, NULL, log);
        }
        if (MR.delsh) MR.delsh(sh);
        return 0;
    }
    return (int)sh;
}

static void mrt_link_program(unsigned prog) {
    mrt_load();
    if (!MR.getprogramiv) return;
    /* clear any previous relink variants */
    mrt_program_deleted(prog);
    int linked = 0;
    MR.getprogramiv(prog, 0x8B82, &linked);
    if (!linked) return;

    unsigned shs[32]; int nsh = 0;
    if (!MR.getattached) return;
    MR.getattached(prog, 32, &nsh, shs);
    if (nsh <= 0) return;
    unsigned fsh = 0; mrt_shader* si = NULL;
    for (int i = 0; i < nsh; i++) {
        int ty = 0;
        MR.getshaderiv(shs[i], 0x8B4F, &ty);
        if (ty == 0x8B30) {
            mrt_shader* s = mrt_sh_at(shs[i], 0);
            if (s && s->has_extra && s->full) { fsh = shs[i]; si = s; break; }
        }
    }
    if (!si) return;

    mrt_prog* pe = mrt_prog_at(prog, 1);
    if (!pe) return;
    pe->orig = prog;
    if (si->inject_img) {
        pe->inject = 1;
        pe->inj_loc = si->inj_loc;
        pe->inj_layer_loc = MR.getuniformloc ? MR.getuniformloc(prog, "xs_mrt_layer") : -1;
        mrt_used = 1;
        return;
    }

    size_t n = strlen(si->full);
    mrt_decl ds[32];
    int maxloc = 0;
    int nd = mrt_parse_outputs(si->full, n, ds, 32, &maxloc);
    int gmax = maxloc / 4;
    if (gmax > 7) gmax = 7;
    for (int g = 1; g <= gmax; g++) {
        int mask = 0;
        for (int i = 0; i < nd; i++)
            if (ds[i].loc >= 4 * g && ds[i].loc < 4 * g + 4)
                mask |= 1 << (ds[i].loc - 4 * g);
        if (!mask) continue;
        char* gsrc = mrt_transform_source(si->full, n, g, ds, nd);
        if (!gsrc) continue;
        char log[2048]; log[0] = 0;
        int vfrag = mrt_compile_variant_shader(gsrc, log, sizeof log);
        free(gsrc);
        if (!vfrag) {
            fprintf(stderr, "[mrt] prog=%u group=%d variant fragment compile failed: %.400s\n", prog, g, log);
            continue;
        }
        unsigned vprog = MR.cprogram ? MR.cprogram() : 0;
        if (!vprog) { if (MR.delsh) MR.delsh((unsigned)vfrag); continue; }
        for (int i = 0; i < nsh; i++) {
            int ty = 0;
            MR.getshaderiv(shs[i], 0x8B4F, &ty);
            if (ty == 0x8B30) continue;          /* only one fragment stage */
            if (MR.attachshader) MR.attachshader(vprog, shs[i]);
        }
        if (MR.attachshader) MR.attachshader(vprog, (unsigned)vfrag);
        MR.linkprogram(vprog);
        int vok = 0;
        MR.getprogramiv(vprog, 0x8B82, &vok);
        if (!vok) {
            char plog[2048]; plog[0] = 0;
            if (MR.getprogramlog) MR.getprogramlog(vprog, (int)sizeof plog, NULL, plog);
            fprintf(stderr, "[mrt] prog=%u group=%d variant link failed: %.400s\n", prog, g, plog);
            if (MR.delprog) MR.delprog(vprog);
            if (MR.delsh) MR.delsh((unsigned)vfrag);
            continue;
        }
        if (MR.delsh) MR.delsh((unsigned)vfrag); /* program retains shader ref */
        img_program_linked(vprog);
        /* Bind vertex SSBO sampler uniforms for the variant program. */
        int oldprog = 0;
        MR.geti(0x8B8D, &oldprog);
        MR.useprog(vprog);
        glx_cur_prog = vprog;
        xs_bind_uniforms(vprog);
        MR.useprog((unsigned)oldprog);
        glx_cur_prog = (unsigned)oldprog;
        xs_bind_uniforms((unsigned)oldprog);
        mrt_variant* v = &pe->var[g];
        v->present = 1;
        v->group = g;
        v->mask = mask;
        v->prog = vprog;
        mrt_build_uniforms(prog, v);
        pe->ngroups++;
        mrt_used = 1;
    }
}

/* ===================== FBO attachment shadow ===================== */

#define MRT_MAX_ATT 19
#define MRT_MAX_DB  16

typedef struct {
    unsigned char kind;    /* 0 none, 1 texture, 2 renderbuffer */
    unsigned char mode;    /* 1 = 2D target, 2 = explicit layer, 3 = whole texture */
    unsigned name;         /* texture or renderbuffer name */
    unsigned target;       /* texture target for mode 1 */
    int level, layer;
} mrt_att;

typedef struct {
    int used;
    unsigned id;
    mrt_att att[MRT_MAX_ATT];
    unsigned db[MRT_MAX_DB];
    int ndb;
} mrt_fbo;

static mrt_fbo* mrt_fbs;
static unsigned mrt_fb_cap;

static mrt_fbo* mrt_fb_at(unsigned id, int create) {
    if (id >= (1u << 20)) return NULL;
    if (id >= mrt_fb_cap) {
        if (!create) return NULL;
        unsigned nc = mrt_fb_cap ? mrt_fb_cap : 64;
        while (nc <= id) nc *= 2;
        mrt_fbo* np = realloc(mrt_fbs, (size_t)nc * sizeof *np);
        if (!np) return NULL;
        memset(np + mrt_fb_cap, 0, (size_t)(nc - mrt_fb_cap) * sizeof *np);
        mrt_fbs = np; mrt_fb_cap = nc;
    }
    mrt_fbo* f = &mrt_fbs[id];
    if (!f->used && create) {
        memset(f, 0, sizeof *f);
        f->used = 1; f->id = id;
        f->db[0] = 0x8CE0; f->ndb = 1;
    }
    return f->used ? f : NULL;
}

static int mrt_att_idx(unsigned att) {
    if (att >= 0x8CE0 && att <= 0x8CEF) return (int)(att - 0x8CE0);
    if (att == 0x8D00) return 16;
    if (att == 0x8D20) return 17;
    if (att == 0x821A) return 18;
    return -1;
}
static unsigned mrt_idx_att(int ai) {
    if (ai >= 0 && ai <= 15) return 0x8CE0u + (unsigned)ai;
    if (ai == 16) return 0x8D00;
    if (ai == 17) return 0x8D20;
    return 0x821A;
}
static int mrt_att_shadow(unsigned att) {
    int ai = mrt_att_idx(att);
    return ai >= 4 && ai <= 15;
}
/* Build the draw-buffer list forwarded to the real driver: output slots
 * mapped to shadowed color attachments >= 4 become GL_NONE; entries are
 * capped to the driver's real draw-buffer limit. */
static int mrt_filter_draw_buffers(const unsigned* in, int n, unsigned* out, int max) {
    int k = 0;
    if (!out || max <= 0) return 0;
    if (n > 16) n = 16;
    for (int i = 0; i < n && k < max; i++) {
        unsigned m = in ? in[i] : 0x8CDF;
        int ai = mrt_att_idx(m);
        if (ai >= 4 && ai <= 15) m = 0x8CDF;
        out[k++] = m;
    }
    return k;
}
static unsigned mrt_target_fb(unsigned target) {
    int fb = 0;
    if (!MR.geti) return 0;
    if (target == 0x8CA8) MR.geti(0x8CAA, &fb);      /* READ_FRAMEBUFFER binding */
    else MR.geti(0x8CA6, &fb);                       /* DRAW_FRAMEBUFFER binding */
    return (unsigned)fb;
}

static void mrt_fbo_attach_tex_fb(unsigned fb, unsigned att, int mode,
                                  unsigned tex_target, unsigned tex, int level, int layer) {
    mrt_load();
    mrt_fbo* f = mrt_fb_at(fb, 1);
    if (!f) return;
    int ai = mrt_att_idx(att);
    if (ai < 0) return;
    if (!tex) { memset(&f->att[ai], 0, sizeof f->att[ai]); return; }
    mrt_att* a = &f->att[ai];
    a->kind = 1; a->mode = (unsigned char)mode; a->name = tex;
    a->target = tex_target; a->level = level; a->layer = layer;
}
static void mrt_fbo_attach_tex(unsigned target, unsigned att, int mode,
                               unsigned tex_target, unsigned tex, int level, int layer) {
    mrt_fbo_attach_tex_fb(mrt_target_fb(target), att, mode, tex_target, tex, level, layer);
}
static void mrt_fbo_attach_rbo_fb(unsigned fb, unsigned att, unsigned rb) {
    mrt_load();
    mrt_fbo* f = mrt_fb_at(fb, 1);
    if (!f) return;
    int ai = mrt_att_idx(att);
    if (ai < 0) return;
    if (!rb) { memset(&f->att[ai], 0, sizeof f->att[ai]); return; }
    mrt_att* a = &f->att[ai];
    memset(a, 0, sizeof *a);
    a->kind = 2; a->name = rb;
}
static void mrt_fbo_attach_rbo(unsigned target, unsigned att, unsigned rbt, unsigned rb) {
    (void)rbt;
    mrt_fbo_attach_rbo_fb(mrt_target_fb(target), att, rb);
}
static void mrt_fbo_set_drawbuffers(unsigned fb, int n, const unsigned* b) {
    mrt_load();
    mrt_fbo* f = mrt_fb_at(fb, 1);
    if (!f) return;
    if (n < 0) n = 0;
    if (n > MRT_MAX_DB) n = MRT_MAX_DB;
    for (int i = 0; i < n; i++) f->db[i] = b ? b[i] : 0x8CDF;
    f->ndb = n;
}
static void mrt_fbo_delete(int n, const unsigned* ids) {
    if (!ids) return;
    for (int i = 0; i < n; i++) {
        mrt_fbo* f = mrt_fb_at(ids[i], 0);
        if (f) memset(f, 0, sizeof *f);
    }
}
static int mrt_fbo_query_att(unsigned fb, unsigned att, unsigned pname, int* v) {
    int ai = mrt_att_idx(att);
    if (ai < 0 || ai < 4) return 0;                    /* color >=4 handled here */
    mrt_fbo* f = mrt_fb_at(fb, 0);
    if (!f) return 0;
    mrt_att* a = &f->att[ai];
    switch (pname) {
    case 0x8CD0: *v = a->kind == 1 ? 0x1702 : a->kind == 2 ? 0x1701 : 0; return 1;
    case 0x8CD1: *v = (int)a->name; return 1;
    case 0x8CD2: *v = a->level; return 1;
    case 0x8CD4: *v = a->layer; return 1;
    case 0x8CD3: *v = 0; return 1;
    default: return 0;
    }
}

/* ===================== temporary FBO / extra draw ===================== */

static unsigned mrt_tmp_fbo;
static mrt_att mrt_tmp_att[MRT_MAX_ATT];
static void mrt_texture_deleted(unsigned tex) {
    if (tex && tex == mrt_inj_last_tex) { mrt_inj_last_tex = 0; mrt_inj_last_lvl = -1; }
    if (!tex) return;
    if (mrt_fbs) for (unsigned id = 0; id < mrt_fb_cap; id++) {
        mrt_fbo* f = &mrt_fbs[id];
        if (!f->used) continue;
        for (int ai = 0; ai < MRT_MAX_ATT; ai++)
            if (f->att[ai].kind == 1 && f->att[ai].name == tex)
                memset(&f->att[ai], 0, sizeof f->att[ai]);
    }
}

static void mrt_tmp_attach(int ai, const mrt_att* want) {
    if (ai < 0 || ai >= MRT_MAX_ATT) return;
    mrt_att w;
    if (want && want->kind) w = *want; else memset(&w, 0, sizeof w);
    if (!memcmp(&mrt_tmp_att[ai], &w, sizeof w)) return;
    unsigned att = mrt_idx_att(ai);
    mrt_att* old = &mrt_tmp_att[ai];
    if (old->kind) {
        if (old->kind == 2) {
            if (MR.fbr) MR.fbr(0x8D40, att, 0x8D41, 0);
        } else {
            if (MR.fbt2) MR.fbt2(0x8D40, att, 0x0DE1, 0, 0);
        }
        memset(old, 0, sizeof *old);
    }
    if (w.kind == 1) {
        if (w.mode == 2) {
            if (MR.fbtl) MR.fbtl(0x8D40, att, w.name, w.level, w.layer);
        } else if (w.mode == 3) {
            if (MR.fbt) MR.fbt(0x8D40, att, w.name, w.level);
            else if (MR.fbt2) MR.fbt2(0x8D40, att, w.target ? w.target : 0x0DE1, w.name, w.level);
        } else {
            if (MR.fbt2) MR.fbt2(0x8D40, att, w.target ? w.target : 0x0DE1, w.name, w.level);
        }
    } else if (w.kind == 2) {
        if (MR.fbr) MR.fbr(0x8D40, att, 0x8D41, w.name);
    }
    *old = w;
}

static void mrt_exec_draw(const mrt_draw_call* d) {
    switch (d->kind) {
    case 0:
        if (MR.drawarrays) MR.drawarrays(d->mode, d->first, d->count);
        break;
    case 1:
        if (MR.drawelements) MR.drawelements(d->mode, d->count, d->type, d->ptr);
        break;
    case 2:
        if (MR.da_inst) MR.da_inst(d->mode, d->first, d->count, d->inst);
        break;
    case 3:
        if (MR.de_inst) MR.de_inst(d->mode, d->count, d->type, d->ptr, d->inst);
        break;
    case 4:
        if (MR.debv) MR.debv(d->mode, d->count, d->type, d->ptr, d->bv);
        break;
    case 5:
        if (MR.deibv) MR.deibv(d->mode, d->count, d->type, d->ptr, d->inst, d->bv);
        break;
    case 6:
        if (MR.da_ind) MR.da_ind(d->mode, d->ptr);
        break;
    case 7:
        if (MR.de_ind) MR.de_ind(d->mode, d->type, d->ptr);
        break;
    }
}

static int mrt_has_extra_targets(const mrt_fbo* f, int mask, int base) {
    for (int j = 0; j < 4; j++) {
        if (!(mask & (1 << j))) continue;
        int loc = base + j;
        if (loc >= f->ndb) continue;
        unsigned db = f->db[loc];
        int ai = mrt_att_idx(db);
        if (ai < 0) continue;
        if (f->att[ai].kind) return 1;
    }
    return 0;
}

static void mrt_extra_draw_inner(const mrt_draw_call* dc) {
    if (!mrt_used) return;
    mrt_load();
    if (!G_mali || !MR.geti || !MR.useprog || !MR.bindfb) return;
    int prog = (int)glx_cur_prog;
    if (prog <= 0) return;
    mrt_prog* pe = mrt_prog_at((unsigned)prog, 0);
    if (!pe || pe->ngroups <= 0) return;
    int drawfb = 0;
    MR.geti(0x8CA6, &drawfb);
    mrt_fbo* fb = mrt_fb_at((unsigned)drawfb, 0);
    if (!fb) return;
    int any = 0;
    for (int g = 1; g < 8; g++) {
        mrt_variant* v = &pe->var[g];
        if (v->present && mrt_has_extra_targets(fb, v->mask, 4 * g)) { any = 1; break; }
    }
    if (!any) return;

    int saved_draw = 0, saved_read = 0;
    MR.geti(0x8CA6, &saved_draw);
    MR.geti(0x8CAA, &saved_read);
    int depth_test = MR.isen ? MR.isen(0x0B71) : 0;
    unsigned char depth_mask = 1;
    if (MR.getbv) MR.getbv(0x0B72, &depth_mask);
    int depth_func = 0x0201;
    MR.geti(0x0B74, &depth_func);

    if (!mrt_tmp_fbo && MR.genfb) MR.genfb(1, &mrt_tmp_fbo);
    if (!mrt_tmp_fbo) return;
    MR.bindfb(0x8D40, mrt_tmp_fbo);

    int depth_changed = 0;
    if (depth_test && depth_mask) {
        if (MR.depthfunc) MR.depthfunc(0x0202);        /* GL_EQUAL */
        if (MR.depthmask) MR.depthmask(0);
        depth_changed = 1;
    }

    for (int g = 1; g < 8; g++) {
        mrt_variant* v = &pe->var[g];
        if (!v->present || !mrt_has_extra_targets(fb, v->mask, 4 * g)) continue;
        int base = 4 * g;
        const mrt_att* targets[4] = {0,0,0,0};
        unsigned bufs[4] = {0x8CDF,0x8CDF,0x8CDF,0x8CDF};
        int kmax = 0;
        for (int j = 0; j < 4; j++) {
            if (!(v->mask & (1 << j))) continue;
            int loc = base + j;
            if (loc >= fb->ndb) continue;
            int ai = mrt_att_idx(fb->db[loc]);
            if (ai < 0 || !fb->att[ai].kind) continue;
            targets[j] = &fb->att[ai];
            bufs[j] = 0x8CE0u + (unsigned)j;
            if (j + 1 > kmax) kmax = j + 1;
        }
        if (!kmax) continue;
        for (int j = 0; j < 4; j++) mrt_tmp_attach(j, targets[j]);
        for (int ai = 16; ai <= 18; ai++)
            mrt_tmp_attach(ai, fb->att[ai].kind ? &fb->att[ai] : NULL);
        if (MR.dbs) MR.dbs(kmax, bufs);
        MR.useprog(v->prog);
        glx_cur_prog = v->prog;
        mrt_sync_images((unsigned)prog, v->prog);
        mrt_sync_uniforms2((unsigned)prog, v);
        img_prepare_draw();
        xs_apply_bases((unsigned)v->prog);
        mrt_exec_draw(dc);
    }

    if (depth_changed) {
        if (MR.depthfunc) MR.depthfunc((unsigned)depth_func);
        if (MR.depthmask) MR.depthmask(depth_mask);
    }
    MR.useprog((unsigned)prog);
    glx_cur_prog = (unsigned)prog;
    /* restore draw and read FBO bindings */
    MR.bindfb(0x8CA9, (unsigned)saved_draw);
    MR.bindfb(0x8CA8, (unsigned)saved_read);
}

static void mrt_extra_draw(const mrt_draw_call* dc) {
    mrt_extra_draw_inner(dc);
}

/* ===================== extra clears ===================== */

static void mrt_clear_extra_color(int type, const void* val) {
    /* type 0 = float, 1 = int, 2 = uint */
    if (!mrt_used) return;
    mrt_load();
    if (!MR.geti) return;
    int drawfb = 0;
    MR.geti(0x8CA6, &drawfb);
    mrt_fbo* fb = mrt_fb_at((unsigned)drawfb, 0);
    if (!fb) return;
    int saved_draw = drawfb, saved_read = 0;
    MR.geti(0x8CAA, &saved_read);
    if (!mrt_tmp_fbo && MR.genfb) MR.genfb(1, &mrt_tmp_fbo);
    if (!mrt_tmp_fbo) return;
    MR.bindfb(0x8D40, mrt_tmp_fbo);
    for (int ai = 0; ai < 4; ai++) mrt_tmp_attach(ai, NULL);
    for (int ai = 16; ai <= 18; ai++) mrt_tmp_attach(ai, NULL);
    /* find the first extra target and clear it (normally called per drawbuffer) */
    int done = 0;
    for (int loc = 4; loc < fb->ndb && !done; loc++) {
        int ai = mrt_att_idx(fb->db[loc]);
        if (ai < 4 || !fb->att[ai].kind) continue;
        const mrt_att* a = &fb->att[ai];
        mrt_tmp_attach(0, a);
        unsigned b0 = 0x8CE0;
        if (MR.dbs) MR.dbs(1, &b0);
        if (type == 0 && MR.cbfv) MR.cbfv(0x1800, 0, (const float*)val);
        else if (type == 1 && MR.cbiv) MR.cbiv(0x1800, 0, (const int*)val);
        else if (type == 2 && MR.cbuiv) MR.cbuiv(0x1800, 0, (const unsigned*)val);
        done = 1;
    }
    MR.bindfb(0x8CA9, (unsigned)saved_draw);
    MR.bindfb(0x8CA8, (unsigned)saved_read);
}

static int mrt_clear_buffer_color(unsigned buffer, int drawbuffer, unsigned target_fb,
                                  int type, const void* val) {
    if (!mrt_used) return 0;
    mrt_load();
    if (buffer != 0x1800) return 0;                /* only GL_COLOR */
    mrt_fbo* fb = mrt_fb_at(target_fb, 0);
    if (!fb || drawbuffer < 0 || drawbuffer >= fb->ndb) return 0;
    int ai = mrt_att_idx(fb->db[drawbuffer]);
    if (ai < 4 || !fb->att[ai].kind) return 0;
    if (!mrt_tmp_fbo && MR.genfb) MR.genfb(1, &mrt_tmp_fbo);
    if (!mrt_tmp_fbo) return 1;
    int saved_draw = 0, saved_read = 0;
    MR.geti(0x8CA6, &saved_draw);
    MR.geti(0x8CAA, &saved_read);
    MR.bindfb(0x8D40, mrt_tmp_fbo);
    for (int i = 0; i < 4; i++) mrt_tmp_attach(i, NULL);
    for (int i = 16; i <= 18; i++) mrt_tmp_attach(i, NULL);
    mrt_tmp_attach(0, &fb->att[ai]);
    unsigned b0 = 0x8CE0;
    if (MR.dbs) MR.dbs(1, &b0);
    if (type == 0 && MR.cbfv) MR.cbfv(buffer, 0, (const float*)val);
    else if (type == 1 && MR.cbiv) MR.cbiv(buffer, 0, (const int*)val);
    else if (type == 2 && MR.cbuiv) MR.cbuiv(buffer, 0, (const unsigned*)val);
    MR.bindfb(0x8CA9, (unsigned)saved_draw);
    MR.bindfb(0x8CA8, (unsigned)saved_read);
    return 1;
}

/* clear hook entry points invoked from glx_shim wrapped GL clears */
static void mrt_gl_clear_hook_impl(unsigned mask, void (*real_clear)(unsigned)) {
    if (real_clear) real_clear(mask);
    if (!mrt_used) return;
    mrt_load();
    if (!(mask & 0x00004000)) return;              /* GL_COLOR_BUFFER_BIT */
    int drawfb = 0;
    if (MR.geti) MR.geti(0x8CA6, &drawfb);
    mrt_fbo* fb = mrt_fb_at((unsigned)drawfb, 0);
    if (!fb) return;
    int any = 0;
    for (int loc = 4; loc < fb->ndb; loc++) {
        int ai = mrt_att_idx(fb->db[loc]);
        if (ai >= 4 && fb->att[ai].kind) { any = 1; break; }
    }
    if (!any) return;
    if (!mrt_tmp_fbo && MR.genfb) MR.genfb(1, &mrt_tmp_fbo);
    if (!mrt_tmp_fbo) return;
    int saved_draw = drawfb, saved_read = 0;
    MR.geti(0x8CAA, &saved_read);
    MR.bindfb(0x8D40, mrt_tmp_fbo);
    for (int i = 0; i < 4; i++) mrt_tmp_attach(i, NULL);
    for (int i = 16; i <= 18; i++) mrt_tmp_attach(i, NULL);
    unsigned bufs[4] = {0x8CDF,0x8CDF,0x8CDF,0x8CDF};
    int kmax = 0;
    for (int loc = 4; loc < fb->ndb && kmax < 4; loc++) {
        int ai = mrt_att_idx(fb->db[loc]);
        if (ai < 4 || !fb->att[ai].kind) continue;
        mrt_tmp_attach(kmax, &fb->att[ai]);
        bufs[kmax] = 0x8CE0u + (unsigned)kmax;
        kmax++;
    }
    if (kmax) {
        if (MR.dbs) MR.dbs(kmax, bufs);
        if (MR.clear) MR.clear(0x00004000);
    }
    MR.bindfb(0x8CA9, (unsigned)saved_draw);
    MR.bindfb(0x8CA8, (unsigned)saved_read);
}


static void mrt_prepare_main(void) {
    glx_fb_flush_pending();
    if (!mrt_used) return;
    mrt_load();
    if (!G_mali || !MR.geti || !MR.bindimg) return;
    int prog = (int)glx_cur_prog;
    if (prog <= 0) return;
    mrt_prog* pe = mrt_prog_at((unsigned)prog, 0);
    if (!pe || !pe->inject) return;
    int fbid = 0;
    MR.geti(0x8CA6, &fbid);
    mrt_fbo* f = mrt_fb_at((unsigned)fbid, 0);
    mrt_att* a = NULL;
    if (f && pe->inj_loc >= 0 && pe->inj_loc < f->ndb) {
        int ai = mrt_att_idx(f->db[pe->inj_loc]);
        if (ai >= 0) a = &f->att[ai];
    }
    int ok = 0;
    if (a && a->kind == 1 && a->mode == 2 && a->name) {
        const tv_info* ti = tv_get(a->name);
        if (ti && ti->target == 0x8C1A &&
            gl_map_es_storage_format(ti->ifmt) == 0x881A)
            ok = 1;
    }
    unsigned tex = 0;
    int lvl = 0, layer = 0;
    if (ok) {
        tex = a->name; lvl = a->level; layer = a->layer;
    } else {
        if (!mrt_dummy_img && MR.gentex && MR.bindtex && MR.ts3) {
            int old_tu = 0, arr0 = 0;
            MR.geti(0x84E0, &old_tu);
            typedef void (*MRT_at)(unsigned);
            MRT_at at = (MRT_at)mrt_gp_raw("glActiveTexture");
            if (at) at(0x84C0);
            MR.geti(0x806A, &arr0);                /* unit 0 TEXTURE_BINDING_2D_ARRAY */
            MR.gentex(1, &mrt_dummy_img);
            MR.bindtex(0x8C1A, mrt_dummy_img);
            MR.ts3(0x8C1A, 1, 0x881A, 1, 1, 1);
            MR.bindtex(0x8C1A, (unsigned)arr0);
            if (at && old_tu != 0x84C0) at((unsigned)old_tu);
        }
        tex = mrt_dummy_img;
    }
    if (!tex) return;
    if (tex != mrt_inj_last_tex || lvl != mrt_inj_last_lvl) {
        MR.bindimg(20, tex, lvl, 1, 0, 0x88B9 /*WRITE_ONLY*/, 0x881A /*RGBA16F*/);
        mrt_inj_last_tex = tex; mrt_inj_last_lvl = lvl;
    }
    if (pe->inj_layer_loc >= 0 && MR.u1iv)
        MR.u1iv(pe->inj_layer_loc, 1, &layer);
}
