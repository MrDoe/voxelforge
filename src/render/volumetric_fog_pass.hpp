#pragma once
#include "rhi/context.hpp"
#include "rhi/resources.hpp"
#include <cstdint>
#include "render/svo_pass.hpp"
#include "render/set_ring.hpp"


namespace vf {

class VolumetricFogPass {
public:
    bool init(const Context& ctx);
    void destroy();
    void updateDescriptors(VkImageView sceneView, VkImageView gposView, VkImageView outView);
    void record(VkCommandBuffer cmd, uint32_t width, uint32_t height, const RaymarchPush& push) const;

private:
    const Context* m_ctx = nullptr;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    SetRing m_ring; // updateDescriptors runs every frame
    VkDescriptorSet m_set = VK_NULL_HANDLE; // the ring\'s current set
};

} // namespace vf
