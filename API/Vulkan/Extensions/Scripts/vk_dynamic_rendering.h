/* VK_KHR_dynamic_rendering on top of VkRenderPass + VkFramebuffer.
 * Used only when the driver lacks it AND the app enables it. VK_EMU_DYNRENDER=0 turns it off.
 * Not emulated: depth/stencil resolve. Suspend/resume becomes separate passes with load/store.
 * Calls the driver directly (not through Vulkan layers).
 * Needs vk_synchronization2.h (wsi_s2_layout) and g_c / g_real_gipa. */
#ifndef WSI_VK_DYNAMIC_RENDERING_H
#define WSI_VK_DYNAMIC_RENDERING_H

#define DR_COLORS 8

static PFN_vkVoidFunction wsi_bc_lookup(const char* n);
static int wsi_dr_emu = -1;   /* -1 unknown, 0 driver has it (or off), 1 can emulate */
static int wsi_dr_on;         /* the app enabled it on a device */
static pthread_mutex_t dr_mu = PTHREAD_MUTEX_INITIALIZER;

static int wsi_dr_probe(VkPhysicalDevice pd) {
    if (wsi_dr_emu >= 0) return wsi_dr_emu;
    const char* off = getenv("VK_EMU_DYNRENDER");
    if (off && off[0] == '0') return wsi_dr_emu = 0;
    PFN_vkEnumerateDeviceExtensionProperties en = (PFN_vkEnumerateDeviceExtensionProperties)
        g_real_gipa(g_c->inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!en || en(pd, NULL, &n, NULL)) return 0;
    VkExtensionProperties* p = malloc((n + 1) * sizeof *p);
    if (!p || en(pd, NULL, &n, p)) { free(p); return 0; }
    int has = 0;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(p[i].extensionName, "VK_KHR_dynamic_rendering")) has = 1;
    free(p);
    return wsi_dr_emu = !has;
}

/* next in line: the BC emulation hook if active, else the driver */
static PFN_vkVoidFunction dr_next(const char* n) {
    PFN_vkVoidFunction f = wsi_bc_lookup(n);
    return f ? f : g_real_gipa(g_c->inst, n);
}
#define DR_NEXT(n) PFN_##n next = (PFN_##n)dr_next(#n)

/* ---- small hash map, caller holds dr_mu ---- */
typedef struct dr_node { uint64_t key; void* val; struct dr_node* next; } dr_node;
typedef struct { dr_node* b[256]; } dr_map;
static dr_map dr_images, dr_views, dr_cmds;

static dr_node** dr_slot(dr_map* m, uint64_t k) {
    dr_node** p = &m->b[(k ^ (k >> 8) ^ (k >> 16)) & 255];
    while (*p && (*p)->key != k) p = &(*p)->next;
    return p;
}
static void* dr_get(dr_map* m, uint64_t k) { dr_node* n = *dr_slot(m, k); return n ? n->val : NULL; }
static void dr_del(dr_map* m, uint64_t k) {
    dr_node** p = dr_slot(m, k);
    dr_node* n = *p;
    if (n) { *p = n->next; free(n->val); free(n); }
}
static void dr_put(dr_map* m, uint64_t k, void* val) {
    dr_del(m, k);
    dr_node* n = calloc(1, sizeof *n);
    if (!n || !val) { free(n); free(val); return; }
    n->key = k; n->val = val;
    *dr_slot(m, k) = n;
}
#define DR_KEY(h) ((uint64_t)(uintptr_t)(h))

typedef struct { VkFormat fmt; VkSampleCountFlagBits samples; } dr_view;
typedef struct { VkDevice dev; VkCommandPool pool; VkFramebuffer* fb; uint32_t n, cap; } dr_cmd;

/* ---- render pass cache ---- */
typedef struct { VkFormat fmt; VkAttachmentLoadOp load, sload; VkAttachmentStoreOp store, sstore;
                 VkImageLayout layout, rlayout; int resolve; } dr_att;
typedef struct { VkDevice dev; uint32_t ncolor, viewMask; VkSampleCountFlagBits samples;
                 dr_att color[DR_COLORS], ds; } dr_key;
typedef struct dr_rp { dr_key k; VkRenderPass rp; struct dr_rp* next; } dr_rp;
static dr_rp* dr_passes;

static VkRenderPass dr_renderpass(const dr_key* k) {
    pthread_mutex_lock(&dr_mu);
    for (dr_rp* r = dr_passes; r; r = r->next)
        if (!memcmp(&r->k, k, sizeof *k)) { pthread_mutex_unlock(&dr_mu); return r->rp; }

    VkAttachmentDescription at[2 * DR_COLORS + 1];
    VkAttachmentReference cref[DR_COLORS], rref[DR_COLORS], dref;
    uint32_t n = 0;
    int resolve = 0;
    for (uint32_t i = 0; i < k->ncolor; i++) {
        const dr_att* c = &k->color[i];
        cref[i] = rref[i] = (VkAttachmentReference){ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED };
        if (!c->fmt) continue;
        cref[i] = (VkAttachmentReference){ n, c->layout };
        at[n++] = (VkAttachmentDescription){ 0, c->fmt, k->samples, c->load, c->store,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, c->layout, c->layout };
    }
    for (uint32_t i = 0; i < k->ncolor; i++) {
        const dr_att* c = &k->color[i];
        if (!c->fmt || !c->resolve) continue;
        resolve = 1;
        rref[i] = (VkAttachmentReference){ n, c->rlayout };
        at[n++] = (VkAttachmentDescription){ 0, c->fmt, VK_SAMPLE_COUNT_1_BIT,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
            c->rlayout, c->rlayout };
    }
    VkSubpassDescription sp = {0};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = k->ncolor;
    sp.pColorAttachments = cref;
    if (resolve) sp.pResolveAttachments = rref;
    if (k->ds.fmt) {
        dref = (VkAttachmentReference){ n, k->ds.layout };
        at[n++] = (VkAttachmentDescription){ 0, k->ds.fmt, k->samples, k->ds.load, k->ds.store,
            k->ds.sload, k->ds.sstore, k->ds.layout, k->ds.layout };
        sp.pDepthStencilAttachment = &dref;
    }
    VkRenderPassMultiviewCreateInfo mv = { VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO };
    mv.subpassCount = 1;
    mv.pViewMasks = &k->viewMask;
    VkRenderPassCreateInfo ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    if (k->viewMask) ci.pNext = &mv;
    ci.attachmentCount = n;
    ci.pAttachments = at;
    ci.subpassCount = 1;
    ci.pSubpasses = &sp;

    VkRenderPass rp = VK_NULL_HANDLE;
    PFN_vkCreateRenderPass create = (PFN_vkCreateRenderPass)g_real_gipa(g_c->inst, "vkCreateRenderPass");
    dr_rp* r = calloc(1, sizeof *r);
    if (r && !create(k->dev, &ci, NULL, &rp)) {
        r->k = *k; r->rp = rp; r->next = dr_passes; dr_passes = r;
    } else {
        fprintf(stderr, "vulkan_error:: dynamic_rendering: vkCreateRenderPass failed\n");
        free(r);
        rp = VK_NULL_HANDLE;
    }
    pthread_mutex_unlock(&dr_mu);
    return rp;
}

/* Key for pipelines and secondaries: only formats and samples matter for compatibility */
static void dr_format_key(dr_key* k, VkDevice dev, uint32_t nc, const VkFormat* cf,
        VkFormat depth, VkFormat stencil, uint32_t viewMask, VkSampleCountFlagBits samples) {
    memset(k, 0, sizeof *k);
    k->dev = dev;
    k->ncolor = nc < DR_COLORS ? nc : DR_COLORS;
    k->viewMask = viewMask;
    k->samples = samples ? samples : VK_SAMPLE_COUNT_1_BIT;
    for (uint32_t i = 0; i < k->ncolor; i++) {
        k->color[i].fmt = cf ? cf[i] : VK_FORMAT_UNDEFINED;
        k->color[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    k->ds.fmt = depth ? depth : stencil;
    k->ds.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
}

/* ---- object tracking ---- */
static VkResult VKAPI_CALL wsi_dr_CreateImage(VkDevice d, const VkImageCreateInfo* ci,
        const VkAllocationCallbacks* a, VkImage* out) {
    DR_NEXT(vkCreateImage);
    VkResult r = next(d, ci, a, out);
    if (!r) {
        VkSampleCountFlagBits* s = malloc(sizeof *s);
        if (s) *s = ci->samples;
        pthread_mutex_lock(&dr_mu);
        dr_put(&dr_images, DR_KEY(*out), s);
        pthread_mutex_unlock(&dr_mu);
    }
    return r;
}
static void VKAPI_CALL wsi_dr_DestroyImage(VkDevice d, VkImage img, const VkAllocationCallbacks* a) {
    DR_NEXT(vkDestroyImage);
    pthread_mutex_lock(&dr_mu);
    dr_del(&dr_images, DR_KEY(img));
    pthread_mutex_unlock(&dr_mu);
    next(d, img, a);
}
static VkResult VKAPI_CALL wsi_dr_CreateImageView(VkDevice d, const VkImageViewCreateInfo* ci,
        const VkAllocationCallbacks* a, VkImageView* out) {
    DR_NEXT(vkCreateImageView);
    VkResult r = next(d, ci, a, out);
    if (!r) {
        dr_view* v = malloc(sizeof *v);
        pthread_mutex_lock(&dr_mu);
        VkSampleCountFlagBits* s = dr_get(&dr_images, DR_KEY(ci->image));
        if (v) { v->fmt = ci->format; v->samples = s ? *s : VK_SAMPLE_COUNT_1_BIT; }
        dr_put(&dr_views, DR_KEY(*out), v);
        pthread_mutex_unlock(&dr_mu);
    }
    return r;
}
static void VKAPI_CALL wsi_dr_DestroyImageView(VkDevice d, VkImageView view, const VkAllocationCallbacks* a) {
    DR_NEXT(vkDestroyImageView);
    pthread_mutex_lock(&dr_mu);
    dr_del(&dr_views, DR_KEY(view));
    pthread_mutex_unlock(&dr_mu);
    next(d, view, a);
}

/* caller holds dr_mu */
static void dr_drop_fbs(dr_cmd* c) {
    PFN_vkDestroyFramebuffer destroy = (PFN_vkDestroyFramebuffer)g_real_gipa(g_c->inst, "vkDestroyFramebuffer");
    for (uint32_t i = 0; i < c->n; i++) destroy(c->dev, c->fb[i], NULL);
    free(c->fb);
    c->fb = NULL;
    c->n = c->cap = 0;
}
static void dr_forget_cmds(VkDevice dev, VkCommandPool pool) {   /* pool 0 = whole device */
    for (int i = 0; i < 256; i++)
        for (dr_node** p = &dr_cmds.b[i]; *p; ) {
            dr_cmd* c = (*p)->val;
            if (c->dev == dev && (!pool || c->pool == pool)) {
                dr_node* n = *p;
                dr_drop_fbs(c);
                *p = n->next; free(c); free(n);
            } else p = &(*p)->next;
        }
}

static VkResult VKAPI_CALL wsi_dr_AllocateCommandBuffers(VkDevice d,
        const VkCommandBufferAllocateInfo* ai, VkCommandBuffer* out) {
    DR_NEXT(vkAllocateCommandBuffers);
    VkResult r = next(d, ai, out);
    if (!r) {
        pthread_mutex_lock(&dr_mu);
        for (uint32_t i = 0; i < ai->commandBufferCount; i++) {
            dr_cmd* c = calloc(1, sizeof *c);
            if (c) { c->dev = d; c->pool = ai->commandPool; }
            dr_put(&dr_cmds, DR_KEY(out[i]), c);
        }
        pthread_mutex_unlock(&dr_mu);
    }
    return r;
}
static void VKAPI_CALL wsi_dr_FreeCommandBuffers(VkDevice d, VkCommandPool pool, uint32_t n,
        const VkCommandBuffer* cbs) {
    DR_NEXT(vkFreeCommandBuffers);
    pthread_mutex_lock(&dr_mu);
    for (uint32_t i = 0; i < n; i++) {
        dr_cmd* c = dr_get(&dr_cmds, DR_KEY(cbs[i]));
        if (c) { dr_drop_fbs(c); dr_del(&dr_cmds, DR_KEY(cbs[i])); }
    }
    pthread_mutex_unlock(&dr_mu);
    next(d, pool, n, cbs);
}
static void VKAPI_CALL wsi_dr_DestroyCommandPool(VkDevice d, VkCommandPool pool,
        const VkAllocationCallbacks* a) {
    DR_NEXT(vkDestroyCommandPool);
    if (pool) {
        pthread_mutex_lock(&dr_mu);
        dr_forget_cmds(d, pool);
        pthread_mutex_unlock(&dr_mu);
    }
    next(d, pool, a);
}

static VkResult VKAPI_CALL wsi_dr_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) {
    DR_NEXT(vkBeginCommandBuffer);
    pthread_mutex_lock(&dr_mu);
    dr_cmd* c = dr_get(&dr_cmds, DR_KEY(cb));
    VkDevice dev = c ? c->dev : VK_NULL_HANDLE;
    if (c) dr_drop_fbs(c);
    pthread_mutex_unlock(&dr_mu);

    VkCommandBufferBeginInfo b2 = *bi;
    VkCommandBufferInheritanceInfo inh;
    if (dev && (bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) &&
        bi->pInheritanceInfo && !bi->pInheritanceInfo->renderPass) {
        for (const VkBaseInStructure* p = bi->pInheritanceInfo->pNext; p; p = p->pNext) {
            if (p->sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO_KHR) continue;
            const VkCommandBufferInheritanceRenderingInfoKHR* ri = (const void*)p;
            dr_key k;
            dr_format_key(&k, dev, ri->colorAttachmentCount, ri->pColorAttachmentFormats,
                ri->depthAttachmentFormat, ri->stencilAttachmentFormat, ri->viewMask,
                ri->rasterizationSamples);
            inh = *bi->pInheritanceInfo;
            inh.renderPass = dr_renderpass(&k);
            inh.subpass = 0;
            inh.framebuffer = VK_NULL_HANDLE;
            b2.pInheritanceInfo = &inh;
        }
    }
    return next(cb, &b2);
}

static VkResult VKAPI_CALL wsi_dr_CreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n,
        const VkGraphicsPipelineCreateInfo* in, const VkAllocationCallbacks* a, VkPipeline* out) {
    DR_NEXT(vkCreateGraphicsPipelines);
    VkGraphicsPipelineCreateInfo* ci = malloc((n + 1) * sizeof *ci);
    if (!ci) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memcpy(ci, in, n * sizeof *ci);
    for (uint32_t i = 0; i < n; i++) {
        if (ci[i].renderPass) continue;
        const VkPipelineRenderingCreateInfoKHR* ri = NULL;
        for (const VkBaseInStructure* p = ci[i].pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR) ri = (const void*)p;
        int discard = ci[i].pRasterizationState && ci[i].pRasterizationState->rasterizerDiscardEnable;
        VkSampleCountFlagBits s = (!discard && ci[i].pMultisampleState)
            ? ci[i].pMultisampleState->rasterizationSamples : VK_SAMPLE_COUNT_1_BIT;
        dr_key k;
        dr_format_key(&k, d, ri ? ri->colorAttachmentCount : 0, ri ? ri->pColorAttachmentFormats : NULL,
            ri ? ri->depthAttachmentFormat : VK_FORMAT_UNDEFINED,
            ri ? ri->stencilAttachmentFormat : VK_FORMAT_UNDEFINED, ri ? ri->viewMask : 0, s);
        ci[i].renderPass = dr_renderpass(&k);
        ci[i].subpass = 0;
    }
    VkResult r = next(d, cache, n, ci, a, out);
    free(ci);
    return r;
}

/* ---- begin / end ---- */
static VkAttachmentLoadOp dr_load(VkAttachmentLoadOp o) {
    return (int)o > 2 ? VK_ATTACHMENT_LOAD_OP_LOAD : o;       /* LOAD_OP_NONE */
}
static VkAttachmentStoreOp dr_store(VkAttachmentStoreOp o) {
    return (int)o > 1 ? VK_ATTACHMENT_STORE_OP_STORE : o;     /* STORE_OP_NONE */
}

static void VKAPI_CALL wsi_dr_CmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfoKHR* ri) {
    pthread_mutex_lock(&dr_mu);
    dr_cmd* c = dr_get(&dr_cmds, DR_KEY(cb));
    if (!c) {
        pthread_mutex_unlock(&dr_mu);
        fprintf(stderr, "vulkan_error:: dynamic_rendering: unknown command buffer\n");
        return;
    }
    dr_key k;
    memset(&k, 0, sizeof k);
    k.dev = c->dev;
    k.ncolor = ri->colorAttachmentCount < DR_COLORS ? ri->colorAttachmentCount : DR_COLORS;
    k.viewMask = ri->viewMask;
    k.samples = VK_SAMPLE_COUNT_1_BIT;
    int resume = ri->flags & VK_RENDERING_RESUMING_BIT_KHR;
    int suspend = ri->flags & VK_RENDERING_SUSPENDING_BIT_KHR;

    VkImageView views[2 * DR_COLORS + 1], res[DR_COLORS];
    VkClearValue clear[2 * DR_COLORS + 1];
    memset(clear, 0, sizeof clear);
    uint32_t n = 0, nres = 0;
    for (uint32_t i = 0; i < k.ncolor; i++) {
        const VkRenderingAttachmentInfoKHR* a = &ri->pColorAttachments[i];
        dr_view* v = a->imageView ? dr_get(&dr_views, DR_KEY(a->imageView)) : NULL;
        if (!v) continue;
        dr_att* t = &k.color[i];
        k.samples = v->samples;
        t->fmt = v->fmt;
        t->load = resume ? VK_ATTACHMENT_LOAD_OP_LOAD : dr_load(a->loadOp);
        t->store = suspend ? VK_ATTACHMENT_STORE_OP_STORE : dr_store(a->storeOp);
        t->layout = wsi_s2_layout(a->imageLayout, VK_IMAGE_ASPECT_COLOR_BIT);
        clear[n] = a->clearValue;
        views[n++] = a->imageView;
        if (a->resolveMode && a->resolveImageView) {
            t->resolve = 1;
            t->rlayout = wsi_s2_layout(a->resolveImageLayout, VK_IMAGE_ASPECT_COLOR_BIT);
            res[nres++] = a->resolveImageView;
        }
    }
    for (uint32_t i = 0; i < nres; i++) views[n++] = res[i];

    const VkRenderingAttachmentInfoKHR* dp = ri->pDepthAttachment;
    const VkRenderingAttachmentInfoKHR* sp = ri->pStencilAttachment;
    if (dp && !dp->imageView) dp = NULL;
    if (sp && !sp->imageView) sp = NULL;
    const VkRenderingAttachmentInfoKHR* any = dp ? dp : sp;
    dr_view* dv = any ? dr_get(&dr_views, DR_KEY(any->imageView)) : NULL;
    if (dv) {
        k.samples = dv->samples;
        k.ds.fmt = dv->fmt;
        /* an aspect the app did not attach must keep its contents */
        k.ds.load   = (resume || !dp) ? VK_ATTACHMENT_LOAD_OP_LOAD : dr_load(dp->loadOp);
        k.ds.store  = (suspend || !dp) ? VK_ATTACHMENT_STORE_OP_STORE : dr_store(dp->storeOp);
        k.ds.sload  = (resume || !sp) ? VK_ATTACHMENT_LOAD_OP_LOAD : dr_load(sp->loadOp);
        k.ds.sstore = (suspend || !sp) ? VK_ATTACHMENT_STORE_OP_STORE : dr_store(sp->storeOp);
        k.ds.layout = wsi_s2_layout(any->imageLayout, VK_IMAGE_ASPECT_DEPTH_BIT);
        if (dp) clear[n].depthStencil.depth = dp->clearValue.depthStencil.depth;
        if (sp) clear[n].depthStencil.stencil = sp->clearValue.depthStencil.stencil;
        views[n++] = any->imageView;
    }
    VkDevice dev = c->dev;
    pthread_mutex_unlock(&dr_mu);

    VkRenderPass rp = dr_renderpass(&k);
    if (!rp) return;
    VkFramebufferCreateInfo fci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fci.renderPass = rp;
    fci.attachmentCount = n;
    fci.pAttachments = views;
    fci.width = (uint32_t)ri->renderArea.offset.x + ri->renderArea.extent.width;
    fci.height = (uint32_t)ri->renderArea.offset.y + ri->renderArea.extent.height;
    fci.layers = ri->viewMask ? 1 : ri->layerCount;
    PFN_vkCreateFramebuffer mk = (PFN_vkCreateFramebuffer)g_real_gipa(g_c->inst, "vkCreateFramebuffer");
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (mk(dev, &fci, NULL, &fb)) {
        fprintf(stderr, "vulkan_error:: dynamic_rendering: vkCreateFramebuffer failed\n");
        return;
    }
    pthread_mutex_lock(&dr_mu);
    c = dr_get(&dr_cmds, DR_KEY(cb));
    if (c && c->n == c->cap) {
        VkFramebuffer* t = realloc(c->fb, (c->cap + 8) * sizeof *t);
        if (t) { c->fb = t; c->cap += 8; }
    }
    if (c && c->n < c->cap) c->fb[c->n++] = fb;
    pthread_mutex_unlock(&dr_mu);

    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = rp;
    bi.framebuffer = fb;
    bi.renderArea = ri->renderArea;
    bi.clearValueCount = n;
    bi.pClearValues = clear;
    PFN_vkCmdBeginRenderPass begin = (PFN_vkCmdBeginRenderPass)g_real_gipa(g_c->inst, "vkCmdBeginRenderPass");
    begin(cb, &bi, (ri->flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT_KHR)
        ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS : VK_SUBPASS_CONTENTS_INLINE);
}

static void VKAPI_CALL wsi_dr_CmdEndRendering(VkCommandBuffer cb) {
    PFN_vkCmdEndRenderPass end = (PFN_vkCmdEndRenderPass)g_real_gipa(g_c->inst, "vkCmdEndRenderPass");
    end(cb);
}

static void VKAPI_CALL wsi_dr_DestroyDevice(VkDevice d, const VkAllocationCallbacks* a) {
    DR_NEXT(vkDestroyDevice);
    if (d) {
        PFN_vkDestroyRenderPass drop = (PFN_vkDestroyRenderPass)g_real_gipa(g_c->inst, "vkDestroyRenderPass");
        pthread_mutex_lock(&dr_mu);
        dr_forget_cmds(d, VK_NULL_HANDLE);
        for (dr_rp** p = &dr_passes; *p; ) {
            dr_rp* r = *p;
            if (r->k.dev == d) { drop(d, r->rp, NULL); *p = r->next; free(r); }
            else p = &r->next;
        }
        pthread_mutex_unlock(&dr_mu);
    }
    next(d, a);
}

static PFN_vkVoidFunction wsi_dr_lookup(const char* n) {
    { PFN_vkVoidFunction m = wsi_m4_lookup(n); if (m) return m; }
    if (!wsi_dr_on) return NULL;
#define DR(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)wsi_dr_##f
    DR(CreateImage); DR(DestroyImage); DR(CreateImageView); DR(DestroyImageView);
    DR(AllocateCommandBuffers); DR(FreeCommandBuffers); DR(DestroyCommandPool);
    DR(BeginCommandBuffer); DR(CreateGraphicsPipelines); DR(DestroyDevice);
#undef DR
    if (!strcmp(n, "vkCmdBeginRenderingKHR")) return (PFN_vkVoidFunction)wsi_dr_CmdBeginRendering;
    if (!strcmp(n, "vkCmdEndRenderingKHR"))   return (PFN_vkVoidFunction)wsi_dr_CmdEndRendering;
    return NULL;
}
#endif
