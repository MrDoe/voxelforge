#include "render/relight_pass.hpp"

#include <core/log.hpp>

#include <cstring>
#include <fstream>

namespace vf {

bool RelightPass::init(const Context& ctx, VkDescriptorSetLayout worldSet)
{
    m_ctx = &ctx;
    VkDevice dev = ctx.device();
    std::ifstream f(std::string(VOXELFORGE_SHADER_DIR) + "/sun_relight.comp.spv",
                    std::ios::binary | std::ios::ate);
    if (!f) {
        spdlog::error("relight: sun_relight.comp.spv is missing");
        return false;
    }
    std::vector<uint32_t> code(size_t(f.tellg()) / 4);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(code.data()), std::streamsize(code.size() * 4));

    VkDescriptorSetLayoutBinding b[3] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }
    };
    VkDescriptorSetLayoutCreateInfo li { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.bindingCount = 3;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &m_setLayout) != VK_SUCCESS)
        return false;
    const VkDescriptorSetLayout sets[2] = { worldSet, m_setLayout };
    VkPushConstantRange pc { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RaymarchPush) };
    VkPipelineLayoutCreateInfo pli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_layout) != VK_SUCCESS)
        return false;

    VkShaderModuleCreateInfo mci { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mci.codeSize = code.size() * 4;
    mci.pCode = code.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &mci, nullptr, &mod) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.layout = m_layout;
    cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = mod;
    cpi.stage.pName = "main";
    const VkResult r =
        vkCreateComputePipelines(dev, ctx.pipelineCache(), 1, &cpi, nullptr, &m_pipeline);
    vkDestroyShaderModule(dev, mod, nullptr);
    if (r != VK_SUCCESS) {
        spdlog::error("relight: pipeline failed ({})", int(r));
        m_pipeline = VK_NULL_HANDLE;
        return false;
    }

    VkDescriptorPoolSize size { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 };
    VkDescriptorPoolCreateInfo pi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &m_pool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo ai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = m_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_setLayout;
    return vkAllocateDescriptorSets(dev, &ai, &m_set) == VK_SUCCESS;
}

void RelightPass::setOccluders(const std::vector<uint32_t>& packed)
{
    if (!m_set || packed.empty())
        return;
    vkDeviceWaitIdle(m_ctx->device());
    if (m_occluders.buf)
        destroyBuffer(*m_ctx, m_occluders);
    // written once per world load and read by few rays: host memory will do
    m_occluders = makeBuffer(*m_ctx, packed.size() * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             VMA_MEMORY_USAGE_AUTO, true);
    if (!m_occluders.buf || !m_occluders.mapped) {
        spdlog::error("relight: no memory for {} KiB of occluders", packed.size() / 256);
        return;
    }
    std::memcpy(m_occluders.mapped, packed.data(), packed.size() * 4);
    vmaFlushAllocation(m_ctx->allocator(), m_occluders.alloc, 0, VK_WHOLE_SIZE);
    VkDescriptorBufferInfo bi { m_occluders.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 1, 0, 1,
                             VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
}

// Not from record(): updating a set that the command buffer has bound already
// makes the whole buffer invalid, which happened with the second target.
void RelightPass::bindTargets(VkBuffer surfels, VkBuffer corners)
{
    if (!m_set)
        return;
    // the set must be complete before the pipeline is first used: a target that
    // is not there yet is stood in for by the other
    const VkBuffer want[2] = { surfels ? surfels : corners, corners ? corners : surfels };
    for (int t = 0; t < 2; ++t) {
        if (!want[t] || want[t] == m_bound[t])
            continue;
        vkDeviceWaitIdle(m_ctx->device()); // loaded or grown
        VkDescriptorBufferInfo bi { want[t], 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set,
                                 uint32_t(t == 0 ? 0 : 2), 0, 1,
                                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
        m_bound[t] = want[t];
    }
}

void RelightPass::record(VkCommandBuffer cmd, VkDescriptorSet worldSet, Target target,
                         VkBuffer buffer, const RaymarchPush& push, uint32_t first,
                         uint32_t count, glm::vec3 sun)
{
    if (!ready() || !buffer || !count)
        return;
    const int which = target == Target::MeshCorners ? 1 : 0;
    if (m_bound[which] != buffer)
        return; // bindTargets() was not given this buffer
    // after the previous frame's reads of the surfels, before this one's
    const VkPipelineStageFlags2 readers = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    mb.srcStageMask = readers;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &di);

    RaymarchPush p = push;
    // pc.a drives the voxel walk's distance merging: zero switches it off
    p.a = glm::vec4(0.f);
    p.camPos = glm::vec4(float(first), float(count), float(which), 0.f);
    p.sunDir = glm::vec4(sun, 0.f);
    const VkDescriptorSet sets[2] = { worldSet, m_set };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 2, sets, 0,
                            nullptr);
    vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p), &p);
    vkCmdDispatch(cmd, (count + 63) / 64, 1, 1);

    mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    mb.dstStageMask = readers | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier2(cmd, &di);
}

void RelightPass::destroy()
{
    if (!m_ctx)
        return;
    VkDevice dev = m_ctx->device();
    if (m_occluders.buf)
        destroyBuffer(*m_ctx, m_occluders);
    if (m_pool)
        vkDestroyDescriptorPool(dev, m_pool, nullptr);
    if (m_pipeline)
        vkDestroyPipeline(dev, m_pipeline, nullptr);
    if (m_layout)
        vkDestroyPipelineLayout(dev, m_layout, nullptr);
    if (m_setLayout)
        vkDestroyDescriptorSetLayout(dev, m_setLayout, nullptr);
    m_pool = VK_NULL_HANDLE;
    m_pipeline = VK_NULL_HANDLE;
    m_layout = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_set = VK_NULL_HANDLE;
    m_bound[0] = m_bound[1] = VK_NULL_HANDLE;
    m_ctx = nullptr;
}

} // namespace vf
