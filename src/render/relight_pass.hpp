#pragma once
// Retests the surfels' baked sun shadow on the GPU, a slice of the surfel
// buffer per frame (shaders/sun_relight.comp). Set 0 is the SVO backend's
// descriptor set (the exact voxel octree); set 1 holds the surfel buffer and
// the small objects' boxes and bit grids.
#include "render/svo_pass.hpp"
#include "rhi/context.hpp"
#include "rhi/resources.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace vf {

class RelightPass {
public:
    bool init(const Context& ctx, VkDescriptorSetLayout worldSet);
    bool ready() const { return m_pipeline != VK_NULL_HANDLE && m_occluders.buf; }
    // voxel/occluder_bits.hpp packOccluders. Waits for the device.
    void setOccluders(const std::vector<uint32_t>& packed);
    enum class Target { Surfels, MeshCorners };
    // The two buffers record() works on (either may be null). Before the first
    // record() of a command buffer.
    void bindTargets(VkBuffer surfels, VkBuffer meshCorners);
    // Relight `count` items of `buffer` from `first` for the sun at `sun`.
    void record(VkCommandBuffer cmd, VkDescriptorSet worldSet, Target target,
                VkBuffer buffer, const RaymarchPush& push, uint32_t first, uint32_t count,
                glm::vec3 sun);
    void destroy();

private:
    const Context* m_ctx = nullptr;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_set = VK_NULL_HANDLE;
    Buffer m_occluders;
    VkBuffer m_bound[2] = {}; // surfels, mesh corners
};

} // namespace vf
