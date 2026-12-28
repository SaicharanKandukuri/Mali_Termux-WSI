/* PARTIAL logicOp through fixed-function blending. Opt-in: VK_EMU_LOGICOP=1.
 * Supported: CLEAR AND AND_REVERSE COPY AND_INVERTED NO_OP XOR OR, on UNORM
 * attachments. Exact only when source and destination channels are 0 or 1.
 * Other ops and integer formats are drawn as COPY, with a message.
 * Float and sRGB attachments ignore logicOp, as the spec requires. */
#ifndef WSI_VK_LOGICOP_H
#define WSI_VK_LOGICOP_H

static int wsi_lo_on;
typedef struct lo_rp { VkRenderPass rp; uint32_t ns; uint32_t (*nc)[1]; VkFormat (*fmt)[8];
                       struct lo_rp* next; } lo_rp;
static lo_rp* lo_passes;
static pthread_mutex_t lo_mu = PTHREAD_MUTEX_INITIALIZER;

static int wsi_lo_can(VkPhysicalDevice pd) {
    const char* e = getenv("VK_EMU_LOGICOP");
    if (!e || e[0] != '1') return 0;
    PFN_vkGetPhysicalDeviceFeatures get = (PFN_vkGetPhysicalDeviceFeatures)
        g_real_gipa(g_c->inst, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures f = {0};
    if (get) get(pd, &f);
    return !f.logicOp;
}
static PFN_vkVoidFunction lo_next(const char* n) {
    PFN_vkVoidFunction f = wsi_fm_lookup(n);
    if (!f) f = wsi_cd_lookup(n);
    if (!f) f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    return f ? f : g_real_gipa(g_c->inst, n);
}

/* remember the color formats of every subpass */
#define LO_TRACK(CI)                                                                   \
    lo_rp* r = calloc(1, sizeof *r);                                                   \
    if (r) {                                                                           \
        r->rp = *out; r->ns = (CI)->subpassCount;                                      \
        r->nc = calloc(r->ns, sizeof *r->nc); r->fmt = calloc(r->ns, sizeof *r->fmt);  \
    }                                                                                  \
    if (r && r->nc && r->fmt) {                                                        \
        for (uint32_t s = 0; s < r->ns; s++) {                                         \
            uint32_t n = (CI)->pSubpasses[s].colorAttachmentCount;                     \
            r->nc[s][0] = n > 8 ? 8 : n;                                               \
            for (uint32_t i = 0; i < r->nc[s][0]; i++) {                               \
                uint32_t a = (CI)->pSubpasses[s].pColorAttachments[i].attachment;      \
                if (a != VK_ATTACHMENT_UNUSED) r->fmt[s][i] = (CI)->pAttachments[a].format; \
            }                                                                          \
        }                                                                              \
        pthread_mutex_lock(&lo_mu); r->next = lo_passes; lo_passes = r;                \
        pthread_mutex_unlock(&lo_mu);                                                  \
    } else if (r) { free(r->nc); free(r->fmt); free(r); }

static VkResult VKAPI_CALL wsi_lo_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo* ci,
        const VkAllocationCallbacks* a, VkRenderPass* out) {
    PFN_vkCreateRenderPass next = (PFN_vkCreateRenderPass)lo_next("vkCreateRenderPass");
    VkResult res = next(d, ci, a, out);
    if (!res) { LO_TRACK(ci) }
    return res;
}
static VkResult VKAPI_CALL wsi_lo_CreateRenderPass2KHR(VkDevice d, const VkRenderPassCreateInfo2KHR* ci,
        const VkAllocationCallbacks* a, VkRenderPass* out) {
    PFN_vkCreateRenderPass2KHR next = (PFN_vkCreateRenderPass2KHR)lo_next("vkCreateRenderPass2KHR");
    VkResult res = next(d, ci, a, out);
    if (!res) { LO_TRACK(ci) }
    return res;
}
static void VKAPI_CALL wsi_lo_DestroyRenderPass(VkDevice d, VkRenderPass rp, const VkAllocationCallbacks* a) {
    PFN_vkDestroyRenderPass next = (PFN_vkDestroyRenderPass)lo_next("vkDestroyRenderPass");
    pthread_mutex_lock(&lo_mu);
    for (lo_rp** p = &lo_passes; *p; p = &(*p)->next)
        if ((*p)->rp == rp) {
            lo_rp* r = *p;
            *p = r->next; free(r->nc); free(r->fmt); free(r);
            break;
        }
    pthread_mutex_unlock(&lo_mu);
    next(d, rp, a);
}

/* 1 = UNORM, 0 = float or sRGB (logicOp ignored), -1 = integer or unknown */
static int lo_class(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
    case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return 1;
    case VK_FORMAT_R8_SRGB: case VK_FORMAT_R8G8_SRGB: case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return 0;
    default: return -1;
    }
}

static int lo_factors(VkLogicOp op, VkBlendFactor* s, VkBlendFactor* d) {
#define F(o, a, b) case o: *s = VK_BLEND_FACTOR_##a; *d = VK_BLEND_FACTOR_##b; return 1
    switch (op) {
    F(VK_LOGIC_OP_CLEAR,        ZERO,                ZERO);
    F(VK_LOGIC_OP_AND,          DST_COLOR,           ZERO);
    F(VK_LOGIC_OP_AND_REVERSE,  ONE_MINUS_DST_COLOR, ZERO);
    F(VK_LOGIC_OP_COPY,         ONE,                 ZERO);
    F(VK_LOGIC_OP_AND_INVERTED, ZERO,                ONE_MINUS_SRC_COLOR);
    F(VK_LOGIC_OP_NO_OP,        ZERO,                ONE);
    F(VK_LOGIC_OP_XOR,          ONE_MINUS_DST_COLOR, ONE_MINUS_SRC_COLOR);
    F(VK_LOGIC_OP_OR,           ONE,                 ONE_MINUS_SRC_COLOR);
    default: return 0;
    }
#undef F
}

static VkResult VKAPI_CALL wsi_lo_CreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n,
        const VkGraphicsPipelineCreateInfo* in, const VkAllocationCallbacks* a, VkPipeline* out) {
    PFN_vkCreateGraphicsPipelines next =
        (PFN_vkCreateGraphicsPipelines)lo_next("vkCreateGraphicsPipelines");
    typedef struct { VkPipelineColorBlendStateCreateInfo cb;
                     VkPipelineColorBlendAttachmentState at[8]; } lo_tmp;
    VkGraphicsPipelineCreateInfo* ci = malloc((n + 1) * sizeof *ci);
    lo_tmp* t = calloc(n + 1, sizeof *t);
    if (!ci || !t) { free(ci); free(t); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    memcpy(ci, in, n * sizeof *ci);
    for (uint32_t i = 0; i < n; i++) {
        /* pColorBlendState may be garbage when rasterization is off */
        if (ci[i].pRasterizationState && ci[i].pRasterizationState->rasterizerDiscardEnable) continue;
        const VkPipelineColorBlendStateCreateInfo* cb = ci[i].pColorBlendState;
        if (!cb || !cb->logicOpEnable) continue;
        VkFormat fmt[8] = {0};
        if (ci[i].renderPass) {
            pthread_mutex_lock(&lo_mu);
            for (lo_rp* r = lo_passes; r; r = r->next)
                if (r->rp == ci[i].renderPass && ci[i].subpass < r->ns) {
                    memcpy(fmt, r->fmt[ci[i].subpass], sizeof fmt);
                    break;
                }
            pthread_mutex_unlock(&lo_mu);
        } else {
            for (const VkBaseInStructure* p = ci[i].pNext; p; p = p->pNext)
                if (p->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR) {
                    const VkPipelineRenderingCreateInfoKHR* ri = (const void*)p;
                    for (uint32_t k = 0; k < ri->colorAttachmentCount && k < 8; k++)
                        fmt[k] = ri->pColorAttachmentFormats[k];
                }
        }
        t[i].cb = *cb;
        t[i].cb.logicOpEnable = VK_FALSE;
        uint32_t na = cb->attachmentCount > 8 ? 8 : cb->attachmentCount;
        for (uint32_t k = 0; k < na; k++) {
            VkPipelineColorBlendAttachmentState* s = &t[i].at[k];
            *s = cb->pAttachments[k];
            s->blendEnable = VK_FALSE;        /* logicOp replaces blending */
            int cls = lo_class(fmt[k]);
            VkBlendFactor sf, df;
            if (cls == 0 || fmt[k] == VK_FORMAT_UNDEFINED) continue;
            if (cls < 0 || !lo_factors(cb->logicOp, &sf, &df)) {
                fprintf(stderr, "vulkan_error:: logicOp %d on format %d not emulated, drawn as COPY\n",
                        (int)cb->logicOp, (int)fmt[k]);
                continue;
            }
            if (cb->logicOp == VK_LOGIC_OP_COPY) continue;
            s->blendEnable = VK_TRUE;
            s->srcColorBlendFactor = s->srcAlphaBlendFactor = sf;
            s->dstColorBlendFactor = s->dstAlphaBlendFactor = df;
            s->colorBlendOp = s->alphaBlendOp = VK_BLEND_OP_ADD;
        }
        t[i].cb.attachmentCount = na;
        t[i].cb.pAttachments = t[i].at;
        ci[i].pColorBlendState = &t[i].cb;
    }
    VkResult r = next(d, cache, n, ci, a, out);
    free(t);
    free(ci);
    return r;
}

static PFN_vkVoidFunction wsi_lo_lookup(const char* n) {
    if (!wsi_lo_on) return NULL;
#define LO(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)wsi_lo_##f
    LO(CreateRenderPass); LO(CreateRenderPass2KHR); LO(DestroyRenderPass); LO(CreateGraphicsPipelines);
#undef LO
    return NULL;
}
#endif
