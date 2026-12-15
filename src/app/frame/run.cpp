// The frame loop and its startup ordering. This is the ONLY file that knows
// the sequence; each step it performs lives in the slice named in the call.
//
// The loop body is deliberately thin. Two rules keep it from regrowing into a
// monolith, and both are load-bearing rather than stylistic:
//
//  1. A step that needs to know about the pointer, the hover, or a gizmo lives
//     in run_input.cpp, and the steps that CONSUME what it produced
//     (run_brush_preview.cpp, scene_overlays.cpp) come after it. Order here is
//     therefore semantic, not cosmetic.
//  2. The two recording paths are siblings. A headless run never acquires a
//     swapchain image and an interactive run never reads back, so they return a
//     verdict instead of using continue/break directly.
#include "app/app.hpp"

#include "app/frame/frame.hpp"
#include "app/rhi/present_probe.hpp"
#include "app/sun_angles.hpp"
#include "app/ui/gizmo_math.hpp"
#include "app/ui/sun_time.hpp"
#include "app/ui/ui_primitives.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

// The shared 60-degree FOV and the env parser live in frame.hpp, not here: the
// UI slices need the FOV too, and a loop-local would force it to be passed
// everywhere, while a file-static parser would be invisible to run_hooks.cpp.
// The one elevation/azimuth -> direction conversion in the app. Every sun
// control (the --sun/manifest startup path, the Render panel sliders, the
// preset buttons and the P hotkey) funnels through here, so a degree/direction
// convention change cannot be applied to some controls and forgotten in others.
void App::setSunAngles(float elevDeg, float azimDeg)
{
    const float er = glm::radians(elevDeg), ar = glm::radians(azimDeg);
    m_sunDir = glm::vec4(
        glm::normalize(glm::vec3(cosf(er) * sinf(ar), sinf(er), cosf(er) * cosf(ar))), 0.0f);
}

// The coarse day/night switch. The sliders stay the fine control; this snaps
// between two measured points on them.
//
//  day 34/238  - the angles every reference shot is calibrated to, so snapping
//                back to day restores the exact frame the gates were measured
//                against rather than merely "a bright one".
//  night -30/96 - the settled night value: mean luma 32.9 vs day's 120.4,
//                dark pixels 0.01% -> 23.5%, sky RGB (12.5, 23.4, 37.0). The
//                moon colour it depends on is kMoonCol * 0.14; the earlier 0.62
//                read as dusk, so do not "brighten" it back.
//
// requestWorldReload() is required, not cosmetic: the direct sun and sky follow
// the push constant immediately, but each surfel's SHADOW is CPU-baked at
// surfelize time, so without the reload the shadows stay at the old sun.
void App::setSunPhase(bool night)
{
    // Angles live in ui/sun_angles.hpp so the night gate's test can pin the
    // SAME definition this snaps to instead of a second copy.
    if (night)
        setSunAngles(kSunNightElev, kSunNightAzim);
    else
        setSunAngles(kSunDayElev, kSunDayAzim);
    requestWorldReload(); // rebake the per-surfel sun shadows
    spdlog::info("sun phase -> {} (elev {:.0f} deg, rebaking surfels)",
                 night ? "night" : "day",
                 night ? kSunNightElev : kSunDayElev);
}

// The clock-time snap: HH:MM on the analytic arc (ui/sun_time.hpp) through
// setSunAngles, with exactly one reload like setSunPhase. Session-only, no
// world.json write.
void App::setSunTime(float hours)
{
    float e = 0.0f, a = 0.0f;
    sunAnglesForTime(hours, e, a);
    setSunAngles(e, a);
    requestWorldReload(); // rebake the per-surfel sun shadows
    char disp[8] = "";
    formatSunTime(hours, disp, sizeof(disp));
    spdlog::info("sun time -> {} (elev {:.1f} deg azim {:.1f} deg, rebaking surfels)",
                 disp, e, a);
}

void App::shutdownImGui()
{
    if (!ImGui::GetCurrentContext())
        return;
    vkDeviceWaitIdle(m_ctx.device());
    if (m_uiSampler) {
        vkDestroySampler(m_ctx.device(), m_uiSampler, nullptr);
        m_uiSampler = VK_NULL_HANDLE;
    }
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

int App::run(const Args& args)
{
    // Every slice below reads the arguments through m_args, so publish them
    // before any of them can run (the sun/anim/tonemap block used to have the
    // local `args`, and the init block assigned m_args several lines later).
    m_args = args;

    // Animation studio mode.
    m_studio.active = args.anim;
    m_studio.overWorld = args.animWorld;
    if (m_studio.active)
        m_panel = Panel::Animate;
    if (!args.animLayer.empty()) m_studio.layerFile = args.animLayer;
    else m_studio.layerFile = "micro/alpaca.vxw";
    if (m_studio.active) { // lamps beside the model, unless a file is named
        const std::string beside = m_studio.layerFile.substr(0, m_studio.layerFile.rfind('.')) + ".lights";
        m_studio.lampsFile = args.animLights.empty() ? vf::voxel::scenery::root() + "/" + beside
                                                     : args.animLights;
        loadStudioLamps(m_studio.lampsFile);
    }
    if (!args.animClip.empty()) m_studio.clipFile = args.animClip;
    if (args.animClipTime >= 0.f) {
        m_studio.time = args.animClipTime;
        // A pinned time freezes playback: a --shot of the studio must be
        // reproducible, and the frame loop must not advance the object under
        // it. Without the flag the studio plays LIVE (the old test was
        // `time >= 0`, which is true for every run, so the editor was frozen
        // at t=0 and looked like a still image).
        m_studio.pinned = true;
    }

    // --sun elevation/azimuth, in degrees, into a direction TOWARD the sun.
    {
        m_manifestPath = vf::voxel::scenery::root() + "/world.json";
        float e = args.sunElev, a = args.sunAzim;
        // The scene's own "sun" block wins unless --sun was given, so an
        // authored evening/night persists across runs instead of needing a
        // flag every time. An elevation below the horizon is a valid scene.
        float me = 0.f, ma = 0.f;
        if (!args.sunSet && vf::voxel::worldfile::loadSunManifest(m_manifestPath, me, ma)) {
            e = me;
            a = ma;
            spdlog::info("scene sun: elev {:.1f} deg azim {:.1f} deg (world.json)", e, a);
        }
        // the studio's lights file may place the sun (--sun still wins)
        if (m_studio.active && m_studio.lampsSun && !args.sunSet) {
            e = m_studio.sunElev;
            a = m_studio.sunAzim;
        }
        setSunAngles(e, a);
        // VF_TEST_SUN_PHASE="day"|"night" drives the SAME switch the Render
        // panel's preset buttons use, so a headless render can prove the
        // day/night path end to end instead of the assertion being untested.
        if (const char* phase = getenv("VF_TEST_SUN_PHASE")) {
            setSunPhase(!strcasecmp(phase, "night"));
        }
        // VF_TEST_SUN_TIME="HH:MM" drives the time field's mapping headlessly.
        // Order is manifest, PHASE, then TIME: TIME wins when both are set.
        if (const char* tod = getenv("VF_TEST_SUN_TIME")) {
            float h = 0.0f;
            if (parseSunTime(tod, h))
                setSunTime(h);
            else
                spdlog::warn("VF_TEST_SUN_TIME='{}' ignored (use HH:MM)", tod);
        }
    }
    m_animTime = args.animTime;
    m_tonemapLook = args.tonemap;
    if (const char* smooth = getenv("VF_SMOOTH_STRENGTH")) {
        m_smoothStrength = std::clamp(finiteEnv(smooth, m_smoothStrength), 0.0f, 1.0f);
    } else if (const char* strength = getenv("VF_EDIT_STRENGTH")) {
        m_smoothStrength = std::clamp(finiteEnv(strength, m_smoothStrength), 0.0f, 1.0f);
    }
    // Material used by an Add/Paint stamp. Lets a headless paint prove that
    // foliage grows where a foliage-bearing texture is painted.
    if (const char* e = getenv("VF_EDIT_MAT"))
        m_editMat = uint8_t(std::clamp(atoi(e), 0, 255));
    // VF_EDIT_FALLOFF_CURVE=constant|sphere|root|smooth|linear|sharp
    if (const char* curve = getenv("VF_EDIT_FALLOFF_CURVE")) {
        using C = vf::voxel::EditableWorld::FalloffCurve;
        for (int i = 0; i < int(C::Count); ++i) {
            const C c = C(i);
            if (!strcasecmp(curve, vf::voxel::EditableWorld::falloffCurveName(c)))
                m_editFalloffCurve = c;
        }
    }
    if (const char* pv = getenv("VF_SMOOTH_PRESERVE_VOLUME")) {
        m_smoothPreserveVolume = finiteEnv(pv, 0.0f) != 0.0f;
    }
    // The FUR COAT's initial look. The env sets the INITIAL state and the
    // sidebar's sliders own it from then on, so the two never fight: the env
    // is for a headless A/B, the GUI is for the person. VF_FUR=0 is the
    // escape hatch - no cards, the pass never dispatches, the frame is
    // byte-identical.
    // Units: LEN and WID are METRES (the same FurParams fields the sidebar
    // converts from mm), so VF_FUR_LEN=0.030 means 30 mm, not 0.03 mm.
    if (const char* e = getenv("VF_FUR"))
        m_furEnabled = finiteEnv(e, 1.0f) != 0.0f;
    if (const char* e = getenv("VF_FUR_PER_CELL"))
        m_furPerCell = std::clamp(int(finiteEnv(e, float(m_furPerCell))), 1, 24);
    if (const char* e = getenv("VF_FUR_LEN"))
        m_furLength = std::clamp(finiteEnv(e, m_furLength), 0.002f, 0.2f);
    if (const char* e = getenv("VF_FUR_WID"))
        m_furWidth = std::clamp(finiteEnv(e, m_furWidth), 0.0005f, 0.05f);
    if (const char* e = getenv("VF_FUR_CURL"))
        m_furCurl = std::clamp(finiteEnv(e, m_furCurl), 0.0f, 1.5f);
    if (const char* e = getenv("VF_FUR_CYCLES"))
        m_furCycles = std::clamp(finiteEnv(e, m_furCycles), 0.0f, 6.0f);
    if (const char* e = getenv("VF_FUR_TILT"))
        m_furTilt = std::clamp(finiteEnv(e, m_furTilt), 0.0f, 89.0f);
    if (const char* e = getenv("VF_FUR_SSS"))
        m_furSss = std::clamp(finiteEnv(e, m_furSss), 0.0f, 4.0f);
    if (const char* e = getenv("VF_FOLIAGE_OPACITY"))
        m_foliageOpacity = std::clamp(finiteEnv(e, m_foliageOpacity), 0.0f, 1.0f);
    if (args.probeSet)
        return runProbe() ? 1 : 0;

    if (!std::filesystem::exists(vf::voxel::scenery::root() + "/world.json")) {
        spdlog::critical("{} missing - run 'ninja -C build world' to bake assets first",
                         vf::voxel::scenery::root() + "/world.json");
        return 1;
    }
    if (!initGame())
        return 1;
    if (!initWindow(args)) {
        spdlog::critical("window init failed");
        return 1;
    }
    // persistent AI edits: survives restarts, hot-reload via layered world poll
    m_editable.load();
    m_editable.ensureManifest();
    if (!initVulkan()) {
        spdlog::critical("vulkan init failed");
        endLoadingScreen();
        shutdownImGui();
        destroy();
        return 1;
    }

    // Headless hooks first: a --shot must already contain their result.
    if (const int rc = runStartupTestHooks())
        return rc;

    if (!ImGui::GetCurrentContext()) // the loading screen may have made it
        initImGui();
    // The per-frame state has to exist before the env overrides run, because
    // VF_HUD_SHOT fills a field of it.
    FrameInputs fx;
    // The authored "ui" block lands FIRST, before camera setup and env
    // overrides, so an explicit --cam / VF_RENDER_FLAGS for THIS run still
    // wins over persisted intent (same precedence the sun block follows).
    applyUiSettingsFromManifest(false);
    setupCameraAndShots();
    studioRefStartup(); // --anim-ref*: picture, camera preset, compare mode
    // Seed the previous-frame camera before the first frame renders: the
    // unseeded value is a camera at the world origin, which makes the first
    // frame's reprojection (and, with TAA off, every motion-blur frame) read
    // as full-frame motion on a still scene.
    advancePrevCam();
    applyStartupEnvOverrides(fx);
    // Seed the seen-snapshots from the ACTUAL post-env state: a live apply
    // then only follows a real file change, never re-wins over an env flag.
    resetUiSettingsState();
    if (m_game.active)
        gameInitSettings(); // the player's choices win over the scenery's

    auto last = std::chrono::steady_clock::now();
    while (!m_window.shouldClose()) {
        m_window.pollEvents();


        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        dt = std::clamp(dt, 1e-5f, 0.1f);
        m_lastFrameMs = dt * 1000.0f;
        m_avgMs += (m_lastFrameMs - m_avgMs) * 0.05;
        // VF_TRACE_SLOW: name the stalls that trip the game's auto-resolution
        // downstep (>19 ms) so a slow first seconds is a number, not a mystery.
        static const bool traceSlow = std::getenv("VF_TRACE_SLOW") != nullptr;
        if (traceSlow && m_lastFrameMs > 25.0f)
            spdlog::info("slow frame {}: {:.1f} ms (avg {:.2f})", m_frameIdx,
                         m_lastFrameMs, m_avgMs);
        m_minMs = std::min(m_minMs, m_lastFrameMs);
        m_maxMs = std::max(m_maxMs, m_lastFrameMs);
        // The animation clock only advances interactively - a headless shot
        // must stay deterministic (misc.y feeds wind/grass shading).
        fx.headlessRun = args.selftest || args.smokeFrames > 0 ||
                         !args.shot.empty() || !args.shots.empty();
        if (!fx.headlessRun)
            m_animTime += dt;

        if (m_game.active)
            gameWatchPicture(
                std::chrono::duration<double>(now.time_since_epoch()).count());
        if (m_window.resized()) {
            m_window.clearResized();
            handleResize();
        }
        applyResolutionScale(); // a new choice in Options; usually a no-op
        if (m_grassCardsOn != ((m_renderFlags & (1 << 13)) != 0))
            rebuildGrassCards(); // the grass switch changed
        runPreInputTestHooks();
        pollWorldAndTextures(dt);
        studioRefTick(); // pending reference picture load / PNG save (safe point)
        // The micro objects' autonomous behaviours (a walking animal). The
        // transform is pushed to the micro pass, so it costs one matrix and
        // a vector per object per frame.
        // The BEHAVIOUR owns the clip clock (it advances with the frame or
        // with the distance the collision response accepted). The studio only
        // PINS it - --anim-time, for a reproducible shot - and otherwise reads
        // it back for the timeline.
        if (m_studio.active && m_studio.pinned) {
            for (auto& b : m_microBehaviours) {
                if (b.clip && b.clipActive) {
                    b.clipTime = m_studio.time;
                    b.clipPlaying = false;
                }
            }
        }
        // (a scripted playthrough steps them as it steps the player, so a door
        // is where the script expects it at any frame rate)
        // VF_FIXED_STEP: the same for a recording (--shotlist renders 4 frames a
        // view, so its pictures are 1/15 s apart however long they take)
        static const bool fixedStep = std::getenv("VF_FIXED_STEP") != nullptr;
        const float microDt = (m_game.active && m_game.scripted) || fixedStep ? 1.0f / 60.0f : dt;
        if (m_studio.active) {
            const float stepped = studioStep(microDt);
            updateMicroBehaviours(stepped);
            studioRecordFootfalls(stepped);
        } else {
            updateMicroBehaviours(microDt);
        }
        // The studio's clock belongs to its TARGET (the layer named by
        // --anim-layer), not to index 0 - which is the vase.
        if (m_studio.active && !m_studio.pinned) {
            if (auto* tb = studioBehaviour(); tb && tb->clip)
                m_studio.time = tb->clipTime;
        }

        // Studio mode: keep the object centered in the view. Track the
        // object's movement and apply the delta to the camera, so the user
        // can still orbit freely while the animation stays in frame.
        // The object is the studio's TARGET, not micro world 0.
        // (Not while the reference view holds the camera on the reference
        // camera: studioApplyRefCamera below sets it every frame.)
        if (m_studio.active && m_shots.empty() &&
            !(m_studio.ref.view && m_studioRefHasCam)) {
            auto* oc = studioOccluder();
            auto* tb = studioBehaviour();
            if (oc) {
                glm::vec3 center = 0.5f * (oc->aabbMin + oc->aabbMax);
                if (tb)
                    center += tb->renderOffset();
                if (!m_studio.camOffsetSet) {
                    m_studio.camOffset = m_camera.pos - center;
                    m_studio.lastCenter = center;
                    m_studio.camOffsetSet = true;
                } else {
                    glm::vec3 delta = center - m_studio.lastCenter;
                    m_camera.pos += delta;
                    m_studio.lastCenter = center;
                }
            }
        }

        if (m_game.active) {
            // game mode owns input: no editor camera, brush or hotkeys
            fx.textCaptures = false;
            updateGame(dt);
            if (m_game.quit)
                break;
        } else {
            // VF_TEST_ROTATE_LIVE is a synthetic, PERSISTENT preview state.
            // It is hoisted here because two consumers need it - processInput
            // (which must not treat a synthetic pose as a live drag) and the
            // post-input hook that seeds it.
            const char* testRotateLive = getenv("VF_TEST_ROTATE_LIVE");
            const bool rotateLiveTest = testRotateLive && *testRotateLive;
            // One flag, three consumers: updateCamera READS it (and freezes
            // the view), processInput and handleHotkeys are gated by it. It
            // travels in fx so the slices cannot disagree mid-frame.
            fx.textCaptures = updateCamera(dt);
            processInput(fx.textCaptures, rotateLiveTest);
            runPostInputTestHooks(testRotateLive);
            updateBrushPreview();
            handleHotkeys(fx.textCaptures, fx.headlessRun);
        }

        // F12 in game and editor alike. VF_TEST_SCREENSHOT=n takes one at
        // frame n of an automated run.
        const bool f12 = !fx.headlessRun &&
                         glfwGetKey(m_window.handle(), GLFW_KEY_F12) == GLFW_PRESS;
        if (f12 && !m_screenshotKey)
            m_screenshotPending = true;
        m_screenshotKey = f12;
        if (const char* at = getenv("VF_TEST_SCREENSHOT");
            at && m_frameIdx == uint64_t(atoi(at)))
            m_screenshotPending = true;

        // VF_TEST_CAM_SPIN=<deg per frame>: turn the headless camera a fixed
        // amount each frame. A multi-frame-in-flight A/B needs a MOVING view -
        // a static shot has identical depth every frame and hides cross-frame
        // resource sharing by construction (the case the old serialization
        // protected is exactly the turn). Deterministic: no dt involved.
        if (fx.headlessRun) {
            static const float spinDeg = [] {
                const char* s = getenv("VF_TEST_CAM_SPIN");
                return s ? float(atof(s)) : 0.f;
            }();
            if (spinDeg != 0.f)
                m_camera.yaw += glm::radians(spinDeg);
        }
        // The studio's reference view: lock the camera to the fitted
        // reference camera (lens + roll) on the target's current transform,
        // and push the projection/mix into the mesh pass.
        if (m_studio.active) {
            if (m_studio.ref.view && m_studioRefHasCam)
                studioApplyRefCamera();
            studioRefPush();
        }
        FrameSync& fr = waitFrameSlot();
        // VF_HUD_SHOT needs the interactive path (it draws the UI); in an
        // automated run that path renders into the unmapped window.
        // VF_TEST_WINDOW_PATH sends every frame of an automated run that way,
        // to time (with VF_TRACE) what a player's frames cost.
        static const bool windowPath = getenv("VF_TEST_WINDOW_PATH") != nullptr;
        const int rc = fx.headlessRun && !fx.hudShotFrame && !m_screenshotPending &&
                               !windowPath
                           ? recordHeadlessFrame(fr)
                           : recordInteractiveFrame(fr, fx);
        if (rc == kFrameDone)
            continue;
        if (rc == kFrameExit)
            break;
        // An exit status from inside the loop skips the shutdown epilogue
        // below, which is the original behaviour: a failed submit or a written
        // HUD shot returned straight out of run().
        return rc;
    }

    vkDeviceWaitIdle(m_ctx.device());
    shutdownGame();
    shutdownImGui();
    destroy();
    return m_game.exitStatus;
}

} // namespace app
} // namespace vf
