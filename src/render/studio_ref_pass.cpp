#include "render/studio_ref_pass.hpp"

#include <core/paths.hpp>

#include <fstream>
#include <vector>

#include <spdlog/spdlog.h>

namespace vf {

namespace {
std::vector<uint8_t> loadSpirv(const std::string& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f)
        return {};
    const size_t n = static_cast<size_t>(f.tellg());
    f.seekg(0);
    std::vector<uint8_t> d(n);
    f.read(reinterpret_cast<char*>(d.data()), std::streamsize(n));
    return d;
}
} // namespace

bool StudioRefPass::init(const Context& ctx)
{
    m_ctx = &ctx;
    VkDevice dev = ctx.device();

    VkDescriptorSetLayoutBinding b[3] = {};
    b[0] = { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[1] = { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
             VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[2] = { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
             VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo li { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.bindingCount = 3;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &m_setLayout) != VK_SUCCESS)
        return false;

    VkPushConstantRange pcr { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(glm::vec4) };
    VkPipelineLayoutCreateInfo pli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &m_setLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_layout) != VK_SUCCESS)
        return false;

    auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/studio_ref.comp.spv");
    if (spirv.empty()) {
        spdlog::warn("studio ref: shader missing");
        return true; // optional pass: runs without it
    }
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
    const VkResult r =
        vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, &m_pipeline);
    vkDestroyShaderModule(dev, mod, nullptr);
    if (r != VK_SUCCESS) {
        spdlog::warn("studio ref: pipeline failed ({})", int(r));
        return true;
    }

    // the 1x1 black dummy and the linear clamp sampler
    std::vector<uint8_t> black(4, 0);
    m_dummy = makeImage2D(ctx, 1, 1, VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    if (m_dummy.img)
        uploadToImage3D(ctx, m_dummy, black.data(), black.size());
    VkSamplerCreateInfo si { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev, &si, nullptr, &m_sampler) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
                                      { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 } };
    VkDescriptorPoolCreateInfo pi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &m_pool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo ai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = m_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_setLayout;
    if (vkAllocateDescriptorSets(dev, &ai, &m_set) != VK_SUCCESS)
        return false;
    return true;
}

void StudioRefPass::writeSet()
{
    if (!m_ctx || !m_set || !m_outView)
        return;
    const VkImageView ref = m_refView ? m_refView : m_dummy.view;
    if (!ref)
        return;
    const VkImageView mask = m_maskView ? m_maskView : m_dummy.view;
    const VkImageLayout maskLayout = m_maskView ? m_maskLayout
                                                : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkDescriptorImageInfo oi { VK_NULL_HANDLE, m_outView, VK_IMAGE_LAYOUT_GENERAL };
    const VkDescriptorImageInfo ri { m_sampler, ref, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const VkDescriptorImageInfo mi { m_sampler, mask, maskLayout };
    VkWriteDescriptorSet w[3] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 0, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 1, 0, 1,
             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ri, nullptr, nullptr };
    w[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 2, 0, 1,
             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &mi, nullptr, nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 3, w, 0, nullptr);
}

void StudioRefPass::setOutputImage(VkImageView view)
{
    if (!m_ctx || !m_set || !m_sampler)
        return;
    // The descriptor set may be read by an in-flight frame.
    vkDeviceWaitIdle(m_ctx->device());
    m_outView = view;
    writeSet();
}

void StudioRefPass::setReferenceImage(VkImageView view)
{
    if (!m_ctx || !m_set || !m_sampler)
        return;
    vkDeviceWaitIdle(m_ctx->device());
    m_refView = view;
    writeSet();
}

void StudioRefPass::setMaskImage(VkImageView view, VkImageLayout layout)
{
    if (!m_ctx || !m_set || !m_sampler)
        return;
    if (m_maskView == view && m_maskLayout == layout)
        return;
    vkDeviceWaitIdle(m_ctx->device());
    m_maskView = view;
    m_maskLayout = layout;
    writeSet();
}

void StudioRefPass::record(VkCommandBuffer cmd, uint32_t extentW, uint32_t extentH,
                           int mode, float gain, glm::vec2 scale, glm::vec2 offset,
                           glm::vec2 picSize, float wipe, float alpha,
                           glm::vec4 region) const
{
    if (m_pipeline == VK_NULL_HANDLE || !m_set || !m_outView)
        return;
    struct PC {
        glm::vec4 extentMode;
        glm::vec4 map;
        glm::vec4 params;
        glm::vec4 region;
    } pc;
    pc.extentMode = glm::vec4(float(extentW), float(extentH), float(mode), gain);
    pc.map = glm::vec4(scale, offset);
    pc.params = glm::vec4(wipe, alpha, picSize);
    pc.region = region;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &m_set, 0,
                            nullptr);
    vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (extentW + 7) / 8, (extentH + 7) / 8, 1);
}

void StudioRefPass::destroy()
{
    if (!m_ctx)
        return;
    VkDevice dev = m_ctx->device();
    destroyImage3D(*m_ctx, m_dummy);
    if (m_sampler)
        vkDestroySampler(dev, m_sampler, nullptr);
    if (m_pool)
        vkDestroyDescriptorPool(dev, m_pool, nullptr);
    if (m_setLayout)
        vkDestroyDescriptorSetLayout(dev, m_setLayout, nullptr);
    if (m_layout)
        vkDestroyPipelineLayout(dev, m_layout, nullptr);
    if (m_pipeline)
        vkDestroyPipeline(dev, m_pipeline, nullptr);
    m_sampler = VK_NULL_HANDLE;
    m_pool = VK_NULL_HANDLE;
    m_set = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_layout = VK_NULL_HANDLE;
    m_pipeline = VK_NULL_HANDLE;
    m_outView = VK_NULL_HANDLE;
    m_refView = VK_NULL_HANDLE;
    m_maskView = VK_NULL_HANDLE;
    m_maskLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    m_ctx = nullptr;
}

} // namespace vf
