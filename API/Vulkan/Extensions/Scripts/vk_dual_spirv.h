/* SPIR-V rewrite for dualSrcBlend emulation. Pure C, no Vulkan types.
 * The two outputs (Location 0, Index 0/1) move to unused locations and a new
 * main() runs the original one, then writes a single output at Location 0. */
#ifndef WSI_VK_DUAL_SPIRV_H
#define WSI_VK_DUAL_SPIRV_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define DS_FACTOR 0   /* out = factor(src0, src1): multiplies the destination */
#define DS_SOURCE 1   /* out = src0 * factor(src0, src1) */
#define DS_PLAIN  2   /* out = src0 */

/* factors are VkBlendFactor values; these are the ones a shader can compute */
static int ds_factor_ok(uint32_t f) {
    return f <= 3 || f == 6 || f == 7 || (f >= 15 && f <= 18);
}

typedef struct { uint32_t* p; size_t n, cap; int bad; } ds_buf;
static void ds_put(ds_buf* b, const uint32_t* w, size_t n) {
    if (b->bad) return;
    if (b->n + n > b->cap) {
        size_t c = (b->n + n) * 2 + 64;
        uint32_t* p = realloc(b->p, c * 4);
        if (!p) { b->bad = 1; return; }
        b->p = p; b->cap = c;
    }
    memcpy(b->p + b->n, w, n * 4);
    b->n += n;
}
#define DS_OP(b, op, ...) do { uint32_t w_[] = { 0, __VA_ARGS__ };          \
    w_[0] = (uint32_t)(sizeof w_ / 4) << 16 | (op); ds_put(b, w_, sizeof w_ / 4); } while (0)

typedef struct { ds_buf* b; uint32_t next, v4, one, zero, ones, src0, src1; } ds_gen;

static uint32_t ds_splat_alpha(ds_gen* g, uint32_t v) {
    uint32_t r = g->next++;
    DS_OP(g->b, 79, g->v4, r, v, v, 3, 3, 3, 3);          /* OpVectorShuffle */
    return r;
}
static uint32_t ds_emit_factor(ds_gen* g, uint32_t f) {
    uint32_t v;
    switch (f) {
    case 0:  return g->zero;
    case 1:  return g->ones;
    case 2: case 3:   v = g->src0; break;
    case 15: case 16: v = g->src1; break;
    case 6: case 7:   v = ds_splat_alpha(g, g->src0); break;
    default:          v = ds_splat_alpha(g, g->src1); break;
    }
    if (f == 3 || f == 7 || f == 16 || f == 18) {
        uint32_t r = g->next++;
        DS_OP(g->b, 131, g->v4, r, g->ones, v);           /* OpFSub: 1 - v */
        v = r;
    }
    return v;
}

/* Returns NULL if the shader has no Index=1 output or has an unsupported layout. */
static uint32_t* wsi_dual_rewrite(const uint32_t* code, size_t len, const char* entry,
                                  int mode, uint32_t fcolor, uint32_t falpha, size_t* out_len) {
    if (len < 5 || code[0] != 0x07230203 || !ds_factor_ok(fcolor) || !ds_factor_ok(falpha))
        return NULL;
    uint32_t bound = code[3];
    if (!bound || bound > (1u << 22)) return NULL;
    const uint32_t** def = calloc(bound, sizeof *def);    /* types and variables */
    uint32_t* loc = calloc(bound, sizeof *loc);           /* location + 1 */
    uint32_t* idx = calloc(bound, sizeof *idx);           /* index + 1 */
    ds_buf b = {0};
    uint32_t* result = NULL;
    uint32_t fn = 0, fvoid = 0, ftype = 0, tfloat = 0, tvec4 = 0;
    if (!def || !loc || !idx) goto done;

    for (size_t i = 5; i < len; ) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16;
        if (!wc || i + wc > len) goto done;
        if (op == 15 && wc > 3 && in[1] == 4 &&
            !strncmp((const char*)(in + 3), entry, (size_t)(wc - 3) * 4)) fn = in[2];
        if (op == 71 && wc > 3 && in[1] < bound) {
            if (in[2] == 30) loc[in[1]] = in[3] + 1;
            if (in[2] == 32) idx[in[1]] = in[3] + 1;
        }
        if (op == 22 && wc == 3 && in[2] == 32) { tfloat = in[1]; def[in[1] % bound] = in; }
        if ((op == 23 || op == 32) && wc > 3 && in[1] < bound) def[in[1]] = in;
        if (op == 23 && wc == 4 && tfloat && in[2] == tfloat && in[3] == 4) tvec4 = in[1];
        if (op == 59 && wc > 3 && in[2] < bound) def[in[2]] = in;
        if (op == 54 && wc == 5 && in[2] == fn) { fvoid = in[1]; ftype = in[4]; }
        i += wc;
    }

    /* the two source variables and two free locations */
    uint32_t var[2] = {0, 0}, type[2], comps[2], used = 1;
    for (uint32_t id = 1; id < bound; id++) {
        if (!def[id] || (def[id][0] & 0xffff) != 59 || def[id][3] != 3 || !loc[id]) continue;
        uint32_t l = loc[id] - 1, x = idx[id] ? idx[id] - 1 : 0;
        if (l < 8) used |= 1u << l;
        if (l == 0 && x < 2) var[x] = id;
    }
    if (!fn || !fvoid || !tfloat || !var[0] || !var[1]) goto done;
    for (int k = 0; k < 2; k++) {
        uint32_t pt = def[var[k]][1];
        if (pt >= bound || !def[pt] || (def[pt][0] & 0xffff) != 32) goto done;
        type[k] = def[pt][3];
        if (type[k] == tfloat) comps[k] = 1;
        else if (type[k] < bound && def[type[k]] && (def[type[k]][0] & 0xffff) == 23 &&
                 def[type[k]][2] == tfloat) comps[k] = def[type[k]][3];
        else goto done;
    }
    uint32_t spare[2], ns = 0;
    for (uint32_t l = 1; l < 8 && ns < 2; l++)
        if (!(used & (1u << l))) spare[ns++] = l;
    if (ns < 2) goto done;

    ds_gen g = { &b, bound, tvec4, 0, 0, 0, 0, 0 };
    uint32_t new_ptr = g.next++, new_var = g.next++, new_fn = g.next++;
    int declare_v4 = !tvec4;
    if (declare_v4) g.v4 = g.next++;
    g.one = g.next++; g.zero = g.next++; g.ones = g.next++;
    uint32_t czero = g.next++;

    ds_put(&b, code, 5);
    int decorated = 0, declared = 0;
    for (size_t i = 5; i < len; ) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16;
        i += wc;
        if (op == 15 && wc > 3 && in[1] == 4 && in[2] == fn) {
            size_t at = b.n;
            ds_put(&b, in, wc);
            ds_put(&b, &new_var, 1);
            if (!b.bad) { b.p[at] = (wc + 1) << 16 | op; b.p[at + 2] = new_fn; }
            continue;
        }
        if ((op == 16 || op == 331) && wc > 2 && in[1] == fn) {
            size_t at = b.n;
            ds_put(&b, in, wc);
            if (!b.bad) b.p[at + 1] = new_fn;
            continue;
        }
        if (op == 71 && !decorated) {
            DS_OP(&b, 71, new_var, 30, 0);
            decorated = 1;
        }
        if (op == 71 && wc > 3 && (in[1] == var[0] || in[1] == var[1])) {
            if (in[2] == 32) continue;                     /* drop Index */
            if (in[2] == 30) { DS_OP(&b, 71, in[1], 30, spare[in[1] == var[1]]); continue; }
        }
        if (op == 54 && !declared) {
            if (declare_v4) DS_OP(&b, 23, g.v4, tfloat, 4);
            DS_OP(&b, 32, new_ptr, 3, g.v4);
            DS_OP(&b, 59, new_ptr, new_var, 3);
            DS_OP(&b, 43, tfloat, g.one, 0x3f800000u);
            DS_OP(&b, 43, tfloat, czero, 0);
            DS_OP(&b, 44, g.v4, g.zero, czero, czero, czero, czero);
            DS_OP(&b, 44, g.v4, g.ones, g.one, g.one, g.one, g.one);
            declared = 1;
        }
        ds_put(&b, in, wc);
    }

    DS_OP(&b, 54, fvoid, new_fn, 0, ftype);
    DS_OP(&b, 248, g.next++);
    DS_OP(&b, 57, fvoid, g.next++, fn);                    /* call the original main */
    uint32_t src[2];
    for (int k = 0; k < 2; k++) {
        uint32_t raw = g.next++;
        DS_OP(&b, 61, type[k], raw, var[k]);
        if (comps[k] == 4 && type[k] == g.v4) { src[k] = raw; continue; }
        uint32_t c[4];
        for (uint32_t j = 0; j < 4; j++) {                 /* pad with (0,0,0,1) */
            c[j] = j == 3 ? g.one : czero;
            if (j >= comps[k]) continue;
            if (comps[k] == 1) { c[j] = raw; continue; }
            c[j] = g.next++;
            DS_OP(&b, 81, tfloat, c[j], raw, j);
        }
        src[k] = g.next++;
        DS_OP(&b, 80, g.v4, src[k], c[0], c[1], c[2], c[3]);
    }
    g.src0 = src[0]; g.src1 = src[1];

    uint32_t out = g.src0;
    if (mode != DS_PLAIN) {
        uint32_t fc = ds_emit_factor(&g, fcolor);
        uint32_t fa = ds_emit_factor(&g, falpha);
        out = g.next++;
        DS_OP(&b, 79, g.v4, out, fc, fa, 0, 1, 2, 7);      /* rgb from color, a from alpha */
        if (mode == DS_SOURCE) {
            uint32_t m = g.next++;
            DS_OP(&b, 133, g.v4, m, g.src0, out);          /* OpFMul */
            out = m;
        }
    }
    DS_OP(&b, 62, new_var, out);
    ds_put(&b, (const uint32_t[]){ 1u << 16 | 253 }, 1);
    ds_put(&b, (const uint32_t[]){ 1u << 16 | 56 }, 1);

    if (!b.bad) { b.p[3] = g.next; *out_len = b.n; result = b.p; b.p = NULL; }
done:
    free(b.p); free(def); free(loc); free(idx);
    return result;
}
#endif
