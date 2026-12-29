/* fillModeNonSolid (wireframe / point polygon mode) with a generated geometry shader.
 * Active only if the driver lacks the feature AND the app enables it. VK_EMU_FILL=0 off,
 * VK_EMU_FILL_DUMP=file writes the last generated shader.
 * Not covered (drawn filled): pipelines with their own geometry or tessellation shader.
 * Differences from hardware: face culling does not apply to the lines/points, and
 * flat varyings may take another vertex's value. */
#ifndef WSI_VK_FILL_MODE_NON_SOLID_H
#define WSI_VK_FILL_MODE_NON_SOLID_H
#include "vk_fill_spirv.h"

static int wsi_fm_on;      /* the app enabled the emulated feature */
typedef struct fm_mod { VkShaderModule h; uint32_t* code; size_t len; struct fm_mod* next; } fm_mod;
static fm_mod* fm_mods;
static pthread_mutex_t fm_mu = PTHREAD_MUTEX_INITIALIZER;

static int wsi_fm_can(VkPhysicalDevice pd) {
    const char* off = getenv("VK_EMU_FILL");
    if (off && off[0] == '0') return 0;
    PFN_vkGetPhysicalDeviceFeatures get = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures f = {0};
    if (get) get(pd, &f);
    return !f.fillModeNonSolid && f.geometryShader;
}

/* next in line: dynamic rendering hook, BC hook, driver */
static PFN_vkVoidFunction fm_next(const char* n) {
    PFN_vkVoidFunction f = wsi_cd_lookup(n);
    if (!f) f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    return f ? f : g_real_gipa(g_c->inst, n);
}

static VkResult VKAPI_CALL wsi_fm_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo* ci,
        const VkAllocationCallbacks* a, VkShaderModule* out) {
    PFN_vkCreateShaderModule next = (PFN_vkCreateShaderModule)fm_next("vkCreateShaderModule");
    VkResult r = next(d, ci, a, out);
    if (!r) {
        fm_mod* m = calloc(1, sizeof *m);
        uint32_t* code = malloc(ci->codeSize);
        if (m && code) {
            memcpy(code, ci->pCode, ci->codeSize);
            m->h = *out; m->code = code; m->len = ci->codeSize / 4;
            pthread_mutex_lock(&fm_mu);
            m->next = fm_mods; fm_mods = m;
            pthread_mutex_unlock(&fm_mu);
        } else { free(m); free(code); }
    }
    return r;
}

static void VKAPI_CALL wsi_fm_DestroyShaderModule(VkDevice d, VkShaderModule h,
        const VkAllocationCallbacks* a) {
    PFN_vkDestroyShaderModule next = (PFN_vkDestroyShaderModule)fm_next("vkDestroyShaderModule");
    pthread_mutex_lock(&fm_mu);
    for (fm_mod** p = &fm_mods; *p; p = &(*p)->next)
        if ((*p)->h == h) {
            fm_mod* m = *p;
            *p = m->next; free(m->code); free(m);
            break;
        }
    pthread_mutex_unlock(&fm_mu);
    next(d, h, a);
}

static VkShaderModule fm_make_gs(VkDevice d, VkShaderModule vs, const char* entry, int points) {
    uint32_t* gs = NULL;
    size_t len = 0;
    pthread_mutex_lock(&fm_mu);
    for (fm_mod* m = fm_mods; m; m = m->next)
        if (m->h == vs) { gs = wsi_fill_build_gs(m->code, m->len, entry, points, &len); break; }
    pthread_mutex_unlock(&fm_mu);
    if (!gs) return VK_NULL_HANDLE;
    const char* dump = getenv("VK_EMU_FILL_DUMP");
    if (dump && *dump) {
        FILE* f = fopen(dump, "wb");
        if (f) { fwrite(gs, 4, len, f); fclose(f); }
    }
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = len * 4;
    ci.pCode = gs;
    PFN_vkCreateShaderModule mk = (PFN_vkCreateShaderModule)g_real_gipa(g_c->inst, "vkCreateShaderModule");
    VkShaderModule out = VK_NULL_HANDLE;
    if (mk(d, &ci, NULL, &out)) out = VK_NULL_HANDLE;
    free(gs);
    return out;
}

static VkResult VKAPI_CALL wsi_fm_CreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n,
        const VkGraphicsPipelineCreateInfo* in, const VkAllocationCallbacks* a, VkPipeline* out) {
    PFN_vkCreateGraphicsPipelines next =
        (PFN_vkCreateGraphicsPipelines)fm_next("vkCreateGraphicsPipelines");
    typedef struct {
        VkPipelineRasterizationStateCreateInfo rs;
        VkPipelineShaderStageCreateInfo st[6];
        VkShaderModule gs;
    } fm_tmp;
    VkGraphicsPipelineCreateInfo* ci = malloc((n + 1) * sizeof *ci);
    fm_tmp* t = calloc(n + 1, sizeof *t);
    if (!ci || !t) { free(ci); free(t); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    memcpy(ci, in, n * sizeof *ci);
    for (uint32_t i = 0; i < n; i++) {
        const VkPipelineRasterizationStateCreateInfo* rs = ci[i].pRasterizationState;
        if (!rs || rs->rasterizerDiscardEnable || rs->polygonMode == VK_POLYGON_MODE_FILL) continue;
        int points = rs->polygonMode == VK_POLYGON_MODE_POINT;
        t[i].rs = *rs;
        t[i].rs.polygonMode = VK_POLYGON_MODE_FILL;
        ci[i].pRasterizationState = &t[i].rs;
        const VkPipelineInputAssemblyStateCreateInfo* ia = ci[i].pInputAssemblyState;
        if (!ia || ia->topology < VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
            ia->topology > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) continue;
        const VkPipelineShaderStageCreateInfo* vs = NULL;
        int other = 0;
        for (uint32_t k = 0; k < ci[i].stageCount; k++) {
            if (ci[i].pStages[k].stage == VK_SHADER_STAGE_VERTEX_BIT) vs = &ci[i].pStages[k];
            else if (ci[i].pStages[k].stage != VK_SHADER_STAGE_FRAGMENT_BIT) other = 1;
        }
        if (vs && !other && ci[i].stageCount < 6)
            t[i].gs = fm_make_gs(d, vs->module, vs->pName, points);
        if (!t[i].gs) {
            fprintf(stderr, "vulkan_error:: fillModeNonSolid: cannot emulate this pipeline, drawn filled\n");
            continue;
        }
        if (wsi_dbg_enabled())
            fprintf(stderr, "vulkan_debug: fillModeNonSolid: geometry shader added (%s)\n",
                    points ? "points" : "lines");
        memcpy(t[i].st, ci[i].pStages, ci[i].stageCount * sizeof t[i].st[0]);
        VkPipelineShaderStageCreateInfo* g = &t[i].st[ci[i].stageCount];
        *g = *vs;
        g->pNext = NULL;
        g->flags = 0;
        g->stage = VK_SHADER_STAGE_GEOMETRY_BIT;
        g->module = t[i].gs;
        g->pName = "main";
        ci[i].pStages = t[i].st;
        ci[i].stageCount++;
    }
    VkResult r = next(d, cache, n, ci, a, out);
    PFN_vkDestroyShaderModule drop =
        (PFN_vkDestroyShaderModule)g_real_gipa(g_c->inst, "vkDestroyShaderModule");
    for (uint32_t i = 0; i < n; i++)
        if (t[i].gs) drop(d, t[i].gs, NULL);
    free(t);
    free(ci);
    return r;
}

static PFN_vkVoidFunction wsi_fm_lookup(const char* n) {
    if (!wsi_fm_on) return NULL;
#define FM(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)wsi_fm_##f
    FM(CreateShaderModule); FM(DestroyShaderModule); FM(CreateGraphicsPipelines);
#undef FM
    return NULL;
}
#endif
