// ImGui bring-up: the context, the dense editor theme, the GLFW/Vulkan
// backends, the font atlas, and the linear sampler the HUD's live scene
// thumbnail samples.
#include "app/app.hpp"
#include "app/game/game_ui.hpp"
#include "core/paths.hpp"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <spdlog/spdlog.h>

#include <filesystem>

namespace vf {
namespace app {

// The theme tokens stay local to ImGui, so neither the world nor the renderers
// are affected by the editor skin.
void App::initImGui()
{
    const Args& args = m_args;
    // ImGui ---------------------------------------------------------------
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad; // the game's menus with a pad
    ImGui::StyleColorsDark();
    // A modern editor skin: one cool slate family, one cyan accent, and
    // FOUR surface levels (window < raised < control < overlay) so a control
    // can be told apart from the panel it sits in without a border doing all
    // the work. The accent is reserved for STATE - what is active, what is
    // armed, what is on - and is never used for a label, because a page where
    // everything is highlighted highlights nothing.
    //
    // The tokens stay local to ImGui: the world and the renderers are
    // unaffected by the editor skin.
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(12.0f, 10.0f);
    style.FramePadding = ImVec2(9.0f, 6.0f);
    style.CellPadding = ImVec2(7.0f, 5.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.WindowRounding = 10.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 7.0f;
    style.PopupRounding = 10.0f;
    style.GrabRounding = 6.0f;
    style.ScrollbarRounding = 8.0f;
    style.TabRounding = 6.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 12.0f;
    ImVec4* colors = style.Colors;
    // surfaces: window < raised < control < overlay
    colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.067f, 0.086f, 1.00f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.071f, 0.086f, 0.110f, 1.00f);
    colors[ImGuiCol_PopupBg] = ImVec4(0.086f, 0.102f, 0.129f, 1.00f);
    colors[ImGuiCol_Border] = ImVec4(0.137f, 0.169f, 0.212f, 1.00f);
    // text: primary / secondary / tertiary
    colors[ImGuiCol_Text] = ImVec4(0.902f, 0.929f, 0.953f, 1.00f);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.427f, 0.478f, 0.541f, 1.00f);
    // controls
    colors[ImGuiCol_FrameBg] = ImVec4(0.090f, 0.106f, 0.133f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.122f, 0.153f, 0.192f, 1.00f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.149f, 0.192f, 0.239f, 1.00f);
    colors[ImGuiCol_TitleBg] = ImVec4(0.055f, 0.067f, 0.086f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.098f, 0.137f, 0.176f, 1.00f);
    // the group band: a raised surface, one step above the panel
    colors[ImGuiCol_Header] = ImVec4(0.102f, 0.129f, 0.165f, 1.00f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.133f, 0.176f, 0.220f, 1.00f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.157f, 0.208f, 0.259f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.110f, 0.137f, 0.173f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.122f, 0.294f, 0.353f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.145f, 0.392f, 0.471f, 1.00f);
    // accent: state only
    colors[ImGuiCol_CheckMark] = ImVec4(0.204f, 0.804f, 0.925f, 1.00f);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.180f, 0.616f, 0.722f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.204f, 0.804f, 0.925f, 1.00f);
    colors[ImGuiCol_Separator] = ImVec4(0.129f, 0.157f, 0.196f, 1.00f);
    colors[ImGuiCol_TableHeaderBg] = ImVec4(0.090f, 0.110f, 0.141f, 1.00f);
    colors[ImGuiCol_TableBorderStrong] = ImVec4(0.137f, 0.169f, 0.212f, 1.00f);
    colors[ImGuiCol_TableRowBg] = ImVec4(0.071f, 0.086f, 0.110f, 1.00f);
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(0.086f, 0.106f, 0.133f, 1.00f);
    colors[ImGuiCol_TextSelectedBg] = ImVec4(0.122f, 0.294f, 0.353f, 0.65f);
    colors[ImGuiCol_NavHighlight] = ImVec4(0.204f, 0.804f, 0.925f, 0.65f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.204f, 0.804f, 0.925f, 1.00f);
    // Capture the authored style once, before any text-size scaling, so a
    // scale change can reset instead of compounding (ScaleAllSizes is not
    // idempotent). The UI-settings manifest key uiFontScale drives the scale.
    m_uiBaseStyle = style;

    ImGui_ImplGlfw_InitForVulkan(m_window.handle(), true);

    ImGui_ImplVulkan_InitInfo vi {};
    vi.Instance = m_ctx.instance();
    vi.PhysicalDevice = m_ctx.physicalDevice();
    vi.Device = m_ctx.device();
    vi.QueueFamily = m_ctx.graphicsFamily();
    vi.Queue = m_ctx.graphicsQueue();
    vi.MinImageCount = 3;
    vi.ImageCount = uint32_t(m_swapchain.imageCount());
    vi.DescriptorPoolSize = 128;
    vi.UseDynamicRendering = true;
    vi.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    vi.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    vi.PipelineRenderingCreateInfo.pColorAttachmentFormats = m_swapchain.formatPtr();
    vi.CheckVkResultFn = [](VkResult r) {
        if (r != VK_SUCCESS)
            spdlog::error("ImGui Vulkan backend error {}", int(r));
    };
    ImGui_ImplVulkan_Init(&vi);
    ImGui_ImplVulkan_CreateFontsTexture();
    rebuildUiFont(); // apply the startup uiFontScale (usually 1.0)



    // linear sampler for UI textures (e.g. the live scene-preview thumbnail)
    VkSamplerCreateInfo sci { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(m_ctx.device(), &sci, nullptr, &m_uiSampler);
    m_scenePreview = getenv("VF_SCENE_PREVIEW") != nullptr;

    // AI chat
    if (!m_chatInitialized) {
        std::string aiErr;
        if (!m_chatUi.init(&aiErr))
            spdlog::warn("AI panel: OpenCode service unavailable ({})", aiErr);
        m_chatInitialized = true;
    }
}

void App::rebuildUiFont()
{
    if (!ImGui::GetCurrentContext() || !m_ctx.device())
        return;
    ImGui_ImplVulkan_DestroyFontsTexture();
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.SizePixels = 13.0f * m_uiFontScale; // ImGui default pixel size
    io.Fonts->AddFontDefault(&cfg);
    // The game's own type (assets/fonts, SIL OFL): a serif for the body and for titles,
    // baked large and scaled down so the menus follow the screen size (game_ui.hpp).
    {
        namespace fs = std::filesystem;
        const std::string dir = std::string(assetDir()) + "/fonts/";
        static const ImWchar ranges[] = { 0x0020, 0x00FF, 0x2013, 0x2014, 0x2018, 0x201E, 0x2022, 0x2022,
                                          0x2026, 0x2026, 0 };
        ImFontConfig fc;
        fc.OversampleH = 2;
        fc.OversampleV = 2;
        const auto load = [&](const char* file, float px) -> ImFont* {
            std::error_code ec;
            if (!fs::exists(dir + file, ec))
                return nullptr;
            return io.Fonts->AddFontFromFileTTF((dir + file).c_str(), px, &fc, ranges);
        };
        gameui::Fonts& f = gameui::fonts();
        f.body = load("NotoSerif-Regular.ttf", gameui::kBodyPx);
        f.bold = load("NotoSerif-Bold.ttf", gameui::kBodyPx);
        f.title = load("NotoSerifDisplay-Bold.ttf", gameui::kTitlePx);
        if (!f.body)
            spdlog::warn("ui: the game fonts are missing from '{}'; the default font is used", dir);
    }
    // Font doubles at scale 2.0, but doubling every padding/row as well
    // wastes the pane; scale widget metrics only half as much. The sidebar
    // rail/footer/pane width scales fully (see sidebar.cpp).
    const float styleScale = 1.0f + (m_uiFontScale - 1.0f) * 0.5f;
    // Reset first: ScaleAllSizes compounds if applied repeatedly.
    ImGui::GetStyle() = m_uiBaseStyle;
    if (styleScale != 1.0f)
        ImGui::GetStyle().ScaleAllSizes(styleScale);
    ImGui_ImplVulkan_CreateFontsTexture();
    spdlog::info("ui: ImGui font rebuilt at scale {:.2f}", m_uiFontScale);
}

} // namespace app
} // namespace vf
