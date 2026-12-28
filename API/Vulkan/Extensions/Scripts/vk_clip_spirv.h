/* SPIR-V rewrite for shaderClipDistance emulation. Pure C, no Vulkan types.
 * gl_ClipDistance becomes a Private array; a new main() wraps the original one and
 * moves the 8 distances through two vec4 varyings (base, base+1).
 * The fragment wrapper runs the original main() and then discards. */
#ifndef WSI_VK_CLIP_SPIRV_H
#define WSI_VK_CLIP_SPIRV_H
#include "vk_fill_spirv.h"   /* fs_buf, fs_put, fs_op, FS, fs_copy, FS_EACH */

/* bit n = location n may be in use (each Location is assumed to span 4) */
static uint64_t cd_locations(const uint32_t* code, size_t len) {
    uint64_t m = 0;
    FS_EACH(i) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, n = in[0] >> 16, loc = 64;
        if (op == 71 && n > 3 && in[2] == 30) loc = in[3];
        if (op == 72 && n > 4 && in[3] == 30) loc = in[4];
        if (loc < 60) m |= (uint64_t)0xf << loc;
    }
    return m;
}

/* 0 = lines up with fs_put; returns the id of an existing type or 0 */
static uint32_t cd_find(const uint32_t* code, size_t len, uint32_t op, uint32_t a, uint32_t b) {
    FS_EACH(i) {
        const uint32_t* in = code + i;
        uint32_t n = in[0] >> 16;
        if ((in[0] & 0xffff) != op) continue;
        if (op == 19 || op == 20) return in[1];
        if (op == 21 && in[2] == a) return in[1];
        if (op == 22 && in[2] == a && n == 3) return in[1];
        if (op == 23 && in[2] == a && in[3] == b) return in[1];
        if (op == 33 && n == 3 && in[2] == a) return in[1];
    }
    return 0;
}

/* Returns NULL if unsupported or (vertex) if the shader has no ClipDistance.
 * frag: code may be NULL, which builds a discard-only shader (depth-only passes). */
static uint32_t* wsi_clip_rewrite(const uint32_t* code, size_t len, const char* entry,
                                  int frag, uint32_t base, size_t* out_len) {
    static const uint32_t stub[] = {             /* empty fragment shader "main" */
        0x07230203, 0x00010000, 0, 5, 0,
        (2u<<16)|17, 1,  (3u<<16)|14, 0, 1,
        (5u<<16)|15, 4, 3, 0x6e69616d, 0,  (3u<<16)|16, 3, 7,
        (2u<<16)|19, 1,  (3u<<16)|33, 2, 1,
        (5u<<16)|54, 1, 3, 0, 2,  (2u<<16)|248, 4,  (1u<<16)|253,  (1u<<16)|56 };
    if (!code) { code = stub; len = sizeof stub / 4; entry = "main"; }
    if (len < 5 || code[0] != 0x07230203) return NULL;
    uint32_t bound = code[3], next = bound;
    if (!bound || bound > (1u << 22)) return NULL;
    const uint32_t** def = calloc(bound, sizeof *def);
    uint32_t* priv = calloc(bound, sizeof *priv);   /* 1 = pointer now in Private storage */
    fs_buf types = {0}, body = {0}, b = {0};
    if (!def || !priv) goto fail;

    const uint32_t* ep = NULL;
    FS_EACH(i) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16, id = 0;
        if (op == 15 && wc > 3 && in[1] == (frag ? 4u : 0u) &&
            !strncmp((const char*)(in + 3), entry, (wc - 3) * 4)) ep = in;
        if (op >= 19 && op <= 38 && wc > 1) id = in[1];
        else if ((op == 43 || op == 59) && wc > 2) id = in[2];
        if (id && id < bound) def[id] = in;
    }
    if (!ep) goto fail;

    /* find ClipDistance: a standalone variable or a member of an output block */
    uint32_t var = 0, member = 0, arr = 0;
    int in_block = 0;
    FS_EACH(i) {
        const uint32_t* v = code + i;
        if ((v[0] & 0xffff) != 59 || v[3] != (frag ? 1u : 3u)) continue;
        const uint32_t* pt = v[1] < bound ? def[v[1]] : NULL;
        if (!pt) continue;
        uint32_t id = v[2], type = pt[3];
        for (size_t j = 5; j < len && (code[j] >> 16) && j + (code[j] >> 16) <= len; j += code[j] >> 16) {
            const uint32_t* d = code + j;
            uint32_t op = d[0] & 0xffff, n = d[0] >> 16;
            if (op == 71 && n > 3 && d[1] == id && d[2] == 11 && d[3] == 3) { var = id; arr = type; }
            if (op == 72 && n > 4 && d[1] == type && d[3] == 11 && d[4] == 3 &&
                type < bound && def[type]) { var = id; in_block = 1; member = d[2]; arr = def[type][2 + d[2]]; }
        }
    }
    uint32_t count = 0;
    if (var) {
        const uint32_t* at = arr < bound ? def[arr] : NULL;
        if (!at || (at[0] & 0xffff) != 28 || at[3] >= bound || !def[at[3]]) goto fail;
        count = def[at[3]][3];
        if (!count || count > 8) goto fail;
    } else if (!frag) goto fail;

#define NEED(var_, op_, a_, b_, ...) uint32_t var_ = cd_find(code, len, op_, a_, b_); \
    if (!var_) { var_ = next++; FS(&types, op_, var_, __VA_ARGS__); }
    uint32_t tvoid = cd_find(code, len, 19, 0, 0);
    if (!tvoid) { tvoid = next++; FS(&types, 19, tvoid); }
    NEED(tfn, 33, tvoid, 0, tvoid)
    NEED(tf, 22, 32, 0, 32)
    NEED(tv4, 23, tf, 4, tf, 4)
    uint32_t tint = cd_find(code, len, 21, 32, 0);
    if (!tint) { tint = next++; FS(&types, 21, tint, 32, 1); }
    uint32_t tbool = 0;
    if (frag) {
        tbool = cd_find(code, len, 20, 0, 0);
        if (!tbool) { tbool = next++; FS(&types, 20, tbool); }
    }
    uint32_t zero = next++, one = next++, idx[8];
    FS(&types, 43, tf, zero, 0);
    FS(&types, 43, tf, one, 0x3f800000);
    for (uint32_t i = 0; i < 8; i++) { idx[i] = next++; FS(&types, 43, tint, idx[i], i); }
    uint32_t ptr_v4 = next++, io[2] = { next, next + 1 };
    next += 2;
    FS(&types, 32, ptr_v4, frag ? 1u : 3u, tv4);
    FS(&types, 59, ptr_v4, io[0], frag ? 1u : 3u);
    FS(&types, 59, ptr_v4, io[1], frag ? 1u : 3u);
    uint32_t cd = 0, ptr_f = 0, ptr_arr = 0;
    if (var) {
        ptr_arr = next++; ptr_f = next++; cd = next++;
        FS(&types, 32, ptr_arr, 6, arr);
        FS(&types, 32, ptr_f, 6, tf);
        FS(&types, 59, ptr_arr, cd, 6);
        if (!in_block) priv[var] = 1;
    }

    /* existing function bodies: redirect ClipDistance accesses to Private storage */
    size_t first_fn = len;
    FS_EACH(i) if ((code[i] & 0xffff) == 54) { first_fn = i; break; }
    for (size_t i = first_fn; i < len && (code[i] >> 16) && i + (code[i] >> 16) <= len; i += code[i] >> 16) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16;
        int chain = (op == 65 || op == 66) && wc > 3 && in[3] < bound;
        int copy = op == 83 && wc == 4 && in[3] < bound;
        int hit = var && in_block && chain && in[3] == var && wc > 4 && in[4] < bound &&
                  def[in[4]] && def[in[4]][3] == member;
        int der = (chain || copy) && priv[in[3]];
        if (!hit && !der) { fs_copy(&body, in); continue; }
        const uint32_t* pt = in[1] < bound ? def[in[1]] : NULL;
        if (!pt || in[2] >= bound) goto fail;
        uint32_t p = next++;
        FS(&types, 32, p, 6, pt[3]);
        priv[in[2]] = 1;
        if (hit && wc == 5) { FS(&body, 83, p, in[2], cd); continue; }
        size_t s = body.n;
        if (hit) {                                   /* drop the member index */
            fs_put(&body, ((wc - 1) << 16) | op);
            fs_put(&body, p); fs_put(&body, in[2]); fs_put(&body, cd);
            for (uint32_t k = 5; k < wc; k++) fs_put(&body, in[k]);
        } else {
            fs_copy(&body, in);
            if (!body.bad) {
                body.w[s + 1] = p;
                if (in[3] == var && !in_block) body.w[s + 3] = cd;
            }
        }
    }
    /* direct load/store of the whole standalone variable */
    if (var && !in_block && !body.bad)
        for (size_t i = 0; i < body.n; i += body.w[i] >> 16) {
            uint32_t op = body.w[i] & 0xffff;
            if (op == 61 && body.w[i + 3] == var) body.w[i + 3] = cd;
            if (op == 62 && body.w[i + 1] == var) body.w[i + 1] = cd;
        }

    /* the wrapper */
    uint32_t old_main = ep[2], wrap = next++;
    FS(&body, 54, tvoid, wrap, 0, tfn);
    FS(&body, 248, next++);
    if (!frag) {
        FS(&body, 57, tvoid, next++, old_main);
        for (uint32_t v = 0; v < 2; v++) {
            uint32_t c[4];
            for (uint32_t k = 0; k < 4; k++) {
                uint32_t i = v * 4 + k;
                c[k] = one;
                if (i >= count) continue;
                uint32_t p = next++;
                c[k] = next++;
                FS(&body, 65, ptr_f, p, cd, idx[i]);
                FS(&body, 61, tf, c[k], p);
            }
            uint32_t vec = next++;
            FS(&body, 80, tv4, vec, c[0], c[1], c[2], c[3]);
            FS(&body, 62, io[v], vec);
        }
        FS(&body, 253);
    } else {
        uint32_t f[8], any = 0;
        for (uint32_t v = 0; v < 2; v++) {
            uint32_t vec = next++;
            FS(&body, 61, tv4, vec, io[v]);
            for (uint32_t k = 0; k < 4; k++) {
                f[v * 4 + k] = next++;
                FS(&body, 81, tf, f[v * 4 + k], vec, k);
            }
        }
        for (uint32_t i = 0; i < count; i++) {       /* the app reads gl_ClipDistance */
            uint32_t p = next++;
            FS(&body, 65, ptr_f, p, cd, idx[i]);
            FS(&body, 62, p, f[i]);
        }
        FS(&body, 57, tvoid, next++, old_main);
        for (uint32_t i = 0; i < 8; i++) {
            uint32_t lt = next++;
            FS(&body, 184, tbool, lt, f[i], zero);
            if (any) { uint32_t o = next++; FS(&body, 166, tbool, o, any, lt); any = o; }
            else any = lt;
        }
        uint32_t kill = next++, merge = next++;
        FS(&body, 247, merge, 0);
        FS(&body, 250, any, kill, merge);
        FS(&body, 248, kill);
        FS(&body, 252);
        FS(&body, 248, merge);
        FS(&body, 253);
    }
    FS(&body, 56);

    /* assemble */
    fs_put(&b, code[0]); fs_put(&b, code[1]); fs_put(&b, 0); fs_put(&b, 0); fs_put(&b, 0);
    int decorated = 0;
    for (size_t i = 5; i < first_fn && (code[i] >> 16); i += code[i] >> 16) {
        const uint32_t* in = code + i;
        uint32_t op = in[0] & 0xffff, wc = in[0] >> 16;
        if (op == 17 && in[1] == 32) continue;       /* Capability ClipDistance */
        if (op == 15) {                              /* keep only our entry point */
            if (in != ep) continue;
            size_t s = b.n;
            fs_copy(&b, in);
            if (var && !in_block) {                  /* drop the old builtin from the interface */
                uint32_t k = 3;
                while (k < wc) { uint32_t w = in[k++];
                    if (!(w & 0xff) || !(w & 0xff00) || !(w & 0xff0000) || !(w >> 24)) break; }
                size_t o = s + k;
                for (; k < wc; k++) if (in[k] != var && !b.bad) b.w[o++] = in[k];
                if (!b.bad) b.n = o;
            }
            fs_put(&b, io[0]); fs_put(&b, io[1]);
            if (cd && code[1] >= 0x10400) fs_put(&b, cd);
            if (!b.bad) { b.w[s] = ((uint32_t)(b.n - s) << 16) | 15; b.w[s + 2] = wrap; }
            continue;
        }
        if (op == 16 || op == 331) {
            if (in[1] != old_main) continue;
            if (frag && in[2] == 9) continue;        /* EarlyFragmentTests would keep depth */
            size_t s = b.n;
            fs_copy(&b, in);
            if (!b.bad) b.w[s + 1] = wrap;
            continue;
        }
        if (op == 71 && var && !in_block && in[1] == var) continue;
        if (!decorated && ((op >= 19 && op <= 59) || op == 1)) {
            FS(&b, 71, io[0], 30, base);
            FS(&b, 71, io[1], 30, base + 1);
            decorated = 1;
        }
        if (var && !in_block && op == 59 && in[2] == var) continue;
        fs_copy(&b, in);
    }
    for (size_t i = 0; i < types.n; i++) fs_put(&b, types.w[i]);
    for (size_t i = 0; i < body.n; i++) fs_put(&b, body.w[i]);
    if (b.bad || types.bad || body.bad || !decorated) goto fail;
    b.w[3] = next;
    *out_len = b.n;
    free(def); free(priv); free(types.w); free(body.w);
    return b.w;
fail:
    free(def); free(priv); free(types.w); free(body.w); free(b.w);
    return NULL;
#undef NEED
}
#endif
