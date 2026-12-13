#include "render/splat_pass.hpp"
#include <core/paths.hpp>
#include "rhi/depth_format.hpp"
#include "voxel/chunk_index.hpp"
#include "voxel/surfelize.hpp"
#include <core/log.hpp>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace vf {

namespace {

std::vector<uint8_t> loadSpirv(const std::string& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        spdlog::critical("Cannot open shader '{}'", path);
        return {};
    }
    size_t n = static_cast<size_t>(f.tellg());
    f.seekg(0);
    std::vector<uint8_t> d(n);
    f.read(reinterpret_cast<char*>(d.data()), std::streamsize(n));
    return d;
}

VkShaderModule makeModule(VkDevice dev, const std::vector<uint8_t>& spirv)
{
    VkShaderModuleCreateInfo mci { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mci.codeSize = spirv.size();
    mci.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule mod = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &mci, nullptr, &mod);
    return mod;
}

// One colour-attachment slot, filled the way every G-buffer pass wants it: LOAD
// (the sky seeds the image and each later pass overwrites what it covers) and
// STORE (the value must survive the render scope for the post pass and the FX
// chain). All three attachment sites use this so that growing the G-buffer is
// one call per lane rather than ten copied struct literals per site: the bug
// class it guards against is one site quietly left at three attachments while
// the pipelines declare five, which Vulkan faults at draw time, not at
// pipeline creation, and so escapes every build.
void attachColour(VkRenderingAttachmentInfo& a, VkImageView view)
{
    a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    a.imageView = view;
    a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
}

} // namespace

bool SplatPass::init(const Context& ctx)
{
    m_ctx = &ctx;
    VkDevice dev = ctx.device();

    // before any pipeline or image is built on it
    m_depthFormat = chooseDepthStencilFormat([&ctx](VkFormat f) {
        VkFormatProperties p {};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice(), f, &p);
        return p.optimalTilingFeatures;
    });
    if (m_depthFormat == VK_FORMAT_UNDEFINED) {
        spdlog::critical("splat: no depth/stencil format this GPU can draw and sample");
        return false;
    }

    VkDescriptorSetLayoutBinding b[18] = {};
    b[0] = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
             VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
             VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    b[2] = { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
             VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    b[3] = { 3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
             VkShaderStageFlags(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
                                VK_SHADER_STAGE_COMPUTE_BIT),
             nullptr };
    b[4] = { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
             VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
             nullptr }; // compact indirection
    // (5 and 6, the cull's per-frame buffers, live in its own set 1)
    b[7] = { 7, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
             VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; // frustum planes
    b[8] = { 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
             VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; // uHizWrite (Hi-Z build)
    b[9] = { 9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
             VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; // uHizRead (Hi-Z build)
    b[10] = { 10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
              VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; // uHizSampled (cull)
    // 11/12: the environment map and BRDF table of common_base.glsl
    b[11] = { 11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
              VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    b[12] = { 12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
              VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    b[13] = { 13, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
             VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }; // brush hover preview
    // texture atlas (sampler) + material table (UBO); always bound so the
    // shared detailAlbedo() branch is valid even when no textures exist
    b[13 + 1] = { 22, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                 VkShaderStageFlags(VK_SHADER_STAGE_FRAGMENT_BIT |
                                    VK_SHADER_STAGE_COMPUTE_BIT), nullptr };
    b[13 + 2] = { 23, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                 VkShaderStageFlags(VK_SHADER_STAGE_FRAGMENT_BIT |
                                    VK_SHADER_STAGE_COMPUTE_BIT), nullptr };
    // selected-layer rotate preview shared by the forward vertex stage and
    // the GPU cull compute stage
    b[13 + 3] = { 14, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                 VkShaderStageFlags(VK_SHADER_STAGE_VERTEX_BIT |
                                    VK_SHADER_STAGE_COMPUTE_BIT), nullptr };
    // explicit point lights (same binding as the SVO backend)
    b[17] = { 25, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
             VkShaderStageFlags(VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT),
             nullptr };
    // coarse irradiance volume (sampler3D, common_irradiance.glsl) - stage
    // mask mirrors binding 25 because the same shared header declares it and
    // both consumers (shadeSurfel in the fragment stage, shadeTerrain in the
    // SVO/tile compute stages) live behind it
    b[5] = { 26, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
              VkShaderStageFlags(VK_SHADER_STAGE_FRAGMENT_BIT |
                                 VK_SHADER_STAGE_COMPUTE_BIT),
              nullptr };
    b[6] = { 15, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
              VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; // OcclParams
    VkDescriptorSetLayoutCreateInfo li { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.bindingCount = 18;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &m_setLayout) != VK_SUCCESS)
        return false;

    VkPushConstantRange pc { VkShaderStageFlags(VK_SHADER_STAGE_VERTEX_BIT |
                                                VK_SHADER_STAGE_FRAGMENT_BIT |
                                                VK_SHADER_STAGE_COMPUTE_BIT),
                             0, sizeof(RaymarchPush) };
    VkPipelineLayoutCreateInfo pli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &m_setLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_layout) != VK_SUCCESS)
        return false;

    if (!createPipelines(VK_FORMAT_R16G16B16A16_SFLOAT))
        return false;

    // One set per frame slot (see kSlots): every count below is per set.
    VkDescriptorPoolSize sizes[4] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * kSlots },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4 * kSlots },
                                          { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 7 * kSlots },
                                          // 10 (Hi-Z sampled) + 11/12
                                          // (environment) + 22 (atlas) +
                                          // 26 (irradiance volume)
                                          { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5 * kSlots } };
    VkDescriptorPoolCreateInfo pi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pi.maxSets = kSlots;
    pi.poolSizeCount = 4;
    pi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &m_pool) != VK_SUCCESS)
        return false;

    VkDescriptorSetAllocateInfo ai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = m_pool;
    ai.descriptorSetCount = kSlots;
    const VkDescriptorSetLayout slotLayouts[kSlots] = { m_setLayout, m_setLayout,
                                                        m_setLayout };
    ai.pSetLayouts = slotLayouts;
    if (vkAllocateDescriptorSets(dev, &ai, m_sets) != VK_SUCCESS)
        return false;
    m_set = m_sets[0];
    // Every host-written per-frame buffer exists once per slot, and each
    // slot's set binds its own copy: the CPU fills slot N+1 while the GPU
    // still reads slot N.
    for (uint32_t s = 0; s < kSlots; ++s) {
        m_paramsBuf[s] = makeBuffer(ctx, 3 * sizeof(glm::vec4),
                                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                    VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!m_paramsBuf[s].buf || !m_paramsBuf[s].mapped)
            return false;
        glm::vec4 init[3] = { m_params, glm::vec4(m_radiusScale, 0.0f, 0.0f, 0.0f),
                              glm::vec4(0.0f, 0.0f, 0.0f, 0.0f) };
        memcpy(m_paramsBuf[s].mapped, init, sizeof(init));
        VkDescriptorBufferInfo pi3 { m_paramsBuf[s].buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                 m_sets[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                 nullptr, &pi3, nullptr };
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        // brush hover preview UBO (fragment tint of the affected splats)
        m_brushBuf[s] = makeBuffer(ctx, sizeof(m_brush), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                   VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!m_brushBuf[s].buf || !m_brushBuf[s].mapped)
            return false;
        memcpy(m_brushBuf[s].mapped, m_brush, sizeof(m_brush));
        VkDescriptorBufferInfo brushInfo { m_brushBuf[s].buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet wb { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                  m_sets[s], 13, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                  nullptr, &brushInfo, nullptr };
        vkUpdateDescriptorSets(dev, 1, &wb, 0, nullptr);
        // live selected-owner transform UBO (rotation + optional Move
        // translation); disabled by default
        m_rotBuf[s] = makeBuffer(ctx, sizeof(m_rot), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                 VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!m_rotBuf[s].buf || !m_rotBuf[s].mapped)
            return false;
        memcpy(m_rotBuf[s].mapped, m_rot, sizeof(m_rot));
        VkDescriptorBufferInfo ri { m_rotBuf[s].buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet wr { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                  m_sets[s], 14, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                  nullptr, &ri, nullptr };
        vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr);
        // occlusion parameters (occlEnabled + hizNumMips)
        m_occlBuf[s] = makeBuffer(ctx, 2 * sizeof(int), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                  VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!m_occlBuf[s].buf || !m_occlBuf[s].mapped)
            return false;
        int oc[2] = { 0, 0 }; // occlEnabled=0, hizNumMips=0
        memcpy(m_occlBuf[s].mapped, oc, sizeof(oc));
        VkDescriptorBufferInfo ocInfo { m_occlBuf[s].buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet woc { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                   m_sets[s], 15, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                   nullptr, &ocInfo, nullptr };
        vkUpdateDescriptorSets(dev, 1, &woc, 0, nullptr);
    }
    // No image based lighting is fed yet. Black images make the shaders' terms
    // add nothing on every GPU; left unbound they read as noise on some.
    if (!createBlackEnv(ctx))
        return false;
    for (VkDescriptorSet s : m_sets)
        bindBlackEnv(s);
    // per-frame indirect draw command buffers (one vkCmdDraw per visible
    // chunk would be ~12k API calls/frame; indirect collapses each opaque
    // pass to a single call)
    for (auto& c : m_drawCmds) {
        // the cull writes these too, as a storage buffer
        c = makeBuffer(ctx, kMaxChunkDraws * sizeof(VkDrawIndirectCommand),
                       VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!c.buf || !c.mapped)
            return false;
    }
    for (auto& c : m_waterCmds) {
        c = makeBuffer(ctx, kMaxChunkDraws * sizeof(VkDrawIndirectCommand),
                       VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                       VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!c.buf || !c.mapped)
            return false;
    }
    // compaction slots: slot -> surfel index, identity-filled at upload;
    // sized on demand in setSurfels (recreated when the set grows)
    if (!createCullPipeline())
        return false;
    for (auto& s : m_selBufs) {
        s = makeBuffer(ctx, kMaxChunkDraws * sizeof(uint32_t) * 4,
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!s.buf || !s.mapped)
            return false;
    }
    {
        const VkDescriptorPoolSize size { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 };
        VkDescriptorPoolCreateInfo cpool { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        cpool.maxSets = 3;
        cpool.poolSizeCount = 1;
        cpool.pPoolSizes = &size;
        if (vkCreateDescriptorPool(dev, &cpool, nullptr, &m_cullSetPool) != VK_SUCCESS)
            return false;
        const VkDescriptorSetLayout layouts[3] = { m_cullSetLayout, m_cullSetLayout,
                                                   m_cullSetLayout };
        VkDescriptorSetAllocateInfo cai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        cai.descriptorPool = m_cullSetPool;
        cai.descriptorSetCount = 3;
        cai.pSetLayouts = layouts;
        if (vkAllocateDescriptorSets(dev, &cai, m_cullSets) != VK_SUCCESS)
            return false;
        for (uint32_t i = 0; i < 3; ++i) {
            const VkDescriptorBufferInfo bufs[2] = {
                { m_selBufs[i].buf, 0, VK_WHOLE_SIZE },
                { m_drawCmds[i].buf, 0, VK_WHOLE_SIZE }
            };
            VkWriteDescriptorSet cw[2] = {};
            for (uint32_t k = 0; k < 2; ++k)
                cw[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_cullSets[i],
                          k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bufs[k],
                          nullptr };
            vkUpdateDescriptorSets(dev, 2, cw, 0, nullptr);
        }
    }
    for (auto& p : m_planesBuf) {
        p = makeBuffer(ctx, 6 * sizeof(glm::vec4), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                       VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!p.buf || !p.mapped)
            return false;
    }
    // The tile path is WIP and opt-in (VF_TILE=1). Its resources are large -
    // a 12M-entry dup stream alone is 48 MiB - so the default forward path
    // must not pay for them. m_tileReady stays false and record() keeps the
    // forward raster path (its tile branch already checks m_tileReady).
    if (const char* tileEnv = getenv("VF_TILE")) {
        if (atoi(tileEnv) != 0 && !initTileResources(ctx))
            return false;
    }
    return true;
}

// ---- tile splat path resources -------------------------------------------
// One descriptor set serves all tile compute pipelines (bindings cover the
// union; static bindings are written once here, per-reload images in
// setSurfels/updateDescriptors, per-frame slots in recordTile).
bool SplatPass::initTileResources(const Context& ctx)
{
    VkDevice dev = ctx.device();
    auto ssbo = [&](uint32_t b) {
        VkDescriptorSetLayoutBinding x {};
        x.binding = b;
        x.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        x.descriptorCount = 1;
        x.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        return x;
    };
    auto ubo = [&](uint32_t b) {
        VkDescriptorSetLayoutBinding x {};
        x.binding = b;
        x.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        x.descriptorCount = 1;
        x.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        return x;
    };
    auto simage = [&](uint32_t b) {
        VkDescriptorSetLayoutBinding x {};
        x.binding = b;
        x.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        x.descriptorCount = 1;
        x.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        return x;
    };
    auto sampler = [&](uint32_t b) {
        VkDescriptorSetLayoutBinding x {};
        x.binding = b;
        x.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        x.descriptorCount = 1;
        x.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        return x;
    };
    VkDescriptorSetLayoutBinding tb[27] = {
        ssbo(0), simage(1), simage(2), ubo(3), ssbo(4), ssbo(5), ssbo(6),
        ssbo(7), ubo(8), ssbo(9), ssbo(10), sampler(11), sampler(12),
        ssbo(13), simage(14), simage(15), ssbo(16), ssbo(17), ssbo(18),
        ssbo(19), ssbo(20), simage(21),
        // texture atlas (binding 22/23, same numbers as the forward layout
        // so the shared common_base.glsl declarations match both sets)
        sampler(22), ubo(23),
        // tile path cannot reuse forward binding 14 (HDR storage image), so
        // the same rotation UBO is mirrored at compute-only binding 24.
        ubo(24),
        // explicit point lights and their shadow maps (as in the forward set)
        ssbo(25),
        // coarse irradiance volume - same binding number as the forward set
        // so common_irradiance.glsl's single declaration serves both
        sampler(26)
    };
    // live bindings: 0 surfels, 1 height, 2 objvol, 3 splatUBO, 4 sel,
    // 5 counts/bases matrix, 6 tile offsets, 7 tile ends, 8 frame UBO,
    // 9 tile totals, 10 dup vals, 11/12 IBL (black parity), 14/15 hdr/gpos,
    // 20 slot-tripled dup total, 21 G-buffer normal, 22/23 texture atlas,
    // 24 selected-layer rotation UBO, 25 lights, 26 irradiance volume
    VkDescriptorSetLayoutCreateInfo tli { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    tli.bindingCount = 27;
    tli.pBindings = tb;
    if (vkCreateDescriptorSetLayout(dev, &tli, nullptr, &m_tileSetLayout) != VK_SUCCESS)
        return false;

    VkPushConstantRange tpc[1] = {};
    tpc[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    tpc[0].offset = 0;
    tpc[0].size = sizeof(RaymarchPush);
    VkPipelineLayoutCreateInfo tpli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    tpli.setLayoutCount = 1;
    tpli.pSetLayouts = &m_tileSetLayout;
    tpli.pushConstantRangeCount = 1;
    tpli.pPushConstantRanges = tpc;
    if (vkCreatePipelineLayout(dev, &tpli, nullptr, &m_tileLayout) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize tps[4] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 14 },
                                    { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 5 },
                                    { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 5 },
                                    // 11/12 IBL + 22 atlas + 26 irradiance
                                    { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 } };
    VkDescriptorPoolCreateInfo tpi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    tpi.maxSets = 1;
    tpi.poolSizeCount = 4;
    tpi.pPoolSizes = tps;
    if (vkCreateDescriptorPool(dev, &tpi, nullptr, &m_tilePool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo tai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    tai.descriptorPool = m_tilePool;
    tai.descriptorSetCount = 1;
    tai.pSetLayouts = &m_tileSetLayout;
    if (vkAllocateDescriptorSets(dev, &tai, &m_tileSet) != VK_SUCCESS)
        return false;

    auto makeCompute = [&](const char* name, VkPipeline* out,
                           const int32_t* specIds = nullptr,
                           const int32_t* specVals = nullptr, uint32_t nSpec = 0) {
        auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/" + name);
        if (spirv.empty())
            return false;
        VkShaderModule mod = makeModule(dev, spirv);
        if (!mod)
            return false;
        VkSpecializationMapEntry entries[3] = { { 0, 0, sizeof(int32_t) },
                                                { 1, sizeof(int32_t), sizeof(int32_t) },
                                                { 2, 2 * sizeof(int32_t), sizeof(int32_t) } };
        VkSpecializationInfo spec { nSpec, entries, nSpec * sizeof(int32_t), specVals };
        VkPipelineShaderStageCreateInfo st { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        st.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        st.module = mod;
        st.pName = "main";
        if (nSpec > 0)
            st.pSpecializationInfo = &spec;
        (void)specIds;
        VkComputePipelineCreateInfo cpi { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cpi.layout = m_tileLayout;
        cpi.stage = st;
        VkResult r = vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, out);
        vkDestroyShaderModule(dev, mod, nullptr);
        if (r != VK_SUCCESS) {
            spdlog::critical("splat: tile pipeline '{}' failed", name);
            return false;
        }
        return true;
    };
    int32_t zero = 0, one = 1;
    if (!makeCompute("splat_tile_bin.comp.spv", &m_tileBinCountPipe, nullptr, &zero, 1) ||
        !makeCompute("splat_tile_bin.comp.spv", &m_tileBinFillPipe, nullptr, &one, 1) ||
        !makeCompute("splat_tile_scan.comp.spv", &m_tileScanPipe, nullptr, &zero, 1) ||
        !makeCompute("splat_tile_base.comp.spv", &m_tileTotalsPipe, nullptr, &zero, 1) ||
        !makeCompute("splat_tile_base.comp.spv", &m_tileBasePipe, nullptr, &one, 1) ||
        !makeCompute("splat_tile_render.comp.spv", &m_tileRenderPipe))
        return false;

    auto devBuf = [&](VkDeviceSize bytes) {
        return makeBuffer(ctx, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, false);
    };
    auto devFillBuf = [&](VkDeviceSize bytes) {
        return makeBuffer(ctx, bytes,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                              VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, false);
    };
    m_tileTotals = devFillBuf(kMaxTiles * sizeof(uint32_t));
    m_tileOffsets = devBuf(kMaxTiles * sizeof(uint32_t));
    m_tileCursor = devBuf(kMaxTiles * sizeof(uint32_t));
    if (!m_tileTotals.buf || !m_tileOffsets.buf || !m_tileCursor.buf)
        return false;
    // dup stream capacity: measured hero totals x headroom (tuned via
    // VF_TILE_STATS); overflow falls back to the forward path for the rest
    // of the session (flag checked by the tile render + record)
    m_dupCap = 12 * 1024 * 1024;
    m_dupVals = devBuf(m_dupCap * sizeof(uint32_t));
    if (!m_dupVals.buf)
        return false;
    m_tileFrame = makeBuffer(ctx, 2 * sizeof(glm::vec4),
                             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                             VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    // slot-tripled totals: each frame slot owns 5 u32 (total + dx + overflow)
    // so record() can safely read the fence-complete value from 3 frames ago
    // for stats + the session fallback
    m_tileTotal = makeBuffer(ctx, 3 * 5 * sizeof(uint32_t),
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                             VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!m_tileFrame.buf || !m_tileFrame.mapped || !m_tileTotal.buf || !m_tileTotal.mapped)
        return false;
    memset(m_tileTotal.mapped, 0, 3 * 5 * sizeof(uint32_t));

    // static bindings (per-reload images + per-frame slots are rebound later;
    // the counts matrix (binding 5) is created on demand in recreateDepth)
    auto bufInfo = [&](Buffer& b) {
        VkDescriptorBufferInfo i { b.buf, 0, VK_WHOLE_SIZE };
        return i;
    };
    VkDescriptorBufferInfo bi[] = { bufInfo(m_tileOffsets), bufInfo(m_tileCursor),
                                    bufInfo(m_tileFrame),  bufInfo(m_tileTotals),
                                    bufInfo(m_dupVals),    bufInfo(m_tileTotal),
                                    bufInfo(m_paramsBuf[0]), bufInfo(m_rotBuf[0]) };
    const uint32_t bb[] = { 6, 7, 8, 9, 10, 20, 3, 24 };
    VkWriteDescriptorSet w[8] = {};
    for (int k = 0; k < 8; ++k) {
        w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[k].dstSet = m_tileSet;
        w[k].dstBinding = bb[k];
        w[k].descriptorCount = 1;
        w[k].descriptorType = (bb[k] == 8 || bb[k] == 3 || bb[k] == 24)
                                  ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                  : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[k].pBufferInfo = &bi[k];
    }
    vkUpdateDescriptorSets(dev, 8, w, 0, nullptr);
    bindBlackEnv(m_tileSet);

    m_tileReady = true;
    return true;
}

bool SplatPass::createPipelines(VkFormat hdrFormat)
{
    VkDevice dev = m_ctx->device();
    auto vsSpirv = loadSpirv(std::string(vf::shaderDir()) + "/splat.vert.spv");
    auto fsSpirv = loadSpirv(std::string(vf::shaderDir()) + "/splat.frag.spv");
    if (vsSpirv.empty() || fsSpirv.empty())
        return false;
    VkShaderModule vsm = makeModule(dev, vsSpirv);
    VkShaderModule fsm = makeModule(dev, fsSpirv);
    if (!vsm || !fsm)
        return false;

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vsm;
    stages[0].pName = "main";
    stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fsm;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo ia {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO
    };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo vp { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO
    };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms {
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO
    };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // Five colour attachments: HDR, G-buffer position, G-buffer normal, then the
    // two guidance lanes. They share the HDR target format deliberately, so the
    // guidance values stay linear HDR like the colour they were consumed to
    // produce — an 8-bit lane would re-quantise exactly the material response
    // it exists to preserve.
    VkFormat colorFmts[5] = { hdrFormat, hdrFormat, hdrFormat, hdrFormat, hdrFormat };
    VkPipelineRenderingCreateInfo prc { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    prc.colorAttachmentCount = 5;
    prc.pColorAttachmentFormats = colorFmts;

    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                             VK_DYNAMIC_STATE_DEPTH_BIAS };
    VkPipelineDynamicStateCreateInfo dy { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 3;
    dy.pDynamicStates = dyn;

    // Pass split: the opaque base (EQUAL vs the prepass depth, opaque
    // replace) seals the nearest surface; the opaque band blends the
    // front-surface Gaussian coverage over it (LESS with a rasterizer depth
    // bias supplied per frame via vkCmdSetDepthBias); the depth-only prepass
    // (PASS_MODE=3) writes the nearest full-disk plane depth for both the
    // resolve tests and the Hi-Z pyramid. No pass writes gl_FragDepth, so
    // early-Z rejects occluded fragments before shading. `blend` selects
    // SRC_ALPHA / ONE_MINUS_SRC_ALPHA colour blending for the band AND water
    // pipes; the shader emits premultiplied only on the water path,
    // preserving its historical col*a^2 accumulation. `colorWrite=false`
    // keeps the prepass from writing its undefined colour outputs.
    auto makePipe = [&](int skyMode, int passMode, bool depthTest,
                        bool depthWrite, VkCompareOp depthOp, bool blend,
                        bool depthBias, bool colorWrite,
                        VkFormat depthFmt, VkPipeline* out,
                        bool stencilCount = false, bool stencilSeal = false,
                        bool colourOnly = false) {
        VkSpecializationMapEntry entries[3] = { { 0, 0, sizeof(int32_t) },
                                                { 1, sizeof(int32_t), sizeof(int32_t) },
                                                { 2, 2 * sizeof(int32_t), sizeof(int32_t) } };
        // splat.vert: where the band passes' depth offset is applied
        int32_t specData[3] = { skyMode, passMode, floatDepth() ? 1 : 0 };
        VkSpecializationInfo spec { 3, entries, sizeof(specData), &specData };
        VkPipelineShaderStageCreateInfo st[2] = { stages[0], stages[1] };
        st[0].pSpecializationInfo = &spec;
        st[1].pSpecializationInfo = &spec;

        VkPipelineDepthStencilStateCreateInfo ds {
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO
        };
        ds.depthTestEnable = depthTest ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = depthOp;
        ds.stencilTestEnable = VK_FALSE;
        if (stencilCount) {
            // Every disk that survives the fragment's d2 discard increments the
            // stencil byte. Depth test is ALWAYS in this pipe and depth writes
            // are off, so this counts COVERAGE, not the nearest-surface race
            // the real depth prepass resolves. INCR_WRAP cannot get stuck at a
            // saturated value: even 300 overlapping grass disks wrap around
            // harmlessly, and all we ask later is "is this > 1?".
            ds.stencilTestEnable = VK_TRUE;
            VkStencilOpState op {};
            op.failOp = VK_STENCIL_OP_KEEP;
            op.passOp = VK_STENCIL_OP_INCREMENT_AND_WRAP;
            op.depthFailOp = VK_STENCIL_OP_KEEP;
            op.compareOp = VK_COMPARE_OP_ALWAYS;
            op.compareMask = 0xFF;
            op.writeMask = 0xFF;
            op.reference = 0;
            ds.front = op;
            ds.back = op;
        } else if (stencilSeal) {
            // The opaque base seal is only allowed where >= 2 disks cover the
            // pixel. Interior surfaces keep their opaque replacement (and the
            // depth band's reference), while a lone disk at the silhouette is
            // left translucent for the band pass to composite over the sky.
            ds.stencilTestEnable = VK_TRUE;
            VkStencilOpState op {};
            op.failOp = VK_STENCIL_OP_KEEP;
            op.passOp = VK_STENCIL_OP_KEEP;
            op.depthFailOp = VK_STENCIL_OP_KEEP;
            op.compareOp = VK_COMPARE_OP_GREATER;
            op.compareMask = 0xFF;
            op.writeMask = 0x00;  // read-only: do not disturb the count
            op.reference = 8;  // probe value; tune against interior bleed
            ds.front = op;
            ds.back = op;
        }

        VkPipelineColorBlendAttachmentState cba[5] = {};
        const VkColorComponentFlags mask =
            colorWrite ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)
                       : 0u;
        cba[0].colorWriteMask = mask;
        // colourOnly: the G-buffer keeps describing the surface underneath
        const VkColorComponentFlags gmask = colourOnly ? 0u : mask;
        cba[1].colorWriteMask = gmask;
        cba[2].colorWriteMask = gmask;
        cba[3].colorWriteMask = gmask;
        cba[4].colorWriteMask = gmask;
        // att0 (HDR): source-over for the translucent Gaussian/water paths.
        // att1 (G-buffer world pos), att2 (G-buffer shading normal), att3
        // (albedo/roughness) and att4 (lighting/reflectance) must never blend:
        // a material is not something you interpolate between two surfaces.
        cba[0].blendEnable = blend ? VK_TRUE : VK_FALSE;
        cba[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba[0].colorBlendOp = VK_BLEND_OP_ADD;
        cba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba[0].alphaBlendOp = VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo cb {
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO
        };
        cb.attachmentCount = 5;
        cb.pAttachments = cba;

        VkPipelineRenderingCreateInfo lprc = prc;
        lprc.depthAttachmentFormat = depthFmt;
        lprc.stencilAttachmentFormat = depthFmt;

        VkPipelineRasterizationStateCreateInfo rp = rs;
        rp.depthBiasEnable = depthBias ? VK_TRUE : VK_FALSE;

        VkGraphicsPipelineCreateInfo gpi { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        gpi.pNext = &lprc;
        gpi.stageCount = 2;
        gpi.pStages = st;
        gpi.pVertexInputState = &vi;
        gpi.pInputAssemblyState = &ia;
        gpi.pViewportState = &vp;
        gpi.pRasterizationState = &rp;
        gpi.pMultisampleState = &ms;
        gpi.pDepthStencilState = &ds;
        gpi.pColorBlendState = &cb;
        gpi.pDynamicState = &dy;
        gpi.layout = m_layout;
        // NOTE: spec points at stack `mode`, consumed synchronously by create.
        return vkCreateGraphicsPipelines(dev, m_ctx->pipelineCache(), 1, &gpi, nullptr, out) ==
               VK_SUCCESS;
    };

    const VkFormat kDepthFmt = m_depthFormat;
    bool ok =
        // the sky draws inside the depth rendering (it neither tests nor
        // writes), and in the tile path's rendering, which has no depth
        makePipe(1, 0, false, false, VK_COMPARE_OP_LESS, false,
                 false, true, kDepthFmt, &m_skyPipe) &&
        makePipe(1, 0, false, false, VK_COMPARE_OP_LESS, false,
                 false, true, VK_FORMAT_UNDEFINED, &m_skyFlatPipe) &&
        // Base seal: the nearest fragment (EQUAL against the prepass depth),
        // opaque replace, no blend. It also stands in for the geometry the
        // depth band rejects behind it, so the shader declines to seal
        // fragments too thin to do that (rims/overhangs) and lets the band
        // fade them. Early-Z drops every non-nearest fragment before shading.
        makePipe(0, 4, true, false, VK_COMPARE_OP_EQUAL, false,
                 false, true, kDepthFmt, &m_opaqueBasePipe) &&
        // Opaque band: pure Gaussian alpha, source-over; depth-tested against
        // the prepass depth with a dynamic negative depth bias
        // (vkCmdSetDepthBias), no write. Early-Z drops fragments farther
        // behind than the resolve tolerance before shading.
        makePipe(0, 1, true, false, VK_COMPARE_OP_LESS, true,
                 true, true, kDepthFmt, &m_opaquePipe) &&
        // Water: depth-tested against the prepass depth, no depth write.
        makePipe(0, 0, true, false, VK_COMPARE_OP_LESS, true,
                 false, true, kDepthFmt, &m_waterPipe) &&
        // Depth-only prepass (PASS_MODE=3): full-disk nearest plane depth
        // (fixed-function depth, no colour outputs).
        makePipe(0, 3, true, true, VK_COMPARE_OP_LESS, false,
                 false, false, kDepthFmt, &m_prepassPipe) &&
        // Coverage count: the SAME depth-only shader, but with depth ALWAYS and
        // no depth write, so every disk that survives the d2 discard increments
        // the stencil byte. This is the missing measurement that the old
        // sealAlpha heuristic was guessing at: it could only see the single
        // nearest fragment, so it darkened interiors to get soft silhouettes.
        makePipe(0, 3, true, false, VK_COMPARE_OP_ALWAYS, false,
                 false, false, kDepthFmt, &m_coveragePipe, true, false) &&
        // Base seal, but only where >= 2 disks cover the pixel: interiors keep
        // their opaque replacement, lone silhouette disks stay transparent.
        makePipe(0, 4, true, false, VK_COMPARE_OP_EQUAL, false,
                 false, true, kDepthFmt, &m_opaqueBaseCovPipe, false, true) &&
        // Rims of lone disks (3DGS): source-over like the band, colour only.
        makePipe(0, 6, true, false, VK_COMPARE_OP_LESS, true,
                 true, true, kDepthFmt, &m_rimPipe, false, false, true);

    // --mode 3dgs OIT pipelines. Same shader + descriptor layout, but a
    // different render-target contract:
    //   sky -> one attachment (the backdrop), no blend, no depth;
    //   splats -> attachment 0 sums premultiplied (colour*alpha, alpha),
    //             attachment 1 multiplies the destination by (1-alpha).
    // No depth test anywhere: every overlapping splat is shaded, which is how
    // a low-alpha front splat can reveal the ones behind it.
    auto makeOitPipe = [&](int skyMode, int passMode, bool isSky, VkPipeline* out) {
        VkSpecializationMapEntry entries[2] = { { 0, 0, sizeof(int32_t) },
                                                { 1, sizeof(int32_t), sizeof(int32_t) } };
        int32_t specData[2] = { skyMode, passMode };
        VkSpecializationInfo spec { 2, entries, sizeof(specData), &specData };
        VkPipelineShaderStageCreateInfo st[2] = { stages[0], stages[1] };
        st[0].pSpecializationInfo = &spec;
        st[1].pSpecializationInfo = &spec;

        VkPipelineDepthStencilStateCreateInfo ds {
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO
        };
        ds.depthTestEnable = VK_FALSE;
        ds.depthWriteEnable = VK_FALSE;
        ds.stencilTestEnable = VK_FALSE;

        const uint32_t nAtt = isSky ? 1u : 2u;
        VkFormat fmts[2] = { hdrFormat, hdrFormat };
        VkPipelineRenderingCreateInfo poit { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        poit.colorAttachmentCount = nAtt;
        poit.pColorAttachmentFormats = fmts;

        VkPipelineColorBlendAttachmentState cba[2] = {};
        for (uint32_t i = 0; i < nAtt; ++i)
            cba[i].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (!isSky) {
            // att0: additive premultiplied colour + alpha (Σc*a, Σa).
            cba[0].blendEnable = VK_TRUE;
            cba[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba[0].colorBlendOp = VK_BLEND_OP_ADD;
            cba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba[0].alphaBlendOp = VK_BLEND_OP_ADD;
            // att1: reveal *= (1-alpha). The fragment writes alpha to all
            // channels; ZERO src + ONE_MINUS_SRC_COLOR dst gives dst*(1-src).
            cba[1].blendEnable = VK_TRUE;
            cba[1].srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            cba[1].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
            cba[1].colorBlendOp = VK_BLEND_OP_ADD;
            cba[1].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            cba[1].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba[1].alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb {
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO
        };
        cb.attachmentCount = nAtt;
        cb.pAttachments = cba;

        VkPipelineRasterizationStateCreateInfo rp = rs;
        rp.depthBiasEnable = VK_FALSE;
        VkGraphicsPipelineCreateInfo gpi { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        gpi.pNext = &poit;
        gpi.stageCount = 2;
        gpi.pStages = st;
        gpi.pVertexInputState = &vi;
        gpi.pInputAssemblyState = &ia;
        gpi.pViewportState = &vp;
        gpi.pRasterizationState = &rp;
        gpi.pMultisampleState = &ms;
        gpi.pDepthStencilState = &ds;
        gpi.pColorBlendState = &cb;
        gpi.pDynamicState = &dy;
        gpi.layout = m_layout;
        return vkCreateGraphicsPipelines(dev, m_ctx->pipelineCache(), 1, &gpi, nullptr, out) ==
               VK_SUCCESS;
    };
    ok = ok &&
         makeOitPipe(1, 0, true, &m_oitSkyPipe) &&
         makeOitPipe(0, 5, false, &m_oitPipe);
    vkDestroyShaderModule(dev, vsm, nullptr);
    vkDestroyShaderModule(dev, fsm, nullptr);
    if (!ok)
        spdlog::critical("splat: graphics pipeline failed");
    return ok;
}

void SplatPass::bindSurfelBuffer()
{
    VkDescriptorBufferInfo bi0 { m_surfelBuf, 0, VK_WHOLE_SIZE };
    for (VkDescriptorSet s : m_sets) {
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 0, 0, 1,
                                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi0, nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
    if (m_tileReady) {
        VkDescriptorBufferInfo tbi { m_surfelBuf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet tw { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                  m_tileSet, 0, 0, 1,
                                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &tbi,
                                  nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &tw, 0, nullptr);
    }
}

void SplatPass::setTexAtlas(VkImageView view, VkSampler sampler, VkBuffer tableUbo)
{
    if (!m_ctx || view == VK_NULL_HANDLE || sampler == VK_NULL_HANDLE ||
        tableUbo == VK_NULL_HANDLE)
        return;
    const VkDescriptorImageInfo img { sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const VkDescriptorBufferInfo buf { tableUbo, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w[2] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 22, 0, 1,
             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 23, 0, 1,
             VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &buf, nullptr };
    for (VkDescriptorSet s : m_sets) {
        w[0].dstSet = s;
        w[1].dstSet = s;
        vkUpdateDescriptorSets(m_ctx->device(), 2, w, 0, nullptr);
    }
    // same bindings in the tile set (the compute path shares the shader
    // declarations, so both sets must carry them) - but only when the opt-in
    // tile path was actually created. Writing a null VkDescriptorSet crashes
    // the driver at startup with VF_TILE off.
    if (m_tileReady) {
        w[0].dstSet = m_tileSet;
        w[1].dstSet = m_tileSet;
        vkUpdateDescriptorSets(m_ctx->device(), 2, w, 0, nullptr);
    }
}

void SplatPass::setLights(const vf::voxel::LightUBO& lights)
{
    if (!m_ctx)
        return;
    if (!m_lightsBuf.buf)
        m_lightsBuf = makeBuffer(*m_ctx,
                                 sizeof(vf::voxel::LightUBO) + vf::voxel::LampShadowAtlas::gpuBytes(),
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                 VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!m_lightsBuf.buf || !m_lightsBuf.mapped)
        return;
    // The mapped lights buffer is read by an in-flight frame; drain the queue
    // before rewriting it (lights change on reload/edit, never per frame).
    vkQueueWaitIdle(m_ctx->graphicsQueue());
    memcpy(m_lightsBuf.mapped, &lights, sizeof(lights));
    vf::voxel::lampShadows().upload(static_cast<uint8_t*>(m_lightsBuf.mapped) + sizeof(lights),
                                    lights.posRadius, lights.count, m_shadowSeen);
    VkDescriptorBufferInfo info{ m_lightsBuf.buf, 0, VK_WHOLE_SIZE };
    // Bind binding 25 ONCE per set: the buffer never changes after creation,
    // and vkUpdateDescriptorSets on a set that in-flight frames still use is
    // undefined behaviour (no UPDATE_AFTER_BIND). Only the contents change.
    if (m_sets[0] && !m_lightsBound) {
        m_lightsBound = true;
        for (VkDescriptorSet s : m_sets) {
            VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 25,
                                     0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &info,
                                     nullptr };
            vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
        }
    }
    if (m_tileReady && m_lightsBoundTile != m_tileSet) {
        m_lightsBoundTile = m_tileSet;
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_tileSet, 25,
                                 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &info, nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
}

// Coarse irradiance volume (binding 26) into both descriptor sets. The view is
// owned by App (one 64^3 image, created once and only ever re-uploaded - see
// App::uploadIrradianceVolume); this owns the sampler. Called once, right
// after the first upload, so the descriptor never references an image whose
// pixels are not there yet.
void SplatPass::setIrrVolView(VkImageView view)
{
    if (!m_ctx || view == VK_NULL_HANDLE)
        return;
    if (!m_irrSampler) {
        VkSamplerCreateInfo sci { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        // LINEAR, not NEAREST: the bake stores one value per 1.6 m cell and
        // the shader asks for the irradiance at an arbitrary point, so a
        // NEAREST sampler would stair-step the term into visible blocks at
        // exactly the frequency the volume exists to smooth. CLAMP_TO_EDGE
        // matches irrVolumeUVW's own clamp, so a texel at the world edge
        // extends instead of wrapping to the opposite side.
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = 0.0f;
        if (vkCreateSampler(m_ctx->device(), &sci, nullptr, &m_irrSampler) != VK_SUCCESS) {
            spdlog::error("irradiance volume: sampler creation failed - binding 26 "
                          "left unbound (the term will read as absent)");
            m_irrSampler = VK_NULL_HANDLE;
            return;
        }
    }
    const VkDescriptorImageInfo img { m_irrSampler, view,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                             VK_NULL_HANDLE, 26, 0, 1,
                             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img,
                             nullptr, nullptr };
    for (VkDescriptorSet s : m_sets) {
        w.dstSet = s;
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
    // same binding in the tile set: the tile compute path includes the same
    // common_base.glsl declaration, so both sets must carry it - when it exists.
    if (m_tileReady) {
        w.dstSet = m_tileSet;
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
}

void SplatPass::setSurfels(const void* data, size_t bytes, size_t count,
                           const std::vector<uint32_t>& chunkRange, uint32_t waterStart,
                           const std::vector<uint32_t>& waterChunkRange,
                           const std::vector<uint32_t>& edgeStart,
                           const std::vector<uint32_t>& lod1Range,
                           const std::vector<uint32_t>& lod2Range,
                           const std::vector<uint32_t>& lod3Range,
                           const std::vector<uint32_t>& microStart)
{
    if (m_surfelBuf) {
        vmaDestroyBuffer(m_ctx->allocator(), m_surfelBuf, m_surfelAlloc);
        m_surfelBuf = VK_NULL_HANDLE;
        m_surfelAlloc = VK_NULL_HANDLE;
    }
    m_count = 0;
    m_waterStart = 0;
    m_chunkStart.clear();
    m_chunkCount.clear();
    m_chunkCap.clear();
    m_edgeStart.clear();
    m_microStart.clear();
    m_waterChunkRange.clear();
    m_lod1Range.clear();
    m_lod2Range.clear();
    m_lod3Range.clear();
    m_lod1Valid.clear();
    m_lod2Valid.clear();
    m_lod3Valid.clear();
    m_lodRingState.clear();
    m_opaqueCap = 0;
    m_opaqueHigh = 0;
    m_bufSlots = 0;
    static const uint32_t dummy = 0;
    const bool haveData = data && bytes;
    const uint32_t kChunks = 16 * 16 * 16;
    constexpr size_t kSurfelBytes = sizeof(vf::voxel::Surfel); // layout lives in surfelize.hpp
    const void* src = haveData ? data : &dummy;
    size_t up = haveData ? bytes : sizeof(dummy);
    std::vector<uint8_t> repack;
    if (haveData && chunkRange.size() == kChunks + 1) {
        m_lodRingState.assign(kChunks, 0);
        // --- paged repack: per-chunk slots with reserved capacity ----------
        const uint32_t opaqueTotal =
            std::min<uint32_t>(chunkRange[kChunks], uint32_t(count));
        const uint32_t waterStartC = std::min<uint32_t>(waterStart, uint32_t(count));
        // VF_SPLAT_NOPAD=1 lays chunks out contiguously (A/B for the paged
        // patch path): same draws, no reserved capacity.
        const bool pad = getenv("VF_SPLAT_NOPAD") == nullptr;
        m_chunkStart.assign(kChunks, 0);
        m_chunkCount.assign(kChunks, 0);
        m_chunkCap.assign(kChunks, 0);
        uint32_t cursor = 0;
        for (uint32_t c = 0; c < kChunks; ++c) {
            const uint32_t cnt = chunkRange[c + 1] >= chunkRange[c]
                                     ? chunkRange[c + 1] - chunkRange[c]
                                     : 0;
            const uint32_t cap = cnt + (pad ? std::max<uint32_t>(64, cnt / 8) : 0);
            m_chunkStart[c] = cursor;
            m_chunkCount[c] = cnt;
            m_chunkCap[c] = cap;
            cursor += cap;
        }
        m_opaqueCap = cursor + (pad ? std::max<uint32_t>(65536u, uint32_t(count) / 16) : 0);
        m_opaqueHigh = cursor;
        const uint32_t delta = m_opaqueCap - opaqueTotal;
        const size_t slots = size_t(count) + delta;
        repack.resize(slots * kSurfelBytes);
        std::memset(repack.data(), 0, repack.size());
        const uint8_t* srcBytes = static_cast<const uint8_t*>(src);
        for (uint32_t c = 0; c < kChunks; ++c) {
            const uint32_t cnt = m_chunkCount[c];
            if (!cnt)
                continue;
            std::memcpy(repack.data() + size_t(m_chunkStart[c]) * kSurfelBytes,
                        srcBytes + size_t(chunkRange[c]) * kSurfelBytes,
                        size_t(cnt) * kSurfelBytes);
        }
        // LOD ring + water tail moves by `delta` (it stays contiguous after
        // the padded opaque region)
        if (count > opaqueTotal)
            std::memcpy(repack.data() + (size_t(opaqueTotal) + delta) * kSurfelBytes,
                        srcBytes + size_t(opaqueTotal) * kSurfelBytes,
                        size_t(count - opaqueTotal) * kSurfelBytes);
        src = repack.data();
        up = repack.size();
        m_bufSlots = uint32_t(slots);
        m_count = slots;
        m_waterStart = waterStartC + delta;
        if (edgeStart.size() == kChunks + 1) {
            m_edgeStart.resize(kChunks + 1);
            for (uint32_t c = 0; c < kChunks; ++c) {
                const uint32_t parentCnt =
                    edgeStart[c] > chunkRange[c] ? edgeStart[c] - chunkRange[c] : 0;
                m_edgeStart[c] = m_chunkStart[c] +
                                 std::min(parentCnt, m_chunkCount[c]);
            }
            m_edgeStart[kChunks] = uint32_t(slots);
        }
        if (microStart.size() == kChunks + 1) {
            // Same per-chunk repack as edgeStart: base+edge parents first,
            // micro tail after; the split rides inside the chunk's slot.
            m_microStart.resize(kChunks + 1);
            for (uint32_t c = 0; c < kChunks; ++c) {
                const uint32_t parentCnt =
                    microStart[c] > chunkRange[c]
                        ? microStart[c] - chunkRange[c]
                        : 0;
                m_microStart[c] = m_chunkStart[c] +
                                  std::min(parentCnt, m_chunkCount[c]);
            }
            m_microStart[kChunks] = uint32_t(slots);
        }
        auto shiftRange = [&](const std::vector<uint32_t>& in,
                              std::vector<uint32_t>& out) {
            if (in.size() != kChunks + 1) {
                out.clear();
                return;
            }
            out.resize(kChunks + 1);
            for (size_t i = 0; i <= kChunks; ++i)
                out[i] = in[i] + delta;
        };
        shiftRange(waterChunkRange, m_waterChunkRange);
        shiftRange(lod1Range, m_lod1Range);
        shiftRange(lod2Range, m_lod2Range);
        shiftRange(lod3Range, m_lod3Range);
        m_lod1Valid.assign(m_lod1Range.empty() ? 0 : kChunks, 1);
        m_lod2Valid.assign(m_lod2Range.empty() ? 0 : kChunks, 1);
        m_lod3Valid.assign(m_lod3Range.empty() ? 0 : kChunks, 1);
    } else if (haveData) {
        // legacy: no chunking info, keep the flat stream as-is
        m_waterStart = waterStart;
        m_count = count;
        m_bufSlots = uint32_t(up / kSurfelBytes);
        m_edgeStart = edgeStart;
        m_microStart = microStart;
        m_waterChunkRange = waterChunkRange;
        m_lod1Range = lod1Range;
        m_lod2Range = lod2Range;
        m_lod3Range = lod3Range;
        m_lod1Valid.assign(lod1Range.size() == kChunks + 1 ? kChunks : 0, 1);
        m_lod2Valid.assign(lod2Range.size() == kChunks + 1 ? kChunks : 0, 1);
        m_lod3Valid.assign(lod3Range.size() == kChunks + 1 ? kChunks : 0, 1);
    }

    Buffer staging = makeBuffer(*m_ctx, up, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!staging.buf || !src)
        return;
    memcpy(staging.mapped, src, up);
    // the whole world is one storage binding; some phone GPUs cap those low
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(m_ctx->physicalDevice(), &props);
    if (up > props.limits.maxStorageBufferRange)
        spdlog::error("splat: the {} MiB surfel buffer exceeds this GPU's {} MiB "
                      "storage binding limit", up >> 20,
                      props.limits.maxStorageBufferRange >> 20);
    else
        spdlog::info("splat: surfel buffer {} MiB", up >> 20);
    VkBufferCreateInfo bi { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = up;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_SRC_BIT; // read back to seed live edits
    VmaAllocationCreateInfo ai {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    bool ok = vmaCreateBuffer(m_ctx->allocator(), &bi, &ai, &m_surfelBuf, &m_surfelAlloc,
                              nullptr) == VK_SUCCESS;
    if (ok) {
        ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
            VkBufferCopy c { 0, 0, up };
            vkCmdCopyBuffer(cmd, staging.buf, m_surfelBuf, 1, &c);
        });
    }
    destroyBuffer(*m_ctx, staging);
    if (!ok)
        return;
    ++m_surfelGeneration;
    bindSurfelBuffer();
    // Compaction indirection: ONE uint32 per slot (slot -> surfel index). The
    // GPU cull pre-pass rewrites each entry's range per frame; with culling
    // disabled identity keeps the VS path equivalent to the direct index.
    // It used to be sized from `up` (the 80 B surfel stream), a 20x
    // over-allocation: ~261 MiB of the ~0.9 GiB renderer footprint. The
    // growth path below now resizes it explicitly.
    const size_t need = size_t(m_bufSlots) * sizeof(uint32_t);
    if (need > m_compactBytes) {
        if (m_compactBuf.buf)
            destroyBuffer(*m_ctx, m_compactBuf);
        m_compactBuf = makeBuffer(*m_ctx, need,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, false);
        m_compactBytes = m_compactBuf.buf ? need : 0;
        if (!m_compactBuf.buf)
            return;
        Buffer idStaging = makeBuffer(*m_ctx, need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                      VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (idStaging.mapped) {
            auto* ids = static_cast<uint32_t*>(idStaging.mapped);
            for (size_t i = 0; i < need / 4; ++i)
                ids[i] = uint32_t(i);
            m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
                VkBufferCopy c { 0, 0, need };
                vkCmdCopyBuffer(cmd, idStaging.buf, m_compactBuf.buf, 1, &c);
            });
        }
        destroyBuffer(*m_ctx, idStaging);
    }
    VkDescriptorBufferInfo ci0 { m_compactBuf.buf, 0, VK_WHOLE_SIZE };
    for (uint32_t s = 0; s < kSlots; ++s) {
        VkWriteDescriptorSet wc { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                  m_sets[s], 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                  nullptr, &ci0, nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &wc, 0, nullptr);
        // cull-only bindings: frustum planes (7) and occlusion parameters (15)
        VkDescriptorBufferInfo plInfo { m_planesBuf[s].buf, 0, VK_WHOLE_SIZE };
        VkDescriptorBufferInfo ocInfo { m_occlBuf[s].buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet wcc[2] = {};
        wcc[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_sets[s], 7, 0, 1,
                   VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &plInfo, nullptr };
        wcc[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_sets[s], 15, 0, 1,
                   VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ocInfo, nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 2, wcc, 0, nullptr);
    }
}

uint32_t SplatPass::readChunkSurfels(uint32_t chunk, std::vector<uint8_t>& out,
                                      uint32_t* edgeCount)
{
    constexpr size_t kSurfelBytes = sizeof(vf::voxel::Surfel); // layout lives in surfelize.hpp
    out.clear();
    if (edgeCount)
        *edgeCount = 0;
    if (!m_surfelBuf || chunk >= m_chunkStart.size() || m_count == 0)
        return 0;
    uint32_t start = m_chunkStart[chunk];
    uint32_t end = start + m_chunkCount[chunk];
    if (edgeCount && m_edgeStart.size() == 16 * 16 * 16 + 1) {
        const uint32_t edge = std::min(std::max(m_edgeStart[chunk], start), end);
        *edgeCount = end - edge;
    }
    if (end <= start)
        return 0;
    const size_t bytes = size_t(end - start) * kSurfelBytes;
    vkDeviceWaitIdle(m_ctx->device());
    Buffer staging = makeBuffer(*m_ctx, bytes,
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!staging.buf || !staging.mapped)
        return 0;
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferCopy c { size_t(start) * kSurfelBytes, 0, bytes };
        vkCmdCopyBuffer(cmd, m_surfelBuf, staging.buf, 1, &c);
    });
    if (ok) {
        out.resize(bytes);
        memcpy(out.data(), staging.mapped, bytes);
    }
    destroyBuffer(*m_ctx, staging);
    return ok ? end - start : 0;
}

bool SplatPass::growOpaque(uint32_t minExtra){
    if (!m_surfelBuf)
        return false;
    constexpr size_t kSurfelBytes = sizeof(vf::voxel::Surfel); // layout lives in surfelize.hpp
    const uint32_t extra =
        std::max<uint32_t>(std::max<uint32_t>(m_opaqueCap / 2, 4096u), minExtra);
    const uint32_t tailSlots = m_bufSlots - m_opaqueCap;
    const size_t newBytes = size_t(m_bufSlots + extra) * kSurfelBytes;
    VkBufferCreateInfo bi { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = newBytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VmaAllocationCreateInfo ai {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VkBuffer nb = VK_NULL_HANDLE;
    VmaAllocation na = VK_NULL_HANDLE;
    if (vmaCreateBuffer(m_ctx->allocator(), &bi, &ai, &nb, &na, nullptr) != VK_SUCCESS)
        return false;
    const VkBuffer old = m_surfelBuf;
    const VmaAllocation oa = m_surfelAlloc;
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferCopy head { 0, 0, size_t(m_opaqueCap) * kSurfelBytes };
        vkCmdCopyBuffer(cmd, old, nb, 1, &head);
        if (tailSlots) {
            VkBufferCopy tail { size_t(m_opaqueCap) * kSurfelBytes,
                                size_t(m_opaqueCap + extra) * kSurfelBytes,
                                size_t(tailSlots) * kSurfelBytes };
            vkCmdCopyBuffer(cmd, old, nb, 1, &tail);
        }
    });
    if (!ok) {
        vmaDestroyBuffer(m_ctx->allocator(), nb, na);
        return false;
    }
    vmaDestroyBuffer(m_ctx->allocator(), old, oa);
    m_surfelBuf = nb;
    m_surfelAlloc = na;
    // the tail moved by `extra`; the opaque free space grew in between
    auto shift = [&](std::vector<uint32_t>& v) {
        for (uint32_t& x : v)
            x += extra;
    };
    shift(m_waterChunkRange);
    shift(m_lod1Range);
    shift(m_lod2Range);
    shift(m_lod3Range);
    m_waterStart += extra;
    m_opaqueCap += extra;
    m_bufSlots += extra;
    m_count += extra;
    // The compaction indirection is 4 B per slot, so it must grow with the
    // slot count (the old 80 B/slot allocation hid this need). Re-identity
    // the whole buffer: the cull pass rewrites the drawn ranges each frame,
    // and a slot whose entry is stale would draw the wrong surfel.
    const size_t compactBytes = size_t(m_bufSlots) * sizeof(uint32_t);
    if (compactBytes > m_compactBytes) {
        if (m_compactBuf.buf)
            destroyBuffer(*m_ctx, m_compactBuf);
        m_compactBuf = makeBuffer(*m_ctx, compactBytes,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, false);
        m_compactBytes = m_compactBuf.buf ? compactBytes : 0;
        if (!m_compactBuf.buf)
            return false;
        VkDescriptorBufferInfo ci { m_compactBuf.buf, 0, VK_WHOLE_SIZE };
        for (VkDescriptorSet s : m_sets) {
            VkWriteDescriptorSet wc { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                      s, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                      nullptr, &ci, nullptr };
            vkUpdateDescriptorSets(m_ctx->device(), 1, &wc, 0, nullptr);
        }
        writeCompactIdentity(0, m_bufSlots);
    }
    bindSurfelBuffer();
    return true;
}

// The vertex shader resolves every instance through uCompact, so a slot whose
// indirection entry is stale renders the wrong surfel. Identity = slot index.
void SplatPass::writeCompactIdentity(uint32_t first, uint32_t count)
{
    if (!count || !m_compactBuf.buf)
        return;
    Buffer ids = makeBuffer(*m_ctx, size_t(count) * sizeof(uint32_t),
                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!ids.buf || !ids.mapped)
        return;
    auto* p = static_cast<uint32_t*>(ids.mapped);
    for (uint32_t i = 0; i < count; ++i)
        p[i] = first + i;
    m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferCopy c { 0, size_t(first) * sizeof(uint32_t),
                         size_t(count) * sizeof(uint32_t) };
        vkCmdCopyBuffer(cmd, ids.buf, m_compactBuf.buf, 1, &c);
    });
    destroyBuffer(*m_ctx, ids);
}

void SplatPass::patchChunkSurfels(uint32_t chunk, const void* data, size_t bytes,
                                  size_t count, uint32_t edgeCount)
{
    constexpr size_t kSurfelBytes = sizeof(vf::voxel::Surfel); // layout lives in surfelize.hpp
    if (!m_surfelBuf || bytes != count * kSurfelBytes ||
        (count > 0 && !data) || chunk >= m_chunkStart.size())
        return;
    vkDeviceWaitIdle(m_ctx->device()); // no in-flight frame may read the buffer
    if (count == 0) {
        // A chunk whose run became empty (an undone stroke was its only
        // content) must stop drawing: the old run is still in its slot, so
        // zeroing the view is enough - no copy and no relocation. Skipping
        // this left the removed geometry on screen (the empty vector's data()
        // is null, which used to trip the null-data guard above).
        m_chunkCount[chunk] = 0;
        if (m_edgeStart.size() == 16 * 16 * 16 + 1)
            m_edgeStart[chunk] = m_chunkStart[chunk];
        if (m_lod1Valid.size() == 16 * 16 * 16)
            m_lod1Valid[chunk] = 0;
        if (m_lod2Valid.size() == 16 * 16 * 16)
            m_lod2Valid[chunk] = 0;
        if (m_lod3Valid.size() == 16 * 16 * 16)
            m_lod3Valid[chunk] = 0;
        if (chunk < m_lodRingState.size())
            m_lodRingState[chunk] = 0;
        if (m_microStart.size() == 16 * 16 * 16 + 1)
            m_microStart[chunk] = m_chunkStart[chunk];
        return;
    }
    uint32_t base = m_chunkStart[chunk];
    uint32_t cap = m_chunkCap[chunk];
    const bool relocate = count > cap;
    if (relocate) {
        const uint32_t newCap = count + std::max<uint32_t>(64, count / 8);
        if (m_opaqueHigh + newCap > m_opaqueCap) {
            if (!growOpaque(m_opaqueHigh + newCap - m_opaqueCap))
                return;
        }
        base = m_opaqueHigh;
        m_opaqueHigh += newCap;
        cap = newCap;
        m_chunkStart[chunk] = base;
        m_chunkCap[chunk] = newCap;
    }
    if (getenv("VF_TRACE"))
        spdlog::info("splat patch chunk {}: {} surfels cap {} base {} {} (slots {} "
                     "compact {})",
                     chunk, count, cap, base, relocate ? "(relocated)" : "",
                     m_bufSlots, m_compactBytes / 4);
    Buffer staging = makeBuffer(*m_ctx, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!staging.buf || !staging.mapped) {
        destroyBuffer(*m_ctx, staging); // was leaked on this early return
        return;
    }
    memcpy(staging.mapped, data, bytes);
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferCopy c { 0, size_t(base) * kSurfelBytes, bytes };
        vkCmdCopyBuffer(cmd, staging.buf, m_surfelBuf, 1, &c);
    });
    destroyBuffer(*m_ctx, staging);
    if (!ok)
        return;
    ++m_surfelGeneration;
    // keep the identity compaction entries fresh for the patched slots (the
    // per-frame cull pass rewrites them for drawn ranges anyway)
    writeCompactIdentity(base, uint32_t(count));
    m_chunkCount[chunk] = uint32_t(count);
    // LiveEditor sends [base parents | edge bridges]. The edge bridges stay
    // in the always-on base draw and carry the same owner metadata as their
    // parents.
    if (m_edgeStart.size() == 16 * 16 * 16 + 1) {
        const uint32_t edgeEnd =
            edgeCount == UINT32_MAX ? uint32_t(count) : edgeCount;
        m_edgeStart[chunk] = base + std::min(edgeEnd, uint32_t(count));
    }
    if (m_lod1Valid.size() == 16 * 16 * 16)
        m_lod1Valid[chunk] = 0;
    if (m_lod2Valid.size() == 16 * 16 * 16)
        m_lod2Valid[chunk] = 0;
    if (m_lod3Valid.size() == 16 * 16 * 16)
        m_lod3Valid[chunk] = 0;
    if (chunk < m_lodRingState.size())
        m_lodRingState[chunk] = 0;
    // The patch's micro split is unknown here (LiveEditor sends one run), so
    // the chunk draws its full patched run until the next full upload.
    if (m_microStart.size() == 16 * 16 * 16 + 1)
        m_microStart[chunk] = m_chunkStart[chunk] + m_chunkCount[chunk];
}

bool SplatPass::createCullPipeline()
{
    VkDevice dev = m_ctx->device();
    auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/splat_cull.comp.spv");
    if (spirv.empty())
        return false;
    VkShaderModule mod = makeModule(dev, spirv);
    if (!mod)
        return false;
    // set 0 as everywhere else, set 1 = this frame's selection and commands
    const VkDescriptorSetLayoutBinding own[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }
    };
    VkDescriptorSetLayoutCreateInfo sli { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    sli.bindingCount = 2;
    sli.pBindings = own;
    if (vkCreateDescriptorSetLayout(dev, &sli, nullptr, &m_cullSetLayout) != VK_SUCCESS)
        return false;
    const VkDescriptorSetLayout sets[2] = { m_setLayout, m_cullSetLayout };
    const VkPushConstantRange pc { VkShaderStageFlags(VK_SHADER_STAGE_VERTEX_BIT |
                                                      VK_SHADER_STAGE_FRAGMENT_BIT |
                                                      VK_SHADER_STAGE_COMPUTE_BIT),
                                   0, sizeof(RaymarchPush) };
    VkPipelineLayoutCreateInfo pli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_cullLayout) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.layout = m_cullLayout;
    cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = mod;
    cpi.stage.pName = "main";
    VkResult r = vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, &m_cullPipe);
    vkDestroyShaderModule(dev, mod, nullptr);
    if (r != VK_SUCCESS) {
        spdlog::critical("splat: cull pipeline failed");
        return false;
    }
    return true;
}

// Parity images for the tile set's IBL bindings (11/12): the forward
// graphics pipelines never bind them (reads return zero on this driver),
// so the tile path gets explicit black images to match bit-for-bit.
void SplatPass::bindBlackEnv(VkDescriptorSet set) const
{
    const VkDescriptorImageInfo images[2] = {
        { m_blackSampler, m_blackCube.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { m_blackSampler, m_blackLut.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }
    };
    VkWriteDescriptorSet w[2] = {};
    for (uint32_t i = 0; i < 2; ++i)
        w[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 11 + i, 0, 1,
                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[i], nullptr, nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 2, w, 0, nullptr);
}

bool SplatPass::createBlackEnv(const Context& ctx)
{
    VkDevice dev = ctx.device();
    // 1x1 black 2D LUT via the shared helpers
    m_blackLut = makeImage2D(ctx, 1, 1, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT);
    if (!m_blackLut.img)
        return false;
    static const uint64_t zero64[2] = { 0, 0 };
    if (!uploadToImage3D(ctx, m_blackLut, zero64, sizeof(zero64)))
        return false;
    // 1x1x6 black cubemap (raw Vulkan: layer count + cube view)
    VkImageCreateInfo ii { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ii.extent = { 1, 1, 1 };
    ii.mipLevels = 1;
    ii.arrayLayers = 6;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ii.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    VmaAllocationCreateInfo ai {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    m_blackCube.extent = { 1, 1, 1 };
    m_blackCube.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    if (vmaCreateImage(ctx.allocator(), &ii, &ai, &m_blackCube.img,
                       &m_blackCube.alloc, nullptr) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vi { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = m_blackCube.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    vi.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
    if (vkCreateImageView(dev, &vi, nullptr, &m_blackCube.view) != VK_SUCCESS)
        return false;
    if (!ctx.immediateSubmit([&](VkCommandBuffer cmd) {
            vf::transitionImage(cmd, m_blackCube.img, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_UNDEFINED,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                                VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                VK_ACCESS_2_TRANSFER_WRITE_BIT, 6);
            VkClearColorValue zv {};
            VkImageSubresourceRange range { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
            vkCmdClearColorImage(cmd, m_blackCube.img,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zv, 1, &range);
            vf::transitionImage(cmd, m_blackCube.img, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                VK_ACCESS_2_SHADER_READ_BIT, 6);
        }))
        return false;
    VkSamplerCreateInfo sci { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 5.0f;
    return vkCreateSampler(dev, &sci, nullptr, &m_blackSampler) == VK_SUCCESS;
}

// ---- tile splat path ------------------------------------------------------
// Bin -> scan -> fill -> radix-sort x4 -> register-blend, all compute.
// computeDraws() already produced the far->near opaque entries
// (m_cpuDraws) plus the unsorted water entries (m_cpuWaterDraws); the tile
// submission concatenates both (water pass bit = 1, after opaque).
void SplatPass::recordTile(VkCommandBuffer cmd, const RaymarchPush& push,
                           VkExtent2D extent, uint32_t nDraws)
{
    const uint32_t W = extent.width, H = extent.height;
    const uint32_t tilesX = (W + kTilePx - 1) / kTilePx;
    const uint32_t tilesY = (H + kTilePx - 1) / kTilePx;
    const uint32_t nTiles = tilesX * tilesY;
    const uint32_t nEntries = nDraws + m_waterDraws;

    // stale slot read (3 frames old, fence-complete): dup total for stats,
    // overflow flag for the session fallback. The buffer is host-visible
    // but GPU-written, so invalidate first (no-op when coherent).
    vmaInvalidateAllocation(m_ctx->allocator(), m_tileTotal.alloc, 0, VK_WHOLE_SIZE);
    auto* totals = static_cast<uint32_t*>(m_tileTotal.mapped);
    const uint32_t staleTotal = totals ? totals[m_cmdSlot * 5 + 0] : 0;
    const uint32_t staleOverflow = totals ? totals[m_cmdSlot * 5 + 4] : 0;
    if (staleOverflow && !m_tileDisabled) {
        m_tileDisabled = true;
        spdlog::warn("splat tile: dup stream overflow (>{}M) - forward fallback",
                     m_dupCap / (1024 * 1024));
    }
    if (getenv("VF_TRACE") && int(push.b.w) % 60 == 0)
        spdlog::info("splat tile: {} entries ({} opaque + {} water), {}x{} tiles, "
                     "dups {} (cap {}M){}",
                     nEntries, nDraws, m_waterDraws, tilesX, tilesY, staleTotal,
                     m_dupCap / (1024 * 1024),
                     m_tileDisabled ? " [FALLBACK]" : "");
    ++m_tileFrames;

    // active selection slot into the tile set
    VkDescriptorBufferInfo selInfo { m_selBufs[m_cmdSlot].buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet ws { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_tileSet,
                              4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                              nullptr, &selInfo, nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 1, &ws, 0, nullptr);
    auto* sel = static_cast<uint32_t*>(m_selBufs[m_cmdSlot].mapped);
    if (sel) {
        for (uint32_t i = 0; i < nDraws; ++i) {
            sel[i * 4 + 0] = m_cpuDraws[i].firstInstance;
            sel[i * 4 + 1] = m_cpuDraws[i].instanceCount;
            sel[i * 4 + 2] = 0; // opaque pass bit
            sel[i * 4 + 3] = 0;
        }
        for (uint32_t k = 0; k < m_waterDraws; ++k) {
            const uint32_t i = nDraws + k;
            sel[i * 4 + 0] = m_cpuWaterDraws[k].firstInstance;
            sel[i * 4 + 1] = m_cpuWaterDraws[k].instanceCount;
            sel[i * 4 + 2] = 1; // water pass bit
            sel[i * 4 + 3] = 0;
        }
    }
    if (m_tileFrame.mapped) {
        auto* f = static_cast<glm::vec4*>(m_tileFrame.mapped);
        f[0] = glm::vec4(float(tilesX), float(tilesY), float(nEntries), float(nTiles));
        f[1] = glm::vec4(float(m_dupCap), float(m_cmdSlot), 0.0f, 0.0f);
    }

    auto cbar = [&](VkAccessFlags2 srcA, VkAccessFlags2 dstA,
                    VkPipelineStageFlags2 srcS = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                    VkPipelineStageFlags2 dstS = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) {
        VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        mb.srcStageMask = srcS;
        mb.srcAccessMask = srcA;
        mb.dstStageMask = dstS;
        mb.dstAccessMask = dstA;
        VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &di);
    };
    // host-written selection/frame -> compute reads
    cbar(VK_ACCESS_2_HOST_WRITE_BIT,
         VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT,
         VK_PIPELINE_STAGE_2_HOST_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_tileLayout, 0, 1,
                            &m_tileSet, 0, nullptr);
    vkCmdPushConstants(cmd, m_tileLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push),
                       &push);
    auto bindCompute = [&](VkPipeline pipe) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_tileLayout, 0, 1,
                                &m_tileSet, 0, nullptr);
        vkCmdPushConstants(cmd, m_tileLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(push), &push);
    };

    // sky first (same fullscreen triangle as the forward path; the tile
    // pass initializes per-pixel state from the settled sky)
    {
        VkRenderingAttachmentInfo colors[5] = {};
        attachColour(colors[0], m_hdrView);
        attachColour(colors[1], m_gposView);
        attachColour(colors[2], m_gnormView);
        attachColour(colors[3], m_galbView);
        attachColour(colors[4], m_gmatView);
        VkRenderingInfo ri { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, extent };
        ri.layerCount = 1;
        ri.colorAttachmentCount = 5;
        ri.pColorAttachments = colors;
        vkCmdBeginRendering(cmd, &ri);
        VkViewport vp { 0.0f, 0.0f, float(extent.width), float(extent.height),
                        0.0f, 1.0f };
        VkRect2D sc { { 0, 0 }, extent };
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1,
                                &m_set, 0, nullptr);
        vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                           0, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_skyFlatPipe);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
    }

    if (nEntries == 0) {
        m_cmdSlot = (m_cmdSlot + 1) % 3;
        return; // sky only
    }

    // bin counts
    // zero the live (tile x entry) slice of the counts matrix
    vkCmdFillBuffer(cmd, m_tileCounts.buf, 0,
                    VkDeviceSize(nTiles) * nEntries * 4, 0);
    cbar(VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
         VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    bindCompute(m_tileBinCountPipe);
    vkCmdDispatch(cmd, nEntries, 1, 1);
    cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    // per-tile totals from the counts matrix
    bindCompute(m_tileTotalsPipe);
    vkCmdDispatch(cmd, (nTiles + 63) / 64, 1, 1);
    cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    // tile offsets + ends + total (+ overflow flag)
    bindCompute(m_tileScanPipe);
    vkCmdDispatch(cmd, 1, 1, 1);
    cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    // counts -> exclusive entry-prefix bases (overwrites the matrix in place)
    bindCompute(m_tileBasePipe);
    vkCmdDispatch(cmd, (nTiles + 63) / 64, 1, 1);
    cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    // fill dups at base[tile][entry] + localIdx (no atomics, exact order)
    bindCompute(m_tileBinFillPipe);
    vkCmdDispatch(cmd, nEntries, 1, 1);
    cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    // unified register blend
    bindCompute(m_tileRenderPipe);
    vkCmdDispatch(cmd, tilesX, tilesY, 1);
    cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    m_cmdSlot = (m_cmdSlot + 1) % 3;
}

bool SplatPass::createDepthResources(uint32_t w, uint32_t h)
{
    // Hi-Z pyramid (R32F), with as many mips as Vulkan allows for the size
    uint32_t nm = 1;
    for (uint32_t side = std::max(w, h); side > 1; side >>= 1)
        ++nm;
    nm = std::min(nm, kMaxHiZMips);
    // A resize (or a new Android surface) lands here again: free the old
    // pyramid's views and sampler, not just forget them.
    for (auto& v : m_hizViews) {
        if (v)
            vkDestroyImageView(m_ctx->device(), v, nullptr);
        v = VK_NULL_HANDLE;
    }
    if (m_hizSampledView)
        vkDestroyImageView(m_ctx->device(), m_hizSampledView, nullptr);
    m_hizSampledView = VK_NULL_HANDLE;
    if (m_hizSampler)
        vkDestroySampler(m_ctx->device(), m_hizSampler, nullptr);
    m_hizSampler = VK_NULL_HANDLE;
    destroyImage3D(*m_ctx, m_hiz);
    m_hizNumMips = nm;
    VkImageCreateInfo ii { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R32_SFLOAT;
    ii.extent = {w, h, 1};
    ii.mipLevels = nm;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ai {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(m_ctx->allocator(), &ii, &ai, &m_hiz.img, &m_hiz.alloc, nullptr) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vi { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = m_hiz.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R32_SFLOAT;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, nm, 0, 1 };
    if (vkCreateImageView(m_ctx->device(), &vi, nullptr, &m_hiz.view) != VK_SUCCESS)
        return false;
    m_hiz.format = VK_FORMAT_R32_SFLOAT;
    m_hiz.extent = {w, h, 1};
    // per-mip storage views
    for (uint32_t i = 0; i < nm; ++i) {
        VkImageViewCreateInfo vii { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vii.image = m_hiz.img; vii.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vii.format = VK_FORMAT_R32_SFLOAT;
        vii.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, 1 };
        if (vkCreateImageView(m_ctx->device(), &vii, nullptr, &m_hizViews[i]) != VK_SUCCESS)
            return false;
    }
    // sampled view covering all mips
    if (vkCreateImageView(m_ctx->device(), &vi, nullptr, &m_hizSampledView) != VK_SUCCESS)
        return false;
    VkSamplerCreateInfo sci { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = float(nm);
    if (vkCreateSampler(m_ctx->device(), &sci, nullptr, &m_hizSampler) != VK_SUCCESS)
        return false;
    {
        // the cull samples the pyramid (binding 10); view and sampler only
        // change here
        const VkDescriptorImageInfo hizDi { m_hizSampler, m_hizSampledView,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        for (VkDescriptorSet s : m_sets) {
            const VkWriteDescriptorSet wHiz { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                              nullptr, s, 10, 0, 1,
                                              VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                              &hizDi, nullptr, nullptr };
            vkUpdateDescriptorSets(m_ctx->device(), 1, &wHiz, 0, nullptr);
        }
    }
    // A view for sampling may name the depth OR the stencil aspect, never both
    // like the attachment's view.
    VkImageViewCreateInfo dvi { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    dvi.image = m_depth.img;
    dvi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    dvi.format = m_depthFormat;
    dvi.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
    if (vkCreateImageView(m_ctx->device(), &dvi, nullptr, &m_depthSampleView) != VK_SUCCESS)
        return false;
    // depth sampler for the Hi-Z mip0 source
    if (m_depthSampler) {
        vkDestroySampler(m_ctx->device(), m_depthSampler, nullptr);
        m_depthSampler = VK_NULL_HANDLE;
    }
    VkSamplerCreateInfo dsci { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    dsci.magFilter = VK_FILTER_NEAREST;
    dsci.minFilter = VK_FILTER_NEAREST;
    dsci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    dsci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    dsci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    dsci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    dsci.compareEnable = VK_FALSE;
    dsci.maxLod = 0.0f;
    if (vkCreateSampler(m_ctx->device(), &dsci, nullptr, &m_depthSampler) != VK_SUCCESS)
        return false;
    // ---- Hi-Z build pipeline (own layout/set — splat_hiz.comp has different
    //      bindings and push constants than the main splat descriptor set) ----
    {
        VkDevice dev = m_ctx->device();
        // destroy old if recreateDepth is called again
        if (m_hizPipe) { vkDestroyPipeline(dev, m_hizPipe, nullptr); m_hizPipe = VK_NULL_HANDLE; }
        if (m_hizLayout) { vkDestroyPipelineLayout(dev, m_hizLayout, nullptr); m_hizLayout = VK_NULL_HANDLE; }
        for (auto& hs : m_hizSets) hs = VK_NULL_HANDLE; // freed with the pool below
        if (m_hizPool) { vkDestroyDescriptorPool(dev, m_hizPool, nullptr); m_hizPool = VK_NULL_HANDLE; }
        if (m_hizSetLayout) { vkDestroyDescriptorSetLayout(dev, m_hizSetLayout, nullptr); m_hizSetLayout = VK_NULL_HANDLE; }
        // descriptor set layout: binding 0 = sampler2D (depth), 8 = writeonly image2D, 9 = readonly image2D
        VkDescriptorSetLayoutBinding hb[3] = {};
        hb[0] = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        hb[1] = { 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        hb[2] = { 9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo hli { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        hli.bindingCount = 3; hli.pBindings = hb;
        if (vkCreateDescriptorSetLayout(dev, &hli, nullptr, &m_hizSetLayout) != VK_SUCCESS)
            return false;
        // pipeline layout: just the small Hi-Z push constants ({vec2 size, int mipLevel})
        struct HiZPC { glm::vec2 size; int32_t mipLevel; };
        VkPushConstantRange hpc { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(HiZPC) };
        VkPipelineLayoutCreateInfo hpli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        hpli.setLayoutCount = 1; hpli.pSetLayouts = &m_hizSetLayout;
        hpli.pushConstantRangeCount = 1; hpli.pPushConstantRanges = &hpc;
        if (vkCreatePipelineLayout(dev, &hpli, nullptr, &m_hizLayout) != VK_SUCCESS)
            return false;
        // descriptor pool + one set per mip (see m_hizSets)
        VkDescriptorPoolSize hps[] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nm },
                                       { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * nm } };
        VkDescriptorPoolCreateInfo hpi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        hpi.maxSets = nm; hpi.poolSizeCount = 2; hpi.pPoolSizes = hps;
        if (vkCreateDescriptorPool(dev, &hpi, nullptr, &m_hizPool) != VK_SUCCESS)
            return false;
        VkDescriptorSetLayout hls[kMaxHiZMips];
        for (uint32_t i = 0; i < nm; ++i)
            hls[i] = m_hizSetLayout;
        VkDescriptorSetAllocateInfo hai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        hai.descriptorPool = m_hizPool; hai.descriptorSetCount = nm; hai.pSetLayouts = hls;
        if (vkAllocateDescriptorSets(dev, &hai, m_hizSets) != VK_SUCCESS)
            return false;
        // Every binding the shader declares is written in every set. Mip 0
        // reads the depth (binding 9 then names mip 0 too, but is never
        // loaded); mip i reads mip i-1.
        VkDescriptorImageInfo hDepthDi { m_depthSampler, m_depthSampleView,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        for (uint32_t i = 0; i < nm; ++i) {
            VkDescriptorImageInfo outDi { VkSampler(), m_hizViews[i], VK_IMAGE_LAYOUT_GENERAL };
            VkDescriptorImageInfo inDi { VkSampler(), m_hizViews[i > 0 ? i - 1 : 0],
                                         VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet hw[3] = {};
            hw[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_hizSets[i], 0, 0, 1,
                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &hDepthDi, nullptr };
            hw[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_hizSets[i], 8, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outDi, nullptr };
            hw[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_hizSets[i], 9, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &inDi, nullptr };
            vkUpdateDescriptorSets(dev, 3, hw, 0, nullptr);
        }
        // compute pipeline
        auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/splat_hiz.comp.spv");
        if (spirv.empty()) return false;
        VkShaderModule mod = makeModule(dev, spirv);
        if (!mod) return false;
        VkComputePipelineCreateInfo cpi { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cpi.layout = m_hizLayout;
        cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpi.stage.module = mod;
        cpi.stage.pName = "main";
        VkResult r = vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, &m_hizPipe);
        vkDestroyShaderModule(dev, mod, nullptr);
        if (r != VK_SUCCESS) { spdlog::critical("splat: hiz pipeline failed"); return false; }
    }
    // (tile x entry) counts matrix for the tile path. With VF_TILE off the
    // tile set was never created, so allocating this matrix would be a pure
    // waste (up to ~59 MiB at 720p).
    const VkDeviceSize bytes = m_tileReady
        ? VkDeviceSize(((w + kTilePx - 1) / kTilePx) *
                       ((h + kTilePx - 1) / kTilePx)) * kMaxChunkDraws * 4
        : 0;
    if (m_tileReady && bytes != m_tileCountsBytes) {
        if (m_tileCounts.buf)
            destroyBuffer(*m_ctx, m_tileCounts);
        m_tileCounts = makeBuffer(*m_ctx, bytes,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, false);
        m_tileCountsBytes = m_tileCounts.buf ? bytes : 0;
        if (!m_tileCounts.buf)
            return false;
        VkDescriptorBufferInfo ci { m_tileCounts.buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                 m_tileSet, 5, 0, 1,
                                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ci,
                                 nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
    return true;
}

bool SplatPass::recreateDepth(uint32_t w, uint32_t h)
{
    if (m_depthSampleView)
        vkDestroyImageView(m_ctx->device(), m_depthSampleView, nullptr);
    m_depthSampleView = VK_NULL_HANDLE;
    destroyImage3D(*m_ctx, m_depth);
    // Depth+stencil: depth for plane ordering, stencil to tell interior rims
    // (lighten-only blend) apart from silhouette rims (alpha blend)
    // NOTE: also VK_IMAGE_USAGE_SAMPLED_BIT for the Hi-Z mip0 source
    m_depth = makeImage2D(*m_ctx, w, h, m_depthFormat,
                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT,
                          VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT |
                                             VK_IMAGE_ASPECT_STENCIL_BIT));
    if (m_depth.img == VK_NULL_HANDLE)
        return false;
    return createDepthResources(w, h);
}

void SplatPass::updateDescriptors(VkImageView hdrView, VkImageView gposView,
                                  VkImageView gnormView, VkImageView galbView,
                                  VkImageView gmatView, VkImageView heightView,
                                  VkImageView objVolView)
{
    if (!m_set || !m_ctx)
        return;
    m_hdrView = hdrView;
    m_gposView = gposView;
    m_gnormView = gnormView;
    // Attachments, not descriptors: the guidance lanes are colour targets of the
    // same raster passes, so they only need to be remembered for record().
    m_galbView = galbView;
    m_gmatView = gmatView;
    m_heightView = heightView;
    m_objVolView = objVolView;
    VkDescriptorImageInfo hi { VK_NULL_HANDLE, heightView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo oi { VK_NULL_HANDLE, objVolView, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[2] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &hi, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, nullptr, nullptr };
    for (VkDescriptorSet s : m_sets) {
        w[0].dstSet = s;
        w[1].dstSet = s;
        vkUpdateDescriptorSets(m_ctx->device(), 2, w, 0, nullptr);
    }
    if (m_tileReady) {
        // tile set mirrors the field images + the HDR/G-buffer targets
        // (bindings 1/2/14/15/21); surfel buffer follows in setSurfels
        VkDescriptorImageInfo thi { VK_NULL_HANDLE, heightView, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorImageInfo toi { VK_NULL_HANDLE, objVolView, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorImageInfo hhi { VK_NULL_HANDLE, hdrView, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorImageInfo ggi { VK_NULL_HANDLE, gposView, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorImageInfo nni { VK_NULL_HANDLE, gnormView, VK_IMAGE_LAYOUT_GENERAL };
        VkWriteDescriptorSet tw[5] = {};
        tw[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        tw[0].dstSet = m_tileSet;
        tw[0].dstBinding = 1;
        tw[0].descriptorCount = 1;
        tw[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        tw[0].pImageInfo = &thi;
        tw[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        tw[1].dstSet = m_tileSet;
        tw[1].dstBinding = 2;
        tw[1].descriptorCount = 1;
        tw[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        tw[1].pImageInfo = &toi;
        tw[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        tw[2].dstSet = m_tileSet;
        tw[2].dstBinding = 14;
        tw[2].descriptorCount = 1;
        tw[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        tw[2].pImageInfo = &hhi;
        tw[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        tw[3].dstSet = m_tileSet;
        tw[3].dstBinding = 15;
        tw[3].descriptorCount = 1;
        tw[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        tw[3].pImageInfo = &ggi;
        tw[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        tw[4].dstSet = m_tileSet;
        tw[4].dstBinding = 21;
        tw[4].descriptorCount = 1;
        tw[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        tw[4].pImageInfo = &nni;
        vkUpdateDescriptorSets(m_ctx->device(), 5, tw, 0, nullptr);
    }
}

void SplatPass::frustumPlanes(const RaymarchPush& push, glm::vec4 planes[6]) const
{
    const glm::vec3 fwd = glm::vec3(push.camFwd);
    const glm::vec3 right = glm::vec3(push.camRight);
    const glm::vec3 up = glm::vec3(push.camUp);
    const float tanH = push.a.x;
    const float asp = push.a.y;
    glm::vec3 ns[6];
    // left / right / bottom / top / near / far, inward normals. Each side
    // plane contains camPos and a frustum edge; the inward normal is the
    // perpendicular pointing at the frustum interior, e.g. left plane
    // (edge = fwd - t*right) has inward normal (right*t + fwd).
    ns[0] = glm::normalize(right + fwd * (tanH * asp)); // left plane inward
    ns[1] = glm::normalize(fwd * (tanH * asp) - right); // right plane inward
    ns[2] = glm::normalize(up + fwd * tanH);            // bottom plane inward
    ns[3] = glm::normalize(fwd * tanH - up);            // top plane inward
    ns[4] = fwd;                                        // near
    ns[5] = -fwd;                                       // far
    const glm::vec3 p = glm::vec3(push.camPos);
    const float nearD = 0.1f, farD = 400.0f;
    for (int i = 0; i < 4; ++i)
        planes[i] = glm::vec4(ns[i], -glm::dot(ns[i], p));
    planes[4] = glm::vec4(ns[4], -(glm::dot(ns[4], p) + nearD));
    planes[5] = glm::vec4(ns[5], -(glm::dot(ns[5], p) - farD));
}

bool SplatPass::chunkVisible(const glm::vec4 planes[6], uint32_t chunk) const
{
    // chunk grid: 16^3 over [-51.2, +51.2], z-major (see chunk_index.hpp)
    int cx, cy, cz;
    vf::voxel::chunkCoordsOf(int(chunk), cx, cy, cz);
    const float cs = 102.4f / 16.0f;
    const glm::vec3 mn(-51.2f + cx * cs, -51.2f + cy * cs, -51.2f + cz * cs);
    const glm::vec3 mx = mn + glm::vec3(cs);
    for (int i = 0; i < 6; ++i) {
        // p-vertex test: the corner most inside the half-space; if even it
        // is outside, the whole box is culled
        glm::vec3 v = mn;
        if (planes[i].x > 0.0f) v.x = mx.x;
        if (planes[i].y > 0.0f) v.y = mx.y;
        if (planes[i].z > 0.0f) v.z = mx.z;
        if (glm::dot(glm::vec3(planes[i]), v) + planes[i].w < 0.0f)
            return false;
    }
    return true;
}

void SplatPass::refreshEnvCache()
{
    if (m_env.init)
        return;
    m_env.init = true;
    m_env.noCull = getenv("VF_SPLAT_NOCULL") != nullptr;
    m_env.noWaterCull = getenv("VF_SPLAT_NOWATERCULL") != nullptr;
    m_env.direct = getenv("VF_SPLAT_DIRECT") != nullptr;
    m_env.noGpuCull = getenv("VF_NO_GPU_CULL") != nullptr;
    m_env.noIndirectBarrier = getenv("VF_NO_INDIRECT_BARRIER") != nullptr;
    m_env.noOccl = getenv("VF_NO_OCCL") != nullptr;
    m_env.noWater = getenv("VF_SPLAT_NOWATER") != nullptr;
    m_env.trace = getenv("VF_TRACE") != nullptr;
    if (const char* e = getenv("VF_SPLAT_DEBUG")) {
        m_env.debugSet = true;
        m_env.debugVal = float(atof(e));
    }
    if (const char* e = getenv("VF_LOD1"))
        m_env.lod1Dist = float(atof(e));
    if (const char* e = getenv("VF_LOD2"))
        m_env.lod2Dist = float(atof(e));
    if (const char* e = getenv("VF_LOD_PX"))
        m_env.lodPx = std::max(0.0f, float(atof(e)));
    if (const char* e = getenv("VF_MICRO_CULL"))
        m_env.microCull = atoi(e) != 0;
    if (const char* e = getenv("VF_SPLAT_SIGMA"))
        m_env.sigma = float(atof(e));
    if (const char* e = getenv("VF_SPLAT_EXTENT"))
        m_env.extent = float(atof(e));
    if (const char* e = getenv("VF_SPLAT_RADIUS"))
        m_env.radius = glm::clamp(float(atof(e)), 0.5f, 2.0f);
    if (const char* e = getenv("VF_SPLAT_OPACITY"))
        m_env.opacity = glm::clamp(float(atof(e)), 0.0f, 1.0f);
    if (const char* e = getenv("VF_SPLAT_DEPTH_TOL"))
        m_env.depthTol = glm::clamp(float(atof(e)), 0.0f, 0.05f);
    if (const char* e = getenv("VF_SPLAT_EDGE"))
        m_env.edgeStart = glm::clamp(float(atof(e)), 0.0f, 0.999f);
    if (const char* e = getenv("VF_SPLAT_SEAL_ALPHA"))
        m_env.sealAlpha = glm::clamp(float(atof(e)), 0.0f, 1.0f);
    if (const char* e = getenv("VF_OIT_WEIGHT"))
        m_env.oitWeight = glm::clamp(float(atof(e)), 0.0f, 2.0f);
    if (const char* e = getenv("VF_TILE"))
        m_env.tile = atoi(e) != 0;
    m_drawScratch.reserve(1024);
}

void SplatPass::computeDraws(const RaymarchPush& push)
{
    m_cpuDraws.clear();
    m_cpuWaterDraws.clear();
    m_waterDraws = 0;
    if (m_count == 0)
        return;
    const uint32_t opaqueEnd =
        m_waterStart > 0 ? std::min(m_waterStart, uint32_t(m_count)) : uint32_t(m_count);
    if (opaqueEnd == 0)
        return;
    if (m_chunkStart.size() != 16 * 16 * 16) {
        // no chunking info (should not happen): draw everything opaque
        m_cpuDraws.push_back({ 4, opaqueEnd, 0, 0 });
        return;
    }
    glm::vec4 planes[6];
    frustumPlanes(push, planes);
    // back-to-front chunk order: the single opaque pipe blends translucent
    // Gaussian disks source-over with no depth write, so far must composite
    // before near. 4096 distance evaluations + sort per frame is ~100 us;
    // within-chunk order errors are bounded by the 6.4 m chunk size.
    refreshEnvCache();
    auto& draws = m_drawScratch;
    draws.clear();
    const glm::vec3 camPos = glm::vec3(push.camPos);
    // A live layer can move outside its source chunk AABB. Per-surfel GPU
    // culling applies the exact transform, but the conservative CPU chunk
    // gate cannot know which chunks contain the target; bypass it only for
    // the short preview/commit window.
    const bool rotating = m_rot[0].x > 0.5f;
    const bool cull = !m_env.noCull && !rotating;
    // LOD ring selection, two modes sharing the metre caps:
    //  - screen-space (VF_LOD_PX > 0, default 4 px): the FINEST ring whose
    //    centre spacing still projects to >= lodPx pixels wins (base
    //    spacing sub-threshold -> lod1, ...), gated by the metre caps below
    //    so a ring never appears closer than its legacy distance.
    //    Per-chunk hysteresis (x1.3 band) keeps the boundary from crawling.
    //  - legacy metres (VF_LOD_PX=0): past VF_LOD1 (20 m) lod1, past
    //    VF_LOD2 (60 m) lod2/lod3 (px would have chosen between them).
    //    The metre caps bind ONLY this mode; px mode needs none (its own
    //    criterion keeps near chunks fine). 0 disables a ring.
    // Object-only chunks (empty merged runs) fall back to the base range.
    const float lod1Dist = m_env.lod1Dist;
    const float lod2Dist = m_env.lod2Dist;
    const float lodPx = m_env.lodPx;
    const bool pxMode = lodPx > 0.0f && push.a.x > 1e-4f;
    const bool hasLod1 = m_lod1Range.size() == 16 * 16 * 16 + 1 &&
                         m_lod1Valid.size() == 16 * 16 * 16 &&
                         (pxMode || lod1Dist > 0.0f);
    const bool hasLod2 = m_lod2Range.size() == 16 * 16 * 16 + 1 &&
                         m_lod2Valid.size() == 16 * 16 * 16 &&
                         (pxMode || lod2Dist > 0.0f);
    const bool hasLod3 = m_lod3Range.size() == 16 * 16 * 16 + 1 &&
                         m_lod3Valid.size() == 16 * 16 * 16 &&
                         (pxMode || lod2Dist > 0.0f);
    const float tanHalfFov = std::max(push.a.x, 1e-4f);
    const float halfH = 0.5f * float(m_frameHeightPx ? m_frameHeightPx : 720);
    const float cs = 102.4f / 16.0f;
    for (uint32_t c = 0; c < 16 * 16 * 16; ++c) {
        const uint32_t first = m_chunkStart[c];
        uint32_t last = first + m_chunkCount[c];
        if (last > opaqueEnd)
            last = opaqueEnd;
        if (last <= first)
            continue;
        if (cull && !chunkVisible(planes, c))
            continue;
        int ccx, ccy, ccz;
        vf::voxel::chunkCoordsOf(int(c), ccx, ccy, ccz);
        const uint32_t cx = uint32_t(ccx), cy = uint32_t(ccy), cz = uint32_t(ccz);
        const glm::vec3 ctr(-51.2f + (float(cx) + 0.5f) * 6.4f,
                            -51.2f + (float(cy) + 0.5f) * 6.4f,
                            -51.2f + (float(cz) + 0.5f) * 6.4f);
        const glm::vec3 d = ctr - camPos;
        const float dist2 = glm::dot(d, d);
        // nearest point of the chunk AABB for LOD ring selection (slightly
        // aggressive for LOD: surfel distances can only be larger than the
        // AABB nearest point)
        glm::vec3 ncp = camPos;
        if (hasLod1 || hasLod2 || hasLod3) {
            const glm::vec3 mn(-51.2f + float(cx) * cs, -51.2f + float(cy) * cs,
                               -51.2f + float(cz) * cs);
            ncp = glm::clamp(camPos, mn, mn + glm::vec3(cs));
        }
        const float nearDist = std::sqrt(glm::dot(ncp - camPos, ncp - camPos));
        // Mobile: chunks whose nearest point is beyond the horizon contribute
        // sub-pixel fragments; skip them to save a geometry pass.
#ifdef VF_MOBILE
        if (nearDist > 60.0f)
            continue;
#endif
        // LOD ring selection replaces the chunk's base terrain run; object
        // surfels ride along unmerged inside the ring (trees must never
        // vanish).
        // A ring only counts when it actually thins: the flatness gate can
        // leave a coarser ring with unmerged members outweighing the finer
        // ring (measured: lod3 913k vs lod2 753k island-wide), and drawing
        // it would cost MORE instances for a worse surface.
        const uint32_t cntBase = last - first;
        const uint32_t cnt1 = hasLod1 ? m_lod1Range[c + 1] - m_lod1Range[c] : 0;
        const uint32_t cnt2 = hasLod2 ? m_lod2Range[c + 1] - m_lod2Range[c] : 0;
        const uint32_t cnt3 = hasLod3 ? m_lod3Range[c + 1] - m_lod3Range[c] : 0;
        // Metre caps bind only the legacy mode: in px mode the spacing
        // criterion itself prevents coarsening a near chunk (its spacing is
        // multi-pixel there by definition), and at small viewports the caps
        // (tuned for 720p+) would block rings the pixels already forgive.
        const float cap1 = pxMode ? 0.f : lod1Dist;
        const float cap2 = pxMode ? 0.f : lod2Dist;
        const bool ringOk1 = hasLod1 && m_lod1Valid[c] && nearDist >= cap1 &&
                             cnt1 > 0 && cnt1 < cntBase;
        const bool ringOk2 = hasLod2 && m_lod2Valid[c] && nearDist >= cap2 &&
                             cnt2 > 0 && cnt2 < (cnt1 > 0 ? cnt1 : cntBase);
        const bool ringOk3 = hasLod3 && m_lod3Valid[c] &&
                             nearDist >= cap2 && cnt3 > 0 &&
                             cnt3 < (cnt2 > 0 ? cnt2 : (cnt1 > 0 ? cnt1 : cntBase));
        int ring = 0;
        bool cullMicros = false;
        if (pxMode) {
            // Spacing-based: a ring is adequate while its centre SPACING
            // projects to >= lodPx pixels (detail still resolves); coarsen
            // when the current spacing drops below the threshold. Radius-
            // based px would almost never reach lod3 in a 102 m world (the
            // 2x radii keep even lod2 disks multi-pixel to the horizon);
            // spacing is the detail scale the eye actually loses, and the
            // flatness gate is what makes the coarser rings safe there.
            const float inv = halfH / (std::max(nearDist, 1e-3f) * tanHalfFov);
            // Micro-detail children (1-3 cm features) below ~1.5 px are
            // sub-pixel: the base draw may end at microStart for this chunk.
            cullMicros = m_env.microCull && (0.04f * inv < 1.5f);
            const float pxBase = vf::voxel::VOXEL * inv;
            const float px1 = 2.0f * pxBase, px2 = 4.0f * pxBase,
                        px3 = 8.0f * pxBase;
            int desired = 0;
            if (pxBase >= lodPx)
                desired = 0;
            else if (ringOk1 && px1 >= lodPx)
                desired = 1;
            else if (ringOk2 && px2 >= lodPx)
                desired = 2;
            else if (ringOk3 && px3 >= lodPx)
                desired = 3;
            else
                desired = ringOk3 ? 3 : (ringOk2 ? 2 : (ringOk1 ? 1 : 0));
            // Hysteresis: coarsen late (current disks below tau/1.3) and
            // refine late (finer disks above tau*1.3), so a chunk hovering
            // at the boundary does not flicker rings frame to frame.
            const float pxOf[4] = { pxBase, px1, px2, px3 };
            int cur = (c < m_lodRingState.size()) ? m_lodRingState[c] : 0;
            if (desired > cur && pxOf[cur] >= lodPx / 1.3f)
                desired = cur;
            else if (desired < cur && pxOf[desired] < lodPx * 1.3f)
                desired = cur;
            if (desired == 3 && !ringOk3)
                desired = ringOk2 ? 2 : (ringOk1 ? 1 : 0);
            if (desired == 2 && !ringOk2)
                desired = ringOk1 ? 1 : 0;
            if (c < m_lodRingState.size())
                m_lodRingState[c] = desired;
            ring = desired;
        } else {
            if (ringOk3)
                ring = 3;
            else if (ringOk2)
                ring = 2;
            else if (ringOk1)
                ring = 1;
        }
        if (ring == 3) {
            draws.push_back({ dist2, m_lod3Range[c],
                              m_lod3Range[c + 1] - m_lod3Range[c] });
            continue;
        }
        if (ring == 2) {
            draws.push_back({ dist2, m_lod2Range[c],
                              m_lod2Range[c + 1] - m_lod2Range[c] });
            continue;
        }
        if (ring == 1) {
            draws.push_back({ dist2, m_lod1Range[c],
                              m_lod1Range[c + 1] - m_lod1Range[c] });
            continue;
        }
        uint32_t drawLast = last;
        if (ring == 0 && cullMicros && m_microStart.size() == 16 * 16 * 16 + 1)
            drawLast = std::min(last, std::max(first, m_microStart[c]));
        draws.push_back({ dist2, first, drawLast > first ? drawLast - first : 0 });
    }
    // stable: equal keys keep insertion order
    std::stable_sort(draws.begin(), draws.end(),
                     [](const ScratchDraw& a, const ScratchDraw& b) { return a.dist2 > b.dist2; });
    // ---- shared entry budget (see note on kMaxChunkDraws) ---------------
    // Everything downstream is sized from kMaxChunkDraws: the indirect command
    // streams, the selection buffer (kMaxChunkDraws entries of 4 uint32) and
    // the tile counts matrix, whose stride IS nDraws + m_waterDraws. One
    // chunk can emit one opaque entry (base or LOD ring) and water
    // adds one more, so the combined maximum is 2 * GRID_N^3 and the bound is
    // NOT automatic. Enforce it once, here: an overrun writes past a
    // host-visible selection buffer and indexes past the counts matrix.
    // Sorted far->near, so trimming from the front keeps the near field.
    const size_t kEntryBudget = kMaxChunkDraws;
    if (draws.size() > kEntryBudget) {
        spdlog::warn("splat: {} opaque draw entries exceed the {} budget - "
                     "trimming the farthest", draws.size(), kEntryBudget);
        draws.erase(draws.begin(), draws.end() - std::ptrdiff_t(kEntryBudget));
    }
    m_cpuDraws.reserve(draws.size());
    for (const ScratchDraw& dr : draws) {
        if (dr.count == 0)
            continue;
        m_cpuDraws.push_back({ 4, dr.count, 0, dr.first });
    }
    if (m_env.trace && int(push.b.w) % 60 == 0) {
        double b[4] = {}; // <10, 10-20, 20-40, >40 m: quads per band
        for (const ScratchDraw& dr : draws) {
            if (dr.count == 0)
                continue;
            const float d = std::sqrt(dr.dist2);
            double& acc = d < 10 ? b[0] : d < 20 ? b[1] : d < 40 ? b[2] : b[3];
            acc += dr.count;
        }
        spdlog::info(
            "splat bands: <10 {:.0f} | 10-20 {:.0f} | 20-40 {:.0f} | >40 {:.0f}",
            b[0], b[1], b[2], b[3]);
    }
    // water chunks: same frustum cull, no sorting needed (single
    // blended pass, depth-tested). Off-screen lake chunks emit no
    // commands at all instead of rasterizing thousands of quads.
    // Shares the opaque entry budget: the tile path writes the selection
    // stream and the counts-matrix stride from nDraws + m_waterDraws, and the
    // selection buffer only holds kMaxChunkDraws entries. Opaque geometry wins
    // any contention, so water takes what is left.
    const size_t waterBudget = kEntryBudget - m_cpuDraws.size();
    size_t waterKept = 0;
    bool waterTrimmed = false;
    if (m_waterStart > 0 && uint64_t(m_waterStart) < m_count &&
        !m_env.noWaterCull) {
        if (m_waterChunkRange.size() == 16 * 16 * 16 + 1) {
            for (uint32_t c = 0; c < 16 * 16 * 16; ++c) {
                uint32_t first = m_waterChunkRange[c];
                uint32_t last = m_waterChunkRange[c + 1];
                if (last <= first)
                    continue;
                if (cull && !chunkVisible(planes, c))
                    continue;
                if (waterKept >= waterBudget) {
                    waterTrimmed = true;
                    break;
                }
                m_cpuWaterDraws.push_back({ 4, last - first, 0, first });
                ++waterKept;
            }
        }
    }
    if (waterTrimmed)
        spdlog::warn("splat: water draw entries hit the remaining budget of {} "
                     "after {} opaque - later lake chunks are not drawn",
                     waterBudget, m_cpuDraws.size());
    if (m_cpuWaterDraws.empty() && m_waterStart > 0 &&
        uint64_t(m_waterStart) < m_count && waterBudget > 0) {
        // legacy: unbucketed water draws in one call
        // (record() still gates on VF_SPLAT_NOWATER)
        m_cpuWaterDraws.push_back(
            { 4, uint32_t(m_count) - m_waterStart, 0, m_waterStart });
    }
    m_waterDraws = uint32_t(m_cpuWaterDraws.size());
    // Tripwire for the invariant the selection buffer and the tile counts
    // matrix both depend on. Unreachable today (measured max 350 + 192), but
    // the failure mode is a silent host OOB write, so assert at the point of
    // the write rather than relying on the trim above being correct.
    assert(m_cpuDraws.size() + m_cpuWaterDraws.size() <= kMaxChunkDraws &&
           "splat: draw entries exceed the selection-buffer budget");
}

void SplatPass::record(VkCommandBuffer cmd, const RaymarchPush& push, VkExtent2D extent,
                       uint32_t frameSlot)
{
    refreshEnvCache();
    // This frame's own set and host-written buffers: the previous frame may
    // still be executing, so nothing here touches its slot. The tile path
    // (VF_TILE, out of the multi-slot scope and submitted serialized) keeps
    // its single set, which binds slot 0's buffers.
    m_cmdSlot = m_env.tile ? 0 : frameSlot % kSlots;
    m_set = m_sets[m_cmdSlot];
    glm::vec4 params = m_params;
    params.x = m_buried ? 1.0f : 0.0f;
    if (m_env.sigma >= 0.0f)
        params.y = m_env.sigma;
    if (m_env.extent >= 0.0f)
        params.z = m_env.extent;
    // debug view modes (FS): 1 = flat white coverage, 2 = normal->rgb,
    // 3 = plane-depth heat. VS skips backface collapse when != 0.
    if (m_env.debugSet)
        params.w = m_env.debugVal;
    if (m_env.radius >= 0.0f)
        m_radiusScale = m_env.radius;
    float opacity = m_env.opacity >= 0.0f ? m_env.opacity : m_opacity;
    // depth-resolve tolerance in NDC depth units (the same 1-exp(-0.02t)
    // metric gl_Position.z carries): the opaque band keeps
    // [nearest, nearest + tol], so only the front surface band accumulates.
    // ~0.002 = ~10 cm. Applied per frame as a rasterizer depth bias (see
    // vkCmdSetDepthBias before the band draw); uSplat2.z is kept in the UBO
    // for the tile path's software resolve.
    float depthTol = m_env.depthTol >= 0.0f ? m_env.depthTol : 0.002f;
    // Splat edge window (uSplat2.w): the fraction of the disk's clip radius
    // where alpha starts rolling off to EXACTLY zero at the clip. A disk is
    // clipped while its Gaussian still carries alpha (~0.32 at the default
    // kernel), so the footprint used to end in a step - that step is the hard
    // silhouette edge. Keyed on the ellipse-normalised radius, so it is scale
    // invariant: a small leaflet disk loses the same outer FRACTION as a parent.
    //
    // DEFAULT OFF. It is not free: measured interior cost +3.19/255 over 69k
    // px (neutral - ~0% of those px are blue-dominant, so it is a slight
    // shading shift, not a sky leak). And on its own it buys NOTHING
    // (silhouette bleed 1.00x), because the opaque base seal still covers the
    // whole disk including the faded band. It only means anything together
    // with the seal decline below, which is what actually uncovers the
    // silhouette. So it stays 0 until both are wanted at once.
    // VF_SPLAT_EDGE=0.6 enables it.
    if (m_env.edgeStart >= 0.0f)
        m_splatEdgeStart = m_env.edgeStart;
    if (m_env.sealAlpha >= 0.0f)
        m_splatSealAlpha = m_env.sealAlpha;
    float edgeStart = m_splatEdgeStart;
    float sealAlpha = m_splatSealAlpha;
    // Base-seal decline (uSplat3.x). 0 = the base pass seals every fragment at
    // alpha 1, which is the previous behaviour exactly (verified: 0.0000 mean
    // diff, 0 px changed against the pre-change build). Non-zero lets the base
    // decline to seal fragments thinner than the threshold, so the band pass
    // draws them at their own alpha and a silhouette splat fades to zero at the
    // clip instead of ending in an opaque step.
    //
    // DEFAULT OFF because this is a measured frontier, not a tuning problem:
    // the base pass only ever sees the single NEAREST fragment at a pixel, so
    // it cannot know that a different, higher-alpha fragment covers the same
    // pixel. Measured on the reference view (noise floor 0.18/255, interior =
    // pixels >=6px inside the footprint):
    //   0.5 -> silhouette bleed 1.28x, interior +5.6/255, 57% of changed px
    //          blue-dominant (sky showing through, not a shading shift)
    //   0.65/0.8/0.9 -> the same frame (interior +6.8..7.3); the seal test
    //          must read the UN-windowed kernel alpha or the window dominates
    //          it and the threshold stops being a threshold.
    // VF_MICRO=0 did not help (interior 5.96 vs 5.60), so it is not the
    // sub-centimetre grains. Doing this without paying that cost needs a real
    // coverage count: the D24_S8 stencil is already allocated, bound and
    // cleared in both render scopes, and recreateDepth's comment names this
    // exact use ("stencil to tell interior rims apart from silhouette rims").
    // sealAlpha now comes from the runtime member (see above).
    float oitWeight = m_env.oitWeight >= 0.0f ? m_env.oitWeight : 0.02f;
    if (m_paramsBuf[m_cmdSlot].mapped) {
        glm::vec4 words[3] = { params,
                               glm::vec4(m_radiusScale, opacity, depthTol, edgeStart),
                               glm::vec4(sealAlpha, oitWeight, m_shadowFade,
                                         m_softRims) };
        memcpy(m_paramsBuf[m_cmdSlot].mapped, words, sizeof(words));
    }
    // brush hover preview feed (fragment tint of the splats the edit brush
    // would affect; strength 0 keeps it off)
    if (m_brushBuf[m_cmdSlot].mapped)
        memcpy(m_brushBuf[m_cmdSlot].mapped, m_brush, sizeof(m_brush));
    // live selected-owner transform feed (vertex/cull/tile); uRot.x = 0 disables it
    if (m_rotBuf[m_cmdSlot].mapped)
        memcpy(m_rotBuf[m_cmdSlot].mapped, m_rot, sizeof(m_rot));

    // GPU-driven cull pre-pass (before rendering scope: compute may not run
    // inside vkCmdBeginRendering). Compacts every entry to its
    // fragment-producing surfels and rewrites the entry's instanceCount in
    // the indirect command stream; the draws then run via
    // vkCmdDrawIndirectCount. Culled quads emit zero fragments today, so
    // the image is unchanged - only vertex/clipper work disappears.
    m_frameHeightPx = extent.height; // screen-space LOD threshold input
    computeDraws(push);
    const uint32_t nDraws = uint32_t(m_cpuDraws.size());
    if (m_env.trace && int(push.b.w) % 60 == 0) {
        uint32_t nTotal = 0;
        for (const auto& d : m_cpuDraws)
            nTotal += d.instanceCount;
        spdlog::info("splat pre-cull: {} quads in {} draws, water {}",
                     nTotal, nDraws, m_waterDraws);
    }
    const bool direct = m_env.direct;
    const bool gpuCull =
        !direct && !m_env.noGpuCull && nDraws > 0 && m_cullPipe &&
        m_compactBuf.buf && m_selBufs[m_cmdSlot].buf && m_planesBuf[m_cmdSlot].buf;
    // Tile path (VF_TILE=1): bin + sort + register-blend instead of the
    // two forward raster passes. Debug views (VF_SPLAT_DEBUG) stay on the
    // forward path; oversized extents fall back (tile table is fixed-size).
    // Cached: env is per-process, default off until per-scene parity is proven.
    bool tile = m_tileReady && !m_tileDisabled && !direct && m_env.tile;
    if (m_env.debugSet)
        tile = false;
    {
        const uint32_t tx = (extent.width + kTilePx - 1) / kTilePx;
        const uint32_t ty = (extent.height + kTilePx - 1) / kTilePx;
        if (uint64_t(tx) * ty > kMaxTiles)
            tile = false;
    }
    if (tile) {
        if (m_env.trace && int(push.b.w) % 60 == 0)
            spdlog::info("splat: tile path ({} opaque + {} water entries)",
                         nDraws, m_waterDraws);
        recordTile(cmd, push, extent, nDraws);
        return;
    }
    constexpr VkDeviceSize stride = sizeof(VkDrawIndirectCommand);
    // ---- populate indirect draw commands before the prepass ----
    // The prepass (and the main passes) read from m_drawCmds. In the
    // non-gpuCull path the memcpy normally happens later; for the
    // prepass we need the commands available earlier.
    if (!direct && nDraws > 0) {
        auto* dst = static_cast<VkDrawIndirectCommand*>(m_drawCmds[m_cmdSlot].mapped);
        if (dst && m_cpuDraws.size() <= kMaxChunkDraws)
            memcpy(dst, m_cpuDraws.data(), m_cpuDraws.size() * stride);
    }
    if (!direct && m_waterDraws > 0) {
        auto* wdst = static_cast<VkDrawIndirectCommand*>(m_waterCmds[m_cmdSlot].mapped);
        if (wdst && m_cpuWaterDraws.size() <= kMaxChunkDraws)
            memcpy(wdst, m_cpuWaterDraws.data(), m_cpuWaterDraws.size() * stride);
    }
    // host-written draw commands -> indirect-command read
    if (!direct && (nDraws > 0 || m_waterDraws > 0) && !m_env.noIndirectBarrier) {
        VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        mb.srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        mb.srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        mb.dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
        VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &di);
    }
    // ---- depth prepass (+ Hi-Z build) ----
    // The prepass seeds the depth buffer with the nearest full-disk plane
    // depth: it is the opaque pipe's depth-resolve reference (tolerance
    // test), the water pipe's depth test reference and, when occlusion
    // culling is on, the Hi-Z pyramid source. Always runs when there are
    // opaque draws; VF_NO_OCCL=1 only skips the pyramid + cull.
    const bool occlOn = !m_env.noOccl;
    const bool prepassOk =
        nDraws > 0 && m_prepassPipe && m_depth.img != VK_NULL_HANDLE;
    const bool doOccl = occlOn && prepassOk && m_hiz.img != VK_NULL_HANDLE &&
                        m_occlBuf[m_cmdSlot].buf && m_depthSampler != VK_NULL_HANDLE &&
                        m_hizSampler != VK_NULL_HANDLE;
    const bool needPrepass = prepassOk;
    if (needPrepass) {
        if (doOccl) {
            // depth is DEPTH_ATTACHMENT_OPTIMAL (set by main.cpp)
            // transition Hi-Z to GENERAL for storage writes
            vf::transitionImage(cmd, m_hiz.img, VK_IMAGE_ASPECT_COLOR_BIT,
                                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                 VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, 1, m_hizNumMips);
        }
        // === STENCIL COVERAGE COUNT (opt-in) ===
        // Same depth-only shader as the prepass, but depth ALWAYS with no depth
        // write: every disk that survives its d2 discard increments the stencil
        // byte. This is the measurement the old sealAlpha heuristic could only
        // guess at from the nearest fragment — it gives the base pass a real
        // "how many disks cover this pixel?" answer, so interiors stay sealed
        // while a lone disk at a silhouette can be translucent.
        if (m_coverage && nDraws > 0) {
            static bool s_loggedCoverage = false;
            if (!s_loggedCoverage) {
                spdlog::info("splat: coverage pass dispatched ({} draws)", nDraws);
                s_loggedCoverage = true;
            }
            VkRenderingAttachmentInfo cv[5] = {};
            attachColour(cv[0], m_hdrView);
            attachColour(cv[1], m_gposView);
            attachColour(cv[2], m_gnormView);
            attachColour(cv[3], m_galbView);
            attachColour(cv[4], m_gmatView);
            VkRenderingAttachmentInfo cdp { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            cdp.imageView = m_depth.view;
            cdp.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            // One loadOp covers BOTH depth and stencil in dynamic rendering on
            // this SDK: the coverage pass clears both, so the prepass can load
            // them and keep the count while still starting from depth = 1.
            cdp.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            cdp.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            cdp.clearValue.depthStencil = { 1.0f, 0 };
            VkRenderingInfo cri { VK_STRUCTURE_TYPE_RENDERING_INFO };
            cri.renderArea = { { 0, 0 }, extent };
            cri.layerCount = 1;
            cri.colorAttachmentCount = 5;
            cri.pColorAttachments = cv;
            cri.pDepthAttachment = &cdp;
            cri.pStencilAttachment = &cdp;
            vkCmdBeginRendering(cmd, &cri);
            VkViewport cvp { 0.0f, 0.0f, float(extent.width), float(extent.height),
                             0.0f, 1.0f };
            VkRect2D csc { { 0, 0 }, extent };
            vkCmdSetViewport(cmd, 0, 1, &cvp);
            vkCmdSetScissor(cmd, 0, 1, &csc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1,
                                    &m_set, 0, nullptr);
            vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                               0, sizeof(push), &push);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_coveragePipe);
            if (direct) {
                for (uint32_t i = 0; i < nDraws; ++i) {
                    const auto& d = m_cpuDraws[i];
                    vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex,
                              d.firstInstance);
                }
            } else {
                vkCmdDrawIndirect(cmd, m_drawCmds[m_cmdSlot].buf, 0, nDraws, stride);
            }
            vkCmdEndRendering(cmd);
        }
        // === PREPASS: depth-only full disks ===
        {
            VkRenderingAttachmentInfo colrs[5] = {};
            attachColour(colrs[0], m_hdrView);
            attachColour(colrs[1], m_gposView);
            attachColour(colrs[2], m_gnormView);
            attachColour(colrs[3], m_galbView);
            attachColour(colrs[4], m_gmatView);
            VkRenderingAttachmentInfo dp { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            dp.imageView = m_depth.view;
            dp.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            // LOAD when the coverage pass ran: it cleared depth to 1 and never
            // wrote it, and the stencil byte holds the disk count the base seal
            // needs. CLEAR otherwise, as the historical path did.
            dp.loadOp = m_coverage ? VK_ATTACHMENT_LOAD_OP_LOAD
                                   : VK_ATTACHMENT_LOAD_OP_CLEAR;
            // STORE: the opaque/water passes LOAD this depth for the resolve
            // test, so the prepass result must survive the render scope.
            dp.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            dp.clearValue.depthStencil = { 1.0f, 0 };
            VkRenderingInfo ri { VK_STRUCTURE_TYPE_RENDERING_INFO };
            ri.renderArea = { { 0, 0 }, extent };
            ri.layerCount = 1;
            ri.colorAttachmentCount = 5;
            ri.pColorAttachments = colrs;
            ri.pDepthAttachment = &dp;
            ri.pStencilAttachment = &dp;
            vkCmdBeginRendering(cmd, &ri);
            VkViewport vp { 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
            VkRect2D sc { { 0, 0 }, extent };
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &sc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1,
                                    &m_set, 0, nullptr);
            vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                               0, sizeof(push), &push);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_prepassPipe);
            if (direct) {
                for (uint32_t i = 0; i < nDraws; ++i) {
                    const auto& d = m_cpuDraws[i];
                    vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex, d.firstInstance);
                }
            } else {
                vkCmdDrawIndirect(cmd, m_drawCmds[m_cmdSlot].buf, 0, nDraws, stride);
            }
            vkCmdEndRendering(cmd);
        }
        if (doOccl) {
        // === Hi-Z build ===
        // depth: DEPTH_ATTACHMENT_OPTIMAL -> SHADER_READ_ONLY_OPTIMAL
        vf::transitionImage(cmd, m_depth.img,
                             VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT |
                                                VK_IMAGE_ASPECT_STENCIL_BIT),
                             VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_READ_BIT);
        // barrier: prepass depth write -> Hi-Z read
        VkMemoryBarrier2 mb0 { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        mb0.srcStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT;
        mb0.srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mb0.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        mb0.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
        { VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
          di.memoryBarrierCount = 1; di.pMemoryBarriers = &mb0;
          vkCmdPipelineBarrier2(cmd, &di); }
        auto cbar = [&](VkAccessFlags2 srcA, VkAccessFlags2 dstA,
                         VkPipelineStageFlags2 srcS = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                         VkPipelineStageFlags2 dstS = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) {
            VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            mb.srcStageMask = srcS; mb.srcAccessMask = srcA;
            mb.dstStageMask = dstS; mb.dstAccessMask = dstA;
            VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            di.memoryBarrierCount = 1; di.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(cmd, &di);
        };
        // bind Hi-Z build pipeline; each mip binds its own prewritten set
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_hizPipe);
        for (uint32_t mi = 0; mi < uint32_t(m_hizNumMips); ++mi) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_hizLayout, 0, 1,
                                    &m_hizSets[mi], 0, nullptr);
            // Vulkan mip extents never drop below 1 (a 1280x720 pyramid's
            // last mips are N x 1, not N x 0).
            const uint32_t mw = std::max(1u, m_hiz.extent.width >> mi);
            const uint32_t mh = std::max(1u, m_hiz.extent.height >> mi);
            struct { glm::vec2 size; int32_t mipLevel; } hpc {
                { float(mw), float(mh) }, int32_t(mi)
            };
            vkCmdPushConstants(cmd, m_hizLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(hpc), &hpc);
            vkCmdDispatch(cmd, (mw + 7) / 8, (mh + 7) / 8, 1);
            if (mi + 1 < uint32_t(m_hizNumMips))
                cbar(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                     VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        }
        // depth: SHADER_READ_ONLY_OPTIMAL -> DEPTH_ATTACHMENT_OPTIMAL
        vf::transitionImage(cmd, m_depth.img,
                             VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT |
                                                VK_IMAGE_ASPECT_STENCIL_BIT),
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_READ_BIT,
                             VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        // Hi-Z GENERAL -> SHADER_READ_ONLY for the cull
        vf::transitionImage(cmd, m_hiz.img, VK_IMAGE_ASPECT_COLOR_BIT,
                             VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_READ_BIT, 1, m_hizNumMips);
        } // if (doOccl)
    } // if (needPrepass)

    if (gpuCull) {
        auto* sel = static_cast<uint32_t*>(m_selBufs[m_cmdSlot].mapped);
        if (sel) {
            for (uint32_t i = 0; i < nDraws; ++i) {
                sel[i * 4 + 0] = m_cpuDraws[i].firstInstance;
                sel[i * 4 + 1] = m_cpuDraws[i].instanceCount;
                sel[i * 4 + 2] = 0;
                sel[i * 4 + 3] = 0;
            }
        }
        glm::vec4 planes[6];
        frustumPlanes(push, planes);
        if (m_planesBuf[m_cmdSlot].mapped)
            memcpy(m_planesBuf[m_cmdSlot].mapped, planes, sizeof(planes));
        // OcclParams (must be before the host->compute barrier below)
        if (m_occlBuf[m_cmdSlot].mapped) {
            int oc[2] = { (occlOn && m_hiz.img != VK_NULL_HANDLE) ? 1 : 0, m_hizNumMips };
            memcpy(m_occlBuf[m_cmdSlot].mapped, oc, sizeof(oc));
        }
        // host-written selection/planes/OcclParams -> compute reads. The cull
        // also rewrites the draw commands the prepass has just drawn from, so
        // it waits for those draws to have fetched them.
        VkMemoryBarrier2 hb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        hb.srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT |
                          VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                          VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        hb.srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT;
        hb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        hb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                           VK_ACCESS_2_UNIFORM_READ_BIT;
        VkDependencyInfo hdi { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        hdi.memoryBarrierCount = 1;
        hdi.pMemoryBarriers = &hb;
        vkCmdPipelineBarrier2(cmd, &hdi);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_cullPipe);
        const VkDescriptorSet cullSets[2] = { m_set, m_cullSets[m_cmdSlot] };
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_cullLayout, 0, 2,
                                cullSets, 0, nullptr);
        vkCmdPushConstants(cmd, m_cullLayout, kSharedPushStages,
                           0, sizeof(push), &push);
        vkCmdDispatch(cmd, nDraws, 1, 1);
        // cull writes (command stream + compaction) -> indirect + VS reads
        VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                          VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        mb.dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT |
                           VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &di);
    }

    VkRenderingAttachmentInfo colors[5] = {};
    attachColour(colors[0], m_hdrView);
    attachColour(colors[1], m_gposView);
    attachColour(colors[2], m_gnormView);
    attachColour(colors[3], m_galbView);
    attachColour(colors[4], m_gmatView);
    VkRenderingAttachmentInfo depth { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    depth.imageView = m_depth.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    // LOAD the prepass depth when it ran (water depth test reference);
    // otherwise the buffer is unused this frame (no pipe writes it).
    depth.loadOp = needPrepass ? VK_ATTACHMENT_LOAD_OP_LOAD
                               : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.clearValue.depthStencil = { 1.0f, 0 };

    VkRenderingInfo ri { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, extent };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 5;
    ri.pColorAttachments = colors;
    ri.pDepthAttachment = &depth;
    ri.pStencilAttachment = &depth;
    vkCmdBeginRendering(cmd, &ri);

    VkViewport vp { 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
    VkRect2D sc { { 0, 0 }, extent };
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &m_set,
                            0, nullptr);
    vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                       0, sizeof(push), &push);

    // sky first (no depth): every pixel gets sky + hitType 0
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_skyPipe);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    // Opaque surface: first the exact nearest fragment (base pass, EQUAL
    // against the prepass depth, opaque replace) so rims can never show the
    // sky, then the Gaussian band (bias LESS) blends the front surface's
    // soft coverage over it.
    // With the GPU cull pre-pass active the command stream is GPU-written
    // (instanceCount per entry = compacted count), so plain indirect draws
    // consume the compacted instance counts directly.
    auto drawOpaque = [&](VkPipeline pipe, uint32_t from) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        if (direct) {
            for (uint32_t i = from; i < nDraws; ++i) {
                const auto& d = m_cpuDraws[i];
                vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex,
                          d.firstInstance);
            }
        } else {
            vkCmdDrawIndirect(cmd, m_drawCmds[m_cmdSlot].buf,
                              VkDeviceSize(from) * stride, nDraws - from, stride);
        }
    };
    // No barrier here for the host-written commands: submitting makes host
    // writes visible, and a barrier is not allowed inside rendering.
    if (gpuCull && m_waterDraws > 0) {
        // cull mode: the opaque command stream is GPU-written; the water
        // stream stays CPU-written
        auto* wdst =
            static_cast<VkDrawIndirectCommand*>(m_waterCmds[m_cmdSlot].mapped);
        if (wdst && m_cpuWaterDraws.size() <= kMaxChunkDraws)
            memcpy(wdst, m_cpuWaterDraws.data(), m_cpuWaterDraws.size() * stride);
    }
    const float bandBias = floatDepth() ? 0.0f : -depthTol * float(1 << 23);
    if (nDraws > 0) {
        drawOpaque(m_coverage ? m_opaqueBaseCovPipe : m_opaqueBasePipe, 0);
#ifndef VF_MOBILE
        // Front-surface depth band: pull the band fragments toward the camera
        // by depthTol via the dynamic rasterizer depth bias. The shader no
        // longer writes gl_FragDepth, so early-Z rejects everything farther
        // behind than the tolerance BEFORE shading. Window depth is
        // 0.5*(ndc+1), so the ndc-space tolerance maps to tol/2 buffer
        // units; D24_UNORM's r = 2^-24 -> constant = -tol * 2^23. A float
        // depth buffer's r shrinks with the depth value, so there the vertex
        // shader applies the same offset and the rasterizer adds none.
        vkCmdSetDepthBias(cmd, bandBias, 0.0f, 0.0f);
        drawOpaque(m_opaquePipe, 0);
#endif
    }
    // water surfels: blended over, depth-tested, no depth write.
    // Culled per chunk like opaque (off-screen lake chunks emit nothing).
    if (!m_env.noWater && m_waterDraws > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_waterPipe);
        if (direct) {
            for (const auto& d : m_cpuWaterDraws)
                vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex,
                          d.firstInstance);
        } else {
            vkCmdDrawIndirect(cmd, m_waterCmds[m_cmdSlot].buf, 0, m_waterDraws, stride);
        }
    }
    // lone-disk rims last, over whatever lies behind them (same band bias)
#ifndef VF_MOBILE
    if (nDraws > 0 && m_softRims > 0.0f) {
        vkCmdSetDepthBias(cmd, bandBias, 0.0f, 0.0f);
        drawOpaque(m_rimPipe, 0);
    }
#endif
    m_cmdSlot = (m_cmdSlot + 1) % 3;

    vkCmdEndRendering(cmd);
}

void SplatPass::recordOit(VkCommandBuffer cmd, const RaymarchPush& push, VkExtent2D extent)
{
    if (!m_oitPipe || !m_oitSkyPipe || !m_accumView || !m_revealView || !m_backdropView)
        return;
    // Called AFTER record() this frame, which already ran computeDraws(), the
    // GPU cull and filled m_cpuDraws/m_cpuWaterDraws. We draw from the CPU draw
    // list directly (not the compacted indirect stream): OIT shades every
    // overlapping splat anyway, so ignoring the cull's instance compaction
    // costs a little vertex work but keeps this pass independent of the
    // rotating indirect command slots.
    const VkViewport vp { 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
    const VkRect2D sc { { 0, 0 }, extent };

    // ---- Scope A: sky -> backdrop (one attachment, opaque, no depth) ----
    VkRenderingAttachmentInfo skyColor { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    skyColor.imageView = m_backdropView;
    skyColor.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    skyColor.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    skyColor.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    skyColor.clearValue.color = { 0.0f, 0.0f, 0.0f, 0.0f };
    VkRenderingInfo skyRi { VK_STRUCTURE_TYPE_RENDERING_INFO };
    skyRi.renderArea = { { 0, 0 }, extent };
    skyRi.layerCount = 1;
    skyRi.colorAttachmentCount = 1;
    skyRi.pColorAttachments = &skyColor;
    vkCmdBeginRendering(cmd, &skyRi);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &m_set,
                            0, nullptr);
    vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                       0, sizeof(push), &push);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitSkyPipe);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);

    // ---- Scope B: OIT accumulation (premultiplied colour + alpha, reveal) ----
    VkRenderingAttachmentInfo acc[2] = {};
    attachColour(acc[0], m_accumView);
    acc[0].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    acc[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    acc[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    acc[0].clearValue.color = { 0.0f, 0.0f, 0.0f, 0.0f };
    attachColour(acc[1], m_revealView);
    acc[1].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    acc[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    acc[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    // Reveal starts fully transparent-to-the-stack: Π(1-α) = 1.
    acc[1].clearValue.color = { 1.0f, 1.0f, 1.0f, 1.0f };
    VkRenderingInfo accRi { VK_STRUCTURE_TYPE_RENDERING_INFO };
    accRi.renderArea = { { 0, 0 }, extent };
    accRi.layerCount = 1;
    accRi.colorAttachmentCount = 2;
    accRi.pColorAttachments = acc;
    vkCmdBeginRendering(cmd, &accRi);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &m_set,
                            0, nullptr);
    vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                       0, sizeof(push), &push);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitPipe);
    for (const auto& d : m_cpuDraws)
        vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex, d.firstInstance);
    if (!m_env.noWater)
        for (const auto& d : m_cpuWaterDraws)
            vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex, d.firstInstance);
    vkCmdEndRendering(cmd);
}

void SplatPass::destroy()
{
    if (!m_ctx)
        return;
    VkDevice dev = m_ctx->device();
    if (m_surfelBuf)
        vmaDestroyBuffer(m_ctx->allocator(), m_surfelBuf, m_surfelAlloc);
    for (auto& b : m_paramsBuf)
        if (b.buf)
            destroyBuffer(*m_ctx, b);
    for (auto& b : m_brushBuf)
        if (b.buf)
            destroyBuffer(*m_ctx, b);
    for (auto& b : m_rotBuf)
        if (b.buf)
            destroyBuffer(*m_ctx, b);
    for (auto& c : m_drawCmds)
        if (c.buf)
            destroyBuffer(*m_ctx, c);
    for (auto& c : m_waterCmds)
        if (c.buf)
            destroyBuffer(*m_ctx, c);
    if (m_depthSampleView)
        vkDestroyImageView(m_ctx->device(), m_depthSampleView, nullptr);
    m_depthSampleView = VK_NULL_HANDLE;
    destroyImage3D(*m_ctx, m_depth);
    if (m_pool)
        vkDestroyDescriptorPool(dev, m_pool, nullptr);
    if (m_cullSetPool)
        vkDestroyDescriptorPool(dev, m_cullSetPool, nullptr);
    if (m_cullSetLayout)
        vkDestroyDescriptorSetLayout(dev, m_cullSetLayout, nullptr);
    if (m_cullLayout)
        vkDestroyPipelineLayout(dev, m_cullLayout, nullptr);
    if (m_setLayout)
        vkDestroyDescriptorSetLayout(dev, m_setLayout, nullptr);
    if (m_layout)
        vkDestroyPipelineLayout(dev, m_layout, nullptr);
    if (m_skyPipe)
        vkDestroyPipeline(dev, m_skyPipe, nullptr);
    if (m_skyFlatPipe)
        vkDestroyPipeline(dev, m_skyFlatPipe, nullptr);
    if (m_opaqueBasePipe)
        vkDestroyPipeline(dev, m_opaqueBasePipe, nullptr);
    if (m_opaquePipe)
        vkDestroyPipeline(dev, m_opaquePipe, nullptr);
    if (m_waterPipe)
        vkDestroyPipeline(dev, m_waterPipe, nullptr);
    if (m_cullPipe)
        vkDestroyPipeline(dev, m_cullPipe, nullptr);
    if (m_prepassPipe)
        vkDestroyPipeline(dev, m_prepassPipe, nullptr);
    if (m_coveragePipe)
        vkDestroyPipeline(dev, m_coveragePipe, nullptr);
    if (m_rimPipe)
        vkDestroyPipeline(dev, m_rimPipe, nullptr);
    if (m_opaqueBaseCovPipe)
        vkDestroyPipeline(dev, m_opaqueBaseCovPipe, nullptr);
    if (m_oitSkyPipe)
        vkDestroyPipeline(dev, m_oitSkyPipe, nullptr);
    if (m_oitPipe)
        vkDestroyPipeline(dev, m_oitPipe, nullptr);
    if (m_compactBuf.buf)
        destroyBuffer(*m_ctx, m_compactBuf);
    for (auto& c : m_selBufs)
        if (c.buf)
            destroyBuffer(*m_ctx, c);
    for (auto& b : m_planesBuf)
        if (b.buf)
            destroyBuffer(*m_ctx, b);
    for (auto& b : m_occlBuf)
        if (b.buf)
            destroyBuffer(*m_ctx, b);
    if (m_lightsBuf.buf)
        destroyBuffer(*m_ctx, m_lightsBuf);
    // occlusion culling (Hi-Z depth pyramid)
    for (uint32_t i = 0; i < kMaxHiZMips; ++i)
        if (m_hizViews[i])
            vkDestroyImageView(dev, m_hizViews[i], nullptr);
    if (m_hizSampledView)
        vkDestroyImageView(dev, m_hizSampledView, nullptr);
    if (m_hizSampler)
        vkDestroySampler(dev, m_hizSampler, nullptr);
    if (m_irrSampler)
        vkDestroySampler(dev, m_irrSampler, nullptr);
    if (m_depthSampler)
        vkDestroySampler(dev, m_depthSampler, nullptr);
    destroyImage3D(*m_ctx, m_hiz);
    // Hi-Z build pipeline
    if (m_hizPipe) vkDestroyPipeline(dev, m_hizPipe, nullptr);
    if (m_hizLayout) vkDestroyPipelineLayout(dev, m_hizLayout, nullptr);
    if (m_hizPool) vkDestroyDescriptorPool(dev, m_hizPool, nullptr);
    if (m_hizSetLayout) vkDestroyDescriptorSetLayout(dev, m_hizSetLayout, nullptr);
    // tile path resources
    if (m_tileBinCountPipe)
        vkDestroyPipeline(dev, m_tileBinCountPipe, nullptr);
    if (m_tileBinFillPipe)
        vkDestroyPipeline(dev, m_tileBinFillPipe, nullptr);
    if (m_tileScanPipe)
        vkDestroyPipeline(dev, m_tileScanPipe, nullptr);
    if (m_tileTotalsPipe)
        vkDestroyPipeline(dev, m_tileTotalsPipe, nullptr);
    if (m_tileBasePipe)
        vkDestroyPipeline(dev, m_tileBasePipe, nullptr);
    if (m_tileRenderPipe)
        vkDestroyPipeline(dev, m_tileRenderPipe, nullptr);
    for (Buffer* b : { &m_tileCounts, &m_tileTotals, &m_tileOffsets, &m_tileCursor,
                       &m_tileFrame, &m_dupVals, &m_tileTotal }) {
        if (b->buf)
            destroyBuffer(*m_ctx, *b);
    }
    destroyImage3D(*m_ctx, m_blackCube);
    destroyImage3D(*m_ctx, m_blackLut);
    if (m_blackSampler)
        vkDestroySampler(dev, m_blackSampler, nullptr);
    if (m_tilePool)
        vkDestroyDescriptorPool(dev, m_tilePool, nullptr);
    if (m_tileSetLayout)
        vkDestroyDescriptorSetLayout(dev, m_tileSetLayout, nullptr);
    if (m_tileLayout)
        vkDestroyPipelineLayout(dev, m_tileLayout, nullptr);
    m_surfelBuf = VK_NULL_HANDLE;
    m_pool = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_layout = VK_NULL_HANDLE;
    m_skyPipe = m_opaqueBasePipe = m_opaquePipe = m_waterPipe = VK_NULL_HANDLE;
    m_skyFlatPipe = VK_NULL_HANDLE;
    m_prepassPipe = m_coveragePipe = m_opaqueBaseCovPipe = VK_NULL_HANDLE;
    m_rimPipe = VK_NULL_HANDLE;
    m_oitSkyPipe = m_oitPipe = VK_NULL_HANDLE;
    m_accumView = m_revealView = m_backdropView = VK_NULL_HANDLE;
}

} // namespace vf
