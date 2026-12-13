#pragma once
#include "rhi/context.hpp"
#include "rhi/resources.hpp"
#include "render/svo_pass.hpp" // RaymarchPush

namespace vf {

// Deferred post pass: reads the ray-march HDR + G-buffer, applies HDR bloom,
// AgX tonemapping (look/exposure from RaymarchPush.misc), and the selection
// outline, writing the final LDR image.
class PostPass {
public:
    bool init(const Context& ctx);
    void destroy();

    void updateDescriptors(VkImageView hdrView, VkImageView gposView, VkImageView outView);
    // The auto-exposure meter's SSBO (exposure.comp). Bound as a read-only
    // storage buffer at binding 4; bit 10 of the render flags decides whether
    // the shader actually uses it, so the off-state needs no dummy buffer.
    void setExposureBuffer(VkBuffer buf);
    // The post pass's PC block is RaymarchPush plus one trailing vec4 whose x
    // carries the ui "skyHdrGain" (background-hit HDR multiplier). The extra
    // 16 B rides past every other pass's 128 B layout (the dof_pass /
    // motion_blur_pass pattern); post.comp is the only reader.
    struct PC {
        RaymarchPush base;
        glm::vec4 skyGain;
    };
    // `frameSlot` selects this frame's ring entry (see kSlots); passing it
    // explicitly rather than self-incrementing keeps the ring correct even
    // when a frame is skipped.
    void record(VkCommandBuffer cmd, const RaymarchPush& push, uint32_t frameSlot,
                float skyHdrGain = 1.0f, glm::vec2 studioFloor = { 0.f, 0.f }) const;

    void setSelection(const glm::vec4& sel) { m_selFeed = sel; }
    void setHover(const glm::vec4& hov) { m_hovFeed = hov; }
    // Bounding-box selection wireframe (uv coords are LATTICE CELL indices,
    // not world metres: the same inclusive [lo, hi] the CPU applies to every
    // stamp, so the drawn box and the scoped cell set cannot disagree. w = 1
    // on both marks it active; the shader derives world corners from the push
    // constants' worldSize/voxelSize).
    void setBox(const glm::vec4& lo, const glm::vec4& hi)
    {
        m_boxLo = lo;
        m_boxHi = hi;
    }
    // Brush depth indicator: three world points (hit, far end, fixed end) plus
    // the brush tint colour, drawn by the post pass because the splat/SVO tint
    // physically cannot show depth (it only marks existing surfels, and the
    // extra volume is solid material or empty air).
    void setDepthMarker(const glm::vec4& hit, const glm::vec4& far,
                        const glm::vec4& near, const glm::vec4& tint)
    {
        m_depthHit = hit;
        m_depthFar = far;
        m_depthNear = near;
        m_depthTint = tint;
    }

private:
    const Context* m_ctx = nullptr;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    // The per-frame feeds are host-written while the previous frame may still
    // read them, so every slot owns a set and a selection buffer.
    static constexpr uint32_t kSlots = 3;
    VkDescriptorSet m_sets[kSlots] {};
    mutable VkDescriptorSet m_set = VK_NULL_HANDLE; // this frame's set
    mutable uint32_t m_slot = 0;
    VkBuffer m_expoBuf = VK_NULL_HANDLE;
    Buffer m_selection[kSlots] {};
    glm::vec4 m_selFeed { 0.f };
    glm::vec4 m_hovFeed { 0.f };
    glm::vec4 m_depthHit { 0.f };
    glm::vec4 m_depthFar { 0.f };
    glm::vec4 m_depthNear { 0.f };
    glm::vec4 m_depthTint { 0.f };
    glm::vec4 m_boxLo { 0.f }; // bounding-box selection (lattice cells)
    glm::vec4 m_boxHi { 0.f };
};

} // namespace vf
