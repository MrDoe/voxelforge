#pragma once
// Descriptor sets for a pass that rewrites its bindings every frame.
//
// One set is not enough for that: frames still being drawn read it, so
// rewriting it breaks the Vulkan rules (no UPDATE_AFTER_BIND here) and can hand
// an earlier frame the later frame's images. next() moves on to the set used
// longest ago. Call it at most once per frame: that set was then last bound at
// least kSize frames back, and the frame loop has waited for that frame.
#include <vulkan/vulkan.h>

#include <cstdint>

namespace vf {

struct SetRing {
    static constexpr uint32_t kSize = 3; // at least the app's frames in flight

    VkDescriptorSet sets[kSize] {};
    uint32_t at = 0;

    // The pool needs room for kSize sets of this layout.
    bool allocate(VkDevice dev, VkDescriptorPool pool, VkDescriptorSetLayout layout)
    {
        const VkDescriptorSetLayout layouts[kSize] = { layout, layout, layout };
        VkDescriptorSetAllocateInfo ai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = pool;
        ai.descriptorSetCount = kSize;
        ai.pSetLayouts = layouts;
        return vkAllocateDescriptorSets(dev, &ai, sets) == VK_SUCCESS;
    }
    VkDescriptorSet current() const { return sets[at]; }
    VkDescriptorSet next()
    {
        at = (at + 1) % kSize;
        return sets[at];
    }
};

} // namespace vf
