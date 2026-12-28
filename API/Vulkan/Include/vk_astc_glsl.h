// ASTC 4x4 encoder bodies for the Vulkan transcode shaders.
// Derived from kAstcEncoder / kAstcEncoderHdr in gl_desktop_astc.h (names prefixed with ax_).
#pragma once
namespace dt_detail {
static const char* kVkAstcLdr = R"GLSL(// ASTC unquantized weights (0..64) / 64 for 2-bit and 3-bit weights
const float ax_kW2[4] = float[4](0.0, 0.328125, 0.671875, 1.0);
const float ax_kW3[8] = float[8](0.0, 0.140625, 0.28125, 0.421875, 0.578125, 0.71875, 0.859375, 1.0);

vec4 ax_g_p[16];     // pixels, 0..255 (alpha forced to 0 for opaque blocks)
int  ax_g_idx[16];   // weight indices
uint ax_g_o[4];      // output block
bool ax_g_alpha;     // block has alpha -> CEM 12, 2-bit weights
int  ax_g_nl;        // weight levels

float ax_level(int i) { return ax_g_alpha ? ax_kW2[i] : ax_kW3[i]; }

// write the low n bits of v at bit position pos of the block (LSB first)
void ax_setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    ax_g_o[w] |= v << uint(s);
    if (s + n > 32) ax_g_o[w + 1] |= v >> uint(32 - s);
}

vec4 ax_q8(vec4 v) { return clamp(floor(v + 0.5), 0.0, 255.0); }

// CEM 8 / 12 need sum(e1.rgb) >= sum(e0.rgb), otherwise the decoder applies blue contraction
void ax_orderEnds(inout vec4 e0, inout vec4 e1) {
    if (e0.r + e0.g + e0.b > e1.r + e1.g + e1.b) { vec4 t = e0; e0 = e1; e1 = t; }
}

// choose the nearest weight for every pixel, return the squared error
float ax_assign(vec4 e0, vec4 e1) {
    vec4 d = e1 - e0;
    float dd = dot(d, d);
    float err = 0.0;
    for (int i = 0; i < 16; i++) {
        int bi = 0;
        if (dd > 0.0) {
            float t = clamp(dot(ax_g_p[i] - e0, d) / dd, 0.0, 1.0);
            float bd = 1e9;
            for (int k = 0; k < ax_g_nl; k++) {
                float dk = abs(t - ax_level(k));
                if (dk < bd) { bd = dk; bi = k; }
            }
        }
        ax_g_idx[i] = bi;
        vec4 r = e0 + d * ax_level(bi) - ax_g_p[i];
        err += dot(r, r);
    }
    return err;
}

// least squares endpoints for the current weights
bool ax_refine(out vec4 e0, out vec4 e1) {
    float a = 0.0, b = 0.0, c = 0.0;
    vec4 sa = vec4(0.0);
    vec4 sb = vec4(0.0);
    for (int i = 0; i < 16; i++) {
        float w = ax_level(ax_g_idx[i]);
        float iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * ax_g_p[i];
        sb += w * ax_g_p[i];
    }
    e0 = vec4(0.0);
    e1 = vec4(0.0);
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

void astcMain() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;
    ivec2 bp = bc * 4;
    bool solid = true;
    bool hasA = false;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = floor(dtTex[y * 4 + x] * 255.0 + 0.5);
            ax_g_p[y * 4 + x] = c;
            if (any(notEqual(c, ax_g_p[0]))) solid = false;
            if (c.a < 254.5) hasA = true;
        }
    }

    for (int i = 0; i < 4; i++) ax_g_o[i] = 0u;

    if (solid) {
        // void-extent block: whole block is one 16-bit RGBA colour (value * 257 = exact 8-bit)
        vec4 c = ax_g_p[0] * 257.0;
        ax_g_o[0] = 0xFFFFFDFCu;
        ax_g_o[1] = 0xFFFFFFFFu;
        ax_g_o[2] = uint(c.r) | (uint(c.g) << 16);
        ax_g_o[3] = uint(c.b) | (uint(c.a) << 16);
    } else {
        ax_g_alpha = hasA;
        ax_g_nl = hasA ? 4 : 8;
        if (!hasA) { for (int i = 0; i < 16; i++) ax_g_p[i].a = 0.0; }

        // mean + covariance
        vec4 mean = vec4(0.0);
        for (int i = 0; i < 16; i++) mean += ax_g_p[i];
        mean /= 16.0;
        mat4 cov = mat4(0.0);
        for (int i = 0; i < 16; i++) {
            vec4 d = ax_g_p[i] - mean;
            cov += mat4(d * d.x, d * d.y, d * d.z, d * d.w);
        }

        // principal axis: power iteration, started from the column with the largest variance
        int bj = 0;
        float bm = cov[0][0];
        for (int j = 1; j < 4; j++) { if (cov[j][j] > bm) { bm = cov[j][j]; bj = j; } }
        vec4 v = cov[bj];
        for (int it = 0; it < 6; it++) {
            float l = length(v);
            if (l < 1e-6) break;
            v = cov * (v / l);
        }
        float lv = length(v);
        v = (lv > 1e-6) ? v / lv : vec4(0.5);

        float tmin = 1e9, tmax = -1e9;
        for (int i = 0; i < 16; i++) {
            float t = dot(ax_g_p[i] - mean, v);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
        vec4 e0 = ax_q8(mean + v * tmin);
        vec4 e1 = ax_q8(mean + v * tmax);

        float bestErr = 1e30;
        vec4 b0 = e0;
        vec4 b1 = e1;
        int bestIdx[16];
        for (int i = 0; i < 16; i++) bestIdx[i] = 0;
        for (int it = 0; it < ASTC_ITERS; it++) {
            ax_orderEnds(e0, e1);
            float err = ax_assign(e0, e1);
            if (err < bestErr) {
                bestErr = err; b0 = e0; b1 = e1;
                for (int i = 0; i < 16; i++) bestIdx[i] = ax_g_idx[i];
            } else break;
            vec4 n0, n1;
            if (!ax_refine(n0, n1)) break;
            e0 = ax_q8(n0);
            e1 = ax_q8(n1);
        }

        // block mode: 4x4 grid, single plane. 0x53 = 3-bit weights, 0x42 = 2-bit weights
        int nb = hasA ? 2 : 3;
        ax_setBits(0, 11, hasA ? 0x42u : 0x53u);
        // bits 11..12: partitions - 1 = 0
        ax_setBits(13, 4, hasA ? 12u : 8u);               // CEM: RGBA direct / RGB direct
        float vals[8] = float[8](b0.r, b1.r, b0.g, b1.g, b0.b, b1.b, b0.a, b1.a);
        int nv = hasA ? 8 : 6;
        for (int i = 0; i < nv; i++) ax_setBits(17 + 8 * i, 8, uint(vals[i]));
        // weights are stored bit-reversed from the top of the block
        for (int k = 0; k < 16; k++) {
            uint rev = 0u;
            for (int j = 0; j < nb; j++) rev |= ((uint(bestIdx[k]) >> uint(j)) & 1u) << uint(nb - 1 - j);
            ax_setBits(128 - (k + 1) * nb, nb, rev);
        }
    }

    int base = ((int(gl_GlobalInvocationID.z) * u_imageSizeInBlocks.y + bc.y) * u_imageSizeInBlocks.x + bc.x) * 4;
    astc[base + 0] = ax_g_o[0];
    astc[base + 1] = ax_g_o[1];
    astc[base + 2] = ax_g_o[2];
    astc[base + 3] = ax_g_o[3];
}
)GLSL";
static const char* kVkAstcHdr = R"GLSL(// ASTC unquantized 3-bit weights (0..64) / 64
const float ax_kW3[8] = float[8](0.0, 0.140625, 0.28125, 0.421875, 0.578125, 0.71875, 0.859375, 1.0);
// largest endpoint codes that still decode to a finite half (exponent code <= 30)
const float ax_kMaxRG = 247.0;   // 247 * 256 = 63232 < 31 * 2048
const float ax_kMaxB  = 123.0;   // 123 * 512 = 62976

vec3 ax_g_p[16];     // pixels in the LNS domain
uint ax_g_h[48];     // half bits (r, g, b) of the 16 pixels
int  ax_g_idx[16];   // weight indices
uint ax_g_o[4];      // output block

void ax_setBits(int pos, int n, uint v) {
    v &= (1u << uint(n)) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    ax_g_o[w] |= v << uint(s);
    if (s + n > 32) ax_g_o[w + 1] |= v >> uint(32 - s);
}

// float -> half bits; negative / NaN -> 0, +Inf / too large -> 0x7BFF (max finite)
uint ax_toHalf(float x) {
    x = (x > 0.0) ? min(x, 65504.0) : 0.0;
    return packHalf2x16(vec2(x, 0.0)) & 0xFFFFu;
}

// exact inverse of ASTC's lns_to_sf16 for every finite non-negative half
float ax_halfToLns(uint h) {
    uint e = h >> 10;
    uint m = h & 1023u;
    uint t = m << 3;
    uint mc;
    if (t < 1536u)      mc = (t + 2u) / 3u;
    else if (t < 5632u) mc = 2u * m + 128u;
    else                mc = (t + 2052u) / 5u;
    return float((e << 11) | mc);
}

vec3 ax_quantEnd(vec3 v) {
    return vec3(clamp(floor(v.r / 256.0 + 0.5), 0.0, ax_kMaxRG),
                clamp(floor(v.g / 256.0 + 0.5), 0.0, ax_kMaxRG),
                clamp(floor(v.b / 512.0 + 0.5), 0.0, ax_kMaxB));
}
vec3 ax_dequantEnd(vec3 q) { return vec3(q.r * 256.0, q.g * 256.0, q.b * 512.0); }

// nearest weight for every pixel, returns the squared error (LNS domain)
float ax_assign(vec3 e0, vec3 e1) {
    vec3 d = e1 - e0;
    float dd = dot(d, d);
    float err = 0.0;
    for (int i = 0; i < 16; i++) {
        int bi = 0;
        if (dd > 0.0) {
            float t = clamp(dot(ax_g_p[i] - e0, d) / dd, 0.0, 1.0);
            float bd = 1e9;
            for (int k = 0; k < 8; k++) {
                float dk = abs(t - ax_kW3[k]);
                if (dk < bd) { bd = dk; bi = k; }
            }
        }
        ax_g_idx[i] = bi;
        vec3 r = e0 + d * ax_kW3[bi] - ax_g_p[i];
        err += dot(r, r);
    }
    return err;
}

// least squares endpoints for the current weights
bool ax_refine(out vec3 e0, out vec3 e1) {
    float a = 0.0, b = 0.0, c = 0.0;
    vec3 sa = vec3(0.0);
    vec3 sb = vec3(0.0);
    for (int i = 0; i < 16; i++) {
        float w = ax_kW3[ax_g_idx[i]];
        float iw = 1.0 - w;
        a += iw * iw; b += iw * w; c += w * w;
        sa += iw * ax_g_p[i];
        sb += w * ax_g_p[i];
    }
    e0 = vec3(0.0);
    e1 = vec3(0.0);
    float det = a * c - b * b;
    if (abs(det) < 1e-4) return false;
    e0 = (c * sa - b * sb) / det;
    e1 = (a * sb - b * sa) / det;
    return true;
}

void astcMain() {
    ivec2 bc = ivec2(gl_GlobalInvocationID.xy);
    if (bc.x >= u_imageSizeInBlocks.x || bc.y >= u_imageSizeInBlocks.y) return;
    ivec2 bp = bc * 4;
    bool solid = true;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            vec4 c = dtTex[y * 4 + x];
            int i = y * 4 + x;
            uint hr = ax_toHalf(c.r);
            uint hg = ax_toHalf(c.g);
            uint hb = ax_toHalf(c.b);
            ax_g_h[i * 3 + 0] = hr;
            ax_g_h[i * 3 + 1] = hg;
            ax_g_h[i * 3 + 2] = hb;
            ax_g_p[i] = vec3(ax_halfToLns(hr), ax_halfToLns(hg), ax_halfToLns(hb));
            if (hr != ax_g_h[0] || hg != ax_g_h[1] || hb != ax_g_h[2]) solid = false;
        }
    }

    for (int i = 0; i < 4; i++) ax_g_o[i] = 0u;

    if (solid) {
        // HDR void-extent block (bit 9 = 1): one FP16 RGBA colour for the whole block
        ax_g_o[0] = 0xFFFFFFFCu;
        ax_g_o[1] = 0xFFFFFFFFu;
        ax_g_o[2] = ax_g_h[0] | (ax_g_h[1] << 16);
        ax_g_o[3] = ax_g_h[2] | (0x3C00u << 16);
    } else {
        vec3 mean = vec3(0.0);
        for (int i = 0; i < 16; i++) mean += ax_g_p[i];
        mean /= 16.0;
        mat3 cov = mat3(0.0);
        for (int i = 0; i < 16; i++) {
            vec3 d = ax_g_p[i] - mean;
            cov += mat3(d * d.x, d * d.y, d * d.z);
        }

        // principal axis: power iteration, started from the column with the largest variance
        int bj = 0;
        float bm = cov[0][0];
        for (int j = 1; j < 3; j++) { if (cov[j][j] > bm) { bm = cov[j][j]; bj = j; } }
        vec3 v = cov[bj];
        for (int it = 0; it < 6; it++) {
            float l = length(v);
            if (l < 1e-6) break;
            v = cov * (v / l);
        }
        float lv = length(v);
        v = (lv > 1e-6) ? v / lv : vec3(0.57735027);

        float tmin = 1e9, tmax = -1e9;
        for (int i = 0; i < 16; i++) {
            float t = dot(ax_g_p[i] - mean, v);
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
        vec3 q0 = ax_quantEnd(mean + v * tmin);
        vec3 q1 = ax_quantEnd(mean + v * tmax);

        float bestErr = 1e30;
        vec3 b0 = q0;
        vec3 b1 = q1;
        int bestIdx[16];
        for (int i = 0; i < 16; i++) bestIdx[i] = 0;
        for (int it = 0; it < ASTC_ITERS; it++) {
            float err = ax_assign(ax_dequantEnd(q0), ax_dequantEnd(q1));
            if (err < bestErr) {
                bestErr = err; b0 = q0; b1 = q1;
                for (int i = 0; i < 16; i++) bestIdx[i] = ax_g_idx[i];
            } else break;
            vec3 n0, n1;
            if (!ax_refine(n0, n1)) break;
            q0 = ax_quantEnd(n0);
            q1 = ax_quantEnd(n1);
        }

        ax_setBits(0, 11, 0x53u);            // 4x4 weight grid, 3-bit weights, single plane
        // bits 11..12: partitions - 1 = 0
        ax_setBits(13, 4, 11u);              // CEM 11: HDR RGB direct
        // majcomp = 3 (top bit of v4 and v5): R and G endpoints are 8-bit LNS codes, B is 7-bit
        ax_setBits(17 + 8 * 0, 8, uint(b0.r));
        ax_setBits(17 + 8 * 1, 8, uint(b1.r));
        ax_setBits(17 + 8 * 2, 8, uint(b0.g));
        ax_setBits(17 + 8 * 3, 8, uint(b1.g));
        ax_setBits(17 + 8 * 4, 8, 0x80u | uint(b0.b));
        ax_setBits(17 + 8 * 5, 8, 0x80u | uint(b1.b));
        // weights are stored bit-reversed from the top of the block
        for (int k = 0; k < 16; k++) {
            uint rev = 0u;
            for (int j = 0; j < 3; j++) rev |= ((uint(bestIdx[k]) >> uint(j)) & 1u) << uint(2 - j);
            ax_setBits(128 - (k + 1) * 3, 3, rev);
        }
    }

    int base = ((int(gl_GlobalInvocationID.z) * u_imageSizeInBlocks.y + bc.y) * u_imageSizeInBlocks.x + bc.x) * 4;
    astc[base + 0] = ax_g_o[0];
    astc[base + 1] = ax_g_o[1];
    astc[base + 2] = ax_g_o[2];
    astc[base + 3] = ax_g_o[3];
}
)GLSL";
}
