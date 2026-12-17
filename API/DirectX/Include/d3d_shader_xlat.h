// d3d_shader_xlat.h - DXBC (SM4) -> ESSL translation with D3D-friendly binding policy.
//
//   DXBC --vkd3d-shader(interface_info: explicit bindings)--> SPIR-V   (once per shader, cached by the core)
//   SPIR-V(VS) [+ SPIR-V(GS)] + SPIR-V(PS) --SPIRV-Cross--> ESSL        (once per VS[/GS]/PS combination)
//   A geometry shader needs ESSL 3.20 (all stages of such a program are emitted as 320). Because the GS is then the
//   last stage before rasterization, the D3D->GL clip-space fixups (Y flip, z remap) move from the VS to the GS:
//   they are inserted textually before every EmitVertex().
//
// Binding policy (all decided here, so the core never calls glUniformBlockBinding / glUniform1i):
//   constant buffers : GL UBO binding = kUboBase[stage] + b-slot     (b0..b13 per stage)
//   block names      : "VS_CB<slot>", "GS_CB<slot>", "PS_CB<slot>"    (unique, stable)
//   textures         : every (Texture t<i>, Sampler s<j>) pair becomes ONE sampler2D at
//                      texture unit kUnitBase[stage] + k; the XlatCombo list tells the core what to bind there
//                      (samplerSlot == kNoSampler when the texture is only Load()ed / has no sampler)
//   varyings         : VS output location = its register; PS input locations are remapped by SEMANTIC
//                      (name + index + component mask), because D3D links stages by semantic, not register
//   vertex inputs    : location = VS input register; the core finds it from XlatShader::in (semantic -> reg)
//   pixel outputs    : location = SV_Target index
//   SV_ClipDistance  : no GL_EXT_clip_cull_distance needed: exported as packed varyings after the last user varying and
//                      tested with `discard` at the top of the PS (see d3d_clip_emul.h)
//
// Needs shader_xlat.h (vkd3d helpers) and the same libraries (-lvkd3d-shader -lspirv-cross-c-shared).
#pragma once

#include "shader_xlat.h"
#include "d3d_1d_xlat.h"       // Texture1D call fixes, resinfo mip count
#include "d3d_clip_emul.h"
#include "d3d_snorm_xlat.h"     // norm16 emulated SRVs: isampler2D / usampler2D + manual filtering

#include <algorithm>
#include <cctype>
#include <climits>
#include <map>
#include <string>
#include <vector>

enum class XlatStage { Vertex = 0, Geometry = 1, Pixel = 2 };

constexpr unsigned kUboBase[3]  = { 0, 14, 28 };   // D3D10: 14 constant buffers per stage
constexpr unsigned kUnitBase[3] = { 0, 8, 16 };    // texture units: VS 0..7, GS 8..15, PS 16..31
constexpr unsigned kUnitCount[3] = { 8, 8, 16 };
constexpr unsigned kNoSampler = UINT_MAX;

struct XlatSig {
    std::string name;       // semantic name as written in the shader
    unsigned index = 0;     // semantic index
    unsigned reg = 0;       // register index
    unsigned mask = 0;      // component mask within the register
    unsigned usedMask = 0;
    int sysval = 0;         // != 0 : system value (SV_Position, ...), not a user varying
};

struct XlatCombo {
    unsigned texSlot = 0;                // D3D t<N>
    unsigned samplerSlot = kNoSampler;   // D3D s<N> or kNoSampler
    unsigned unit = 0;                   // GL texture unit (bind the SRV's texture and the sampler object here)
    std::string mipsUniform;             // != "": uniform that receives the SRV's mip count (resinfo)
    mutable int mipsLoc = -2;            // cached location (-2 = not looked up yet)
};

struct XlatShader {                      // result of the per-shader step (cache this)
    XlatStage stage = XlatStage::Vertex;
    std::vector<uint32_t> spirv;
    std::vector<XlatSig> in, out;
    unsigned clipCount = 0;              // SV_ClipDistance components in the output signature (0..8)
};

// Dual-source blending emulation (GL_ARM_shader_framebuffer_fetch): when RT0 blends with SRC1_* factors, the
// pixel shader is patched to read the framebuffer and do the blend itself. Values are D3D10_BLEND / D3D10_BLEND_OP.
struct XlatBlendEmu {
    bool enable = false;
    uint32_t src = 2, dst = 1, op = 1, srcAlpha = 2, dstAlpha = 1, opAlpha = 1;
};

// Emulated norm16 textures bound to the stages (FmtPath::Emulated: R16/RG16/RGBA16 _SNORM / _UNORM stored as integers).
// The ESSL of every combined sampler whose D3D texture slot is listed here is rewritten (d3d_snorm_xlat.h).
struct XlatSnormSlot { unsigned texSlot = 0; int channels = 4; bool isSigned = true; };
struct XlatSnormEmu {
    std::vector<XlatSnormSlot> stage[3];   // [0] VS, [1] GS, [2] PS
    bool any() const { return !stage[0].empty() || !stage[1].empty() || !stage[2].empty(); }
};

struct XlatProgramSource {               // result of the per-pair step
    std::string vsEssl, gsEssl, psEssl;      // gsEssl is empty without a geometry shader
    std::vector<XlatCombo> vsCombos, gsCombos, psCombos;
    bool hasGs = false;
    std::vector<std::string> warnings;
    bool usesBlendFactor = false;        // PS has `uniform vec4 d3d_blend_factor` (set it every draw)
    unsigned clipDistances = 0;          // SV_ClipDistance count emulated with varyings + discard (0 = none)
};

inline std::string xlatUpper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// D3D_NAME_CLIP_DISTANCE == 2; the name check covers compilers that leave the sysvalue at 0.
inline bool xlatIsClipSig(const XlatSig& e) { return e.sysval == 2 || xlatUpper(e.name) == "SV_CLIPDISTANCE"; }

// ----------------------------------------------------------------------------
// per-shader step: signatures + DXBC -> SPIR-V with explicit bindings
// ----------------------------------------------------------------------------
inline void xlatCopySig(const vkd3d_shader_signature& s, std::vector<XlatSig>& out) {
    for (unsigned i = 0; i < s.element_count; i++) {
        const vkd3d_shader_signature_element& e = s.elements[i];
        XlatSig x;
        x.name = e.semantic_name ? e.semantic_name : "";
        x.index = e.semantic_index;
        x.reg = e.register_index;
        x.mask = e.mask;
        x.usedMask = e.used_mask;
        x.sysval = int(e.sysval_semantic);
        out.push_back(x);
    }
}

inline bool xlatScanSignatures(const std::vector<uint8_t>& dxbc, XlatShader& sh) {
    vkd3d_shader_scan_signature_info si = {};
    si.type = VKD3D_SHADER_STRUCTURE_TYPE_SCAN_SIGNATURE_INFO;

    vkd3d_shader_compile_info ci = {};
    ci.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    ci.next = &si;
    ci.source.code = dxbc.data();
    ci.source.size = dxbc.size();
    ci.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
    ci.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    ci.log_level = VKD3D_SHADER_LOG_INFO;

    char* msgs = nullptr;
    int rc = vkd3d_shader_scan(&ci, &msgs);
    if (msgs && *msgs) std::fprintf(stderr, "[vkd3d scan]\n%s\n", msgs);
    if (msgs) vkd3d_shader_free_messages(msgs);
    if (rc < 0) { std::fprintf(stderr, "[vkd3d scan] failed rc=%d\n", rc); return false; }

    xlatCopySig(si.input, sh.in);       // copy before free: names point into vkd3d memory
    xlatCopySig(si.output, sh.out);
    vkd3d_shader_free_scan_signature_info(&si);
    sh.clipCount = 0;
    for (const XlatSig& e : sh.out)
        if (xlatIsClipSig(e)) sh.clipCount += unsigned(__builtin_popcount(e.mask));
    if (sh.clipCount > kMaxClipDistances) sh.clipCount = kMaxClipDistances;
    return true;
}

// One entry per D3D10 register: CBV b0..13, SRV t0..127, sampler s0..15 -> explicit GL-side numbers.
inline std::vector<vkd3d_shader_resource_binding> xlatMakeBindings(XlatStage st) {
    std::vector<vkd3d_shader_resource_binding> v;
    const unsigned flags = VKD3D_SHADER_BINDING_FLAG_BUFFER | VKD3D_SHADER_BINDING_FLAG_IMAGE; // superset: matches any kind
    auto add = [&](vkd3d_shader_descriptor_type t, unsigned reg, unsigned binding) {
        vkd3d_shader_resource_binding rb = {};
        rb.type = t;
        rb.register_space = 0;
        rb.register_index = reg;
        rb.shader_visibility = VKD3D_SHADER_VISIBILITY_ALL;
        rb.flags = flags;
        rb.binding.set = 0;
        rb.binding.binding = binding;
        rb.binding.count = 1;
        v.push_back(rb);
    };
    for (unsigned i = 0; i < 14; i++)  add(VKD3D_SHADER_DESCRIPTOR_TYPE_CBV, i, kUboBase[int(st)] + i);
    for (unsigned i = 0; i < 128; i++) add(VKD3D_SHADER_DESCRIPTOR_TYPE_SRV, i, i);       // binding == t slot
    for (unsigned i = 0; i < 16; i++)  add(VKD3D_SHADER_DESCRIPTOR_TYPE_SAMPLER, i, i);   // binding == s slot
    return v;
}

inline bool xlatCreateShader(const std::vector<uint8_t>& dxbc, XlatStage stage, XlatShader& sh) {
    sh = XlatShader();
    sh.stage = stage;
    if (!xlatScanSignatures(dxbc, sh)) return false;

    std::vector<vkd3d_shader_resource_binding> bindings = xlatMakeBindings(stage);
    vkd3d_shader_interface_info ii = {};
    ii.type = VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO;
    ii.bindings = bindings.data();
    ii.binding_count = static_cast<unsigned>(bindings.size());

    vkd3d_shader_spirv_target_info si = {};
    si.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO;
    si.next = &ii;
    si.environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_OPENGL_4_5;

    vkd3d_shader_compile_info ci = {};
    ci.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    ci.next = &si;
    ci.source.code = dxbc.data();
    ci.source.size = dxbc.size();
    ci.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
    ci.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    ci.log_level = VKD3D_SHADER_LOG_INFO;
    ci.source_name = "shader.dxbc";

    std::vector<uint8_t> bytes;
    if (!xlatRunVkd3d("dxbc->spirv", ci, bytes)) return false;
    sh.spirv.resize(bytes.size() / 4);
    std::memcpy(sh.spirv.data(), bytes.data(), sh.spirv.size() * 4);
    return true;
}

inline int xlatFindInputReg(const XlatShader& sh, const char* semantic, unsigned index) {
    const std::string want = xlatUpper(semantic);
    for (const XlatSig& e : sh.in)
        if (e.index == index && xlatUpper(e.name) == want) return int(e.reg);
    return -1;
}

// ----------------------------------------------------------------------------
// per-pair step
// ----------------------------------------------------------------------------
// remap[psRegister] = GL location. Every user varying of the PS gets an entry.
inline void xlatMatchVaryings(const XlatShader& vs, const XlatShader& ps,
                              std::map<unsigned, unsigned>& remap, std::vector<std::string>& warnings) {
    unsigned nextFree = 0;
    for (const XlatSig& v : vs.out)
        if (v.sysval == 0 && v.reg + 1 > nextFree) nextFree = v.reg + 1;

    std::vector<unsigned> psRegs;
    for (const XlatSig& e : ps.in)
        if (e.sysval == 0 && std::find(psRegs.begin(), psRegs.end(), e.reg) == psRegs.end()) psRegs.push_back(e.reg);

    for (unsigned pr : psRegs) {
        std::vector<const XlatSig*> els;
        for (const XlatSig& e : ps.in) if (e.sysval == 0 && e.reg == pr) els.push_back(&e);

        bool found = false;
        unsigned target = 0;
        for (const XlatSig& cand : vs.out) {
            if (cand.sysval != 0) continue;
            bool all = true;
            for (const XlatSig* e : els) {
                bool has = false;
                for (const XlatSig& v : vs.out)
                    if (v.sysval == 0 && v.reg == cand.reg && v.index == e->index &&
                        xlatUpper(v.name) == xlatUpper(e->name) && (e->mask & ~v.mask) == 0) { has = true; break; }
                if (!has) { all = false; break; }
            }
            if (all) { found = true; target = cand.reg; break; }
        }
        if (found) {
            remap[pr] = target;
        } else {
            remap[pr] = nextFree++;
            warnings.push_back("PS input register v" + std::to_string(pr) + " (" + els[0]->name +
                               std::to_string(els[0]->index) +
                               ") has no matching VS output register: unwritten input, or components packed "
                               "differently (needs component repacking)");
        }
    }
}

// First varying location that neither the last pre-raster stage nor the (remapped) PS inputs use: the clip distances
// go there, so they never collide with a user varying.
inline unsigned xlatClipLocation(const XlatShader& last, const std::map<unsigned, unsigned>& remapPs) {
    unsigned loc = 0;
    for (const XlatSig& v : last.out)
        if (v.sysval == 0 && !xlatIsClipSig(v)) loc = std::max(loc, v.reg + 1);
    for (const auto& kv : remapPs) loc = std::max(loc, kv.second + 1);
    return loc;
}

inline bool xlatEmit(const XlatShader& sh, const XlatOptions& xo, const std::map<unsigned, unsigned>& inRemap,
                     std::string& essl, std::vector<XlatCombo>& combos) {
    static const char* kTag[3] = { "VS", "GS", "PS" };
    const int s = int(sh.stage);

    spvc_context ctx = nullptr;
    if (spvc_context_create(&ctx) != SPVC_SUCCESS) return false;
    spvc_context_set_error_callback(ctx, xlatSpvcError, nullptr);

    spvc_parsed_ir ir = nullptr;
    spvc_compiler comp = nullptr;
    spvc_compiler_options opts = nullptr;
    const char* out = nullptr;
    std::vector<uint32_t> spirv = sh.spirv;
    XlatImageInfo images;
    xlatScanImages(spirv, images);
    bool ok =
        spvc_context_parse_spirv(ctx, reinterpret_cast<const SpvId*>(spirv.data()), spirv.size(), &ir) == SPVC_SUCCESS &&
        spvc_context_create_compiler(ctx, SPVC_BACKEND_GLSL, ir, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &comp) == SPVC_SUCCESS &&
        spvc_compiler_create_compiler_options(comp, &opts) == SPVC_SUCCESS;
    if (ok) {
        spvc_compiler_options_set_uint(opts, SPVC_COMPILER_OPTION_GLSL_VERSION, xo.esVersion);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_GLSL_ES, SPVC_TRUE);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_GLSL_ES_DEFAULT_FLOAT_PRECISION_HIGHP, SPVC_TRUE);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_FIXUP_DEPTH_CONVENTION, xo.fixupDepth ? SPVC_TRUE : SPVC_FALSE);
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_FLIP_VERTEX_Y, xo.flipY ? SPVC_TRUE : SPVC_FALSE);
        ok = spvc_compiler_install_compiler_options(comp, opts) == SPVC_SUCCESS;
    }

    if (ok) {
        spvc_resources res = nullptr;
        ok = spvc_compiler_create_shader_resources(comp, &res) == SPVC_SUCCESS;
        const spvc_reflected_resource* list = nullptr;
        size_t n = 0;

        // 1) PS inputs: location by semantic
        if (ok && !inRemap.empty() &&
            spvc_resources_get_resource_list_for_type(res, SPVC_RESOURCE_TYPE_STAGE_INPUT, &list, &n) == SPVC_SUCCESS) {
            for (size_t i = 0; i < n; i++) {
                unsigned loc = spvc_compiler_get_decoration(comp, list[i].id, SpvDecorationLocation);
                auto it = inRemap.find(loc);
                if (it != inRemap.end())
                    spvc_compiler_set_decoration(comp, list[i].id, SpvDecorationLocation, it->second);
            }
        }

        // 2) constant buffers: stable unique block names (binding was fixed by vkd3d via interface_info)
        list = nullptr; n = 0;
        if (ok && spvc_resources_get_resource_list_for_type(res, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER, &list, &n) == SPVC_SUCCESS) {
            for (size_t i = 0; i < n; i++) {
                unsigned binding = spvc_compiler_get_decoration(comp, list[i].id, SpvDecorationBinding);
                unsigned slot = binding - kUboBase[s];
                std::string typeName = std::string(kTag[s]) + "_CB" + std::to_string(slot);
                std::string instName = "inst_" + typeName;
                spvc_compiler_set_name(comp, list[i].base_type_id, typeName.c_str());
                spvc_compiler_set_name(comp, list[i].id, instName.c_str());
            }
        }

        // 3) texture + sampler -> combined sampler2D; images without sampler (Load) use a dummy sampler
        spvc_variable_id dummy = 0;
        if (ok) ok = spvc_compiler_build_dummy_sampler_for_combined_images(comp, &dummy) == SPVC_SUCCESS;
        if (ok) ok = spvc_compiler_build_combined_image_samplers(comp) == SPVC_SUCCESS;
        if (ok) {
            const spvc_combined_image_sampler* arr = nullptr;
            size_t cnt = 0;
            spvc_compiler_get_combined_image_samplers(comp, &arr, &cnt);
            if (cnt > kUnitCount[s]) {
                std::fprintf(stderr, "[xlat] %s uses %zu texture/sampler pairs, limit %u\n", kTag[s], cnt, kUnitCount[s]);
                ok = false;
            }
            for (size_t k = 0; ok && k < cnt; k++) {
                XlatCombo c;
                c.texSlot = spvc_compiler_get_decoration(comp, arr[k].image_id, SpvDecorationBinding);
                c.samplerSlot = (arr[k].sampler_id == dummy) ? kNoSampler
                                : spvc_compiler_get_decoration(comp, arr[k].sampler_id, SpvDecorationBinding);
                c.unit = kUnitBase[s] + static_cast<unsigned>(k);
                spvc_compiler_set_decoration(comp, arr[k].combined_id, SpvDecorationBinding, c.unit);
                std::string nm = std::string(kTag[s]) + "_T" + std::to_string(c.texSlot) +
                                 (c.samplerSlot == kNoSampler ? "_load" : "_S" + std::to_string(c.samplerSlot));
                spvc_compiler_set_name(comp, arr[k].combined_id, nm.c_str());
                if (images.levels.count(c.texSlot)) c.mipsUniform = std::string("d3d_mips_") + kTag[s] + "_T" + std::to_string(c.texSlot);
                combos.push_back(c);
            }
        }
        if (ok) ok = spvc_compiler_compile(comp, &out) == SPVC_SUCCESS;
    }
    if (ok && out) essl = out;
    spvc_context_destroy(ctx);
    if (ok && out) {
        for (const XlatCombo& c : combos) {
            const bool array = images.tex1dArray.count(c.texSlot) != 0;
            if (array || images.tex1d.count(c.texSlot))
                xlatPatch1dCalls(essl, std::string(kTag[s]) + "_T" + std::to_string(c.texSlot) +
                                 (c.samplerSlot == kNoSampler ? "_load" : "_S" + std::to_string(c.samplerSlot)), array);
        }
        for (unsigned slot : images.levels)
            xlatPatchMips(essl, slot, std::string("d3d_mips_") + kTag[s] + "_T" + std::to_string(slot));
    }
    return ok && out;
}

// GLSL expressions for a D3D10_BLEND factor. Names inside the patch: s0 = SV_Target0, s1 = SV_Target1,
// d = framebuffer colour, d3d_blend_factor = OMSetBlendState factor.
inline std::string xlatFactorRgb(uint32_t f) {
    switch (f) {
    case 1:  return "vec3(0.0)";
    case 2:  return "vec3(1.0)";
    case 3:  return "s0.rgb";
    case 4:  return "(vec3(1.0) - s0.rgb)";
    case 5:  return "vec3(s0.a)";
    case 6:  return "vec3(1.0 - s0.a)";
    case 7:  return "vec3(d.a)";
    case 8:  return "vec3(1.0 - d.a)";
    case 9:  return "d.rgb";
    case 10: return "(vec3(1.0) - d.rgb)";
    case 11: return "vec3(min(s0.a, 1.0 - d.a))";
    case 14: return "d3d_blend_factor.rgb";
    case 15: return "(vec3(1.0) - d3d_blend_factor.rgb)";
    case 16: return "s1.rgb";
    case 17: return "(vec3(1.0) - s1.rgb)";
    case 18: return "vec3(s1.a)";
    case 19: return "vec3(1.0 - s1.a)";
    default: return "vec3(1.0)";
    }
}

inline std::string xlatFactorAlpha(uint32_t f) {
    switch (f) {
    case 1:  return "0.0";
    case 2:  return "1.0";
    case 3:  case 5:  return "s0.a";
    case 4:  case 6:  return "(1.0 - s0.a)";
    case 7:  case 9:  return "d.a";
    case 8:  case 10: return "(1.0 - d.a)";
    case 11: return "1.0";
    case 14: return "d3d_blend_factor.a";
    case 15: return "(1.0 - d3d_blend_factor.a)";
    case 16: case 18: return "s1.a";
    case 17: case 19: return "(1.0 - s1.a)";
    default: return "1.0";
    }
}

inline std::string xlatCombine(uint32_t op, const std::string& sTerm, const std::string& dTerm,
                               const char* sRaw, const char* dRaw) {
    switch (op) {
    case 2:  return sTerm + " - " + dTerm;                           // SUBTRACT: src - dst
    case 3:  return dTerm + " - " + sTerm;                           // REV_SUBTRACT: dst - src
    case 4:  return std::string("min(") + sRaw + ", " + dRaw + ")";  // MIN / MAX ignore the factors
    case 5:  return std::string("max(") + sRaw + ", " + dRaw + ")";
    default: return sTerm + " + " + dTerm;
    }
}

// Patches the PS ESSL: SV_Target1 becomes a plain global, SV_Target0 is written once at the end of main()
// after blending against gl_LastFragColorARM. Relies on SPIRV-Cross emitting `layout(location = N) out vec4 oN;`.
inline bool xlatPatchBlendEmu(std::string& essl, const XlatBlendEmu& be) {
    const std::string decl0 = "layout(location = 0) out vec4 o0;";
    const std::string decl1 = "layout(location = 1) out vec4 o1;";
    size_t p = essl.find(decl1);
    if (p == std::string::npos || essl.find(decl0) == std::string::npos) {
        std::fprintf(stderr, "[xlat] dual-source emulation: SV_Target0/SV_Target1 declarations not found in the PS ESSL\n");
        return false;
    }
    essl.replace(p, decl1.size(), "vec4 o1;");
    p = essl.find(decl0);
    essl.replace(p, decl0.size(), "layout(location = 0) out vec4 o0_final;\nvec4 o0;");

    const size_t nl = essl.find('\n');
    essl.insert(nl + 1, "#extension GL_ARM_shader_framebuffer_fetch : require\n");

    const size_t mainPos = essl.find("void main()");
    const size_t endPos = essl.rfind('}');
    if (mainPos == std::string::npos || endPos == std::string::npos || endPos < mainPos) return false;

    std::string tail =
        "    {\n"
        "        vec4 s0 = o0;\n"
        "        vec4 s1 = o1;\n"
        "        vec4 d = gl_LastFragColorARM;\n"
        "        vec3 rgb = " + xlatCombine(be.op, "s0.rgb * (" + xlatFactorRgb(be.src) + ")", "d.rgb * (" + xlatFactorRgb(be.dst) + ")", "s0.rgb", "d.rgb") + ";\n"
        "        float a = " + xlatCombine(be.opAlpha, "s0.a * (" + xlatFactorAlpha(be.srcAlpha) + ")", "d.a * (" + xlatFactorAlpha(be.dstAlpha) + ")", "s0.a", "d.a") + ";\n"
        "        o0_final = vec4(rgb, a);\n"
        "    }\n";
    essl.insert(endPos, tail);                                        // before main()'s closing brace
    essl.insert(mainPos, "uniform highp vec4 d3d_blend_factor;\n\n");   // before main()
    return true;
}

// D3D clip space -> GL clip space for a geometry shader: SPIRV-Cross only applies its vertex-flip / depth-fixup options
// to vertex-like stages it knows about, so the GS gets them from us right before every vertex it emits.
inline std::string xlatPatchGeometryEmit(std::string essl, bool flipY, bool fixupDepth, std::vector<std::string>& warnings) {
    std::string fix;
    if (fixupDepth) fix += "gl_Position.z = 2.0 * gl_Position.z - gl_Position.w; ";
    if (flipY)      fix += "gl_Position.y = -gl_Position.y; ";
    if (fix.empty()) return essl;
    const std::string needle = "EmitVertex();";
    size_t pos = 0;
    unsigned n = 0;
    while ((pos = essl.find(needle, pos)) != std::string::npos) {
        const std::string r = "{ " + fix + needle + " }";
        essl.replace(pos, needle.size(), r);
        pos += r.size();
        n++;
    }
    if (!n) warnings.push_back("geometry shader ESSL has no EmitVertex(): clip-space fixup not applied");
    return essl;
}

inline void xlatApplySnorm(std::string& essl, unsigned stage, const std::vector<XlatCombo>& combos, const XlatSnormEmu* sn,
                           std::vector<std::string>& warnings) {
    if (!sn || sn->stage[stage].empty()) return;
    static const char* kT[3] = { "VS", "GS", "PS" };
    std::vector<XlatSnormTex> texs;
    for (const XlatCombo& c : combos)
        for (const XlatSnormSlot& sl : sn->stage[stage])
            if (sl.texSlot == c.texSlot) {
                XlatSnormTex t;
                t.name = std::string(kT[stage]) + "_T" + std::to_string(c.texSlot) +
                         (c.samplerSlot == kNoSampler ? "_load" : "_S" + std::to_string(c.samplerSlot));
                t.channels = sl.channels;
                t.isSigned = sl.isSigned;
                texs.push_back(t);
            }
    if (!texs.empty()) xlatPatchSnormSamplers(essl, texs, warnings);
}

// VS [+ GS] + PS. Varyings are matched by semantic along the chain: VS->GS (GS input locations remapped to the VS
// output registers) and GS->PS (PS input locations remapped to the GS output registers), or VS->PS without a GS.
inline bool xlatLinkStages(const XlatShader& vs, const XlatShader* gs, const XlatShader& ps, const XlatOptions& xoIn,
                           XlatProgramSource& out, const XlatBlendEmu* blendEmu = nullptr, const XlatSnormEmu* snorm = nullptr) {
    if (vs.stage != XlatStage::Vertex || ps.stage != XlatStage::Pixel) return false;
    if (gs && gs->stage != XlatStage::Geometry) return false;

    XlatOptions xo = xoIn;          // PS (and the options of the stage that is last before rasterization)
    XlatOptions xoVs = xoIn;
    if (gs) {
        if (xo.esVersion < 320) xo.esVersion = 320;
        xoVs.esVersion = xo.esVersion;
        xoVs.flipY = false;         // the GS flips / remaps z once, after the VS-side D3D clip space was seen by it
        xoVs.fixupDepth = false;
    }

    std::map<unsigned, unsigned> none, remapGs, remapPs;     // VS keeps its own register numbers as locations
    if (gs) {
        xlatMatchVaryings(vs, *gs, remapGs, out.warnings);
        xlatMatchVaryings(*gs, ps, remapPs, out.warnings);
    } else {
        xlatMatchVaryings(vs, ps, remapPs, out.warnings);
    }

    const XlatShader& lastStage = gs ? *gs : vs;                 // last stage before the rasterizer
    const unsigned clipLoc = xlatClipLocation(lastStage, remapPs);
    unsigned clipN = 0;

    if (!xlatEmit(vs, xoVs, none, out.vsEssl, out.vsCombos)) return false;
    xlatApplySnorm(out.vsEssl, 0, out.vsCombos, snorm, out.warnings);
    if (gs) xlatLowerClipDistance(out.vsEssl, vs.clipCount, clipLoc, XlatClipMode::Drop, out.warnings);
    else    clipN = xlatLowerClipDistance(out.vsEssl, vs.clipCount, clipLoc, XlatClipMode::VsExport, out.warnings);
    if (gs) {
        XlatOptions xoGs = xo;
        xoGs.flipY = false;
        xoGs.fixupDepth = false;
        if (!xlatEmit(*gs, xoGs, remapGs, out.gsEssl, out.gsCombos)) return false;
        xlatApplySnorm(out.gsEssl, 1, out.gsCombos, snorm, out.warnings);
        out.gsEssl = xlatPatchGeometryEmit(out.gsEssl, xo.flipY, xo.fixupDepth, out.warnings);
        clipN = xlatLowerClipDistance(out.gsEssl, gs->clipCount, clipLoc, XlatClipMode::GsExport, out.warnings);
        out.hasGs = true;
    }
    if (!xlatEmit(ps, xo, remapPs, out.psEssl, out.psCombos)) return false;
    xlatApplySnorm(out.psEssl, 2, out.psCombos, snorm, out.warnings);
    if (clipN) {
        if (!xlatPatchClipPs(out.psEssl, clipN, clipLoc)) { std::fprintf(stderr, "[xlat] clip distance: PS patch failed\n"); return false; }
        out.clipDistances = clipN;
        const unsigned slots = (clipN + 3) / 4;
        if (clipLoc + slots > 15)   // GL_MAX_VARYING_VECTORS guarantee in ES 3.x
            out.warnings.push_back("clip distance varyings reach location " + std::to_string(clipLoc + slots - 1) +
                                   ": may exceed GL_MAX_VARYING_VECTORS");
    }
    if (blendEmu && blendEmu->enable) {
        if (!xlatPatchBlendEmu(out.psEssl, *blendEmu)) return false;
        out.usesBlendFactor = true;
    }
    return true;
}

inline bool xlatLink(const XlatShader& vs, const XlatShader& ps, const XlatOptions& xo, XlatProgramSource& out,
                     const XlatBlendEmu* blendEmu = nullptr, const XlatSnormEmu* snorm = nullptr) {
    return xlatLinkStages(vs, nullptr, ps, xo, out, blendEmu, snorm);
}
