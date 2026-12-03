#pragma once
#include "rhi/context.hpp"
#include <vector>

namespace vf {

struct Buffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct Image3D {
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkExtent3D extent {};
    VkFormat format = VK_FORMAT_UNDEFINED;
};

Buffer makeBuffer(const Context& ctx, VkDeviceSize size, VkBufferUsageFlags usage,
                  VmaMemoryUsage memUsage, bool persistentlyMapped);
void destroyBuffer(const Context& ctx, Buffer& b);

Image3D makeImage3D(const Context& ctx, uint32_t w, uint32_t h, uint32_t d,
                     VkFormat format, VkImageUsageFlags usage);
void destroyImage3D(const Context& ctx, Image3D& im);
// 2D variant (single-layer, depth=1) for compute storage images that the
// shaders declare as `image2D` (avoids binding a 3D view to a 2D descriptor).
// `aspect` selects the view aspect (COLOR for colour/storage targets, DEPTH
// for depth attachments); defaults to colour so existing callers are uneffected.
Image3D makeImage2D(const Context& ctx, uint32_t w, uint32_t h,
                     VkFormat format, VkImageUsageFlags usage,
                     VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
// 2D texture array (layers in `d`) with a mip chain, for sampler2DArray.
// `mipLevels` > 1 requires TRANSFER_SRC in `usage` if the caller blits the
// chain on-device. View type is VK_IMAGE_VIEW_TYPE_2D_ARRAY.
Image3D makeTexture2DArray(const Context& ctx, uint32_t w, uint32_t h, uint32_t layers,
                           uint32_t mipLevels, VkFormat format,
                           VkImageUsageFlags usage);

// Staging-buffer upload; leaves image in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL.
bool uploadToImage3D(const Context& ctx, Image3D& im, const void* data, size_t bytes);

// Sub-rect upload (tightly packed w x h x 1, `bytesPerTexel` each) for images
// the app keeps in GENERAL layout and patches incrementally (e.g. the terrain
// height texture after a live edit). Transitions GENERAL -> TRANSFER_DST ->
// GENERAL and leaves the image in GENERAL.
bool uploadSubImage3D(const Context& ctx, Image3D& im, const void* data,
                      uint32_t x0, uint32_t y0, uint32_t w, uint32_t h,
                      uint32_t bytesPerTexel);

// Copies a 2D region of `src` (currently in GENERAL layout) into `out` (row-major,
// tightly packed). `bytesPerTexel` must match the image's actual format: the size
// of the staging buffer IS the copy size, so asking for 4 on an R16G16B16A16 image
// hands vkCmdCopyImageToBuffer a destination half the size it will write into.
// It defaulted to 4 because every caller so far read the rgba8 offscreen; the
// G-buffer guidance lanes are rgba16f and need 8. No validation layer is
// installed here to catch the mismatch, which is exactly how it stays invisible.
bool readbackImage2D(const Context& ctx, VkImage src, uint32_t w, uint32_t h,
                     std::vector<uint8_t>& out, uint32_t bytesPerTexel = 4);

// Sync flags are the 64-bit Vk*Flags2 types: the VK_*_2 stage/access bits
// live above bit 31 and silently truncate to 0 in the legacy 32-bit types.
void transitionImage(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect,
                     VkImageLayout from, VkImageLayout to,
                     VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                     VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
                     uint32_t layerCount = 1, uint32_t levelCount = 1,
                     uint32_t baseLevel = 0);

} // namespace vf
