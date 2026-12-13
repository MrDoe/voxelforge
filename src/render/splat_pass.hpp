#pragma once
// Gaussian-surfel raster backend (splat.vert / splat.frag).
//
// Consumes the chunk-sorted SurfelSet built by voxel::buildSurfels and draws
// it with 2D Gaussian disks (flat, normal-aligned, exact ray/plane depth)
// into the same m_hdr + m_gpos targets the SVO ray-marcher writes, so the
// post pass (bloom/AgX/outline), TAA and the headless --shot path work
// unchanged for both renderers.
//
// Frame: sky fullscreen triangle -> depth-only prepass (full disks) ->
// opaque base (nearest fragment, opaque replace, EQUAL vs the prepass) ->
// opaque Gaussian band (source-over, LESS within the depth tolerance) ->
// water surfels (depth-tested against the prepass depth, blended, no write).
#include "voxel/lamp_shadow.hpp"
#include <array>
#include "rhi/context.hpp"
#include "rhi/resources.hpp"
#include "render/svo_pass.hpp" // RaymarchPush (shared push layout)
#include "voxel/worldfile.hpp"
#include <cstdint>
#include <vector>

namespace vf {

class SplatPass {
public:
    bool init(const Context& ctx);
    void destroy();

    // Bind the optional PNG texture atlas (bindings 22/23) into the forward
    // and tile descriptor sets. Called once after the atlas loads; the atlas
    // image/view are stable across world reloads (fixed layer count), so a
    // reload re-uploads pixels without re-writing descriptors. A null view
    // binds nothing (the shader's slot table is then all -1 = palette).
    void setTexAtlas(VkImageView view, VkSampler sampler, VkBuffer tableUbo);
    // Explicit point light UBO (binding 25 for both the forward and tile
    // descriptor sets). Zero-count buffers bind a valid UBO so the shared
    // applyLights() in common_base.glsl is always safe.
    void setLights(const vf::voxel::LightUBO& lights);
    // Coarse irradiance volume (binding 26, sampler3D) into the forward AND
    // tile descriptor sets, mirroring setTexAtlas: the shared
    // common_irradiance.glsl declaration serves both pipelines. The sampler is
    // created here once (LINEAR + CLAMP_TO_EDGE - the header promises trilinear
    // irradiance, so a NEAREST sampler would quantise the term into visible
    // 1.6 m blocks) and destroyed with the pass.
    void setIrrVolView(VkImageView view);
    // waterStart = first index of appended water surfels (== count if none).
    // waterChunkRange optionally buckets the trailing water surfels per chunk
    // (GRID_N^3 + 1 absolute offsets, like chunkRange) so off-screen water is
    // culled per frame; empty = draw all water in one call (legacy).
    // edgeStart optionally marks the end of base parents in each chunk; the
    // following small hard-edge bridges remain in the always-on opaque range.
    // lod1Range/lod2Range/lod3Range hold the merged-terrain LOD ring runs per
    // chunk (same layout; lod3 = 8x8x8 blocks); draw-time selection picks a
    // ring per chunk by projected disk size in pixels (VF_LOD_PX, default
    // 2 px, with the VF_LOD1/VF_LOD2 metre thresholds as outer caps;
    // VF_LOD_PX=0 restores the pure metre thresholds) with base-range
    // fallback for object-only chunks.
    void setSurfels(const void* data, size_t bytes, size_t count,
                    const std::vector<uint32_t>& chunkRange, uint32_t waterStart,
                    const std::vector<uint32_t>& waterChunkRange = {},
                    const std::vector<uint32_t>& edgeStart = {},
                    const std::vector<uint32_t>& lod1Range = {},
                    const std::vector<uint32_t>& lod2Range = {},
                    const std::vector<uint32_t>& lod3Range = {},
                    const std::vector<uint32_t>& microStart = {});

    // Live-edit patch: replace one chunk's surfels (e.g. after a voxel edit).
    // The paged layout reserves per-chunk capacity, so the common case is an
    // in-place staging copy; a chunk that outgrows its slot is relocated to
    // the end of the opaque region (growing the buffer if needed). Patched
    // chunks drop their LOD ring until the next full upload.
    // `edgeCount` is the number of base parents followed by hard-edge bridges.
    // UINT32_MAX means the split is unavailable/legacy.
    // Blocking (device idle + immediate submit): call between frames.
    void patchChunkSurfels(uint32_t chunk, const void* data, size_t bytes,
                           size_t count, uint32_t edgeCount = UINT32_MAX);

    // Copy one chunk's current base+edge surfels
    // into `out` as raw 80 B records. `edgeCount`, when provided, receives the
    // number of trailing edge bridges so the live editor can preserve the
    // segment split. Returns the total copied count.
    uint32_t readChunkSurfels(uint32_t chunk, std::vector<uint8_t>& out,
                              uint32_t* edgeCount = nullptr);
    // Depth target follows the offscreen extent (m_depthFormat; the
    // stencil aspect is unused, kept from the removed core/stencil pipes).
    bool recreateDepth(uint32_t w, uint32_t h);
    void updateDescriptors(VkImageView hdrView, VkImageView gposView,
                           VkImageView gnormView, VkImageView galbView,
                           VkImageView gmatView, VkImageView heightView,
                           VkImageView objVolView);

    // Kernel tuning: y = Gaussian variance sigma2 (normalized disk units),
    // z = quad half-size. x = buried flag, managed via setBuried (not
    // setParams); the global opacity lives in uSplat2.y (VF_SPLAT_OPACITY).
    // Peak alpha of a disk's Gaussian: 0.9 in the editor, 1 while playing.
    void setOpacity(float v) { m_opacity = v; }
    void setParams(float sigma2, float extent)
    {
        m_params.y = sigma2;
        m_params.z = extent;
    }
    // Runtime disk-radius multiplier, hotkeys [/] (0.5..2.0, default 1.0):
    // grows/shrinks every splat disk for coverage-vs-crispness tuning.
    void setRadiusScale(float s) { m_radiusScale = glm::clamp(s, 0.5f, 2.0f); }

    // Coverage-aware transparent edges (D24_S8 stencil). Counts every disk
    // covering a pixel, then seals only where count > 1, so a lone disk at a
    // silhouette is blended translucently by the band pass instead of being
    // painted opaque by the base. Costs one extra full geometry pass.
    void setCoverage(bool on) { m_coverage = on; }
    float radiusScale() const { return m_radiusScale; }
    // Camera embedded inside solid geometry (probed on the CPU per frame):
    // disables backface collapse so the surrounding shell renders instead
    // of flashing sky. Clear otherwise (fast exterior path).
    void setBuried(bool buried) { m_buried = buried; }

    // Splat edge blend: fade alpha from full at the disk centre to zero at
    // the clip radius. 0 = hard edges (default); 1 = full radial fade.
    // Drives both the kernel edge window (uSplat2.w) and the base-seal
    // decline (uSplat3.x) so the rim actually becomes transparent instead of
    // being covered by the opaque seal.
    void setEdgeStart(float s) { m_splatEdgeStart = glm::clamp(s, 0.0f, 0.999f); }
    void setSealAlpha(float s) { m_splatSealAlpha = glm::clamp(s, 0.0f, 1.0f); }
    // How much of the BAKED sun shadow survives (0..1). The splat shadow is
    // marched at the last full bake's sun, so a day clock that moves the sun
    // without a re-bake fades it out instead of leaving it pointing wrong.
    // 1 = untouched (every non-clock sun change re-bakes and resets this).
    void setShadowFade(float s) { m_shadowFade = glm::clamp(s, 0.0f, 1.0f); }
    // 0 = off (the shipped splat frame); else how far lone disks fade (3DGS).
    void setSoftRims(float s) { m_softRims = glm::clamp(s, 0.0f, 1.0f); }
    void setEdgeBlend(float s) { setEdgeStart(s); setSealAlpha(s); }
    float edgeStart() const { return m_splatEdgeStart; }
    float sealAlpha() const { return m_splatSealAlpha; }
    float edgeBlend() const { return std::max(m_splatEdgeStart, m_splatSealAlpha); }

    // Brush hover preview (bind 13, fragment): tint every splat fragment whose
    // surface point falls inside the active edit-brush volume, so the cells
    // the next stamp would affect are visible before the click.
    //   volume = (centre xyz, radius m)
    //   axis   = (unit axis xyz, half length m; 0 = sphere)
    //   tint   = (rgb, strength; 0 = preview off)
    // Staged on the CPU and flushed into the mapped UBO by record().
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
        // Bounding-box selection (inclusive lattice cells, w = 1 active):
        // the stamp is scoped to these cells on the CPU, so the tint clips
        // to the same set (see CellBox::clampEdits + common_surfel.glsl).
        m_brush[4] = boxLo;
        m_brush[5] = boxHi;
    }

    // Live trackball drag preview: rotate only surfels owned by `layerId`.
    // `rot` maps the layer's current absolute pose to its committed pose and
    // is applied about the canonical placement pivot. Flushed in record().
    void setRotatePreview(const glm::vec3& pivot, const glm::mat3& rot, bool on,
                          uint8_t layerId = 0)
    {
        setRotatePreview(pivot, rot, glm::vec3(0.f), on, layerId);
    }

    // Optional translation lane used by Move mode. Rotation-only callers use
    // the compatibility overload above and receive an exact zero translation.
    void setRotatePreview(const glm::vec3& pivot, const glm::mat3& rot,
                          const glm::vec3& translation, bool on,
                          uint8_t layerId = 0)
    {
        const bool active = on && layerId != 0;
        m_rot[0] = glm::vec4(active ? 1.f : 0.f, pivot);
        m_rot[1] = glm::vec4(rot[0], 0.f);
        m_rot[2] = glm::vec4(rot[1], 0.f);
        m_rot[3] = glm::vec4(rot[2], float(layerId));
        m_rot[4] = glm::vec4(translation, 0.f);
    }


    // Record sky + opaque chunks + water. Assumes hdr/gpos already in
    // GENERAL and m_depth in DEPTH_ATTACHMENT_OPTIMAL (App transitions).
    // `frameSlot` is the frame loop's in-flight slot (m_frameIdx % slots):
    // every host-written per-frame buffer and the descriptor set are indexed
    // by it, so a frame being recorded never touches what an in-flight frame
    // reads.
    void record(VkCommandBuffer cmd, const RaymarchPush& push, VkExtent2D extent,
                uint32_t frameSlot);

    // --mode 3dgs: bind the three OIT targets (owned by App::createOffscreen).
    // `backdrop` receives the sky, `accum` the summed premultiplied colour,
    // `reveal` the transmittance product. recordOit() runs AFTER a normal
    // record() this frame (which filled the G-buffer + depth and computed the
    // culled chunk draws) and draws the sky + all surfels with no depth test
    // into those targets. App's OitCompositePass then writes the final HDR.
    void setOitTargets(VkImageView accum, VkImageView reveal, VkImageView backdrop) {
        m_accumView = accum; m_revealView = reveal; m_backdropView = backdrop;
    }
    void recordOit(VkCommandBuffer cmd, const RaymarchPush& push, VkExtent2D extent);

    size_t surfelCount() const { return m_count; }
    uint32_t waterStart() const { return m_waterStart; }
    // For the relight pass: the surfel buffer, the slots that carry a baked
    // sun shadow (all before the water), and a count of CPU rewrites of them.
    VkBuffer surfelBuffer() const { return m_surfelBuf; }
    uint32_t sunSlots() const { return m_waterStart; }
    uint64_t surfelGeneration() const { return m_surfelGeneration; }
    const Image3D& depthImage() const { return m_depth; }

private:
    bool createPipelines(VkFormat hdrFormat);
    bool createCullPipeline();
    bool initTileResources(const Context& ctx);
    bool createBlackEnv(const Context& ctx);
    void bindBlackEnv(VkDescriptorSet set) const; // bindings 11/12
    bool createDepthResources(uint32_t w, uint32_t h);
    void recordTile(VkCommandBuffer cmd, const RaymarchPush& push, VkExtent2D extent,
                    uint32_t nDraws);
    void frustumPlanes(const RaymarchPush& push, glm::vec4 planes[6]) const;
    bool chunkVisible(const glm::vec4 planes[6], uint32_t chunk) const;
    // one instanced-quad draw per visible opaque chunk (shared by the depth
    // prepass and the shading pass)
    // Computes the frustum-culled, back-to-front sorted opaque chunk draws
    // plus the culled water-chunk draws into m_cpuDraws/m_cpuWaterDraws.
    // The far->near order matters for the translucent single-pass Gaussian
    // blend (source-over over the previous chunks).
    void computeDraws(const RaymarchPush& push);
    // (Re)bind m_surfelBuf to set 0 binding 0 (both sets) after creation/growth.
    void bindSurfelBuffer();
    // Relayout the paged buffer with `minExtra` more opaque slots (copies the
    // opaque + LOD/water tail regions and remaps every absolute range).
    bool growOpaque(uint32_t minExtra);
    // identity-fill compaction entries [first, first+count) (see the .cpp)
    void writeCompactIdentity(uint32_t first, uint32_t count);

    const Context* m_ctx = nullptr;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    // One descriptor set and one copy of every HOST-written per-frame buffer
    // per frame slot: the CPU records frame N+1 while the GPU still executes
    // frame N, so a single instance would be rewritten under an in-flight
    // frame (torn reads on the mapped buffers, illegal set updates).
    // m_set is the current slot's set during record().
    static constexpr uint32_t kSlots = 3;
    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_sets[kSlots] {};
    VkDescriptorSet m_set = VK_NULL_HANDLE;
    VkPipeline m_skyPipe = VK_NULL_HANDLE;
    VkPipeline m_skyFlatPipe = VK_NULL_HANDLE; // the same, for rendering without depth
    VkPipeline m_prepassPipe = VK_NULL_HANDLE;
    VkPipeline m_opaqueBasePipe = VK_NULL_HANDLE;
    // --mode 3dgs OIT pipelines: sky->backdrop (1 attachment) and the
    // transmittance accumulation (2 attachments: premultiplied colour/alpha
    // additive, alpha->reveal multiplicative). Neither uses depth.
    VkPipeline m_oitSkyPipe = VK_NULL_HANDLE;
    VkPipeline m_oitPipe = VK_NULL_HANDLE;
    // Transparent-edge path: a stencil coverage count plus a base seal that
    // only fires where more than one disk covers the pixel, so a lone disk at
    // a silhouette is composited translucently by the band pass instead of
    // being sealed opaque by the base. OFF by default (extra geometry pass).
    VkPipeline m_coveragePipe = VK_NULL_HANDLE;
    VkPipeline m_opaqueBaseCovPipe = VK_NULL_HANDLE;
    VkPipeline m_rimPipe = VK_NULL_HANDLE; // faded rims of lone disks
    VkPipeline m_opaquePipe = VK_NULL_HANDLE;
    VkPipeline m_waterPipe = VK_NULL_HANDLE;
    // GPU-driven cull pre-pass (splat_cull.comp): compacts each draw
    // entry's surfels to fragment-producing ones and rewrites the entry's
    // instanceCount in the draw command stream; the graphics passes draw
    // the compacted stream via plain indirect draws. VF_NO_GPU_CULL=1
    // falls back to CPU counts (identity compaction -> identical image;
    // both paths are visually exact).
    VkPipeline m_cullPipe = VK_NULL_HANDLE;
    Buffer m_compactBuf {};  // slot -> surfel index (identity at upload)
    size_t m_compactBytes = 0;
    Buffer m_selBufs[3] {};  // per-frame selection entries {first, count, 0, 0}
    Buffer m_planesBuf[3] {}; // per-frame frustum planes (inward normals), per slot

    // ---- tile splat path (splat_tile_{bin,scan,base,render}.comp) ----
    // VF_TILE=1: project+bin surfels into 16x16 tiles via a (tile, entry)
    // counting scheme, then blend per pixel in registers. The scan turns
    // per-(tile, entry) counts into exclusive entry-prefix bases, so the
    // fill places dup (e,i) at base[t][e]+i atomically-free and within-tile
    // order = (entry asc, local asc) = the forward submission order EXACTLY
    // (verified per scene); fragment work scales with covered pixels
    // instead of quad areas x passes.
    static constexpr uint32_t kTilePx = 16;
    static constexpr uint32_t kMaxTiles = 65536; // 4096^2 px coverage
    VkDescriptorSetLayout m_tileSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_tilePool = VK_NULL_HANDLE;
    VkPipelineLayout m_tileLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_tileSet = VK_NULL_HANDLE;
    VkPipeline m_tileBinCountPipe = VK_NULL_HANDLE; // MODE 0
    VkPipeline m_tileBinFillPipe = VK_NULL_HANDLE;  // MODE 1
    VkPipeline m_tileScanPipe = VK_NULL_HANDLE;     // tile offsets + ends
    VkPipeline m_tileTotalsPipe = VK_NULL_HANDLE;   // per-tile totals
    VkPipeline m_tileBasePipe = VK_NULL_HANDLE;     // per-tile entry bases
    VkPipeline m_tileRenderPipe = VK_NULL_HANDLE;
    Buffer m_tileCounts {};   // tile-major x entry counts -> bases (live slice)
    VkDeviceSize m_tileCountsBytes = 0;
    Buffer m_tileTotals {};   // maxTiles u32 (zeroed per frame)
    Buffer m_tileOffsets {};  // maxTiles u32
    Buffer m_tileCursor {};   // maxTiles u32 (per-tile end)
    Buffer m_tileFrame {};    // 2xvec4 host-mapped UBO (tiles/entries/total)
    Buffer m_dupVals {};      // DUP_CAP u32
    Buffer m_tileTotal {};    // 5 u32 x 3 slots host-visible: total + dx + overflow
    Image3D m_blackCube {};   // parity: forward IBL reads are unbound (zero)
    Image3D m_blackLut {};
    VkSampler m_blackSampler = VK_NULL_HANDLE;
    size_t m_dupCap = 0;
    bool m_tileReady = false;  // all tile resources created
    bool m_tileDisabled = false; // session fallback after dup overflow
    uint64_t m_tileFrames = 0;

    VkBuffer m_surfelBuf = VK_NULL_HANDLE;
    VmaAllocation m_surfelAlloc = VK_NULL_HANDLE;
    Image3D m_depth {};
    VkImageView m_depthSampleView = VK_NULL_HANDLE; // depth aspect only
    VkFormat m_depthFormat = VK_FORMAT_UNDEFINED; // chosen per GPU in init()
    bool floatDepth() const { return m_depthFormat == VK_FORMAT_D32_SFLOAT_S8_UINT; }
    Buffer m_paramsBuf[kSlots] {}; // persistently mapped kernel-tuning UBO, per slot
    // Brush hover preview: persistently mapped 4xvec4 UBO (bind 13). The
    // metadata lane optionally restricts tint/debug to one owning layer.
    Buffer m_brushBuf[kSlots] {};
    glm::vec4 m_brush[6] { glm::vec4(0.f), glm::vec4(0.f), glm::vec4(0.f),
                           glm::vec4(0.f), glm::vec4(0.f), glm::vec4(0.f) };
    // Explicit point lights (bind 25; same UBO in the forward and tile sets).
    Buffer m_lightsBuf {};
    std::array<uint32_t, vf::voxel::kShadowLampSlots> m_shadowSeen {}; // maps in it
    bool m_lightsBound = false; // binding 25 was written to every slot set
    VkDescriptorSet m_lightsBoundTile = VK_NULL_HANDLE;
    // Live selected-layer transform (bind 14): exact owner rotation plus an
    // optional world translation for Move mode, shared by forward, cull and
    // tile paths. The target ID occupies row2.w; row4.xyz is translation.
    Buffer m_rotBuf[kSlots] {};
    glm::vec4 m_rot[5] { glm::vec4(0.f), glm::vec4(0.f, 1.f, 0.f, 0.f),
                         glm::vec4(1.f, 0.f, 0.f, 0.f), glm::vec4(0.f, 0.f, 1.f, 0.f),
                         glm::vec4(0.f) };
    // ---- occlusion culling (Hi-Z depth pyramid) ----
    static constexpr uint32_t kMaxHiZMips = 16;
    Image3D m_hiz {};
    VkImageView m_hizViews[kMaxHiZMips] = {};   // per-mip storage views
    VkImageView m_hizSampledView = VK_NULL_HANDLE;
    VkSampler m_hizSampler = VK_NULL_HANDLE;
    VkSampler m_irrSampler = VK_NULL_HANDLE; // irradiance volume (binding 26)
    VkSampler m_depthSampler = VK_NULL_HANDLE;
    int m_hizNumMips = 0;
    Buffer m_occlBuf[kSlots] {}; // OcclParams {occlEnabled, hizNumMips}, per slot
    // Hi-Z build pipeline (own layout/set — splat_hiz.comp has different bindings)
    VkDescriptorSetLayout m_hizSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_hizPool = VK_NULL_HANDLE;
    // One set per mip, written once in createDepthResources: binding 8 is that
    // mip's storage view, 9 the previous mip's. Never rewritten while a
    // command buffer is recording (every dispatch would see the last write).
    VkDescriptorSet m_hizSets[kMaxHiZMips] = {};
    VkPipelineLayout m_hizLayout = VK_NULL_HANDLE;
    VkPipeline m_hizPipe = VK_NULL_HANDLE;
    // ---- end occlusion culling ----
    // Triple-buffered indirect draw commands (host-visible, CPU-filled per
    // frame; cycled in lockstep with the frame slots so the GPU never reads
    // a buffer the CPU is currently writing).
    //
    // This is a BUDGET, not a chunk count: it sizes the selection buffer
    // (kMaxChunkDraws entries x 4 uint32) and the tile counts matrix, whose
    // row stride is nDraws + m_waterDraws. computeDraws() enforces
    // (opaque + water) <= this and warns if it ever trims; do not raise it
    // without re-sizing the tile counts matrix, which is nTiles * this * 4
    // bytes and already ~130 MB at 1080p.
    static constexpr uint32_t kMaxChunkDraws = 16 * 16 * 16;
    Buffer m_drawCmds[3] {};
    // The cull reads this frame's selection and writes this frame's draw
    // commands: set 1 of its own layout, one per m_cmdSlot, never rewritten.
    // (Rewriting them in m_set while recording invalidated the command buffer.)
    VkDescriptorSetLayout m_cullSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_cullSetPool = VK_NULL_HANDLE;
    VkDescriptorSet m_cullSets[3] {};
    VkPipelineLayout m_cullLayout = VK_NULL_HANDLE;
    uint32_t m_cmdSlot = 0;
    // Water indirect commands (same triple-buffering); filled alongside the
    // opaque commands so off-screen lake chunks are never rasterized.
    Buffer m_waterCmds[3] {};
    uint32_t m_waterDraws = 0;
    // CPU-side culled draw lists (rebuilt per frame, executed direct or
    // copied into the indirect buffers above).
    std::vector<VkDrawIndirectCommand> m_cpuDraws;
    std::vector<VkDrawIndirectCommand> m_cpuWaterDraws;
    // Per-process env tuning, cached once: VF_* vars are fixed for the
    // process (set before launch), so re-running getenv+atof ~28x per frame
    // is pure overhead. refreshEnvCache() reads them on first use; behaviour
    // is identical unless someone setenv()s mid-run, which no path does.
    struct EnvCache {
        bool init = false;
        bool noCull = false;
        bool noWaterCull = false;
        bool direct = false;
        bool noGpuCull = false;
        bool noIndirectBarrier = false;
        bool noOccl = false;
        bool noWater = false;
        bool tile = false;
        bool trace = false;
        bool debugSet = false;
        float debugVal = 0.0f;
        float lod1Dist = 20.0f;
        float lod2Dist = 60.0f;
        float lodPx = 4.0f; // spacing threshold in px; 0 = metres only
        bool microCull = true; // pixel-cull the micro-detail tail; VF_MICRO_CULL=0 off
        float sigma = -1.0f;   // <0 = not set
        float extent = -1.0f;  // <0 = not set
        float radius = -1.0f;  // <0 = not set
        float opacity = -1.0f;
        float depthTol = -1.0f;
        float edgeStart = -1.0f;
        float sealAlpha = -1.0f;
        float oitWeight = -1.0f; // <0 = default; VF_OIT_WEIGHT (per-metre falloff)
    };
    EnvCache m_env;
    struct ScratchDraw {
        float dist2;
        uint32_t first, count;
    };
    std::vector<ScratchDraw> m_drawScratch;
    void refreshEnvCache();
    glm::vec4 m_params { 0.0f, 0.5f, 1.02f, 0.0f };
    float m_radiusScale = 1.0f;
    float m_opacity = 0.9f;
    float m_splatEdgeStart = 0.0f;
    float m_splatSealAlpha = 0.0f;
    float m_softRims = 0.0f;
    float m_shadowFade = 1.0f;
    bool m_buried = false;
    bool m_coverage = false;  // stencil coverage count for transparent edges

    size_t m_count = 0;
    uint32_t m_waterStart = 0;
    uint64_t m_surfelGeneration = 0;
    // Paged opaque layout: chunk c owns slots [m_chunkStart[c], +m_chunkCount[c])
    // inside a capacity of m_chunkCap[c]; [m_opaqueCap, ...) holds the LOD ring
    // and water tail regions (absolute ranges shifted on relayout). Empty
    // vectors = no chunking info (legacy single-run draw).
    std::vector<uint32_t> m_chunkStart, m_chunkCount, m_chunkCap;
    std::vector<uint8_t> m_lod1Valid, m_lod2Valid, m_lod3Valid; // per-chunk ring freshness
    // Current ring per chunk (screen-space hysteresis state, reset on
    // upload/patch).
    std::vector<int> m_lodRingState;
    uint32_t m_frameHeightPx = 0; // set by record() before computeDraws
    uint32_t m_opaqueCap = 0;  // reserved opaque slots before the tail
    uint32_t m_opaqueHigh = 0; // next free relocation slot
    uint32_t m_bufSlots = 0;   // total slots in m_surfelBuf
    std::vector<uint32_t> m_waterChunkRange; // GRID_N^3 + 1 absolute offsets, or empty
    std::vector<uint32_t> m_edgeStart;       // per-chunk base/edge split, or empty
    std::vector<uint32_t> m_microStart;      // per-chunk base+edge/micro split, or empty
    std::vector<uint32_t> m_lod1Range;       // merged-terrain LOD rings, or empty
    std::vector<uint32_t> m_lod2Range;
    std::vector<uint32_t> m_lod3Range;
    VkImageView m_hdrView = VK_NULL_HANDLE;
    VkImageView m_gposView = VK_NULL_HANDLE;
    VkImageView m_gnormView = VK_NULL_HANDLE;
    // Guidance lanes (attachments 3 and 4): effective albedo + roughness, and
    // pre-atmosphere lighting + reflectance. Owned by App::createOffscreen,
    // which recreates them with the extent; the pass only holds views.
    VkImageView m_galbView = VK_NULL_HANDLE;
    VkImageView m_gmatView = VK_NULL_HANDLE;
    // OIT targets (App-owned, recreated with the extent).
    VkImageView m_accumView = VK_NULL_HANDLE;
    VkImageView m_revealView = VK_NULL_HANDLE;
    VkImageView m_backdropView = VK_NULL_HANDLE;
    VkImageView m_heightView = VK_NULL_HANDLE;
    VkImageView m_objVolView = VK_NULL_HANDLE;
};

} // namespace vf
