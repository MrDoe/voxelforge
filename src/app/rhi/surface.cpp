// Window, swapchain, the offscreen render targets, and device bring-up /
// teardown. The teardown order here is load-bearing (device idle before any
// object is destroyed), so it lives in one file rather than next to whoever
// last added a member.
//
// The ImGui backend appears here because the offscreen targets double as the
// HUD's live scene preview: a resize must drop the old texture handle before
// the image is recreated.
#include "app/app.hpp"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <cstdlib>
#include <limits>
#include <spdlog/spdlog.h>

namespace vf {
namespace app {
namespace {

// VF_RENDER_SCALE, read once; 0 when unset or out of range.
float forcedResolutionScale()
{
    static const float forced = [] {
        const char* e = std::getenv("VF_RENDER_SCALE");
        if (!e)
            return 0.0f;
        const float v = float(std::atof(e));
        if (v >= vf::game::kMinResolutionScale && v <= vf::game::kMaxResolutionScale)
            return v;
        spdlog::warn("VF_RENDER_SCALE='{}' ignored (use {}..{})", e,
                     vf::game::kMinResolutionScale, vf::game::kMaxResolutionScale);
        return 0.0f;
    }();
    return forced;
}

} // namespace

// The 3D view is drawn into its own image and the existing swapchain blit
// scales it to the screen. ImGui keeps drawing at full resolution, so menus and
// HUD text stay crisp. At 1.0 the two sizes are the same.
VkExtent2D App::offscreenExtent() const
{
    const float forced = forcedResolutionScale();
    const vf::game::RenderSize size = vf::game::renderSize(
        m_swapchain.extent().width, m_swapchain.extent().height,
        forced > 0.0f ? forced : m_resolutionScale * m_autoResScale);
    return { size.width, size.height };
}

void App::applyResolutionScale()
{
    if (!m_swapchain.handle())
        return;
    // Game-mode auto resolution: every ~120 frames, step the multiplier
    // toward the frame budget (down when consistently >19 ms, back up when
    // <9 ms). Steps are small and rare — each step recreates the offscreen
    // targets below, a brief hitch — so the controller must stay slow. The
    // editor never auto-scales; a forced VF_RENDER_SCALE wins over both.
    if (m_game.active && forcedResolutionScale() <= 0.0f &&
        ++m_autoResFrames >= 120) {
        m_autoResFrames = 0;
        if (m_avgMs > 19.0f && m_autoResScale > 0.55f) {
            m_autoResScale = std::max(0.55f, m_autoResScale * 0.92f);
            spdlog::info("game: auto resolution down to {:.3f} (frame avg {:.2f} ms)",
                         m_autoResScale, m_avgMs);
        } else if (m_avgMs < 9.0f && m_autoResScale < 1.0f) {
            m_autoResScale = std::min(1.0f, m_autoResScale * 1.03f);
            spdlog::info("game: auto resolution up to {:.3f} (frame avg {:.2f} ms)",
                         m_autoResScale, m_avgMs);
        }
    }
    const VkExtent2D want = offscreenExtent();
    const VkExtent2D have { m_offscreen.extent.width, m_offscreen.extent.height };
    if (want.width == have.width && want.height == have.height) {
        m_appliedResolutionScale = m_resolutionScale;
        return;
    }
    vkDeviceWaitIdle(m_ctx.device());
    if (createOffscreen(want.width, want.height)) {
        m_appliedResolutionScale = m_resolutionScale;
        spdlog::info("render size {}x{}", want.width, want.height);
        return;
    }
    // Too big for this GPU: go back and forget the choice, or every later start
    // would fail the same way.
    spdlog::error("render size {}x{} failed - keeping {}x{}", want.width, want.height,
                  have.width, have.height);
    m_resolutionScale = m_appliedResolutionScale;
    if (!createOffscreen(have.width, have.height))
        spdlog::critical("render size {}x{} cannot be restored", have.width, have.height);
    if (m_game.active) {
        m_game.settings.resolutionScale = m_resolutionScale;
        vf::game::saveSettings(m_game.settingsFile, m_game.settings);
        gameMessage("Not enough graphics memory for that resolution.");
    }
}

bool App::initWindow(const Args& args)
{
    // Automated runs render offscreen and never present, so their window is
    // created unmapped: it cannot take focus or the pointer while it renders.
    const bool headless = !args.shot.empty() || !args.shots.empty() || args.selftest ||
                          args.smokeFrames > 0;
    return m_window.init(args.width, args.height, "Voxelforge", !headless);
}

void App::ensureAcquireSemaphores()
{
    for (VkSemaphore s : m_acquireSems)
        vkDestroySemaphore(m_ctx.device(), s, nullptr);
    // One more than there are images, and at least one per frame in flight: by
    // the time the walk comes round again the frame that waited on it is done.
    m_acquireSems.assign(std::max<size_t>(m_swapchain.imageCount() + 1, kMaxFramesInFlight),
                         VK_NULL_HANDLE);
    VkSemaphoreCreateInfo si { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (VkSemaphore& s : m_acquireSems)
        vkCreateSemaphore(m_ctx.device(), &si, nullptr, &s);
    for (VkSemaphore s : m_presentSems)
        vkDestroySemaphore(m_ctx.device(), s, nullptr);
    m_presentSems.assign(m_swapchain.imageCount(), VK_NULL_HANDLE);
    for (VkSemaphore& s : m_presentSems)
        vkCreateSemaphore(m_ctx.device(), &si, nullptr, &s);
}

bool App::createOffscreen(uint32_t w, uint32_t h)
{
    vf::destroyImage3D(m_ctx, m_offscreen);
    if (m_scenePreview && m_sceneTexId) {
        ImGui_ImplVulkan_RemoveTexture((VkDescriptorSet)m_sceneTexId);
        m_sceneTexId = 0;
    }
    m_offscreen = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    vf::destroyImage3D(m_ctx, m_hdr);
    vf::destroyImage3D(m_ctx, m_gpos);
    m_hdr = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    m_gpos = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    vf::destroyImage3D(m_ctx, m_gnorm);
    m_gnorm = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    // Guidance lanes. Same format as the HDR target they sit beside on purpose:
    // a material response quantised to 8 bits is the exact information these
    // lanes exist to preserve. TRANSFER_SRC so a headless run can read them
    // back and a gate can assert on them, not just look at them.
    vf::destroyImage3D(m_ctx, m_galb);
    vf::destroyImage3D(m_ctx, m_gmat);
    m_galb = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    m_gmat = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    // These are used as GENERAL before anything has moved them there, so
    // they start there.
    if (m_galb.img && m_gmat.img)
        m_ctx.immediateSubmit([&](VkCommandBuffer cmd) {
            for (VkImage img : { m_galb.img, m_gmat.img })
                vf::transitionImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT,
                                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                    VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                    VK_ACCESS_2_MEMORY_WRITE_BIT);
        });
    // --mode 3dgs OIT targets. All are colour-attachment + storage images:
    // the splat pass renders into them, the composite pass reads them as
    // storage. LAZY: the 3dgs mode is opt-in, so these four full-res RGBA16F
    // images are created by ensureOitTargets() on first use (startup
    // --mode 3dgs, F-cycle, or resize) instead of on every run. A resize
    // invalidates the old views, so drop them here; ensureOitTargets() at the
    // end of this function recreates them for an active Dgs session.
    vf::destroyImage3D(m_ctx, m_oitAccum);
    vf::destroyImage3D(m_ctx, m_oitReveal);
    vf::destroyImage3D(m_ctx, m_oitBackdrop);
    vf::destroyImage3D(m_ctx, m_oitBase);
    vf::destroyImage3D(m_ctx, m_ssaoAo);
    m_ssaoAo = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    // SSR scratch for the LDR/shipped path: the pass writes here and the frame
    // copies it back, which is what makes a still bit-reproducible.
    vf::destroyImage3D(m_ctx, m_ssrOut);
    m_ssrOut = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    // FX scratch for the linear-HDR path (VF_LINEAR_FX): the gathering passes'
    // destination and copy-back source, rgba16f to match their declared format.
    vf::destroyImage3D(m_ctx, m_fxScratch);
    m_fxScratch = vf::makeImage2D(
        m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    if (!m_splatPass.recreateDepth(w, h))
        return false;
    if (!m_offscreen.img || !m_hdr.img || !m_gpos.img || !m_gnorm.img ||
        !m_galb.img || !m_gmat.img || !m_ssaoAo.img || !m_ssrOut.img ||
        !m_fxScratch.img)
        return false;
    m_svoPass.updateDescriptors(m_hdr, m_gpos, m_gnorm);
    // The micro overlay composites into the SAME three images, so it must be
    // re-bound whenever they are recreated - otherwise its descriptor set keeps
    // views to freed images and every write lands nowhere. This is why the
    // magenta-diagnostic dispatch produced no pixels at all.
    m_microSvoPass.updateDescriptors(m_hdr, m_gpos, m_gnorm);
    m_furPass.updateDescriptors(m_hdr, m_gpos);
    // NOTE on coverage: the micro overlay and the fur pass composite into
    // hdr/gpos/gnorm but do NOT fill the guidance lanes, so a pixel covered by
    // a micro object or the coat reads back as whatever the world pass left
    // there (zeros over sky). The lanes currently describe the WORLD splat
    // surface only; oGPos.w and the micro/fur coverage are what tell a consumer
    // when a lane is not authoritative. Filling them is the remaining parity
    // work, tracked with the SVO reference backend.
    m_splatPass.updateDescriptors(m_hdr.view, m_gpos.view, m_gnorm.view,
                                  m_galb.view, m_gmat.view,
                                  m_heightImg.view, m_objVolImg.view);
    // OIT targets + their descriptors are bound by ensureOitTargets() only
    // when 3DGS is actually used (or on resize of an active 3DGS session).
    m_postPass.updateDescriptors(m_hdr.view, m_gpos.view, m_offscreen.view);
    if (m_studioRefPass.valid()) {
        m_studioRefPass.setOutputImage(m_offscreen.view);
        m_studioRefPass.setMaskImage(m_gpos.view, VK_IMAGE_LAYOUT_GENERAL);
    }
    // The meter holds a view of m_hdr, so it must be rebound whenever that
    // image is recreated — otherwise it keeps metering a freed image.
    if (m_expoPass.exposureBuffer())
        m_expoPass.updateDescriptors(m_hdr.view);
    // A resize during an active 3DGS session must bring the lazy targets back
    // at the new extent before the next frame renders.
    if (softRimMode(m_renderMode) && !ensureOitTargets())
        return false;
    return true;
}

bool App::ensureOitTargets()
{
    if (m_oitAccum.img != VK_NULL_HANDLE)
        return true;
    const uint32_t w = m_offscreen.extent.width;
    const uint32_t h = m_offscreen.extent.height;
    if (!w || !h)
        return false;
    // Colour attachment + storage; TRANSFER_SRC keeps a headless dump possible.
    const VkImageUsageFlags oitUsage = VK_IMAGE_USAGE_STORAGE_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    m_oitAccum = vf::makeImage2D(m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, oitUsage);
    m_oitReveal = vf::makeImage2D(m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, oitUsage);
    m_oitBackdrop = vf::makeImage2D(m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, oitUsage);
    // The base copy needs TRANSFER_DST (m_hdr -> m_oitBase) and STORAGE (read
    // by the composite); no colour attachment usage.
    m_oitBase = vf::makeImage2D(m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
                                VK_IMAGE_USAGE_STORAGE_BIT |
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (!m_oitAccum.img || !m_oitReveal.img || !m_oitBackdrop.img || !m_oitBase.img) {
        spdlog::critical("3dgs: OIT target allocation failed");
        return false;
    }
    // The splat pass's OIT pipelines and the composite read these views; bind
    // them here, at the same point the images come into existence.
    m_splatPass.setOitTargets(m_oitAccum.view, m_oitReveal.view, m_oitBackdrop.view);
    m_oitPass.updateDescriptors(m_oitAccum.view, m_oitReveal.view,
                                m_oitBackdrop.view, m_hdr.view, m_oitBase.view,
                                m_gpos.view);
    spdlog::info("3dgs: created OIT targets {}x{} ({} MiB)", w, h,
                 double(w) * h * 8.0 * 4.0 / (1024.0 * 1024.0));
    return true;
}

void App::handleResize()
{
    vkDeviceWaitIdle(m_ctx.device());
    glm::ivec2 fbs = m_window.framebufferSize();
    if (!m_swapchain.recreate(uint32_t(fbs.x), uint32_t(fbs.y)) ||
        !createOffscreen(offscreenExtent().width, offscreenExtent().height))
        spdlog::error("resize failed");
    else if (getenv("VF_TRACE"))
        spdlog::info("swapchain recreate: {}x{} framebuffer, {} swapchain images",
                      m_swapchain.extent().width, m_swapchain.extent().height,
                      m_swapchain.imageCount());
    ensureAcquireSemaphores();
}

// Read the optional top-level "lights" array from world.json AND derive
// point lights from emissive materials, then push both into the backends'
// LightUBO. A missing/empty table still uploads a valid zero-count UBO, so
// applyLights() is a no-op and never reads a dangling descriptor.
// Budget rule (adjustable, not fixed): the global emitter budget N
// (m_lightBudget, 1..kMaxLights) caps the UBO fill and the per-pixel
// nearest-K (m_lightK, 1..kLightKMax) caps the marches. AUTHORED lights
// fill the array first - they are explicit intent - and emissive-derived
// lights fill the remainder, with truncation logged loudly. Otherwise
// emissive content could silently evict an authored lamp and the manifest
// would disagree with the GPU with nothing said.
// Derived lights are a function of CONTENT, never persisted: this only
// uploads, writeLightManifest must not learn about them.
// Emission table: palette emitters (mats 9-15, CPU mirror of the
// shader's kEmissive) + any texture flagged "emissive" in world.json.
// The texture part is read from the ATLAS, not the manifest, so
// VF_TEXTURES=0 (which zeroes m_emis) kills the derived light together
// with the glow - the bit-exact escape hatch must stay bit-exact.
std::vector<glm::vec3> App::buildEmissionTable(
    const std::vector<vf::voxel::worldfile::TextureBinding>& bindings,
    const vf::TexAtlas& atlas)
{
    std::vector<glm::vec3> emission(vf::voxel::kPaletteN, glm::vec3(0.0f));
    for (int m = 0; m < vf::voxel::kPaletteN; ++m)
        emission[size_t(m)] = vf::voxel::kEmissive[size_t(m)];
    for (const vf::voxel::worldfile::TextureBinding& b : bindings) {
        if (b.mat < 0 || b.mat >= vf::voxel::kPaletteN)
            continue;
        const float es = atlas.emissiveScale(b.mat);
        if (es <= 0.0f)
            continue;
        // texture mean colour; the 3.0 puts a full-bright (scale 1) texture
        // at roughly a palette emitter's strength, so one gain fits both
        emission[size_t(b.mat)] = atlas.meanColor(b.mat) * (3.0f * es);
    }
    return emission;
}

void App::uploadLightSources()
{
    std::vector<vf::voxel::LightSource> legacyAuthored;
    vf::voxel::worldfile::loadLightManifest(m_manifestPath, legacyAuthored);
    if (!legacyAuthored.empty())
        spdlog::warn("lighting: ignoring {} authored point light(s); use visible "
                     "emissive geometry or sun/moon", legacyAuthored.size());
    const std::vector<glm::vec3> emission =
        buildEmissionTable(m_texBindings, m_texAtlas);
    // FLIP (UBO-256): the bake enumerates the STORE, not the field. Only
    // exposed emissive cells above the water plane contribute; submerged
    // emitters may glow but cannot cast invisible light onto the surface.
    // Uncapped enumeration here - fillLightUBO owns the single truncation.
    std::vector<vf::voxel::VoxelField::EmissiveCluster> clusters;
    m_layers.store().collectEmissive(emission, clusters,
                                     std::numeric_limits<int>::max());
    if (getenv("VF_TRACE_LIGHTS")) {
        spdlog::info("lighting: {} emissive clusters before budget", clusters.size());
        for (size_t i = 0; i < clusters.size(); ++i) {
            const auto& c = clusters[i];
            spdlog::info("light[{}]: pos=({:.2f},{:.2f},{:.2f}) "
                         "color=({:.2f},{:.2f},{:.2f}) intensity={:.2f} "
                         "radius={:.2f}", i, c.pos.x, c.pos.y, c.pos.z,
                         c.color.r, c.color.g, c.color.b, c.intensity, c.radius);
        }
    }

    vf::voxel::LightUBO ubo{};
    const int budget =
        std::clamp(m_lightBudget, 1, vf::voxel::kMaxLights);
    m_lampTuning = vf::voxel::worldfile::loadLampTuning(m_manifestPath);
    m_lampEmission = emission;
    vf::voxel::lampShadows().clear(); // a new world, new walls
    collectMicroEmitters(emission);
    const int n = fillSceneLights(clusters, ubo, true);
    m_baseLights = ubo;
    ++m_baseLightsSerial;
    m_svoPass.setLights(ubo);
    m_splatPass.setLights(ubo);
    m_microSvoPass.setLights(ubo);
    m_furPass.setLights(ubo);
    if (studioLampsOn()) // the studio's lamps stand in for the scene's
        uploadStudioLamps();
    if (n > 0)
        spdlog::info("lighting: {} visible emissive clusters, {}/{} budget used, K={}",
                     n, n, budget, ubo.perPixelK);

    // Indirect term from the SAME ubo, at the tail, so the direct and the
    // baked-indirect term can never be derived from different emitter sets
    // (one of them stale by a frame or a reload). Every call site of
    // uploadLightSources therefore refreshes the volume too: init, world
    // reload and atlas reload. On the first call (init, after every pass
    // init) the image is created, zero-uploaded and bound; later calls only
    // re-upload pixels through the same view.
    uploadIrradianceVolume(ubo);
    // The binding now holds exactly this upload's set: drop the trigger's
    // splice base (a layer toggle or atlas swap may have moved baked
    // content under it; the next stroke re-seeds from the field, which is
    // always cheaper than a wrong splice). The preview overlay state goes
    // with it: both passes hold the resolved set, so there is nothing
    // shifted left to restore and no commit hold left to honour.
    m_derivedClusters.clear();
    m_previewLightsShifted = false;
    m_previewLightsHold = false;
}


bool App::initVulkan()
{
    // Several of these fail without a word of their own; the log is all there is
    // to go on when it happens.
    const auto step = [](bool ok, const char* what) {
        if (!ok)
            spdlog::critical("vulkan init: {} failed", what);
        return ok;
    };
    if (!m_ctx.init(m_window.handle(), true))
        return false;

    glm::ivec2 fb = m_window.framebufferSize();
    // IMMEDIATE is the default: MAILBOX deadlocks after a few thousand frames
    // on NVIDIA 580 + X11 (xcb present wakeup loss) - see swapchain.cpp.
    vf::PresentPolicy policy = vf::PresentPolicy::Immediate;
    if (const char* pm = getenv("VF_PRESENT")) {
        // manual override for testing WSI paths
        if (strcmp(pm, "immediate") == 0)
            policy = vf::PresentPolicy::Immediate;
        else if (strcmp(pm, "mailbox") == 0)
            policy = vf::PresentPolicy::PreferMailbox;
        else
            spdlog::warn("VF_PRESENT='{}' ignored (use immediate|mailbox)", pm);
    }
    if (!m_swapchain.init(m_ctx, uint32_t(fb.x), uint32_t(fb.y), policy))
        return false;
    beginLoadingScreen();
    showLoading("Loading the world", 0.02f);

    // chunked-SVO world synthesis (single render path) ---------------------
    // layered world is the single source: the SVO is synthesized directly
    // from the enabled layer files (no merged cache, no procedural fallback)
    {
        m_manifestPath = vf::voxel::scenery::root() + "/world.json";
        const std::string& manifestPath = m_manifestPath;
        if (!m_studio.active) {
            if (!loadInBackground("Loading the world", 0.02f, 0.30f,
                                  [&] { return m_layers.load(manifestPath); })) {
                spdlog::critical("cannot load {} - run 'ninja -C build world' to bake assets",
                                 manifestPath);
                return false;
            }
            const auto& st = m_layers.stats();
            spdlog::info("SVO world synthesized from layers: {} nodes, {} bricks,"
                         " {}/{} chunks, {:.1f} MB",
                         st.nodes, st.bricks, st.activeChunks,
                         vf::voxel::GRID_N * vf::voxel::GRID_N * vf::voxel::GRID_N,
                         double(st.memoryBytes) / (1024.0 * 1024.0));
            {
                if (!step(m_svoPass.init(m_ctx), "SVO pass"))
                    return false;
                const auto& g = m_layers.gpu();
                m_svoPass.setWorld(g);
                // every layer (incl. MCP-added ai_edits) is listed in the GUI
                syncWorldLayerList();
                rescanWorldLayers();
            }
            m_pushB = glm::vec4(vf::voxel::WORLD, vf::voxel::VOXEL, float(vf::voxel::GRID_N), 0);
        } else {
            // Studio mode: skip the world bake; bind neutral textures below.
            if (!step(m_svoPass.init(m_ctx), "SVO pass")) return false;
            m_pushB = glm::vec4(vf::voxel::WORLD, vf::voxel::VOXEL, float(vf::voxel::GRID_N), 0);
        }
    }

    showLoading("Preparing the graphics", 0.30f);
    // field-derived GPU textures (terrain heights/materials + object shadows)
    if (!m_studio.active) {
        if (!step(uploadTerrainTexture(), "terrain texture upload") ||
            !step(uploadObjVolTexture(), "object volume upload"))
            return false;
    } else {
        // Studio: create 1x1 neutral textures so the micro pass has valid views.
        const glm::vec2 neutralH { 0.f, 0.f }; // y=0, mat=0
        m_heightImg = vf::makeImage2D(m_ctx, 1, 1,
                                      VK_FORMAT_R32G32_SFLOAT,
                                      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                          VK_IMAGE_USAGE_STORAGE_BIT |
                                          VK_IMAGE_USAGE_SAMPLED_BIT);
        vf::uploadToImage3D(m_ctx, m_heightImg, &neutralH, sizeof(neutralH));
        m_ctx.immediateSubmit([&](VkCommandBuffer cmd) {
            vf::transitionImage(cmd, m_heightImg.img, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_IMAGE_LAYOUT_GENERAL,
                                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        });
        m_microSvoPass.setHeightmapView(m_heightImg.view);

        // objvol: 1x1x1 empty (max distance)
        std::vector<int8_t> neutralOv(1, 127); // +kObjVolMax-ish
        m_objVolImg = vf::makeImage3D(m_ctx, 1, 1, 1,
                                      VK_FORMAT_R8_SNORM,
                                      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                          VK_IMAGE_USAGE_STORAGE_BIT |
                                          VK_IMAGE_USAGE_SAMPLED_BIT);
        vf::uploadToImage3D(m_ctx, m_objVolImg, neutralOv.data(), neutralOv.size());
        m_ctx.immediateSubmit([&](VkCommandBuffer cmd) {
            vf::transitionImage(cmd, m_objVolImg.img, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_IMAGE_LAYOUT_GENERAL,
                                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        });
        m_microSvoPass.setObjVolumeView(m_objVolImg.view);
    }

    showLoading("Preparing the graphics", 0.42f);
    if (!step(m_postPass.init(m_ctx), "post pass"))
        return false;
    if (!step(m_studioRefPass.init(m_ctx), "studio reference pass"))
        return false;
    if (!step(m_splatPass.init(m_ctx), "splat pass"))
        return false;
    // Coverage-aware transparent edges, opt-in: one extra full geometry pass
    // counting overlapping disks in the stencil byte so the opaque base seal
    // can skip lone silhouette disks and let the band composite them over sky.
    if (const char* e = getenv("VF_SPLAT_COVERAGE")) {
        const bool on = atoi(e) != 0;
        m_splatPass.setCoverage(on);
        spdlog::info("splat: stencil coverage edges {}", on ? "ON" : "off");
    }
    // The "3DGS edge softness" slider's starting value (0..1), for tests.
    if (const char* e = getenv("VF_OIT_EDGE_OPACITY"))
        m_oitEdgeOpacity = std::clamp(float(atof(e)), 0.0f, 1.0f);
    // Micro-voxel overlay: its OWN pass + buffers, holding separate fine-lattice
    // SVO worlds. Initialised here so its descriptor set exists before any
    // setter writes to it (the same ordering trap that makes a silently unbound
    // lamp read as "the manifest entry does nothing").
    if (!step(m_microSvoPass.init(m_ctx), "micro-object pass"))
        return false;
    m_microSvoPass.updateDescriptors(m_hdr, m_gpos, m_gnorm);
    m_microSvoPass.setHeightmapView(m_heightImg.view);
    m_microSvoPass.setObjVolumeView(m_objVolImg.view);
    // The FUR pass: the translucent hair-card layer over the micro objects.
    // It follows the micro overlay and composites into the same HDR image, so
    // it has to be initialised before the micro objects are loaded (the
    // cards are uploaded to it).
    if (!step(m_furPass.init(m_ctx), "fur pass"))
        return false;
    m_furPass.updateDescriptors(m_hdr, m_gpos);
    m_furPass.setHeightmapView(m_heightImg.view);
    m_furPass.setObjVolumeView(m_objVolImg.view);
    // Load the separate micro SVO worlds now that the pass and its shared
    // resources exist. Independent of the world bake above: these objects are
    // never part of the world record set.
    showLoading("Preparing the graphics", 0.48f);
    loadMicroObjects();
    showLoading("Preparing the graphics", 0.54f);

    // photorealism passes
    if (!step(m_ssrPass.init(m_ctx), "SSR pass")) return false;
    if (!step(m_ssaoPass.init(m_ctx), "SSAO pass")) return false;
    if (!step(m_motionBlurPass.init(m_ctx), "motion blur pass")) return false;
    if (!step(m_dofPass.init(m_ctx), "depth of field pass")) return false;
    if (!step(m_expoPass.init(m_ctx), "exposure pass")) return false;
    if (!step(m_oitPass.init(m_ctx), "transparency pass")) return false;
    m_expoPass.updateDescriptors(m_hdr.view);
    // post.comp reads the meter's SSBO at binding 4. Set it after BOTH passes
    // exist: writing a descriptor of a set that has not been created yet is a
    // silent no-op, and a meter whose value never reaches the shader looks
    // exactly like a flag that does nothing.
    m_postPass.setExposureBuffer(m_expoPass.exposureBuffer());
    if (!step(m_envPass.init(m_ctx), "environment pass")) return false;

    showLoading("Preparing the graphics", 0.58f);
    // optional PNG texture atlas (world.json "textures" table; a missing
    // table is not an error - the palette path stays bit-exact). Both
    // pipelines must be initialised before the descriptors are written.
    if (!m_texAtlas.load(m_ctx, m_manifestPath))
        spdlog::warn("texture atlas: unavailable, using the palette path");
    m_splatPass.setTexAtlas(m_texAtlas.view(), m_texAtlas.sampler(),
                            m_texAtlas.tableUbo());
    m_svoPass.setTexAtlas(m_texAtlas.view(), m_texAtlas.sampler(),
                          m_texAtlas.tableUbo());
    m_microSvoPass.setTexAtlas(m_texAtlas.view(), m_texAtlas.sampler(),
                               m_texAtlas.tableUbo());
    m_furPass.setTexAtlas(m_texAtlas.view(), m_texAtlas.sampler(),
                          m_texAtlas.tableUbo());
    // Ground foliage cards are generated from the atlas bindings and drawn
    // by the fur pass's raster pipeline. Built here so the first frame has
    // them; rebuilt by reloadTexAtlas on a scenery/texture change.
    rebuildGrassCards();
    // seed the GUI picker from the manifest + whatever is on disk
    vf::voxel::worldfile::loadTextureManifest(m_manifestPath, m_texBindings);
    rescanTextureFiles();
    rescanCardFiles();
    // Explicit point lights (world.json "lights" + lights DERIVED from
    // emissive materials). MUST come after every pass init - setLights()
    // writes a descriptor of a set that does not exist until then, and a
    // silent no-op there is exactly the bug where the lamp is in the manifest
    // but contributes nothing in the splat backend - AND after the atlas +
    // manifest texture bindings are loaded, because the derived-light emission
    // table reads the atlas' per-material emissiveScale/meanColor (which
    // VF_TEXTURES=0 zeroes: the escape hatch must kill derived lights too).
    uploadLightSources();
    // headless hook: stage one GUI pick (VF_TEST_TEX_SWAP="mat,file", empty
    // file = palette) so a --shot run exercises the exact pending-apply path
    // the picker uses: write world.json + re-upload the atlas on frame 1.
    if (const char* ts = getenv("VF_TEST_TEX_SWAP"); ts && *ts) {
        char* endp = nullptr;
        const long mat = strtol(ts, &endp, 10);
        if (endp && *endp == ',' && mat >= 0 && mat < 21) {
            const std::string file = endp + 1;
            setTextureBinding(int(mat), file);
            m_texApplyPending = true;
            spdlog::info("VF_TEST_TEX_SWAP: material {} -> '{}'", mat,
                         file.empty() ? "(palette)" : file);
        } else {
            spdlog::warn("VF_TEST_TEX_SWAP: expected \"mat,file\" (got '{}')", ts);
        }
    }

    if (!step(createOffscreen(offscreenExtent().width, offscreenExtent().height),
              "offscreen targets"))
        return false;

    // Hard-edge fit and crease bridges are baked into the stream. Read launch
    // overrides before the first surfel pass; the GUI uses the same members
    // and requests a reload after a committed edit.
    if (const char* e = getenv("VF_EDGE_SHRINK"))
        m_edgeShrink = std::clamp(float(atof(e)), 0.0f, 1.0f);
    if (const char* e = getenv("VF_EDGE_FILL"))
        m_edgeFill = atoi(e) != 0;
    if (const char* e = getenv("VF_EDGE_SIZE"))
        m_edgeBridgeSize = std::max(0.0f, float(atof(e)));
    if (const char* e = getenv("VF_CORNER_FILL"))
        m_cornerFill = atoi(e) != 0;

    // splat backend owns the primary view: build surfels from the live field
    if (m_args.mode == "svo")
        m_renderMode = RenderMode::Svo;
    else if (m_args.mode == "3dgs" || m_args.mode == "dgs")
        m_renderMode = RenderMode::Dgs;
    else if (m_args.mode == "hybrid")
        m_renderMode = RenderMode::Hybrid;
    else
        m_renderMode = RenderMode::Splats;
    if (m_args.mode != "splat" && m_args.mode != "svo" &&
        m_args.mode != "3dgs" && m_args.mode != "dgs" && m_args.mode != "hybrid")
        spdlog::warn("--mode '{}' unknown (use splat|svo|3dgs|hybrid), "
                     "defaulting to splat", m_args.mode);
    // The player's saved renderer decides which surfels the first bake makes
    // (reading it later would bake the world twice).
    if (m_game.active) {
        vf::game::Settings saved;
        saved.renderer = m_renderMode == RenderMode::Svo ? vf::game::Renderer::Voxels
                         : m_renderMode == RenderMode::Dgs
                             ? vf::game::Renderer::Gaussians
                         : m_renderMode == RenderMode::Hybrid
                             ? vf::game::Renderer::Hybrid
                             : vf::game::Renderer::Surfels;
        if (vf::game::loadSettings(m_game.settingsFile, saved))
            m_renderMode =
                saved.renderer == vf::game::Renderer::Voxels      ? RenderMode::Svo
                : saved.renderer == vf::game::Renderer::Gaussians ? RenderMode::Dgs
                : saved.renderer == vf::game::Renderer::Hybrid    ? RenderMode::Hybrid
                                                                  : RenderMode::Splats;
    }
    // createOffscreen() ran before the mode was parsed, so a startup --mode
    // 3dgs is the one path where the lazy targets must be created explicitly.
    if (softRimMode(m_renderMode) && !step(ensureOitTargets(), "OIT targets"))
        return false;
    // A headless --mode svo run never rasterizes surfels, so the ~2 s bake is
    // skipped (interactive SVO still builds them: the F flip to splats needs
    // a valid buffer to draw).
    const bool headlessAtInit = m_args.selftest || m_args.smokeFrames > 0 ||
                                !m_args.shot.empty() || !m_args.shots.empty();
    // Both Splats and Dgs rasterize surfels; only SVO can skip the bake.
    if (m_renderMode != RenderMode::Svo || !headlessAtInit) {
        showLoading("Building the landscape", 0.64f);
        rebuildSurfels();
    }

    // LiveEditor first-touch seeding: splice from the GPU's current chunk run
    // (base surfels) instead of re-baking the whole chunk, so painting starts
    // instantly even in chunks the stroke enters for the first time.
    m_liveEditor.setSeedSource([this](int ci) {
        std::vector<uint8_t> bytes;
        uint32_t edgeCount = 0;
        const uint32_t n = m_splatPass.readChunkSurfels(
            uint32_t(ci), bytes, &edgeCount);
        vf::voxel::SurfelRange range;
        const uint32_t parentCount = n - std::min(n, edgeCount);
        range.surfels.resize(parentCount);
        range.edgeSurfels.resize(n - parentCount);
        if (parentCount)
            std::memcpy(range.surfels.data(), bytes.data(),
                        size_t(parentCount) * sizeof(vf::voxel::Surfel));
        if (n > parentCount)
            std::memcpy(range.edgeSurfels.data(),
                        bytes.data() + size_t(parentCount) * sizeof(vf::voxel::Surfel),
                        size_t(n - parentCount) * sizeof(vf::voxel::Surfel));
        return range;
    });
    showLoading("Almost there", 0.98f);
    if (!m_studio.active) loadStoreOverlay(); // restore the async-saved live-edit overlay, if any

    // VF_DUMP_CHUNK=N: read one chunk's base surfels back from the GPU and
    // report the tan_aspect.w (texture override) distribution - a quick
    // sanity check that the phase-2 byte actually arrives on the GPU
    if (const char* dc = getenv("VF_DUMP_CHUNK")) {
        const int ci = atoi(dc);
        std::vector<uint8_t> bytes;
        const uint32_t n = m_splatPass.readChunkSurfels(uint32_t(ci), bytes);
        std::vector<vf::voxel::Surfel> sf(n);
        if (n)
            std::memcpy(sf.data(), bytes.data(), size_t(n) * sizeof(*sf.data()));
        int nonzero = 0;
        for (const auto& s : sf)
            if (s.tan_aspect.w > 0.5f)
                ++nonzero;
        spdlog::info("VF_DUMP_CHUNK {}: {} surfels, tan_aspect.w>0.5 on {}",
                     ci, n, nonzero);
    }

    // frame sync ---------------------------------------------------------
    VkCommandPoolCreateInfo pci { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = m_ctx.graphicsFamily();
    if (vkCreateCommandPool(m_ctx.device(), &pci, nullptr, &m_framePool) != VK_SUCCESS)
        return false;

    ensureAcquireSemaphores();

    m_frames.resize(kMaxFramesInFlight);
    for (auto& f : m_frames) {
        VkSemaphoreCreateInfo si { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        VkFenceCreateInfo fi { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateSemaphore(m_ctx.device(), &si, nullptr, &f.imageAvailable);
        vkCreateFence(m_ctx.device(), &fi, nullptr, &f.inFlight);

        VkCommandBufferAllocateInfo ai { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = m_framePool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vkAllocateCommandBuffers(m_ctx.device(), &ai, &f.cmd);
    }

    // GPU timestamp profiling pool: kProfMarks per frame slot
    VkPhysicalDeviceProperties pp {};
    vkGetPhysicalDeviceProperties(m_ctx.physicalDevice(), &pp);
    m_profPeriodNs = double(pp.limits.timestampPeriod);
    VkQueryPoolCreateInfo qpi { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpi.queryCount = kProfMarks * kMaxFramesInFlight;
    if (vkCreateQueryPool(m_ctx.device(), &qpi, nullptr, &m_profPool) != VK_SUCCESS) {
        m_profPool = VK_NULL_HANDLE; // profiling is best-effort, never fatal
        spdlog::warn("timestamp query pool unavailable - GPU profiling disabled");
    }
    m_ctx.savePipelineCache(); // every pipeline exists now
    endLoadingScreen();
    return true;
}

void App::destroy()
{
    m_chatUi.shutdown();
    if (!m_ctx.device()) {
        // init failed before device creation: only tear down what exists
        m_swapchain.destroy();
        m_ctx.shutdown();
        m_window.shutdown();
        return;
    }
    vkDeviceWaitIdle(m_ctx.device());
    for (auto& f : m_frames) {
        vkDestroySemaphore(m_ctx.device(), f.imageAvailable, nullptr);
        vkDestroyFence(m_ctx.device(), f.inFlight, nullptr);
    }
    for (VkSemaphore s : m_acquireSems)
        vkDestroySemaphore(m_ctx.device(), s, nullptr);
    for (VkSemaphore s : m_presentSems)
        vkDestroySemaphore(m_ctx.device(), s, nullptr);
    m_frames.clear();
    if (m_framePool)
        vkDestroyCommandPool(m_ctx.device(), m_framePool, nullptr);

    m_relightPass.destroy();
    m_svoPass.destroy();
    m_splatPass.destroy();
    studioRefDestroy();
    m_postPass.destroy();
    m_studioRefPass.destroy();
    m_expoPass.destroy();
    m_oitPass.destroy();
    m_microSvoPass.destroy();
    m_furPass.destroy();
    m_ssrPass.destroy();
    m_ssaoPass.destroy();
    m_motionBlurPass.destroy();
    m_dofPass.destroy();
    m_envPass.destroy();
    if (m_profPool)
        vkDestroyQueryPool(m_ctx.device(), m_profPool, nullptr);
    vf::destroyImage3D(m_ctx, m_objVolImg);
    vf::destroyImage3D(m_ctx, m_heightImg);
    vf::destroyImage3D(m_ctx, m_irrImg);
    vf::destroyImage3D(m_ctx, m_offscreen);
    vf::destroyImage3D(m_ctx, m_hdr);
    vf::destroyImage3D(m_ctx, m_gpos);
    vf::destroyImage3D(m_ctx, m_gnorm);
    vf::destroyImage3D(m_ctx, m_galb);
    vf::destroyImage3D(m_ctx, m_gmat);
    vf::destroyImage3D(m_ctx, m_oitAccum);
    vf::destroyImage3D(m_ctx, m_oitReveal);
    vf::destroyImage3D(m_ctx, m_oitBackdrop);
    vf::destroyImage3D(m_ctx, m_oitBase);
    vf::destroyImage3D(m_ctx, m_fxScratch);
    vf::destroyImage3D(m_ctx, m_ssaoAo);
    vf::destroyImage3D(m_ctx, m_ssrOut);
    destroyTextureThumbnails();
    destroyCardThumbnails();
    m_texAtlas.destroy(); // atlas owns a sampler + a 2D-array image + a UBO
    m_swapchain.destroy();
    m_ctx.shutdown();
    m_window.shutdown();
}

} // namespace app
} // namespace vf
