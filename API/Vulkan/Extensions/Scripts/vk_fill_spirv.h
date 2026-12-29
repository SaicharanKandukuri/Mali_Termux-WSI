/* Builds a geometry shader that draws a triangle's edges (or corners) and passes
 * every vertex shader output through unchanged. Pure C, no Vulkan types. */
#ifndef WSI_VK_FILL_SPIRV_H
#define WSI_VK_FILL_SPIRV_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FS_MAXV 40
typedef struct { uint32_t* w; size_t n, cap; int bad; } fs_buf;

static void fs_put(fs_buf* b, uint32_t v) {
    if (b->n == b->cap) {
        size_t c = b->cap ? b->cap * 2 : 1024;
        uint32_t* t = realloc(b->w, c * 4);
        if (!t) { b->bad = 1; return; }
        b->w = t; b->cap = c;
    }
    b->w[b->n++] = v;
}
static void fs_op(fs_buf* b, uint32_t op, int n, const uint32_t* a) {
    fs_put(b, ((uint32_t)(n + 1) << 16) | op);
    for (int i = 0; i < n; i++) fs_put(b, a[i]);
}
#define FS(b, op, ...) do { const uint32_t a_[] = { __VA_ARGS__ }; \
    fs_op(b, op, (int)(sizeof a_ / 4), a_); } while (0)
static void fs_copy(fs_buf* b, const uint32_t* in) {
    for (uint32_t i = 0; i < in[0] >> 16; i++) fs_put(b, in[i]);
}

typedef struct {
    uint32_t id, ptr, type;      /* original output variable, its pointer type and pointee */
    int member;                  /* -1 = whole variable, else index of Position in the block */
    uint32_t mtype;
    uint32_t in, in_ptr, out_ptr;
    uint32_t sin, sout;          /* block only: our own input and output Block types */
} fs_var;

#define FS_EACH(i) for (size_t i = 5; i < len && (code[i] >> 16) && i + (code[i] >> 16) <= len; i += code[i] >> 16)

/* NULL if the vertex shader can't be handled. Caller frees. points: 0 = lines. */
static uint32_t* wsi_fill_build_gs(const uint32_t* code, size_t len, const char* entry,
                                   int points, size_t* out_len) {
    if (len < 5 || code[0] != 0x07230203) return NULL;
    uint32_t bound = code[3];
    if (!bound || bound > (1u << 22)) return NULL;
    const uint32_t** def = calloc(bound, sizeof *def);   /* types, constants, variables */
    if (!def) return NULL;
    const uint32_t* ep = NULL;
    uint32_t tvoid = 0, tfn = 0, tint = 0;
    FS_EACH(i) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16, id = 0;
        if (op == 54) break;                             /* first function */
        if (op == 15 && wc > 3 && in[1] == 0 &&
            !strncmp((const char*)(in + 3), entry, (wc - 3) * 4)) ep = in;
        if (op >= 19 && op <= 38 && wc > 1) id = in[1];
        else if (((op >= 41 && op <= 52) || op == 59) && wc > 2) id = in[2];
        if (id && id < bound) def[id] = in;
        if (op == 19) tvoid = in[1];
        if (op == 21 && wc == 4 && in[2] == 32 && in[3] == 1) tint = in[1];
    }
    fs_var v[FS_MAXV];
    int nv = 0, have_pos = 0;
    if (ep) {
        uint32_t wc = ep[0] >> 16, k = 3;
        while (k < wc) {                                 /* skip the name */
            uint32_t w = ep[k++];
            if (!(w & 0xff) || !(w & 0xff00) || !(w & 0xff0000) || !(w >> 24)) break;
        }
        for (; k < wc; k++) {
            uint32_t id = ep[k];
            const uint32_t* var = id < bound ? def[id] : NULL;
            if (!var || (var[0] & 0xffff) != 59 || var[3] != 3 /* Output */) continue;
            const uint32_t* pt = var[1] < bound ? def[var[1]] : NULL;
            if (!pt || (pt[0] & 0xffff) != 32) goto fail;
            fs_var x = { .id = id, .ptr = var[1], .type = pt[3], .member = -1 };
            int builtin = -1, block = 0;
            FS_EACH(i) {
                const uint32_t* in = code + i;
                uint32_t op = in[0] & 0xffff, n = in[0] >> 16;
                if (op == 71 && n > 3 && in[1] == id && in[2] == 11) builtin = (int)in[3];
                if (op == 72 && n > 4 && in[1] == x.type && in[3] == 11) {
                    block = 1;
                    if (in[4] == 0) x.member = (int)in[2];
                }
            }
            if (builtin > 0) continue;                   /* PointSize, ClipDistance, ... */
            if (builtin == 0) have_pos = 1;
            if (block) {
                if (x.member < 0) continue;
                const uint32_t* st = def[x.type];
                if (!st || (st[0] & 0xffff) != 30) goto fail;
                x.mtype = st[2 + x.member];
                have_pos = 1;
            }
            if (nv == FS_MAXV) goto fail;
            v[nv++] = x;
        }
    }
    if (!have_pos) goto fail;
    for (uint32_t i = 1; i < bound; i++) {
        const uint32_t* t = def[i];
        if (t && (t[0] & 0xffff) == 33 && (t[0] >> 16) == 3 && t[2] == tvoid) tfn = i;
    }

    fs_buf b = {0};
    uint32_t next = bound;
    fs_put(&b, code[0]); fs_put(&b, code[1]); fs_put(&b, 0); fs_put(&b, 0); fs_put(&b, 0);
    FS_EACH(i) if ((code[i] & 0xffff) == 17) fs_copy(&b, code + i);
    FS(&b, 17, 2);                                       /* Capability Geometry */
    FS_EACH(i) if ((code[i] & 0xffff) == 10) fs_copy(&b, code + i);
    FS_EACH(i) if ((code[i] & 0xffff) == 14) fs_copy(&b, code + i);

    int add_void = !tvoid, add_fn = !tfn, add_int = !tint;
    if (add_void) tvoid = next++;
    if (add_fn) tfn = next++;
    if (add_int) tint = next++;
    uint32_t fmain = next++, label = next++, cst[4];
    for (int i = 0; i < 4; i++) cst[i] = next++;
    for (int i = 0; i < nv; i++) {
        v[i].in = next++;
        /* Mali draws nothing when input and output share one gl_PerVertex type */
        if (v[i].member >= 0) { v[i].sin = next++; v[i].sout = next++; }
    }

    size_t at = b.n;                                     /* EntryPoint Geometry "main" */
    fs_put(&b, 0); fs_put(&b, 3); fs_put(&b, fmain); fs_put(&b, 0x6e69616d); fs_put(&b, 0);
    for (int i = 0; i < nv; i++) { fs_put(&b, v[i].in); fs_put(&b, v[i].id); }
    if (!b.bad) b.w[at] = ((uint32_t)(b.n - at) << 16) | 15;
    FS(&b, 16, fmain, 22);                               /* Triangles */
    FS(&b, 16, fmain, 0, 1);                             /* Invocations 1 */
    FS(&b, 16, fmain, points ? 27u : 28u);               /* OutputPoints / OutputLineStrip */
    FS(&b, 16, fmain, 26, points ? 3u : 4u);             /* OutputVertices */

    FS_EACH(i) {                                         /* annotations */
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, n = in[0] >> 16;
        int replaced = 0;                                /* the VS block, not used here */
        for (int k = 0; k < nv; k++)
            if (v[k].member >= 0 && n > 1 && in[1] == v[k].type) replaced = 1;
        if (replaced) continue;
        if (op == 72) { fs_copy(&b, in); continue; }
        if (op != 71 || n < 3 || in[1] >= bound || !def[in[1]]) continue;
        uint32_t dop = def[in[1]][0] & 0xffff;
        if (dop != 59) { fs_copy(&b, in); continue; }
        for (int k = 0; k < nv; k++) {
            if (v[k].id != in[1] || in[2] == 35 || in[2] == 36 || in[2] == 37) continue;  /* xfb */
            fs_copy(&b, in);
            size_t s = b.n;
            fs_copy(&b, in);
            if (!b.bad) b.w[s + 1] = v[k].in;
        }
    }

    for (int i = 0; i < nv; i++) {
        if (v[i].member < 0) continue;
        FS(&b, 71, v[i].sin, 2);                         /* Block */
        FS(&b, 72, v[i].sin, 0, 11, 0);                  /* BuiltIn Position */
        FS(&b, 71, v[i].sout, 2);
        FS(&b, 72, v[i].sout, 0, 11, 0);
    }

    FS_EACH(i) {                                         /* types and constants */
        uint32_t op = code[i] & 0xffff;
        if (op == 54) break;
        if ((op >= 19 && op <= 39) || (op >= 41 && op <= 52)) fs_copy(&b, code + i);
    }
    if (add_void) FS(&b, 19, tvoid);
    if (add_fn) FS(&b, 33, tfn, tvoid);
    if (add_int) FS(&b, 21, tint, 32, 1);
    for (uint32_t i = 0; i < 4; i++) FS(&b, 43, tint, cst[i], i);
    for (int i = 0; i < nv; i++) {
        uint32_t arr = next++, parr = next++;
        v[i].in_ptr = next++;
        v[i].out_ptr = next++;
        uint32_t t = v[i].member < 0 ? v[i].type : v[i].mtype;
        uint32_t in_type = v[i].type, out_var_ptr = v[i].ptr;
        if (v[i].member >= 0) {
            FS(&b, 30, v[i].sin, t);                     /* OpTypeStruct */
            FS(&b, 30, v[i].sout, t);
            in_type = v[i].sin;
            out_var_ptr = next++;
            FS(&b, 32, out_var_ptr, 3, v[i].sout);
        }
        FS(&b, 28, arr, in_type, cst[3]);
        FS(&b, 32, parr, 1, arr);
        FS(&b, 32, v[i].in_ptr, 1, t);
        FS(&b, 32, v[i].out_ptr, 3, t);
        FS(&b, 59, parr, v[i].in, 1);
        FS(&b, 59, out_var_ptr, v[i].id, 3);
    }

    FS(&b, 54, tvoid, fmain, 0, tfn);
    FS(&b, 248, label);
    static const int order[4] = { 0, 1, 2, 0 };
    for (int e = 0; e < (points ? 3 : 4); e++) {
        for (int i = 0; i < nv; i++) {
            uint32_t t = v[i].member < 0 ? v[i].type : v[i].mtype;
            uint32_t src = next++, val = next++, dst = v[i].id;
            if (v[i].member < 0) {
                FS(&b, 65, v[i].in_ptr, src, v[i].in, cst[order[e]]);
            } else {
                FS(&b, 65, v[i].in_ptr, src, v[i].in, cst[order[e]], cst[0]);
                dst = next++;
                FS(&b, 65, v[i].out_ptr, dst, v[i].id, cst[0]);
            }
            FS(&b, 61, t, val, src);
            FS(&b, 62, dst, val);
        }
        fs_put(&b, (1u << 16) | 218);                    /* EmitVertex */
    }
    fs_put(&b, (1u << 16) | 219);                        /* EndPrimitive */
    fs_put(&b, (1u << 16) | 253);                        /* Return */
    fs_put(&b, (1u << 16) | 56);                         /* FunctionEnd */

    free(def);
    if (b.bad) { free(b.w); return NULL; }
    b.w[3] = next;
    *out_len = b.n;
    return b.w;
fail:
    free(def);
    return NULL;
}
#endif
