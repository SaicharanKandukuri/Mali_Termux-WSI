/* gl_glslang.cpp - small C++ bridge: desktop GLSL -> SPIR-V via glslang.
 * Kept in a separate translation unit because libGL's main shim is C. */
#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <spirv-tools/libspirv.hpp>
#include <spirv-tools/optimizer.hpp>
#include <vector>
#include <mutex>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <ctime>
static inline double gl_ms() { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec*1000.0 + ts.tv_nsec/1e6; }

extern "C" int shader_spirv_optimize(const unsigned* words, size_t count,
                                     unsigned** out_words, size_t* out_count) {
    if (out_words) *out_words = NULL;
    if (out_count) *out_count = 0;
    if (!words || count < 5) return 1;
    spvtools::Optimizer optimizer(SPV_ENV_OPENGL_4_5);
    optimizer.SetMessageConsumer([](spv_message_level_t, const char*, const spv_position_t&, const char*) {});
    /* Same pass order as RegisterPerformancePasses(), except for --merge-blocks.
     * --merge-blocks folds loop header/body/continue into a single-block loop,
     * which some SPIRV-Cross builds lower with the loop increment before the
     * body.  That miscompiles visibility counts/draw commands (it broke EEVEE
     * shadow culling with multiple casters).  Keep the standard loop blocks. */
    static const char* const kPerformancePasses[] = {
        "--wrap-opkill",
        "--eliminate-dead-branches",
        "--merge-return",
        "--inline-entry-points-exhaustive",
        "--eliminate-dead-functions",
        "--eliminate-dead-code-aggressive",
        "--private-to-local",
        "--eliminate-local-single-block",
        "--eliminate-local-single-store",
        "--eliminate-dead-code-aggressive",
        "--scalar-replacement=0",
        "--convert-local-access-chains",
        "--eliminate-local-single-block",
        "--eliminate-local-single-store",
        "--eliminate-dead-code-aggressive",
        "--ssa-rewrite",
        "--eliminate-dead-code-aggressive",
        "--ccp",
        "--eliminate-dead-code-aggressive",
        "--loop-unroll",
        "--eliminate-dead-branches",
        "--redundancy-elimination",
        "--combine-access-chains",
        "--simplify-instructions",
        "--scalar-replacement=0",
        "--convert-local-access-chains",
        "--eliminate-local-single-block",
        "--eliminate-local-single-store",
        "--eliminate-dead-code-aggressive",
        "--ssa-rewrite",
        "--eliminate-dead-code-aggressive",
        "--vector-dce",
        "--eliminate-dead-inserts",
        "--eliminate-dead-branches",
        "--simplify-instructions",
        "--if-conversion",
        "--copy-propagate-arrays",
        "--reduce-load-size",
        "--eliminate-dead-code-aggressive",
        "--redundancy-elimination",
        "--eliminate-dead-branches",
        "--simplify-instructions",
    };
    int reg_ok = 1;
    for (const char* flag : kPerformancePasses) {
        if (!optimizer.RegisterPassFromFlag(flag)) { reg_ok = 0; break; }
    }
    std::vector<uint32_t> optimized;
    if (!reg_ok) {
        spvtools::Optimizer fallback(SPV_ENV_OPENGL_4_5);
        fallback.SetMessageConsumer([](spv_message_level_t, const char*, const spv_position_t&, const char*) {});
        fallback.RegisterPerformancePasses();
        std::vector<uint32_t> fallback_out;
        if (!fallback.Run((const uint32_t*)words, count, &fallback_out) || fallback_out.empty()) return 2;
        optimized = std::move(fallback_out);
    } else {
        if (!optimizer.Run((const uint32_t*)words, count, &optimized) || optimized.empty()) return 2;
    }
    unsigned* w = (unsigned*)malloc(optimized.size() * sizeof(unsigned));
    if (!w) return 3;
    memcpy(w, optimized.data(), optimized.size() * sizeof(unsigned));
    if (out_words) *out_words = w;
    if (out_count) *out_count = optimized.size();
    return 0;
}

extern "C" int glslang_compile_glsl(const char* src, int stage_kind,
                                    unsigned** out_words, size_t* out_count,
                                    char* err, size_t errsz) {
    if (out_words) *out_words = NULL;
    if (out_count) *out_count = 0;
    if (err && errsz) err[0] = 0;
    if (!src) return 1;
    static std::once_flag init_flag;
    std::call_once(init_flag, [](){ glslang::InitializeProcess(); });
    EShLanguage stage = stage_kind == 0 ? EShLangVertex :
                        stage_kind == 1 ? EShLangFragment :
                        stage_kind == 2 ? EShLangCompute : EShLangCount;
    if (stage == EShLangCount) return 1;
    glslang::TShader sh(stage);
    const char* s0 = src;
    sh.setStrings(&s0, 1);
    sh.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
    sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    sh.setAutoMapLocations(true);
    sh.setAutoMapBindings(true);
    EShMessages msgs = (EShMessages)EShMsgSpvRules;
    double g0 = gl_ms();
    if (!sh.parse(GetDefaultResources(), 100, false, msgs)) {
        if (err && errsz) snprintf(err, errsz, "glslang parse: %s", sh.getInfoLog());
        return 2;
    }
    double g1 = gl_ms();
    glslang::TProgram prog;
    prog.addShader(&sh);
    if (!prog.link(msgs)) {
        if (err && errsz) snprintf(err, errsz, "glslang link: %s", prog.getInfoLog());
        return 3;
    }
    double g2 = gl_ms();
    std::vector<unsigned int> spirv;
    glslang::GlslangToSpv(*prog.getIntermediate(stage), spirv);
    double g3 = gl_ms();
    if (getenv("GLX_PROFILE")) fprintf(stderr, "[prof] G parse=%.2f link=%.2f spv=%.2f\n", g1-g0, g2-g1, g3-g2);
    if (spirv.empty()) return 4;
    unsigned* w = (unsigned*)malloc(spirv.size() * sizeof(unsigned));
    if (!w) return 5;
    memcpy(w, spirv.data(), spirv.size() * sizeof(unsigned));
    if (out_words) *out_words = w;
    if (out_count) *out_count = spirv.size();
    return 0;
}
