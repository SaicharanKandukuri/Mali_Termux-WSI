/*
 * gl_ssbo.c - included by gl_es_emul.c AFTER gl_litfix.c (uses gl_sb/sb_put, gl_has, gl_idch, s1d_ws).
 *
 * Mali devices report MAX_VERTEX_SHADER_STORAGE_BLOCKS = 0, so vertex shaders cannot declare SSBOs.
 * Emulation for "readonly" scalar-array blocks (float[] / uint[] / int[]) in VERTEX shaders:
 *
 *   layout(binding = N, std430) restrict readonly buffer _pos { float pos[]; };
 *       -> layout(binding = U) uniform highp usamplerBuffer xs_pos_N_t; + base uniform + accessor xs_pos(int|uint)
 *   pos[expr]  ->  xs_pos(expr)
 *
 * At draw time the bound buffer is attached to a GL_TEXTURE_BUFFER with GL_R32UI (via glTexBuffer) on
 * a reserved texture unit; no CPU/GPU copies are needed. A per-program base-offset uniform handles
 * glBindBufferRange offsets (texture-buffer range alignment is 64 bytes, SSBO ranges are often less
 * aligned). Float/int are bit-reinterpreted with uintBitsToFloat/int casts.
 * Texture unit U = (min(MAX_VERTEX_TEXTURE_IMAGE_UNITS,16) - 1) - N, i.e. 15..8, fixed via layout(binding).
 * Compute / fragment shaders keep using the native SSBO.
 *
 * Not handled yet: struct element arrays (e.g. GlyphQuad glyphs[]), writable blocks, arr.length().
 */

#define XS_W    4096
#define XS_SSBO 0x90D2
#define SSBO_MAX_SLOTS 16

static unsigned xs_mask;                 /* slots rewritten in at least one vertex shader */

#ifndef SSBO_MAX_SLOTS
#define SSBO_MAX_SLOTS 8
#endif

static unsigned xs_cur_buf[SSBO_MAX_SLOTS];
static long     xs_cur_off[SSBO_MAX_SLOTS], xs_cur_sz[SSBO_MAX_SLOTS];
static unsigned char xs_bind_valid[SSBO_MAX_SLOTS];
static unsigned long xs_bind_gen = 1;
static unsigned long xs_bind_gen_done;
static unsigned xs_bind_mask_done;

/* Buffer textures (GL_TEXTURE_BUFFER) cached per buffer object. Blender cycles
 * many buffers through the same vertex SSBO bindings every draw; a per-slot
 * texture would call glTexBuffer each switch. This is the bind-only-when-
 * state-changes pattern of Mesa src/mesa/state_tracker/st_atom_texture.c. */
#define XS_BUF_TEX 0x8C2A
#define XS_R32UI   0x8236
#define XS_BTEX_MAX 256
typedef struct {
    unsigned buf, tex, last_use, pin;
    unsigned char used, attached;
} xs_btex_ent;
static xs_btex_ent xs_btex[XS_BTEX_MAX];
static unsigned xs_btex_hint[256];
static unsigned xs_btex_clock, xs_btex_pin_gen;
static unsigned xs_slot_cur_tex[SSBO_MAX_SLOTS];    /* texture currently bound on slot unit */
/* Monotonic GPU-write epoch, checked lazily before buffer-texture fetches.
 * Per-context last-fetch epochs avoid issuing a barrier when no storage
 * write has happened, following Mesa dirty/hazard tracking patterns
 * (panfrost_batch_update_access() and flush helpers in
 * src/gallium/drivers/panfrost/pan_job.c:254,764-850;
 * src/gallium/drivers/zink/zink_batch.c; src/gallium/drivers/iris/
 * iris_pipe_control.c). */
static unsigned long xs_gpu_write_epoch = 1;
static void xs_note_gpu_write(void) {
    xs_gpu_write_epoch++;
    for (unsigned i = 0; i < SSBO_MAX_SLOTS; i++)
        if (xs_cur_buf[i]) glx_shadow_invalidate_gpu(xs_cur_buf[i]);
}
/* CPU uploads/maps can invalidate Mali's fetch view of buffers used through
 * the vertex-SSBO texture-buffer path (seen with streamed VBO/SSBO updates in
 * Blender's 3.3 splash scene). Mark the epoch on every tracked CPU buffer
 * write so xs_bind_textures issues the fetch barrier lazily at the next draw
 * that samples an emulated vertex SSBO. */
static void xs_note_cpu_write(unsigned buf) {
    (void)buf;
    xs_gpu_write_epoch++;
}

/* Active texture shadow (shared with glBindTextures/img helpers). */
static unsigned xs_active_tex = 0x84C0;
static int xs_state_inited;
static void xs_state_init(void) {
    if (xs_state_inited) return;
    int v = 0x84C0;
    RP(glGetIntegerv, F_geti)(0x84E0, &v);
    xs_active_tex = (unsigned)v;
    xs_state_inited = 1;
}
static void xs_state_set_active(unsigned tex) {
    if (xs_state_inited) xs_active_tex = tex;
}
static unsigned xs_state_active(void) {
    if (!xs_state_inited) xs_state_init();
    return xs_active_tex;
}

/* sampler/base uniform names -> texture unit and binding index */
static int xs_unit(int bind);
static char xs_tu_nm[256][96];
static char xs_tu_base[256][96];
static int  xs_tu_unit[256], xs_tu_bind[256], xs_tu_n;
static unsigned char xs_prog_done[4096];
static unsigned char xs_prog_use[4096];
static unsigned xs_prog_slots[4096];
static unsigned xs_cur_slot_mask;
static int xs_cur_has_ssbo;

/* Per-program base-offset uniform locations (lazily built at first use). */
typedef struct { int loc; int slot; int last; const void* last_ctx; } xs_base_ent;
typedef struct { xs_base_ent* u; int n, cap; } xs_base_prog;
static xs_base_prog* xs_bprogs;
static unsigned xs_bprog_cap;
static xs_base_prog* xs_bprog_at(unsigned id, int create) {
    if (id == 0 || id >= (1u << 20)) return NULL;
    if (id >= xs_bprog_cap) {
        if (!create) return NULL;
        unsigned nc = xs_bprog_cap ? xs_bprog_cap : 64;
        while (nc <= id) nc *= 2;
        xs_base_prog* np = realloc(xs_bprogs, (size_t)nc * sizeof *np);
        if (!np) return NULL;
        memset(np + xs_bprog_cap, 0, (size_t)(nc - xs_bprog_cap) * sizeof *np);
        xs_bprogs = np; xs_bprog_cap = nc;
    }
    return &xs_bprogs[id];
}
static void xs_base_clear(unsigned prog) {
    xs_base_prog* P = xs_bprog_at(prog, 0);
    if (P) P->n = 0;
}
static void xs_base_add(unsigned prog, int loc, int slot) {
    xs_base_prog* P = xs_bprog_at(prog, 1);
    if (!P) return;
    for (int i = 0; i < P->n; i++) if (P->u[i].loc == loc) return;
    if (P->n >= P->cap) {
        int nc = P->cap ? P->cap * 2 : 8;
        xs_base_ent* nu = realloc(P->u, (size_t)nc * sizeof *nu);
        if (!nu) return;
        P->u = nu; P->cap = nc;
    }
    P->u[P->n].loc = loc;
    P->u[P->n].slot = slot;
    P->u[P->n].last = 0x7fffffff;
    P->u[P->n].last_ctx = NULL;
    P->n++;
}

static void xs_tu_add(const char* nm, int bind) {
    char key[96], bkey[96];
    snprintf(key, sizeof key, "xs_%s_%d_t", nm, bind);
    snprintf(bkey, sizeof bkey, "xs_%s_%d_base", nm, bind);
    for (int i = 0; i < xs_tu_n; i++)
        if (!strcmp(xs_tu_nm[i], key)) {
            xs_tu_unit[i] = xs_unit(bind); xs_tu_bind[i] = bind;
            snprintf(xs_tu_base[i], sizeof xs_tu_base[i], "%s", bkey);
            return;
        }
    if (xs_tu_n < 256) {
        snprintf(xs_tu_nm[xs_tu_n], sizeof xs_tu_nm[xs_tu_n], "%s", key);
        snprintf(xs_tu_base[xs_tu_n], sizeof xs_tu_base[xs_tu_n], "%s", bkey);
        xs_tu_unit[xs_tu_n] = xs_unit(bind);
        xs_tu_bind[xs_tu_n] = bind;
        xs_tu_n++;
    }
}


typedef void (*XS_bbb)(unsigned, unsigned, unsigned);
typedef void (*XS_bbr)(unsigned, unsigned, unsigned, long, long);
typedef void (*XS_gbp)(unsigned, unsigned, int*);

static int xs_base(void) {
    static int b;
    if (!b) {
        int n = 48;
        RP(glGetIntegerv, F_geti)(0x8B4C, &n);          /* real MAX_VERTEX_TEXTURE_IMAGE_UNITS */
        if (n > 48) n = 48;                             /* reserve units 32..47 for SSBO emulation */
        if (n < 9) n = 9;
        b = n - 1;
    }
    return b;
}
static int xs_unit_map[SSBO_MAX_SLOTS];
static int xs_unit_init, xs_unit_next;
static int xs_unit(int bind) {
    if (bind < 0 || bind >= SSBO_MAX_SLOTS) return 0;
    if (!xs_unit_init) {
        for (int i = 0; i < SSBO_MAX_SLOTS; i++) xs_unit_map[i] = -1;
        xs_unit_init = 1;
    }
    if (xs_unit_map[bind] < 0) {
        int u = xs_base() - xs_unit_next;
        if (u < 0) u = 0;
        xs_unit_map[bind] = u;
        xs_unit_next++;
    }
    return xs_unit_map[bind];
}

/* Application texture-buffer binds on an emulated SSBO unit replace our
 * cached internal buffer texture; invalidate the per-slot shadow so the next
 * draw re-binds/re-attaches it.  Other targets use separate GL bindings. */
static void xs_note_tex_bind_at(unsigned unit, unsigned target) {
    if (target != XS_BUF_TEX || !xs_unit_init) return;
    for (unsigned i = 0; i < SSBO_MAX_SLOTS; i++) {
        if (xs_unit_map[i] < 0 || (unsigned)xs_unit_map[i] != unit) continue;
        if (xs_slot_cur_tex[i]) {
            xs_slot_cur_tex[i] = 0;
            xs_bind_gen++;
        }
    }
}
static void xs_note_tex_bind(unsigned target) {
    unsigned at = xs_state_active();
    if (at >= 0x84C0u) xs_note_tex_bind_at(at - 0x84C0u, target);
}

static size_t xs_ws(const char* s, size_t n, size_t i) {
    for (;;) {
        while (i < n && s1d_ws(s[i])) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; continue; }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2; while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i = i + 1 < n ? i + 2 : n; continue;
        }
        break;
    }
    return i;
}
static size_t xs_id(const char* s, size_t n, size_t i) { while (i < n && gl_idch(s[i])) i++; return i; }

typedef struct {
    int n, stride, align;
    char name[48];
    char ty[64][32], nm[64][64], bs[64];
    int c[64], off[64], ac[64], astr[64];
} xs_st;

static int xs_sp(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static int xs_mtype_core(const char* t, size_t l, char* base, int* cnt, int* mat) {
    *mat = 0;
    if (!l) return 0;
    if (l == 4 && !memcmp(t, "vec", 3) && t[3] >= '2' && t[3] <= '4') { *base='f'; *cnt=t[3]-'0'; return 1; }
    if (l == 5 && (!memcmp(t, "ivec", 4) || !memcmp(t, "uvec", 4) || !memcmp(t, "bvec", 4))
        && t[4] >= '2' && t[4] <= '4') {
        *base = t[0] == 'i' ? 'i' : t[0] == 'u' ? 'u' : 'i';
        *cnt = t[4] - '0'; return 1;
    }
    if (l >= 4 && !memcmp(t, "mat", 3) && t[3] >= '2' && t[3] <= '4') {
        int n = t[3] - '0';
        *base = 'f'; *mat = 1;
        if (l == 4) { *cnt = n * n; return 1; }
        if (l == 6 && t[4] == 'x' && t[5] >= '2' && t[5] <= '4') { *cnt = n * (t[5] - '0'); return 1; }
        return 0;
    }
    if (l >= 7 && !memcmp(t, "packed_", 7)) { t += 7; l -= 7; }
    char b = 0;
    if (l >= 5 && !memcmp(t, "float", 5)) { b = 'f'; t += 5; l -= 5; }
    else if (l >= 4 && !memcmp(t, "half", 4)) { b = 'f'; t += 4; l -= 4; }
    else if (l >= 4 && !memcmp(t, "uint", 4)) { b = 'u'; t += 4; l -= 4; }
    else if (l >= 6 && !memcmp(t, "ushort", 6)) { b = 'u'; t += 6; l -= 6; }
    else if (l >= 5 && !memcmp(t, "uchar", 5)) { b = 'u'; t += 5; l -= 5; }
    else if (l >= 5 && !memcmp(t, "ulong", 5)) { b = 'u'; t += 5; l -= 5; }
    else if (l >= 3 && !memcmp(t, "int", 3)) { b = 'i'; t += 3; l -= 3; }
    else if (l >= 5 && !memcmp(t, "short", 5)) { b = 'i'; t += 5; l -= 5; }
    else if (l >= 4 && !memcmp(t, "char", 4)) { b = 'i'; t += 4; l -= 4; }
    else if (l >= 4 && !memcmp(t, "bool", 4)) { b = 'o'; t += 4; l -= 4; }
    else if (l >= 4 && !memcmp(t, "long", 4)) { b = 'i'; t += 4; l -= 4; }
    if (!b) return 0;
    *base = b;
    if (l == 0) { *cnt = 1; return 1; }
    if (l == 1 && t[0] >= '2' && t[0] <= '4') { *cnt = t[0] - '0'; return 1; }
    if (l == 3 && t[0] >= '2' && t[0] <= '4' && t[1] == 'x'
        && t[2] >= '2' && t[2] <= '4') { *mat = 1; *cnt = (t[0] - '0') * (t[2] - '0'); return 1; }
    return 0;
}

typedef struct { char name[48], param[32], body[96]; int fn; } xs_mac;

/* Find a simple #define in src[0..n). Used only when a type token is not a
 * built-in GLSL type (the Blender shader corpus, for the initial Mali compatibility work, defines
 * aliases such as packed_float3 -> float3 -> vec3 and
 * eObjectInfoFlag -> _enum_type(...) -> uint). */
static int xs_macro_find(const char* s, size_t n, const char* name, size_t nl, xs_mac* out) {
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r')) j++;
        if (j + 7 < n && s[j] == '#') {
            size_t k = j + 1;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k + 6 <= n && !memcmp(s + k, "define", 6)
                && (k + 6 == n || s[k + 6] == ' ' || s[k + 6] == '\t')) {
                k += 6;
                while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                size_t a = k;
                while (k < n && gl_idch(s[k])) k++;
                size_t ml = k - a;
                if (ml == nl && !memcmp(s + a, name, nl)) {
                    memset(out, 0, sizeof *out);
                    memcpy(out->name, name, ml);
                    if (k < n && s[k] == '(') {
                        out->fn = 1; k++;
                        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                        size_t p0 = k;
                        while (k < n && gl_idch(s[k])) k++;
                        size_t pl = k - p0;
                        if (pl >= sizeof out->param) pl = sizeof out->param - 1;
                        memcpy(out->param, s + p0, pl);
                        while (k < n && s[k] != ')' && s[k] != '\n') k++;
                        if (k < n && s[k] == ')') k++;
                    }
                    while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                    size_t b0 = k, b1 = k;
                    while (b1 < n && s[b1] != '\n' && s[b1] != '\r') b1++;
                    while (b1 > b0 && (s[b1 - 1] == ' ' || s[b1 - 1] == '\t')) b1--;
                    for (size_t c = b0; c + 1 < b1; c++)
                        if (s[c] == '/' && s[c + 1] == '/') { b1 = c; break; }
                    size_t bl = b1 - b0;
                    if (bl >= sizeof out->body) bl = sizeof out->body - 1;
                    memcpy(out->body, s + b0, bl);
                    return 1;
                }
            }
        }
        while (i < n && s[i] != '\n') i++;
        if (i < n) i++;
    }
    return 0;
}

static int xs_mtype(const char* src, size_t n, const char* tok, size_t tl,
                    char* base, int* cnt, int* mat) {
    char cur[128];
    if (!tl || tl >= sizeof cur) return 0;
    memcpy(cur, tok, tl); cur[tl] = 0;
    for (int it = 0; it < 12; it++) {
        size_t cl = strlen(cur);
        if (xs_mtype_core(cur, cl, base, cnt, mat)) return 1;
        size_t a = 0;
        while (a < cl && xs_sp(cur[a])) a++;
        if (a >= cl) return 0;
        size_t b = a;
        while (b < cl && gl_idch(cur[b])) b++;
        if (b == a) return 0;
        size_t nl = b - a;
        if (nl >= 48) return 0;
        char name[48];
        memcpy(name, cur + a, nl); name[nl] = 0;
        xs_mac m;
        if (!xs_macro_find(src, n, name, nl, &m)) return 0;
        char nxt[128];
        if (!m.fn) {
            if (b != cl) return 0;
            snprintf(nxt, sizeof nxt, "%s", m.body);
        } else {
            size_t p = b;
            while (p < cl && xs_sp(cur[p])) p++;
            if (p >= cl || cur[p] != '(') return 0;
            int depth = 0; size_t e = p;
            for (; e < cl; e++) {
                if (cur[e] == '(') depth++;
                else if (cur[e] == ')' && --depth == 0) { e++; break; }
            }
            if (depth != 0 || e == 0 || cur[e - 1] != ')') return 0;
            size_t a0 = p + 1, a1 = e - 1;
            while (a0 < a1 && xs_sp(cur[a0])) a0++;
            while (a1 > a0 && xs_sp(cur[a1 - 1])) a1--;
            size_t rn = 0;
            for (size_t x = 0; m.body[x] && rn + 1 < sizeof nxt; ) {
                if (gl_idch(m.body[x])) {
                    size_t y = x;
                    while (gl_idch(m.body[y])) y++;
                    size_t wl = y - x;
                    if (m.param[0] && wl == strlen(m.param) && !memcmp(m.body + x, m.param, wl)) {
                        size_t al = a1 - a0;
                        if (rn + al >= sizeof nxt - 1) return 0;
                        memcpy(nxt + rn, cur + a0, al); rn += al;
                    } else {
                        if (rn + wl >= sizeof nxt - 1) return 0;
                        memcpy(nxt + rn, m.body + x, wl); rn += wl;
                    }
                    x = y;
                } else nxt[rn++] = m.body[x++];
            }
            if (e < cl) {
                size_t z = e;
                while (z < cl && xs_sp(cur[z])) z++;
                while (z < cl && rn + 1 < sizeof nxt) nxt[rn++] = cur[z++];
            }
            nxt[rn] = 0;
        }
        snprintf(cur, sizeof cur, "%s", nxt);
    }
    return 0;
}

/* skips a preprocessor directive at s[j]=='#'; for #if.. skips up to the matching #endif */
static size_t xs_skip_pp(const char* s, size_t n, size_t j) {
    int depth = 0;
    while (j < n) {
        size_t k = j;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < n && s[k] == '#') {
            size_t d = k + 1;
            while (d < n && (s[d] == ' ' || s[d] == '\t')) d++;
            if (d + 2 <= n && !memcmp(s + d, "if", 2)) depth++;
            else if (d + 5 <= n && !memcmp(s + d, "endif", 5)) depth--;
        }
        while (j < n && s[j] != '\n') j++;          /* end of line (handles '\' continuations poorly, fine here) */
        if (j < n) j++;
        if (depth <= 0) break;
    }
    return j;
}

/* Evaluate a small integer constant expression (macros, literals, + - * / % parens). */
static long xs_expr_parse(const char* src, size_t sn, const char* e, size_t el, size_t* pp, int depth, int* ok);
static long xs_expr_atom(const char* src, size_t sn, const char* e, size_t el, size_t* pp, int depth, int* ok) {
    size_t p = xs_ws(e, el, *pp);
    if (p >= el || !*ok) { *ok = 0; return 0; }
    if (e[p] == '(') {
        p++; *pp = p;
        long v = xs_expr_parse(src, sn, e, el, pp, depth, ok);
        p = xs_ws(e, el, *pp);
        if (p >= el || e[p] != ')') { *ok = 0; return 0; }
        *pp = p + 1; return v;
    }
    if (e[p] == '+' || e[p] == '-') {
        char op = e[p++]; *pp = p;
        long v = xs_expr_atom(src, sn, e, el, pp, depth, ok);
        return op == '-' ? -v : v;
    }
    if (e[p] >= '0' && e[p] <= '9') {
        long v = 0;
        if (e[p] == '0' && p + 1 < el && (e[p+1] == 'x' || e[p+1] == 'X')) {
            p += 2; size_t d0 = p;
            while (p < el && ((e[p] >= '0' && e[p] <= '9') || (e[p] >= 'a' && e[p] <= 'f') || (e[p] >= 'A' && e[p] <= 'F'))) {
                int dv = e[p] <= '9' ? e[p] - '0' : (e[p] <= 'F' ? e[p] - 'A' + 10 : e[p] - 'a' + 10);
                if (v < 100000000L) v = v * 16 + dv;
                p++;
            }
            if (p == d0) { *ok = 0; return 0; }
        } else {
            while (p < el && e[p] >= '0' && e[p] <= '9') { if (v < 100000000L) v = v * 10 + (e[p] - '0'); p++; }
        }
        while (p < el && (e[p] == 'u' || e[p] == 'U' || e[p] == 'l' || e[p] == 'L')) p++;
        *pp = p; return v;
    }
    if ((e[p] >= 'a' && e[p] <= 'z') || (e[p] >= 'A' && e[p] <= 'Z') || e[p] == '_') {
        size_t a = p;
        while (p < el && gl_idch(e[p])) p++;
        size_t nl = p - a;
        *pp = p;
        if (depth > 8 || nl >= 48) { *ok = 0; return 0; }
        xs_mac m;
        if (!xs_macro_find(src, sn, e + a, nl, &m)) {
            if (nl == 4 && !memcmp(e + a, "true", 4)) return 1;
            if (nl == 5 && !memcmp(e + a, "false", 5)) return 0;
            *ok = 0; return 0;
        }
        if (m.fn) { *ok = 0; return 0; }
        size_t ml = strlen(m.body), q = 0; int ok2 = 1;
        long v = xs_expr_parse(src, sn, m.body, ml, &q, depth + 1, &ok2);
        q = xs_ws(m.body, ml, q);
        if (!ok2 || q != ml) { *ok = 0; return 0; }
        return v;
    }
    *ok = 0; return 0;
}
static long xs_expr_parse(const char* src, size_t sn, const char* e, size_t el, size_t* pp, int depth, int* ok) {
    long v = xs_expr_atom(src, sn, e, el, pp, depth, ok);
    for (;;) {
        size_t p = xs_ws(e, el, *pp);
        if (p >= el || !*ok) break;
        char op = e[p];
        if (op != '+' && op != '-' && op != '*' && op != '/' && op != '%') break;
        p++; *pp = p;
        long r = xs_expr_atom(src, sn, e, el, pp, depth, ok);
        if (!*ok) return 0;
        if (op == '+') v += r;
        else if (op == '-') v -= r;
        else if (op == '*') v *= r;
        else if (op == '/') { if (!r) { *ok = 0; return 0; } v /= r; }
        else { if (!r) { *ok = 0; return 0; } v %= r; }
    }
    return v;
}
static int xs_eval_const(const char* src, size_t sn, const char* e, size_t el, int* out) {
    size_t p = 0; int ok = 1;
    long v = xs_expr_parse(src, sn, e, el, &p, 0, &ok);
    p = xs_ws(e, el, p);
    if (!ok || p != el) return 0;
    *out = (int)v;
    return 1;
}

/* finds "struct NAME { members };" in s[0..n) and computes std430 offsets (in 4-byte words) */
static int xs_struct_r(const char* s, size_t n, const char* tn, size_t tl, xs_st* st, int depth) {
    if (depth > 6) return 0;
    for (size_t i = 0; i + 6 < n; i++) {
        if (memcmp(s + i, "struct", 6) || (i && gl_idch(s[i - 1])) || gl_idch(s[i + 6])) continue;
        size_t j = xs_ws(s, n, i + 6), a = j;
        j = xs_id(s, n, j);
        if (j - a != tl || memcmp(s + a, tn, tl)) continue;
        j = xs_ws(s, n, j);
        if (j >= n || s[j] != '{') continue;
        j++;
        st->n = 0;
        int w = 0, al = 1;
        for (;;) {
            j = xs_ws(s, n, j);
            if (j >= n) return 0;
            if (s[j] == '#') { j = xs_skip_pp(s, n, j); continue; }
            if (s[j] == '}') break;
            size_t t0 = j; j = xs_id(s, n, j); size_t t1 = j;
            if (t1 == t0 || t1 - t0 >= 32) return 0;
            j = xs_ws(s, n, j);
            size_t n0 = j; j = xs_id(s, n, j); size_t n1 = j;
            if (n1 == n0 || n1 - n0 >= 64) return 0;
            j = xs_ws(s, n, j);
            int ac = 1;
            if (j < n && s[j] == '[') {
                j = xs_ws(s, n, j + 1);
                size_t a0 = j;
                while (j < n && s[j] != ']' && s[j] != ';' && s[j] != '}') j++;
                if (j == a0 || j >= n || s[j] != ']') return 0;
                int ev = 0;
                if (!xs_eval_const(s, n, s + a0, j - a0, &ev)) return 0;
                ac = ev;
                if (ac < 1 || ac > 256) return 0;
                j = xs_ws(s, n, j + 1);
            }
            if (j >= n || s[j] != ';') return 0;      /* multiple declarators: not handled */
            j++;
            char bs; int c, ismat;
            if (xs_mtype(s, n, s + t0, t1 - t0, &bs, &c, &ismat)) {
                int ma = c == 1 ? 1 : c == 2 ? 2 : 4;
                int astr = (c + ma - 1) / ma * ma;
                w = (w + ma - 1) / ma * ma;
                if (st->n >= 64) return 0;
                int k = st->n++;
                memcpy(st->ty[k], s + t0, t1 - t0); st->ty[k][t1 - t0] = 0;
                memcpy(st->nm[k], s + n0, n1 - n0); st->nm[k][n1 - n0] = 0;
                st->bs[k] = bs; st->c[k] = c; st->off[k] = w;
                st->ac[k] = ac; st->astr[k] = astr;
                w += astr * ac;
                if (ma > al) al = ma;
            } else {
                xs_st sub;
                memset(&sub, 0, sizeof sub);
                if (ac != 1 || !xs_struct_r(s, n, s + t0, t1 - t0, &sub, depth + 1)) {
                    if (gl_emul_debug_enabled())
                        fprintf(stderr, "[ssbo-struct] %.*s: member type '%.*s' rejected\n",
                                (int)tl, tn, (int)(t1 - t0), s + t0);
                    return 0;
                }
                int salign = sub.align ? sub.align : 1;
                w = (w + salign - 1) / salign * salign;
                for (int q = 0; q < sub.n; q++) {
                    if (st->n >= 64) return 0;
                    int k = st->n++;
                    memcpy(st->ty[k], sub.ty[q], sizeof st->ty[k]);
                    snprintf(st->nm[k], sizeof st->nm[k], "%.*s.%s",
                             (int)(n1 - n0), s + n0, sub.nm[q]);
                    st->bs[k] = sub.bs[q]; st->c[k] = sub.c[q];
                    st->off[k] = w + sub.off[q];
                    st->ac[k] = sub.ac[q]; st->astr[k] = sub.astr[q];
                }
                w += sub.stride;
                if (salign > al) al = salign;
            }
        }
        if (!st->n) return 0;
        st->stride = (w + al - 1) / al * al;
        st->align = al;
        return 1;
    }
    return 0;
}
static int xs_struct(const char* s, size_t n, const char* tn, size_t tl, xs_st* st) {
    return xs_struct_r(s, n, tn, tl, st, 0);
}

#define XS_SKIP() do { if (gl_emul_debug_enabled()) \
    fprintf(stderr, "[ssbo-skip] gl_ssbo.c:%d | decl: %.*s | buffer %.80s\n", \
            __LINE__, (int)(dl > 160 ? 160 : dl), dc, s + i + 6); \
    return 2; } while (0)

/* 0 = no more blocks, 1 = handled block [*ds,*de), 2 = skipped (continue from *de) */
static int xs_find(const char* s, size_t n, size_t from, size_t* ds, size_t* de,
                   int* bind, char* nm, int* kind, char* ebase, int* ecnt, int* emat,
                   int* wonly, int* is_arr, xs_st* st) {
    for (size_t i = from; i + 6 <= n; i++) {
        if (memcmp(s + i, "buffer", 6) || (i && gl_idch(s[i - 1])) || (i + 6 < n && gl_idch(s[i + 6]))) continue;
        size_t d = i;
        while (d && s[d - 1] != ';' && s[d - 1] != '}' && s[d - 1] != '\n') d--;
        const char* dc = s + d; size_t dl = i - d, k;
        *de = i + 6;
        for (k = 0; k + 7 <= dl && memcmp(dc + k, "binding", 7); k++) {}
        if (k + 7 > dl) XS_SKIP();
        *wonly = !gl_has(dc, dl, "readonly");
        size_t p = xs_ws(dc, dl, k + 7);
        if (p >= dl || dc[p] != '=') XS_SKIP();
        p = xs_ws(dc, dl, p + 1);
        int b = atoi(dc + p);

        size_t j = xs_ws(s, n, i + 6);
        j = xs_ws(s, n, xs_id(s, n, j));                          /* block name */
        if (j >= n || s[j] != '{') XS_SKIP();
        j = xs_ws(s, n, j + 1);
        size_t t0 = j; j = xs_id(s, n, j); size_t t1 = j;         /* element type */
        j = xs_ws(s, n, j);
        size_t n0 = j; j = xs_id(s, n, j); size_t n1 = j;         /* array name */
        j = xs_ws(s, n, j);
        if (t1 == t0 || n1 == n0 || n1 - n0 >= 48 || j >= n) XS_SKIP();
        *is_arr = 0;
        if (s[j] == '[') {
            *is_arr = 1;
            j++;
            while (j < n && s[j] != ']' && s[j] != ';' && s[j] != '}') j++;
            if (j >= n || s[j] != ']') XS_SKIP();
            j = xs_ws(s, n, j + 1);
        }
        if (j >= n || s[j] != ';') XS_SKIP();
        j = xs_ws(s, n, j + 1);
        if (j >= n || s[j] != '}') XS_SKIP();
        j = xs_ws(s, n, j + 1);
        if (j >= n || s[j] != ';') XS_SKIP();                      /* instance name -> not handled */

        size_t tl = t1 - t0;
        char tb; int tc, tm;
        *ebase = 'f'; *ecnt = 1; *emat = 0;
        if (xs_mtype(s, d, s + t0, tl, &tb, &tc, &tm)) {
            if (tc == 1) {
                *kind = tb == 'f' ? 1 : tb == 'u' ? 2 : tb == 'o' ? 6 : 3;
            } else {
                *kind = 5; *ebase = tb; *ecnt = tc; *emat = tm;
            }
        } else {
            if (tl >= 48 || !xs_struct(s, d, s + t0, tl, st)) XS_SKIP();
            memcpy(st->name, s + t0, tl); st->name[tl] = 0;
            *kind = 4;
        }
        if (b < 0 || b >= SSBO_MAX_SLOTS) XS_SKIP();
        memcpy(nm, s + n0, n1 - n0); nm[n1 - n0] = 0;
        *ds = d; *de = j + 1; *bind = b;
        return 1;
    }
    return 0;
}

static int xs_decl(char* o, size_t cap, int bind, const char* nm, int kind) {
    xs_tu_add(nm, bind);
    char un[128], bn[128];
    snprintf(un, sizeof un, "xs_%s_%d_t", nm, bind);
    snprintf(bn, sizeof bn, "xs_%s_%d_base", nm, bind);
    const char* ty = kind == 1 ? "float" : kind == 2 ? "uint" : kind == 6 ? "bool" : "int";
    const char* cv = kind == 1 ? "uintBitsToFloat" : kind == 2 ? "uint" : kind == 6 ? "bool" : "int";
    return snprintf(o, cap,
        "layout(binding = %d) uniform highp usamplerBuffer %s; uniform highp int %s; "
        "uint xs_%s_r(int i){ return texelFetch(%s, i + %s).r; } "
        "%s xs_%s(int i){ return %s(xs_%s_r(i)); } "
        "%s xs_%s(uint i){ return xs_%s(int(i)); }",
        xs_unit(bind), un, bn, nm, un, bn, ty, nm, cv, nm, ty, nm, nm);
}

static void xs_decl_agg(gl_sb* b, int bind, const char* nm, char base, int cnt, int mat) {
    xs_tu_add(nm, bind);
    char ty[24];
    if (mat) {
        int n = cnt == 4 ? 2 : cnt == 9 ? 3 : cnt == 16 ? 4 : 0;
        if (!n) { ty[0] = 0; return; }
        snprintf(ty, sizeof ty, "mat%d", n);
    } else {
        const char* p = base == 'f' ? "vec" : base == 'i' ? "ivec" : "uvec";
        snprintf(ty, sizeof ty, "%s%d", p, cnt);
    }
    char un[128], bn[128];
    snprintf(un, sizeof un, "xs_%s_%d_t", nm, bind);
    snprintf(bn, sizeof bn, "xs_%s_%d_base", nm, bind);
    char t[640];
    int l = snprintf(t, sizeof t,
        "layout(binding = %d) uniform highp usamplerBuffer %s; uniform highp int %s; "
        "uint xs_%s_r(int i){ return texelFetch(%s, i + %s).r; } "
        "%s xs_%s(int i){ int xs_b = i * %d; return %s(",
        xs_unit(bind), un, bn, nm, un, bn, ty, nm, cnt, ty);
    sb_put(b, t, (size_t)l);
    for (int q = 0; q < cnt; q++) {
        if (base == 'f')
            l = snprintf(t, sizeof t, "%suintBitsToFloat(xs_%s_r(xs_b + %d))", q ? ", " : "", nm, q);
        else if (base == 'o')
            l = snprintf(t, sizeof t, "%sbool(xs_%s_r(xs_b + %d))", q ? ", " : "", nm, q);
        else if (base == 'i')
            l = snprintf(t, sizeof t, "%sint(xs_%s_r(xs_b + %d))", q ? ", " : "", nm, q);
        else
            l = snprintf(t, sizeof t, "%sxs_%s_r(xs_b + %d)", q ? ", " : "", nm, q);
        sb_put(b, t, (size_t)l);
    }
    l = snprintf(t, sizeof t, "); } %s xs_%s(uint i){ return xs_%s(int(i)); }", ty, nm, nm);
    sb_put(b, t, (size_t)l);
}

static void xs_decl_struct(gl_sb* b, int bind, const char* nm, const xs_st* st) {
    xs_tu_add(nm, bind);
    char un[128], bn[128];
    snprintf(un, sizeof un, "xs_%s_%d_t", nm, bind);
    snprintf(bn, sizeof bn, "xs_%s_%d_base", nm, bind);
    char t[896];
    int l = snprintf(t, sizeof t,
        "layout(binding = %d) uniform highp usamplerBuffer %s; uniform highp int %s; "
        "uint xs_%s_r(int i){ return texelFetch(%s, i + %s).r; } "
        "%s xs_%s(int xs_i){ int xs_b = xs_i * %d; %s xs_s; ",
        xs_unit(bind), un, bn, nm, un, bn, st->name, nm, st->stride, st->name);
    sb_put(b, t, (size_t)l);
    for (int k = 0; k < st->n; k++) {
        int ac = st->ac[k] ? st->ac[k] : 1;
        int c = st->c[k] > 0 ? st->c[k] : 1;
        for (int e = 0; e < ac; e++) {
            if (ac > 1)
                l = snprintf(t, sizeof t, "xs_s.%s[%d] = ", st->nm[k], e);
            else
                l = snprintf(t, sizeof t, "xs_s.%s = ", st->nm[k]);
            sb_put(b, t, (size_t)l);
            if (c > 1) { l = snprintf(t, sizeof t, "%s(", st->ty[k]); sb_put(b, t, (size_t)l); }
            int base = st->off[k] + e * (st->astr[k] ? st->astr[k] : c);
            for (int q = 0; q < c; q++) {
                if (q) { sb_put(b, ", ", 2); }
                if (st->bs[k] == 'f')
                    l = snprintf(t, sizeof t, "uintBitsToFloat(xs_%s_r(xs_b + %d))", nm, base + q);
                else if (st->bs[k] == 'o')
                    l = snprintf(t, sizeof t, "bool(xs_%s_r(xs_b + %d))", nm, base + q);
                else if (st->bs[k] == 'i')
                    l = snprintf(t, sizeof t, "int(xs_%s_r(xs_b + %d))", nm, base + q);
                else
                    l = snprintf(t, sizeof t, "xs_%s_r(xs_b + %d)", nm, base + q);
                sb_put(b, t, (size_t)l);
            }
            if (c > 1) sb_put(b, ")", 1);
            sb_put(b, "; ", 2);
        }
    }
    l = snprintf(t, sizeof t, "return xs_s; } %s xs_%s(uint xs_i){ return xs_%s(int(xs_i)); }",
                 st->name, nm, nm);
    sb_put(b, t, (size_t)l);
}

/* nm[expr] -> xs_nm(expr), with bracket matching */
static void xs_accesses(gl_sb* b, const char* s, size_t n, const char* nm, const char* out) {
    size_t nl = strlen(nm), ol = strlen(out), i = 0;
    while (i < n) {
        if (i + nl <= n && !memcmp(s + i, nm, nl) && (i == 0 || !gl_idch(s[i - 1])) &&
            (i + nl == n || !gl_idch(s[i + nl]))) {
            size_t j = xs_ws(s, n, i + nl);
            if (j < n && s[j] == '[') {
                int depth = 0; size_t k = j;
                for (; k < n; k++) {
                    if (s[k] == '[') depth++;
                    else if (s[k] == ']' && --depth == 0) break;
                }
                if (k < n) {
                    sb_put(b, "xs_", 3); sb_put(b, out, ol); sb_put(b, "(", 1);
                    sb_put(b, s + j + 1, k - j - 1);
                    sb_put(b, ")", 1);
                    i = k + 1;
                    continue;
                }
            }
        }
        sb_put(b, s + i, 1);
        i++;
    }
}

/* For non-array blocks: replace identifier references (and the underscore-less
 * alias generated by #define name (_name)) with xs_<name>(0). */
static void xs_accesses_val(gl_sb* b, const char* s, size_t n, const char* nm) {
    size_t nl = strlen(nm), i = 0;
    int at_bol = 1;
    while (i < n) {
        if (at_bol) {
            size_t k = i;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k < n && s[k] == '#') {
                while (i < n) {
                    char c = s[i++];
                    sb_put(b, &c, 1);
                    if (c == '\n') { at_bol = 1; break; }
                }
                continue;
            }
            at_bol = 0;
        }
        if (s[i] == '\n') { sb_put(b, s + i, 1); i++; at_bol = 1; continue; }
        size_t ml = 0;
        if (i + nl <= n && !memcmp(s + i, nm, nl) && (i == 0 || !gl_idch(s[i - 1])) &&
            (i + nl == n || !gl_idch(s[i + nl]))) ml = nl;
        else if (nm[0] == '_' && strlen(nm + 1) && i + nl - 1 <= n &&
                 !memcmp(s + i, nm + 1, nl - 1) && (i == 0 || !gl_idch(s[i - 1])) &&
                 (i + nl - 1 == n || !gl_idch(s[i + nl - 1]))) ml = nl - 1;
        if (ml) {
            sb_put(b, "xs_", 3);
            sb_put(b, nm, nl);
            sb_put(b, "(0)", 3);
            i += ml;
            continue;
        }
        sb_put(b, s + i, 1);
        i++;
    }
}

static int xs_name_eq(const char* s, size_t n, size_t i, const char* nm, size_t nl) {
    return i + nl <= n && !memcmp(s + i, nm, nl)
        && (i == 0 || !gl_idch(s[i - 1]))
        && (i + nl == n || !gl_idch(s[i + nl]));
}

/* drop writes to a write-only output storage block (e.g. out_select_buf[..] = x;) */
static void xs_strip_writes(gl_sb* b, const char* s, size_t n, const char* nm) {
    char alt[48];
    size_t al = 0;
    if (nm[0] == '_' && strlen(nm) > 1) {
        al = strlen(nm + 1);
        if (al < sizeof alt) memcpy(alt, nm + 1, al + 1);
    }
    size_t nl = strlen(nm);
    for (size_t i = 0; i < n; ) {
        size_t ml = 0;
        if (xs_name_eq(s, n, i, nm, nl)) ml = nl;
        else if (al && xs_name_eq(s, n, i, alt, al)) ml = al;
        if (ml) {
            size_t j = xs_ws(s, n, i + ml);
            if (j < n && s[j] == '[') {
                int depth = 0; size_t k = j;
                for (; k < n; k++) {
                    if (s[k] == '[') depth++;
                    else if (s[k] == ']' && --depth == 0) { k++; break; }
                }
                size_t e = xs_ws(s, n, k);
                if (e < n && s[e] == '=' && !(e + 1 < n && s[e + 1] == '=')) {
                    int br = 0, par = 0;
                    size_t semi = e + 1;
                    for (; semi < n; semi++) {
                        char c = s[semi];
                        if (c == '[') br++;
                        else if (c == ']' && br) br--;
                        else if (c == '(') par++;
                        else if (c == ')' && par) par--;
                        else if (c == ';' && br == 0 && par == 0) break;
                    }
                    if (semi < n) {
                        sb_put(b, ";", 1);
                        for (size_t q = i; q <= semi; q++)
                            if (s[q] == '\n') sb_put(b, "\n", 1);
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        sb_put(b, s + i, 1);
        i++;
    }
}

/* returns a new malloc'd source or NULL when nothing was rewritten. Keeps the line count unchanged. */
static char* xs_rewrite(const char* src) {
    char* cur = NULL;
    const char* s = src;
    size_t n = strlen(src), from = 0;
    for (int guard = 0; guard < 64; guard++) {
        size_t ds = 0, de = 0; int bind = 0, kind = 0, is_arr = 1;
        char nm[48], ebase = 'f'; int ecnt = 1, emat = 0, wonly = 0;
        xs_st st;
        int r = xs_find(s, n, from, &ds, &de, &bind, nm, &kind, &ebase, &ecnt, &emat, &wonly, &is_arr, &st);
        if (!r) break;
        if (r == 2) { from = de; continue; }

        gl_sb b = { 0 };
        if (wonly) {
            sb_put(&b, s, ds);
            for (size_t q = ds; q < de; q++)
                if (s[q] == '\n') sb_put(&b, "\n", 1);
            from = b.n;
            gl_sb t1 = { 0 };
            xs_strip_writes(&t1, s + de, n - de, nm);
            sb_put(&b, t1.p ? t1.p : "", t1.n);
            free(t1.p);
            free(cur);
            cur = b.p; s = cur; n = b.n;
            if (gl_emul_debug_enabled())
                fprintf(stderr, "[ssbo] output block '%s' (binding %d) -> dropped\n", nm, bind);
            continue;
        }
        gl_sb pre = { 0 };
        if (!is_arr) {
            xs_accesses_val(&pre, s, ds, nm);
        } else {
            xs_accesses(&pre, s, ds, nm, nm);
            if (nm[0] == '_') {
                gl_sb pre2 = { 0 };
                xs_accesses(&pre2, pre.p ? pre.p : "", pre.n, nm + 1, nm);
                free(pre.p); pre = pre2;
            }
        }
        sb_put(&b, pre.p ? pre.p : "", pre.n);
        free(pre.p);
        if (kind == 4) xs_decl_struct(&b, bind, nm, &st);
        else if (kind == 5) xs_decl_agg(&b, bind, nm, ebase, ecnt, emat);
        else {
            char decl[1280];
            int dl = xs_decl(decl, sizeof decl, bind, nm, kind);
            sb_put(&b, decl, (size_t)dl);
        }
        from = b.n;

        gl_sb t1 = { 0 };
        if (!is_arr) {
            xs_accesses_val(&t1, s + de, n - de, nm);
        } else {
            xs_accesses(&t1, s + de, n - de, nm, nm);
            if (nm[0] == '_') {
                gl_sb t2 = { 0 };
                xs_accesses(&t2, t1.p ? t1.p : "", t1.n, nm + 1, nm);
                free(t1.p); t1 = t2;
            }
        }
        sb_put(&b, t1.p ? t1.p : "", t1.n);
        free(t1.p);

        free(cur);
        cur = b.p; s = cur; n = b.n;
        xs_mask |= 1u << bind;
        if (gl_emul_debug_enabled())
            fprintf(stderr, "[ssbo] vertex block '%s' (binding %d) -> usamplerBuffer, unit %d\n", nm, bind, xs_unit(bind));
    }
    return cur;
}

/* Bind our sampler uniforms explicitly: layout(binding=) is not necessarily
 * honored on every ES 3.2 driver. Called with the program current. */
static void xs_bind_uniforms(unsigned prog) {
    if (!prog) { xs_cur_has_ssbo = 0; xs_cur_slot_mask = 0; return; }
    if (prog < 4096 && xs_prog_done[prog]) {
        xs_cur_has_ssbo = xs_prog_use[prog];
        xs_cur_slot_mask = xs_prog_slots[prog];
        return;
    }
    int any = 0;
    unsigned slots = 0;
    if (prog < 4096 && !xs_prog_done[prog]) xs_base_clear(prog);
    if (prog >= 4096) xs_base_clear(prog);
    if (xs_tu_n) {
        typedef int  (*X_gul)(unsigned, const char*);
        typedef void (*X_u1i)(int, int);
        for (int i = 0; i < xs_tu_n; i++) {
            int loc = RP(glGetUniformLocation, X_gul)(prog, xs_tu_nm[i]);
            if (loc >= 0) {
                RP(glUniform1i, X_u1i)(loc, xs_tu_unit[i]);
                int bloc = RP(glGetUniformLocation, X_gul)(prog, xs_tu_base[i]);
                if (bloc >= 0 && xs_tu_bind[i] >= 0 && xs_tu_bind[i] < SSBO_MAX_SLOTS)
                    xs_base_add(prog, bloc, xs_tu_bind[i]);
                any = 1;
                if (xs_tu_bind[i] >= 0 && xs_tu_bind[i] < SSBO_MAX_SLOTS)
                    slots |= 1u << xs_tu_bind[i];
            }
        }
    }
    if (prog < 4096) {
        xs_prog_done[prog] = 1;
        xs_prog_use[prog] = (unsigned char)any;
        xs_prog_slots[prog] = slots;
    }
    xs_cur_has_ssbo = any;
    xs_cur_slot_mask = slots;
}

static void xs_reset_program(unsigned prog) {
    if (prog < 4096) {
        xs_prog_done[prog] = 0; xs_prog_use[prog] = 0; xs_prog_slots[prog] = 0;
    }
    xs_base_clear(prog);
}

static void xs_apply_bases(unsigned prog) {
    xs_base_prog* P = xs_bprog_at(prog, 0);
    if (!P || P->n <= 0) return;
    typedef void (*X_u1i)(int, int);
    for (int i = 0; i < P->n; i++) {
        int slot = P->u[i].slot;
        if (slot < 0 || slot >= SSBO_MAX_SLOTS) continue;
        long off = xs_cur_off[slot];
        if (off < 0 || (off & 3)) continue;
        int val = (int)(off / 4);
        if (P->u[i].last != val || P->u[i].last_ctx != (const void*)T_glx.ctx) {
            RP(glUniform1i, X_u1i)(P->u[i].loc, val);
            P->u[i].last = val;
            P->u[i].last_ctx = (const void*)T_glx.ctx;
        }
    }
}

static unsigned xs_btex_hash(unsigned buf) {
    return (buf * 2654435761u) >> 24;
}
static xs_btex_ent* xs_btex_get(unsigned buf, unsigned pin) {
    unsigned h = xs_btex_hash(buf) & 255u;
    unsigned hi = xs_btex_hint[h];
    if (hi && hi <= XS_BTEX_MAX) {
        xs_btex_ent* e = &xs_btex[hi - 1];
        if (e->used && e->buf == buf) {
            e->last_use = ++xs_btex_clock; e->pin = pin;
            return e;
        }
    }
    for (unsigned i = 0; i < XS_BTEX_MAX; i++) {
        xs_btex_ent* e = &xs_btex[i];
        if (e->used && e->buf == buf) {
            xs_btex_hint[h] = i + 1;
            e->last_use = ++xs_btex_clock; e->pin = pin;
            return e;
        }
    }
    int idx = -1;
    for (unsigned i = 0; i < XS_BTEX_MAX; i++)
        if (!xs_btex[i].used) { idx = (int)i; break; }
    if (idx < 0) {
        unsigned best = 0xffffffffu;
        for (unsigned i = 0; i < XS_BTEX_MAX; i++)
            if (xs_btex[i].used && xs_btex[i].pin != pin && xs_btex[i].last_use < best) {
                best = xs_btex[i].last_use; idx = (int)i;
            }
    }
    if (idx < 0) return NULL;
    xs_btex_ent* e = &xs_btex[idx];
    if (e->used) {
        unsigned oldtex = e->tex;
        int cleared = 0;
        for (unsigned j = 0; j < SSBO_MAX_SLOTS; j++)
            if (xs_slot_cur_tex[j] == oldtex) { xs_slot_cur_tex[j] = 0; cleared = 1; }
        if (cleared) xs_bind_gen++;
    } else {
        unsigned keep_tex = e->tex;
        memset(e, 0, sizeof *e);
        e->tex = keep_tex;                /* recycle GL texture objects */
    }
    e->used = 1; e->buf = buf; e->attached = 0;
    e->last_use = ++xs_btex_clock; e->pin = pin;
    xs_btex_hint[h] = (unsigned)idx + 1;
    return e;
}

static void xs_btex_invalidate_buffer(unsigned buf) {
    int changed = 0;
    for (unsigned i = 0; i < XS_BTEX_MAX; i++)
        if (xs_btex[i].used && xs_btex[i].buf == buf && xs_btex[i].attached) {
            xs_btex[i].attached = 0;
            changed = 1;
        }
    if (changed) xs_bind_gen++;
}
static xs_btex_ent* xs_btex_find(unsigned buf) {
    unsigned h = xs_btex_hash(buf) & 255u;
    unsigned hi = xs_btex_hint[h];
    if (hi && hi <= XS_BTEX_MAX) {
        xs_btex_ent* e = &xs_btex[hi - 1];
        if (e->used && e->buf == buf) return e;
    }
    for (unsigned i = 0; i < XS_BTEX_MAX; i++) {
        xs_btex_ent* e = &xs_btex[i];
        if (e->used && e->buf == buf) { xs_btex_hint[h] = i + 1; return e; }
    }
    return NULL;
}

static void xs_unbind_slots(int n, const unsigned* ids) {
    if (!ids || n <= 0) return;
    for (unsigned i = 0; i < SSBO_MAX_SLOTS; i++) {
        unsigned b = xs_cur_buf[i];
        if (!b) continue;
        int hit = 0;
        for (int k = 0; k < n; k++) if (ids[k] == b) { hit = 1; break; }
        if (!hit) continue;
        typedef void (*X_bbb)(unsigned, unsigned, unsigned);
        RP(glBindBufferBase, X_bbb)(XS_SSBO, i, 0);  /* GL deletion unbinds bind points */
        glx_restore_ssbo_generic_binding();          /* Base also touches generic SSBO binding */
        xs_cur_buf[i] = 0; xs_cur_off[i] = 0; xs_cur_sz[i] = -1;
        xs_bind_valid[i] = 0;
        xs_bind_gen++;
    }
}
static void xs_forget_buffers(int n, const unsigned* ids) {
    if (!ids || n <= 0) return;
    xs_unbind_slots(n, ids);
    unsigned detach[XS_BTEX_MAX];
    unsigned ndetach = 0;
    for (int k = 0; k < n; k++) {
        xs_btex_ent* e = xs_btex_find(ids[k]);
        if (!e) continue;
        unsigned t = e->tex;
        if (t) {
            for (unsigned j = 0; j < SSBO_MAX_SLOTS; j++)
                if (xs_slot_cur_tex[j] == t) xs_slot_cur_tex[j] = 0;
            if (ndetach < XS_BTEX_MAX) detach[ndetach++] = t;
            xs_bind_gen++;
        }
        /* Keep e->tex alive for reuse; just release the buffer attachment. */
        e->used = 0; e->buf = 0; e->attached = 0; e->last_use = 0; e->pin = 0;
    }
    if (ndetach) {
        /* Detach deleted buffers so the driver can free them immediately.
         * Reuse the current texture unit's buffer binding; restore it after. */
        typedef void (*X_gtb)(unsigned, unsigned, unsigned);
        int prev = 0;
        RP(glGetIntegerv, F_geti)(0x8C2B, &prev);       /* TEXTURE_BINDING_BUFFER */
        unsigned at = xs_state_active();
        for (unsigned i = 0; i < ndetach; i++) {
            RP(glBindTexture, F_uiui)(XS_BUF_TEX, detach[i]);
            RP(glTexBuffer, X_gtb)(XS_BUF_TEX, XS_R32UI, 0);
        }
        RP(glBindTexture, F_uiui)(XS_BUF_TEX, (unsigned)prev);
        (void)at;
    }
}

/* Attach bound SSBO buffers as buffer textures and set range base uniforms.
 * The active-slot mask + generation fast path follows Mesa state-set
 * validation (st_validate_state(), src/mesa/state_tracker/st_util.h:119) and
 * CSO memcmp state caches (cso_context.c:779,810). */
static void xs_bind_textures(void) {
    glx_fb_flush_pending();
    if (!xs_cur_has_ssbo) return;
    unsigned active = xs_mask & xs_cur_slot_mask;
    if (active && xs_bind_gen == xs_bind_gen_done && active == xs_bind_mask_done) {
        /* Bindings and cached buffer textures already up to date. */
    } else if (active) {
        xs_bind_gen_done = xs_bind_gen;
        xs_bind_mask_done = active;
        if (++xs_btex_pin_gen == 0) xs_btex_pin_gen = 1;
        unsigned pin = xs_btex_pin_gen;
        unsigned at0 = xs_state_active();
        unsigned at = at0;
        for (unsigned m = active; m; m &= m - 1u) {
            unsigned i = (unsigned)__builtin_ctz(m);
            unsigned buf = xs_cur_buf[i];
            unsigned unit = (unsigned)xs_unit((int)i);
            unsigned u = 0x84C0u + unit;
            if (!buf) {
                if (xs_slot_cur_tex[i]) {
                    if (at != u) { RP(glActiveTexture, F_ui)(u); at = u; }
                    RP(glBindTexture, F_uiui)(XS_BUF_TEX, 0);
                    xs_slot_cur_tex[i] = 0;
                }
                continue;
            }
            xs_btex_ent* e = xs_btex_get(buf, pin);
            if (!e) continue;
            if (!e->attached) {
                if (at != u) { RP(glActiveTexture, F_ui)(u); at = u; }
                if (!e->tex) {
                    RP(glGenTextures, F_gentex)(1, &e->tex);
                    RP(glBindTexture, F_uiui)(XS_BUF_TEX, e->tex);
                    RP(glTexParameteri, F_da)(XS_BUF_TEX, 0x2801, 0x2600); /* MIN_FILTER = NEAREST */
                    RP(glTexParameteri, F_da)(XS_BUF_TEX, 0x2800, 0x2600); /* MAG_FILTER = NEAREST */
                } else {
                    RP(glBindTexture, F_uiui)(XS_BUF_TEX, e->tex);
                }
                RP(glTexBuffer, void (*)(unsigned, unsigned, unsigned))(XS_BUF_TEX, XS_R32UI, buf);
                if (shim_p_on()) shim_p_texbuf++;
                e->attached = 1;
                xs_slot_cur_tex[i] = e->tex;
            } else if (xs_slot_cur_tex[i] != e->tex) {
                if (at != u) { RP(glActiveTexture, F_ui)(u); at = u; }
                RP(glBindTexture, F_uiui)(XS_BUF_TEX, e->tex);
                xs_slot_cur_tex[i] = e->tex;
            }
        }
        if (at != at0) RP(glActiveTexture, F_ui)(at0);
    }
    /* Vertex SSBOs are sampled via GL_TEXTURE_BUFFER.  Mali 3.1 keeps the
     * SSBO write cache separate from the texture fetch path, so pending
     * storage/image writes (shadow tilemaps, draw command buffers, ...) are
     * not visible to the buffer textures without a fetch barrier after the
     * bindings are in place. */
    static int xs_no_membar = -1;
    if (xs_no_membar < 0) {
        const char* e = getenv("SHIM_NO_SSBO_BARRIER");
        xs_no_membar = e && e[0] && e[0] != '0';
    }
    {
        glx_ctx* cctx = T_glx.ctx ? (glx_ctx*)T_glx.ctx : NULL;
        static unsigned long noctx_epoch;
        unsigned long* seen = cctx ? &cctx->shim_fetch_epoch : &noctx_epoch;
        int mrt_db1 = 0, mrt_db2 = 0;
        if (active && !xs_no_membar) {
            RP(glGetIntegerv, F_geti)(0x8826, &mrt_db1); /* GL_DRAW_BUFFER1 */
            RP(glGetIntegerv, F_geti)(0x8827, &mrt_db2); /* GL_DRAW_BUFFER2 */
        }
        /* Multi-target FBOs with exactly two color attachments (Blender's
         * viewport overlay/secondary passes) can consume render-target
         * writes on the next pass while vertex-SSBO buffer textures are
         * active.  Mali does not flush that fetch/color cache across these
         * draws without an explicit fetch barrier (unlike plain FBO binds or
         * a single end-of-pass barrier).  Keep this targeted to two-target
         * MRT draws; three-target G-buffer passes and single-target passes
         * rely on the epoch check above. */
        if (active && !xs_no_membar &&
            ((mrt_db1 != 0 && mrt_db2 == 0) || *seen != xs_gpu_write_epoch)) {
            RP(glMemoryBarrier, F_ui)(0x00000008u); /* GL_TEXTURE_FETCH_BARRIER_BIT */
            if (shim_p_on()) shim_p_membar++;
            *seen = xs_gpu_write_epoch;
        }
    }
    xs_apply_bases(glx_cur_prog);
}

/* Indexed-bind dedup uses the same state-set validation pattern as
 * st_validate_state()/CSO caches; tracked generic bindings keep glBindBuffer
 * coherent with BindBufferBase/Range (cf. Mesa bind_buffer_object()). */
GLC void glBindBufferBase(unsigned target, unsigned idx, unsigned buf) {
    if (buf) glx_buf_note_target(buf, target);
    if (target == XS_SSBO && idx < SSBO_MAX_SLOTS) {
        int same_slot = xs_bind_valid[idx] && xs_cur_buf[idx] == buf &&
                        xs_cur_off[idx] == 0 && xs_cur_sz[idx] == -1;
        if (same_slot && glx_generic_binding_matches(target, buf)) {
            /* driver indexed and generic binding already match */
        } else {
            RP(glBindBufferBase, XS_bbb)(target, idx, buf);
            if (!same_slot) xs_bind_gen++;
            xs_cur_buf[idx] = buf; xs_cur_off[idx] = 0; xs_cur_sz[idx] = -1;
            xs_bind_valid[idx] = 1;
            glx_note_generic_binding(target, buf);
        }
    } else {
        RP(glBindBufferBase, XS_bbb)(target, idx, buf);
        glx_note_generic_binding(target, buf);
    }
    if (target == 0x92C0) {                     /* ATOMIC_COUNTER_BUFFER -> emulated SSBO */
        RP(glBindBufferBase, XS_bbb)(XS_SSBO, 54u + (idx & 15u), buf);
        glx_restore_ssbo_generic_binding();
    }
}

GLC void glBindBufferRange(unsigned target, unsigned idx, unsigned buf, long off, long size) {
    if (buf) glx_buf_note_target(buf, target);
    if (target == XS_SSBO && idx < SSBO_MAX_SLOTS) {
        int same_slot = xs_bind_valid[idx] && xs_cur_buf[idx] == buf &&
                        xs_cur_off[idx] == off && xs_cur_sz[idx] == size;
        if (same_slot && glx_generic_binding_matches(target, buf)) {
            /* driver indexed and generic binding already match */
        } else {
            RP(glBindBufferRange, XS_bbr)(target, idx, buf, off, size);
            if (!same_slot) xs_bind_gen++;
            xs_cur_buf[idx] = buf; xs_cur_off[idx] = off; xs_cur_sz[idx] = size;
            xs_bind_valid[idx] = 1;
            glx_note_generic_binding(target, buf);
        }
    } else {
        RP(glBindBufferRange, XS_bbr)(target, idx, buf, off, size);
        glx_note_generic_binding(target, buf);
    }
    if (target == 0x92C0) {
        RP(glBindBufferRange, XS_bbr)(XS_SSBO, 54u + (idx & 15u), buf, off, size);
        glx_restore_ssbo_generic_binding();
    }
}
