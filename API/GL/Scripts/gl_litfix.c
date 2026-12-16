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
static __thread char lf_mac[256][48];
static __thread int  lf_nmac;

static void lf_scan_macros(const char* t) {
    lf_nmac = 0;
    for (const char* p = t; *p && lf_nmac < 256; ) {
        const char* e = strchr(p, '\n');
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "#define", 7) && (q[7] == ' ' || q[7] == '\t')) {
            q += 7;
            while (*q == ' ' || *q == '\t') q++;
            const char* nm = q;
            while (lf_idch(*q)) q++;
            size_t nl = (size_t)(q - nm);
            if (nl && nl < 48 && (*q == ' ' || *q == '\t')) {          /* object-like, not NAME( */
                while (*q == ' ' || *q == '\t') q++;
                const char* d = q;
                while (lf_digit(*q)) q++;
                if (q > d) {
                    while (*q == ' ' || *q == '\t' || *q == '\r') q++;
                    if (*q == 0 || *q == '\n' || (q[0] == '/' && (q[1] == '/' || q[1] == '*'))) {
                        memcpy(lf_mac[lf_nmac], nm, nl);
                        lf_mac[lf_nmac++][nl] = 0;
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

/* int / uint variable declarations in translated source; on error lines wrap in float(...) / uint(...) near binops */
typedef struct { char name[48]; unsigned char kind; } lf_var;   /* 1 = int, 2 = uint */
static __thread lf_var lf_iv[512];
static __thread int  lf_niv;

static int lf_type_token(const char* p, size_t* tl) {
    static const struct { const char* s; unsigned char k; } ty[] = {
        { "uint32_t", 2 }, { "int32_t", 1 },
        { "uint", 2 }, { "int", 1 },
        { "uint2", 2 }, { "uint3", 2 }, { "uint4", 2 },
        { "uvec2", 2 }, { "uvec3", 2 }, { "uvec4", 2 },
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
        size_t start = !memcmp(p, "float", 5) ? 5 : !memcmp(p, "double", 6) ? 6
                     : (!memcmp(p, "vec", 3) || !memcmp(p, "mat", 3)) ? 3
                     : !memcmp(p, "half", 4) ? 4 : 4;
        int ok = 1;
        for (size_t k = start; k < l; k++)
            if (!((p[k] >= '0' && p[k] <= '9') || p[k] == 'x' || p[k] == 'X')) { ok = 0; break; }
        if (ok) { *tl = l; return 3; }
    }
    return 0;
}

static void lf_add_var(const char* nm, size_t nl, int kind) {
    if (!nl || nl >= 48 || lf_niv >= 512) return;
    for (int i = 0; i < lf_niv; i++)
        if (strlen(lf_iv[i].name) == nl && !memcmp(lf_iv[i].name, nm, nl)) return;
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

static __thread char lf_ifn[128][48];
static __thread int  lf_nifn;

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
        if (*p == '\n') { at_bol = 1; continue; }
        if (in_pp) continue;
        if (p != t && lf_idch(p[-1])) continue;
        size_t tl = 0;
        int kind = lf_type_token(p, &tl);
        if (kind != 1 && kind != 2) continue;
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
            if (strlen(lf_ifn[i]) == nl && !memcmp(lf_ifn[i], nm, nl)) { dup = 1; break; }
        if (!dup && lf_nifn < 128) {
            memcpy(lf_ifn[lf_nifn], nm, nl);
            lf_ifn[lf_nifn++][nl] = 0;
        }
    }
}

static int lf_is_intfunc(const char* s, size_t n) {
    for (int i = 0; i < lf_nifn; i++)
        if (strlen(lf_ifn[i]) == n && !memcmp(lf_ifn[i], s, n)) return 1;
    return 0;
}

static void lf_scan_intvars(const char* t) {
    lf_niv = 0;
    lf_scan_enums(t);
    lf_scan_uint_fields(t);
    lf_scan_intfuncs(t);
    int at_bol = 1, in_pp = 0;
    for (const char* p = t; *p && lf_niv < 512; p++) {
        if (at_bol) {
            const char* q = p;
            while (*q == ' ' || *q == '\t') q++;
            in_pp = (*q == '#');
            at_bol = 0;
        }
        if (*p == '\n') { at_bol = 1; continue; }
        if (in_pp) continue;
        if (p != t && lf_idch(p[-1])) continue;
        size_t tl = 0;
        int kind = lf_type_token(p, &tl);
        if (kind != 1 && kind != 2) continue;
        const char* q = p + tl;
        while (*q == ' ' || *q == '\t') q++;
        if (!lf_alpha(*q)) continue;                 /* int( / uint( */
        const char* nm = q;
        while (lf_idch(*q)) q++;
        size_t nl = (size_t)(q - nm);
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '(' || nl >= 48) continue;         /* function declaration */
        int dup = 0;
        for (int i = 0; i < lf_niv; i++)
            if (strlen(lf_iv[i].name) == nl && !memcmp(lf_iv[i].name, nm, nl)) { dup = 1; break; }
        if (!dup) {
            memcpy(lf_iv[lf_niv].name, nm, nl);
            lf_iv[lf_niv].name[nl] = 0;
            lf_iv[lf_niv].kind = (unsigned char)kind;
            lf_niv++;
        }
    }
}

static int lf_var_kind(const char* s, size_t n) {
    for (int i = 0; i < lf_niv; i++)
        if (strlen(lf_iv[i].name) == n && !memcmp(lf_iv[i].name, s, n))
            return lf_iv[i].kind == 1 || lf_iv[i].kind == 2 ? lf_iv[i].kind : 0;
    return 0;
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

static int lf_has_uintish(const char* s, size_t n) {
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
        int k = lf_var_kind(s + i, j - i);
        if (k == 1) mask |= 1;
        else if (k == 2) mask |= 2;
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
static int gl_promote_line(gl_sb* b, const char* s, size_t n, int mode) {
    size_t i = 0;
    int changed = 0, br = 0;
      int pst[32], pd = 0, pend = 0;
    int want_u = (mode == LF_UINT || mode == LF_CALL);
    int u_decl = want_u && lf_uint_decl_line(s, n);
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i < n && s[i] == '#') { sb_put(b, s, n); return 0; }                 /* preprocessor directive */
    if (mode == LF_UINT) {
        int tm = lf_line_type_mask(s, n);
        if (!(lf_has_uintish(s, n) || (tm & 2)) && (tm & 1)) {
            sb_put(b, s, n); return 0;                                       /* wrong line for uint fix */
        }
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
        if (is_for) { sb_put(b, s, n); return 0; }                           /* loop counters stay int */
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
                        if (!lf_preceded_by_float_cast(s, i)) {
                            sb_put(b, "float(", 6);
                            sb_put(b, s + i, m - i);
                            sb_put(b, ")", 1);
                            changed = 1; i = m; continue;
                        }
                    }
                }
            }
            if (!is_layout && br == 0 && !lf_prefix_access(s, i)) {
                int vk = lf_var_kind(s + i, j - i);
                if (vk == 1 && (mode == LF_FLOAT || (mode == LF_UINT && uctx))) {
                    size_t e = lf_expr_end(s, n, j);
                    if (!lf_assign_target(s, n, e) && lf_binop_adjacent(s, n, i, e)) {
                        const char* open = mode == LF_FLOAT ? "float(" : "uint(";
                        sb_put(b, open, strlen(open));
                        sb_put(b, s + i, e - i);
                        sb_put(b, ")", 1);
                        changed = 1; i = e; continue;
                    }
                }
            }
            if (!is_layout && !lf_prefix_access(s, i) && !lf_assign_target(s, n, j)
                && lf_is_intmacro(s + i, j - i)) {
                int ok = (mode == LF_FLOAT)
                    ? (lf_binop_adjacent(s, n, i, j) || lf_after_kw(s, i, "return")
                       || lf_line_start(s, i))
                    : (mode == LF_CALL || u_decl || lf_line_start(s, i)
                       || lf_binop_adjacent(s, n, i, j)
                       || lf_after_kw(s, i, "return") || lf_after_kw(s, i, "case"));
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
            if (!is_float && !is_u && (br == 0 || mode == LF_UINT) &&
    !(pd > 0 && pd <= 32 && pst[pd - 1]) &&
    (!is_hex && ((mode == LF_FLOAT) ||
     (want_u && !(lf_unary_sign_before(s, i) && mode == LF_UINT) &&
      (mode == LF_CALL || u_decl || lf_line_start(s, i)
               || lf_binop_adjacent(s, n, i, j)
               || lf_after_kw(s, i, "return") || lf_after_kw(s, i, "case")))))) {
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
    if (!changed && mode == LF_UINT && lf_allow_fb) {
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
                lhs_ok = (nl && lf_var_kind(s + ls, nl) == 2);
            }
        }
        if (!lhs_ok) { eq = 0; }
        if (eq && semi == 0) {
            /* single-line statement without trailing semicolon? don't touch */
            eq = 0;
        }
        size_t rs = eq;
        while (rs < semi && (s[rs] == ' ' || s[rs] == '\t')) rs++;
        int already = (rs + 5 <= semi && !memcmp(s + rs, "uint(", 5));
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
    return changed;
}


typedef struct { int line, mode; char name[48]; } lf_err;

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
        } else if ((strstr(msg, "'uint'") && strstr(msg, "'int'")) ||
           strstr(msg, "Cannot compare 'uint'") ||
           strstr(msg, "with 'uint'")) mode = LF_UINT;
        else if (strstr(msg, "No matching overload") || strstr(msg, "No matching function for call")) {
            const char* fn = strstr(msg, "function '");
            if (fn) fn += 10; else { fn = strstr(msg, "call to '"); if (fn) fn += 9; }
            if (fn && (!strncmp(fn, "texture", 7) || !strncmp(fn, "mod", 3)
                       || !strncmp(fn, "mix", 3) || !strncmp(fn, "smoothstep", 10)
                       || !strncmp(fn, "pow", 3) || !strncmp(fn, "clamp", 5)))
                mode = LF_FLOAT;
            else
                mode = LF_CALL;
        }
        else if (strstr(msg, "cannot convert") || strstr(msg, "Type mismatch")
                 || strstr(msg, "Cannot compare") || strstr(msg, "arithmetic operation"))
            mode = LF_FLOAT;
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
    {
        int i = 0;
        for (const char* p = body; *p && i < nl; i++) {
            const char* e = strchr(p, '\n');
            ls[i] = p; ll[i] = e ? (size_t)(e - p) : strlen(p);
            p = e ? e + 1 : p + ll[i];
        }
    }

    /* mark the error line + preceding lines of the same statement */
    for (int k = 0; k < ne; k++) {
        if (!(er[k].mode & (LF_UINT | LF_FLOAT | LF_CALL))) continue;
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
            while (tgt < nl && (lf_lastch(ls[tgt], ll[tgt]) == '#' || lf_blank(ls[tgt], ll[tgt]))) tgt++;
            if (tgt >= nl) continue;
        }
        mk[tgt] |= er[k].mode;
        if (!next_line && (er[k].mode & (LF_FLOAT | LF_UINT)))
            for (int j = tgt - 1; j >= 0 && j >= tgt - 40; j--) {
            char c = lf_lastch(ls[j], ll[j]);
            if (c == 0 || c == '#') continue;
            if (c == ';' || c == '{' || c == '}') break;
            mk[j] |= er[k].mode;
        }
    }

    gl_sb b = { 0 };
    sb_put(&b, text, (size_t)(body - text));
    int changed = 0, carry = 0;

    for (int i = 0; i < nl; i++, ln++) {
        const char* p = ls[i];
        size_t L = ll[i];
        int mode = mk[i], ch = 0;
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
        } else if (mode & (LF_UINT | LF_FLOAT | LF_CALL)) {
            int pm = (mode & LF_CALL) ? LF_CALL : (mode & LF_UINT) ? LF_UINT : LF_FLOAT;
            ch = gl_promote_line(&b, p, L, pm);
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
    free(ls); free(ll); free(mk);
    if (!changed) { free(b.p); return NULL; }
    return b.p;
}

static char* gl_promote_forward(const char* text, const char* log) {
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
    int i = 0;
    for (const char* p = body; *p && i < nl; i++) {
        const char* e = strchr(p, '\n');
        ls[i] = p; ll[i] = e ? (size_t)(e - p) : strlen(p);
        p = e ? e + 1 : p + ll[i];
    }
    char* out = NULL;
    for (int pass = 0; pass < 2 && !out; pass++) {
        lf_allow_fb = pass;
        for (int k = 0; k < ne && !out; k++) {
            int mode = er[k].mode & (LF_FLOAT | LF_UINT | LF_CALL);
            if (!mode) continue;
            int idx = er[k].line - base;
            if (idx < 0) idx = 0;
            if (idx >= nl) idx = nl - 1;
            for (int dist = 0; dist <= 128 && !out; dist++) {
                for (int side = 0; side < 2 && !out; side++) {
                    if (side == 1 && dist == 0) continue;
                    int q = side == 0 ? idx + dist : idx - dist;
                    if (q < 0 || q >= nl) continue;
                    if (lf_lastch(ls[q], ll[q]) == '#' || lf_blank(ls[q], ll[q])) continue;
                    gl_sb b = { 0 };
                    if (gl_promote_line(&b, ls[q], ll[q], mode)) {
                        if (getenv("GLX_LITFIX_DEBUG"))
                            fprintf(stderr, "[litfix] sh=%u fwd %s line %d mode=%d -> %s\n",
                                    lf_dbg_sh, pass ? "fb" : "lit", base + q, mode, b.p);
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
    lf_allow_fb = 1;
    free(ls); free(ll);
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

static int pm_parse(pm_t* m, const char* q, const char* e) {   /* q dupa "#define" */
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
        if (!b.p || (!strstr(b.p, "##") && strncmp(m->name, "gpu_attr_load_", 14))) { free(b.p); return 0; }
    m->body = b.p;
    return 1;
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
    gl_sb out = { 0 };
    for (const char* p = src; *p; ) {
        const char* e = pm_lend(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        int done = 0;
        if (npm < PM_MAX && !strncmp(q, "#define", 7) && (q[7] == ' ' || q[7] == '\t')
            && pm_parse(&pm[npm], q + 7, e)) {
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

GLC void glCompileShader(unsigned sh) {
    lf_dbg_sh = sh;
    unsigned e0 = RP(glGetError, unsigned (*)(void))();
    if (e0 && gl_emul_debug_enabled()) fprintf(stderr, "[gl-err] pre-compile sh=%u err=0x%x\n", sh, e0);

    RP(glCompileShader, F_ui)(sh);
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
        for (; lf_iters < 512 && !fixed && !deferred; lf_iters++) {
            char log[4096];
            log[0] = 0;
            RP(glGetShaderInfoLog, F_gsil)(sh, (int)sizeof log, NULL, log);
            if (strstr(log, "not defined") || strstr(log, "Missing main")) { deferred = 1; break; }
            char* nw = gl_promote_errors(cur, log, 0);
            if (!nw && fwd_used < 16) { nw = gl_promote_forward(cur, log); if (nw) fwd_used++; }
            if (!nw) break;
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