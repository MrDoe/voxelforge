// What the player sees while the game starts. Reading the world and building
// its surfaces take most of a minute on a phone, so those run on a worker
// thread while this redraws.
#include "app/app.hpp"

#include <imgui.h>
#include <imgui_impl_vulkan.h>
#include <imgui_impl_glfw.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <string>

namespace vf {
namespace app {

void App::beginLoadingScreen()
{
    // Headless runs never SHOW the loading screen, but they must still init
    // ImGui HERE, before the world load allocates its buffers: the late init
    // in run() (after the load) dies in CreateFontsTexture on this driver
    // once the surfel buffer holds a few hundred MiB (VK_ERROR_
    // INITIALIZATION_FAILED, then a GLX crash) — measured 2026-12-09, every
    // --smoke/--shot attempt. The fence (and with it the screen) stays
    // interactive-only; showLoading/endLoadingScreen guard on it.
    const bool headless = !m_args.shot.empty() || !m_args.shots.empty() ||
                          m_args.selftest || m_args.smokeFrames > 0;
    if (!headless) {
        VkFenceCreateInfo fi { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (vkCreateFence(m_ctx.device(), &fi, nullptr, &m_loadingFence) != VK_SUCCESS)
            return;
    }
    initImGui();
}

void App::endLoadingScreen()
{
    if (m_loadingFence)
        vkDestroyFence(m_ctx.device(), m_loadingFence, nullptr);
    m_loadingFence = VK_NULL_HANDLE;
}

void App::showLoading(const char* what, float done)
{
    if (!m_loadingFence)
        return;
    if (m_loadingStep != what) {
        m_loadingStep = what;
        spdlog::info("loading: {}", what);
    }
    // Keeps the window answering. On Android this is also where switching to
    // another app releases the surface; loading then goes on without a picture.
    m_window.pollEvents();
    if (!m_swapchain.handle())
        return;
    uint32_t index = 0;
    const VkResult got = vkAcquireNextImageKHR(m_ctx.device(), m_swapchain.handle(),
                                               100'000'000, VK_NULL_HANDLE,
                                               m_loadingFence, &index);
    if (got != VK_SUCCESS && got != VK_SUBOPTIMAL_KHR) {
        if (got == VK_ERROR_OUT_OF_DATE_KHR) {
            const glm::ivec2 size = m_window.framebufferSize();
            m_swapchain.recreate(uint32_t(size.x), uint32_t(size.y));
        }
        return;
    }
    vkWaitForFences(m_ctx.device(), 1, &m_loadingFence, VK_TRUE, UINT64_MAX);
    vkResetFences(m_ctx.device(), 1, &m_loadingFence);

    const VkExtent2D extent = m_swapchain.extent();
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImU32 gold = IM_COL32(255, 199, 92, 255), ink = IM_COL32(244, 238, 224, 255);
    dl->AddRectFilled(ImVec2(0.f, 0.f), screen, IM_COL32(12, 14, 18, 255));
    const auto centred = [&](const std::string& s, float size, float y, ImU32 colour) {
        const ImVec2 t = font->CalcTextSizeA(size, 1e9f, 0.f, s.c_str());
        dl->AddText(font, size, ImVec2((screen.x - t.x) * 0.5f, y), colour, s.c_str());
        return (screen.x + t.x) * 0.5f;
    };
    const std::string title = m_game.active ? m_game.data.title : std::string("Voxelforge");
    centred(title, screen.y / 11.f, screen.y * 0.32f, gold);
    const float small = screen.y / 24.f;
    const float end = centred(what, small, screen.y * 0.52f, ink);
    // moving dots: the long steps cannot say how far they are
    const double now = std::chrono::duration<double>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    const std::string dots(size_t(1 + int(now * 3.0) % 3), '.');
    dl->AddText(font, small, ImVec2(end, screen.y * 0.52f), ink, dots.c_str());
    const ImVec2 a(screen.x * 0.3f, screen.y * 0.62f);
    const ImVec2 b(screen.x * 0.7f, a.y + screen.y * 0.02f);
    dl->AddRectFilled(a, b, IM_COL32(60, 62, 70, 255), 4.f);
    dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * std::clamp(done, 0.f, 1.f), b.y),
                      gold, 4.f);
    ImGui::Render();
    ImDrawData* data = ImGui::GetDrawData();

    const VkImage image = m_swapchain.image(index);
    m_ctx.immediateSubmit([&](VkCommandBuffer cmd) {
        vf::transitionImage(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_ACCESS_2_NONE,
                            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        VkRenderingAttachmentInfo att { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        att.imageView = m_swapchain.imageViews()[index];
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, extent };
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        vkCmdBeginRendering(cmd, &ri);
        ImGui_ImplVulkan_RenderDrawData(data, cmd);
        vkCmdEndRendering(cmd);
        vf::transitionImage(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                            VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE);
    });
    VkPresentInfoKHR pi { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.swapchainCount = 1;
    pi.pSwapchains = m_swapchain.handlePtr();
    pi.pImageIndices = &index;
    vkQueuePresentKHR(m_ctx.graphicsQueue(), &pi);
}

bool App::loadInBackground(const char* what, float from, float to,
                           const std::function<bool()>& work)
{
    if (!m_loadingFence)
        return work();
    // `work` must not touch Vulkan or anything the loading screen draws from
    std::future<bool> result = std::async(std::launch::async, work);
    const auto start = std::chrono::steady_clock::now();
    while (result.wait_for(std::chrono::milliseconds(33)) != std::future_status::ready) {
        const float s =
            std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
        // creep towards the step's end without ever reaching it
        showLoading(what, from + (to - from) * (1.0f - std::exp(-s / 12.0f)));
    }
    return result.get();
}

} // namespace app
} // namespace vf
