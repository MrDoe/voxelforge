#include "render/ssr_pass.hpp"
#include <core/log.hpp>
#include <fstream>
#include <spdlog/spdlog.h>

namespace vf {

namespace {
std::vector<uint8_t> loadSpirv(const std::string& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    size_t n = static_cast<size_t>(f.tellg()); f.seekg(0);
    std::vector<uint8_t> d(n); f.read(reinterpret_cast<char*>(d.data()), n);
    return d;
}
}

bool SSRPass::init(const Context& ctx)
{
    m_ctx = &ctx; VkDevice dev = ctx.device();
    VkDescriptorSetLayoutBinding b[5] = {};
    b[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    // binding 4 = guidance albedo/roughness lane (a = roughness).
    b[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.bindingCount = 5; li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &m_setLayout) != VK_SUCCESS) return false;
    VkPushConstantRange pc{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RaymarchPush) }; // must match the shader PC block (128 B)
    VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount=1; pli.pSetLayouts=&m_setLayout; pli.pushConstantRangeCount=1; pli.pPushConstantRanges=&pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_layout) != VK_SUCCESS) return false;
    auto spirv = loadSpirv(std::string(VOXELFORGE_SHADER_DIR) + "/ssr.comp.spv");
    if (spirv.empty()) return false;
    VkShaderModuleCreateInfo mci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mci.codeSize = spirv.size(); mci.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule mod; vkCreateShaderModule(dev, &mci, nullptr, &mod);
    VkComputePipelineCreateInfo cpi{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.layout = m_layout; cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpi.stage.module = mod; cpi.stage.pName = "main";
    VkResult r = vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, &m_pipeline);
    vkDestroyShaderModule(dev, mod, nullptr);
    if (r != VK_SUCCESS) return false;
    VkDescriptorPoolSize sizes[1] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 5 } };
    VkDescriptorPoolCreateInfo pi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pi.maxSets=1; pi.poolSizeCount=1; pi.pPoolSizes=sizes;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &m_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool=m_pool; ai.descriptorSetCount=1; ai.pSetLayouts=&m_setLayout;
    return vkAllocateDescriptorSets(dev, &ai, &m_set) == VK_SUCCESS;
}

void SSRPass::destroy()
{
    if (!m_ctx) return;
    VkDevice dev = m_ctx->device();
    if (m_pool) vkDestroyDescriptorPool(dev,m_pool,nullptr);
    if (m_setLayout) vkDestroyDescriptorSetLayout(dev,m_setLayout,nullptr);
    if (m_layout) vkDestroyPipelineLayout(dev,m_layout,nullptr);
    if (m_pipeline) vkDestroyPipeline(dev,m_pipeline,nullptr);
}

void SSRPass::updateDescriptors(VkImageView hdrView, VkImageView gposView,
                                VkImageView gnormView, VkImageView outView,
                                VkImageView galbView)
{
    if (!m_set || !m_ctx) return;
    VkDescriptorImageInfo i0{ VK_NULL_HANDLE, hdrView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo i1{ VK_NULL_HANDLE, gposView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo i3{ VK_NULL_HANDLE, gnormView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo i2{ VK_NULL_HANDLE, outView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo i4{ VK_NULL_HANDLE, galbView, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[5] = {};
    w[0]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,m_set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,&i0,nullptr,nullptr};
    w[1]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,m_set,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,&i1,nullptr,nullptr};
    w[2]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,m_set,2,0,1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,&i2,nullptr,nullptr};
    w[3]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,m_set,3,0,1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,&i3,nullptr,nullptr};
    w[4]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,m_set,4,0,1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,&i4,nullptr,nullptr};
    vkUpdateDescriptorSets(m_ctx->device(),5,w,0,nullptr);
}

void SSRPass::record(VkCommandBuffer cmd, uint32_t width, uint32_t height, const RaymarchPush& push) const
{
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &m_set, 0, nullptr);
    vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RaymarchPush), &push);
    vkCmdDispatch(cmd, (width+7)/8, (height+7)/8, 1);
}

} // namespace vf
