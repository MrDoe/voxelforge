#pragma once
#include <vulkan/vulkan.h>

namespace vf {

// The splat renderer needs a depth/stencil target it can also sample (the
// occlusion pyramid reads it). Vulkan promises only that a GPU offers one of
// these two: AMD, for one, has no 24-bit depth. `optimalFeatures` returns a
// format's optimal-tiling feature flags.
template <class Features>
VkFormat chooseDepthStencilFormat(Features&& optimalFeatures)
{
    constexpr VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    for (VkFormat f : { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT })
        if ((optimalFeatures(f) & need) == need)
            return f;
    return VK_FORMAT_UNDEFINED;
}

} // namespace vf
