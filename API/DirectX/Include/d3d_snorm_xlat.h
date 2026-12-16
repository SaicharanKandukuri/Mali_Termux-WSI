#pragma once
// d3d_snorm_xlat.h - sampling of the emulated norm16 textures (R16/RG16/RGBA16 _SNORM and _UNORM) in the translated ESSL.
//
// Storage (d3d_format_map.h, FmtPath::Emulated): GL_R16I/RG16I/RGBA16I (SNORM) or GL_R16UI/RG16UI/RGBA16UI (UNORM).
// Integer textures cannot be filtered and a `sampler2D` on them reads zero, so every combined sampler whose bound SRV
// is such a texture is rewritten after the SPIRV-Cross step:
//     uniform highp sampler2D PS_T3_S0;    ->   uniform highp isampler2D PS_T3_S0;   (usampler2D for UNORM)
//     texture(PS_T3_S0, uv)                ->   PS_T3_S0_s(uv)        manual bilinear, clamp-to-edge, level 0
//     textureLod / textureGrad / textureOffset / textureLodOffset      -> same wrapper family (level 0 only)
//     texelFetch(PS_T3_S0, p, lod)         ->   PS_T3_S0_f(p, lod)    decode only (Load)
// The wrappers return a vec4 exactly like the original call, so the surrounding SPIRV-Cross code is untouched.
// Decode: SNORM = max(v / 32767, -1) (-32768 -> -1), UNORM = v / 65535. Missing channels: (r,0,0,1) / (r,g,0,1).
// The sampler object bound by the core for these textures is the point sampler (the textures are not FF_FILTER).
//
// The program depends on which SRV formats are bound, so the core adds the list to the program cache key.
// Limits (same as snorm_emu.h): clamp-to-edge only, no mip filtering (level 0), 2D textures only,
// textureGather and textureProj are not rewritten (warning, the shader then reads zero).
// The rewrite expects SPIRV-Cross' formatting: `fn(NAME, args)` and `[highp] sampler2D NAME;`.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

struct XlatSnormTex {
    std::string name;          // combined sampler name in the ESSL, e.g. "PS_T3_S0" or "PS_T3_load"
    int   channels = 4;        // 1, 2 or 4
    bool  isSigned = true;     // SNORM (isampler2D) / UNORM (usampler2D)
};

namespace xlat_snorm_detail {

inline bool isIdent(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

// `fn(name,` -> `repl(`; returns the number of rewritten calls
inline int rewriteCalls(std::string& s, const std::string& fn, const std::string& name, const std::string& repl) {
    const std::string pat = fn + "(" + name;
    int n = 0;
    size_t pos = 0;
    while ((pos = s.find(pat, pos)) != std::string::npos) {
        const bool startOk = pos == 0 || !isIdent(s[pos - 1]);
        size_t e = pos + pat.size();
        if (!startOk || (e < s.size() && isIdent(s[e]))) { pos = e; continue; }      // other identifier / longer name
        size_t q = e;
        while (q < s.size() && (s[q] == ' ' || s[q] == '\t')) q++;
        if (q >= s.size() || s[q] != ',') { pos = e; continue; }
        s.replace(pos, q + 1 - pos, repl + "(");
        pos += repl.size() + 1;
        n++;
    }
    return n;
}

inline bool containsCall(const std::string& s, const std::string& fn, const std::string& name) {
    const std::string pat = fn + "(" + name;
    size_t pos = s.find(pat);
    while (pos != std::string::npos) {
        const size_t e = pos + pat.size();
        if ((pos == 0 || !isIdent(s[pos - 1])) && (e >= s.size() || !isIdent(s[e]))) return true;
        pos = s.find(pat, e);
    }
    return false;
}

// `[highp |mediump |lowp ]sampler2D name` -> `highp isampler2D name`; returns the end of the declaration line (npos: not found)
inline size_t rewriteDecl(std::string& s, const std::string& name, bool isSigned) {
    const std::string tok = "sampler2D " + name;
    size_t pos = 0;
    while ((pos = s.find(tok, pos)) != std::string::npos) {
        const size_t e = pos + tok.size();
        const bool startOk = pos == 0 || !isIdent(s[pos - 1]);
        if (!startOk || (e < s.size() && isIdent(s[e]))) { pos = e; continue; }
        size_t b = pos;
        static const char* quals[3] = { "highp ", "mediump ", "lowp " };
        for (const char* qn : quals) {
            const std::string q(qn);
            if (b >= q.size() && s.compare(b - q.size(), q.size(), q) == 0) { b -= q.size(); break; }
        }
        const std::string repl = std::string("highp ") + (isSigned ? "isampler2D " : "usampler2D ") + name;
        s.replace(b, e - b, repl);
        size_t end = s.find('\n', b);
        return end == std::string::npos ? s.size() : end + 1;
    }
    return std::string::npos;
}

inline const char* helperBlock() {
    return
"// ---- norm16 emulation (d3d_snorm_xlat.h)\n"
"highp vec4 d3d_snDecS(highp ivec4 v) { return max(vec4(v) / 32767.0, vec4(-1.0)); }\n"
"highp vec4 d3d_snDecU(highp uvec4 v) { return vec4(v) / 65535.0; }\n"
"highp vec4 d3d_snLinS(highp isampler2D t, highp vec2 uv, int ch) {\n"
"    highp vec2 sz = vec2(textureSize(t, 0));\n"
"    highp vec2 cuv = clamp(uv, vec2(0.5) / sz, vec2(1.0) - vec2(0.5) / sz);\n"
"    highp vec2 px = cuv * sz - vec2(0.5);\n"
"    highp vec2 f = fract(px);\n"
"    ivec2 i0 = ivec2(floor(px));\n"
"    ivec2 i1 = min(i0 + ivec2(1), ivec2(sz) - ivec2(1));\n"
"    highp vec4 t00 = d3d_snDecS(texelFetch(t, i0, 0));\n"
"    highp vec4 t10 = d3d_snDecS(texelFetch(t, ivec2(i1.x, i0.y), 0));\n"
"    highp vec4 t01 = d3d_snDecS(texelFetch(t, ivec2(i0.x, i1.y), 0));\n"
"    highp vec4 t11 = d3d_snDecS(texelFetch(t, i1, 0));\n"
"    highp vec4 r = mix(mix(t00, t10, f.x), mix(t01, t11, f.x), f.y);\n"
"    if (ch < 4) r.a = 1.0;\n"
"    return r;\n"
"}\n"
"highp vec4 d3d_snLinU(highp usampler2D t, highp vec2 uv, int ch) {\n"
"    highp vec2 sz = vec2(textureSize(t, 0));\n"
"    highp vec2 cuv = clamp(uv, vec2(0.5) / sz, vec2(1.0) - vec2(0.5) / sz);\n"
"    highp vec2 px = cuv * sz - vec2(0.5);\n"
"    highp vec2 f = fract(px);\n"
"    ivec2 i0 = ivec2(floor(px));\n"
"    ivec2 i1 = min(i0 + ivec2(1), ivec2(sz) - ivec2(1));\n"
"    highp vec4 t00 = d3d_snDecU(texelFetch(t, i0, 0));\n"
"    highp vec4 t10 = d3d_snDecU(texelFetch(t, ivec2(i1.x, i0.y), 0));\n"
"    highp vec4 t01 = d3d_snDecU(texelFetch(t, ivec2(i0.x, i1.y), 0));\n"
"    highp vec4 t11 = d3d_snDecU(texelFetch(t, i1, 0));\n"
"    highp vec4 r = mix(mix(t00, t10, f.x), mix(t01, t11, f.x), f.y);\n"
"    if (ch < 4) r.a = 1.0;\n"
"    return r;\n"
"}\n";
}

inline std::string wrapperBlock(const XlatSnormTex& t) {
    const std::string n = t.name;
    const std::string ch = std::to_string(t.channels);
    const char* lin = t.isSigned ? "d3d_snLinS" : "d3d_snLinU";
    const char* dec = t.isSigned ? "d3d_snDecS" : "d3d_snDecU";
    std::string s;
    s += "highp vec4 " + n + "_s(highp vec2 uv) { return " + lin + "(" + n + ", uv, " + ch + "); }\n";
    s += "highp vec4 " + n + "_s(highp vec2 uv, highp float bias) { return " + n + "_s(uv); }\n";                    // texture(s, uv, bias)
    s += "highp vec4 " + n + "_l(highp vec2 uv, highp float lod) { return " + n + "_s(uv); }\n";                     // textureLod: level 0
    s += "highp vec4 " + n + "_g(highp vec2 uv, highp vec2 dx, highp vec2 dy) { return " + n + "_s(uv); }\n";        // textureGrad
    s += "highp vec4 " + n + "_so(highp vec2 uv, ivec2 off) { return " + n + "_s(uv + vec2(off) / vec2(textureSize(" + n + ", 0))); }\n";
    s += "highp vec4 " + n + "_lo(highp vec2 uv, highp float lod, ivec2 off) { return " + n + "_so(uv, off); }\n";   // textureLodOffset
    s += "highp vec4 " + n + "_f(ivec2 p, int lod) { highp vec4 r = " + dec + "(texelFetch(" + n + ", p, lod));";
    if (t.channels < 4) s += " r.a = 1.0;";
    s += " return r; }\n";
    s += "highp vec4 " + n + "_fo(ivec2 p, int lod, ivec2 off) { return " + n + "_f(p + off, lod); }\n";
    return s;
}

} // namespace xlat_snorm_detail

// Rewrites `essl` for the given combined samplers. Returns false (essl untouched for that sampler) when a declaration is
// not found; `warnings` receives a line per problem.
inline bool xlatPatchSnormSamplers(std::string& essl, const std::vector<XlatSnormTex>& texs, std::vector<std::string>& warnings) {
    using namespace xlat_snorm_detail;
    bool any = false, ok = true;
    for (const XlatSnormTex& t : texs) {
        // calls first (the wrappers added below contain texelFetch/textureSize on the same name)
        rewriteCalls(essl, "texture", t.name, t.name + "_s");
        rewriteCalls(essl, "textureLod", t.name, t.name + "_l");
        rewriteCalls(essl, "textureGrad", t.name, t.name + "_g");
        rewriteCalls(essl, "textureOffset", t.name, t.name + "_so");
        rewriteCalls(essl, "textureLodOffset", t.name, t.name + "_lo");
        rewriteCalls(essl, "texelFetch", t.name, t.name + "_f");
        rewriteCalls(essl, "texelFetchOffset", t.name, t.name + "_fo");
        if (containsCall(essl, "textureGather", t.name) || containsCall(essl, "textureProj", t.name) ||
            containsCall(essl, "textureGatherOffset", t.name))
            warnings.push_back("norm16 emulation: textureGather/textureProj on " + t.name + " is not supported (reads zero)");
        const size_t after = rewriteDecl(essl, t.name, t.isSigned);
        if (after == std::string::npos) {
            warnings.push_back("norm16 emulation: sampler declaration of " + t.name + " not found in the ESSL");
            ok = false;
            continue;
        }
        essl.insert(after, wrapperBlock(t));
        any = true;
    }
    if (any) {
        // the helpers go before the first rewritten declaration (its line start)
        size_t first = std::string::npos;
        for (const char* kw : { "isampler2D ", "usampler2D " }) {
            const size_t p = essl.find(kw);
            if (p != std::string::npos) first = std::min(first, p);
        }
        size_t line = first == std::string::npos ? std::string::npos : essl.rfind('\n', first);
        essl.insert(line == std::string::npos ? 0 : line + 1, helperBlock());
    }
    return ok;
}
