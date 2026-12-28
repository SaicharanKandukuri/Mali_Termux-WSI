/* VK_KHR_synchronization2 on top of Vulkan 1.1 barriers, events and vkQueueSubmit.
 * Used only when the driver does not list the extension. VK_EMU_SYNC2=0 turns it off.
 * Limit: the new ATTACHMENT_OPTIMAL / READ_ONLY_OPTIMAL layouts are translated in barriers
 * only, not in render passes or descriptors.
 * Included by vulkan_wsi_x11.h; uses its g_c and g_real_gipa. */
#ifndef WSI_VK_SYNCHRONIZATION2_H
#define WSI_VK_SYNCHRONIZATION2_H

static int wsi_s2_emu = -1;      /* -1 unknown, 0 driver has it (or off), 1 emulate */
static int wsi_s2_timeline;      /* the app enabled VK_KHR_timeline_semaphore */

static int wsi_s2_probe(VkPhysicalDevice pd) {
    if (wsi_s2_emu >= 0) return wsi_s2_emu;
    const char* off = getenv("VK_EMU_SYNC2");
    if (off && off[0] == '0') return wsi_s2_emu = 0;
    PFN_vkEnumerateDeviceExtensionProperties en = (PFN_vkEnumerateDeviceExtensionProperties)
        g_real_gipa(g_c->inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!en || en(pd, NULL, &n, NULL)) return 0;
    VkExtensionProperties* p = malloc((n + 1) * sizeof *p);
    if (!p || en(pd, NULL, &n, p)) { free(p); return 0; }
    int has = 0;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(p[i].extensionName, "VK_KHR_synchronization2")) has = 1;
    free(p);
    return wsi_s2_emu = !has;
}

/* ---- mask and layout translation ---- */
static VkPipelineStageFlags wsi_s2_stage(uint64_t s) {
    VkPipelineStageFlags r = (VkPipelineStageFlags)(s & 0xffffffffull);
    uint64_t hi = s >> 32;
    if (hi & 0x0f) r |= VK_PIPELINE_STAGE_TRANSFER_BIT;        /* copy, resolve, blit, clear */
    if (hi & 0x30) r |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;    /* index, vertex attribute */
    if (hi & 0x40) r |= VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;    /* pre-rasterization */
    if (hi & ~0x7full) r |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    return r;
}

static VkAccessFlags wsi_s2_access(uint64_t a) {
    VkAccessFlags r = (VkAccessFlags)(a & 0xffffffffull);
    uint64_t hi = a >> 32;
    if (hi & 0x3) r |= VK_ACCESS_SHADER_READ_BIT;              /* sampled, storage read */
    if (hi & 0x4) r |= VK_ACCESS_SHADER_WRITE_BIT;             /* storage write */
    if (hi & ~0x7ull) r |= VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    return r;
}

static VkImageLayout wsi_s2_layout(VkImageLayout l, VkImageAspectFlags aspect) {
    int ds = (aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
    if ((int)l == 1000314000)    /* READ_ONLY_OPTIMAL */
        return ds ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                  : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if ((int)l == 1000314001)    /* ATTACHMENT_OPTIMAL */
        return ds ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                  : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    return l;
}

/* A VkDependencyInfo converted to the legacy arrays */
typedef struct {
    VkPipelineStageFlags src, dst;
    uint32_t nm, nb, ni;
    VkMemoryBarrier* m;
    VkBufferMemoryBarrier* b;
    VkImageMemoryBarrier* i;
} wsi_s2_dep;

static void wsi_s2_free(wsi_s2_dep* d) { free(d->m); free(d->b); free(d->i); }

/* Appends `in` to `d`, so several dependency infos can be merged */
static int wsi_s2_add(wsi_s2_dep* d, const VkDependencyInfoKHR* in) {
    void* t;
#define GROW(arr, cur, add) if (add) { \
        t = realloc(d->arr, ((size_t)(cur) + (add)) * sizeof *d->arr); \
        if (!t) return 0; d->arr = t; }
    GROW(m, d->nm, in->memoryBarrierCount)
    GROW(b, d->nb, in->bufferMemoryBarrierCount)
    GROW(i, d->ni, in->imageMemoryBarrierCount)
#undef GROW
#define STAGES(x) d->src |= wsi_s2_stage((x)->srcStageMask); d->dst |= wsi_s2_stage((x)->dstStageMask)
    for (uint32_t k = 0; k < in->memoryBarrierCount; k++) {
        const VkMemoryBarrier2KHR* s = &in->pMemoryBarriers[k];
        STAGES(s);
        d->m[d->nm++] = (VkMemoryBarrier){ VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
            wsi_s2_access(s->srcAccessMask), wsi_s2_access(s->dstAccessMask) };
    }
    for (uint32_t k = 0; k < in->bufferMemoryBarrierCount; k++) {
        const VkBufferMemoryBarrier2KHR* s = &in->pBufferMemoryBarriers[k];
        STAGES(s);
        d->b[d->nb++] = (VkBufferMemoryBarrier){ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, s->pNext,
            wsi_s2_access(s->srcAccessMask), wsi_s2_access(s->dstAccessMask),
            s->srcQueueFamilyIndex, s->dstQueueFamilyIndex, s->buffer, s->offset, s->size };
    }
    for (uint32_t k = 0; k < in->imageMemoryBarrierCount; k++) {
        const VkImageMemoryBarrier2KHR* s = &in->pImageMemoryBarriers[k];
        VkImageAspectFlags as = s->subresourceRange.aspectMask;
        STAGES(s);
        d->i[d->ni++] = (VkImageMemoryBarrier){ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, s->pNext,
            wsi_s2_access(s->srcAccessMask), wsi_s2_access(s->dstAccessMask),
            wsi_s2_layout(s->oldLayout, as), wsi_s2_layout(s->newLayout, as),
            s->srcQueueFamilyIndex, s->dstQueueFamilyIndex, s->image, s->subresourceRange };
    }
#undef STAGES
    return 1;
}

#define WSI_S2_SRC(x) ((x) ? (x) : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT)
#define WSI_S2_DST(x) ((x) ? (x) : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT)
#define WSI_S2_REAL(n) PFN_##n real = (PFN_##n)g_real_gipa(g_c->inst, #n)

static void VKAPI_CALL wsi_s2_CmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfoKHR* in) {
    WSI_S2_REAL(vkCmdPipelineBarrier);
    wsi_s2_dep d = {0};
    if (wsi_s2_add(&d, in))
        real(cb, WSI_S2_SRC(d.src), WSI_S2_DST(d.dst), in->dependencyFlags,
             d.nm, d.m, d.nb, d.b, d.ni, d.i);
    wsi_s2_free(&d);
}

static void VKAPI_CALL wsi_s2_CmdSetEvent2(VkCommandBuffer cb, VkEvent ev, const VkDependencyInfoKHR* in) {
    WSI_S2_REAL(vkCmdSetEvent);
    wsi_s2_dep d = {0};
    if (wsi_s2_add(&d, in)) real(cb, ev, WSI_S2_SRC(d.src));
    wsi_s2_free(&d);
}

static void VKAPI_CALL wsi_s2_CmdResetEvent2(VkCommandBuffer cb, VkEvent ev, VkPipelineStageFlags2KHR s) {
    WSI_S2_REAL(vkCmdResetEvent);
    real(cb, ev, WSI_S2_SRC(wsi_s2_stage(s)));
}

static void VKAPI_CALL wsi_s2_CmdWaitEvents2(VkCommandBuffer cb, uint32_t n, const VkEvent* ev,
        const VkDependencyInfoKHR* in) {
    WSI_S2_REAL(vkCmdWaitEvents);
    wsi_s2_dep d = {0};
    int ok = 1;
    for (uint32_t k = 0; k < n && ok; k++) ok = wsi_s2_add(&d, &in[k]);
    if (ok)
        real(cb, n, ev, WSI_S2_SRC(d.src), WSI_S2_DST(d.dst), d.nm, d.m, d.nb, d.b, d.ni, d.i);
    wsi_s2_free(&d);
}

static void VKAPI_CALL wsi_s2_CmdWriteTimestamp2(VkCommandBuffer cb, VkPipelineStageFlags2KHR s,
        VkQueryPool pool, uint32_t query) {
    WSI_S2_REAL(vkCmdWriteTimestamp);
    VkPipelineStageFlags f = WSI_S2_SRC(wsi_s2_stage(s));
    if (f & (f - 1)) f = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;   /* legacy call takes one stage */
    real(cb, (VkPipelineStageFlagBits)f, pool, query);
}

static VkResult VKAPI_CALL wsi_s2_QueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2KHR* in,
        VkFence fence) {
    WSI_S2_REAL(vkQueueSubmit);
    size_t nw = 0, nc = 0, ns = 0;
    for (uint32_t k = 0; k < n; k++) {
        nw += in[k].waitSemaphoreInfoCount;
        nc += in[k].commandBufferInfoCount;
        ns += in[k].signalSemaphoreInfoCount;
    }
    VkSubmitInfo* si = calloc(n + 1, sizeof *si);
    VkTimelineSemaphoreSubmitInfo* tl = calloc(n + 1, sizeof *tl);
    VkSemaphore* sem = calloc(nw + ns + 1, sizeof *sem);
    uint64_t* val = calloc(nw + ns + 1, sizeof *val);
    VkPipelineStageFlags* st = calloc(nw + 1, sizeof *st);
    VkCommandBuffer* cbs = calloc(nc + 1, sizeof *cbs);
    VkResult r = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (si && tl && sem && val && st && cbs) {
        size_t s = 0, w = 0, c = 0;
        for (uint32_t k = 0; k < n; k++) {
            const VkSubmitInfo2KHR* a = &in[k];
            si[k].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si[k].waitSemaphoreCount = a->waitSemaphoreInfoCount;
            si[k].pWaitSemaphores = sem + s;
            si[k].pWaitDstStageMask = st + w;
            tl[k].sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            tl[k].waitSemaphoreValueCount = a->waitSemaphoreInfoCount;
            tl[k].pWaitSemaphoreValues = val + s;
            for (uint32_t j = 0; j < a->waitSemaphoreInfoCount; j++, s++, w++) {
                sem[s] = a->pWaitSemaphoreInfos[j].semaphore;
                val[s] = a->pWaitSemaphoreInfos[j].value;
                st[w] = wsi_s2_stage(a->pWaitSemaphoreInfos[j].stageMask);
                if (!st[w]) st[w] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            }
            si[k].commandBufferCount = a->commandBufferInfoCount;
            si[k].pCommandBuffers = cbs + c;
            for (uint32_t j = 0; j < a->commandBufferInfoCount; j++)
                cbs[c++] = a->pCommandBufferInfos[j].commandBuffer;
            si[k].signalSemaphoreCount = a->signalSemaphoreInfoCount;
            si[k].pSignalSemaphores = sem + s;
            tl[k].signalSemaphoreValueCount = a->signalSemaphoreInfoCount;
            tl[k].pSignalSemaphoreValues = val + s;
            for (uint32_t j = 0; j < a->signalSemaphoreInfoCount; j++, s++) {
                sem[s] = a->pSignalSemaphoreInfos[j].semaphore;
                val[s] = a->pSignalSemaphoreInfos[j].value;
            }
            if (wsi_s2_timeline) si[k].pNext = &tl[k];
        }
        r = real(q, n, si, fence);
    }
    free(si); free(tl); free(sem); free(val); free(st); free(cbs);
    return r;
}

static PFN_vkVoidFunction wsi_s2_lookup(const char* n) {
    if (wsi_s2_emu != 1) return NULL;
#define S2(vk, fn) if (!strcmp(n, vk)) return (PFN_vkVoidFunction)fn
    S2("vkCmdPipelineBarrier2KHR", wsi_s2_CmdPipelineBarrier2);
    S2("vkCmdSetEvent2KHR",        wsi_s2_CmdSetEvent2);
    S2("vkCmdResetEvent2KHR",      wsi_s2_CmdResetEvent2);
    S2("vkCmdWaitEvents2KHR",      wsi_s2_CmdWaitEvents2);
    S2("vkCmdWriteTimestamp2KHR",  wsi_s2_CmdWriteTimestamp2);
    S2("vkQueueSubmit2KHR",        wsi_s2_QueueSubmit2);
#undef S2
    return NULL;
}
#endif
