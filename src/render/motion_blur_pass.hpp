#pragma once
#include "rhi/context.hpp"
#include "rhi/resources.hpp"
#include <cstdint>
#include "render/svo_pass.hpp"
#include "render/set_ring.hpp"


namespace vf {

// Previous-frame camera basis: the camera-velocity source the motion-blur
// pass reprojects against. It MUST be the basis of the camera that rendered
// the PREVIOUS frame, so the app writes it at the END of a recorded frame
// (on both the headless and interactive paths) and seeds it once at startup.
// The default-constructed value is NOT a valid camera - it is pos = origin
// with right = +X, up = +Y, fwd = +Z and tanHalfFov = 1.0 - i.e. a camera
// sitting at the world origin looking down +Z. Reprojecting against it
// makes every pixel read as having travelled a long way, which is exactly
// the "motion blur smears the whole frame while nothing moves" symptom.
// (Moved here from the removed TAA pass, 2026-12-09.)
struct PrevCam {
    glm::vec3 pos = {0.0f, 0.0f, 0.0f};
    glm::vec3 right = {1.0f, 0.0f, 0.0f};
    glm::vec3 up = {0.0f, 1.0f, 0.0f};
    glm::vec3 fwd = {0.0f, 0.0f, 1.0f};
    float tanHalfFov = 1.0f;
    float aspect = 1.0f;
};

class MotionBlurPass {
public:
    // Push block: shared camera push + previous-frame camera (vec4 lanes to
    // match the shader PC block; total must stay <= 256 B).
    struct PC {
        RaymarchPush base;
        alignas(16) float prevPos[4];
        alignas(16) float prevRight[4];
        alignas(16) float prevUp[4];
        alignas(16) float prevFwd[4];
        alignas(16) float prevParams[4]; // x=tanHalfFov, y=aspect
    };
    bool init(const Context& ctx);
    void destroy();
    void updateDescriptors(VkImageView currentView, VkImageView gposView, VkImageView outView);
    void record(VkCommandBuffer cmd, uint32_t width, uint32_t height,
                const RaymarchPush& push, const PrevCam& prev) const;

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
