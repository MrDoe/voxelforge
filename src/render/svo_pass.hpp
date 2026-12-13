#pragma once
#include "voxel/lamp_shadow.hpp"
#include <array>
#include "rhi/context.hpp"
#include "rhi/resources.hpp"
#include "voxel/world.hpp"
#include "voxel/worldfile.hpp"
#include <cstdint>
#include <glm/glm.hpp>
#include <vector>

namespace vf {

// Push-constant block for the SVO ray-march compute shader (128 bytes).
struct alignas(16) RaymarchPush {
    glm::vec4 camPos;
    glm::vec4 camRight;
    glm::vec4 camUp;
    glm::vec4 camFwd;
    glm::vec4 a; // tanHalfFov, aspect, extentX, extentY
    glm::vec4 b; // worldSize, voxelSize, gridN, frameIdx
    glm::vec4 sunDir; // normalized direction TOWARD the sun (xyz)
    glm::vec4 misc;   // x = animation time (seconds); rest unused
};
static_assert(sizeof(RaymarchPush) == 128);

// Compute pass rendering the chunked-SVO world (svo_raymarch.comp).
// The splat, micro-object and fur layouts declare this block for all three
// stages, and vkCmdPushConstants has to name every one of them.
inline constexpr VkShaderStageFlags kSharedPushStages = VK_SHADER_STAGE_VERTEX_BIT |
                                                        VK_SHADER_STAGE_FRAGMENT_BIT |
                                                        VK_SHADER_STAGE_COMPUTE_BIT;

class SvoPass {
public:
    bool init(const Context& ctx);
    void destroy();

    // Upload the whole synthesized world (chunk-local handles + uChunkInfo).
    void setWorld(const voxel::GpuWorld& world);

    // Live-edit patch: replace one chunk's octree with a rebuilt pool. The
    // chunk's data is appended into reserved per-chunk regions (relocating a
    // chunk whose pool outgrew its slot, growing the array buffers if needed)
    // and the chunk's grid root + base table entry are updated in place.
    // Blocking (device idle + immediate submit): call between frames.
    void patchChunk(uint32_t chunk, const voxel::ChunkPool& pool);

    void updateDescriptors(const Image3D& hdrImage, const Image3D& gposImage,
                           const Image3D& gnormImage);
    void setHeightmapView(VkImageView view);
    void setObjVolumeView(VkImageView view);
    // Texture atlas (bindings 22/23, shared detailAlbedo). Writes once into
    // the SVO set; null handles bind nothing (palette path).
    void setTexAtlas(VkImageView view, VkSampler sampler, VkBuffer tableUbo);
    // Coarse irradiance volume (binding 26, sampler3D, common_irradiance.glsl).
    // Mirrors setTexAtlas: the view is App's (one 64^3 image, created once,
    // only re-uploaded), the sampler is created here once and destroyed with
    // the pass, and the write happens only after the pixels are in - so the
    // descriptor never references an image that has not been uploaded.
    void setIrrVolView(VkImageView view);
    // Highlight feeds written to a persistently mapped UBO (binding 8):
    // slot 0 = selected voxel (strong warm), slot 1 = hover preview (faint).
    // xyz = voxel center (world), w = active flag.
    void setSelection(const glm::vec4& sel) { m_selFeed = sel; }
    void setHover(const glm::vec4& hov) { m_hovFeed = hov; }
    // Brush hover preview (binding 13), mirroring SplatPass::setBrush exactly so
    // both backends show the same volume. SVO previously had no preview at all,
    // so in --mode svo every brush size/depth change was invisible. Layout is
    // identical to the splat BrushUBO: volume/axis/tint/meta.
    // `falloff` rides bMeta.y (0..1) and is the radial profile the CPU
    // rasterizers apply to Add/Carve: the shader repeats it so the hover tint
    // marks the tapered volume, not the full-depth one. 0 = hard edge.
    void setBrush(const glm::vec4& volume, const glm::vec4& axis,
                  const glm::vec4& tint, uint8_t layerId = 0,
                  float falloff = 0.0f, const glm::vec4& boxLo = glm::vec4(0.f),
                  const glm::vec4& boxHi = glm::vec4(0.f))
    {
        m_brush[0] = volume;
        m_brush[1] = axis;
        m_brush[2] = tint;
        m_brush[3] = glm::vec4(float(layerId), falloff, 0.f, 0.f);
        // Bounding-box selection clip (inclusive lattice cells, w = 1 active):
        // same feed, same cells and the same test as the splat backend.
        m_brush[4] = boxLo;
        m_brush[5] = boxHi;
    }
    void setLights(const vf::voxel::LightUBO& lights);

    // `frameSlot` selects this frame's ring entry (see kSlots).
    void record(VkCommandBuffer cmd, const RaymarchPush& push, uint32_t frameSlot);
    // the world's octree, for other compute passes that walk it (relight)
    VkDescriptorSetLayout setLayout() const { return m_setLayout; }
    VkDescriptorSet set() const { return m_set; }

private:
    struct Ssbo {
        VkBuffer buf = VK_NULL_HANDLE;
        VmaAllocation alloc = VK_NULL_HANDLE;
        size_t bytes = 0;
    };
    bool uploadSsbo(Ssbo& s, const void* data, size_t bytes);
    void destroySsbo(Ssbo& s);
    // Bind the 5 world SSBOs (grid/childBase/payload/handles/bricks) and the
    // per-chunk base table to set 0 bindings 1-5 and 11.
    void bindWorldBuffers();
    // Copy `bytes` into an SSBO at `offset` (staging + immediate submit).
    bool uploadRange(Ssbo& s, size_t offset, const void* data, size_t bytes);
    // Grow one SSBO to `minBytes` (device copy of the old contents).
    bool growSsbo(Ssbo& s, size_t minBytes);
    uint32_t readChunkRoot(uint32_t chunk) const;

    const Context* m_ctx = nullptr;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    // Per-frame host-written feeds are ringed over the frame slots: the CPU
    // records frame N+1 while the GPU still reads frame N's copy.
    static constexpr uint32_t kSlots = 3;
    VkDescriptorSet m_sets[kSlots] {};
    VkDescriptorSet m_set = VK_NULL_HANDLE; // this frame's set
    uint32_t m_slot = 0;

    Ssbo m_grid, m_childBase, m_payload, m_handles, m_bricks;
    Ssbo m_chunkInfo; // uvec4 per chunk: nodeBase, childBase, brickBase, _
    // paged patch layout: per-chunk capacity for each array + relocation cursor
    std::vector<voxel::GpuChunkInfo> m_info; // CPU mirror of m_chunkInfo
    std::vector<uint32_t> m_capPayload, m_capHandles, m_capBricks; // per chunk
    uint32_t m_highPayload = 0, m_highHandles = 0, m_highBricks = 0;
    VkImageView m_heightView = VK_NULL_HANDLE;
    VkSampler m_irrSampler = VK_NULL_HANDLE; // irradiance volume (binding 26)
    VkImageView m_objVolView = VK_NULL_HANDLE;

    // persistently mapped 32 B uniform buffer: selection + hover feeds
    Buffer m_selection[kSlots] {};
    glm::vec4 m_selFeed { 0.f }; // staged on CPU, flushed in record()
    glm::vec4 m_hovFeed { 0.f };
    // Brush preview volume (binding 13), 96 B (4 -> 6 vec4 when the box feed
    // landed), flushed in record() like the selection feeds. Zero-initialised:
    // bTint.a == 0 disables the preview, bBoxHi.w == 0 disables the clip.
    Buffer m_brushBuf[kSlots] {};
    glm::vec4 m_brush[6] { glm::vec4(0.f), glm::vec4(0.f), glm::vec4(0.f),
                           glm::vec4(0.f), glm::vec4(0.f), glm::vec4(0.f) };
    // Point light UBO (binding 25), written by setLights().
    Buffer m_lightsBuf {};
    std::array<uint32_t, vf::voxel::kShadowLampSlots> m_shadowSeen {}; // maps in it
    bool m_lightsBound = false; // binding 25 was written to every slot set

};
} // namespace vf
