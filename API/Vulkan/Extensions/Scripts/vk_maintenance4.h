/* VK_KHR_maintenance4 for drivers without it. VK_EMU_MAINT4=0 turns it off.
 * The GetDevice*MemoryRequirements calls create a temporary object and query it. */
#ifndef WSI_VK_MAINTENANCE4_H
#define WSI_VK_MAINTENANCE4_H
#include "vk_m4_spirv.h"

static int wsi_m4_on;
static PFN_vkVoidFunction wsi_dr_lookup(const char* n);
static PFN_vkVoidFunction wsi_bc_lookup(const char* n);

static int wsi_m4_can(VkPhysicalDevice pd) {
    const char* off = getenv("VK_EMU_MAINT4");
    if (off && off[0] == '0') return 0;
    PFN_vkEnumerateDeviceExtensionProperties real = (PFN_vkEnumerateDeviceExtensionProperties)
        g_real_gipa(g_c->inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!real || real(pd, NULL, &n, NULL)) return 0;
    VkExtensionProperties* x = malloc((n + 1) * sizeof *x);
    if (!x) return 0;
    int have = 0;
    real(pd, NULL, &n, x);
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(x[i].extensionName, "VK_KHR_maintenance4")) have = 1;
    free(x);
    return !have;
}

/* same chain the app's own create calls go through, so BC images report real sizes */
static PFN_vkVoidFunction m4_chain(const char* n) {
    PFN_vkVoidFunction f = wsi_dr_lookup(n);
    if (!f) f = wsi_bc_lookup(n);
    return f ? f : g_real_gipa(g_c->inst, n);
}
#define M4_FN(name) PFN_vk##name name = (PFN_vk##name)m4_chain("vk" #name)
#define M4_DRV(name) PFN_vk##name name = (PFN_vk##name)g_real_gipa(g_c->inst, "vk" #name)

static VkResult VKAPI_CALL wsi_m4_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo* ci,
        const VkAllocationCallbacks* a, VkShaderModule* out) {
    PFN_vkCreateShaderModule next = (PFN_vkCreateShaderModule)wsi_bc_lookup("vkCreateShaderModule");
    if (!next) next = (PFN_vkCreateShaderModule)g_real_gipa(g_c->inst, "vkCreateShaderModule");
    size_t len = 0;
    uint32_t* code = wsi_m4_rewrite(ci->pCode, ci->codeSize / 4, &len);
    VkShaderModuleCreateInfo c = *ci;
    if (code) { c.pCode = code; c.codeSize = len * 4; }
    VkResult r = next(d, &c, a, out);
    free(code);
    return r;
}

static void VKAPI_CALL wsi_m4_GetDeviceBufferMemoryRequirements(VkDevice d,
        const VkDeviceBufferMemoryRequirementsKHR* info, VkMemoryRequirements2* out) {
    M4_FN(CreateBuffer); M4_FN(DestroyBuffer); M4_DRV(GetBufferMemoryRequirements2);
    VkBuffer b = VK_NULL_HANDLE;
    if (CreateBuffer(d, info->pCreateInfo, NULL, &b)) {
        memset(&out->memoryRequirements, 0, sizeof out->memoryRequirements);
        return;
    }
    VkBufferMemoryRequirementsInfo2 i = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 };
    i.buffer = b;
    GetBufferMemoryRequirements2(d, &i, out);
    DestroyBuffer(d, b, NULL);
}

static void VKAPI_CALL wsi_m4_GetDeviceImageMemoryRequirements(VkDevice d,
        const VkDeviceImageMemoryRequirementsKHR* info, VkMemoryRequirements2* out) {
    M4_FN(CreateImage); M4_FN(DestroyImage); M4_DRV(GetImageMemoryRequirements2);
    VkImage img = VK_NULL_HANDLE;
    if (CreateImage(d, info->pCreateInfo, NULL, &img)) {
        memset(&out->memoryRequirements, 0, sizeof out->memoryRequirements);
        return;
    }
    VkImagePlaneMemoryRequirementsInfo plane = {
        VK_STRUCTURE_TYPE_IMAGE_PLANE_MEMORY_REQUIREMENTS_INFO, NULL, info->planeAspect };
    VkImageMemoryRequirementsInfo2 i = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2 };
    if (info->pCreateInfo->flags & VK_IMAGE_CREATE_DISJOINT_BIT) i.pNext = &plane;
    i.image = img;
    GetImageMemoryRequirements2(d, &i, out);
    DestroyImage(d, img, NULL);
}

static void VKAPI_CALL wsi_m4_GetDeviceImageSparseMemoryRequirements(VkDevice d,
        const VkDeviceImageMemoryRequirementsKHR* info, uint32_t* n,
        VkSparseImageMemoryRequirements2* out) {
    M4_FN(CreateImage); M4_FN(DestroyImage); M4_DRV(GetImageSparseMemoryRequirements2);
    VkImage img = VK_NULL_HANDLE;
    if (!(info->pCreateInfo->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) ||
        CreateImage(d, info->pCreateInfo, NULL, &img)) { *n = 0; return; }
    VkImageSparseMemoryRequirementsInfo2 i = {
        VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2, NULL, img };
    GetImageSparseMemoryRequirements2(d, &i, n, out);
    DestroyImage(d, img, NULL);
}
#undef M4_FN
#undef M4_DRV

static PFN_vkVoidFunction wsi_m4_lookup(const char* n) {
    if (!wsi_m4_on) return NULL;
    if (!strcmp(n, "vkCreateShaderModule")) return (PFN_vkVoidFunction)wsi_m4_CreateShaderModule;
#define M4(f) if (!strcmp(n, "vk" #f "KHR")) return (PFN_vkVoidFunction)wsi_m4_##f
    M4(GetDeviceBufferMemoryRequirements); M4(GetDeviceImageMemoryRequirements);
    M4(GetDeviceImageSparseMemoryRequirements);
#undef M4
    return NULL;
}
#endif
