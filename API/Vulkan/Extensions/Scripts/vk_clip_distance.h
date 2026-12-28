/* shaderClipDistance on drivers that lack it: clipping by discard in the fragment shader.
 * VK_EMU_CLIP=0 off, VK_EMU_CLIP_DUMP=prefix writes prefix.vert.spv / prefix.frag.spv.
 * Not covered: pipelines with geometry/tessellation stages, shader objects,
 * inline shader modules (maintenance5). Fragment side effects (SSBO/image writes)
 * still happen for clipped pixels. */
#ifndef WSI_VK_CLIP_DISTANCE_H
#define WSI_VK_CLIP_DISTANCE_H
#include "vk_clip_spirv.h"

static int wsi_cd_on;
typedef struct cd_mod { VkShaderModule h; uint32_t* code; size_t len; struct cd_mod* next; } cd_mod;
static cd_mod* cd_mods;
static pthread_mutex_t cd_mu = PTHREAD_MUTEX_INITIALIZER;

static int wsi_cd_can(VkPhysicalDevice pd) {
    const char* off = getenv("VK_EMU_CLIP");
    if (off && off[0] == '0') return 0;
    PFN_vkGetPhysicalDeviceFeatures get = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures f = {0};
    if (get) get(pd, &f);
    return !f.shaderClipDistance;
}

static void wsi_cd_limits(VkPhysicalDevice pd, VkPhysicalDeviceLimits* l) {
    if (!wsi_cd_can(pd)) return;
    if (l->maxClipDistances < 8) l->maxClipDistances = 8;
    if (l->maxCombinedClipAndCullDistances < 8) l->maxCombinedClipAndCullDistances = 8;
}

static PFN_vkVoidFunction cd_next(const char* n) {
    PFN_vkVoidFunction f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    return f ? f : g_real_gipa(g_c->inst, n);
}

static VkResult VKAPI_CALL wsi_cd_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo* ci,
        const VkAllocationCallbacks* a, VkShaderModule* out) {
    PFN_vkCreateShaderModule next = (PFN_vkCreateShaderModule)cd_next("vkCreateShaderModule");
    VkResult r = next(d, ci, a, out);
    if (!r) {
        cd_mod* m = calloc(1, sizeof *m);
        uint32_t* code = malloc(ci->codeSize);
        if (m && code) {
            memcpy(code, ci->pCode, ci->codeSize);
            m->h = *out; m->code = code; m->len = ci->codeSize / 4;
            pthread_mutex_lock(&cd_mu);
            m->next = cd_mods; cd_mods = m;
            pthread_mutex_unlock(&cd_mu);
        } else { free(m); free(code); }
    }
    return r;
}

static void VKAPI_CALL wsi_cd_DestroyShaderModule(VkDevice d, VkShaderModule h,
        const VkAllocationCallbacks* a) {
    PFN_vkDestroyShaderModule next = (PFN_vkDestroyShaderModule)cd_next("vkDestroyShaderModule");
    pthread_mutex_lock(&cd_mu);
    for (cd_mod** p = &cd_mods; *p; p = &(*p)->next)
        if ((*p)->h == h) {
            cd_mod* m = *p;
            *p = m->next; free(m->code); free(m);
            break;
        }
    pthread_mutex_unlock(&cd_mu);
    next(d, h, a);
}

static cd_mod* cd_get(VkShaderModule h) {      /* cd_mu held */
    for (cd_mod* m = cd_mods; m; m = m->next)
        if (m->h == h) return m;
    return NULL;
}

static VkShaderModule cd_make(VkDevice d, uint32_t* code, size_t len, const char* ext) {
    const char* dump = getenv("VK_EMU_CLIP_DUMP");
    if (dump && *dump) {
        char path[512];
        snprintf(path, sizeof path, "%s.%s.spv", dump, ext);
        FILE* f = fopen(path, "wb");
        if (f) { fwrite(code, 4, len, f); fclose(f); }
    }
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = len * 4;
    ci.pCode = code;
    PFN_vkCreateShaderModule mk = (PFN_vkCreateShaderModule)g_real_gipa(g_c->inst, "vkCreateShaderModule");
    VkShaderModule out = VK_NULL_HANDLE;
    if (mk(d, &ci, NULL, &out)) out = VK_NULL_HANDLE;
    return out;
}

static VkResult VKAPI_CALL wsi_cd_CreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n,
        const VkGraphicsPipelineCreateInfo* in, const VkAllocationCallbacks* a, VkPipeline* out) {
    PFN_vkCreateGraphicsPipelines next =
        (PFN_vkCreateGraphicsPipelines)cd_next("vkCreateGraphicsPipelines");
    typedef struct { VkPipelineShaderStageCreateInfo st[2]; VkShaderModule vs, fs; } cd_tmp;
    VkGraphicsPipelineCreateInfo* ci = malloc((n + 1) * sizeof *ci);
    cd_tmp* t = calloc(n + 1, sizeof *t);
    if (!ci || !t) { free(ci); free(t); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    memcpy(ci, in, n * sizeof *ci);
    for (uint32_t i = 0; i < n; i++) {
        const VkPipelineShaderStageCreateInfo *vs = NULL, *fs = NULL;
        int other = 0;
        for (uint32_t k = 0; k < ci[i].stageCount; k++) {
            if (ci[i].pStages[k].stage == VK_SHADER_STAGE_VERTEX_BIT) vs = &ci[i].pStages[k];
            else if (ci[i].pStages[k].stage == VK_SHADER_STAGE_FRAGMENT_BIT) fs = &ci[i].pStages[k];
            else other = 1;
        }
        if (!vs || (ci[i].flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) ||
            (ci[i].pRasterizationState && ci[i].pRasterizationState->rasterizerDiscardEnable))
            continue;
        uint32_t *vc = NULL, *fc = NULL;
        size_t vl = 0, fl = 0;
        int uses = 0;
        pthread_mutex_lock(&cd_mu);
        cd_mod* vm = cd_get(vs->module);
        cd_mod* fm = fs ? cd_get(fs->module) : NULL;
        if (vm && (!fs || fm)) {
            uint64_t used = cd_locations(vm->code, vm->len);
            if (fm) used |= cd_locations(fm->code, fm->len);
            int base = 30;
            while (base >= 0 && (used & ((uint64_t)3 << base))) base--;
            if (base >= 0)
                vc = wsi_clip_rewrite(vm->code, vm->len, vs->pName, 0, (uint32_t)base, &vl);
            uses = vc != NULL;
            if (vc && !other)
                fc = wsi_clip_rewrite(fm ? fm->code : NULL, fm ? fm->len : 0,
                                      fs ? fs->pName : "main", 1, (uint32_t)base, &fl);
        }
        pthread_mutex_unlock(&cd_mu);
        if (vc && fc) {
            t[i].vs = cd_make(d, vc, vl, "vert");
            t[i].fs = cd_make(d, fc, fl, "frag");
        }
        free(vc); free(fc);
        if (!t[i].vs || !t[i].fs) {
            if (uses) fprintf(stderr, "vulkan_error:: shaderClipDistance: pipeline not emulated\n");
            continue;
        }
        t[i].st[0] = *vs;
        t[i].st[0].module = t[i].vs;
        if (fs) t[i].st[1] = *fs;
        else {
            t[i].st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            t[i].st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            t[i].st[1].pName = "main";
        }
        t[i].st[1].module = t[i].fs;
        ci[i].pStages = t[i].st;
        ci[i].stageCount = 2;
    }
    VkResult r = next(d, cache, n, ci, a, out);
    PFN_vkDestroyShaderModule drop =
        (PFN_vkDestroyShaderModule)g_real_gipa(g_c->inst, "vkDestroyShaderModule");
    for (uint32_t i = 0; i < n; i++) {
        if (t[i].vs) drop(d, t[i].vs, NULL);
        if (t[i].fs) drop(d, t[i].fs, NULL);
    }
    free(t);
    free(ci);
    return r;
}

static PFN_vkVoidFunction wsi_cd_lookup(const char* n) {
    if (!wsi_cd_on) return NULL;
#define CD(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)wsi_cd_##f
    CD(CreateShaderModule); CD(DestroyShaderModule); CD(CreateGraphicsPipelines);
#undef CD
    return NULL;
}
#endif
