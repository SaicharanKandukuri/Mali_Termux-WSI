/*
 * gl_litfix.c - included by gl_es_emul.c (after glsl_to_es, before glShaderSource).
 *
 * Desktop GLSL implicitly converts int -> float ("float a = 1;", "max(x, 0)", "a * 2"); GLSL ES does not.
 * Mali reports the error with the line number ("0:3: S0001: Type mismatch, cannot convert from 'int' to 'float'").
 * On glCompileShader failure for a shader translated by us:
 *   1. read error lines from the log and classify error mode (float, uint, non-const variable);
 *   2. promote integer literals/macros/int-vars on THOSE lines (1 -> 1.0 or 1u, MAC -> float(MAC) or uint(MAC)),
 *      or strip 'const' from variables initialized with non-constant expressions;
 *   3. recompile; repeat up to 8 times (new errors may appear on other lines);
 *   4. if it still fails, restore the initial translated source: the application's view of the log remains original.
 * A shader that already compiles is never modified. GLX_NO_LITFIX=1 disables literal fixing.
 */

#define LF_FLOAT 1
#define LF_UINT  2
#define LF_CONST 4
#define LF_CALL  8
#define LF_TERNARY 16
#define LF_CMP   32
#define LF_ARITH 64
#define LF_INT   128
#define LF_BOOL  256

typedef struct { char* p; size_t n, cap; } gl_sb;

static void sb_put(gl_sb* b, const char* s, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static int lf_digit(char c) { return c >= '0' && c <= '9'; }
static int lf_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int lf_idch(char c)  { return lf_alpha(c) || lf_digit(c); }

static const char* lf_last_line_dir(const char* t) {
    const char* d = NULL;
    for (const char* p = t; (p = strstr(p, "#line ")); p += 6)
        if (p == t || p[-1] == '\n') d = p;
    return d;
}

/* "#define NAME <integer>" in translated source; on error lines NAME -> float(NAME) / uint(NAME) */
static __thread char lf_mac[4096][48];
static __thread int  lf_nmac;
static __thread char lf_umac[1024][48];
static __thread int  lf_numac;

static void lf_scan_macros(const char* t) {
    lf_nmac = 0;
    lf_numac = 0;
    for (const char* p = t; *p && lf_nmac < 4096; ) {
        const char* e = strchr(p, '\n');
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        int is_def = 0;
        if (*q == '#') {
            const char* d = q + 1;
            while (*d == ' ' || *d == '\t') d++;
            if (!strncmp(d, "define", 6) && (d[6] == ' ' || d[6] == '\t')) { q = d + 6; is_def = 1; }
        }
        if (is_def) {
            while (*q == ' ' || *q == '\t') q++;
            const char* nm = q;
            while (lf_idch(*q)) q++;
            size_t nl = (size_t)(q - nm);
            if (nl && nl < 48 && (*q == ' ' || *q == '\t')) {          /* object-like, not NAME( */
                while (*q == ' ' || *q == '\t') q++;
                const char* d = q;
                int ok = 1, has_tok = 0, intcast = 0;
                {
                    const char* b = d;
                    while (*b == ' ' || *b == '\t' || *b == '(') b++;
                    const char* t0 = b;
                    while (lf_idch(*b)) b++;
                    size_t tl = (size_t)(b - t0);
                    static const char* const it[] = { "int","uint","ivec","uvec","short","ushort",
                        "char","uchar","int2","int3","int4","uint2","uint3","uint4",
                        "ivec2","ivec3","ivec4","uvec2","uvec3","uvec4" };
                    int is_it = 0;
                    for (unsigned z = 0; z < sizeof it / sizeof it[0]; z++)
                        if (tl == strlen(it[z]) && !memcmp(t0, it[z], tl)) { is_it = 1; break; }
                    while (*b == ' ' || *b == '\t') b++;
                    if (is_it && *b == '(') intcast = 1;
                }
                while (*q && *q != '\n' && *q != '\r') {
                    char c = *q++;
                    if (c == '/' && (*q == '/' || *q == '*')) break;
                    if (c == ' ' || c == '\t') continue;
                    if (c == '(' || c == ')' || c == '+' || c == '-' || c == '*' || c == '/' ||
                        c == '%' || c == '&' || c == '|' || c == '^' || c == '<' || c == '>' ||
                        c == '~') { has_tok = 1; continue; }
                    if ((c >= '0' && c <= '9')) { has_tok = 1; continue; }
                    if ((c >= 'A' && c <= 'Z') || c == '_') { has_tok = 1; continue; }
                    if (intcast && c >= 'a' && c <= 'z') { has_tok = 1; continue; }
                    ok = 0; break;
                }
                if (ok && has_tok && q > d) {
                    memcpy(lf_mac[lf_nmac], nm, nl);
                    lf_mac[lf_nmac++][nl] = 0;
                }
                /* simple uint type alias: #define Name uint / uchar / uvecN ... */
                {
                    const char* b = d;
                    while (*b == ' ' || *b == '\t') b++;
                    const char* e2 = b;
                    while (*e2 && *e2 != '\n' && *e2 != '\r' && *e2 != ' ' && *e2 != '\t') e2++;
                    size_t bl = (size_t)(e2 - b);
                    static const char* const uals[] = { "uint","uint32_t","uchar","ushort",
                        "uvec2","uvec3","uvec4","uint2","uint3","uint4","uchar2","uchar3","uchar4" };
                    for (unsigned z = 0; z < sizeof uals / sizeof uals[0]; z++)
                        if (bl == strlen(uals[z]) && !memcmp(b, uals[z], bl) && lf_numac < 1024) {
                            memcpy(lf_umac[lf_numac], nm, nl);
                            lf_umac[lf_numac++][nl] = 0;
                            break;
                        }
                }
            }
        }
        if (!e) break;
        p = e + 1;
    }
}

static int lf_is_intmacro(const char* s, size_t n) {
    for (int i = 0; i < lf_nmac; i++)
        if (strlen(lf_mac[i]) == n && !memcmp(lf_mac[i], s, n)) return 1;
    return 0;
}
static int lf_is_umac(const char* s, size_t n) {
    for (int i = 0; i < lf_numac; i++)
        if (strlen(lf_umac[i]) == n && !memcmp(lf_umac[i], s, n)) return 1;
    return 0;
}

/* int / uint variable declarations in translated source; on error lines wrap in float(...) / uint(...) near binops */
typedef struct { char name[48]; unsigned char kind; } lf_var;   /* 1 = int, 2 = uint, 3 = ambiguous */
static __thread lf_var lf_iv[4096];
static __thread int  lf_niv;
static __thread char lf_fv[2048][48];
static __thread int  lf_fvln[2048];
static __thread int  lf_nfv;
static __thread char lf_vecv[2048][48];
static __thread unsigned char lf_vecamb[2048];
static __thread int  lf_nvecv;
static __thread char lf_ivecv[2048][48];
static __thread unsigned char lf_ivecd[2048];
static __thread int  lf_nivecv;
static __thread char lf_scv[2048][48];
static __thread int  lf_scvln[2048];
static __thread int  lf_nscv;
static __thread int lf_scan_line;
static __thread int lf_cur_line;
typedef struct { char name[48]; int line; unsigned char kind; } lf_decl_rec;
static __thread lf_decl_rec lf_decls[8192];
static __thread int lf_ndecls;
typedef struct { char name[48]; int line; unsigned char kind; } lf_urec;
static __thread lf_urec lf_urecs[32768];
static __thread int lf_nurec;
static __thread char lf_usamp[512][48];
static __thread int lf_nusamp;
static void lf_add_urec(const char* nm, size_t nl, int kind) {
    if (!nl || nl >= 48 || lf_nurec >= 32768) return;
    memcpy(lf_urecs[lf_nurec].name, nm, nl);
    lf_urecs[lf_nurec].name[nl] = 0;
    lf_urecs[lf_nurec].line = lf_scan_line;
    lf_urecs[lf_nurec].kind = (unsigned char)kind;
    lf_nurec++;
}
static void lf_add_decl(const char* nm, size_t nl, int kind) {
    if (!nl || nl >= 48 || lf_ndecls >= 8192) return;
    memcpy(lf_decls[lf_ndecls].name, nm, nl);
    lf_decls[lf_ndecls].name[nl] = 0;
    lf_decls[lf_ndecls].line = lf_scan_line;
    lf_decls[lf_ndecls].kind = (unsigned char)kind;
    lf_ndecls++;
}

static int lf_type_token(const char* p, size_t* tl) {
    static const struct { const char* s; unsigned char k; } ty[] = {
        { "uint32_t", 2 }, { "int32_t", 1 },
        { "uint", 2 }, { "int", 1 },
        { "uint2", 2 }, { "uint3", 2 }, { "uint4", 2 },
        { "uvec2", 2 }, { "uvec3", 2 }, { "uvec4", 2 },
        { "uchar", 2 }, { "uchar2", 2 }, { "uchar3", 2 }, { "uchar4", 2 },
        { "ushort", 2 }, { "ushort2", 2 }, { "ushort3", 2 }, { "ushort4", 2 },
        { "int2", 1 }, { "int3", 1 }, { "int4", 1 },
        { "ivec2", 1 }, { "ivec3", 1 }, { "ivec4", 1 },
    };
    for (unsigned i = 0; i < sizeof ty / sizeof ty[0]; i++) {
        size_t l = strlen(ty[i].s);
        if (!strncmp(p, ty[i].s, l) && !lf_idch(p[l])) { *tl = l; return ty[i].k; }
    }
    const char* q = p;
    while (lf_idch(*q)) q++;
    size_t l = (size_t)(q - p);
    if (l >= 4 && ((!memcmp(p, "float", 5) && l >= 5) || !memcmp(p, "vec", 3)
                   || !memcmp(p, "mat", 3) || !memcmp(p, "dvec", 4) || !memcmp(p, "dmat", 4)
                   || !memcmp(p, "bool", 4) || !memcmp(p, "bvec", 4)
                   || (!memcmp(p, "double", 6) && l >= 6) || !memcmp(p, "half", 4))) {
        int is_bool = !memcmp(p, "bool", 4) || !memcmp(p, "bvec", 4);
        size_t start = !memcmp(p, "float", 5) ? 5 : !memcmp(p, "double", 6) ? 6
                     : (!memcmp(p, "vec", 3) || !memcmp(p, "mat", 3)) ? 3
                     : !memcmp(p, "half", 4) ? 4 : 4;
        int ok = 1;
        for (size_t k = start; k < l; k++)
            if (!((p[k] >= '0' && p[k] <= '9') || p[k] == 'x' || p[k] == 'X')) { ok = 0; break; }
        if (ok) { *tl = l; return is_bool ? 3 : 4; }
    }
    return 0;
}

static void lf_add_var(const char* nm, size_t nl, int kind) {
    if (!nl || nl >= 48 || lf_niv >= 4096) return;
    for (int i = 0; i < lf_niv; i++)
        if (strlen(lf_iv[i].name) == nl && !memcmp(lf_iv[i].name, nm, nl)) {
            if (lf_iv[i].kind != kind && lf_iv[i].kind != 3) lf_iv[i].kind = 3;
            return;
        }
    memcpy(lf_iv[lf_niv].name, nm, nl);
    lf_iv[lf_niv].name[nl] = 0;
    lf_iv[lf_niv].kind = (unsigned char)kind;
    lf_niv++;
}

static void lf_scan_enums(const char* t) {
    const char* p = t;
    while ((p = strstr(p, "_enum_decl(")) != NULL) {
        const char* e = strchr(p, '\n');
        if (!e) break;
        const char* q = e + 1;
        while (*q) {
            const char* le = strchr(q, '\n');
            if (!le) le = q + strlen(q);
            int end = 0;
            for (const char* r = q; r + 9 <= le; r++)
                if (!memcmp(r, "_enum_end", 9)) { end = 1; break; }
            const char* r = q;
            while (r < le && (*r == ' ' || *r == '\t')) r++;
            if (lf_alpha(*r)) {
                const char* nm = r;
                while (r < le && lf_idch(*r)) r++;
                size_t nl = (size_t)(r - nm);
                const char* u = r;
                while (u < le && (*u == ' ' || *u == '\t')) u++;
                if (u < le && *u == '=' && !(u + 1 < le && u[1] == '='))
                    lf_add_var(nm, nl, 2);
            }
            if (end) { q = *le ? le + 1 : le; break; }
            if (!*le) { q = le; break; }
            q = le + 1;
        }
        p = q;
        if (!*p) break;
    }
}

static __thread char lf_uf[128][48];
static __thread int  lf_nuf;

static void lf_uf_add(const char* nm, size_t nl) {
    if (!nl || nl >= 48 || lf_nuf >= 128) return;
    for (int i = 0; i < lf_nuf; i++)
        if (strlen(lf_uf[i]) == nl && !memcmp(lf_uf[i], nm, nl)) return;
    memcpy(lf_uf[lf_nuf], nm, nl);
    lf_uf[lf_nuf++][nl] = 0;
}

static int lf_is_uf(const char* nm, size_t nl) {
    for (int i = 0; i < lf_nuf; i++)
        if (strlen(lf_uf[i]) == nl && !memcmp(lf_uf[i], nm, nl)) return 1;
    return 0;
}

static void lf_scan_uint_fields(const char* t) {
    lf_nuf = 0;
    const char* p = t;
    while ((p = strstr(p, "struct ")) != NULL) {
        const char* b = strchr(p, '{');
        if (!b) break;
        const char* e = strchr(b, '}');
        if (!e) break;
        const char* q = b + 1;
        while (q < e) {
            if (!lf_alpha(*q)) { q++; continue; }
            const char* nm = q;
            while (q < e && lf_idch(*q)) q++;
            size_t wl = (size_t)(q - nm);
            if ((wl == 4 && !memcmp(nm, "uint", 4))
                || (wl == 5 && !memcmp(nm, "uchar", 5))
                || (wl == 6 && !memcmp(nm, "ushort", 6))
                || (wl == 8 && !memcmp(nm, "uint32_t", 8))) {
                while (q < e && (*q == ' ' || *q == '\t')) q++;
                const char* fn = q;
                while (q < e && lf_idch(*q)) q++;
                size_t fl = (size_t)(q - fn);
                if (fl && fl < 48) lf_uf_add(fn, fl);
            }
        }
        p = e + 1;
    }
}

static __thread char lf_ifn[512][48];
static __thread unsigned char lf_ifnkind[512];
static __thread unsigned char lf_ifndim[512];
static __thread int  lf_nifn;
static int lf_ivec_dim_of_type(const char* p, size_t tl);

static void lf_scan_intfuncs(const char* t) {
    lf_nifn = 0;
    int at_bol = 1, in_pp = 0;
    for (const char* p = t; *p; p++) {
        if (at_bol) {
            const char* q = p;
            while (*q == ' ' || *q == '\t') q++;
            in_pp = (*q == '#');
            at_bol = 0;
        }
        if (*p == '\n') { at_bol = 1; lf_scan_line++; continue; }
        if (in_pp) continue;
        if (p != t && lf_idch(p[-1])) continue;
        size_t tl = 0;
        int kind = lf_type_token(p, &tl);
        if (kind != 1 && kind != 2) continue;
        int fdim = lf_ivec_dim_of_type(p, tl);
        const char* q = p + tl;
        while (*q == ' ' || *q == '\t') q++;
        if (!lf_alpha(*q)) continue;
        const char* nm = q;
        while (lf_idch(*q)) q++;
        size_t nl = (size_t)(q - nm);
        while (*q == ' ' || *q == '\t' || *q == '\n') q++;
        if (*q != '(' || nl >= 48) continue;
        int dup = 0;
        for (int i = 0; i < lf_nifn; i++)
            if (strlen(lf_ifn[i]) == nl && !memcmp(lf_ifn[i], nm, nl)) {
                dup = 1;
                if (lf_ifnkind[i] != kind && lf_ifnkind[i] != 3) lf_ifnkind[i] = 3;
                if (fdim) lf_ifndim[i] = (unsigned char)fdim;
                break;
            }
        if (!dup && lf_nifn < 512) {
            memcpy(lf_ifn[lf_nifn], nm, nl);
            lf_ifnkind[lf_nifn] = (unsigned char)kind;
            lf_ifndim[lf_nifn] = (unsigned char)fdim;
            lf_ifn[lf_nifn++][nl] = 0;
        }
    }
}

static int lf_is_intfunc(const char* s, size_t n) {
    for (int i = 0; i < lf_nifn; i++)
        if (strlen(lf_ifn[i]) == n && !memcmp(lf_ifn[i], s, n)) return 1;
    return 0;
}

static int lf_is_signed_intfunc(const char* s, size_t n) {
    for (int i = 0; i < lf_nifn; i++)
        if (lf_ifnkind[i] == 1 && strlen(lf_ifn[i]) == n && !memcmp(lf_ifn[i], s, n)) return 1;
    return 0;
}
static int lf_intfunc_dim(const char* s, size_t n) {
    for (int i = 0; i < lf_nifn; i++)
        if (lf_ifndim[i] && strlen(lf_ifn[i]) == n && !memcmp(lf_ifn[i], s, n))
            return lf_ifndim[i];
    return 0;
}

/* built-in functions whose results are signed integers/vectors */
static int lf_is_int_builtin_result(const char* s, size_t n) {
    static const char* const bi[] = {
        "imageSize", "textureSize", "textureQueryLevels", "textureSamples",
        "floatBitsToInt", "bitCount", "findLSB", "findMSB"
    };
    for (unsigned i = 0; i < sizeof bi / sizeof bi[0]; i++)
        if (strlen(bi[i]) == n && !memcmp(bi[i], s, n)) return 1;
    return 0;
}

static int lf_is_vectype_token(const char* p, size_t l) {
    if (l == 0) return 0;
    if (l >= 3 && (!memcmp(p, "vec", 3) || !memcmp(p, "mat", 3))) return 1;
    if (l >= 4 && (!memcmp(p, "ivec", 4) || !memcmp(p, "uvec", 4) || !memcmp(p, "bvec", 4) ||
                   !memcmp(p, "dvec", 4) || !memcmp(p, "dmat", 4))) return 1;
    if (l >= 4 && (!memcmp(p, "int", 3) || !memcmp(p, "uint", 4) || !memcmp(p, "float", 5) ||
                   !memcmp(p, "bool", 4) || !memcmp(p, "half", 4) || !memcmp(p, "double", 6))
        && p[l - 1] >= '0' && p[l - 1] <= '9') return 1;
    return 0;
}
static void lf_add_scvar(const char* nm, size_t nl) {
    lf_add_decl(nm, nl, 2);
    if (!nl || nl >= 48 || lf_nscv >= 2048) return;
    for (int i = 0; i < lf_nscv; i++)
        if (strlen(lf_scv[i]) == nl && !memcmp(lf_scv[i], nm, nl)) {
            for (int v = 0; v < lf_nvecv; v++)
                if (strlen(lf_vecv[v]) == nl && !memcmp(lf_vecv[v], nm, nl)) lf_vecamb[v] = 1;
            lf_scvln[i] = lf_scan_line;
            return;
        }
    memcpy(lf_scv[lf_nscv], nm, nl);
    lf_scvln[lf_nscv] = lf_scan_line;
    lf_scv[lf_nscv++][nl] = 0;
    for (int v = 0; v < lf_nvecv; v++)
        if (strlen(lf_vecv[v]) == nl && !memcmp(lf_vecv[v], nm, nl)) lf_vecamb[v] = 1;
}
static int lf_is_scvar(const char* s, size_t n) {
    for (int i = 0; i < lf_nscv; i++)
        if (strlen(lf_scv[i]) == n && !memcmp(lf_scv[i], s, n)) return 1;
    return 0;
}
static void lf_add_vecvar(const char* nm, size_t nl) {
    if (!nl || nl >= 48 || lf_nvecv >= 2048) return;
    for (int i = 0; i < lf_nvecv; i++)
        if (strlen(lf_vecv[i]) == nl && !memcmp(lf_vecv[i], nm, nl)) {
            if (lf_is_scvar(nm, nl)) lf_vecamb[i] = 1;
            return;
        }
    memcpy(lf_vecv[lf_nvecv], nm, nl);
    lf_vecv[lf_nvecv][nl] = 0;
    lf_vecamb[lf_nvecv] = lf_is_scvar(nm, nl) ? 1 : 0;
    lf_nvecv++;
}
static int lf_is_vecvar(const char* s, size_t n) {
    for (int i = 0; i < lf_nvecv; i++)
        if (strlen(lf_vecv[i]) == n && !memcmp(lf_vecv[i], s, n)) return !lf_vecamb[i];
    return 0;
}
/* Integer vectors (ivecN) are implicitly convertible to vecN in desktop GLSL,
 * but not in GLSL ES. Remember the vector width for error-line promotion. */
static void lf_add_ivec(const char* nm, size_t nl, int dim) {
    if (!dim || !nl || nl >= 48 || lf_nivecv >= 2048) return;
    for (int i = 0; i < lf_nivecv; i++)
        if (strlen(lf_ivecv[i]) == nl && !memcmp(lf_ivecv[i], nm, nl)) {
            lf_ivecd[i] = (unsigned char)dim;
            return;
        }
    memcpy(lf_ivecv[lf_nivecv], nm, nl);
    lf_ivecv[lf_nivecv][nl] = 0;
    lf_ivecd[lf_nivecv++] = (unsigned char)dim;
}
static int lf_is_ivec(const char* nm, size_t nl) {
    for (int i = 0; i < lf_nivecv; i++)
        if (lf_ivecd[i] && strlen(lf_ivecv[i]) == nl && !memcmp(lf_ivecv[i], nm, nl))
            return lf_ivecd[i];
    return 0;
}
static int lf_ivec_dim_of_type(const char* p, size_t tl) {
    if (tl == 5) {
        if ((!memcmp(p, "ivec", 4) || !memcmp(p, "uvec", 4) || !memcmp(p, "uint", 4)) &&
            p[4] >= '2' && p[4] <= '4') return p[4] - '0';
    } else if (tl == 4) {
        if (!memcmp(p, "int", 3) && p[3] >= '2' && p[3] <= '4') return p[3] - '0';
    }
    return 0;
}

static void lf_add_fvar(const char* nm, size_t nl) {
    lf_add_decl(nm, nl, 1);
    if (!nl || nl >= 48 || lf_nfv >= 2048) return;
    for (int i = 0; i < lf_nfv; i++)
        if (strlen(lf_fv[i]) == nl && !memcmp(lf_fv[i], nm, nl)) { lf_fvln[i] = lf_scan_line; return; }
    memcpy(lf_fv[lf_nfv], nm, nl);
    lf_fvln[lf_nfv] = lf_scan_line;
    lf_fv[lf_nfv++][nl] = 0;
}
static int lf_float_recent(const char* nm, size_t nl) {
    int fl = -1, sl = -1, cur = lf_cur_line ? lf_cur_line : 0x7fffffff;
    for (int i = 0; i < lf_ndecls; i++) {
        if (strlen(lf_decls[i].name) != nl || memcmp(lf_decls[i].name, nm, nl)) continue;
        if (lf_decls[i].line > cur) continue;
        if (lf_decls[i].kind == 1) { if (lf_decls[i].line > fl) fl = lf_decls[i].line; }
        else { if (lf_decls[i].line > sl) sl = lf_decls[i].line; }
    }
    if (fl < 0) return 0;
    if (sl < 0) return 1;
    return fl > sl;
}

static void lf_scan_structs(const char* t);
static void lf_scan_register_var(const char* nm, size_t nl, int kind, int is_vec_type, int vdim) {
    if (!nl || nl >= 48) return;
    if (vdim) lf_add_ivec(nm, nl, vdim);
    if (is_vec_type) {
        lf_add_vecvar(nm, nl);
        if (kind == 1 || kind == 2) lf_add_decl(nm, nl, 2);
    } else if (kind == 1 || kind == 2) lf_add_scvar(nm, nl);
    if (kind == 1 || kind == 2) lf_add_urec(nm, nl, kind);
    if (kind == 4) { lf_add_fvar(nm, nl); return; }
    int dup = 0;
    for (int i = 0; i < lf_niv; i++)
        if (strlen(lf_iv[i].name) == nl && !memcmp(lf_iv[i].name, nm, nl)) {
            dup = 1;
            if (lf_iv[i].kind != kind && lf_iv[i].kind != 3) lf_iv[i].kind = 3;
            break;
        }
    if (!dup && lf_niv < 4096) {
        memcpy(lf_iv[lf_niv].name, nm, nl);
        lf_iv[lf_niv].name[nl] = 0;
        lf_iv[lf_niv].kind = (unsigned char)kind;
        lf_niv++;
    }
}
static void lf_scan_intvars(const char* t) {
    const char* dl = lf_last_line_dir(t);
    const char* body = NULL;
    if (dl) { const char* e = strchr(dl, '\n'); if (e) body = e + 1; }
    lf_scan_line = 0;
    lf_ndecls = 0;
    lf_nurec = 0;
    lf_nusamp = 0;
    lf_niv = 0;
    lf_nfv = 0;
    lf_nvecv = 0;
    lf_nivecv = 0;
    lf_nscv = 0;
    lf_scan_enums(t);
    lf_scan_uint_fields(t);
    lf_scan_intfuncs(t);
    lf_scan_structs(t);
    int at_bol = 1, in_pp = 0;
    for (const char* p = t; *p && (lf_niv < 4096 || lf_nfv < 2048 || lf_nvecv < 2048); p++) {
        if (body && p == body) lf_scan_line = 1;
        if (at_bol) {
            const char* q = p;
            while (*q == ' ' || *q == '\t') q++;
            in_pp = (*q == '#');
            at_bol = 0;
        }
        if (*p == '\n') { at_bol = 1; if (!body || p >= body) lf_scan_line++; continue; }
        if (in_pp) continue;
        if (p != t && lf_idch(p[-1])) continue;
        size_t tl = 0;
        int kind = lf_type_token(p, &tl);
        if (kind == 0) {
            const char* tq = p;
            while (lf_idch(*tq)) tq++;
            size_t twl = (size_t)(tq - p);
            if (twl && lf_is_umac(p, twl)) { kind = 2; tl = twl; }
        }
        if (kind != 1 && kind != 2 && kind != 4) continue;
        int is_vec_type = lf_is_vectype_token(p, tl);
        int vdim = lf_ivec_dim_of_type(p, tl);
        const char* q = p + tl;
        for (;;) {
            while (*q == ' ' || *q == '\t') q++;
            if (!lf_alpha(*q)) break;
            const char* m0 = q;
            while (lf_idch(*q)) q++;
            size_t ml = (size_t)(q - m0);
            static const char* const marks[] = {
                "_shared_sta","_shared_end","_in_sta","_in_end",
                "_out_sta","_out_end","_inout_sta","_inout_end"
            };
            int ismark = 0;
            for (unsigned z = 0; z < sizeof marks / sizeof marks[0]; z++)
                if (ml == strlen(marks[z]) && !memcmp(m0, marks[z], ml)) { ismark = 1; break; }
            if (!ismark) { q = m0; break; }
        }
        while (*q == ' ' || *q == '\t') q++;
        if (!lf_alpha(*q)) continue;                 /* int( / uint( */
        const char* nm = q;
        while (lf_idch(*q)) q++;
        size_t nl = (size_t)(q - nm);
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '(' || nl >= 48) continue;         /* function declaration */
        lf_scan_register_var(nm, nl, kind, is_vec_type, vdim);
        /* handle comma-separated declarators, e.g. int X, Y, Z; */
        const char* r = q;
        for (;;) {
            int depth = 0;
            while (*r && *r != '\n' && *r != ';' &&
                   !(depth == 0 && *r == ',')) {
                char c = *r;
                if (c == '(' || c == '[' || c == '{') depth++;
                else if ((c == ')' || c == ']' || c == '}') && depth > 0) depth--;
                r++;
            }
            if (*r != ',') break;
            r++;
            while (*r == ' ' || *r == '\t') r++;
            if (!lf_alpha(*r)) break;
            const char* n2 = r;
            while (lf_idch(*r)) r++;
            size_t l2 = (size_t)(r - n2);
            const char* after = r;
            while (*after == ' ' || *after == '\t') after++;
            size_t dtl = 0;
            int kw2 = lf_type_token(n2, &dtl) != 0 ||
                      (l2 == 4 && !memcmp(n2, "void", 4)) ||
                      (l2 >= 7 && (!memcmp(n2, "sampler", 7) ||
                                   !memcmp(n2, "texture", 7))) ||
                      (l2 >= 5 && (!memcmp(n2, "image", 5) ||
                                   !memcmp(n2, "atomic", 6)));
            if (!kw2 && *after != '(' && l2 && l2 < 48)
                lf_scan_register_var(n2, l2, kind, is_vec_type, vdim);
            if (*after == '\n' || *after == ';') break;
            r = after;
        }
    }

    /* unsigned sampler/image variable names -> results are uint */
    for (const char* p = t; *p; p++) {
        if (p != t && lf_idch(p[-1])) continue;
        const char* ls = p;
        while (ls > t && ls[-1] != '\n') ls--;
        const char* lb = ls;
        while (*lb == ' ' || *lb == '\t') lb++;
        if (*lb == '#') { while (*p && *p != '\n') p++; if (!*p) break; continue; }
        if ((!strncmp(p, "usampler", 8) && p[8] && (p[8] == '2' || p[8] == '3' || p[8] == 'C' || p[8] == 'B')) ||
            !strncmp(p, "uimage", 6)) {
            const char* q = p;
            while (lf_idch(*q)) q++;
            while (*q == ' ' || *q == '\t') q++;
            const char* nm = q;
            while (lf_idch(*q)) q++;
            size_t nl = (size_t)(q - nm);
            if (nl && nl < 48 && lf_nusamp < 512) {
                memcpy(lf_usamp[lf_nusamp], nm, nl);
                lf_usamp[lf_nusamp++][nl] = 0;
            }
            p = q - 1;
        }
    }
}

static int lf_var_kind(const char* s, size_t n) {
    for (int i = 0; i < lf_niv; i++)
        if (strlen(lf_iv[i].name) == n && !memcmp(lf_iv[i].name, s, n))
            return lf_iv[i].kind;   /* 3 = ambiguous: name is int and uint in different scopes */
    return 0;
}

static int lf_var_kind_line(const char* s, size_t n) {
    int cur = lf_cur_line ? lf_cur_line : 0x7fffffff;
    int best = -1, kind = 0, fbest = -1, fkind = 0;
    for (int i = 0; i < lf_nurec; i++) {
        if (strlen(lf_urecs[i].name) != n || memcmp(lf_urecs[i].name, s, n)) continue;
        if (lf_urecs[i].line > cur) continue;
        if (lf_urecs[i].line >= best) { best = lf_urecs[i].line; kind = lf_urecs[i].kind; }
    }
    for (int i = 0; i < lf_ndecls; i++) {
        if (strlen(lf_decls[i].name) != n || memcmp(lf_decls[i].name, s, n)) continue;
        if (lf_decls[i].line > cur) continue;
        if (lf_decls[i].line >= fbest) { fbest = lf_decls[i].line; fkind = lf_decls[i].kind; }
    }
    if (fkind == 1 && fbest >= best) return 4;   /* float */
    if (kind) return kind;
    if (fkind == 2) return lf_var_kind(s, n);
    return lf_var_kind(s, n);
}

static int lf_is_fvar(const char* s, size_t n) {
    for (int i = 0; i < lf_nfv; i++)
        if (strlen(lf_fv[i]) == n && !memcmp(lf_fv[i], s, n)) return 1;
    return 0;
}
static int lf_is_fvar_here(const char* s, size_t n) {
    if (!lf_is_fvar(s, n)) return 0;
    return lf_float_recent(s, n);
}
typedef struct { char sname[40]; char fname[40]; char ftype[40]; } lf_fld;
static __thread lf_fld lf_flds[4096];
static __thread int lf_nflds;
typedef struct { char vname[40]; char stype[40]; int line; } lf_svar;
static __thread lf_svar lf_svars[2048];
static __thread int lf_nsvars;

static void lf_scan_structs(const char* t) {
    lf_nflds = 0; lf_nsvars = 0;
    const char* p = t;
    while ((p = strstr(p, "struct ")) != NULL) {
        if (p != t && lf_idch(p[-1])) { p += 7; continue; }
        const char* n = p + 7;
        while (*n == ' ' || *n == '\t') n++;
        const char* ne = n; while (lf_idch(*ne)) ne++;
        size_t snl = (size_t)(ne - n);
        if (!snl || snl >= 40) { p += 7; continue; }
        const char* b = strchr(ne, '{');
        if (!b) break;
        const char* q = ne; while (q < b && *q != ';') q++;
        if (*q == ';') { p = q + 1; continue; }       /* forward decl */
        const char* e = strchr(b, '}');
        if (!e) break;
        char sn[40]; memcpy(sn, n, snl); sn[snl] = 0;
        const char* r = b + 1;
        while (r < e) {
            while (r < e && !lf_alpha(*r)) r++;
            if (r >= e) break;
            if (*r == '#') { while (r < e && *r != '\n') r++; continue; }
            const char* ts = r; while (r < e && lf_idch(*r)) r++;
            size_t tl = (size_t)(r - ts);
            if (!tl || tl >= 40) continue;
            char ft[40]; memcpy(ft, ts, tl); ft[tl] = 0;
            for (;;) {
                while (r < e && (*r == ' ' || *r == '\t' || *r == '\n' || *r == '\r')) r++;
                if (r >= e || *r == ';' || *r == '}') { if (r < e) r++; break; }
                const char* fn = r;
                while (r < e && lf_idch(*r)) r++;
                size_t fl = (size_t)(r - fn);
                if (!fl || fl >= 40) { while (r < e && *r != ';' && *r != ',') r++; if (r < e) r++; continue; }
                while (r < e && (*r == ' ' || *r == '\t')) r++;
                if (r < e && *r == '[') { while (r < e && *r != ']') r++; if (r < e) r++; }
                if (lf_nflds < 4096) {
                    memcpy(lf_flds[lf_nflds].sname, sn, snl + 1);
                    memcpy(lf_flds[lf_nflds].fname, fn, fl); lf_flds[lf_nflds].fname[fl] = 0;
                    memcpy(lf_flds[lf_nflds].ftype, ft, tl + 1);
                    lf_nflds++;
                }
                while (r < e && (*r == ' ' || *r == '\t')) r++;
                if (r < e && *r == ',') { r++; continue; }
                if (r < e && *r == ';') { r++; break; }
                if (r < e && *r == '}') break;
            }
        }
        p = e + 1;
    }
    if (!lf_nflds) return;
    const char* sdl = lf_last_line_dir(t);
    const char* sbody = NULL;
    if (sdl) { const char* se = strchr(sdl, '\n'); if (se) sbody = se + 1; }
    int line = 0;
    for (const char* p = t; *p; p++) {
        if (sbody && p == sbody) line = 1;
        if (*p == '\n') { if (!sbody || p >= sbody) line++; continue; }
        if (!lf_alpha(*p)) continue;
        if (p != t && lf_idch(p[-1])) continue;
        const char* e = p; while (lf_idch(*e)) e++;
        size_t l = (size_t)(e - p);
        int match = 0;
        for (int k = 0; k < lf_nflds; k++)
            if (strlen(lf_flds[k].sname) == l && !memcmp(lf_flds[k].sname, p, l)) { match = 1; break; }
        if (!match) { p = e - 1; continue; }
        const char* q = e;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r' || *q == '*') {
            if (*q == '\n') line++;
            q++;
        }
        if (!lf_alpha(*q)) { p = e - 1; continue; }
        const char* vn = q; while (lf_idch(*q)) q++;
        size_t vl = (size_t)(q - vn);
        const char* z = q; while (*z == ' ' || *z == '\t') z++;
        if (vl && vl < 40 && *z != '(' && lf_nsvars < 2048) {
            /* skip struct declaration keyword itself */
            const char* pb = p; while (pb > t && (pb[-1] == ' ' || pb[-1] == '\t')) pb--;
            if (!(pb - t >= 6 && !memcmp(pb - 6, "struct", 6))) {
                memcpy(lf_svars[lf_nsvars].vname, vn, vl); lf_svars[lf_nsvars].vname[vl] = 0;
                memcpy(lf_svars[lf_nsvars].stype, p, l); lf_svars[lf_nsvars].stype[l] = 0;
                lf_svars[lf_nsvars].line = line;
                lf_nsvars++;
            }
        }
        p = q - 1;
    }
}

static const char* lf_field_type(const char* stype, const char* fname, size_t fnl) {
    for (int i = 0; i < lf_nflds; i++)
        if (!strcmp(lf_flds[i].sname, stype) && strlen(lf_flds[i].fname) == fnl &&
            !memcmp(lf_flds[i].fname, fname, fnl)) return lf_flds[i].ftype;
    return NULL;
}

static int lf_struct_member_kind(const char* s, size_t n, size_t b, size_t e) {
    if (!lf_nsvars || !(b > 0 && s[b - 1] == '.')) return -1;
    const char* fld[8]; size_t fl[8]; int nf = 1;
    fld[0] = s + b; fl[0] = e - b;
    size_t pos = b;
    for (int guard = 0; guard < 7 && nf < 8; guard++) {
        size_t k = pos;
        while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
        if (k == 0 || s[k - 1] != '.') break;
        k--;
        while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
        size_t te = k;
        while (k > 0 && lf_idch(s[k - 1])) k--;
        if (k == te) break;
        int isbase = (k == 0 || s[k - 1] != '.');
        if (isbase) {
            const char* base = s + k; size_t bl = te - k;
            const char* stype = NULL;
            for (int i = 0; i < lf_nsvars; i++)
                if (strlen(lf_svars[i].vname) == bl && !memcmp(lf_svars[i].vname, base, bl) &&
                    lf_svars[i].line <= (lf_cur_line ? lf_cur_line : 1000000)) {
                    if (!stype || lf_svars[i].line > 0) stype = lf_svars[i].stype;
                }
            if (!stype) return -1;
            for (int f = nf - 1; f >= 0; f--) {
                const char* ft = lf_field_type(stype, fld[f], fl[f]);
                (void)fl;
                if (!ft) return -1;
                stype = ft;
            }
            /* strip array suffix if any */
            char ty[40]; strncpy(ty, stype, sizeof ty - 1); ty[sizeof ty - 1] = 0;
            size_t tl = strlen(ty);
            if (!strncmp(ty, "float", 5) || !strncmp(ty, "vec", 3) || !strncmp(ty, "mat", 3) ||
                !strncmp(ty, "packed_float", 12) || !strncmp(ty, "double", 6)) return 1;
            if (!strncmp(ty, "int", 3) || !strncmp(ty, "uint", 4) || !strncmp(ty, "uchar", 5) ||
                !strncmp(ty, "ushort", 6) || !strncmp(ty, "ivec", 4) || !strncmp(ty, "uvec", 4) ||
                !strncmp(ty, "bool", 4)) return 0;
            (void)tl;
            return -1;
        }
        fld[nf] = s + k; fl[nf] = te - k; nf++;
        pos = k;
    }
    return -1;
}

/* 1 = float-typed identifier/field, 0 = integer-typed, -1 = unknown */
static int lf_tok_float_kind(const char* s, size_t n, size_t b, size_t e) {
    int is_field = (b > 0 && s[b - 1] == '.');
    if (is_field) {
        int mk = lf_struct_member_kind(s, n, b, e);
        if (mk >= 0) return mk;
        /* try to resolve base variable of a member chain */
        size_t pos = b;
        while (pos > 0) {
            size_t k = pos;
            while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
            if (k == 0 || s[k - 1] != '.') break;
            k--;
            while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
            size_t te = k;
            while (k > 0 && lf_idch(s[k - 1])) k--;
            if (k == te) break;              /* base is parenthesized expr/call */
            pos = k;
            if (pos == 0 || s[pos - 1] != '.') {
                size_t bl = te - pos;
                if (lf_is_fvar_here(s + pos, bl)) return 1;
                int bk = lf_var_kind(s + pos, bl);
                if (bk >= 1 && bk <= 3) return 0;
                break;
            }
        }
    }
    if (lf_is_fvar_here(s + b, e - b)) return 1;
    int k = lf_var_kind(s + b, e - b);
    if (k >= 1 && k <= 3) return 0;
    if (lf_is_uf(s + b, e - b)) return 0;
    return -1;
}

static int lf_is_float_func(const char* s, size_t n) {
    static const char* const fn[] = {
        "dot","length","distance","cross","normalize","xs_normalize","safe_normalize",
        "mix","clamp","min","max","abs","fabs","sqrt","sqrtf","pow","powf","exp","expf",
        "log","logf","log2","floor","ceil","round","fract","mod","modf","saturate","smoothstep",
        "step","sin","sinf","cos","cosf","tan","tanf","asin","acos","atan","atan2","radians",
        "degrees","sign","compatible_mod","safe_mod","invert_sqrt","square","length_squared",
        "distance_squared","reflect","refract","faceforward","transpose","inverse","determinant",
        "utility_tx_fetch","utility_tx_sample","utility_tx_sample_lut","texture","textureLod",
        "texelFetch","imageLoad","intBitsToFloat","uintBitsToFloat",
        "isnan","isinf"
    };
    for (unsigned i = 0; i < sizeof fn / sizeof fn[0]; i++)
        if (strlen(fn[i]) == n && !memcmp(s, fn[i], n)) return 1;
    if (n == 5 && !memcmp(s, "float", 5)) return 1;
    if (n == 6 && !memcmp(s, "double", 6)) return 1;
    if (n == 4 && !memcmp(s, "half", 4)) return 1;
    if (n >= 4 && !memcmp(s, "vec", 3)) {
        for (size_t i = 3; i < n; i++) if (s[i] < '0' || s[i] > '9') return 0;
        return 1;
    }
    if (n >= 4 && !memcmp(s, "mat", 3)) {
        for (size_t i = 3; i < n; i++) if (s[i] < '0' || s[i] > '9') return 0;
        return 1;
    }
    if (n >= 6 && !memcmp(s, "float", 5)) {
        int any = 0;
        for (size_t i = 5; i < n; i++) {
            if (s[i] == 'x') continue;
            if (s[i] < '0' || s[i] > '9') return 0;
            any = 1;
        }
        return any;
    }
    if (n >= 7 && !memcmp(s, "double", 6)) {
        int any = 0;
        for (size_t i = 6; i < n; i++) {
            if (s[i] == 'x') continue;
            if (s[i] < '0' || s[i] > '9') return 0;
            any = 1;
        }
        return any;
    }
    return 0;
}

/* signed integer type names (exclude uint/uvec/ushort/uchar) */
static int lf_is_signed_int_type_token(const char* s, size_t n) {
    static const char* const base[] = { "int", "ivec", "short", "char" };
    for (unsigned q = 0; q < sizeof base / sizeof base[0]; q++) {
        size_t bl = strlen(base[q]);
        if (n == bl && !memcmp(s, base[q], bl)) return 1;
        if (n == bl + 1 && !memcmp(s, base[q], bl) && s[bl] >= '2' && s[bl] <= '4') return 1;
    }
    return 0;
}

/* int/uint/bool scalar/vector type names (including aliases like int2/uint3) */
static int lf_is_int_type_token(const char* s, size_t n) {
    static const char* const base[] = { "int", "uint", "bool", "ivec", "uvec", "bvec",
                                        "short", "ushort", "char", "uchar" };
    for (unsigned q = 0; q < sizeof base / sizeof base[0]; q++) {
        size_t bl = strlen(base[q]);
        if (n == bl && !memcmp(s, base[q], bl)) return 1;
        if (n == bl + 1 && !memcmp(s, base[q], bl) && s[bl] >= '2' && s[bl] <= '4') return 1;
    }
    return 0;
}

static int lf_upper_macro_tok(const char* s, size_t n) {
    if (!n) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

static int lf_operand_float_fwd_type(const char* s, size_t n, size_t p);

static int lf_operand_float_bwd(const char* s, size_t n, size_t end) {
    size_t z = end;
    while (z > 0 && (s[z - 1] == ' ' || s[z - 1] == '\t')) z--;
    if (z == 0) return -1;
    while (z > 0 && s[z - 1] == ']') {
        int depth = 0;
        size_t b = z;
        while (b > 0) {
            char c = s[--b];
            if (c == ']') depth++;
            else if (c == '[' && --depth == 0) break;
        }
        if (depth != 0) return -1;
        z = b;
        while (z > 0 && (s[z - 1] == ' ' || s[z - 1] == '\t')) z--;
        if (z == 0) return -1;
    }
    if (s[z - 1] == ')') {
        int depth = 0;
        size_t b = z;
        int found = 0;
        while (b > 0) {
            char c = s[--b];
            if (c == ')') depth++;
            else if (c == '(') { if (--depth == 0) { found = 1; break; } }
        }
        if (found) {
            size_t e = b;
            while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
            size_t f = e;
            while (f > 0 && lf_idch(s[f - 1])) f--;
            if (e > f) {
                if (lf_is_float_func(s + f, e - f)) return 1;
                if (lf_is_intfunc(s + f, e - f)) return 0;
                if (lf_is_int_type_token(s + f, e - f)) return 0;
                if (e - f == 14 && !memcmp(s + f, "floatBitsToInt", 14)) return 0;
                if (e - f == 15 && !memcmp(s + f, "floatBitsToUint", 15)) return 0;
                return -1;   /* unknown function call type */
            }
            /* parenthesized expression: inspect first token inside */
            return lf_operand_float_fwd_type(s, n, b + 1);
        }
        return -1;
    }
    if ((lf_digit(s[z - 1]) || s[z - 1] == '.' || s[z - 1] == 'f' || s[z - 1] == 'F') &&
        !(z >= 2 && (lf_alpha(s[z - 2]) || s[z - 2] == '_'))) {
        size_t st = z; int fl = 0;
        while (st > 0) {
            char c = s[st - 1];
            if (lf_digit(c) || c == '.' || c == 'e' || c == 'E' || c == 'f' || c == 'F') {
                if (c == '.' || c == 'e' || c == 'E' || c == 'f' || c == 'F') fl = 1;
                st--;
            } else if ((c == '+' || c == '-') && st >= 2 && (s[st - 2] == 'e' || s[st - 2] == 'E')) st--;
            else break;
        }
        if (st > 0 && (s[st - 1] == '-' || s[st - 1] == '+')) {
            size_t b = st - 1;
            if (b == 0 || !lf_idch(s[b - 1])) st = b;
        }
        (void)n;
        return fl;
    }
    if (z > 0 && lf_idch(s[z - 1])) {
        size_t be = z;
        for (;;) {
            size_t e = be;
            while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
            size_t b = e;
            while (b > 0 && lf_idch(s[b - 1])) b--;
            if (b == e) break;
            size_t d = b;
            while (d > 0 && (s[d - 1] == ' ' || s[d - 1] == '\t')) d--;
            if (d > 0 && s[d - 1] == '.') {
                int fkind = lf_tok_float_kind(s, n, b, e);
                if (fkind == 1) return 1;
                if (fkind == 0) return 0;
                be = d - 1; continue;
            }
            if (lf_is_intmacro(s + b, e - b)) return 0;
            if (lf_is_fvar_here(s + b, e - b)) return 1;
            int k = lf_var_kind(s + b, e - b);
            if (k >= 1 && k <= 3) return 0;
            if (lf_upper_macro_tok(s + b, e - b)) return 1;
            if (lf_is_intfunc(s + b, e - b)) return 0;
            if (lf_is_float_func(s + b, e - b)) return 1;
            break;
        }
    }
    return -1;
}

static int lf_operand_float_fwd_type(const char* s, size_t n, size_t p) {
    while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
    if (p < n && (s[p] == '-' || s[p] == '+')) p++;
    if (p >= n) return -1;
    if (lf_digit(s[p]) || s[p] == '.') {
        int fl = 0;
        while (p < n) {
            char c = s[p];
            if (lf_digit(c) || c == '.') { if (c == '.') fl = 1; p++; }
            else if (c == 'e' || c == 'E' || c == 'f' || c == 'F') { fl = 1; p++; }
            else break;
        }
        return fl;
    }
    if (lf_alpha(s[p])) {
        size_t q = p;
        while (q < n && lf_idch(s[q])) q++;
        size_t nl = q - p;
        if (lf_is_intmacro(s + p, nl)) return 0;
        if (lf_is_fvar_here(s + p, nl)) return 1;
        int k = lf_var_kind(s + p, nl);
        if (k >= 1 && k <= 3) return 0;
        if (lf_upper_macro_tok(s + p, nl)) return 1;
        if (lf_is_intfunc(s + p, nl)) return 0;
        if (lf_is_int_type_token(s + p, nl)) return 0;
        if (lf_is_float_func(s + p, nl)) return 1;
        return -1;
    }
    return -1;
}

static int lf_operand_float_fwd(const char* s, size_t n, size_t p) {
    return lf_operand_float_fwd_type(s, n, p);
}

static int lf_arith_other_float(const char* s, size_t n, size_t start, size_t end) {
    size_t p = start;
    while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
    if (p > 0) {
        if (p >= 2 && s[p - 1] == '=' &&
            (s[p - 2] == '+' || s[p - 2] == '-' || s[p - 2] == '*' || s[p - 2] == '/'))
            return lf_operand_float_bwd(s, n, p - 2);
        char c = s[p - 1];
        int is_op = 0;
        if (c == '*' || c == '/') is_op = 1;
        else if (c == '+' || c == '-') {
            if (!(p >= 2 && s[p - 2] == c)) {
                size_t b = p - 2;
                while (b > 0 && (s[b] == ' ' || s[b] == '\t')) b--;
                if (p >= 2 && (lf_idch(s[b]) || s[b] == ')' || s[b] == ']' || s[b] == '.')) is_op = 1;
            }
        }
        if (is_op) return lf_operand_float_bwd(s, n, p - 1);
    }
    size_t q = end;
    while (q < n && (s[q] == ' ' || s[q] == '\t')) q++;
    if (q < n) {
        char c = s[q];
        int is_op = 0;
        if (c == '*' || c == '/') is_op = 1;
        else if (c == '+' || c == '-') {
            if (!(q + 1 < n && s[q + 1] == c) && !(q + 1 < n && s[q + 1] == '=')) is_op = 1;
        }
        if (is_op) return lf_operand_float_fwd(s, n, q + 1);
    }
    return -1;
}
/* If token starts/ends inside a comparison, return 1 if the other operand is
 * float, 0 if the other operand is int, -1 if not in a comparison. */
static int lf_cmp_other_float(const char* s, size_t n, size_t start, size_t end) {
    size_t p = start;
    while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
    size_t op = 0;
    if (p >= 2 && ((s[p - 2] == '=' && s[p - 1] == '=') ||
                   (s[p - 2] == '!' && s[p - 1] == '=') ||
                   (s[p - 2] == '<' && s[p - 1] == '=') ||
                   (s[p - 2] == '>' && s[p - 1] == '='))) op = p - 2;
    else if (p >= 1 && (s[p - 1] == '<' || s[p - 1] == '>')) {
        if (!(p >= 2 && s[p - 2] == s[p - 1])) op = p - 1;
    }
    if (op) return lf_operand_float_bwd(s, n, op);
    size_t q = end;
    while (q < n && (s[q] == ' ' || s[q] == '\t')) q++;
    size_t oplen = 0;
    if (q + 1 < n && ((s[q] == '=' && s[q + 1] == '=') ||
                      (s[q] == '!' && s[q + 1] == '=') ||
                      (s[q] == '<' && s[q + 1] == '=') ||
                      (s[q] == '>' && s[q + 1] == '='))) oplen = 2;
    else if (q < n && (s[q] == '<' || s[q] == '>')) {
        if (!(q + 1 < n && s[q + 1] == s[q])) oplen = 1;
    }
    if (oplen) return lf_operand_float_fwd(s, n, q + oplen);
    return -1;
}

/* advance past .member / [index] chains attached to an identifier */
static size_t lf_expr_end(const char* s, size_t n, size_t e) {
    for (;;) {
        size_t k = e;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < n && s[k] == '.') {
            k++;
            while (k < n && lf_idch(s[k])) k++;
            e = k;
            continue;
        }
        if (k < n && s[k] == '[') {
            int depth = 0; size_t m = k;
            for (; m < n; m++) {
                if (s[m] == '[') depth++;
                else if (s[m] == ']' && --depth == 0) { m++; break; }
            }
            if (depth == 0) { e = m; continue; }
        }
        break;
    }
    return e;
}

static int lf_prefix_access(const char* s, size_t i) {
    while (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t')) i--;
    return i > 0 && (s[i - 1] == '.' || (i > 1 && s[i - 1] == '>' && s[i - 2] == '-'));
}

static int lf_assign_target(const char* s, size_t n, size_t j) {
    while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
    if (j >= n) return 0;
    if (s[j] == '=' && !(j + 1 < n && s[j + 1] == '=')) return 1;
    if (strchr("+-*/%&|^", s[j]) && j + 1 < n && s[j + 1] == '=') return 1;
    if ((s[j] == '+' || s[j] == '-') && j + 1 < n && s[j + 1] == s[j]) return 1;
    return 0;
}

static int lf_line_start(const char* s, size_t i) {
    while (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t')) i--;
    return i == 0;
}

static int lf_uint_decl_line(const char* s, size_t n) {
    size_t k = 0;
    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
    size_t a = k;
    while (k < n && lf_idch(s[k])) k++;
    size_t l = k - a;
    if (l != 4 && l != 8) return 0;
    if (l == 4 && memcmp(s + a, "uint", 4)) return 0;
    if (l == 8 && memcmp(s + a, "uint32_t", 8)) return 0;
    return k < n && (s[k] == ' ' || s[k] == '\t');
}

/* preceding identifier before s[i] (skipping spaces/tabs) */
static int lf_after_kw(const char* s, size_t i, const char* kw) {
    size_t k = i;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    size_t e = k;
    while (k > 0 && lf_idch(s[k - 1])) k--;
    size_t l = strlen(kw);
    return e - k == l && !memcmp(s + k, kw, l);
}

static int lf_binop_adjacent(const char* s, size_t n, size_t i, size_t j) {
    size_t k = i;
    while (k > 0 && (s[k-1] == ' ' || s[k-1] == '\t')) k--;
    if (k > 0) {
        char c = s[k-1];
        if (strchr("<>+-*/%&|^", c)) return 1;      /* include <<, >> si bit ops */
        if (c == '=') return 1;                      /* =, ==, !=, <=, >= */
    }
    k = j;
    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
    if (k < n) {
        char c = s[k];
        if (strchr("<>+-*/%&|^", c)) return 1;
        if (c == '=' && k + 1 < n && s[k+1] == '=') return 1;
        if (c == '!' && k + 1 < n && s[k+1] == '=') return 1;
    }
    return 0;
}

static int lf_line_has_vectype(const char* s, size_t n) {
    for (size_t i = 0; i < n; ) {
        if (!lf_alpha(s[i])) { i++; continue; }
        size_t j = i;
        while (j < n && lf_idch(s[j])) j++;
        if (lf_is_vectype_token(s + i, j - i)) return 1;
        i = j;
    }
    return 0;
}

static int lf_bad_float_op(const char* s, size_t n, size_t i, size_t j) {
    size_t k = i;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    if (k > 0) {
        char c = s[k - 1];
        if (c == '%' || c == '^') return 1;
        if ((c == '&' || c == '|') && !(k >= 2 && s[k - 2] == c)) return 1;
        if ((c == '<' || c == '>') && k >= 2 && s[k - 2] == c) return 1;
        if (c == '=' && k >= 2) {
            char p = s[k - 2];
            if (p == '&' || p == '|' || p == '^') return 1;
            if ((p == '<' || p == '>') && k >= 3 && s[k - 3] == p) return 1;
        }
    }
    k = j;
    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
    if (k < n) {
        char c = s[k];
        if (c == '%' || c == '^') return 1;
        if ((c == '&' || c == '|') && !(k + 1 < n && s[k + 1] == c)) return 1;
        if ((c == '<' || c == '>') && k + 1 < n && s[k + 1] == c) return 1;
    }
    return 0;
}

static int lf_ternary_adjacent(const char* s, size_t n, size_t i, size_t j) {
    (void)j;
    size_t k = i;
    while (k > 0 && (s[k-1] == ' ' || s[k-1] == '\t')) k--;
    return k > 0 && (s[k-1] == '?' || s[k-1] == ':');
}

static int lf_uint_ctx_cmp_ok(const char* s, size_t n, size_t start, size_t end, int ctx) {
    (void)n;
    if (!(ctx & LF_CMP)) return 0;
    int of = lf_cmp_other_float(s, n, start, end);
    return of != 1;
}

static int lf_has_uintish(const char* s, size_t n) {
    for (size_t i = 0; i < n; ) {
        if (!lf_alpha(s[i])) { i++; continue; }
        size_t j = i;
        while (j < n && lf_idch(s[j])) j++;
        size_t wl = j - i;
        if (lf_is_umac(s + i, wl)) return 1;
        size_t k = j;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < n && s[k] == '(') {
            for (int z = 0; z < lf_nifn; z++)
                if (lf_ifnkind[z] == 2 && strlen(lf_ifn[z]) == wl && !memcmp(lf_ifn[z], s + i, wl))
                    return 1;
        }
        i = j;
    }
    for (int u = 0; u < lf_nusamp; u++) {
        size_t ul = strlen(lf_usamp[u]);
        for (size_t i = 0; i + ul <= n; i++) {
            if (memcmp(s + i, lf_usamp[u], ul)) continue;
            if (i && lf_idch(s[i - 1])) continue;
            if (i + ul < n && lf_idch(s[i + ul])) continue;
            return 1;
        }
    }
    static const char* const ubi[] = {
        "gl_GlobalInvocationID", "gl_LocalInvocationID", "gl_WorkGroupID",
        "gl_NumWorkGroups", "gl_WorkGroupSize",
        "gl_GlobalInvocationIndex", "gl_LocalInvocationIndex"
    };
    for (unsigned u = 0; u < sizeof ubi / sizeof ubi[0]; u++) {
        size_t ul = strlen(ubi[u]);
        for (size_t i = 0; i + ul <= n; i++) {
            if (memcmp(s + i, ubi[u], ul)) continue;
            if (i && lf_idch(s[i - 1])) continue;
            if (i + ul < n && lf_idch(s[i + ul])) continue;
            return 1;
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (i + 4 <= n && !memcmp(s + i, "uint", 4) && (i == 0 || !lf_idch(s[i - 1]))) return 1;
        if (i + 4 <= n && !memcmp(s + i, "uvec", 4) && (i == 0 || !lf_idch(s[i - 1]))) return 1;
        if (i > 0 && (s[i] == 'u' || s[i] == 'U') && lf_digit(s[i - 1])) return 1;
    }
    return 0;
}

static int lf_line_type_mask(const char* s, size_t n) {
    int mask = 0;
    for (size_t i = 0; i < n; ) {
        if (!lf_alpha(s[i])) { i++; continue; }
        size_t j = i;
        while (j < n && lf_idch(s[j])) j++;
        int k = lf_var_kind_line(s + i, j - i);
        int is_field = i > 0 && s[i - 1] == '.';
        if (is_field && lf_is_uf(s + i, j - i)) mask |= 2;
        else if (k == 1) mask |= 1;
        else if (k == 2) mask |= 2;
        else if (k == 3) mask |= 1;
        i = j;
    }
    return mask;
}

static int lf_unary_sign_before(const char* s, size_t i) {
    size_t k = i;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    if (k == 0) return 0;
    if (s[k - 1] != '-' && s[k - 1] != '+') return 0;
    k--;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    if (k == 0) return 1;
    char c = s[k - 1];
    if (strchr("=(,[{?:;+-*/%&|^<>!", c)) return 1;
    size_t e = k;
    while (k > 0 && lf_idch(s[k - 1])) k--;
    size_t l = e - k;
    return (l == 6 && !memcmp(s + k, "return", 6)) || (l == 4 && !memcmp(s + k, "case", 4));
}

static int lf_preceded_by_cast(const char* s, size_t i) {
    size_t k = i;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    if (k == 0 || s[k - 1] != '(') return 0;
    k--;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    size_t e = k;
    while (k > 0 && lf_idch(s[k - 1])) k--;
    size_t l = e - k;
    if (!l) return 0;
    static const char* const tys[] = { "int","uint","float","bool","double",
        "uchar","ushort","int32_t","uint32_t","half" };
    for (unsigned q = 0; q < sizeof tys / sizeof tys[0]; q++)
        if (strlen(tys[q]) == l && !memcmp(s + k, tys[q], l)) return 1;
    return 0;
}

/* True only when token [i,j) is the entire argument of a preceding cast like
 * float(x). In float(x + 0.5f) the inner binary op still needs int promotion. */
static int lf_inside_direct_cast(const char* s, size_t n, size_t i, size_t j) {
    if (!lf_preceded_by_cast(s, i)) return 0;
    size_t k = lf_expr_end(s, n, j);
    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
    return k < n && s[k] == ')';
}

static int lf_preceded_by_float_cast(const char* s, size_t i) {
    size_t k = i;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    if (k == 0 || s[k - 1] != '(') return 0;
    k--;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    return k >= 5 && !memcmp(s + k - 5, "float", 5)
        && (k == 5 || !lf_idch(s[k - 6]));
}

static __thread int lf_allow_fb = 1;
static __thread unsigned lf_dbg_sh;

/* copies line s[0..n) into b, promoting integer literals, macros and int-vars to float or uint. Returns 1 if changed. */
static int lf_is_func_header(const char* s, size_t n) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i >= n || !lf_alpha(s[i])) return 0;
    size_t first = i;
    while (i < n && lf_idch(s[i])) i++;
    size_t fl = i - first;
    static const char* const bad[] = { "return","if","else","for","while","switch","case",
        "discard","break","continue","do" };
    for (unsigned k = 0; k < sizeof bad / sizeof bad[0]; k++)
        if (fl == strlen(bad[k]) && !memcmp(s + first, bad[k], fl)) return 0;
    int words = 0;
    int found_paren = 0;
    for (;;) {
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= n) return 0;
        if (s[i] == '(') { found_paren = 1; break; }
        if (s[i] == '*' || s[i] == '&') { i++; continue; }
        if (!lf_alpha(s[i])) return 0;
        while (i < n && lf_idch(s[i])) i++;
        words++;
    }
    if (!found_paren || words < 1) return 0;
    /* A one-line function definition with a body after '{' is not merely a
     * header: keep it eligible for per-line literal/call promotion. */
    for (size_t k = i; k < n; k++) {
        if (s[k] == '{') {
            size_t z = k + 1;
            while (z < n && (s[z] == ' ' || s[z] == '\t' || s[z] == '\r')) z++;
            if (z < n && s[z] != '\n' && s[z] != '/' && s[z] != '}')
                return 0;
            return 1;
        }
        if (s[k] == ';') return 1;
    }
    return 1;
}

static int lf_line_begins_type(const char* s, size_t n, const char* typ) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    static const char* const quals[] = { "const", "constexpr", "highp", "mediump", "lowp",
        "flat", "smooth", "noperspective", "in", "out", "inout", "volatile", "coherent",
        "restrict", "readonly", "writeonly", "uniform" };
    for (;;) {
        int adv = 0;
        for (unsigned q = 0; q < sizeof quals / sizeof quals[0]; q++) {
            size_t ql = strlen(quals[q]);
            if (i + ql <= n && !memcmp(s + i, quals[q], ql) &&
                (i + ql == n || !lf_idch(s[i + ql]))) {
                i += ql;
                while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
                adv = 1; break;
            }
        }
        if (!adv) break;
    }
    size_t tl = strlen(typ);
    if (i + tl > n || memcmp(s + i, typ, tl)) return 0;
    if (i + tl < n && lf_idch(s[i + tl])) return 0;
    return 1;
}
static int lf_line_starts_kw(const char* s, size_t n, const char* kw) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    size_t kl = strlen(kw);
    if (i + kl > n || memcmp(s + i, kw, kl)) return 0;
    return i + kl == n || !lf_idch(s[i + kl]);
}
static int lf_range_has_uintish(const char* s, size_t n) {
    if (lf_has_uintish(s, n)) return 1;
    for (size_t i = 0; i < n; ) {
        if (!lf_alpha(s[i])) { i++; continue; }
        size_t j = i; while (j < n && lf_idch(s[j])) j++;
        int k = lf_var_kind(s + i, j - i);
        if (k == 2) return 1;
        i = j;
    }
    return 0;
}

/* True when the whole range is an unsigned-integer expression: uint literals,
 * known uint variables/macros, uint casts, parentheses and integer operators.
 * Used to wrap a uint RHS assigned to a float target in float(...). */
static int lf_range_pure_uintish(const char* s, size_t n) {
    int any = 0, depth = 0;
    for (size_t i = 0; i < n; ) {
        char c = s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { i++; continue; }
        if (lf_digit(c)) {
            size_t j = i;
            if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
                j = i + 2;
                while (j < n && (lf_digit(s[j]) || (s[j] >= 'a' && s[j] <= 'f') ||
                                 (s[j] >= 'A' && s[j] <= 'F'))) j++;
            } else {
                while (j < n && lf_digit(s[j])) j++;
                if (j < n && (s[j] == '.' || s[j] == 'e' || s[j] == 'E' ||
                              s[j] == 'f' || s[j] == 'F')) return 0;
            }
            if (j >= n || (s[j] != 'u' && s[j] != 'U')) return 0;
            j++;
            any = 1; i = j; continue;
        }
        if (lf_alpha(c) || c == '_') {
            size_t j = i;
            while (j < n && lf_idch(s[j])) j++;
            size_t l = j - i;
            size_t k = j;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k < n && s[k] == '(') {
                if (l == 4 && !memcmp(s + i, "uint", 4)) { any = 1; i = j; continue; }
                return 0;
            }
            if (!(lf_is_umac(s + i, l) || lf_var_kind_line(s + i, l) == 2)) return 0;
            any = 1; i = j; continue;
        }
        if (c == '(') { depth++; i++; continue; }
        if (c == ')') { if (depth <= 0) return 0; depth--; i++; continue; }
        if (strchr("+-*/%&|^~<>=", c)) { i++; continue; }
        return 0;
    }
    return any && depth == 0;
}

static __thread int lf_ctx_ret_kind = -1;

static int lf_ret_kind_at(const char** ls, size_t* ll, int idx) {
    for (int q = idx; q >= 0 && q >= idx - 400; q--) {
        const char* l = ls[q];
        size_t L = ll[q];
        if (!L) continue;
        if (l[0] == ' ' || l[0] == '\t' || l[0] == '/' || l[0] == '#' ||
            l[0] == '\n' || l[0] == '\r' || l[0] == '}' || l[0] == '{') continue;
        size_t p = 0;
        char first[64]; size_t fl = 0;
        int got_type = 0;
        while (p < L) {
            while (p < L && (l[p] == ' ' || l[p] == '\t')) p++;
            size_t q0 = p;
            while (p < L && lf_idch(l[p])) p++;
            size_t wl = p - q0;
            if (!wl) break;
            char w[64];
            if (wl >= sizeof w) wl = sizeof w - 1;
            memcpy(w, l + q0, wl); w[wl] = 0;
            static const char* const quals[] = { "static","inline","const","constexpr",
                "highp","mediump","lowp","flat","in","out","inout","uniform","shared",
                "coherent","readonly","writeonly","restrict","volatile","smooth","noperspective" };
            int isq = 0;
            for (unsigned t = 0; t < sizeof quals / sizeof quals[0]; t++)
                if (!strcmp(w, quals[t])) { isq = 1; break; }
            if (isq) continue;
            strncpy(first, w, sizeof first - 1); first[sizeof first - 1] = 0;
            fl = strlen(first);
            got_type = 1;
            break;
        }
        if (!got_type) continue;
        static const char* const kw[] = { "if","for","while","switch","return","else","struct",
            "using","do","break","continue","discard","case","default" };
        int is_kw = 0;
        for (unsigned t = 0; t < sizeof kw / sizeof kw[0]; t++)
            if (!strcmp(first, kw[t])) { is_kw = 1; break; }
        if (is_kw) continue;
        /* must look like a function header */
        if (!strchr(l, '(')) continue;
        /* skip prototypes ending with ; */
        if (!strchr(l, '{')) {
            size_t z = L;
            while (z > 0 && (l[z-1] == ' ' || l[z-1] == '\t' || l[z-1] == '\r')) z--;
            if (z > 0 && l[z-1] == ';') continue;
        }
        (void)fl;
        if (!strncmp(first, "uint", 4) || !strncmp(first, "uvec", 4) ||
            !strncmp(first, "uchar", 5) || !strncmp(first, "ushort", 6) ||
            !strncmp(first, "usampler", 8) || !strncmp(first, "uimage", 6)) return 1;
        if (!strncmp(first, "float", 5) || !strcmp(first, "double") || !strcmp(first, "half") ||
            (!strncmp(first, "vec", 3) && first[3]) || !strncmp(first, "mat", 3) ||
            !strncmp(first, "dvec", 4)) return 2;
        if (!strncmp(first, "bool", 4) || !strncmp(first, "bvec", 4)) return 4;
        if (!strcmp(first, "void") || !strncmp(first, "int", 3) || !strncmp(first, "ivec", 4)) return 0;
        return 3;
    }
    return -1;
}

static int lf_line_has_float_ctx(const char* s, size_t n) {
    for (size_t i = 0; i < n; ) {
        char c = s[i];
        if (lf_digit(c) || (c == '.' && i + 1 < n && lf_digit(s[i+1]))) {
            size_t j = i;
            while (j < n && (lf_digit(s[j]) || s[j] == '.')) j++;
            if (j < n && (s[j] == 'f' || s[j] == 'F')) return 1;
            if (memchr(s + i, '.', j - i)) return 1;
            i = j; continue;
        }
        if (!lf_alpha(c)) { i++; continue; }
        size_t j = i; while (j < n && lf_idch(s[j])) j++;
        size_t l = j - i;
        if ((l == 5 && !memcmp(s + i, "float", 5)) ||
            (l == 6 && !memcmp(s + i, "double", 6)) ||
            (l == 4 && !memcmp(s + i, "half", 4)) ||
            (l >= 4 && !memcmp(s + i, "vec", 3) && s[i+3] >= '2' && s[i+3] <= '4') ||
            (l >= 4 && !memcmp(s + i, "mat", 3) && s[i+3] >= '2' && s[i+3] <= '4') ||
            lf_is_float_func(s + i, l)) return 1;
        if (lf_tok_float_kind(s, n, i, j) == 1) return 1;
        i = j;
    }
    return 0;
}

static int lf_inside_uint_ctor(const char* s, size_t n, size_t pos) {
    int depth = 0;
    for (size_t k = pos; k > 0; ) {
        k--;
        if (s[k] == ')') depth++;
        else if (s[k] == '(') {
            if (depth > 0) { depth--; continue; }
            size_t e = k;
            while (e > 0 && (s[e-1] == ' ' || s[e-1] == '\t')) e--;
            size_t b = e;
            while (b > 0 && lf_idch(s[b-1])) b--;
            size_t l = e - b;
            static const char* const ctors[] = { "uint2","uint3","uint4","uvec2","uvec3","uvec4",
                "uchar2","uchar3","uchar4","ushort2","ushort3","ushort4" };
            for (unsigned t = 0; t < sizeof ctors / sizeof ctors[0]; t++)
                if (strlen(ctors[t]) == l && !memcmp(s + b, ctors[t], l)) return 1;
            return 0;
        }
    }
    (void)n;
    return 0;
}

static int lf_call_arg_adjacent(const char* s, size_t n, size_t i, size_t j) {
    size_t k = i;
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
    if (k > 0 && (s[k - 1] == '(' || s[k - 1] == ',')) return 1;
    k = j;
    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
    if (k < n && (s[k] == ',' || s[k] == ')')) return 1;
    return 0;
}

static int lf_lit_other_known_int(const char* s, size_t n, size_t i, size_t j) {
    for (int side = 0; side < 2; side++) {
        size_t p;
        if (side == 0) {
            p = i;
            while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
            if (p == 0) continue;
            char op = s[p - 1];
            if (!strchr("+-*/%&|^<>", op)) continue;
            size_t q = p - 1;
            while (q > 0 && (s[q - 1] == ' ' || s[q - 1] == '\t')) q--;
            if (q == 0) continue;
            if (s[q - 1] == ')') {
                int depth = 0; size_t b = q;
                for (; b > 0; ) {
                    char c = s[--b];
                    if (c == ')') depth++;
                    else if (c == '(') { if (--depth == 0) break; }
                }
                if (depth == 0 && b > 0) {
                    size_t e = b;
                    while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
                    size_t f = e;
                    while (f > 0 && lf_idch(s[f - 1])) f--;
                    if (e > f && (lf_is_signed_int_type_token(s + f, e - f) ||
                                  lf_is_signed_intfunc(s + f, e - f) ||
                                  lf_is_int_builtin_result(s + f, e - f))) return 1;
                }
                continue;
            }
            if (lf_idch(s[q - 1])) {
                size_t e = q;
                while (q > 0 && lf_idch(s[q - 1])) q--;
                size_t l = e - q;
                int is_field = q > 0 && (s[q - 1] == '.' ||
                    (q > 1 && s[q - 1] == '>' && s[q - 2] == '-'));
                if (!is_field) {
                    if (lf_is_intmacro(s + q, l) || lf_is_int_builtin_result(s + q, l)) return 1;
                    if (lf_var_kind_line(s + q, l) == 1) return 1;
                    if (lf_is_signed_intfunc(s + q, l)) return 1;
                }
            } else if (lf_digit(s[q - 1])) {
                size_t e = q;
                while (q > 0 && lf_digit(s[q - 1])) q--;
                if (q < e) {
                    if (q == 0 || (s[q - 1] != 'u' && s[q - 1] != 'U')) return 1;
                }
            }
        } else {
            p = j;
            while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
            if (p >= n) continue;
            char op = s[p];
            if (!strchr("+-*/%&|^<>", op)) continue;
            p++;
            while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
            if (p >= n) continue;
            if (lf_digit(s[p])) {
                size_t e = p;
                while (e < n && lf_digit(s[e])) e++;
                if (e >= n || (s[e] != 'u' && s[e] != 'U')) return 1;
            } else if (lf_alpha(s[p])) {
                size_t e = p;
                while (e < n && lf_idch(s[e])) e++;
                size_t l = e - p;
                int is_field = p > 0 && (s[p - 1] == '.' ||
                    (p > 1 && s[p - 1] == '>' && s[p - 2] == '-'));
                if (lf_is_signed_int_type_token(s + p, l)) return 1;
                if (!is_field) {
                    if (lf_is_intmacro(s + p, l) || lf_is_int_builtin_result(s + p, l)) return 1;
                    if (lf_var_kind_line(s + p, l) == 1) return 1;
                    if (lf_is_signed_intfunc(s + p, l)) return 1;
                }
            }
        }
    }
    return 0;
}

/* Return 1 if the token [i,e) has an adjacent binary-operator operand that is
 * a known signed-int variable/macro/literal.  Avoids spurious uint() wrapping
 * of int-vs-int comparisons inside expressions that also mention uint values. */
static int lf_neighbor_signed_int(const char* s, size_t n, size_t i, size_t e) {
    size_t p = e;
    while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
    size_t op = p;
    while (p < n && strchr("+-*/%&|^<>=!", s[p])) p++;
    if (p > op) {
        while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
        if (p < n) {
            if (lf_digit(s[p])) {
                size_t q = p;
                while (q < n && lf_digit(s[q])) q++;
                if (q >= n || (s[q] != 'u' && s[q] != 'U' && s[q] != 'f' && s[q] != 'F' &&
                               s[q] != '.' && s[q] != 'e' && s[q] != 'E')) return 1;
            } else if (lf_alpha(s[p])) {
                size_t q = p;
                while (q < n && lf_idch(s[q])) q++;
                size_t l = q - p;
                if (lf_is_intmacro(s + p, l)) return 1;
                if (p == 0 || s[p - 1] != '.') {
                    int vk = lf_var_kind_line(s + p, l);
                    if (vk == 1 || vk == 3) return 1;
                }
            }
        }
    }
    p = i;
    while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
    op = p;
    while (p > 0 && strchr("+-*/%&|^<>=!", s[p - 1])) p--;
    if (p < op) {
        while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
        size_t q = p;
        if (q > 0 && lf_digit(s[q - 1])) {
            size_t t = q;
            while (t > 0 && (lf_digit(s[t - 1]) || s[t - 1] == '.')) t--;
            if (!memchr(s + t, '.', q - t)) return 1;
        } else if (q > 0 && lf_idch(s[q - 1])) {
            size_t t = q;
            while (t > 0 && lf_idch(s[t - 1])) t--;
            size_t l = q - t;
            if (lf_is_intmacro(s + t, l)) return 1;
            if (t == 0 || s[t - 1] != '.') {
                int vk = lf_var_kind_line(s + t, l);
                if (vk == 1 || vk == 3) return 1;
            }
        }
    }
    return 0;
}

/* Return 1 if [i,e) has an adjacent binary-operator operand of unsigned
 * integer type (uint variable/macro/literal). */
static int lf_neighbor_unsigned_int(const char* s, size_t n, size_t i, size_t e) {
    size_t p = e;
    while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
    size_t op = p;
    while (p < n && strchr("+-*/%&|^<>=!", s[p])) p++;
    if (p > op) {
        while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
        if (p < n) {
            if (lf_digit(s[p])) {
                size_t q = p; while (q < n && lf_digit(s[q])) q++;
                if (q < n && (s[q] == 'u' || s[q] == 'U')) return 1;
            } else if (lf_alpha(s[p])) {
                size_t q = p; while (q < n && lf_idch(s[q])) q++;
                size_t l = q - p;
                if (lf_is_umac(s + p, l)) return 1;
                if (lf_var_kind_line(s + p, l) == 2) return 1;
            }
        }
    }
    p = i;
    while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
    op = p;
    while (p > 0 && strchr("+-*/%&|^<>=!", s[p - 1])) p--;
    if (p < op) {
        while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
        size_t q = p;
        while (q > 0 && lf_idch(s[q - 1])) q--;
        size_t l = p - q;
        if (l) {
            if (lf_digit(s[q])) {
                if ((s[p - 1] == 'u' || s[p - 1] == 'U')) return 1;
            } else {
                if (lf_is_umac(s + q, l)) return 1;
                if (lf_var_kind_line(s + q, l) == 2) return 1;
            }
        }
    }
    return 0;
}

/* For token at i, if it is RHS of a simple assignment, return 1 if the LHS
 * target is known to be uint-typed; 0 if known non-uint; -1 if not assignment. */
static int lf_assign_lhs_is_uint(const char* s, size_t n, size_t i) {
    size_t p = i;
    while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t')) p--;
    if (!p || s[p - 1] != '=') return -1;
    if (p >= 2 && (s[p - 2] == '=' || s[p - 2] == '!' || s[p - 2] == '<' || s[p - 2] == '>' ||
                   s[p - 2] == '+' || s[p - 2] == '-' || s[p - 2] == '*' || s[p - 2] == '/' ||
                   s[p - 2] == '&' || s[p - 2] == '|' || s[p - 2] == '^')) return -1;
    size_t e = p - 1;
    while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
    if (!e) return -1;
    if (s[e - 1] == ']') {
        int d = 0; size_t b = e;
        for (; b > 0; ) { char c = s[--b]; if (c == ']') d++; else if (c == '[' && --d == 0) break; }
        e = b; while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
        if (!e) return -1;
    }
    if (s[e - 1] == ')' ) {
        int d = 0; size_t b = e;
        for (; b > 0; ) { char c = s[--b]; if (c == ')') d++; else if (c == '(' && --d == 0) break; }
        return -1;
    }
    size_t f = e;
    while (f > 0 && lf_idch(s[f - 1])) f--;
    if (f == e) return -1;
    if (f > 0 && s[f - 1] == '.') {
        size_t fl = e - f;
        if (lf_is_uf(s + f, fl)) return 1;
        if (fl == 1 && strchr("xyzwrgba", s[f])) return 1;
        return 0;
    }
    int vk = lf_var_kind_line(s + f, e - f);
    if (vk == 2) return 1;
    if (vk == 1 || vk == 4) return 0;
    return 0;
}

static int gl_promote_line(gl_sb* b, const char* s, size_t n, int mode) {
    int int_fix = (mode == LF_INT || mode == LF_BOOL);
    int int_fix_bool = (mode == LF_BOOL);
    if (int_fix) mode = LF_UINT;      /* don't run uint promotion; handled below */
    int ctx = mode & (LF_CMP | LF_ARITH);
    mode &= ~(LF_CMP | LF_ARITH);
    int ternary_fix = (mode == LF_TERNARY);
    if (ternary_fix) {
        int tm = lf_line_type_mask(s, n);
        mode = (lf_has_uintish(s, n) || (tm & 2)) ? LF_UINT : LF_FLOAT;
    }
    size_t i = 0;
    int changed = 0, br = 0;
      int pst[32], pd = 0, pend = 0;
    int want_u = (mode == LF_UINT || mode == LF_CALL);
    int u_decl = want_u && lf_uint_decl_line(s, n);
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i < n && s[i] == '#') { sb_put(b, s, n); return 0; }                 /* preprocessor directive */
    if (lf_is_func_header(s, n)) { sb_put(b, s, n); return 0; }
    if (int_fix) {
        /* int/bool conversion: wrap RHS of assignment/return in int(...) / bool(...) */
        const char* dst_type = int_fix_bool ? "bool" : "int";
        size_t dlen = strlen(dst_type);
        int want_ret = int_fix_bool ? 4 : 0;
        size_t eq = 0; int is_ret = 0; size_t k = i;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (lf_line_starts_kw(s, n, "return")) {
            if (lf_ctx_ret_kind >= 0 && lf_ctx_ret_kind != want_ret) { sb_put(b, s, n); return 0; }
            is_ret = 1; eq = k + 6;
        }
        /* require single-line terminated statement */
        size_t semi = n; int depth0 = 0;
        for (size_t q = 0; q < n; q++) {
            char c = s[q];
            if (c == '(' || c == '[') depth0++;
            else if (c == ')' || c == ']') { if (depth0) depth0--; }
            else if (c == ';' && depth0 == 0) { semi = q; break; }
        }
        if (semi >= n) { sb_put(b, s, n); return 0; }
        if (!is_ret) {
            if (!lf_line_begins_type(s + i, n - i, dst_type)) {
                /* also accept assignment to known target scalar variable */
                size_t q = k;
                while (q < n && s[q] == ' ') q++;
                size_t nm = q; while (q < n && lf_idch(s[q])) q++;
                int vk = lf_var_kind_line(s + nm, q - nm);
                if (vk != (int_fix_bool ? 0 : 1)) { sb_put(b, s, n); return 0; }
            }
            int depth = 0;
            for (size_t q = k; q < semi; q++) {
                char c = s[q];
                if (c == '(' || c == '[') depth++;
                else if (c == ')' || c == ']') { if (depth) depth--; }
                else if (depth == 0 && c == '=' && !(q + 1 < n && s[q + 1] == '=') &&
                         !(q > 0 && (s[q - 1] == '=' || s[q - 1] == '!' || s[q - 1] == '<' ||
                                     s[q - 1] == '>' || s[q - 1] == '+' || s[q - 1] == '-' ||
                                     s[q - 1] == '*' || s[q - 1] == '/' || s[q - 1] == '&' ||
                                     s[q - 1] == '|' || s[q - 1] == '^'))) { eq = q + 1; break; }
            }
        }
        if (eq) {
            size_t rs = eq;
            while (rs < n && (s[rs] == ' ' || s[rs] == '\t')) rs++;
            size_t re = semi;
            if (re > rs && !(rs + dlen + 1 <= re && !memcmp(s + rs, dst_type, dlen) &&
                             s[rs + dlen] == '(') &&
                (lf_range_has_uintish(s + rs, re - rs) ||
                 lf_line_has_float_ctx(s + rs, re - rs))) {
                sb_put(b, s, rs);
                sb_put(b, dst_type, dlen);
                sb_put(b, "(", 1);
                sb_put(b, s + rs, re - rs);
                sb_put(b, ")", 1);
                sb_put(b, s + re, n - re);
                return 1;
            }
        }
        sb_put(b, s, n); return 0;
    }
    int int_decl = (mode == LF_UINT && lf_line_begins_type(s + i, n - i, "int"));
    int is_ret = lf_line_starts_kw(s + i, n - i, "return");
    int tm = lf_line_type_mask(s, n);
    int has_u = lf_has_uintish(s, n) || (tm & 2);
    if (is_ret && lf_ctx_ret_kind >= 0) {
        if (mode == LF_UINT && lf_ctx_ret_kind != 1 && lf_ctx_ret_kind != 3 && !has_u) {
            sb_put(b, s, n); return 0;
        }
        if (mode == LF_FLOAT && lf_ctx_ret_kind != 2 && lf_ctx_ret_kind != 3 &&
            !lf_line_has_float_ctx(s, n)) { sb_put(b, s, n); return 0; }
    }
    if (mode == LF_FLOAT && !lf_line_has_float_ctx(s, n) &&
        !(is_ret && (lf_ctx_ret_kind == 2 || lf_ctx_ret_kind == 3))) {
        sb_put(b, s, n); return 0;
    }
    if (mode == LF_UINT) {
        if (!has_u && !is_ret) { sb_put(b, s, n); return 0; }             /* no uint context */
    }
    {
        int is_for = 0;
        for (size_t k = i; k + 3 <= n; k++) {
            if (k != i && lf_idch(s[k - 1])) continue;
            if (memcmp(s + k, "for", 3) || lf_idch(s[k + 3])) continue;
            size_t m = k + 3;
            while (m < n && (s[m] == ' ' || s[m] == '\t')) m++;
            if (m < n && s[m] == '(') { is_for = 1; break; }
        }
        if (is_for) {
            size_t fp = 0;
            for (size_t k = i; k + 3 <= n; k++) {
                if (k != i && lf_idch(s[k - 1])) continue;
                if (memcmp(s + k, "for", 3) || lf_idch(s[k + 3])) continue;
                size_t m = k + 3;
                while (m < n && (s[m] == ' ' || s[m] == '\t')) m++;
                if (m < n && s[m] == '(') { fp = m + 1; break; }
            }
            while (fp < n && (s[fp] == ' ' || s[fp] == '\t')) fp++;
            int for_int = (fp + 3 <= n && !memcmp(s + fp, "int", 3) &&
                           (fp + 3 == n || !lf_idch(s[fp + 3])));
            int for_u = (mode == LF_UINT && !for_int &&
                         (lf_has_uintish(s, n) || (lf_line_type_mask(s, n) & 2)));
            if (!for_u) { sb_put(b, s, n); return 0; }                       /* loop counters stay int */
        }
        size_t tl = 0;
        int tk = lf_type_token(s + i, &tl);
        if (tk >= 1 && tk <= 2) {
            const char* r = s + i + tl;
            while (r < s + n && (*r == ' ' || *r == '\t')) r++;
            if (r < s + n && lf_alpha(*r) && mode == LF_FLOAT) {
                sb_put(b, s, n); return 0;
            }
        }
    }
    int uctx = (mode != LF_UINT) || lf_has_uintish(s, n) || (lf_line_type_mask(s, n) & 2);
    size_t out_start = b->n;
    i = 0;
    while (i < n) {
        char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '/') { sb_put(b, s + i, n - i); break; }   /* comment */
        if (lf_alpha(c)) {                                                   /* identifier / keyword */
            size_t j = i;
            while (j < n && lf_idch(s[j])) j++;
            int is_layout = (j - i == 6 && !memcmp(s + i, "layout", 6));
            if ((mode == LF_CALL || (mode == LF_UINT && lf_has_uintish(s, n) &&
                 !(lf_line_starts_kw(s + i, n - i, "return") && lf_ctx_ret_kind == 0))) &&
                j - i == 3 && !memcmp(s + i, "int", 3) && !lf_prefix_access(s, i)) {
                size_t k = j;
                while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                if (k < n && s[k] == '(') {
                    int depth = 0; size_t m = k;
                    for (; m < n; m++) {
                        if (s[m] == '(') depth++;
                        else if (s[m] == ')' && --depth == 0) { m++; break; }
                    }
                    int okcast = (mode == LF_CALL);
                    if (depth == 0 && mode == LF_UINT) {
                        size_t p = m;
                        while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
                        if (p + 1 < n && ((s[p] == '<' && s[p+1] == '<') ||
                                          (s[p] == '>' && s[p+1] == '>') ||
                                          s[p] == '&' || s[p] == '|' || s[p] == '^')) okcast = 1;
                    }
                    if (depth == 0 && okcast) {
                        sb_put(b, "uint", 4);
                        sb_put(b, s + i + 3, m - (i + 3));
                        changed = 1; i = m; continue;
                    }
                }
            }
            if (mode == LF_FLOAT && !is_layout && !lf_prefix_access(s, i)
                && lf_is_intfunc(s + i, j - i)) {
                size_t k = j;
                while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                if (k < n && s[k] == '(') {
                    int depth = 0; size_t m = k;
                    for (; m < n; m++) {
                        if (s[m] == '(') depth++;
                        else if (s[m] == ')' && --depth == 0) { m++; break; }
                    }
                    if (depth == 0) {
                        for (;;) {
                            size_t z = m;
                            while (z < n && (s[z] == ' ' || s[z] == '\t')) z++;
                            if (z < n && s[z] == '.') {
                                z++;
                                while (z < n && lf_idch(s[z])) z++;
                                m = z;
                                continue;
                            }
                            if (z < n && s[z] == '[') {
                                int d2 = 0; size_t z2 = z;
                                for (; z2 < n; z2++) {
                                    if (s[z2] == '[') d2++;
                                    else if (s[z2] == ']' && --d2 == 0) { z2++; break; }
                                }
                                if (d2 == 0) { m = z2; continue; }
                            }
                            break;
                        }
                        int allow_if = 1;
                        if (ctx & LF_CMP) allow_if = (lf_cmp_other_float(s, n, i, m) == 1);
                        else if (ctx & LF_ARITH) allow_if = (lf_arith_other_float(s, n, i, m) == 1);
                        else allow_if = (lf_cmp_other_float(s, n, i, m) != 0);
                        if (allow_if && lf_bad_float_op(s, n, i, m)) allow_if = 0;
                        if (allow_if && !lf_preceded_by_float_cast(s, i)) {
                            int fdim = lf_intfunc_dim(s + i, j - i);
                            if (fdim) {
                                char ctor[8];
                                snprintf(ctor, sizeof ctor, "vec%d(", fdim);
                                sb_put(b, ctor, strlen(ctor));
                            } else {
                                sb_put(b, "float(", 6);
                            }
                            sb_put(b, s + i, m - i);
                            sb_put(b, ")", 1);
                            changed = 1; i = m; continue;
                        }
                    }
                }
            }
            if (!is_layout && !lf_prefix_access(s, i)) {
                int vk = lf_var_kind_line(s + i, j - i);
                int call_arg = 0;
                if (mode == LF_CALL) {
                    size_t k = i;
                    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
                    if (k > 0 && (s[k - 1] == '(' || s[k - 1] == ',')) call_arg = 1;
                }
                size_t e = lf_expr_end(s, n, j);
                int uns_nei = (mode == LF_UINT) ? lf_neighbor_unsigned_int(s, n, i, e) : 0;
                int ivdim = lf_is_ivec(s + i, j - i);
                int wrap_var = ((vk == 1 || vk == 3)
                                && (mode == LF_FLOAT || (mode == LF_UINT && (uctx || uns_nei))))
                               || ((vk == 1 || vk == 3) && mode == LF_CALL && call_arg)
                               || (ivdim != 0 && mode == LF_FLOAT);
                if (br > 0 && !(mode == LF_UINT && uns_nei)) wrap_var = 0;
                if (wrap_var && int_decl) wrap_var = 0;
                if (wrap_var && lf_inside_direct_cast(s, n, i, j)) wrap_var = 0;
                if (wrap_var && lf_is_vecvar(s + i, j - i) && !(ivdim && mode == LF_FLOAT)) wrap_var = 0;
                if (wrap_var && mode != LF_FLOAT && lf_is_fvar_here(s + i, j - i)) wrap_var = 0;
                if (wrap_var && mode == LF_FLOAT) {
                    if (lf_bad_float_op(s, n, i, j)) wrap_var = 0;
                    else if (ctx & LF_CMP) { if (lf_cmp_other_float(s, n, i, e) != 1) wrap_var = 0; }
                    else if (ctx & LF_ARITH) { if (lf_arith_other_float(s, n, i, e) != 1) wrap_var = 0; }
                    else if (lf_cmp_other_float(s, n, i, e) == 0) wrap_var = 0;
                }
                if (wrap_var && mode == LF_UINT) {
                    int lhsu = lf_assign_lhs_is_uint(s, n, i);
                    if (lhsu == 0) wrap_var = 0;
                    if (wrap_var && !uns_nei && lf_neighbor_signed_int(s, n, i, e)) wrap_var = 0;
                }
                if (wrap_var) {
                    if ((!lf_assign_target(s, n, e) || uns_nei) &&
                        (lf_binop_adjacent(s, n, i, e) || call_arg ||
                         (ternary_fix && lf_ternary_adjacent(s, n, i, e)))) {
                        if (mode == LF_FLOAT && ivdim) {
                            char open[8];
                            snprintf(open, sizeof open, "vec%d(", ivdim);
                            sb_put(b, open, strlen(open));
                        } else {
                            const char* open = mode == LF_FLOAT ? "float(" : "uint(";
                            sb_put(b, open, strlen(open));
                        }
                        sb_put(b, s + i, e - i);
                        sb_put(b, ")", 1);
                        changed = 1; i = e; continue;
                    }
                }
            }
            if (!is_layout && !lf_prefix_access(s, i) && !lf_assign_target(s, n, j)
                && !lf_inside_direct_cast(s, n, i, j) && lf_is_intmacro(s + i, j - i)) {
                int ok = (mode == LF_FLOAT)
                    ? (lf_binop_adjacent(s, n, i, j) || lf_after_kw(s, i, "return")
                       || lf_line_start(s, i) || lf_call_arg_adjacent(s, n, i, j))
                    : (mode == LF_CALL || u_decl || lf_line_start(s, i)
                       || lf_binop_adjacent(s, n, i, j)
                       || lf_call_arg_adjacent(s, n, i, j)
                       || lf_after_kw(s, i, "return"));
                if (ok && mode == LF_FLOAT) {
                    if (lf_bad_float_op(s, n, i, j)) ok = 0;
                    else if (ctx & LF_CMP) { if (lf_cmp_other_float(s, n, i, j) != 1) ok = 0; }
                    else if (ctx & LF_ARITH) { if (lf_arith_other_float(s, n, i, j) != 1) ok = 0; }
                    else if (lf_cmp_other_float(s, n, i, j) == 0) ok = 0;
                }
                if (ok && int_decl && mode == LF_UINT) ok = 0;
                if (ok) {
                    const char* open = want_u ? "uint(" : "float(";
                    sb_put(b, open, want_u ? 5 : 6);
                    sb_put(b, s + i, j - i);
                    sb_put(b, ")", 1);
                    changed = 1; i = j; continue;
                }
            }
                        sb_put(b, s + i, j - i);
            pend = 0;
            {
                static const char* const ic[] = { "ivec2","ivec3","ivec4","uvec2","uvec3","uvec4",
                                  "texelFetch","textureSize",
                                  "texelFetchOffset" };
                size_t wl = j - i;
                for (unsigned q = 0; q < sizeof ic / sizeof ic[0]; q++)
                    if (strlen(ic[q]) == wl && !memcmp(ic[q], s + i, wl)) { pend = 1; break; }
            }
            i = j;
            if (is_layout) {                                                 /* layout(...): values must remain int */
                size_t k = i;
                while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                if (k < n && s[k] == '(') {
                    int depth = 0;
                    size_t m = k;
                    for (; m < n; m++) {
                        if (s[m] == '(') depth++;
                        else if (s[m] == ')' && --depth == 0) { m++; break; }
                    }
                    sb_put(b, s + i, m - i);
                    i = m;
                }
            }
            continue;
        }
                      if (c == '(') {
            if (pd < 32) pst[pd] = pend || (pd > 0 && pst[pd - 1]);
            pd++; pend = 0;
        } else if (c == ')') {
            if (pd > 0) pd--;
            pend = 0;
        } else if (c != ' ' && c != '\t') pend = 0;
        if (c == '[') br++;
        else if (c == ']' && br > 0) br--;
        if (lf_digit(c) || (c == '.' && i + 1 < n && lf_digit(s[i + 1]))) {
            size_t j = i;
            int is_float = 0, is_hex = 0, is_u = 0;
            if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
                is_hex = 1; j = i + 2;
                while (j < n && ((s[j] >= '0' && s[j] <= '9')
                                 || (s[j] >= 'a' && s[j] <= 'f')
                                 || (s[j] >= 'A' && s[j] <= 'F'))) j++;
                if (j < n && (s[j] == 'u' || s[j] == 'U')) { is_u = 1; j++; }
            } else {
                while (j < n && lf_digit(s[j])) j++;
                if (j < n && s[j] == '.') { is_float = 1; j++; while (j < n && lf_digit(s[j])) j++; }
                if (j < n && (s[j] == 'e' || s[j] == 'E')) {
                    is_float = 1; j++;
                    if (j < n && (s[j] == '+' || s[j] == '-')) j++;
                    while (j < n && lf_digit(s[j])) j++;
                }
                if (j < n && (s[j] == 'f' || s[j] == 'F')) { is_float = 1; j++; }
                else if (j < n && (s[j] == 'u' || s[j] == 'U')) { is_u = 1; j++; }
            }
            sb_put(b, s + i, j - i);
            size_t lstart = i;
            if (i > 0 && (s[i - 1] == '-' || s[i - 1] == '+')) {
                size_t b = i - 1;
                if (b == 0 || !lf_idch(s[b - 1])) lstart = b;
            }
            int lit_ctx_ok = 1;
            if (mode == LF_FLOAT) {
                if (ctx & LF_CMP) lit_ctx_ok = (lf_cmp_other_float(s, n, lstart, j) == 1);
                else if (ctx & LF_ARITH) lit_ctx_ok = (lf_arith_other_float(s, n, lstart, j) == 1);
                else lit_ctx_ok = (lf_cmp_other_float(s, n, lstart, j) != 0);
                if (!lit_ctx_ok || lf_bad_float_op(s, n, i, j)) lit_ctx_ok = 0;
            }
            int lit_promote =
                !is_float && !is_u &&
                (br == 0 || lf_binop_adjacent(s, n, i, j) ||
                 (mode == LF_CALL)) &&
                !(pd > 0 && pd <= 32 && pst[pd - 1]) &&
                !(is_hex && !want_u) &&
                ((mode == LF_FLOAT && lit_ctx_ok) ||
                 (want_u &&
                  !(lf_unary_sign_before(s, i) && mode == LF_UINT) &&
                  !lf_lit_other_known_int(s, n, lstart, j) &&
                  (mode == LF_CALL || u_decl || lf_line_start(s, i) ||
                   lf_binop_adjacent(s, n, i, j) ||
                   lf_inside_uint_ctor(s, n, i) ||
                   lf_uint_ctx_cmp_ok(s, n, lstart, j, ctx) ||
                   (ternary_fix && lf_ternary_adjacent(s, n, i, j)) ||
                   lf_after_kw(s, i, "return"))));
            if (lit_promote) {
                if (want_u) sb_put(b, "u", 1);
                else sb_put(b, ".0", 2);
                changed = 1;
            }
            i = j;
            continue;
        }
        sb_put(b, &s[i], 1);
        i++;
    }
    if (!changed && mode == LF_UINT && lf_allow_fb && !ternary_fix && (!ctx || ctx == LF_ARITH)) {
        size_t eq = 0, semi = 0, lstart = 0;
        int depth = 0;
        for (size_t k = 0; k < n; k++) {
            char c = s[k];
            if (c == '/' && k + 1 < n && (s[k + 1] == '/' || s[k + 1] == '*')) break;
            if (c == '(' || c == '[' || c == '{') { depth++; continue; }
            if (c == ')' || c == ']' || c == '}') { if (depth) depth--; continue; }
            if (depth == 0 && c && strchr("+-*/%&|^", c) && k + 1 < n && s[k + 1] == '='
                && !(k + 2 < n && s[k + 2] == '=')) {
                if (!eq) { lstart = k; eq = k + 2; }
                k++;
                continue;
            }
            if (c == '=' && depth == 0) {
                if (k + 1 < n && s[k + 1] == '=') { k++; continue; }
                if (k > 0 && (s[k - 1] == '=' || s[k - 1] == '!' || s[k - 1] == '<' || s[k - 1] == '>'
                              || strchr("+-*/%&|^", s[k - 1]))) continue;
                if (!eq) { lstart = k; eq = k + 1; }
                continue;
            }
            if (c == ';' && depth == 0 && eq) { semi = k; break; }
        }
        int lhs_ok = u_decl;
        if (eq && !lhs_ok) {
            size_t le = lstart;
            while (le > 0 && (s[le - 1] == ' ' || s[le - 1] == '\t')) le--;
            size_t ls = le;
            while (ls > 0 && (lf_idch(s[ls - 1]) || s[ls - 1] == '.' || s[ls - 1] == ']' || s[ls - 1] == '[')) ls--;
            const char* dot = NULL;
            for (size_t k = ls; k < le; k++) if (s[k] == '.') dot = s + k;
            if (dot) {
                size_t a = (size_t)(dot - s) + 1;
                while (a < le && s[a] == ' ') a++;
                if (a < le) lhs_ok = lf_is_uf(s + a, le - a);
            } else {
                size_t nl = le - ls;
                size_t pv = ls;
                while (pv > 0 && (s[pv - 1] == ' ' || s[pv - 1] == '\t')) pv--;
                int is_decl_with_type = (pv > 0 && lf_idch(s[pv - 1]));
                lhs_ok = (!is_decl_with_type && nl && lf_var_kind(s + ls, nl) == 2 &&
                          !lf_is_vecvar(s + ls, nl));
            }
            if (!lhs_ok && le >= 2 && s[le - 2] == '.') {
                char c = s[le - 1];
                if (c == 'x' || c == 'y' || c == 'z' || c == 'w' ||
                    c == 'r' || c == 'g' || c == 'b' || c == 'a')
                    lhs_ok = 1;
            }
        }
        if (!lhs_ok) { eq = 0; }
        /* avoid wrapping RHS when LHS is known non-uint */
        if (eq) {
            size_t save = lstart;
            int lhsu = lf_assign_lhs_is_uint(s, n, eq);
            (void)save;
            if (lhsu == 0) eq = 0;
        }
        if (eq && semi == 0) {
            /* single-line statement without trailing semicolon? don't touch */
            eq = 0;
        }
        size_t rs = eq;
        while (rs < semi && (s[rs] == ' ' || s[rs] == '\t')) rs++;
        int already = (rs + 5 <= semi && !memcmp(s + rs, "uint(", 5));
        if (!already && lf_has_uintish(s + rs, semi - rs)) already = 1;
        if (eq && semi > eq + 1 && !already) {
            b->n = out_start;
            if (b->p) b->p[b->n] = 0;
            sb_put(b, s, eq);
            sb_put(b, " uint(", 6);
            sb_put(b, s + eq, semi - eq);
            sb_put(b, ")", 1);
            sb_put(b, s + semi, n - semi);
            changed = 1;
        }
    }
    if (!changed && mode == LF_FLOAT && lf_allow_fb && !ternary_fix &&
        (!ctx || ctx == LF_ARITH)) {
        size_t eq = 0, semi = 0, depth = 0;
        for (size_t k = 0; k < n; k++) {
            char c = s[k];
            if (c == '/' && k + 1 < n && (s[k + 1] == '/' || s[k + 1] == '*')) break;
            if (c == '(' || c == '[' || c == '{') { depth++; continue; }
            if (c == ')' || c == ']' || c == '}') { if (depth) depth--; continue; }
            if (depth == 0 && c == '=') {
                if (k + 1 < n && s[k + 1] == '=') { k++; continue; }
                if (k > 0 && (s[k - 1] == '=' || s[k - 1] == '!' || s[k - 1] == '<' ||
                              s[k - 1] == '>' || strchr("+-*/%&|^", s[k - 1]))) continue;
                if (!eq) eq = k + 1;
                continue;
            }
            if (depth == 0 && c == ';' && eq) { semi = k; break; }
        }
        if (eq && semi > eq) {
            size_t rs = eq;
            while (rs < semi && (s[rs] == ' ' || s[rs] == '\t')) rs++;
            size_t re = semi;
            while (re > rs && (s[re - 1] == ' ' || s[re - 1] == '\t')) re--;
            int lhs_float = lf_line_starts_kw(s + i, n - i, "return")
                                ? (lf_ctx_ret_kind == 2 || lf_ctx_ret_kind == 3)
                                : (lf_line_has_float_ctx(s, eq - 1) ||
                                   lf_line_begins_type(s + i, n - i, "float"));
            int already = (rs + 6 <= re && !memcmp(s + rs, "float(", 6));
            if (lhs_float && !already && re > rs &&
                lf_range_pure_uintish(s + rs, re - rs)) {
                b->n = out_start;
                if (b->p) b->p[b->n] = 0;
                sb_put(b, s, rs);
                sb_put(b, "float(", 6);
                sb_put(b, s + rs, re - rs);
                sb_put(b, ")", 1);
                sb_put(b, s + re, n - re);
                changed = 1;
            }
        }
    }
    return changed;
}


typedef struct { int line, mode; char name[48]; } lf_err;

/* True if the error message mentions a desktop float/vector type. Must not
 * confuse 'uvec3' with 'vec3' (older check missed mixed uvec/vec errors). */
static int lf_msg_has_float_type(const char* msg) {
    for (const char* p = msg; *p; p++) {
        if (*p != '\'') continue;
        p++;
        if (!strncmp(p, "float", 5) && !lf_idch(p[5])) return 1;
        if (!strncmp(p, "double", 6) && !lf_idch(p[6])) return 1;
        if (!strncmp(p, "half", 4) && !lf_idch(p[4])) return 1;
        if (!strncmp(p, "vec", 3) && p[3] >= '2' && p[3] <= '4' && !lf_idch(p[4])) return 1;
        if (!strncmp(p, "dvec", 4) && p[4] >= '2' && p[4] <= '4' && !lf_idch(p[5])) return 1;
        if (!strncmp(p, "mat", 3) && p[3] >= '2' && p[3] <= '4' && !lf_idch(p[4])) return 1;
        if (!strncmp(p, "dmat", 4) && p[4] >= '2' && p[4] <= '4' && !lf_idch(p[5])) return 1;
    }
    return 0;
}

static int lf_parse_log(const char* log, lf_err* er, int max) {
    int n = 0;
    for (const char* p = log; *p && n < max; p++) {
        if (!lf_digit(*p)) continue;
        if (p != log && p[-1] != '\n' && p[-1] != ' ') continue;
        const char* q = p;
        while (lf_digit(*q)) q++;
        if (*q != ':' || !lf_digit(q[1])) continue;
        int L = atoi(q + 1);
        if (L <= 0) continue;

        const char* e = strchr(p, '\n');
        size_t ml = e ? (size_t)(e - p) : strlen(p);
        char msg[256];
        if (ml >= sizeof msg) ml = sizeof msg - 1;
        memcpy(msg, p, ml); msg[ml] = 0;
        int mode = 0; char name[48] = "";
        const char* c = strstr(msg, "const variable '");
        if (c) {
            mode = LF_CONST; c += 16;
            size_t k = 0;
            while (c[k] && c[k] != '\'' && k < 47) { name[k] = c[k]; k++; }
            name[k] = 0;
        } else if (strstr(msg, "parameters of ?:")) mode = LF_TERNARY;
        else if (strstr(msg, "Switch condition and case label")) mode = LF_UINT;
        else if (strstr(msg, "No matching overload") || strstr(msg, "No matching function for call")) {
            const char* fn = strstr(msg, "function '");
            if (fn) fn += 10; else { fn = strstr(msg, "call to '"); if (fn) fn += 9; }
            if (fn) {
                size_t k = 0;
                while (fn[k] && fn[k] != '\'' && k < 47) { name[k] = fn[k]; k++; }
                name[k] = 0;
            }
            if (fn && (!strncmp(fn, "texture", 7) || !strncmp(fn, "mod", 3)
                       || !strncmp(fn, "mix", 3) || !strncmp(fn, "smoothstep", 10)
                       || !strncmp(fn, "pow", 3) || !strncmp(fn, "clamp", 5)
                       || !strncmp(fn, "utility_", 8) || !strncmp(fn, "texelFetch", 10)
                       || !strncmp(fn, "imageLoad", 9)))
                mode = LF_FLOAT;
            else
                mode = LF_CALL;
        }
        else if (strstr(msg, "Cannot compare")) {
            if (lf_msg_has_float_type(msg))
                mode = LF_FLOAT | LF_CMP;
            else mode = LF_UINT | LF_CMP;
        }
        else if (strstr(msg, "arithmetic operation") || strstr(msg, "Type mismatch in arithmetic") ||
                 strstr(msg, "Bitwise operations operands signs") ||
                 strstr(msg, "Remainder operands signs")) {
            if (lf_msg_has_float_type(msg))
                mode = LF_FLOAT | LF_ARITH;
            else mode = LF_UINT | LF_ARITH;
        }
        else if (strstr(msg, "cannot convert") || strstr(msg, "Type mismatch")) {
            char ft[32] = "", tt[32] = "";
            const char* fr = strstr(msg, "from '");
            if (fr) { fr += 6; size_t z = 0; while (fr[z] && fr[z] != '\'' && z < 31) { ft[z] = fr[z]; z++; } ft[z] = 0; }
            const char* to = strstr(msg, "to '");
            if (to) { to += 4; size_t z = 0; while (to[z] && to[z] != '\'' && z < 31) { tt[z] = to[z]; z++; } tt[z] = 0; }
            int to_u = !strncmp(tt, "uint", 4) || !strncmp(tt, "uvec", 4) || !strncmp(tt, "uchar", 5) || !strncmp(tt, "ushort", 6);
            int to_i = !strncmp(tt, "int", 3) || !strncmp(tt, "ivec", 4);
            int to_f = !strncmp(tt, "float", 5) || !strncmp(tt, "vec", 3) || !strncmp(tt, "mat", 3) || !strncmp(tt, "double", 6);
            int to_b = !strncmp(tt, "bool", 4) || !strncmp(tt, "bvec", 4);
            if (to_b) mode = LF_BOOL;
            else if (to_i) mode = LF_INT;
            else if (to_u) mode = LF_UINT;
            else if (to_f) mode = LF_FLOAT;
            else if ((strstr(msg, "'uint'") || strstr(msg, "uvec")) && !strstr(msg, "'float'")) mode = LF_UINT;
            else mode = LF_FLOAT;
        }
        if (!mode) continue;
        int dup = 0;
        for (int k = 0; k < n; k++)
            if (er[k].line == L && er[k].mode == mode && !strcmp(er[k].name, name)) dup = 1;
        if (!dup) { er[n].line = L; er[n].mode = mode; strcpy(er[n].name, name); n++; }
        p += ml ? ml - 1 : 0;
    }
    return n;
}

/* "const" dinaintea declaratiei lui `name` pe aceeasi linie */
static const char* lf_find_const(const char* s, size_t n, const char* name) {
    size_t nl = strlen(name);
    if (!nl) return NULL;
    for (size_t i = 0; i + nl <= n; i++) {
        if (memcmp(s + i, name, nl)) continue;
        if (i && lf_idch(s[i-1])) continue;
        if (i + nl < n && lf_idch(s[i + nl])) continue;
        for (size_t k = 0; k + 5 <= i; k++)
            if (!memcmp(s + k, "const", 5) && (k == 0 || !lf_idch(s[k-1])) && !lf_idch(s[k+5]))
                return s + k;
        return NULL;
    }
    return NULL;
}

static int lf_enum_member(const char* p, size_t L) {
    size_t i = 0;
    while (i < L && (p[i] == ' ' || p[i] == '\t')) i++;
    if (i >= L || !lf_alpha(p[i])) return 0;
    while (i < L && lf_idch(p[i])) i++;
    while (i < L && (p[i] == ' ' || p[i] == '\t')) i++;
    if (i >= L || p[i] != '=' || (i + 1 < L && p[i + 1] == '=')) return 0;
    for (size_t k = i; k < L; k++)
        if (p[k] == ';' || p[k] == '(') return 0;
    return 1;
}

static int lf_blank(const char* p, size_t L) {
    for (size_t i = 0; i < L; i++)
        if (p[i] != ' ' && p[i] != '\t' && p[i] != '\r') return 0;
    return 1;
}

static char lf_lastch(const char* p, size_t L) {
    size_t i = 0;
    while (i < L && (p[i] == ' ' || p[i] == '\t')) i++;
    if (i < L && p[i] == '#') return '#';
    while (L > i && (p[L-1] == ' ' || p[L-1] == '\t' || p[L-1] == '\r')) L--;
    return L > i ? p[L-1] : 0;
}

static void lf_mark_pp(const char** ls, const size_t* ll, int nl, unsigned char* ppl) {
    int in_pp = 0;
    for (int i = 0; i < nl; i++) {
        const char* l = ls[i]; size_t L = ll[i];
        size_t k = 0; while (k < L && (l[k] == ' ' || l[k] == '\t')) k++;
        int hash = k < L && l[k] == '#';
        if (in_pp || hash) {
            ppl[i] = 1;
            size_t z = L;
            while (z > 0 && (l[z-1] == '\n' || l[z-1] == '\r')) z--;
            int cont = z > 0 && l[z-1] == '\\';
            in_pp = cont;
        } else in_pp = 0;
    }
}

typedef struct { int kind[16]; int maxn; int any; } lf_pinfo;
static int lf_line_has_word(const char* s, size_t n, const char* w);
static void lf_parse_func_params(const char* text, const char* fn, lf_pinfo* pi);
static int lf_promote_call_line(const char* line, size_t L, const char* fn, const lf_pinfo* pi, gl_sb* b);

static char* gl_promote_errors(const char* text, const char* log, int next_line) {
    lf_allow_fb = 1;
    lf_scan_macros(text);
    lf_scan_intvars(text);
    lf_err er[32];
    int ne = lf_parse_log(log, er, 32);
    if (getenv("GLX_LITFIX_DEBUG"))
        fprintf(stderr, "[litfix] parse: ne=%d log='%.200s'\n", ne, log);
    if (!ne) return NULL;

    const char* d = lf_last_line_dir(text);
    int ln = 1;
    const char* body = text;
    if (d) {
        ln = atoi(d + 6);
        const char* e = strchr(d, '\n');
        body = e ? e + 1 : d + strlen(d);
    }
    int base = ln;
    int dbg = getenv("GLX_LITFIX_DEBUG") != NULL;

    /* index the lines */
    int nl = 0;
    for (const char* p = body; *p; nl++) {
        const char* e = strchr(p, '\n');
        p = e ? e + 1 : p + strlen(p);
    }
    if (getenv("GLX_LITFIX_DEBUG"))
        fprintf(stderr, "[litfix] base=%d nl=%d err_line=%d\n", base, nl, er[0].line);
    const char** ls = malloc((nl + 1) * sizeof *ls);
    size_t* ll = malloc((nl + 1) * sizeof *ll);
    unsigned char* mk = calloc(nl + 1, 1);
    unsigned char* ppl = calloc(nl + 1, 1);
    {
        int i = 0;
        for (const char* p = body; *p && i < nl; i++) {
            const char* e = strchr(p, '\n');
            ls[i] = p; ll[i] = e ? (size_t)(e - p) : strlen(p);
            p = e ? e + 1 : p + ll[i];
        }
    }

    lf_mark_pp(ls, ll, nl, ppl);
    /* mark the error line + preceding lines of the same statement */
    for (int k = 0; k < ne; k++) {
        if (!(er[k].mode & (LF_UINT | LF_FLOAT | LF_CALL | LF_TERNARY | LF_CMP | LF_ARITH | LF_INT | LF_BOOL))) continue;
        int idx = er[k].line - base;
        if (idx < 0 || idx >= nl) continue;
        int tgt = idx;
        /* Mali attributes errors inside preprocessor branches to #endif/#else:
         * point at the next real source line instead. */
        if (lf_lastch(ls[tgt], ll[tgt]) == '#' || lf_blank(ls[tgt], ll[tgt])) {
            for (int q = tgt + 1; q < nl && q <= tgt + 16; q++) {
                if (lf_lastch(ls[q], ll[q]) == '#' || lf_blank(ls[q], ll[q])) continue;
                tgt = q; break;
            }
        }
        if (next_line) {
            tgt++;
            while (tgt < nl && (ppl[tgt] || lf_blank(ls[tgt], ll[tgt]))) tgt++;
            if (tgt >= nl) continue;
        }
        if (ppl[tgt]) continue;
        mk[tgt] |= er[k].mode;
    }

    gl_sb b = { 0 };
    sb_put(&b, text, (size_t)(body - text));
    int changed = 0, carry = 0;

    for (int i = 0; i < nl; i++, ln++) {
        const char* p = ls[i];
        size_t L = ll[i];
        int mode = ppl[i] ? 0 : mk[i], ch = 0;
        const char* cs = NULL;
        for (int k = 0; k < ne; k++)
            if (!cs && er[k].mode == LF_CONST) cs = lf_find_const(p, L, er[k].name);

        if (mode & LF_UINT) carry = lf_enum_member(p, L);
        else if (carry) {
            if (lf_enum_member(p, L)) mode |= LF_UINT;
            else if (!lf_blank(p, L)) carry = 0;
        }
        size_t line_start = b.n;
        if (cs) {
            size_t a = (size_t)(cs - p), z = a + 5;
            while (z < L && (p[z] == ' ' || p[z] == '\t')) z++;
            sb_put(&b, p, a); sb_put(&b, p + z, L - z);
            ch = 1;
        } else if (mode & (LF_UINT | LF_FLOAT | LF_CALL | LF_TERNARY | LF_CMP | LF_ARITH | LF_INT | LF_BOOL)) {
            int pm = (mode & LF_BOOL) ? LF_BOOL
                   : (mode & LF_INT) ? LF_INT
                   : (mode & LF_CALL) ? LF_CALL
                   : (mode & LF_UINT) ? LF_UINT
                   : (mode & LF_FLOAT) ? LF_FLOAT : LF_TERNARY;
            pm |= (mode & (LF_CMP | LF_ARITH));
            const char* efn = NULL;
            for (int k = 0; k < ne; k++)
                if (er[k].line == ln && er[k].name[0] && (er[k].mode & LF_CALL)) {
                    efn = er[k].name; break;
                }
            lf_ctx_ret_kind = -1;
            lf_cur_line = base + i;
            { size_t z = 0; while (z < L && (p[z] == ' ' || p[z] == '\t')) z++;
              if (z + 6 <= L && !memcmp(p + z, "return", 6) &&
                  (z + 6 == L || !lf_idch(p[z + 6])))
                  lf_ctx_ret_kind = lf_ret_kind_at(ls, ll, i); }
            if (pm == LF_CALL && efn) {
                if (!lf_line_has_word(p, L, efn)) {
                    sb_put(&b, p, L);
                } else {
                    lf_pinfo pi;
                    memset(&pi, 0, sizeof pi);
                    lf_parse_func_params(text, efn, &pi);
                    gl_sb cb = { 0 };
                    if (pi.any && lf_promote_call_line(p, L, efn, &pi, &cb)) {
                        sb_put(&b, cb.p, cb.n); ch = 1; free(cb.p);
                    } else {
                        free(cb.p);
                        if (!pi.any) ch = gl_promote_line(&b, p, L, pm);
                    }
                }
            } else {
                ch = gl_promote_line(&b, p, L, pm);
            }
            lf_ctx_ret_kind = -1;
            lf_cur_line = 0;
        } else sb_put(&b, p, L);
        changed |= ch;
        if (dbg && mode) {
            if (ch) fprintf(stderr, "[litfix] sh=%u line %d mode=%d -> %s\n", lf_dbg_sh, ln, mode, b.p + line_start);
            else    fprintf(stderr, "[litfix] sh=%u line %d mode=%d unchanged: %.*s\n", lf_dbg_sh, ln, mode, (int)L, p);
        }
        if (p[L] == '\n') sb_put(&b, "\n", 1);
    }

    if (dbg && !changed) {
        for (int k = 0; k < ne; k++)
            for (int i = (er[k].line - base) - 15; i <= er[k].line - base; i++)
                if (i >= 0 && i < nl)
                    fprintf(stderr, "[ctx] %d: %.*s\n", base + i, (int)ll[i], ls[i]);
    }
    free(ls); free(ll); free(mk); free(ppl);
    if (!changed) { free(b.p); return NULL; }
    return b.p;
}

static int lf_line_has_word(const char* s, size_t n, const char* w) {
    size_t wl = strlen(w);
    if (!wl) return 0;
    for (size_t i = 0; i + wl <= n; i++) {
        if (memcmp(s + i, w, wl)) continue;
        if (i && lf_idch(s[i - 1])) continue;
        if (i + wl < n && lf_idch(s[i + wl])) continue;
        return 1;
    }
    return 0;
}

/* object-like #define NAME RHS: returns RHS span [rs,re) within line */
static int lf_define_rhs(const char* l, size_t L, size_t* rs, size_t* re) {
    size_t i = 0;
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i >= L || l[i] != '#') return 0;
    i++;
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i + 6 > L || memcmp(l + i, "define", 6)) return 0;
    i += 6;
    if (i >= L || (l[i] != ' ' && l[i] != '\t')) return 0;
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i >= L || !(lf_alpha(l[i]) || l[i] == '_')) return 0;
    while (i < L && lf_idch(l[i])) i++;
    if (i < L && l[i] == '(') {                         /* function-like macro */
        int depth = 0;
        for (; i < L; i++) {
            if (l[i] == '(') depth++;
            else if (l[i] == ')' && --depth == 0) { i++; break; }
        }
        if (depth) return 0;
    }
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i >= L) return 0;
    *rs = i; *re = L;
    while (*re > *rs && (l[*re - 1] == '\r' || l[*re - 1] == ' ' || l[*re - 1] == '\t')) (*re)--;
    if (*re > *rs && l[*re - 1] == '\\') return 0;      /* multi-line macro */
    return *re > *rs;
}

static void lf_scan_macro_decls(const char* s, size_t n, int line) {
    int save = lf_scan_line;
    lf_scan_line = line;
    for (size_t i = 0; i < n; ) {
        if (!lf_alpha(s[i]) || (i > 0 && lf_idch(s[i - 1]))) { i++; continue; }
        size_t tl = 0;
        int kind = lf_type_token(s + i, &tl);
        if (kind != 1 && kind != 2 && kind != 4) { i++; continue; }
        int is_vec = lf_is_vectype_token(s + i, tl);
        int vdim = lf_ivec_dim_of_type(s + i, tl);
        size_t q = i + tl;
        while (q < n && (s[q] == ' ' || s[q] == '\t')) q++;
        if (q >= n || !lf_alpha(s[q])) { i += tl; continue; }
        for (;;) {
            const char* nm = s + q;
            while (q < n && lf_idch(s[q])) q++;
            size_t nl = (size_t)((s + q) - nm);
            size_t k = q;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (nl && nl < 48 && !(k < n && s[k] == '('))
                lf_scan_register_var(nm, nl, kind, is_vec, vdim);
            int depth = 0;
            while (q < n && !(depth == 0 && (s[q] == ',' || s[q] == ';' ||
                                             s[q] == '\n' || s[q] == '}'))) {
                char c = s[q];
                if (c == '(' || c == '[' || c == '{') depth++;
                else if ((c == ')' || c == ']' || c == '}') && depth > 0) depth--;
                q++;
            }
            if (q < n && s[q] == ',') {
                q++;
                while (q < n && (s[q] == ' ' || s[q] == '\t')) q++;
                if (q >= n || !lf_alpha(s[q])) break;
                continue;
            }
            break;
        }
        i = q > i ? q : i + tl;
    }
    lf_scan_line = save;
}

static int lf_define_name(const char* l, size_t L, char* out, size_t cap) {
    size_t i = 0;
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i >= L || l[i] != '#') return 0;
    i++;
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i + 6 > L || memcmp(l + i, "define", 6)) return 0;
    i += 6;
    if (i >= L || (l[i] != ' ' && l[i] != '\t')) return 0;
    while (i < L && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i >= L || !(lf_alpha(l[i]) || l[i] == '_')) return 0;
    size_t n = 0;
    while (i < L && lf_idch(l[i]) && n + 1 < cap) out[n++] = l[i++];
    out[n] = 0;
    return n != 0;
}

static int lf_type_token_kind(const char* text, const char* t, size_t L, int depth) {
    static const char* const uints[] = { "uint","uchar","ushort","uint32_t","uvec2","uvec3","uvec4","_enum_type" };
    static const char* const ints[] = { "int","ivec2","ivec3","ivec4","int32_t","short","char","bool","bvec2","bvec3","bvec4" };
    static const char* const quals[] = { "const","in","out","inout","highp","mediump","lowp","flat","smooth",
        "noperspective","shared","uniform","restrict","readonly","writeonly","precision","invariant","centroid",
        "sample","patch","volatile","coherent" };
    size_t i = 0;
    while (i < L) {
        while (i < L && !((t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z') || t[i] == '_')) i++;
        if (i >= L) break;
        size_t j = i;
        while (j < L) {
            char c = t[j];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') j++;
            else break;
        }
        size_t wl = j - i;
        int isq = 0;
        for (unsigned k = 0; k < sizeof quals / sizeof quals[0]; k++)
            if (wl == strlen(quals[k]) && !memcmp(t + i, quals[k], wl)) { isq = 1; break; }
        if (!isq) {
            for (unsigned k = 0; k < sizeof uints / sizeof uints[0]; k++)
                if (wl == strlen(uints[k]) && !memcmp(t + i, uints[k], wl)) return 2;
            for (unsigned k = 0; k < sizeof ints / sizeof ints[0]; k++)
                if (wl == strlen(ints[k]) && !memcmp(t + i, ints[k], wl)) return 1;
            if (depth < 3) {
                /* look up object-like macro alias */
                const char* m = text;
                while ((m = strstr(m, "#define")) != NULL) {
                    const char* q = m + 7;
                    while (*q == ' ' || *q == '\t') q++;
                    size_t nl = 0;
                    while (lf_idch(q[nl])) nl++;
                    if (nl == wl && !memcmp(q, t + i, wl)) {
                        while (q[nl] == ' ' || *q == '\t') q++;
                        if (q[nl] != '(') {
                            const char* b = q; const char* e = strchr(b, '\n');
                            if (!e) e = b + strlen(b);
                            int r = lf_type_token_kind(text, b, (size_t)(e - b), depth + 1);
                            if (r) return r;
                        }
                    }
                    m += 7;
                }
            }
        }
        i = j;
    }
    return 0;
}

/* find nearest declaration of nm before `before` in text; returns kind and type token string */
static int lf_find_decl_kind(const char* text, const char* before, const char* nm, size_t nl,
                             char* ty, size_t tys, int* out_uint) {
    static const char* const quals[] = { "const","in","out","inout","highp","mediump","lowp","flat","smooth",
        "noperspective","shared","uniform","restrict","readonly","writeonly","precision","invariant","centroid",
        "sample","patch","volatile","coherent" };
    int found = 0, res = 0;
    for (const char* q = text; q + nl <= before; q++) {
        if (memcmp(q, nm, nl)) continue;
        if ((q > text && lf_idch(q[-1])) || (q + nl < before && lf_idch(q[nl]))) continue;
        const char* after = q + nl;
        while (after < before && (*after == ' ' || *after == '\t')) after++;
        if (after >= before) continue;
        char ac = *after;
        if (!(ac == ';' || ac == ',' || ac == '=' || ac == ')' || ac == '[' || ac == ':' || ac == '\n')) continue;
        /* walk backwards over optional qualifiers to the type word */
        const char* b = q;
        for (;;) {
            while (b > text && (b[-1] == ' ' || b[-1] == '\t')) b--;
            if (b > text && (b[-1] == '*' || b[-1] == '&')) { b--; continue; }
            const char* te = b;
            while (te > text && lf_idch(te[-1])) te--;
            if (te == b) break;
            size_t wl = (size_t)(b - te);
            int isq = 0;
            for (unsigned k = 0; k < sizeof quals / sizeof quals[0]; k++)
                if (wl == strlen(quals[k]) && !memcmp(te, quals[k], wl)) { isq = 1; break; }
            if (isq) { b = te; continue; }
            if (te > text && (lf_idch(te[-1]) || te[-1] == '.' || te[-1] == '>')) break;
            int k = lf_type_token_kind(text, te, wl, 0);
            if (!k) {
                for (int z = 0; z < lf_nflds; z++) {
                    if (strlen(lf_flds[z].sname) == wl && !memcmp(lf_flds[z].sname, te, wl)) {
                        k = 3; break;   /* struct type (kind resolved from fields later) */
                    }
                }
            }
            if (k) {
                found = 1; res = k;
                if (ty && tys) {
                    size_t cl = wl < tys - 1 ? wl : tys - 1;
                    memcpy(ty, te, cl); ty[cl] = 0;
                }
            }
            break;
        }
    }
    if (!found) return 0;
    *out_uint = (res == 2);
    return 1;
}

static int lf_cond_type_uint(const char* text, const char* c, size_t n, int* out_uint) {
    if (lf_has_uintish(c, n)) { *out_uint = 1; return 1; }
    size_t a = 0, b = n;
    while (a < b && (c[a] == ' ' || c[a] == '\t')) a++;
    while (b > a && (c[b - 1] == ' ' || c[b - 1] == '\t')) b--;
    /* strip outer parens */
    if (a < b && c[a] == '(') { a++; while (b > a && c[b - 1] == ' ') b--; if (b > a && c[b - 1] == ')') b--; }
    if (a >= b) return 0;
    /* simple identifier chain ident(.ident)* */
    size_t i = a;
    if (!lf_alpha(c[i])) {
        /* int-returning function call, e.g. dominant_axis(v) */
        for (size_t k = a; k < b; ) {
            if (!lf_alpha(c[k])) { k++; continue; }
            size_t j = k; while (j < b && lf_idch(c[j])) j++;
            size_t w = j + 1; while (w < b && c[w] == ' ') w++;
            if (w < b && c[w] == '(') {
                if (lf_is_intfunc(c + k, j - k)) { *out_uint = 0; return 1; }
            }
            k = j;
        }
        return 0;
    }
    while (i < b && lf_idch(c[i])) i++;
    size_t nl = i - a;
    char chain[4][48]; int nch = 1;
    if (nl >= 48) return 0;
    memcpy(chain[0], c + a, nl); chain[0][nl] = 0;
    size_t p = i;
    while (p < b) {
        while (p < b && (c[p] == ' ' || c[p] == '\t')) p++;
        if (p >= b || c[p] != '.') break;
        p++;
        while (p < b && (c[p] == ' ' || c[p] == '\t')) p++;
        size_t q = p; while (p < b && lf_idch(c[p])) p++;
        if (p == q || nch >= 4 || p - q >= 48) return 0;
        memcpy(chain[nch], c + q, p - q); chain[nch][p - q] = 0; nch++;
    }
    while (p < b && (c[p] == ' ' || c[p] == '\t')) p++;
    if (p < b) {
        /* function call or cast */
        if (c[p] == '(') {
            if (nch == 1) {
                int k = lf_type_token_kind(text, chain[0], strlen(chain[0]), 0);
                if (k) { *out_uint = (k == 2); return 1; }
                if (lf_is_intfunc(chain[0], strlen(chain[0]))) { *out_uint = 0; return 1; }
            }
        }
        return 0;
    }
    /* lookup base variable declaration */
    char ty[48] = "";
    int baseu = 0;
    if (!lf_find_decl_kind(text, c + a, chain[0], strlen(chain[0]), ty, sizeof ty, &baseu))
        return 0;
    if (nch == 1) {
        if (baseu) { *out_uint = 1; return 1; }
        /* struct-typed base itself isn't a switchable scalar */
        if (ty[0]) {
            int bk = lf_type_token_kind(text, ty, strlen(ty), 0);
            if (bk) { *out_uint = (bk == 2); return 1; }
            return 0;
        }
        *out_uint = 0; return 1;
    }
    int kind = baseu ? 2 : 1;
    for (int f = 1; f < nch; f++) {
        const char* ft = lf_field_type(ty, chain[f], strlen(chain[f]));
        if (!ft) return 0;
        kind = lf_type_token_kind(text, ft, strlen(ft), 0);
        if (!kind) return 0;
        snprintf(ty, sizeof ty, "%s", ft);
    }
    *out_uint = (kind == 2);
    return 1;
}

static int lf_rewrite_case_lit(const char* e, size_t L, int want_uint, char* out, size_t cap, size_t* ol) {
    size_t a = 0, b = L;
    while (a < b && (e[a] == ' ' || e[a] == '\t')) a++;
    while (b > a && (e[b - 1] == ' ' || e[b - 1] == '\t')) b--;
    if (a >= b) return 0;
    /* allow simple decimal or hex literal */
    size_t p = a;
    if (p + 1 < b && e[p] == '0' && (e[p + 1] == 'x' || e[p + 1] == 'X')) {
        p += 2;
        size_t d0 = p;
        while (p < b && ((e[p] >= '0' && e[p] <= '9') || (e[p] >= 'a' && e[p] <= 'f') || (e[p] >= 'A' && e[p] <= 'F'))) p++;
        if (p == d0) return 0;
    } else {
        size_t d0 = p;
        while (p < b && e[p] >= '0' && e[p] <= '9') p++;
        if (p == d0) return 0;
    }
    int has_u = 0;
    if (p < b && (e[p] == 'u' || e[p] == 'U')) { has_u = 1; p++; }
    if (p != b) return 0;
    if ((want_uint && has_u) || (!want_uint && !has_u)) return 0;
    if (L + 1 > cap) return 0;
    size_t o = 0;
    for (size_t i = 0; i < a; i++) out[o++] = e[i];
    size_t body_end = b;
    if (has_u && !want_uint) body_end = b - 1;
    memcpy(out + o, e + a, body_end - a); o += body_end - a;
    if (want_uint && !has_u) out[o++] = 'u';
    for (size_t i = b; i < L; i++) out[o++] = e[i];
    *ol = o;
    return 1;
}

static char* lf_fix_switch_cases(const char* text, const char* log) {
    int want_uint = -1;
    if (strstr(log, "from 'uint' to 'int'")) want_uint = 1;
    else if (strstr(log, "from 'int' to 'uint'")) want_uint = 0;
    if (want_uint < 0) return NULL;
    lf_scan_macros(text);
    lf_scan_intvars(text);
    gl_sb out = { 0 };
    const char* last = text;
    const char* p = text;
    int changed = 0;
    while ((p = strstr(p, "switch")) != NULL) {
        if ((p != text && lf_idch(p[-1])) || lf_idch(p[6])) { p += 6; continue; }
        const char* q = p + 6;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '(') { p += 6; continue; }
        int depth = 0; const char* ce = q;
        for (; *ce; ce++) {
            if (*ce == '(') depth++;
            else if (*ce == ')' && --depth == 0) { ce++; break; }
        }
        if (depth != 0) break;
        int isu = 0;
        if (!lf_cond_type_uint(text, q + 1, (size_t)(ce - q - 2), &isu)) { p = ce; continue; }
        q = ce;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q != '{') { p = ce; continue; }
        const char* bs = q + 1;
        const char* be = bs; depth = 1;
        for (; *be; be++) {
            if (be[0] == '/' && be[1] == '/') { while (*be && *be != '\n') be++; if (!*be) break; continue; }
            if (be[0] == '/' && be[1] == '*') { be += 2; while (*be && !(be[0] == '*' && be[1] == '/')) be++; if (*be) be++; continue; }
            if (*be == '{') depth++;
            else if (*be == '}' && --depth == 0) break;
        }
        if (depth != 0) break;
        sb_put(&out, last, (size_t)(bs - last));
        const char* seg = bs;
        const char* z = bs;
        while (z < be) {
            if (z[0] == '/' && z[1] == '/') { while (z < be && *z != '\n') z++; continue; }
            if (z[0] == '/' && z[1] == '*') { z += 2; while (z < be && !(z[0] == '*' && z[1] == '/')) z++; if (z < be) z += 2; continue; }
            if (z + 4 <= be && !memcmp(z, "case", 4) && (z == text || !lf_idch(z[-1])) && !lf_idch(z[4])) {
                const char* co = z + 4;
                int pd = 0; const char* colon = NULL;
                for (const char* w = co; w < be; w++) {
                    if (*w == '(' || *w == '[') pd++;
                    else if (*w == ')' || *w == ']') { if (pd) pd--; }
                    else if (*w == ':' && pd == 0) { colon = w; break; }
                    else if (*w == ';' || *w == '\n') break;
                }
                if (colon) {
                    char rep[128]; size_t rl = 0;
                    if (lf_rewrite_case_lit(co, (size_t)(colon - co), isu == want_uint, rep, sizeof rep, &rl)) {
                        sb_put(&out, seg, (size_t)(z - seg));
                        sb_put(&out, "case", 4);
                        sb_put(&out, rep, rl);
                        sb_put(&out, colon, 1);
                        changed = 1;
                        z = colon + 1;
                        seg = z;
                        continue;
                    }
                }
            }
            z++;
        }
        sb_put(&out, seg, (size_t)(be - seg));
        sb_put(&out, "}", 1);
        last = be + 1;
        p = be + 1;
    }
    if (!changed) { free(out.p); return NULL; }
    sb_put(&out, last, strlen(last));
    return out.p;
}

/* Does function name (any overload definition in text) take a float-ish param? */
static int lf_func_has_float_param(const char* text, const char* fn) {
    size_t fl = strlen(fn);
    if (!fl) return 0;
    for (const char* p = text; (p = strstr(p, fn)) != NULL; p += fl) {
        if (p != text && lf_idch(p[-1])) continue;
        if (lf_idch(p[fl])) continue;
        /* must be a definition: line up to fn consists only of optional qualifiers/type */
        const char* ls = p;
        while (ls > text && ls[-1] != '\n') ls--;
        int def = 1, nwords = 0;
        const char* q = ls;
        while (q < p) {
            if (*q == '(' || *q == '=' || *q == ')' || *q == '{' || *q == ';') { def = 0; break; }
            if (lf_alpha(*q)) {
                const char* w = q;
                while (q < p && lf_idch(*q)) q++;
                size_t wl = (size_t)(q - w);
                static const char* const bad[] = { "return","if","else","for","while","switch","case","do","using","constexpr" };
                int isbad = 0;
                for (unsigned z = 0; z < sizeof bad / sizeof bad[0]; z++)
                    if (wl == strlen(bad[z]) && !memcmp(w, bad[z], wl)) isbad = 1;
                if (isbad) def = 0; else nwords++;
                continue;
            }
            q++;
        }
        if (!def || !nwords) continue;
        const char* op = p + fl;
        while (*op == ' ' || *op == '\t') op++;
        if (*op != '(') continue;
        const char* cp = op; int depth = 0;
        for (; *cp; cp++) {
            if (*cp == '(') depth++;
            else if (*cp == ')' && --depth == 0) break;
        }
        if (depth != 0) continue;
        /* inspect parameter list tokens */
        for (const char* z = op + 1; z < cp; ) {
            if (!((*z >= 'a' && *z <= 'z') || (*z >= 'A' && *z <= 'Z') || *z == '_')) { z++; continue; }
            const char* w = z;
            while (z < cp && lf_idch(*z)) z++;
            size_t wl = (size_t)(z - w);
            static const char* const fts[] = { "float","double","half","vec","mat","packed_float","dvec","dmat" };
            for (unsigned k = 0; k < sizeof fts / sizeof fts[0]; k++) {
                size_t tlen = strlen(fts[k]);
                if (wl < tlen || memcmp(w, fts[k], tlen)) continue;
                int ok = 1;
                for (size_t u = tlen; u < wl; u++) {
                    if (!((w[u] >= '0' && w[u] <= '9') || w[u] == 'x')) { ok = 0; break; }
                }
                if (ok && wl > tlen) return 1;
                if (ok && wl == tlen) return 1;
            }
        }
    }
    return 0;
}

static void lf_param_kind_words(const char* t, size_t L, int* f, int* u, int* si) {
    *f = *u = *si = 0;
    for (size_t i = 0; i < L; ) {
        if (!lf_alpha(t[i])) { i++; continue; }
        size_t j = i;
        while (j < L && lf_idch(t[j])) j++;
        size_t wl = j - i;
        const char* w = t + i;
        if ((wl == 5 && !memcmp(w, "float", 5)) ||
            (wl == 6 && !memcmp(w, "double", 6)) ||
            (wl == 4 && !memcmp(w, "half", 4))) {
            *f = 1;
        } else if ((wl >= 4 && !memcmp(w, "vec", 3)) ||
                   (wl >= 5 && !memcmp(w, "dvec", 4)) ||
                   (wl >= 4 && !memcmp(w, "mat", 3)) ||
                   (wl >= 5 && !memcmp(w, "dmat", 4)) ||
                   (wl >= 6 && !memcmp(w, "float", 5) && wl <= 8) ||
                   (wl >= 7 && !memcmp(w, "double", 6) && wl <= 9)) {
            int ok = 1;
            size_t z0 = 0;
            if (!memcmp(w, "float", 5)) z0 = 5;
            else if (!memcmp(w, "double", 6)) z0 = 6;
            else if (!memcmp(w, "dvec", 4) || !memcmp(w, "dmat", 4)) z0 = 4;
            else if (!memcmp(w, "vec", 3) || !memcmp(w, "mat", 3)) z0 = 3;
            for (size_t z = z0; z < wl; z++)
                if (!((w[z] >= '0' && w[z] <= '9') || w[z] == 'x')) { ok = 0; break; }
            if (ok && wl > z0) *f = 1;
        } else if ((wl == 4 && !memcmp(w, "uint", 4)) ||
                   (wl >= 5 && !memcmp(w, "uint", 4) && wl <= 7) ||
                   (wl >= 5 && !memcmp(w, "uvec", 4) && wl <= 5) ||
                   (wl >= 5 && !memcmp(w, "uchar", 5)) ||
                   (wl >= 6 && !memcmp(w, "ushort", 6))) { *u = 1; }
        else if ((wl == 3 && !memcmp(w, "int", 3)) ||
                 (wl >= 4 && !memcmp(w, "int", 3) && wl <= 6) ||
                 (wl >= 4 && !memcmp(w, "ivec", 4) && wl <= 5) ||
                 (wl == 5 && !memcmp(w, "short", 5)) ||
                 (wl == 4 && !memcmp(w, "char", 4)) ||
                 (wl == 4 && !memcmp(w, "bool", 4))) { *si = 1; }
        i = j;
    }
}

static void lf_parse_func_params(const char* text, const char* fn, lf_pinfo* pi) {
    size_t fl = strlen(fn);
    memset(pi, 0, sizeof *pi);
    unsigned char firstk[16]; memset(firstk, 0xFF, sizeof firstk);
    int maxn = 0;
    if (!fl) return;
    for (const char* p = text; (p = strstr(p, fn)) != NULL; p += fl) {
        if (p != text && lf_idch(p[-1])) continue;
        if (lf_idch(p[fl])) continue;
        const char* ls = p;
        while (ls > text && ls[-1] != '\n') ls--;
        int def = 1, nwords = 0;
        const char* q = ls;
        while (q < p) {
            if (*q == '(' || *q == '=' || *q == ')' || *q == '{' || *q == ';') { def = 0; break; }
            if (lf_alpha(*q)) {
                const char* w = q;
                while (q < p && lf_idch(*q)) q++;
                size_t wl = (size_t)(q - w);
                static const char* const bad[] = { "return","if","else","for","while","switch","case","do","using","constexpr" };
                int isbad = 0;
                for (unsigned z = 0; z < sizeof bad / sizeof bad[0]; z++)
                    if (wl == strlen(bad[z]) && !memcmp(w, bad[z], wl)) isbad = 1;
                if (isbad) def = 0; else nwords++;
                continue;
            }
            q++;
        }
        if (!def || !nwords) continue;
        const char* op = p + fl;
        while (*op == ' ' || *op == '\t') op++;
        if (*op != '(') continue;
        const char* cp = op; int depth = 0;
        for (; *cp; cp++) {
            if (*cp == '(') depth++;
            else if (*cp == ')' && --depth == 0) break;
        }
        if (depth != 0) continue;
        /* split parameters at top-level commas */
        int idx = 0;
        const char* a = op + 1;
        for (const char* z = a; z <= cp; z++) {
            if (z < cp && (*z == '(' || *z == '[' || *z == '{')) {
                int d = 1; z++;
                while (z < cp && d) {
                    if (*z == '(' || *z == '[' || *z == '{') d++;
                    else if (*z == ')' || *z == ']' || *z == '}') d--;
                    z++;
                }
                z--;
                continue;
            }
            if (z == cp || *z == ',') {
                const char* e = z;
                while (a < e && (*a == ' ' || *a == '\t' || *a == '\n')) a++;
                while (e > a && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n')) e--;
                if (e > a && idx < 16) {
                    int f = 0, u = 0, si = 0;
                    lf_param_kind_words(a, (size_t)(e - a), &f, &u, &si);
                    unsigned char k = (f && !u && !si) ? 1u : (u && !f && !si) ? 2u : (si && !f && !u) ? 4u : 0u;
                    if (firstk[idx] == 0xFF) firstk[idx] = k;
                    else if (firstk[idx] != k) firstk[idx] = 0;   /* differing overload param types */
                    if (idx + 1 > maxn) maxn = idx + 1;
                }
                idx++;
                a = z + 1;
            }
        }
        if (maxn > pi->maxn) pi->maxn = maxn;
        if (maxn) pi->any = 1;
    }
    for (int i = 0; i < pi->maxn; i++) {
        if (firstk[i] == 1u) pi->kind[i] = 1;       /* float */
        else if (firstk[i] == 2u) pi->kind[i] = 2;  /* uint */
        else if (firstk[i] == 4u) pi->kind[i] = 3;  /* signed int */
        else pi->kind[i] = 0;
    }
}

static int lf_arg_call_ret_kind(const char* s, size_t n) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    size_t a = i;
    while (i < n && lf_idch(s[i])) i++;
    size_t l = i - a;
    if (!l || l >= 48) return 0;
    size_t k = i;
    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
    if (k >= n || s[k] != '(') return 0;
    for (int q = 0; q < lf_nifn; q++)
        if (strlen(lf_ifn[q]) == l && !memcmp(lf_ifn[q], s + a, l)) return lf_ifnkind[q];
    return 0;
}

static int lf_arg_simple_uint(const char* s, size_t n) {
    size_t i = 0, e = n;
    while (i < e && (s[i] == ' ' || s[i] == '\t')) i++;
    while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
    size_t l = e - i;
    if (!l) return 1;
    if (l >= 5 && !memcmp(s + i, "uint(", 5)) return 1;
    if (lf_digit(s[i]) && (s[e - 1] == 'u' || s[e - 1] == 'U')) return 1;
    int allid = 1;
    for (size_t k = i; k < e; k++) if (!lf_idch(s[k])) { allid = 0; break; }
    if (allid && l < 48) {
        if (lf_is_umac(s + i, l)) return 1;
        if (lf_var_kind_line(s + i, l) == 2) return 1;
    }
    if (lf_arg_call_ret_kind(s + i, l) == 2) return 1;
    return 0;
}

static int lf_promote_call_line(const char* line, size_t L, const char* fn, const lf_pinfo* pi,
                                gl_sb* b) {
    size_t fl = strlen(fn);
    size_t seg = 0;
    int changed = 0;
    for (size_t i = 0; i + fl <= L; ) {
        if (memcmp(line + i, fn, fl) || (i > 0 && lf_idch(line[i - 1])) ||
            (i + fl < L && lf_idch(line[i + fl]))) { i++; continue; }
        size_t op = i + fl;
        while (op < L && (line[op] == ' ' || line[op] == '\t')) op++;
        if (op >= L || line[op] != '(') { i += fl; continue; }
        int depth = 0; size_t cp = op;
        for (; cp < L; cp++) {
            if (line[cp] == '(') depth++;
            else if (line[cp] == ')' && --depth == 0) break;
        }
        if (depth != 0 || cp >= L) break;
        int idx = 0;
        size_t a = op + 1;
        for (size_t z = a; z <= cp; z++) {
            if (z < cp && (line[z] == '(' || line[z] == '[')) {
                int d = 1; z++;
                while (z < cp && d) {
                    if (line[z] == '(' || line[z] == '[') d++;
                    else if (line[z] == ')' || line[z] == ']') d--;
                    z++;
                }
                z--;
                continue;
            }
            if (z == cp || line[z] == ',') {
                size_t e = z;
                size_t c0 = a, c1 = e;
                while (c0 < c1 && (line[c0] == ' ' || line[c0] == '\t' || line[c0] == '\n')) c0++;
                while (c1 > c0 && (line[c1 - 1] == ' ' || line[c1 - 1] == '\t' || line[c1 - 1] == '\n')) c1--;
                int kind = (idx < pi->maxn) ? pi->kind[idx] : 0;
                int need = 0;
                size_t rnlen = 0;
                char lit[256];
                if (c1 > c0 && kind) {
                    /* plain integer literal? */
                    size_t k = c0;
                    int hex = 0;
                    if (k + 1 < c1 && line[k] == '-' && k + 1 < c1) k++;
                    if (k + 1 < c1 && line[k] == '0' && (line[k+1] == 'x' || line[k+1] == 'X')) {
                        hex = 1; k += 2;
                        size_t d0 = k;
                        while (k < c1 && ((line[k] >= '0' && line[k] <= '9') ||
                               (line[k] >= 'a' && line[k] <= 'f') || (line[k] >= 'A' && line[k] <= 'F'))) k++;
                        if (k == d0) k = 0;
                    } else {
                        size_t d0 = k;
                        while (k < c1 && line[k] >= '0' && line[k] <= '9') k++;
                        if (k == d0) k = 0;
                    }
                    int is_lit = (k == c1 && k > 0);
                    int has_u = 0, has_f = 0;
                    if (is_lit) {
                        const char* lit_s = line + c0;
                        size_t ll = c1 - c0;
                        (void)hex;
                        if (ll && (lit_s[ll-1] == 'u' || lit_s[ll-1] == 'U')) has_u = 1;
                        if (ll && (lit_s[ll-1] == 'f' || lit_s[ll-1] == 'F')) has_f = 1;
                        if (!has_u && !has_f) {
                            if (kind == 1) {
                                need = 1;
                                if (c1 - c0 + 3 < sizeof lit) {
                                    memcpy(lit, line + c0, c1 - c0);
                                    memcpy(lit + (c1 - c0), ".0", 3);
                                    rnlen = c1 - c0 + 2;
                                } else need = 0;
                            } else if (kind == 2) {
                                need = 2;
                                if (c1 - c0 + 2 < sizeof lit) {
                                    memcpy(lit, line + c0, c1 - c0);
                                    lit[c1 - c0] = 'u';
                                    rnlen = c1 - c0 + 1;
                                } else need = 0;
                            }
                        }
                    } else if ((kind == 1 || kind == 2) && c1 > c0 &&
                               c1 - c0 >= 5 && !memcmp(line + c0, "int(", 4)) {
                        /* int(...) cast in a uint/float parameter slot */
                        const char* rep = kind == 1 ? "float" : "uint";
                        size_t rl = strlen(rep);
                        if (c1 - c0 - 3 + rl < sizeof lit) {
                            memcpy(lit, rep, rl);
                            memcpy(lit + rl, line + c0 + 3, c1 - c0 - 3);
                            rnlen = rl + (c1 - c0 - 3);
                            need = 3;
                        }
                    } else if ((kind == 1 || kind == 2) && c1 > c0) {
                        /* simple identifier int variable/macro in uint/float slot */
                        int ok_id = 1;
                        size_t k2 = c0;
                        while (k2 < c1) {
                            if (!lf_idch(line[k2])) { ok_id = 0; break; }
                            k2++;
                        }
                        size_t idl = c1 - c0;
                        if (ok_id && idl > 0 && idl < 47 &&
                            (lf_var_kind_line(line + c0, idl) == 1 || lf_var_kind_line(line + c0, idl) == 3 ||
                             lf_is_intmacro(line + c0, idl)) &&
                            !lf_is_fvar_here(line + c0, idl)) {
                            const char* wr = kind == 1 ? "float(" : "uint(";
                            size_t wl = kind == 1 ? 6 : 5;
                            memcpy(lit, wr, wl);
                            memcpy(lit + wl, line + c0, idl);
                            lit[wl + idl] = ')';
                            rnlen = wl + idl + 1;
                            need = 3;
                        }
                    }
                    if (!need && c1 > c0) {
                        size_t al = c1 - c0;
                        const char* A = line + c0;
                        if (kind == 2 && !lf_arg_simple_uint(A, al)) {
                            if (al + 8 < sizeof lit) {
                                memcpy(lit, "uint(", 5);
                                memcpy(lit + 5, A, al);
                                lit[5 + al] = ')';
                                rnlen = 6 + al;
                                need = 3;
                            }
                        } else if (kind == 1) {
                            int looks_f = (al >= 6 && !memcmp(A, "float(", 6)) ||
                                          lf_line_has_float_ctx(A, al) ||
                                          (al < 48 && lf_is_fvar_here(A, al)) ||
                                          lf_arg_call_ret_kind(A, al) == 4;
                            if (!looks_f && !lf_arg_simple_uint(A, al) && al + 9 < sizeof lit) {
                                memcpy(lit, "float(", 6);
                                memcpy(lit + 6, A, al);
                                lit[6 + al] = ')';
                                rnlen = 7 + al;
                                need = 3;
                            }
                        }
                    }
                }
                if (need) {
                    sb_put(b, line + seg, a - seg);
                    sb_put(b, line + a, c0 - a);
                    sb_put(b, lit, rnlen);
                    sb_put(b, line + c1, e - c1);
                    seg = e;
                    changed = 1;
                }
                idx++;
                a = z + 1;
            }
        }
        i = cp + 1;
    }
    if (!changed) return 0;
    sb_put(b, line + seg, L - seg);
    return 1;
}

static char* gl_promote_forward(const char* text, const char* log) {
    lf_scan_macros(text);
    lf_scan_intvars(text);
    lf_err er[32];
    int ne = lf_parse_log(log, er, 32);
    if (!ne) return NULL;
    const char* d = lf_last_line_dir(text);
    int ln = 1;
    const char* body = text;
    if (d) {
        ln = atoi(d + 6);
        const char* e = strchr(d, '\n');
        body = e ? e + 1 : d + strlen(d);
    }
    int base = ln, nl = 0;
    for (const char* p = body; *p; nl++) {
        const char* e = strchr(p, '\n');
        p = e ? e + 1 : p + strlen(p);
    }
    const char** ls = malloc((nl + 1) * sizeof *ls);
    size_t* ll = malloc((nl + 1) * sizeof *ll);
    unsigned char* ppl = calloc(nl + 1, 1);
    int i = 0;
    for (const char* p = body; *p && i < nl; i++) {
        const char* e = strchr(p, '\n');
        ls[i] = p; ll[i] = e ? (size_t)(e - p) : strlen(p);
        p = e ? e + 1 : p + ll[i];
    }
    lf_mark_pp(ls, ll, nl, ppl);
    char* out = NULL;
    for (int pass = 0; pass < 2 && !out; pass++) {
        lf_allow_fb = pass;
        for (int k = 0; k < ne && !out; k++) {
            int mode = er[k].mode & (LF_FLOAT | LF_UINT | LF_CALL | LF_TERNARY | LF_CMP | LF_ARITH | LF_INT | LF_BOOL);
            if (!mode) continue;
            int idx = er[k].line - base;
            if (idx < 0) idx = 0;
            if (idx >= nl) continue;
            int has_fn = er[k].name[0] != 0;
            lf_pinfo pi;
            memset(&pi, 0, sizeof pi);
            if (has_fn && mode == LF_CALL) lf_parse_func_params(text, er[k].name, &pi);
            for (int dist = 0; dist <= 256 && !out; dist++) {
                for (int side = 0; side < 2 && !out; side++) {
                if (side == 1 && dist == 0) continue;
                int q = side == 0 ? idx + dist : idx - dist;
                if (q < 0 || q >= nl) continue;
                if (ppl[q] || lf_blank(ls[q], ll[q])) continue;
                if (has_fn && !lf_line_has_word(ls[q], ll[q], er[k].name)) continue;
                int modes[4], nm = 0;
                if (has_fn) {
                    if ((mode & LF_FLOAT) ||
                        (mode == LF_CALL && lf_func_has_float_param(text, er[k].name))) {
                        modes[nm++] = LF_FLOAT | (mode & (LF_CMP | LF_ARITH));
                        modes[nm++] = LF_CALL;
                    } else {
                        modes[nm++] = LF_CALL;
                        modes[nm++] = LF_UINT | (mode & (LF_CMP | LF_ARITH));
                    }
                } else {
                    modes[nm++] = mode;
                }
                int cand_start = q, cand_end = q;
                if (has_fn && lf_line_has_word(ls[q], ll[q], er[k].name)) {
                    int bal = 0;
                    for (size_t z = 0; z < ll[q]; z++) {
                        if (ls[q][z] == '(') bal++;
                        else if (ls[q][z] == ')') { if (bal > 0) bal--; }
                    }
                    if (bal > 0) {
                        for (int z = q + 1; z < nl && z <= q + 8; z++) {
                            if (ppl[z] || lf_blank(ls[z], ll[z])) continue;
                            cand_end = z;
                            for (size_t w = 0; w < ll[z]; w++) {
                                if (ls[z][w] == '(') bal++;
                                else if (ls[z][w] == ')') { if (bal > 0) bal--; }
                            }
                            if (bal <= 0) break;
                        }
                    }
                }
                for (int cq = cand_start; cq <= cand_end && !out; cq++) {
                    if (cq != cand_start && (ppl[cq] || lf_blank(ls[cq], ll[cq]))) continue;
                    if (has_fn && mode == LF_CALL && pi.any) {
                        if (cq == cand_start) {
                            gl_sb cb = { 0 };
                            lf_cur_line = base + cq;
                            const char* seg = ls[cand_start];
                            size_t segn = (size_t)((ls[cand_end] + ll[cand_end]) - seg);
                            if (lf_promote_call_line(seg, segn, er[k].name, &pi, &cb)) {
                                if (getenv("GLX_LITFIX_DEBUG"))
                                    fprintf(stderr, "[litfix] sh=%u call-arg line %d -> %s\n",
                                            lf_dbg_sh, base + cq, cb.p);
                                gl_sb full = { 0 };
                                sb_put(&full, text, (size_t)(seg - text));
                                sb_put(&full, cb.p, cb.n);
                                sb_put(&full, seg + segn, strlen(seg + segn));
                                out = full.p;
                                free(cb.p);
                                break;
                            }
                            free(cb.p);
                        }
                    }
                    for (int mi = 0; mi < nm && !out && !(has_fn && mode == LF_CALL && pi.any); mi++) {
                        gl_sb b = { 0 };
                        lf_ctx_ret_kind = -1;
                        lf_cur_line = base + cq;
                        { size_t z = 0; size_t LL = ll[cq];
                          while (z < LL && (ls[cq][z] == ' ' || ls[cq][z] == '\t')) z++;
                          if (z + 6 <= LL && !memcmp(ls[cq] + z, "return", 6) &&
                              (z + 6 == LL || !lf_idch(ls[cq][z + 6])))
                              lf_ctx_ret_kind = lf_ret_kind_at(ls, ll, cq); }
                        int pch = gl_promote_line(&b, ls[cq], ll[cq], modes[mi]);
                        lf_ctx_ret_kind = -1;
                        lf_cur_line = 0;
                        if (pch) {
                            if (getenv("GLX_LITFIX_DEBUG"))
                                fprintf(stderr, "[litfix] sh=%u fwd %s line %d mode=%d -> %s\n",
                                        lf_dbg_sh, pass ? "fb" : "lit", base + cq, modes[mi], b.p);
                            gl_sb full = { 0 };
                            sb_put(&full, text, (size_t)(ls[cq] - text));
                            sb_put(&full, b.p, b.n);
                            const char* rest = ls[cq] + ll[cq];
                            sb_put(&full, rest, strlen(rest));
                            out = full.p;
                            free(b.p);
                            break;
                        }
                        free(b.p);
                    }
                }
                }
            }
            if (!out && (mode & LF_UINT)) {
                /* fallback for uint errors raised inside expanded macros: search continuation lines of #define */
                for (int q = 0; q < nl && !out; q++) {
                    if (!ppl[q] || lf_blank(ls[q], ll[q])) continue;
                    if (has_fn && !lf_line_has_word(ls[q], ll[q], er[k].name)) continue;
                    int modes2[4], nm2 = 0;
                    if (has_fn) {
                        if ((mode & LF_FLOAT) ||
                            (mode == LF_CALL && lf_func_has_float_param(text, er[k].name))) {
                            modes2[nm2++] = LF_FLOAT | (mode & (LF_CMP | LF_ARITH));
                            modes2[nm2++] = LF_CALL;
                        } else {
                            modes2[nm2++] = LF_CALL;
                            modes2[nm2++] = LF_UINT | (mode & (LF_CMP | LF_ARITH));
                        }
                    } else modes2[nm2++] = mode;
                    for (int mi = 0; mi < nm2 && !out; mi++) {
                        gl_sb b = { 0 };
                        lf_cur_line = base + q;
                        lf_ctx_ret_kind = -1;
                        int pch = gl_promote_line(&b, ls[q], ll[q], modes2[mi]);
                        lf_cur_line = 0;
                        if (pch) {
                            if (getenv("GLX_LITFIX_DEBUG"))
                                fprintf(stderr, "[litfix] sh=%u fwd %s line %d mode=%d -> %s\n",
                                        lf_dbg_sh, pass ? "fb" : "lit", base + q, modes2[mi], b.p);
                            gl_sb full = { 0 };
                            sb_put(&full, text, (size_t)(ls[q] - text));
                            sb_put(&full, b.p, b.n);
                            const char* rest = ls[q] + ll[q];
                            sb_put(&full, rest, strlen(rest));
                            out = full.p;
                            free(b.p);
                            break;
                        }
                        free(b.p);
                    }
                }
            }
        }
    }
    /* Arithmetic inside object-like macro definitions is reported at the
     * invocation site, often far from the #define. Scan macro bodies too. */
    if (!out) {
        for (int k = 0; k < ne && !out; k++) {
            int mode = er[k].mode & (LF_FLOAT | LF_UINT | LF_CALL | LF_TERNARY | LF_CMP | LF_ARITH | LF_INT | LF_BOOL);
            if (!mode) continue;
            int has_fn_m = er[k].name[0] != 0;
            int eidx = er[k].line - base;
            const char* eline = (eidx >= 0 && eidx < nl) ? ls[eidx] : NULL;
            size_t elen = (eidx >= 0 && eidx < nl) ? ll[eidx] : 0;
            for (int q = 0; q < nl && !out; q++) {
                if (!ppl[q]) continue;
                size_t rs = 0, re = 0;
                if (!lf_define_rhs(ls[q], ll[q], &rs, &re)) continue;
                if (eline && !has_fn_m) {
                    char mname[48];
                    if (lf_define_name(ls[q], ll[q], mname, sizeof mname) &&
                        !lf_line_has_word(eline, elen, mname)) continue;
                }
                int has_op = 0, has_call = 0, has_digit = 0;
                for (size_t z = rs; z < re; z++) {
                    char c = ls[q][z];
                    if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' ||
                        c == '&' || c == '|' || c == '^' || c == '<' || c == '>') has_op = 1;
                    if (c == '(') has_call = 1;
                    if (c >= '0' && c <= '9') has_digit = 1;
                }
                if (!has_op && !(has_call && has_digit)) continue;
                if (has_fn_m && !lf_line_has_word(ls[q] + rs, re - rs, er[k].name)) continue;
                gl_sb b = { 0 };
                lf_ctx_ret_kind = -1;
                lf_cur_line = base + q;
                lf_scan_macro_decls(ls[q] + rs, re - rs, base + q);
                int any_ch = 0;
                size_t cs = rs;
                while (cs < re) {
                    size_t ce = cs;
                    while (ce < re && ls[q][ce] != ';') ce++;
                    if (ce < re) ce++;
                    gl_sb cb = { 0 };
                    int pch = gl_promote_line(&cb, ls[q] + cs, ce - cs, mode);
                    if (pch) { sb_put(&b, cb.p, cb.n); any_ch = 1; }
                    else sb_put(&b, ls[q] + cs, ce - cs);
                    free(cb.p);
                    cs = ce;
                }
                lf_ctx_ret_kind = -1;
                lf_cur_line = 0;
                if (any_ch) {
                    if (getenv("GLX_LITFIX_DEBUG"))
                        fprintf(stderr, "[litfix] sh=%u macro line %d mode=%d -> %s\n",
                                lf_dbg_sh, base + q, mode, b.p);
                    gl_sb full = { 0 };
                    sb_put(&full, text, (size_t)(ls[q] + rs - text));
                    sb_put(&full, b.p, b.n);
                    sb_put(&full, ls[q] + re, strlen(ls[q] + re));
                    out = full.p;
                }
                free(b.p);
            }
        }
    }
    lf_allow_fb = 1;
    free(ls); free(ll); free(ppl);
    return out;
}
static void lf_dump_lines(const char* text, const char* log) {
    lf_err er[32];
    int ne = lf_parse_log(log, er, 32);
    const char* d = lf_last_line_dir(text);
    int ln = 1;
    const char* body = text;
    if (d) {
        ln = atoi(d + 6);
        const char* e = strchr(d, '\n');
        body = e ? e + 1 : d + strlen(d);
    }
    for (const char* p = body; *p; ln++) {
        const char* e = strchr(p, '\n');
        size_t L = e ? (size_t)(e - p) : strlen(p);
        for (int k = 0; k < ne; k++)
            if (er[k].line == ln) {
                fprintf(stderr, "[litfix] line %d: %.*s\n", ln, (int)L, p);
                break;
            }
        p = e ? e + 1 : p + L;
    }
}

/* ---- translated source kept per shader for recompilation ---- */
static char** sh_tr;
static unsigned sh_tr_cap;

static void sh_tr_store(unsigned id, char* t) {          /* takes ownership; NULL = deletes */
    if (id >= 1u << 20) { free(t); return; }
    pthread_mutex_lock(&sh_mu);
    if (id >= sh_tr_cap) {
        unsigned nc = sh_tr_cap ? sh_tr_cap : 64;
        while (nc <= id) nc *= 2;
        sh_tr = realloc(sh_tr, nc * sizeof *sh_tr);
        memset(sh_tr + sh_tr_cap, 0, (nc - sh_tr_cap) * sizeof *sh_tr);
        sh_tr_cap = nc;
    }
    free(sh_tr[id]);
    sh_tr[id] = t;
    pthread_mutex_unlock(&sh_mu);
}

static char* sh_tr_get_dup(unsigned id) {
    char* r = NULL;
    pthread_mutex_lock(&sh_mu);
    if (id < sh_tr_cap && sh_tr[id]) r = strdup(sh_tr[id]);
    pthread_mutex_unlock(&sh_mu);
    return r;
}

/* Track application-level program/shader attachments so cached shader
 * sources are only released after the shader is actually deleted and no
 * program can still reference it (attach -> delete -> link is legal GL). */
typedef struct { unsigned prog, sh; } sh_att_pair;
static sh_att_pair* sh_att;
static unsigned sh_natt, sh_capatt;
static unsigned char* sh_del;
static unsigned sh_capdel;

static void sh_life_mark_del_locked(unsigned sh, int v) {
    if (sh >= (1u << 20)) return;
    if (sh >= sh_capdel) {
        unsigned nc = sh_capdel ? sh_capdel : 64;
        while (nc <= sh) nc *= 2;
        if (nc > (1u << 20)) nc = 1u << 20;
        unsigned char* nd = realloc(sh_del, nc);
        if (!nd) return;
        memset(nd + sh_capdel, 0, nc - sh_capdel);
        sh_del = nd; sh_capdel = nc;
    }
    if (v) sh_del[sh] = 1;
    else if (sh < sh_capdel) sh_del[sh] = 0;
}
static int sh_life_pending_locked(unsigned sh) {
    return sh < sh_capdel && sh_del && sh_del[sh];
}
static int sh_life_has_pair_locked(unsigned sh) {
    for (unsigned i = 0; i < sh_natt; i++)
        if (sh_att[i].sh == sh) return 1;
    return 0;
}
static void sh_life_free_now(unsigned sh) {
    sh_store(sh, NULL);
    sh_tr_store(sh, NULL);
}
static void sh_life_attach(unsigned prog, unsigned sh) {
    if (!prog || !sh) return;
    pthread_mutex_lock(&sh_mu);
    int dup = 0;
    for (unsigned i = 0; i < sh_natt; i++)
        if (sh_att[i].prog == prog && sh_att[i].sh == sh) { dup = 1; break; }
    if (!dup) {
        if (sh_natt >= sh_capatt) {
            unsigned nc = sh_capatt ? sh_capatt * 2 : 64;
            sh_att_pair* np = realloc(sh_att, (size_t)nc * sizeof *np);
            if (np) { sh_att = np; sh_capatt = nc; }
        }
        if (sh_att && sh_natt < sh_capatt) {
            sh_att[sh_natt].prog = prog;
            sh_att[sh_natt].sh = sh;
            sh_natt++;
        }
    }
    pthread_mutex_unlock(&sh_mu);
}
static void sh_life_detach(unsigned prog, unsigned sh) {
    int drop = 0;
    pthread_mutex_lock(&sh_mu);
    for (unsigned i = 0; i < sh_natt; i++) {
        if (sh_att[i].prog == prog && sh_att[i].sh == sh) {
            sh_att[i] = sh_att[--sh_natt];
            break;
        }
    }
    if (sh_life_pending_locked(sh) && !sh_life_has_pair_locked(sh)) {
        sh_life_mark_del_locked(sh, 0);
        drop = 1;
    }
    pthread_mutex_unlock(&sh_mu);
    if (drop) sh_life_free_now(sh);
}
static void sh_life_program_deleted(unsigned prog) {
    unsigned* drop = NULL;
    unsigned nd = 0, capd = 0;
    pthread_mutex_lock(&sh_mu);
    for (unsigned i = 0; i < sh_natt; ) {
        if (sh_att[i].prog != prog) { i++; continue; }
        unsigned sh = sh_att[i].sh;
        sh_att[i] = sh_att[--sh_natt];
        if (sh_life_pending_locked(sh) && !sh_life_has_pair_locked(sh)) {
            sh_life_mark_del_locked(sh, 0);
            if (nd >= capd) {
                unsigned nc = capd ? capd * 2 : 16;
                unsigned* np = realloc(drop, (size_t)nc * sizeof *np);
                if (np) { drop = np; capd = nc; }
            }
            if (drop && nd < capd) drop[nd++] = sh;
        }
    }
    pthread_mutex_unlock(&sh_mu);
    for (unsigned i = 0; i < nd; i++) sh_life_free_now(drop[i]);
    free(drop);
}
static void sh_life_shader_deleted(unsigned sh) {
    int free_now = 0;
    pthread_mutex_lock(&sh_mu);
    if (sh_life_has_pair_locked(sh)) {
        sh_life_mark_del_locked(sh, 1);
    } else {
        sh_life_mark_del_locked(sh, 0);
        free_now = 1;
    }
    pthread_mutex_unlock(&sh_mu);
    if (free_now) sh_life_free_now(sh);
}
static void sh_life_source_reset(unsigned sh) {
    pthread_mutex_lock(&sh_mu);
    if (sh_life_pending_locked(sh)) sh_life_mark_del_locked(sh, 0);
    pthread_mutex_unlock(&sh_mu);
}

typedef void (*F_gsil)(unsigned, int, int*, char*);

/* ---- expandare manuala pentru #define NAME(args) ... ## ... (GLSL ES nu are token pasting) ---- */
#define PM_MAX 48
typedef struct { char name[48]; int np; char par[8][32]; char* body; } pm_t;

static const char* pm_lend(const char* p) {          /* sfarsitul liniei logice (cu '\' continuare) */
    for (;;) {
        const char* e = strchr(p, '\n');
        if (!e) return p + strlen(p);
        const char* b = e;
        if (b > p && b[-1] == '\r') b--;
        if (b > p && b[-1] == '\\') { p = e + 1; continue; }
        return e;
    }
}

static int pm_name_in_list(const char* s, size_t n, const char (*allow)[48], int nallow) {
    for (int i = 0; i < nallow; i++)
        if (strlen(allow[i]) == n && !memcmp(allow[i], s, n)) return 1;
    return 0;
}

static int pm_body_uses_any(const char* body, const char (*allow)[48], int nallow) {
    for (const char* p = body; *p; ) {
        if (!lf_idch(*p)) { p++; continue; }
        const char* q = p;
        while (lf_idch(*q)) q++;
        if (pm_name_in_list(p, (size_t)(q - p), allow, nallow)) return 1;
        p = q;
    }
    return 0;
}

static int pm_parse_deps(pm_t* m, const char* q, const char* e,
                         const char (*allow)[48], int nallow) {   /* q dupa "#define" */
    while (*q == ' ' || *q == '\t') q++;
    const char* nm = q;
    while (lf_idch(*q)) q++;
    size_t nl = (size_t)(q - nm);
    if (!nl || nl >= 48 || *q != '(') return 0;
    memcpy(m->name, nm, nl); m->name[nl] = 0;
    q++; m->np = 0;
    for (;;) {
        while (q < e && (*q == ' ' || *q == '\t')) q++;
        const char* a = q;
        while (q < e && lf_idch(*q)) q++;
        size_t al = (size_t)(q - a);
        if (!al || al >= 32 || m->np >= 8) return 0;
        memcpy(m->par[m->np], a, al); m->par[m->np++][al] = 0;
        while (q < e && (*q == ' ' || *q == '\t')) q++;
        if (*q == ',') { q++; continue; }
        if (*q == ')') { q++; break; }
        return 0;
    }
    gl_sb b = { 0 };
    for (; q < e; q++) {                              /* corp, fara "\<newline>" */
        if (*q == '\\' && (q[1] == '\n' || (q[1] == '\r' && q[2] == '\n'))) {
            sb_put(&b, " ", 1);
            q += (q[1] == '\r') ? 2 : 1;
            continue;
        }
        sb_put(&b, q, 1);
    }
    int has_paste = b.p && strstr(b.p, "##") != NULL;
    int dep = b.p && !has_paste && nallow > 0 && pm_body_uses_any(b.p, allow, nallow);
    if (!b.p || (!has_paste && !dep && strncmp(m->name, "gpu_attr_load_", 14))) { free(b.p); return 0; }
    m->body = b.p;
    return 1;
}

static int pm_parse(pm_t* m, const char* q, const char* e) {
    return pm_parse_deps(m, q, e, NULL, 0);
}

static void pm_expand(gl_sb* o, const pm_t* m, const char (*arg)[256]) {
    gl_sb t = { 0 };
    for (const char* p = m->body; *p; ) {
        if (lf_alpha(*p)) {
            const char* j = p;
            while (lf_idch(*j)) j++;
            int k;
            for (k = 0; k < m->np; k++)
                if (strlen(m->par[k]) == (size_t)(j - p) && !memcmp(m->par[k], p, (size_t)(j - p))) break;
            if (k < m->np) sb_put(&t, arg[k], strlen(arg[k]));
            else sb_put(&t, p, (size_t)(j - p));
            p = j;
            continue;
        }
        sb_put(&t, p, 1); p++;
    }
    if (!t.p) return;
    for (const char* p = t.p; *p; ) {                 /* scoate "  ##  " */
        if (p[0] == '#' && p[1] == '#') {
            while (o->n && (o->p[o->n-1] == ' ' || o->p[o->n-1] == '\t')) o->p[--o->n] = 0;
            p += 2;
            while (*p == ' ' || *p == '\t') p++;
            continue;
        }
        sb_put(o, p, 1); p++;
    }
    free(t.p);
}

static int pm_pass(const char* s, gl_sb* o, const pm_t* pm, int npm) {
    int changed = 0, bol = 1;
    for (const char* p = s; *p; ) {
        if (bol) {
            const char* q = p;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == '#') {                          /* directiva: copiata neschimbata */
                const char* e = pm_lend(p);
                sb_put(o, p, (size_t)(e - p));
                p = e;
                if (*p) { sb_put(o, "\n", 1); p++; }
                continue;
            }
            bol = 0;
        }
        if (*p == '\n') { sb_put(o, p, 1); p++; bol = 1; continue; }
        if (lf_alpha(*p) && (p == s || !lf_idch(p[-1]))) {
            const char* j = p;
            while (lf_idch(*j)) j++;
            int k;
            for (k = 0; k < npm; k++)
                if (strlen(pm[k].name) == (size_t)(j - p) && !memcmp(pm[k].name, p, (size_t)(j - p))) break;
            if (k < npm) {
                const char* a = j;
                while (*a == ' ' || *a == '\t' || *a == '\n' || *a == '\r') a++;
                if (*a == '(') {
                    char arg[8][256];
                    int na = 0, depth = 0, ok = 0;
                    const char* st = a + 1;
                    const char* c = a;
                    for (; *c; c++) {
                        if (*c == '(') depth++;
                        else if (*c == ')' || (*c == ',' && depth == 1)) {
                            if (*c == ')' && --depth == 0) ok = 1;
                            if (depth == 0 || *c == ',') {
                                size_t l = (size_t)(c - st);
                                const char* x = st;
                                while (l && (*x == ' ' || *x == '\t' || *x == '\n')) { x++; l--; }
                                while (l && (x[l-1] == ' ' || x[l-1] == '\t' || x[l-1] == '\n')) l--;
                                if (na < 8 && l < 256) { memcpy(arg[na], x, l); arg[na][l] = 0; na++; }
                                else { ok = 0; break; }
                                st = c + 1;
                            }
                            if (ok) break;
                        }
                    }
                    if (ok && na == pm[k].np) {
                        pm_expand(o, &pm[k], (const char (*)[256])arg);
                        for (const char* n = p; n <= c; n++)      /* pastreaza numarul de linii */
                            if (*n == '\n') sb_put(o, "\n", 1);
                        p = c + 1;
                        changed = 1;
                        continue;
                    }
                }
            }
            sb_put(o, p, (size_t)(j - p));
            p = j;
            continue;
        }
        sb_put(o, p, 1); p++;
    }
    return changed;
}

/* NULL = nimic de facut; altfel sursa noua (caller face free) */
static char* gl_expand_paste(const char* src) {
    pm_t pm[PM_MAX]; int npm = 0;
    char allow[PM_MAX][48]; int nallow = 0;
    /* pre-scan for function-like macros that use token pasting; also allow
     * helper macros that reference those paste macros to be expanded */
    for (const char* p = src; *p; ) {
        const char* e = pm_lend(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "#define", 7) && (q[7] == ' ' || q[7] == '\t')) {
            q += 7;
            while (q < e && (*q == ' ' || *q == '\t')) q++;
            const char* nm = q;
            while (q < e && lf_idch(*q)) q++;
            size_t nl = (size_t)(q - nm);
            if (nl && nl < 48 && q < e && *q == '(') {
                int has = 0;
                for (const char* z = q; z + 1 < e; z++)
                    if (z[0] == '#' && z[1] == '#') { has = 1; break; }
                if (has && nallow < PM_MAX) {
                    memcpy(allow[nallow], nm, nl); allow[nallow][nl] = 0; nallow++;
                }
            }
        }
        if (*e) p = e + 1; else p = e;
    }
    gl_sb out = { 0 };
    for (const char* p = src; *p; ) {
        const char* e = pm_lend(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        int done = 0;
        if (npm < PM_MAX && !strncmp(q, "#define", 7) && (q[7] == ' ' || q[7] == '\t')
            && pm_parse_deps(&pm[npm], q + 7, e, allow, nallow)) {
            if (nallow < PM_MAX) {
                size_t nml = strlen(pm[npm].name);
                if (!pm_name_in_list(pm[npm].name, nml, allow, nallow)) {
                    memcpy(allow[nallow], pm[npm].name, nml + 1); nallow++;
                }
            }
            npm++;
            for (const char* c = p; c < e; c++) if (*c == '\n') sb_put(&out, "\n", 1);
            done = 1;                                 /* definitia devine linii goale */
        }
        if (!done) sb_put(&out, p, (size_t)(e - p));
        if (*e) { sb_put(&out, "\n", 1); p = e + 1; } else p = e;
    }
    if (!npm) { free(out.p); return NULL; }
    for (int it = 0; it < 4; it++) {       
        gl_sb nx = { 0 };
        int ch = pm_pass(out.p, &nx, pm, npm);
        free(out.p); out.p = nx.p ? nx.p : strdup("");
        if (!ch) break;
    }
    for (int i = 0; i < npm; i++) free(pm[i].body);
    if (getenv("GLX_LITFIX_DEBUG") && strstr(out.p, "##"))
        fprintf(stderr, "[paste] atentie: au ramas '##' in sursa\n");
    return out.p;
}

static unsigned char df_flag[4096];   /* shaders with "not defined": deferred compilation */

/* All _enum_decl blocks in translated shaders use uint underlying type.
 * Pre-suffix integer literals inside them so we do not depend on exact error line reporting. */
static char* lf_fix_enum_literals(const char* text) {
    size_t n = strlen(text);
    gl_sb o = { 0 };
    int in_enum = 0, changed = 0;
    size_t i = 0;
    while (i < n) {
        size_t le = i;
        while (le < n && text[le] != '\n') le++;
        const char* l = text + i;
        size_t ll = le - i;
        if (!in_enum) {
            size_t k = 0;
            while (k < ll && (l[k] == ' ' || l[k] == '\t')) k++;
            if (k + 11 <= ll && !memcmp(l + k, "_enum_decl(", 11)) in_enum = 1;
        }
        if (!in_enum) {
            sb_put(&o, l, ll);
        } else {
            for (size_t k = 0; k < ll; ) {
                char c = l[k];
                if (c == '/' && k + 1 < ll && l[k + 1] == '/') {
                    sb_put(&o, l + k, ll - k); k = ll; break;
                }
                if (lf_digit(c) && !(k > 0 && (lf_alpha(l[k-1]) || lf_digit(l[k-1]) || l[k-1] == '_' || l[k-1] == '.'))) {
                    size_t j = k;
                    int is_float = 0, is_u = 0;
                    if (c == '0' && j + 1 < ll && (l[j+1] == 'x' || l[j+1] == 'X')) {
                        j += 2;
                        while (j < ll && ((l[j] >= '0' && l[j] <= '9') ||
                               (l[j] >= 'a' && l[j] <= 'f') || (l[j] >= 'A' && l[j] <= 'F'))) j++;
                        if (j < ll && (l[j] == 'u' || l[j] == 'U')) { is_u = 1; j++; }
                    } else {
                        while (j < ll && lf_digit(l[j])) j++;
                        if (j < ll && l[j] == '.') { is_float = 1; j++; while (j < ll && lf_digit(l[j])) j++; }
                        if (j < ll && (l[j] == 'e' || l[j] == 'E')) {
                            is_float = 1; j++;
                            if (j < ll && (l[j] == '+' || l[j] == '-')) j++;
                            while (j < ll && lf_digit(l[j])) j++;
                        }
                        if (j < ll && (l[j] == 'f' || l[j] == 'F')) { is_float = 1; j++; }
                        else if (j < ll && (l[j] == 'u' || l[j] == 'U')) { is_u = 1; j++; }
                    }
                    if (!is_float) {
                        // Keep the suffix inside the literal token (append before existing f/u was consumed into j).
                        sb_put(&o, l + k, j - k);
                        if (!is_u) {
                            // Strip nothing: j already includes suffix if any; append 'u' right after digits/hex.
                            // For hex/plain digits without suffix a direct 'u' is valid; for float we skipped above.
                            sb_put(&o, "u", 1);
                            changed = 1;
                        }
                    } else {
                        sb_put(&o, l + k, j - k);
                    }
                    k = j; continue;
                }
                sb_put(&o, l + k, 1);
                k++;
            }
        }
        if (in_enum && ll >= 9) {
            for (size_t k = 0; k + 9 <= ll; k++)
                if (!memcmp(l + k, "_enum_end", 9)) { in_enum = 0; break; }
        }
        if (le < n) { sb_put(&o, "\n", 1); i = le + 1; }
        else i = le;
    }
    if (!changed) { free(o.p); return NULL; }
    return o.p;
}

/* For a uint declaration initialized with a ?: expression, suffix bare integer
 * literals in the branches with u. Works across multiple lines. */
static int lf_stmt_is_uint_decl(const char* l, size_t ll) {
    size_t k = 0;
    while (k < ll && (l[k] == ' ' || l[k] == '\t')) k++;
    if (k + 5 <= ll && !memcmp(l + k, "const", 5)) {
        k += 5; while (k < ll && (l[k] == ' ' || l[k] == '\t')) k++;
    }
    if (k + 5 > ll || memcmp(l + k, "uint", 4)) return 0;
    k += 4;
    if (k >= ll || (l[k] != ' ' && l[k] != '\t')) return 0;
    while (k < ll && (l[k] == ' ' || l[k] == '\t')) k++;
    if (k >= ll || !(lf_alpha(l[k]) || l[k] == '_')) return 0;
    while (k < ll && lf_idch(l[k])) k++;
    while (k < ll && (l[k] == ' ' || l[k] == '\t')) k++;
    return k < ll && l[k] == '=' && !(k + 1 < ll && l[k + 1] == '=');
}

static char* lf_fix_uint_ternaries(const char* text) {
    size_t n = strlen(text);
    gl_sb o = { 0 };
    int changed = 0;
    size_t i = 0;
    while (i < n) {
        // find current line
        size_t le = i;
        while (le < n && text[le] != '\n') le++;
        const char* l = text + i; size_t ll = le - i;
        int is_decl = lf_stmt_is_uint_decl(l, ll);
        size_t stmt_end = le;
        int has_q = 0;
        if (is_decl) {
            for (size_t p = i; p < n; p++) if (text[p] == '?') { has_q = 1; break; }
            // restrict ? search to statement end: find ';' scanning lines
            size_t p = i; int found_semi = 0;
            while (p < n) {
                size_t q = p; while (q < n && text[q] != '\n') q++;
                int semi = 0;
                for (size_t r = p; r < q; r++) if (text[r] == ';') { semi = 1; break; }
                if (semi) { stmt_end = q; found_semi = 1; break; }
                p = q < n ? q + 1 : q;
            }
            if (!found_semi) stmt_end = le;
            has_q = 0;
            for (size_t p = i; p < stmt_end; p++) if (text[p] == '?') { has_q = 1; break; }
        }
        if (!is_decl || !has_q) {
            sb_put(&o, l, ll);
        } else {
            // output all lines up to stmt_end, suffixes u after first '?'
            int after_q = 0;
            size_t p = i;
            while (p < stmt_end) {
                size_t q = p; while (q < stmt_end && text[q] != '\n') q++;
                // process line [p,q)
                for (size_t k = p; k < q; ) {
                    char c = text[k];
                    if (c == '/' && k + 1 < q && text[k + 1] == '/') {
                        sb_put(&o, text + k, q - k); k = q; break;
                    }
                    if (c == '?') after_q = 1;
                    if (after_q && lf_digit(c) && !(k > p && (lf_alpha(text[k-1]) || lf_digit(text[k-1]) || text[k-1] == '_' || text[k-1] == '.'))) {
                        size_t j = k; int is_float = 0, is_u = 0;
                        if (c == '0' && j + 1 < q && (text[j+1] == 'x' || text[j+1] == 'X')) {
                            j += 2;
                            while (j < q && ((text[j] >= '0' && text[j] <= '9') || (text[j] >= 'a' && text[j] <= 'f') || (text[j] >= 'A' && text[j] <= 'F'))) j++;
                            if (j < q && (text[j] == 'u' || text[j] == 'U')) { is_u = 1; j++; }
                        } else {
                            while (j < q && lf_digit(text[j])) j++;
                            if (j < q && text[j] == '.') { is_float = 1; j++; while (j < q && lf_digit(text[j])) j++; }
                            if (j < q && (text[j] == 'e' || text[j] == 'E')) { is_float = 1; j++; if (j < q && (text[j] == '+' || text[j] == '-')) j++; while (j < q && lf_digit(text[j])) j++; }
                            if (j < q && (text[j] == 'f' || text[j] == 'F')) { is_float = 1; j++; }
                            else if (j < q && (text[j] == 'u' || text[j] == 'U')) { is_u = 1; j++; }
                        }
                        sb_put(&o, text + k, j - k);
                        if (!is_float && !is_u) { sb_put(&o, "u", 1); changed = 1; }
                        k = j; continue;
                    }
                    sb_put(&o, text + k, 1);
                    k++;
                }
                if (q < stmt_end) {
                    sb_put(&o, "\n", 1);
                    p = q + 1;
                } else p = q;
            }
            i = stmt_end;
            if (i < n) { sb_put(&o, "\n", 1); i++; }
            continue;
        }
        if (le < n) { sb_put(&o, "\n", 1); i = le + 1; }
        else i = le;
    }
    if (!changed) { free(o.p); return NULL; }
    return o.p;
}

GLC void glDeleteShader(unsigned sh) {
    sh_life_shader_deleted(sh);
    RP(glDeleteShader, F_ui)(sh);
}

GLC void glCompileShader(unsigned sh) {
    lf_dbg_sh = sh;
    unsigned e0 = RP(glGetError, unsigned (*)(void))();
    if (e0 && gl_emul_debug_enabled()) fprintf(stderr, "[gl-err] pre-compile sh=%u err=0x%x\n", sh, e0);

    double pf_c0 = pf_on() ? pf_now_ms() : 0.0;
    RP(glCompileShader, F_ui)(sh);
    if (pf_on()) fprintf(stderr, "[prof] C sh=%u ms=%.2f rss=%ld\n", sh, pf_now_ms() - pf_c0, pf_rss_kb());
    char* t = sh_tr_get_dup(sh);
    if (!t) {
        int ok = 0;
        RP(glGetShaderiv, F_gsiv)(sh, 0x8B81, &ok);
        if (!ok) {
            char buf[2048]; int n = 0;
            RP(glGetShaderInfoLog, F_gsil)(sh, sizeof buf, &n, buf);
            fprintf(stderr, "[glsl-err] shader %u: %s\n", sh, buf);
        }
        unsigned e1 = RP(glGetError, unsigned (*)(void))();
        if (e1 && gl_emul_debug_enabled()) fprintf(stderr, "[gl-err] post-compile sh=%u err=0x%x\n", sh, e1);
        return;                                           /* not a shader translated by us */
    }
    int ok = 0;
    RP(glGetShaderiv, F_gsiv)(sh, 0x8B81, &ok);          /* COMPILE_STATUS */
    if (ok) {
        free(t);
        unsigned e1 = RP(glGetError, unsigned (*)(void))();
        if (e1 && gl_emul_debug_enabled()) fprintf(stderr, "[gl-err] post-compile sh=%u err=0x%x\n", sh, e1);
        return;
    }

    char* cur = t;
    int fixed = 0;
    int deferred = 0;
    int lf_iters = 0;
    int fwd_used = 0;
    if (!getenv("GLX_NO_LITFIX")) {
        /* Mali rejects passing readonly/writeonly buffer members to function
         * calls; keep qualifiers for validation, and strip only on that error. */
        char qlog[2048];
        qlog[0] = 0;
        RP(glGetShaderInfoLog, F_gsil)(sh, (int)sizeof qlog, NULL, qlog);
        if (strstr(qlog, "Function call discards") && strstr(qlog, "qualifier")) {
            char* cp = strdup(cur);
            if (cp) {
                gl_strip_buffer_qual(cp, strlen(cp));
                if (!strcmp(cp, cur)) { free(cp); cp = NULL; }
            }
            if (cp) {
                if (cur != t) free(cur);
                cur = cp;
                const char* qsrc = cur;
                RP(glShaderSource, F_shsrc)(sh, 1, &qsrc, NULL);
                RP(glCompileShader, F_ui)(sh);
                RP(glGetShaderiv, F_gsiv)(sh, 0x8B81, &ok);
                if (ok) fixed = 1;
            }
        }
        char* pre = lf_fix_enum_literals(cur);
        if (pre) { if (cur != t) free(cur); cur = pre; }
        pre = lf_fix_uint_ternaries(cur);
        if (pre) { if (cur != t) free(cur); cur = pre; }
        if (cur != t) {
            const char* psrc = cur;
            RP(glShaderSource, F_shsrc)(sh, 1, &psrc, NULL);
            RP(glCompileShader, F_ui)(sh);
            RP(glGetShaderiv, F_gsiv)(sh, 0x8B81, &ok);
            if (ok) fixed = 1;
        }
        for (; lf_iters < 512 && !fixed && !deferred; lf_iters++) {
            char log[4096];
            log[0] = 0;
            RP(glGetShaderInfoLog, F_gsil)(sh, (int)sizeof log, NULL, log);
            if (strstr(log, "not defined") || strstr(log, "Missing main")) { deferred = 1; break; }
            char* nw = NULL;
            if (strstr(log, "Function call discards") && strstr(log, "qualifier")) {
                char* cp = strdup(cur);
                if (cp) { gl_strip_buffer_qual(cp, strlen(cp)); if (strcmp(cp, cur)) nw = cp; else free(cp); }
            }
            if (!nw && strstr(log, "Switch condition and case label"))
                nw = lf_fix_switch_cases(cur, log);
            if (!nw) nw = gl_promote_errors(cur, log, 0);
            if (!nw && fwd_used < 512) { nw = gl_promote_forward(cur, log); if (nw) fwd_used++; }
            if (!nw) break;
            if (!strcmp(nw, cur)) { free(nw); break; }   /* no textual progress */
            if (cur != t) free(cur);
            cur = nw;
            const char* src = cur;
            RP(glShaderSource, F_shsrc)(sh, 1, &src, NULL);
            RP(glCompileShader, F_ui)(sh);
            RP(glGetShaderiv, F_gsiv)(sh, 0x8B81, &ok);
            if (!ok) {
                char l3[512]; l3[0] = 0;
                RP(glGetShaderInfoLog, F_gsil)(sh, sizeof l3, NULL, l3);
                if (strstr(l3, "Missing main") || strstr(l3, "not defined")) deferred = 1;
            }
            if (getenv("GLX_LITFIX_DEBUG")) {
                char l2[2048]; l2[0] = 0;
                RP(glGetShaderInfoLog, F_gsil)(sh, sizeof l2, NULL, l2);
                fprintf(stderr, "[litfix] sh=%u iter %d ok=%d log: %.400s\n", sh, lf_iters, ok, l2);
            }
            if (ok) fixed = 1;
        }
        if (!fixed && !deferred && lf_iters >= 512)
            fprintf(stderr, "[litfix] shader %u exhausted %d passes\n", sh, lf_iters);
    }
    if (deferred) {
        if (cur != t) free(t);
        sh_tr_store(sh, cur);                       /* keep source (litfix-patched) */
        if (sh < sizeof df_flag) df_flag[sh] = 1;
        const char* dm = "#version 320 es\nvoid main(){}\n";   /* dummy: COMPILE_STATUS = true */
        RP(glShaderSource, F_shsrc)(sh, 1, &dm, NULL);
        RP(glCompileShader, F_ui)(sh);
        unsigned e1 = RP(glGetError, unsigned (*)(void))();
        if (e1 && gl_emul_debug_enabled()) fprintf(stderr, "[gl-err] post-compile sh=%u err=0x%x\n", sh, e1);
        return;
    }
    if (fixed) {
        fprintf(stderr, "[glsl] shader %u: promoted int->float literals/macros on error lines (GLSL ES does not convert implicitly)\n", sh);
        sh_tr_store(sh, cur);                             /* cur: taken by store */
        free(t);
    } else {
        char fail_log[512];
        fail_log[0] = 0;
        if (!deferred && !getenv("GLX_NO_LITFIX"))
            RP(glGetShaderInfoLog, F_gsil)(sh, sizeof fail_log, NULL, fail_log);
        if (!deferred && !getenv("GLX_NO_LITFIX"))
            fprintf(stderr, "[litfix] retry failed sh=%u after %d passes: %.300s\n", sh, lf_iters, fail_log);
        const char* fd = getenv("GLX_DUMP_FAIL");
        if (fd && *fd) {
            static int dumpseq;
            char path[256];
            snprintf(path, sizeof path, "%s.%u.%d", fd, sh, ++dumpseq);
            FILE* ff = fopen(path, "wb");
            if (ff) { fputs(cur ? cur : t, ff); fclose(ff); }
            fprintf(stderr, "[litfix] dumped %s\n", path);
            snprintf(path, sizeof path, "%s.%u.%d.orig", fd, sh, dumpseq);
            ff = fopen(path, "wb");
            if (ff) { fputs(t, ff); fclose(ff); }
            char* raw_src = sh_get_dup(sh);
            if (raw_src) {
                snprintf(path, sizeof path, "%s.%u.%d.raw", fd, sh, dumpseq);
                ff = fopen(path, "wb");
                if (ff) { fputs(raw_src, ff); fclose(ff); }
                free(raw_src);
            }
        }
        if (cur != t) free(cur);
        const char* src = t;
        RP(glShaderSource, F_shsrc)(sh, 1, &src, NULL);   /* initial source: app log = original log */
        RP(glCompileShader, F_ui)(sh);
        char buf[2048]; int n = 0;
        RP(glGetShaderInfoLog, F_gsil)(sh, sizeof buf, &n, buf);
        fprintf(stderr, "[glsl-err] shader %u: %s\n", sh, buf);
        lf_dump_lines(t, buf);
        free(t);
    }

    unsigned e1 = RP(glGetError, unsigned (*)(void))();
    if (e1 && gl_emul_debug_enabled()) fprintf(stderr, "[gl-err] post-compile sh=%u err=0x%x\n", sh, e1);
}


typedef void (*DF_gas)(unsigned, int, int*, unsigned*);
typedef void (*DF_uu)(unsigned, unsigned);

static int df_dup(const char* s, size_t l, const char* base) {
    size_t e = l;
    for (size_t i = 0; i < l; i++) if (s[i] == '(') { e = i; break; }
    while (e > 0 && !lf_idch(s[e - 1])) e--;
    size_t b = e;
    while (b > 0 && lf_idch(s[b - 1])) b--;
    if (b == e || e - b >= 64) return 0;
    char nm[64]; memcpy(nm, s + b, e - b); nm[e - b] = 0;
    return gl_word(base, strlen(base), nm);
}

/* append definitions from s; skip directives and declarations already present in base */
static void df_append(gl_sb* o, const char* s, const char* base) {
    size_t n = strlen(s), st = 0; int depth = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (depth == 0 && st == i) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { st = i + 1; continue; }
            if (c == '#') { while (i < n && s[i] != '\n') i++; st = i + 1; continue; }
        }
        if (c == '{') depth++;
        else if (c == '}' && depth > 0 && --depth == 0) {
            sb_put(o, s + st, i + 1 - st); sb_put(o, "\n", 1); st = i + 1;
        } else if (c == ';' && depth == 0) {
            if (!df_dup(s + st, i - st, base)) { sb_put(o, s + st, i + 1 - st); sb_put(o, "\n", 1); }
            st = i + 1;
        }
    }
}

GLC void glAttachShader(unsigned prog, unsigned sh);
GLC void glDetachShader(unsigned prog, unsigned sh);

static void df_prepare(unsigned p) {
    unsigned sh[16]; int cnt = 0;
    RP(glGetAttachedShaders, DF_gas)(p, 16, &cnt, sh);
    for (int t = 0; t < 2; t++) {
        unsigned want = t ? 0x8B31 : 0x8B30, grp[16]; int ng = 0;
        for (int i = 0; i < cnt; i++) {
            int ty = 0;
            if (sh[i] >= sizeof df_flag || !df_flag[sh[i]]) continue;
            RP(glGetShaderiv, F_gsiv)(sh[i], 0x8B4F, &ty);
            if ((unsigned)ty == want && ng < 16) grp[ng++] = sh[i];
        }
        if (!ng) continue;
        char* base = sh_tr_get_dup(grp[0]);
        if (!base) continue;
        gl_sb m = { 0 };
        sb_put(&m, base, strlen(base));
        for (int k = 1; k < ng; k++) {
            char* o = sh_tr_get_dup(grp[k]);
            if (o) { sb_put(&m, "\n", 1); df_append(&m, o, base); free(o); }
        }
        free(base);
        for (int k = 0; k < ng; k++) df_flag[grp[k]] = 0;
        const char* src = m.p;
        RP(glShaderSource, F_shsrc)(grp[0], 1, &src, NULL);
        sh_tr_store(grp[0], strdup(m.p));
        for (int k = 1; k < ng; k++) RP(glDetachShader, DF_uu)(p, grp[k]);
        if (getenv("GLX_LITFIX_DEBUG"))
            fprintf(stderr, "[defer] prog %u: merged %d shaders into %u\n", p, ng, grp[0]);
        glCompileShader(grp[0]);
        free(m.p);
    }
}

  /* "vec2 x = textureSize(...)" -> "vec2 x = vec2(textureSize(...))" (ES has no implicit ivec -> vec) */
static char* ts_wrap(char* s) {
    static const char* const vt[] = { "vec2", "vec3" };
    size_t n = strlen(s);
    gl_sb o = { 0 };
    size_t i = 0;
    while (i < n) {
        int hit = 0;
        for (int t = 0; t < 2 && !hit; t++) {
            size_t vl = 4;
            if (i + vl > n || memcmp(s + i, vt[t], vl) || (i && gl_idch(s[i - 1]))) continue;
            size_t j = i + vl;
            if (j < n && gl_idch(s[j])) continue;
            while (j < n && s1d_ws(s[j])) j++;
            size_t k = j;
            while (k < n && gl_idch(s[k])) k++;
            if (k == j) continue;
            while (k < n && s1d_ws(s[k])) k++;
            if (k >= n || s[k] != '=' || s[k + 1] == '=') continue;
            k++;
            while (k < n && s1d_ws(s[k])) k++;
            if (k + 11 > n || memcmp(s + k, "textureSize", 11) || (k + 11 < n && gl_idch(s[k + 11]))) continue;
            size_t p = k + 11;
            while (p < n && s1d_ws(s[p])) p++;
            if (p >= n || s[p] != '(') continue;
            int d = 0; size_t e = p;
            for (; e < n; e++) {
                if (s[e] == '(') d++;
                else if (s[e] == ')' && --d == 0) { e++; break; }
            }
            if (d) continue;
            sb_put(&o, s + i, k - i);
            sb_put(&o, vt[t], 4);
            sb_put(&o, "(", 1);
            sb_put(&o, s + k, e - k);
            sb_put(&o, ")", 1);
            i = e; hit = 1;
        }
        if (!hit) { sb_put(&o, s + i, 1); i++; }
    }
    return o.p ? o.p : s;
}