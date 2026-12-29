// vk_desktop_texture_c.h - plain C interface to the BCn emulation (vk_desktop_texture.h).
// Include this from C code (e.g. vulkan_wsi_x11.h). The implementation lives in vkdt_impl.cpp.
#ifndef VK_DESKTOP_TEXTURE_C_H
#define VK_DESKTOP_TEXTURE_C_H

#include <vulkan/vulkan.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 if enabled (VKDT_DISABLE unset) and all decoder SPIR-V files exist in VKDT_SHADER_DIR. */
int      vkdtc_available(void);

/* format helpers / query patches */
int      vkdtc_is_bc(VkFormat f);
int      vkdtc_is_astc(VkFormat f);
int      vkdtc_astc_ldr(void);
int      vkdtc_astc_hdr(void);
void     vkdtc_set_caps(int astc_ldr, int astc_hdr);   /* call before any format query */
VkFormat vkdtc_native_format(VkFormat f);    /* format of an app VIEW (SRGB kept); UNDEFINED if unsupported */
VkFormat vkdtc_storage_format(VkFormat f);   /* format of the IMAGE (UNORM / RGBA16F); UNDEFINED if unsupported */
void     vkdtc_patch_features(VkPhysicalDeviceFeatures* f);
void     vkdtc_patch_format_props(VkFormat f, VkFormatProperties* p);

/* device lifetime (single device). gdpa must NOT return the BC hooks (use the layer chain / driver). */
VkResult vkdtc_device_create(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa);
void     vkdtc_device_destroy(void);

/* resources */
void     vkdtc_patch_buffer_ci(VkBufferCreateInfo* ci);
int      vkdtc_patch_image_ci(const VkImageCreateInfo* in, VkImageCreateInfo* out); /* 0 = unsupported format */
void     vkdtc_track_image(VkImage img, const VkImageCreateInfo* orig);
void     vkdtc_untrack_image(VkImage img);
int      vkdtc_has_image(VkImage img);
int      vkdtc_cpu_supported(VkImage img);
int      vkdtc_cpu_decode_region(VkImage img, const VkBufferImageCopy* region,
                                 const void* src, uint32_t src_row_texels, uint32_t src_image_texels,
                                 void* dst, uint32_t dst_row_texels, uint32_t dst_layer_stride_bytes);
int      vkdtc_patch_view_ci(const VkImageViewCreateInfo* in, VkImageViewCreateInfo* out,
                             VkImageViewUsageCreateInfo* usage);  /* 1 = emulated image, use *out */

/* commands: return 1 if handled, 0 -> forward the call to the driver */
int      vkdtc_copy_buffer_to_image(VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout layout,
                                    uint32_t n, const VkBufferImageCopy* regions);
int      vkdtc_copy_image_to_buffer(VkCommandBuffer cmd, VkImage src, VkImageLayout layout, VkBuffer dst,
                                    uint32_t n, const VkBufferImageCopy* regions);
void     vkdtc_cmd_reset(VkCommandBuffer cmd);
void     vkdtc_cmd_free(VkCommandBuffer cmd);

#ifdef __cplusplus
}
#endif
#endif
