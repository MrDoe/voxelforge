#include "render/post_pass.hpp"
#include <core/paths.hpp>
#include <fstream>
#include <spdlog/spdlog.h>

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
} // namespace

bool PostPass::init(const Context& ctx)
{
    m_ctx = &ctx;
    VkDevice dev = ctx.device();

    VkDescriptorSetLayoutBinding b[5] = {};
    b[0] = { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[2] = { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[3] = { 3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[4] = { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };

    VkDescriptorSetLayoutCreateInfo li { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.bindingCount = 5;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &m_setLayout) != VK_SUCCESS)
        return false;

    VkPushConstantRange pc { VK_SHADER_STAGE_COMPUTE_BIT, 0,
                             sizeof(RaymarchPush) + sizeof(glm::vec4) };
    VkPipelineLayoutCreateInfo pli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &m_setLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_layout) != VK_SUCCESS)
        return false;

    auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/post.comp.spv");
    if (spirv.empty())
        return false;
    VkShaderModuleCreateInfo mci { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mci.codeSize = spirv.size();
    mci.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule mod;
    vkCreateShaderModule(dev, &mci, nullptr, &mod);
    VkComputePipelineCreateInfo cpi { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.layout = m_layout;
    cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = mod;
    cpi.stage.pName = "main";
    VkResult r = vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, &m_pipeline);
    vkDestroyShaderModule(dev, mod, nullptr);
    if (r != VK_SUCCESS) {
        spdlog::critical("post: pipeline failed ({})", int(r));
        return false;
    }

    VkDescriptorPoolSize sizes[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 * kSlots },
                                      { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSlots },
                                      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSlots } };
    VkDescriptorPoolCreateInfo pi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pi.maxSets = kSlots;
    pi.poolSizeCount = 3;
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

    glm::vec4 init[8] = { m_selFeed, m_hovFeed, m_depthHit, m_depthFar,
                          m_depthNear, m_depthTint, m_boxLo, m_boxHi };
    for (uint32_t s = 0; s < kSlots; ++s) {
        m_selection[s] = makeBuffer(ctx, 8 * sizeof(glm::vec4),
                                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                    VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
        if (!m_selection[s].buf || !m_selection[s].mapped)
            return false;
        memcpy(m_selection[s].mapped, init, sizeof(init));
        VkDescriptorBufferInfo selInfo { m_selection[s].buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                 m_sets[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                 nullptr, &selInfo, nullptr };
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
    }
    return true;
}

void PostPass::updateDescriptors(VkImageView hdrView, VkImageView gposView, VkImageView outView)
{
    if (!m_sets[0] || !m_ctx)
        return;
    VkDescriptorImageInfo ii { VK_NULL_HANDLE, hdrView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo gi { VK_NULL_HANDLE, gposView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo oi { VK_NULL_HANDLE, outView, VK_IMAGE_LAYOUT_GENERAL };
    for (VkDescriptorSet s : m_sets) {
        VkWriteDescriptorSet w[3] = {};
        w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 0, 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr };
        w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 1, 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &gi, nullptr, nullptr };
        w[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 2, 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, nullptr, nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 3, w, 0, nullptr);
        if (m_expoBuf) {
            VkDescriptorBufferInfo ei { m_expoBuf, 0, VK_WHOLE_SIZE };
            VkWriteDescriptorSet ew { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 4,
                                      0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ei,
                                      nullptr };
            vkUpdateDescriptorSets(m_ctx->device(), 1, &ew, 0, nullptr);
        }
    }
}

void PostPass::setExposureBuffer(VkBuffer buf)
{
    m_expoBuf = buf;
    if (!buf || !m_sets[0] || !m_ctx)
        return;
    VkDescriptorBufferInfo ei { buf, 0, VK_WHOLE_SIZE };
    for (VkDescriptorSet s : m_sets) {
        VkWriteDescriptorSet ew { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 4,
                                  0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ei,
                                  nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &ew, 0, nullptr);
    }
}

void PostPass::record(VkCommandBuffer cmd, const RaymarchPush& push, uint32_t frameSlot,
                      float skyHdrGain, glm::vec2 studioFloor) const
{
    static_assert(sizeof(PC) == sizeof(RaymarchPush) + 16);
    PC pcData;
    pcData.base = push;
    pcData.skyGain = glm::vec4(skyHdrGain, studioFloor.x, studioFloor.y, 0.f);
    // This set/buffer was last used kSlots frames ago, and the frame loop has
    // waited for that frame.
    m_slot = frameSlot % kSlots;
    m_set = m_sets[m_slot];
    if (m_selection[m_slot].mapped) {
        glm::vec4 feeds[8] = { m_selFeed, m_hovFeed, m_depthHit, m_depthFar,
                               m_depthNear, m_depthTint, m_boxLo, m_boxHi };
        memcpy(m_selection[m_slot].mapped, feeds, sizeof(feeds));
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &m_set, 0,
                            nullptr);
    vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                       sizeof(pcData), &pcData);
    vkCmdDispatch(cmd, uint32_t(push.a.z + 7) / 8, uint32_t(push.a.w + 7) / 8, 1);
}

void PostPass::destroy()
{
    if (!m_ctx)
        return;
    VkDevice dev = m_ctx->device();
    for (auto& b : m_selection)
        if (b.buf)
            destroyBuffer(*m_ctx, b);
    if (m_pool)
        vkDestroyDescriptorPool(dev, m_pool, nullptr);
    if (m_setLayout)
        vkDestroyDescriptorSetLayout(dev, m_setLayout, nullptr);
    if (m_layout)
        vkDestroyPipelineLayout(dev, m_layout, nullptr);
    if (m_pipeline)
        vkDestroyPipeline(dev, m_pipeline, nullptr);
    m_pool = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_layout = VK_NULL_HANDLE;
    m_pipeline = VK_NULL_HANDLE;
}

} // namespace vf
