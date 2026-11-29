#pragma once
#include <cstdlib>
#include <string>
#include "rhi/context.hpp"
#include "rhi/resources.hpp"
#include <glm/glm.hpp>
#include <cstdint>

namespace vf {

// Final composite of the --mode 3dgs weighted-blended OIT chain. Reads the
// premultiplied-colour/alpha accumulation and the transmittance product the
// splat pass wrote, plus a sky backdrop, and writes the linear HDR image the
// post/FX chain consumes. No push constants and no host-visible buffers: the
// pass is a pure image-to-image function, so a descriptor is all it owns.
// How 3DGS mode softens splat edges (VF_DGS_EDGE):
//   support (default)  disks with few neighbours facing the same way fade out
//                      as a Gaussian; no transparency pass, the cheapest
//   support+oit        the same, over the order-independent transparency pass
//   oit                the transparency pass alone
//   screen             the pass plus a rim found in the image
//   both               support and screen
struct DgsEdges {
    bool support = true, oit = false, screen = false;
};
inline DgsEdges dgsEdges()
{
    static const DgsEdges edges = [] {
        const char* e = std::getenv("VF_DGS_EDGE");
        const std::string v = e ? e : "support";
        const bool screen = v == "screen" || v == "both";
        return DgsEdges { v == "support" || v == "support+oit" || v == "both",
                          screen || v == "oit" || v == "support+oit", screen };
    }();
    return edges;
}

class OitCompositePass {
public:
    bool init(const Context& ctx);
    void destroy();
    void updateDescriptors(VkImageView accum, VkImageView reveal,
                           VkImageView backdrop, VkImageView hdr,
                           VkImageView base, VkImageView gpos);
    // sunY = the frame's sun height (-1..1); edgeOpacity = the renderer's
    // "3DGS edge opacity" (0 = opaque base only, 1 = authored OIT reveal).
    // The push constant carries both: the night correction gates on sunY and
    // the edge mask scales with edgeOpacity. focalPx (half the height over
    // tan(fov / 2)) and camPos size the soft rim of surfaces that stand clear
    // of what is behind them.
    void record(VkCommandBuffer cmd, uint32_t width, uint32_t height, float sunY,
                float edgeOpacity, float focalPx, glm::vec3 camPos) const;

private:
    const Context* m_ctx = nullptr;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_set = VK_NULL_HANDLE;
};

} // namespace vf
