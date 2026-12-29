/* dualSrcBlend emulation. Opt-in: VK_EMU_DUALSRC=1. Active only if the driver
 * lacks the feature AND the app enables it.
 * One pass (exact) when the destination factor is ZERO or ONE, or the source
 * factor is ZERO. Otherwise every draw runs twice: dst *= Fd, then dst op= src0*Fs.
 * Limits of the two pass path: primitives that overlap inside one draw blend
 * wrong, shader side effects and occlusion counts happen twice.
 * Not supported: DST, CONSTANT or SATURATE factors next to SRC1 factors,
 * pipeline libraries, alphaToCoverage with two passes, dynamic blend state.
 * Shader values are not clamped to [0,1] before the factors are applied. */
#ifndef WSI_VK_DUAL_SRC_BLEND_H
#define WSI_VK_DUAL_SRC_BLEND_H
#include "vk_dual_spirv.h"

static int wsi_ds_on;
typedef struct ds_mod { VkShaderModule h; uint32_t* code; size_t len; struct ds_mod* next; } ds_mod;
typedef struct ds_pipe { VkPipeline main, first; struct ds_pipe* next; } ds_pipe;
typedef struct ds_cmd { VkCommandBuffer cb; VkPipeline main, first; VkBool32 zw;
                        struct ds_cmd* next; } ds_cmd;
#define DS_BUCKETS 64
static ds_mod* ds_mods;
static ds_pipe* ds_pipes;
static ds_cmd* ds_cmds[DS_BUCKETS];
static pthread_mutex_t ds_mu = PTHREAD_MUTEX_INITIALIZER;

static int wsi_ds_can(VkPhysicalDevice pd) {
    const char* e = getenv("VK_EMU_DUALSRC");
    int on = e && e[0] == '1';
    /* D3D11 feature level 10_1 requires dualSrcBlend; enable the emulation
     * with WSI_D3D11_COMPAT unless the user explicitly sets VK_EMU_DUALSRC=0. */
    if (!on && !(e && e[0] == '0') && wsi_d3d11_compat()) on = 1;
    if (!on) return 0;
    PFN_vkGetPhysicalDeviceFeatures get = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures f = {0};
    if (get) get(pd, &f);
    return !f.dualSrcBlend;
}
static void wsi_ds_limits(VkPhysicalDevice pd, VkPhysicalDeviceLimits* l) {
    if (wsi_ds_can(pd)) l->maxFragmentDualSrcAttachments = 1;
}

static PFN_vkVoidFunction ds_next(const char* n) {
    PFN_vkVoidFunction f = wsi_lo_lookup(n);
    return f ? f : lo_next(n);
}
/* resolve once: draw calls are hot */
#define DS_NEXT(fn, name) static PFN_##fn next; if (!next) next = (PFN_##fn)ds_next(name)

static VkResult VKAPI_CALL wsi_ds_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo* ci,
        const VkAllocationCallbacks* a, VkShaderModule* out) {
    DS_NEXT(vkCreateShaderModule, "vkCreateShaderModule");
    VkResult r = next(d, ci, a, out);
    if (!r) {
        ds_mod* m = calloc(1, sizeof *m);
        uint32_t* code = malloc(ci->codeSize);
        if (m && code) {
            memcpy(code, ci->pCode, ci->codeSize);
            m->h = *out; m->code = code; m->len = ci->codeSize / 4;
            pthread_mutex_lock(&ds_mu); m->next = ds_mods; ds_mods = m;
            pthread_mutex_unlock(&ds_mu);
        } else { free(m); free(code); }
    }
    return r;
}
static void VKAPI_CALL wsi_ds_DestroyShaderModule(VkDevice d, VkShaderModule h,
        const VkAllocationCallbacks* a) {
    DS_NEXT(vkDestroyShaderModule, "vkDestroyShaderModule");
    pthread_mutex_lock(&ds_mu);
    for (ds_mod** p = &ds_mods; *p; p = &(*p)->next)
        if ((*p)->h == h) {
            ds_mod* m = *p;
            *p = m->next; free(m->code); free(m);
            break;
        }
    pthread_mutex_unlock(&ds_mu);
    next(d, h, a);
}

/* created through the chain, so the other emulations see the new module too */
static VkShaderModule ds_make(VkDevice d, VkShaderModule fs, const char* entry,
                              int mode, VkBlendFactor c, VkBlendFactor al) {
    uint32_t* code = NULL;
    size_t len = 0;
    pthread_mutex_lock(&ds_mu);
    for (ds_mod* m = ds_mods; m; m = m->next)
        if (m->h == fs) {
            code = wsi_dual_rewrite(m->code, m->len, entry, mode, (uint32_t)c, (uint32_t)al, &len);
            break;
        }
    pthread_mutex_unlock(&ds_mu);
    if (!code) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = len * 4;
    ci.pCode = code;
    VkShaderModule out = VK_NULL_HANDLE;
    PFN_vkCreateShaderModule mk = (PFN_vkCreateShaderModule)ds_next("vkCreateShaderModule");
    if (!mk) mk = (PFN_vkCreateShaderModule)g_real_gipa(g_c->inst, "vkCreateShaderModule");
    if (mk(d, &ci, NULL, &out)) out = VK_NULL_HANDLE;
    free(code);
    return out;
}

static int ds_is_src1(VkBlendFactor f) {
    return f >= VK_BLEND_FACTOR_SRC1_COLOR && f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
}

typedef struct {
    VkPipelineColorBlendStateCreateInfo cb;
    VkPipelineColorBlendAttachmentState at;
    VkPipelineShaderStageCreateInfo st[6];
    VkShaderModule fs, fs_first;
    /* first pass of the two pass path */
    int two;
    VkPipelineColorBlendStateCreateInfo cb1;
    VkPipelineColorBlendAttachmentState at1;
    VkPipelineDepthStencilStateCreateInfo z1;
    VkPipelineShaderStageCreateInfo st1[6];
} ds_tmp;

static void ds_prepare(VkDevice d, VkGraphicsPipelineCreateInfo* ci, ds_tmp* t) {
    if ((ci->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) || ci->stageCount > 6 ||
        (ci->pRasterizationState && ci->pRasterizationState->rasterizerDiscardEnable))
        return;
    int fi = -1;
    for (uint32_t k = 0; k < ci->stageCount; k++)
        if (ci->pStages[k].stage == VK_SHADER_STAGE_FRAGMENT_BIT) fi = (int)k;
    if (fi < 0) return;
    const VkPipelineShaderStageCreateInfo* fs = &ci->pStages[fi];
    const VkPipelineColorBlendStateCreateInfo* cb = ci->pColorBlendState;

    int dual = 0;
    VkPipelineColorBlendAttachmentState at = {0};
    if (cb && cb->attachmentCount && cb->pAttachments) {
        at = cb->pAttachments[0];
        dual = !cb->logicOpEnable && at.blendEnable &&
               (ds_is_src1(at.srcColorBlendFactor) || ds_is_src1(at.dstColorBlendFactor) ||
                ds_is_src1(at.srcAlphaBlendFactor) || ds_is_src1(at.dstAlphaBlendFactor));
    }

    int mode = DS_PLAIN, two = 0;
    VkBlendFactor c = VK_BLEND_FACTOR_ONE, al = VK_BLEND_FACTOR_ONE;
    VkBlendFactor fc1 = VK_BLEND_FACTOR_ONE, fa1 = VK_BLEND_FACTOR_ONE;
    VkPipelineColorBlendAttachmentState main_at = at;
    if (dual) {
        /* MIN and MAX ignore the factors */
        if (at.colorBlendOp == VK_BLEND_OP_MIN || at.colorBlendOp == VK_BLEND_OP_MAX)
            at.srcColorBlendFactor = at.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        if (at.alphaBlendOp == VK_BLEND_OP_MIN || at.alphaBlendOp == VK_BLEND_OP_MAX)
            at.srcAlphaBlendFactor = at.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        VkBlendFactor sc = at.srcColorBlendFactor, dc = at.dstColorBlendFactor;
        VkBlendFactor sa = at.srcAlphaBlendFactor, da = at.dstAlphaBlendFactor;
        if (!ds_factor_ok(sc) || !ds_factor_ok(dc) || !ds_factor_ok(sa) || !ds_factor_ok(da))
            goto unsupported;
        main_at = at;
        main_at.srcColorBlendFactor = main_at.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        main_at.dstColorBlendFactor = main_at.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        if ((dc == VK_BLEND_FACTOR_ZERO && da == VK_BLEND_FACTOR_ZERO) ||
            (dc == VK_BLEND_FACTOR_ONE && da == VK_BLEND_FACTOR_ONE)) {
            mode = DS_SOURCE; c = sc; al = sa;
            main_at.dstColorBlendFactor = dc;
            main_at.dstAlphaBlendFactor = da;
        } else if (sc == VK_BLEND_FACTOR_ZERO && sa == VK_BLEND_FACTOR_ZERO &&
                   at.colorBlendOp != VK_BLEND_OP_SUBTRACT && at.alphaBlendOp != VK_BLEND_OP_SUBTRACT) {
            mode = DS_FACTOR; c = dc; al = da;
            main_at.srcColorBlendFactor = main_at.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            main_at.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
            main_at.dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            main_at.colorBlendOp = main_at.alphaBlendOp = VK_BLEND_OP_ADD;
        } else {
            if (ci->pMultisampleState && ci->pMultisampleState->alphaToCoverageEnable)
                goto unsupported;
            two = 1;
            mode = DS_SOURCE; c = sc; al = sa;
            fc1 = dc; fa1 = da;
        }
    }

    /* also strips Index=1 from shaders used without SRC1 factors */
    t->fs = ds_make(d, fs->module, fs->pName, mode, c, al);
    if (!t->fs) {
        if (dual) goto unsupported;
        return;
    }
    if (two) {
        t->fs_first = ds_make(d, fs->module, fs->pName, DS_FACTOR, fc1, fa1);
        if (!t->fs_first) goto unsupported;
    }

    memcpy(t->st, ci->pStages, ci->stageCount * sizeof t->st[0]);
    t->st[fi].module = t->fs;
    if (dual) {
        t->cb = *cb;
        t->at = main_at;
        t->cb.attachmentCount = 1;
        t->cb.pAttachments = &t->at;
        ci->pColorBlendState = &t->cb;
    }
    if (two) {
        memcpy(t->st1, t->st, sizeof t->st1);
        t->st1[fi].module = t->fs_first;
        t->cb1 = t->cb;
        t->at1 = t->at;
        t->at1.srcColorBlendFactor = t->at1.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        t->at1.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        t->at1.dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        t->at1.colorBlendOp = t->at1.alphaBlendOp = VK_BLEND_OP_ADD;
        t->cb1.pAttachments = &t->at1;
        if (ci->pDepthStencilState) {
            t->z1 = *ci->pDepthStencilState;
            t->z1.depthWriteEnable = VK_FALSE;
            t->z1.front.failOp = t->z1.front.passOp = t->z1.front.depthFailOp = VK_STENCIL_OP_KEEP;
            t->z1.back.failOp = t->z1.back.passOp = t->z1.back.depthFailOp = VK_STENCIL_OP_KEEP;
        }
        t->two = 1;
    }
    ci->pStages = t->st;
    return;
unsupported:
    fprintf(stderr, "vulkan_error:: dualSrcBlend: pipeline not emulated (factors %d %d %d %d)\n",
            (int)at.srcColorBlendFactor, (int)at.dstColorBlendFactor,
            (int)at.srcAlphaBlendFactor, (int)at.dstAlphaBlendFactor);
}

static VkResult VKAPI_CALL wsi_ds_CreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n,
        const VkGraphicsPipelineCreateInfo* in, const VkAllocationCallbacks* a, VkPipeline* out) {
    DS_NEXT(vkCreateGraphicsPipelines, "vkCreateGraphicsPipelines");
    VkGraphicsPipelineCreateInfo* ci = malloc((n + 1) * sizeof *ci);
    ds_tmp* t = calloc(n + 1, sizeof *t);
    if (!ci || !t) { free(ci); free(t); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    memcpy(ci, in, n * sizeof *ci);
    for (uint32_t i = 0; i < n; i++) ds_prepare(d, &ci[i], &t[i]);
    VkResult r = next(d, cache, n, ci, a, out);
    for (uint32_t i = 0; i < n; i++) {
        if (!t[i].two || !out[i]) continue;
        VkGraphicsPipelineCreateInfo one = ci[i];
        one.flags &= ~(VkPipelineCreateFlags)VK_PIPELINE_CREATE_DERIVATIVE_BIT;
        one.basePipelineHandle = VK_NULL_HANDLE;
        one.basePipelineIndex = -1;
        one.pStages = t[i].st1;
        one.pColorBlendState = &t[i].cb1;
        if (one.pDepthStencilState) one.pDepthStencilState = &t[i].z1;
        VkPipeline first = VK_NULL_HANDLE;
        ds_pipe* p = calloc(1, sizeof *p);
        if (!p || next(d, cache, 1, &one, a, &first)) {
            fprintf(stderr, "vulkan_error:: dualSrcBlend: first pass pipeline failed\n");
            free(p);
            continue;
        }
        p->main = out[i]; p->first = first;
        pthread_mutex_lock(&ds_mu); p->next = ds_pipes; ds_pipes = p;
        pthread_mutex_unlock(&ds_mu);
    }
    PFN_vkDestroyShaderModule drop = (PFN_vkDestroyShaderModule)ds_next("vkDestroyShaderModule");
    if (!drop) drop = (PFN_vkDestroyShaderModule)g_real_gipa(g_c->inst, "vkDestroyShaderModule");
    for (uint32_t i = 0; i < n; i++) {
        if (t[i].fs) drop(d, t[i].fs, NULL);
        if (t[i].fs_first) drop(d, t[i].fs_first, NULL);
    }
    free(t);
    free(ci);
    return r;
}

static void VKAPI_CALL wsi_ds_DestroyPipeline(VkDevice d, VkPipeline h, const VkAllocationCallbacks* a) {
    DS_NEXT(vkDestroyPipeline, "vkDestroyPipeline");
    VkPipeline first = VK_NULL_HANDLE;
    pthread_mutex_lock(&ds_mu);
    for (ds_pipe** p = &ds_pipes; *p; p = &(*p)->next)
        if ((*p)->main == h) {
            ds_pipe* x = *p;
            first = x->first; *p = x->next; free(x);
            break;
        }
    pthread_mutex_unlock(&ds_mu);
    if (first) next(d, first, a);
    next(d, h, a);
}

/* per command buffer state; call with ds_mu held */
static ds_cmd* ds_state(VkCommandBuffer cb, int create) {
    ds_cmd** head = &ds_cmds[((uintptr_t)cb >> 6) % DS_BUCKETS];
    for (ds_cmd* c = *head; c; c = c->next)
        if (c->cb == cb) return c;
    if (!create) return NULL;
    ds_cmd* c = calloc(1, sizeof *c);
    if (c) { c->cb = cb; c->next = *head; *head = c; }
    return c;
}
static void ds_forget(VkCommandBuffer cb) {
    pthread_mutex_lock(&ds_mu);
    ds_cmd* c = ds_state(cb, 0);
    if (c) { c->main = c->first = VK_NULL_HANDLE; c->zw = VK_FALSE; }
    pthread_mutex_unlock(&ds_mu);
}
static VkResult VKAPI_CALL wsi_ds_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) {
    DS_NEXT(vkBeginCommandBuffer, "vkBeginCommandBuffer");
    ds_forget(cb);
    return next(cb, bi);
}
static VkResult VKAPI_CALL wsi_ds_ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags fl) {
    DS_NEXT(vkResetCommandBuffer, "vkResetCommandBuffer");
    ds_forget(cb);
    return next(cb, fl);
}

static void VKAPI_CALL wsi_ds_CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    DS_NEXT(vkCmdBindPipeline, "vkCmdBindPipeline");
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        pthread_mutex_lock(&ds_mu);
        VkPipeline first = VK_NULL_HANDLE;
        for (ds_pipe* x = ds_pipes; x; x = x->next)
            if (x->main == p) { first = x->first; break; }
        ds_cmd* c = ds_state(cb, 1);
        if (c) { c->main = p; c->first = first; }
        pthread_mutex_unlock(&ds_mu);
    }
    next(cb, bp, p);
}

/* dynamic depth write must be off during the first pass */
static void ds_set_zw(VkCommandBuffer cb, VkBool32 on) {
    static PFN_vkCmdSetDepthWriteEnableEXT set;
    if (!set) set = (PFN_vkCmdSetDepthWriteEnableEXT)ds_next("vkCmdSetDepthWriteEnableEXT");
    if (!set) set = (PFN_vkCmdSetDepthWriteEnableEXT)ds_next("vkCmdSetDepthWriteEnable");
    if (set) set(cb, on);
}
static void VKAPI_CALL wsi_ds_CmdSetDepthWriteEnable(VkCommandBuffer cb, VkBool32 on) {
    pthread_mutex_lock(&ds_mu);
    ds_cmd* c = ds_state(cb, 1);
    if (c) c->zw = on;
    pthread_mutex_unlock(&ds_mu);
    ds_set_zw(cb, on);
}

static int ds_get(VkCommandBuffer cb, ds_cmd* out) {
    pthread_mutex_lock(&ds_mu);
    ds_cmd* c = ds_state(cb, 0);
    if (c) *out = *c;
    pthread_mutex_unlock(&ds_mu);
    return c && out->first;
}

#define DS_DRAW(fn, params, args)                                                  \
static void VKAPI_CALL wsi_ds_##fn params {                                        \
    DS_NEXT(vk##fn, "vk" #fn);                                                     \
    ds_cmd s;                                                                      \
    if (!ds_get(cb, &s)) { next args; return; }                                    \
    PFN_vkCmdBindPipeline bind = (PFN_vkCmdBindPipeline)ds_next("vkCmdBindPipeline"); \
    if (s.zw) ds_set_zw(cb, VK_FALSE);                                             \
    bind(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s.first);                            \
    next args;                                                                     \
    bind(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s.main);                             \
    if (s.zw) ds_set_zw(cb, VK_TRUE);                                              \
    next args;                                                                     \
}
DS_DRAW(CmdDraw, (VkCommandBuffer cb, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi),
        (cb, vc, ic, fv, fi))
DS_DRAW(CmdDrawIndexed, (VkCommandBuffer cb, uint32_t n, uint32_t ic, uint32_t first, int32_t vo, uint32_t fi),
        (cb, n, ic, first, vo, fi))
DS_DRAW(CmdDrawIndirect, (VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n, uint32_t stride),
        (cb, buf, off, n, stride))
DS_DRAW(CmdDrawIndexedIndirect, (VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n, uint32_t stride),
        (cb, buf, off, n, stride))
DS_DRAW(CmdDrawIndirectCountKHR, (VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkBuffer cnt,
        VkDeviceSize coff, uint32_t n, uint32_t stride), (cb, buf, off, cnt, coff, n, stride))
DS_DRAW(CmdDrawIndexedIndirectCountKHR, (VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkBuffer cnt,
        VkDeviceSize coff, uint32_t n, uint32_t stride), (cb, buf, off, cnt, coff, n, stride))

static PFN_vkVoidFunction wsi_ds_lookup(const char* n) {
    if (!wsi_ds_on) return NULL;
#define DS(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)wsi_ds_##f
    DS(CreateShaderModule); DS(DestroyShaderModule); DS(CreateGraphicsPipelines);
    DS(DestroyPipeline); DS(BeginCommandBuffer); DS(ResetCommandBuffer); DS(CmdBindPipeline);
    DS(CmdDraw); DS(CmdDrawIndexed); DS(CmdDrawIndirect); DS(CmdDrawIndexedIndirect);
    DS(CmdDrawIndirectCountKHR); DS(CmdDrawIndexedIndirectCountKHR); DS(CmdSetDepthWriteEnable);
#undef DS
    if (!strcmp(n, "vkCmdSetDepthWriteEnableEXT"))
        return (PFN_vkVoidFunction)wsi_ds_CmdSetDepthWriteEnable;
    if (!strcmp(n, "vkCmdDrawIndirectCount"))
        return (PFN_vkVoidFunction)wsi_ds_CmdDrawIndirectCountKHR;
    if (!strcmp(n, "vkCmdDrawIndexedIndirectCount"))
        return (PFN_vkVoidFunction)wsi_ds_CmdDrawIndexedIndirectCountKHR;
    return NULL;
}
#endif
