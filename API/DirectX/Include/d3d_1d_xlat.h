// d3d_1d_xlat.h - fixes around SPIRV-Cross on ES:
//   * Texture1D is faked as 2D, but scalar offsets / gradients are left scalar (no matching overload);
//   * textureSize of a 1D array must give (width, slices), not the 2D (width, height);
//   * textureQueryLevels (resinfo mip count) does not exist on ES: replaced by a uniform set by the core.
#pragma once
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

constexpr int32_t kXlatMipsMagic = 0x5D1A0000;   // placeholder constant = magic | t-slot

struct XlatImageInfo {
    std::set<unsigned> tex1d, tex1dArray, levels;   // D3D t-slots
};

// Collects the 1D image slots and turns every OpImageQueryLevels into a copy of a placeholder constant.
inline void xlatScanImages(std::vector<uint32_t>& spv, XlatImageInfo& info) {
    if (spv.size() < 5) return;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> images;   // type id -> (dim, arrayed)
    std::map<uint32_t, uint32_t> pointers, binding, origin;     // origin: value id -> image variable
    std::map<uint32_t, uint32_t> varType;
    std::vector<size_t> queries;
    size_t firstFunc = 0;
    for (size_t i = 5; i < spv.size();) {
        const uint32_t n = spv[i] >> 16, op = spv[i] & 0xFFFF;
        if (!n || i + n > spv.size()) return;
        const uint32_t* w = &spv[i];
        if (op == 25 && n >= 9) images[w[1]] = { w[3], w[5] };                    // OpTypeImage
        else if (op == 32 && n == 4) pointers[w[1]] = w[3];                       // OpTypePointer
        else if (op == 59 && n >= 4) varType[w[2]] = w[1];                        // OpVariable
        else if (op == 71 && n == 4 && w[2] == 33) binding[w[1]] = w[3];          // OpDecorate Binding
        else if (op == 54 && !firstFunc) firstFunc = i;                           // OpFunction
        else if (op == 61 && n >= 4) origin[w[2]] = w[3];                         // OpLoad
        else if ((op == 83 || op == 100) && n == 4) origin[w[2]] = origin.count(w[3]) ? origin[w[3]] : w[3];
        else if (op == 86 && n == 5) origin[w[2]] = origin.count(w[3]) ? origin[w[3]] : w[3];   // OpSampledImage
        else if (op == 106 && n == 4) queries.push_back(i);                       // OpImageQueryLevels
        i += n;
    }
    for (const auto& v : varType) {
        auto p = pointers.find(v.second);
        if (p == pointers.end()) continue;
        auto img = images.find(p->second);
        if (img == images.end() || img->second.first != 0 /* Dim1D */ || !binding.count(v.first)) continue;
        (img->second.second ? info.tex1dArray : info.tex1d).insert(binding[v.first]);
    }
    std::vector<uint32_t> constants;
    for (size_t i : queries) {
        const uint32_t type = spv[i + 1], image = spv[i + 3];
        const uint32_t var = origin.count(image) ? origin[image] : image;
        if (!binding.count(var) || !firstFunc) continue;
        const uint32_t slot = binding[var], id = spv[3]++;                        // spv[3]: id bound
        const uint32_t c[4] = { (4u << 16) | 43u, type, id, uint32_t(kXlatMipsMagic) | slot };
        constants.insert(constants.end(), c, c + 4);
        spv[i] = (4u << 16) | 83u;                                                // OpCopyObject
        spv[i + 3] = id;
        info.levels.insert(slot);
    }
    if (!constants.empty()) spv.insert(spv.begin() + std::ptrdiff_t(firstFunc), constants.begin(), constants.end());
}

inline void xlatReplaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
}

// Rewrites the calls on one 1D combined sampler.
inline void xlatPatch1dCalls(std::string& essl, const std::string& name, bool array) {
    struct Fn { const char* fn; int first, last; bool grad; };
    static const Fn kFns[] = {
        { "textureOffset", 2, 2, false }, { "textureLodOffset", 3, 3, false }, { "texelFetchOffset", 3, 3, false },
        { "textureGradOffset", 4, 4, false }, { "textureGradOffset", 2, 3, true }, { "textureGrad", 2, 3, true },
        { "textureSize", 0, 0, false },
    };
    for (const Fn& f : kFns) {
        const std::string head = std::string(f.fn) + "(" + name;
        for (size_t p = 0; (p = essl.find(head, p)) != std::string::npos; p += head.size()) {
            const size_t after = p + head.size();
            if (after >= essl.size() || (essl[after] != ',' && essl[after] != ')')) continue;
            std::vector<std::pair<size_t, size_t>> args;                          // [begin, end) of each argument
            size_t begin = p + std::string(f.fn).size() + 1, i = begin, end = std::string::npos;
            for (int depth = 0; i < essl.size(); i++) {
                const char c = essl[i];
                if (c == '(' || c == '[') depth++;
                else if ((c == ')' || c == ']') && depth) depth--;
                else if (c == ')') { args.push_back({ begin, i }); end = i; break; }
                else if (c == ',' && !depth) { args.push_back({ begin, i }); begin = i + 1; }
            }
            if (end == std::string::npos) continue;
            if (std::string(f.fn) == "textureSize") {
                const bool hasX = essl.compare(end + 1, 2, ".x") == 0 &&
                                  (end + 3 >= essl.size() || !std::isalnum(static_cast<unsigned char>(essl[end + 3])));
                if (array) essl.replace(end + 1, hasX ? 2 : 0, ".xz");
                else if (!hasX) essl.insert(end + 1, ".x");
                continue;
            }
            for (int a = f.last; a >= f.first; a--) {                             // back to front: offsets stay valid
                if (a >= int(args.size())) continue;
                size_t b = args[a].first;
                while (b < args[a].second && essl[b] == ' ') b++;
                const std::string v = essl.substr(b, args[a].second - b);
                const std::string ctor = f.grad ? "vec2(" : "ivec2(";
                if (v.compare(0, ctor.size(), ctor) == 0) continue;
                essl.replace(b, v.size(), ctor + v + (f.grad ? ", 0.0)" : ", 0)"));
            }
        }
    }
}

// Replaces the mip-count placeholder of one slot by `uniform` and declares it.
inline void xlatPatchMips(std::string& essl, unsigned slot, const std::string& uniform) {
    const std::string lit = std::to_string(kXlatMipsMagic | int32_t(slot));
    if (essl.find(lit) == std::string::npos) return;
    xlatReplaceAll(essl, lit + "u", "uint(" + uniform + ")");
    xlatReplaceAll(essl, lit, uniform);
    size_t at = 0;                                    // after #version / #extension
    while (at < essl.size() && essl[at] == '#') {
        const size_t nl = essl.find('\n', at);
        if (nl == std::string::npos) return;
        at = nl + 1;
    }
    essl.insert(at, "uniform highp int " + uniform + ";\n");
}
