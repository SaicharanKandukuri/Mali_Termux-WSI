// d3d_clip_emul.h - SV_ClipDistance (D3D10) on GLES without GL_EXT_clip_cull_distance.
//
// Idea (D3D10 specifics make this much simpler than the GL path in gl_clipdist.c):
//   * D3D10 has no "enable" state for clip distances: if the last pre-raster stage writes SV_ClipDistance, it is
//     always active -> no state tracking, no cache-key change (the count is a property of the VS, or of the GS).
//   * Max 8 distances (2 registers). SM4 has no SV_CullDistance (that is SM5), so it is only stripped.
//   * The translation pipeline already post-processes SPIRV-Cross ESSL per VS[/GS]/PS pair, so the clone-shader
//     trick is not needed.
//
// Emitted ESSL (SPIRV-Cross, ES, no extension) is rewritten like this:
//   last pre-raster stage : gl_ClipDistance -> plain global `d3d_cdist[N]` (initialised to 1.0), copied at the end of
//                           main() (VS) / before every EmitVertex() (GS) into packed varyings d3d_cdv0/d3d_cdv1
//                           (float / vec2 / vec3 / vec4 -> only N interpolated components, not N vec4 slots)
//   pixel shader          : matching `in` varyings + a test at the very top of main():
//                               if (any(lessThan(d3d_cdv0, vec4(0.0)))) discard;
//                           (first thing in main(), so killed pixels do not pay for texture fetches / ALU)
//   VS when a GS follows  : clip outputs are dropped (the GS decides what reaches the rasterizer)
//
// Linear clip distances interpolated perspective-correctly and tested per pixel give the same pixels as geometric
// clipping (single-sample). MSAA: the pixel is kept/killed as a whole (see notes in the answer).
#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

enum class XlatClipMode { Drop, VsExport, GsExport };

constexpr unsigned kMaxClipDistances = 8;

namespace clipemu {

inline bool isIdent(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Whole-word replace.
inline void replaceIdent(std::string& s, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        const size_t end = pos + from.size();
        const bool l = pos == 0 || !isIdent(s[pos - 1]);
        const bool r = end >= s.size() || !isIdent(s[end]);
        if (l && r) { s.replace(pos, from.size(), to); pos += to.size(); }
        else pos = end;
    }
}

inline bool parseUInt(const std::string& s, size_t& p, unsigned& v) {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) p++;
    const size_t d = p;
    v = 0;
    while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) { v = v * 10 + unsigned(s[p] - '0'); p++; }
    return p > d;
}

// Removes declarations of the builtin array (`out float gl_ClipDistance[2];`, also as a gl_PerVertex member), renames
// every use to `to`, and returns the array size (declared size, or highest constant index + 1). `found` tells whether
// the builtin appears at all (size can still be 0 for purely dynamic indexing).
inline unsigned takeArray(std::string& s, const std::string& from, const std::string& to, bool& found) {
    found = false;
    if (s.find(from) == std::string::npos) return 0;
    found = true;
    unsigned size = 0;

    std::string out;
    out.reserve(s.size());
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t nl = s.find('\n', pos);
        const size_t end = nl == std::string::npos ? s.size() : nl + 1;
        const std::string line = s.substr(pos, end - pos);
        bool decl = false;
        const size_t p = line.find(from);
        const size_t f = line.find("float");
        if (p != std::string::npos && f != std::string::npos && f < p &&
            line.find('=') == std::string::npos && line.find('(') == std::string::npos &&
            line.find(';') != std::string::npos) {
            size_t q = line.find('[', p);
            unsigned v = 0;
            if (q != std::string::npos) {
                q++;
                if (parseUInt(line, q, v) && v) { size = std::max(size, v); decl = true; }
            }
        }
        if (!decl) out += line;
        pos = end;
    }

    // constant indices: x[3] / x[3u]
    pos = 0;
    while ((pos = out.find(from, pos)) != std::string::npos) {
        size_t p = pos + from.size();
        if (p < out.size() && out[p] == '[') {
            p++;
            unsigned v = 0;
            if (parseUInt(out, p, v)) size = std::max(size, v + 1);
        }
        pos += from.size();
    }
    replaceIdent(out, from, to);
    s.swap(out);
    return size;
}

inline void dropExtension(std::string& s) {
    size_t p;
    while ((p = s.find("GL_EXT_clip_cull_distance")) != std::string::npos) {
        size_t b = s.rfind('\n', p);
        b = (b == std::string::npos) ? 0 : b + 1;
        size_t e = s.find('\n', p);
        e = (e == std::string::npos) ? s.size() : e + 1;
        s.erase(b, e - b);
    }
}

// Inserts declarations after #version / #extension / precision lines (an #extension after real tokens is an error).
inline void insertAfterHeader(std::string& s, const std::string& text) {
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t nl = s.find('\n', pos);
        const size_t end = nl == std::string::npos ? s.size() : nl + 1;
        size_t b = pos;
        while (b < end && (s[b] == ' ' || s[b] == '\t')) b++;
        const bool skip = b >= end || s[b] == '\n' || s[b] == '\r' || s[b] == '#' ||
                          s.compare(b, 9, "precision") == 0 || s.compare(b, 2, "//") == 0;
        if (!skip) break;
        pos = end;
    }
    s.insert(pos, text);
}

inline std::string vecType(unsigned w) { return w == 1 ? "float" : "vec" + std::to_string(w); }
inline unsigned slotWidth(unsigned n, unsigned k) { return std::min(4u, n - k * 4); }

inline std::string varyingDecls(unsigned n, unsigned loc, const char* dir) {
    std::string s;
    for (unsigned k = 0; k * 4 < n; k++)
        s += "layout(location = " + std::to_string(loc + k) + ") " + dir + " highp " + vecType(slotWidth(n, k)) +
             " d3d_cdv" + std::to_string(k) + ";\n";
    return s;
}

inline std::string storeStmts(unsigned n) {
    std::string s;
    for (unsigned k = 0; k * 4 < n; k++) {
        const unsigned w = slotWidth(n, k);
        s += "d3d_cdv" + std::to_string(k) + " = ";
        if (w == 1) s += "d3d_cdist[" + std::to_string(k * 4) + "]";
        else {
            s += vecType(w) + "(";
            for (unsigned c = 0; c < w; c++) s += (c ? ", d3d_cdist[" : "d3d_cdist[") + std::to_string(k * 4 + c) + "]";
            s += ")";
        }
        s += "; ";
    }
    return s;
}

inline std::string globalDecl(unsigned n) {
    std::string s = "float d3d_cdist[" + std::to_string(n) + "] = float[" + std::to_string(n) + "](";
    for (unsigned i = 0; i < n; i++) s += i ? ", 1.0" : "1.0";
    return s + ");\n";
}

} // namespace clipemu

// Rewrites the clip/cull builtins of one emitted stage. Returns N (number of clip distances exported to the pixel
// shader) for VsExport / GsExport, 0 otherwise. `sigCount` = clip components from the output signature (fallback when
// the ESSL only indexes dynamically). `loc` = first free varying location shared with the PS.
inline unsigned xlatLowerClipDistance(std::string& essl, unsigned sigCount, unsigned loc, XlatClipMode mode,
                                      std::vector<std::string>& warnings) {
    using namespace clipemu;
    bool hasCull = false, hasClip = false;
    unsigned culln = 0, n = 0;

    if (mode == XlatClipMode::GsExport && essl.find("].gl_ClipDistance") != std::string::npos)
        warnings.push_back("geometry shader reads VS SV_ClipDistance: not emulated (shader will not compile)");

    culln = takeArray(essl, "gl_CullDistance", "d3d_culldist", hasCull);
    n = takeArray(essl, "gl_ClipDistance", "d3d_cdist", hasClip);
    if (!hasClip && !hasCull) return 0;
    dropExtension(essl);

    std::string hdr;
    if (hasCull) {
        warnings.push_back("SV_CullDistance is ignored (SM5 only)");
        hdr += "float d3d_culldist[" + std::to_string(culln ? culln : kMaxClipDistances) + "];\n";
    }
    if (!hasClip) { insertAfterHeader(essl, hdr); return 0; }

    if (!n) n = sigCount;
    if (!n) n = 1;
    if (n > kMaxClipDistances) n = kMaxClipDistances;
    hdr += globalDecl(n);

    if (mode == XlatClipMode::VsExport) {
        const size_t m = essl.find("void main()");
        if (m == std::string::npos) { warnings.push_back("clip distance: void main() not found in VS ESSL"); return 0; }
        essl.replace(m, 11, "void d3d_main()");
        essl += "\nvoid main()\n{\n    d3d_main();\n    " + storeStmts(n) + "\n}\n";
        hdr += varyingDecls(n, loc, "out");
    } else if (mode == XlatClipMode::GsExport) {
        const std::string needle = "EmitVertex();";
        const std::string store = storeStmts(n);
        size_t pos = 0;
        unsigned cnt = 0;
        while ((pos = essl.find(needle, pos)) != std::string::npos) {
            const std::string r = "{ " + store + needle + " }";
            essl.replace(pos, needle.size(), r);
            pos += r.size();
            cnt++;
        }
        if (!cnt) { warnings.push_back("clip distance: GS ESSL has no EmitVertex()"); return 0; }
        hdr += varyingDecls(n, loc, "out");
    }
    insertAfterHeader(essl, hdr);
    if (mode == XlatClipMode::Drop) return 0;
    return n;
}

// Pixel shader side: matching inputs + discard as the first statement of main().
inline bool xlatPatchClipPs(std::string& essl, unsigned n, unsigned loc) {
    using namespace clipemu;
    const size_t m = essl.find("void main()");
    const size_t b = m == std::string::npos ? std::string::npos : essl.find('{', m);
    if (b == std::string::npos) return false;
    std::string test;
    for (unsigned k = 0; k * 4 < n; k++) {
        const unsigned w = slotWidth(n, k);
        const std::string v = "d3d_cdv" + std::to_string(k);
        if (!test.empty()) test += " || ";
        test += w == 1 ? v + " < 0.0" : "any(lessThan(" + v + ", " + vecType(w) + "(0.0)))";
    }
    essl.insert(b + 1, "\n    if (" + test + ") discard;\n");
    insertAfterHeader(essl, varyingDecls(n, loc, "in"));
    return true;
}
