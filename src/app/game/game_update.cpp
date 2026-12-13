// Game mode: start-up, the per-frame update that replaces the editor's camera
// and input slices, interaction and the effects on the world. Every rule comes
// from src/game/; every scenery fact comes from <scenery>/game.json.
#include "app/app.hpp"
#include "app/game/player_work.hpp"

#include "app/sun_angles.hpp"
#include "app/ui/sun_time.hpp"
#include "app/world/store_overlay.hpp"
#include "game/gamepad.hpp"
#include "game/dig.hpp"
#include "game/well.hpp"
#include "voxel/micro_field.hpp"
#include "voxel/picking.hpp"
#include "voxel/worldfile.hpp"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

#include "app/game/game_helpers.hpp"

namespace vf {
namespace app {


using namespace game_detail;

void App::sophiaHoldTool()
{
    const SophiaMind& m = m_game.mind;
    if (m_sophiaMicro < 0 || m_sophiaMicro >= int(m_microBehaviours.size()))
        return;
    const vf::voxel::MicroBehaviour& b = m_microBehaviours[size_t(m_sophiaMicro)];
    // her right forearm: the one on the -x side of a body facing +z
    int arm = -1;
    for (size_t k = 0; k < b.rig.bones.size(); ++k)
        if (b.rig.bones[k].name.rfind("forearm", 0) == 0 && b.rig.bones[k].a.x < b.rig.center.x)
            arm = int(k);
    int slot = 0;
    for (const vf::game::SophActionDef& a : m_game.data.sophiaActions)
        for (const bool back : { false, true }) {
            const std::string& file = back ? a.carry : a.tool;
            if (file.empty())
                continue;
            const float z = kHeldParking.z + sophiaSlotZ(slot++);
            for (size_t i = 0; i < m_microOccluders.size(); ++i) {
                const vf::voxel::MicroOccluder& o = m_microOccluders[i];
                const glm::vec3 base(0.5f * (o.aabbMin.x + o.aabbMax.x), o.aabbMin.y,
                                     0.5f * (o.aabbMin.z + o.aabbMax.z));
                if (o.layerFile != file || base.x > -40.f ||
                    std::abs(base.z - z) > 0.5f * kSophiaSlot)
                    continue;
                // what she brings is gone from her hand once it is handed over
                const bool show = m.order == a.id &&
                                  (m.phase == SophiaMind::Phase::Returning) == back &&
                                  (!back || !m_game.sophiaPendingLine.empty()) &&
                                  arm >= 0 && b.boneRot.size() == b.rig.bones.size();
                if (!show) {
                    m_microSvoPass.setWorldAnimation(i, glm::vec3(0.f), glm::mat3(1.f), base,
                                                     false);
                    continue;
                }
                const glm::mat3 swing = b.renderRot() * b.boneRot[size_t(arm)];
                const glm::vec3 hand =
                    b.toWorld(b.boneRot[size_t(arm)] * b.rig.bones[size_t(arm)].b +
                              b.boneXform[size_t(arm)]);
                glm::mat3 R = b.renderRot(); // carried: upright, turned with her
                glm::vec3 grip(0.f, 0.06f, 0.f);
                if (!back && a.clip == "chop") {
                    const glm::vec3 haft = swing * glm::normalize(glm::vec3(0.f, 0.25f, 1.f));
                    const glm::vec3 side = swing * glm::vec3(1.f, 0.f, 0.f);
                    R = glm::mat3(side, haft, glm::normalize(glm::cross(side, haft)));
                    grip = glm::vec3(0.f, 0.12f, 0.f);
                }
                m_microSvoPass.setWorldAnimation(i, hand - base - R * grip, R, base, true);
            }
        }
}


void App::gameUpdateHeld(float dt)
{
    GameRuntime& g = m_game;
    g.swing += dt;
    if (g.heldWorld.empty()) {
        for (const vf::game::ItemDef& item : g.data.items) {
            if (item.held.empty())
                continue;
            for (size_t i = 0; i < m_microOccluders.size(); ++i)
                if (m_microOccluders[i].layerFile == item.held &&
                    m_microOccluders[i].aabbMin.x < -40.f &&
                    m_microOccluders[i].aabbMin.z < kHeldParking.z + 0.5f * kSophiaToolRow)
                    g.heldWorld[item.id] = i;
        }
        if (g.heldWorld.empty())
            return;
    }
    const bool visible = g.worldReady && !g.reloadPending &&
                         (g.screen == GameScreen::Playing || g.screen == GameScreen::Inventory);
    const glm::vec3 fwd = m_camera.forward(), right = m_camera.right();
    const glm::vec3 up = glm::normalize(glm::cross(right, fwd)); // the view's own up
    const auto ease = [](float x) { return x * x * (3.f - 2.f * x); };
    for (const auto& [id, index] : g.heldWorld) {
        const vf::game::ItemDef* item = g.data.item(id);
        const vf::voxel::MicroOccluder& o = m_microOccluders[index];
        const glm::vec3 base(0.5f * (o.aabbMin.x + o.aabbMax.x), o.aabbMin.y,
                             0.5f * (o.aabbMin.z + o.aabbMax.z));
        const bool inHand = item && !item->tool.empty() && id == g.state.equipped &&
                            g.state.heldTool(g.data) == item->tool;
        const bool torch = item && item->tool.empty() && g.state.torchOn &&
                           std::find(item->grants.begin(), item->grants.end(), "torch") !=
                               item->grants.end();
        if (inHand && !torch)
            continue;
        if (!visible || (!inHand && !torch)) {
            m_microSvoPass.setWorldAnimation(index, glm::vec3(0.f), glm::mat3(1.f), base,
                                             false);
            continue;
        }
        if (!torch) { // a tool is held by the body's hand (player_work.cpp)
            continue;
        }
        const float angle = 0.30f + 0.04f * std::sin(g.time * 7.f);
        const float c = std::cos(angle), sn = std::sin(angle);
        // axes in the camera frame: x right, y up (the haft), z ahead
        const glm::mat3 R(right, up * c + fwd * sn, fwd * c - up * sn);
        const glm::vec3 hand = m_camera.pos + right * -0.32f + up * -0.42f + fwd * 0.50f;
        m_microSvoPass.setWorldAnimation(index, hand - base, R, base, true);
    }
}


void App::gameToggleTorch()
{
    GameRuntime& g = m_game;
    if (!g.state.can("torch"))
        return;
    g.state.torchOn = !g.state.torchOn;
    g.audio.play("click");
    if (g.state.torchOn)
        gameSay("torch_on", 120.f);
    spdlog::info("game: torch {}", g.state.torchOn ? "on" : "off");
}

// The breath: it drains with the head below the surface and comes back above it. Out of air
// he strikes for the surface (a panic stroke, see Player::step), gasps, and is fine; there is
// no drowning, only the scare. What he says about the water is a few firsts, said once.

void App::gameAdvanceBreath(float dt)
{
    GameRuntime& g = m_game;
    const vf::game::DiveDef& d = g.data.dive;
    if (!d.enabled)
        return;
    const auto first = [&](const char* event) {
        const std::string flag = std::string("said:") + event;
        if (g.state.has(flag))
            return;
        g.state.flags.insert(flag);
        gameSay(event, 0.f);
    };
    const float eye = g.player.pos.y + g.data.player.eye;
    const bool under = g.player.inWater && eye < g.data.player.waterLevel - 0.08f;
    if (g.player.inWater && g.player.pos.y < g.data.player.waterLevel - 1.0f)
        first("swim_first");
    if (under) {
        first("dive_first");
        g.underTime += dt;
        g.air = std::max(0.f, g.air - dt / d.airSeconds);
        if (g.air < 0.3f)
            gameSay("breath_low", 14.f);
        if (g.air <= 0.f)
            g.panic = true;
    } else {
        if (g.underTime > 5.f)
            gameSay(g.panic ? "gasp" : "surface", 20.f);
        g.underTime = 0.f;
        g.panic = false;
        g.air = std::min(1.f, g.air + dt / d.recoverSeconds);
    }
}

// A mission that has just opened or been finished says so, once (the flags
// keep it in the save).

void App::gameCheckMissions()
{
    GameRuntime& g = m_game;
    for (const vf::game::MissionDef& m : g.data.missions) {
        const std::string seen = "mission:" + m.id + ":open", done = "mission:" + m.id + ":done";
        if (g.state.missionOpen(g.data, m) && !g.state.has(seen)) {
            g.state.flags.insert(seen);
            gameSay("mission_open_" + m.id, 30.f);
            if (m.id != "main") {
                gameMessage("New mission: " + m.title + "  (J)");
                g.audio.play("pickup");
            }
        }
        if (g.state.has(seen) && g.state.missionDone(g.data, m) && !g.state.has(done)) {
            g.state.flags.insert(done);
            gameSay("mission_done_" + m.id, 30.f);
            gameMessage("Mission complete: " + m.title);
        }
    }
}


bool App::gameEquip(const std::string& itemId, bool toggle)
{
    GameRuntime& g = m_game;
    if (toggle && g.state.equipped == itemId && g.state.heldTool(g.data) != "") {
        g.state.unequip();
        g.audio.play("click");
        gameMessage("Your hands are free.");
        gameSave();
        return true;
    }
    if (!g.state.equip(g.data, itemId))
        return false;
    g.audio.play("click");
    if (const vf::game::ItemDef* item = g.data.item(itemId))
        gameMessage(item->toolName + " in your hand.");
    gameSave();
    return true;
}


GameKeys App::gamePollKeys()
{
    GameKeys k;
    if (m_game.headless)
        return k;
    const auto down = [&](int key) { return m_window.keyPressed(key); };
    k.move.y = float(down(GLFW_KEY_W) || down(GLFW_KEY_UP)) -
               float(down(GLFW_KEY_S) || down(GLFW_KEY_DOWN));
    k.move.x = float(down(GLFW_KEY_D) || down(GLFW_KEY_RIGHT)) -
               float(down(GLFW_KEY_A) || down(GLFW_KEY_LEFT));
    k.run = down(GLFW_KEY_LEFT_SHIFT) || down(GLFW_KEY_RIGHT_SHIFT);
    k.jump = down(GLFW_KEY_SPACE);
    k.dive = down(GLFW_KEY_C) || down(GLFW_KEY_LEFT_CONTROL);
    k.use = down(GLFW_KEY_E) || down(GLFW_KEY_ENTER);
    k.torch = down(GLFW_KEY_L);
    k.drink = down(GLFW_KEY_Q);
    k.meal = down(GLFW_KEY_F);
    k.pause = down(GLFW_KEY_ESCAPE);
    k.fullscreen = down(GLFW_KEY_F11);
    k.bag = down(GLFW_KEY_I) || down(GLFW_KEY_TAB);
    k.book = down(GLFW_KEY_J);
    for (int n = 0; n < 9; ++n)
        if (down(GLFW_KEY_1 + n))
            k.slot = n + 1;
    // the wheel changes the tool in the hand, like the number keys
    if (m_window.mouseCaptured()) {
        const float wheel = ImGui::GetIO().MouseWheel;
        k.wheel = wheel > 0.f ? 1 : wheel < 0.f ? -1 : 0;
    }
    // the button only digs while it belongs to the game, not to a menu
    k.dig = m_window.mouseCaptured() && m_window.mouseDown(GLFW_MOUSE_BUTTON_LEFT);
    gameAddPad(k);
    return k;
}

// The first gamepad plugged in adds to what the keys ask for (game/gamepad.hpp).

bool App::gameAddPad(GameKeys& k)
{
#ifdef VF_MOBILE
    (void)k; // the phone has no GLFW, and its own touch controls
    return false;
#else
    for (int jid = GLFW_JOYSTICK_1; jid <= GLFW_JOYSTICK_LAST; ++jid) {
        GLFWgamepadstate s;
        if (!glfwJoystickIsGamepad(jid) || !glfwGetGamepadState(jid, &s))
            continue;
        vf::game::PadState p;
        p.leftX = s.axes[GLFW_GAMEPAD_AXIS_LEFT_X];
        p.leftY = s.axes[GLFW_GAMEPAD_AXIS_LEFT_Y];
        p.rightX = s.axes[GLFW_GAMEPAD_AXIS_RIGHT_X];
        p.rightY = s.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y];
        p.leftTrigger = s.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER];
        p.rightTrigger = s.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER];
        const auto held = [&s](int button) { return s.buttons[button] == GLFW_PRESS; };
        p.a = held(GLFW_GAMEPAD_BUTTON_A);
        p.b = held(GLFW_GAMEPAD_BUTTON_B);
        p.x = held(GLFW_GAMEPAD_BUTTON_X);
        p.y = held(GLFW_GAMEPAD_BUTTON_Y);
        p.leftBumper = held(GLFW_GAMEPAD_BUTTON_LEFT_BUMPER);
        p.rightBumper = held(GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER);
        p.back = held(GLFW_GAMEPAD_BUTTON_BACK);
        p.start = held(GLFW_GAMEPAD_BUTTON_START);
        p.leftThumb = held(GLFW_GAMEPAD_BUTTON_LEFT_THUMB);
        p.up = held(GLFW_GAMEPAD_BUTTON_DPAD_UP);
        p.down = held(GLFW_GAMEPAD_BUTTON_DPAD_DOWN);
        p.left = held(GLFW_GAMEPAD_BUTTON_DPAD_LEFT);
        const vf::game::PadInput in = vf::game::readPad(p, m_game.screen != GameScreen::Playing);
        k.move = glm::clamp(k.move + in.move, glm::vec2(-1.f), glm::vec2(1.f));
        k.look = in.look;
        k.run = k.run || in.run;
        k.jump = k.jump || in.jump;
        k.dive = k.dive || in.dive;
        k.use = k.use || in.use;
        k.dig = k.dig || (in.dig && m_game.screen == GameScreen::Playing);
        k.torch = k.torch || in.torch;
        k.drink = k.drink || in.drink;
        k.meal = k.meal || in.meal;
        k.pause = k.pause || in.pause;
        k.bag = k.bag || in.bag;
        k.book = k.book || in.book;
        if (in.wheel != m_game.prevPadWheel)
            k.wheel = in.wheel != 0 ? in.wheel : k.wheel;
        m_game.prevPadWheel = in.wheel;
        return true;
    }
    m_game.prevPadWheel = 0;
    return false;
#endif
}


void App::gameFootsteps(bool moving, bool run, float walkedBefore, float dt)
{
    GameRuntime& g = m_game;
    const vf::game::Player& pl = g.player;
    if (pl.jumped)
        g.audio.play("jump");
    if (pl.landed)
        g.audio.play("land");
    if (pl.inWater != g.wasInWater) {
        g.audio.play("step_water");
        g.wasInWater = pl.inWater;
    }
    if (pl.inWater) {
        g.stepAccum += moving ? dt * 1.4f : 0.0f; // strokes by time
    } else {
        g.stepAccum += pl.walked - walkedBefore;
    }
    if (g.stepAccum < (run ? 1.9f : 1.45f) || (!pl.onGround && !pl.inWater))
        return;
    g.stepAccum = 0.0f;
    if (pl.inWater) {
        g.audio.play("step_water");
        return;
    }
    std::string family = "wood"; // standing on a small object
    const vf::game::CellQuery query = gameCellQuery();
    for (float depth = 0.05f; depth <= 0.25f; depth += 0.1f) {
        const glm::ivec3 c = vf::game::cellOf(pl.pos - glm::vec3(0.f, depth, 0.f));
        const vf::game::DigCell cell = query(c.x, c.y, c.z);
        if (!cell.solid)
            continue;
        const vf::game::SurfaceDef* s = g.data.surface(cell.mat);
        family = s ? s->sound : "stone";
        break;
    }
    g.audio.play("step_" + family);
}

// The carried torch is one more light at the head of the base set.

void App::gameUpdateTorch()
{
    GameRuntime& g = m_game;
    const bool want = g.state.torchOn && g.state.can("torch") && g.worldReady;
    if (!want && !g.torchApplied && g.lightSerial == m_baseLightsSerial)
        return;
    vf::voxel::LightUBO ubo = m_baseLights;
    if (want) {
        const int count = std::min(ubo.count + 1, int(vf::voxel::kMaxLights));
        for (int i = count - 1; i > 0; --i) {
            ubo.posRadius[i] = ubo.posRadius[i - 1];
            ubo.colorIntensity[i] = ubo.colorIntensity[i - 1];
        }
        const glm::vec3 p = m_camera.pos + m_camera.forward() * 0.35f +
                            m_camera.right() * 0.25f - glm::vec3(0.f, 0.15f, 0.f);
        const float flicker =
            1.0f + 0.05f * std::sin(g.time * 11.0f) + 0.03f * std::sin(g.time * 27.0f);
        ubo.posRadius[0] = glm::vec4(p, 8.0f);
        ubo.colorIntensity[0] = glm::vec4(1.0f, 0.72f, 0.45f, 1.4f * flicker);
        ubo.count = count;
        vf::voxel::lampShadows().bakeCarried(lampBlocker(), ubo.posRadius[0]);
    }
    m_svoPass.setLights(ubo);
    m_splatPass.setLights(ubo);
    m_microSvoPass.setLights(ubo);
    m_furPass.setLights(ubo);
    g.torchApplied = want;
    g.lightSerial = m_baseLightsSerial;
}


void App::gameInitSettings()
{
    GameRuntime& g = m_game;
    // start from what the engine does now (scenery "ui" block, env overrides)
    vf::game::Settings& s = g.settings;
    for (const char* name : { "shadows", "ao", "ssao", "reflections", "detail", "grass",
                              "grassShadows" }) {
        vf::game::Settings only;
        bool* flag = only.option(name);
        *flag = true;
        const int withIt = only.renderFlags(0);
        *flag = false;
        const int bit = withIt & ~only.renderFlags(0);
        *s.option(name) = (m_renderFlags & bit) != 0;
    }
    s.motionBlur = m_motionBlurEnabled;
    s.depthOfField = m_dofEnabled;
    s.animalFur = m_furEnabled;
    s.exposure = m_exposure;
    s.renderer = m_renderMode == RenderMode::Svo   ? vf::game::Renderer::Voxels
                 : m_renderMode == RenderMode::Dgs ? vf::game::Renderer::Gaussians
                 : m_renderMode == RenderMode::Hybrid
                     ? vf::game::Renderer::Hybrid
                     : vf::game::Renderer::Surfels;
    s.splatSize = m_splatPass.radiusScale();
    s.furDensity = m_furPerCell;
    s.furLength = m_furLength;
    s.furOpacity = m_furOpacity;
    vf::game::loadSettings(g.settingsFile, s);
    gameApplySettings();
    // run.cpp applies saved player settings after the first coat was grown,
    // so re-grow once here with the persisted density/length/alpha.
    rebuildFurCards();
}


void App::gameApplySettings()
{
    GameRuntime& g = m_game;
    const vf::game::Settings& s = g.settings;
    m_renderFlags = s.renderFlags(m_renderFlags);
    m_motionBlurEnabled = s.motionBlur;
    m_dofEnabled = s.depthOfField;
    m_exposure = s.exposure;
    m_resolutionScale = s.resolutionScale; // applied between frames
    gameApplyClock(); // the sun shows a picked time at once, also in the menu
    m_splatPass.setRadiusScale(s.splatSize);
    m_splatPass.setOpacity(1.0f);
    m_furPass.setCoats(s.animalFur);
    m_furEnabled = s.animalFur;
    m_furPerCell = s.furDensity;
    m_furLength = s.furLength;
    m_furOpacity = s.furOpacity;
    RenderMode mode = s.renderer == vf::game::Renderer::Voxels      ? RenderMode::Svo
                      : s.renderer == vf::game::Renderer::Gaussians ? RenderMode::Dgs
                      : s.renderer == vf::game::Renderer::Hybrid    ? RenderMode::Hybrid
                                                                    : RenderMode::Splats;
    // 3DGS creates its render targets on first use (as the editor's F key does)
    if (softRimMode(mode) && !ensureOitTargets()) {
        spdlog::error("game: 3DGS is not available - using surfels");
        mode = RenderMode::Splats;
        g.settings.renderer = vf::game::Renderer::Surfels;
    }
    if (mode != m_renderMode) {
        setRenderMode(mode);
        // the re-bake reloads the world: keep the progress, then wait for it
        if (m_pendingWorldReload && g.worldReady) {
            gameSave();
            g.reloadPending = true;
        }
    }
    // never for a run that nobody is looking at, or one with its own size
    if (!g.headless && !g.scripted && !m_args.windowed)
        m_window.setFullscreen(s.fullscreen && !g.fullscreenRefused);
}

// Called every turn of the frame loop: a fullscreen that is drawn to but shows
// nothing (see game/present_watch.hpp) is given up for a window, so the player
// always sees the game.

void App::gameWatchPicture(double now)
{
    GameRuntime& g = m_game;
    const bool watching = !g.headless && !g.scripted && m_window.fullscreen() &&
                          !glfwGetWindowAttrib(m_window.handle(), GLFW_ICONIFIED);
    if (!g.presentWatch.stuck(m_frameIdx, now, watching))
        return;
    spdlog::warn("game: fullscreen shows no picture - switching to a window");
    g.fullscreenRefused = true;
    m_window.setFullscreen(false);
    gameMessage("Fullscreen showed no picture, so the game is in a window. "
                "F11 tries again.");
}

// Thirst and hunger run only while the player is playing: not in menus, notes
// or panels. When a meter is empty the game ends and its save is set aside, so
// that "Continue" cannot bring back a starving player.

void App::gameAdvanceNeeds(float dt)
{
    GameRuntime& g = m_game;
    std::vector<vf::game::Effect> warnings;
    const size_t growing = g.state.regrow.size();
    g.state.advanceNeeds(g.data.needs, dt, warnings);
    if (g.state.regrow.size() < growing) // something hangs in its place again
        gameSyncProps();
    for (const vf::game::Effect& e : warnings)
        if (e.kind == vf::game::Effect::Kind::Voice)
            gameSpeak(e.arg);
        else
            gameMessage(e.arg);
    if (g.state.advanceFire(dt)) {
        gameSetFire(false);
        gameMessage("The fire has burnt down to embers.");
    }
    if (!g.state.dead())
        return;
    g.screen = GameScreen::GameOver;
    m_overlayWriter.flush(); // nothing of this game may land after the move
    if (!vf::game::retireSave(g.saveDir, "died"))
        spdlog::warn("game: the save of the ended game could not be set aside");
    g.started = false;
    spdlog::info("game: over ({})", g.state.thirst <= 0.f ? "thirst" : "hunger");
}


bool App::gameMenu(const std::string& action)
{
    GameRuntime& g = m_game;
    const GameScreen at = g.screen;
    const auto changed = [&]() {
        gameApplySettings();
        vf::game::saveSettings(g.settingsFile, g.settings);
    };
    if (action == "quit") {
        g.quit = true;
    } else if (action == "rest" && at == GameScreen::Rest) {
        g.state.restUntilDusk(g.data.clock);
        gameApplyClock();
        g.screen = GameScreen::Playing;
        gameMessage("You rest until the sun is low.");
        gameSave();
    } else if (action == "close" && (at == GameScreen::Rest || at == GameScreen::Inventory ||
                                     at == GameScreen::Missions)) {
        g.screen = GameScreen::Playing;
    } else if (action == "missions" &&
               (at == GameScreen::Playing || at == GameScreen::Inventory)) {
        g.screen = GameScreen::Missions;
    } else if (action.rfind("track ", 0) == 0 && at == GameScreen::Missions) {
        const vf::game::MissionDef* m = g.data.mission(action.substr(6));
        if (!m || !g.state.missionOpen(g.data, *m))
            return false;
        g.state.tracked = m->id;
        gameSave();
    } else if (action == "inventory" && at == GameScreen::Playing) {
        g.screen = GameScreen::Inventory;
    } else if (action.rfind("equip ", 0) == 0 &&
               (at == GameScreen::Inventory || at == GameScreen::Playing)) {
        if (!gameEquip(action.substr(6), true))
            return false;
    } else if (action == "drink" && at == GameScreen::Inventory) {
        gameDrink();
    } else if (action == "eat" && at == GameScreen::Inventory) {
        gameEat();
    } else if (action == "torch" && at == GameScreen::Inventory) {
        gameToggleTorch();
    } else if (action == "retry" && at == GameScreen::GameOver) {
        gameNewGame(); // day one, on the beach
    } else if (action == "continue" && at == GameScreen::Title) {
        g.screen = g.started ? GameScreen::Playing : GameScreen::Intro;
    } else if (action == "close" && at == GameScreen::Note) {
        g.screen = GameScreen::Playing;
    } else if (action == "begin" && at == GameScreen::Intro) {
        g.screen = GameScreen::Playing;
        g.started = true;
    } else if (action == "resume" &&
               (at == GameScreen::Paused || at == GameScreen::Win)) {
        g.screen = GameScreen::Playing;
    } else if (action == "title" &&
               (at == GameScreen::Paused || at == GameScreen::Win)) {
        gameSave();
        g.started = true;
        g.screen = GameScreen::Title;
    } else if (action == "slots" && at == GameScreen::Title) {
        gameListSlots();
        g.screen = GameScreen::Slots;
    } else if (action == "back" && at == GameScreen::Slots) {
        g.screen = GameScreen::Title;
    } else if (action.rfind("slot ", 0) == 0 && at == GameScreen::Slots) {
        const int n = std::atoi(action.c_str() + 5);
        if (n < 1 || n > vf::game::kSaveSlots)
            return false;
        gameSwitchSlot(n);
    } else if (action == "options" &&
               (at == GameScreen::Title || at == GameScreen::Paused)) {
        g.optionsBack = at;
        g.screen = GameScreen::Options;
    } else if (action == "newgame" && (at == GameScreen::Title || at == GameScreen::Paused ||
                                       at == GameScreen::Win)) {
        if (at == GameScreen::Title && !g.started) {
            g.screen = GameScreen::Intro; // nothing to lose
        } else {
            g.confirmBack = at == GameScreen::Title ? GameScreen::Title : GameScreen::Paused;
            g.screen = GameScreen::ConfirmNew;
        }
    } else if (action == "yes" && at == GameScreen::ConfirmNew) {
        gameNewGame();
    } else if (action == "no" && at == GameScreen::ConfirmNew) {
        g.screen = g.confirmBack;
    } else if (action == "back" && at == GameScreen::Options) {
        g.screen = g.optionsBack;
    } else if (action.rfind("preset ", 0) == 0 && at == GameScreen::Options) {
        const std::string which = action.substr(7);
        if (which != "low" && which != "medium" && which != "high")
            return false;
        g.settings.apply(which == "low"      ? vf::game::Preset::Low
                         : which == "medium" ? vf::game::Preset::Medium
                                             : vf::game::Preset::High);
        changed();
    } else if (action.rfind("renderer ", 0) == 0 && at == GameScreen::Options) {
        if (!g.settings.setRenderer(action.substr(9)))
            return false;
        changed();
    } else if (action.rfind("resolution ", 0) == 0 && at == GameScreen::Options) {
        char* end = nullptr;
        const float v = std::strtof(action.c_str() + 11, &end);
        if (end == action.c_str() + 11 || !std::isfinite(v))
            return false;
        g.settings.resolutionScale = std::clamp(v, vf::game::kMinResolutionScale,
                                                vf::game::kMaxResolutionScale);
        changed();
    } else if (action.rfind("timeofday ", 0) == 0 && at == GameScreen::Options) {
        const std::string value = action.substr(10);
        float hours = -1.0f; // "story"
        if (value != "story" && !parseSunTime(value.c_str(), hours))
            return false;
        g.settings.timeOfDay = hours;
        changed();
    } else if (action.rfind("splatsize ", 0) == 0 && at == GameScreen::Options) {
        char* end = nullptr;
        const float v = std::strtof(action.c_str() + 10, &end);
        if (end == action.c_str() + 10 || !std::isfinite(v))
            return false;
        g.settings.splatSize = std::clamp(v, vf::game::Settings::kMinSplatSize,
                                          vf::game::Settings::kMaxSplatSize);
        changed();
    } else if (action.rfind("track ", 0) == 0 && at == GameScreen::Options) {
        if (!g.settings.setMusicTrack(action.substr(6)))
            return false;
        changed();
    } else if (action.rfind("page ", 0) == 0 && at == GameScreen::Options) {
        g.showPage = action.substr(5);
    } else if (action.rfind("volume ", 0) == 0 && at == GameScreen::Options) {
        const size_t space = action.find(' ', 7);
        float* volume = space == std::string::npos
                            ? nullptr
                            : g.settings.volume(action.substr(7, space - 7));
        char* end = nullptr;
        const char* text = volume ? action.c_str() + space + 1 : nullptr;
        const float v = text ? std::strtof(text, &end) : 0.f;
        if (!volume || end == text || !std::isfinite(v))
            return false;
        *volume = std::clamp(v, 0.f, 1.f);
        changed();
    } else if (action.rfind("toggle ", 0) == 0) {
        bool* flag = g.settings.option(action.substr(7));
        if (!flag)
            return false;
        if (flag == &g.settings.fullscreen && g.fullscreenRefused) {
            // the box shows what the window does: switching it on tries again
            g.fullscreenRefused = false;
            *flag = true;
        } else {
            *flag = !*flag;
        }
        changed();
    } else {
        return false;
    }
    return true;
}

// A tool or meal Sophia found for the player, granted with collect()'s
// bookkeeping minus the taken check and the prop sync: a gift is a second
// instance in the pack, not the world's own prop. (She has her own kit -
// the fiction collect() cannot see - so the world copy stays put.)

void App::gameGiftItem(const std::string& itemId)
{
    GameRuntime& g = m_game;
    const vf::game::ItemDef* item = g.data.item(itemId);
    if (!item)
        return;
    g.state.flags.insert("item:" + itemId);
    g.state.inventory.push_back(itemId);
    for (const std::string& a : item->grants)
        g.state.abilities.insert(a);
    if (!item->tool.empty() && g.state.equipped.empty())
        g.state.equipped = itemId;
    if (item->meal)
        g.state.flags.insert("done:picked");
    if (!item->ingredient.empty()) {
        const auto need = g.data.recipe.needs.find(item->ingredient);
        if (g.state.carried(g.data, item->ingredient) >=
            (need == g.data.recipe.needs.end() ? 1 : need->second))
            g.state.flags.insert("have:" + item->ingredient);
    }
}

// Sophia works for the survival of both while the player is away: one job
// at a time from the game.json `sophia.work` table, its result handed over
// (with her line) when the player comes back to her. Fire fuel lands at
// once (it is world state, not carried); everything else is a pending gift.
// Disabled in scripted runs so the playthrough gate stays deterministic.

void App::sophiaWorkTick(float dt)
{
    GameRuntime& g = m_game;
    g.sophiaSteerAge += dt;
    if ((g.data.sophiaWork.empty() && g.data.sophiaActions.empty()) || m_sophiaMicro < 0 ||
        m_sophiaMicro >= int(m_microBehaviours.size()) ||
        m_sophiaMicro >= int(m_microOccluders.size()))
        return;
    const vf::voxel::MicroBehaviour& b = m_microBehaviours[size_t(m_sophiaMicro)];
    const vf::voxel::MicroOccluder& oc = m_microOccluders[size_t(m_sophiaMicro)];
    const glm::vec3 herPos = 0.5f * (oc.aabbMin + oc.aabbMax) + b.renderOffset();
    const float dist = glm::length(g.state.pos - herPos);
    if (!g.sophiaPendingLine.empty() && dist < 3.5f) {
        if (g.sophiaPendingWood > 0)
            g.state.wood += g.sophiaPendingWood;
        if (!g.sophiaPendingItem.empty())
            gameGiftItem(g.sophiaPendingItem);
        if (g.sophiaPendingWater) {
            if (!g.state.bottleFull && g.state.has("item:bottle"))
                g.state.bottleFull = true;
            else
                g.state.drink();
        }
        g.audio.mixer()->hush();
        gameSpeak(g.sophiaPendingLine);
        if (!g.sophiaPendingMsg.empty())
            gameMessage(g.sophiaPendingMsg);
        g.sophiaPendingLine.clear();
        g.sophiaPendingMsg.clear();
        g.sophiaPendingItem.clear();
        g.sophiaPendingWood = 0;
        g.sophiaPendingWater = false;
        gameSave();
        spdlog::info("game: sophia delivered her work");
        return;
    }
    // jobs done unseen, while he is away (never in a scripted run)
    if (g.scripted || dist < 20.f || !g.sophiaPendingLine.empty() || g.mind.order != "none")
        return; // she works while you're away; one gift at a time
    g.sophiaWorkT += dt * g.data.clock.secondsPerMinute / 3600.f;
    if (g.sophiaWorkT < g.sophiaNextWork)
        return;
    g.sophiaWorkT = 0.f;
    auto rnd = [&]() {
        g.sophiaWorkSeed = g.sophiaWorkSeed * 1664525u + 1013904223u;
        return float(g.sophiaWorkSeed >> 8) / 16777216.f;
    };
    for (const vf::game::SophWorkDef& job : g.data.sophiaWork) {
        bool ok = true;
        for (const std::string& n : job.needs)
            if (!g.state.has(n))
                ok = false;
        if (ok && job.water)
            ok = (!g.state.bottleFull && g.state.has("item:bottle")) ||
                 g.state.thirst < 0.6f;
        if (ok && job.fuel > 0.f)
            ok = g.state.fireBurns();
        if (!ok)
            continue;
        g.sophiaNextWork = job.everyLo + rnd() * (job.everyHi - job.everyLo);
        if (job.fuel > 0.f) {
            g.state.fireLeft += job.fuel * 60.f * g.data.fire.burnMinutes;
            g.state.flags.insert("fire:lit");
        }
        g.sophiaPendingLine = job.line;
        g.sophiaPendingMsg = job.message;
        g.sophiaPendingItem = job.item;
        g.sophiaPendingWood = job.wood;
        g.sophiaPendingWater = job.water;
        spdlog::info("game: sophia went to work ({})", job.id);
        return;
    }
    g.sophiaNextWork = 0.05f; // nothing eligible: re-check soon
}

// Affinity from milestones (data table): latch love:warm/close/inlove as
// the score crosses the thresholds. Deterministic on purpose - quest logic
// stays gate-testable; the decision model may flavor behaviour around the
// thresholds but never gates them (see [[concepts/sophia-arc-plan]]).

void App::sophiaLoveTick()
{
    GameRuntime& g = m_game;
    if (g.scripted || g.data.sophiaAffinity.empty())
        return;
    int score = 0;
    for (const vf::game::SophAffinityDef& a : g.data.sophiaAffinity)
        if (g.state.has(a.flag))
            score += a.points;
    auto latch = [&](const char* flag, int at) {
        if (score >= at && !g.state.has(flag)) {
            g.state.flags.insert(flag);
            spdlog::info("game: sophia affinity {} (score {})", flag, score);
            gameSave();
        }
    };
    latch("love:warm", g.data.sophiaWarmAt);
    latch("love:close", g.data.sophiaCloseAt);
    latch("love:inlove", g.data.sophiaLoveAt);
}

// The barn loft bed. Alone (or before she is close): the ordinary Rest
// offer. Once close and before the evening talk: she sleeps beside you -
// camped at the bed, facing into the room, rested to dusk; the evening
// dialogue is then hers to open. followGround off for the move: the
// heightfield under the barn would sink her through the loft floor.

void App::gameUseBed()
{
    GameRuntime& g = m_game;
    const bool together = g.state.has("love:close") &&
                          !g.state.has("done:sophia_evening") &&
                          m_sophiaMicro >= 0 &&
                          m_sophiaMicro < int(m_microBehaviours.size()) &&
                          m_sophiaMicro < int(m_microOccluders.size());
    if (!together) {
        g.screen = GameScreen::Rest; // sleep until dusk, as anywhere
        return;
    }
    vf::voxel::MicroBehaviour& b = m_microBehaviours[size_t(m_sophiaMicro)];
    const vf::voxel::MicroOccluder& oc = m_microOccluders[size_t(m_sophiaMicro)];
    const vf::game::InteractDef* bed = g.data.interactable("bed");
    const glm::vec3 bedPos = bed ? bed->pos : glm::vec3(-6.3f, 10.5f, -4.0f);
    const glm::vec3 centre = 0.5f * (oc.aabbMin + oc.aabbMax);
    b.offset = bedPos - centre;
    b.homeOffset = b.offset;
    b.followGround = false;
    const glm::vec3 toPlayer = g.state.pos - bedPos;
    if (glm::length(glm::vec2(toPlayer.x, toPlayer.z)) > 0.05f)
        b.heading = std::atan2(toPlayer.x, toPlayer.z);
    g.state.flags.insert("sophia_evening_ready");
    g.state.restUntilDusk(g.data.clock);
    gameApplyClock();
    g.screen = GameScreen::Playing;
    gameMessage("You sleep beside her until the sun is low.");
    gameSave();
    spdlog::info("game: sophia sleeps in the loft bed");
}


void App::updateGame(float dt)
{
    GameRuntime& g = m_game;
    if (g.scripted)
        dt = 1.0f / 60.0f; // a script replays identically at any frame rate
    if (!m_layers.loaded() || g.reloadPending) {
        double dx = 0, dy = 0;
        m_window.getMouseDelta(dx, dy);
        return;
    }
    if (!g.worldReady) {
        gamePlacePlayer();
        // A save without its terrain file (deleted, or moved aside as
        // unreadable by the overlay loader) must get the game's own world
        // changes back: the marks and the lamps' state.
        std::error_code ec;
        if (!std::filesystem::exists(g.saveDir + "/" + vf::game::kEditsFile, ec))
            g.prepareWorld = true;
        if (g.prepareWorld)
            gamePrepareWorld();
        // The start-up lights may predate the save's lamps (or the ones just
        // painted dark): derive them, and the light that bounces from them, from
        // the world as it is now. A paint alone leaves the bounce behind.
        vkDeviceWaitIdle(m_ctx.device());
        uploadLightSources();
        gameUpdateTorch();
        return;
    }
    g.time += dt;
    // time stands still on the title, in the menus and during the intro
    if (g.screen == GameScreen::Playing || g.screen == GameScreen::Win) {
        g.state.advanceClock(g.data.clock, dt);
        gameApplyClock();
    }
    GameKeys keys = g.scripted ? gameScriptKeys(dt) : gamePollKeys();
    if (g.quit)
        return;
    if (g.chatting) {
        // Typed letters are text, not commands: Enter/E/F/I/J/L/Q/1-9/Space
        // must not fire game actions while the chat field owns the keyboard
        // (Esc still closes, handled via pauseEdge below).
        keys.use = keys.torch = keys.drink = keys.meal = false;
        keys.bag = keys.book = keys.jump = keys.dive = keys.fullscreen = false;
        keys.slot = 0;
    }
    g.running = false; // set again below while he is playing and does run
    const bool useEdge = keys.use && !g.prevUse;
    const bool torchEdge = keys.torch && !g.prevTorch;
    const bool drinkEdge = keys.drink && !g.prevDrink;
    g.prevDrink = keys.drink;
    const bool mealEdge = keys.meal && !g.prevMeal;
    g.prevMeal = keys.meal;
    const bool bagEdge = keys.bag && !g.prevBag;
    g.prevBag = keys.bag;
    const bool bookEdge = keys.book && !g.prevBook;
    g.prevBook = keys.book;
    const int slotEdge = keys.slot != g.prevSlot ? keys.slot : 0;
    g.prevSlot = keys.slot;
    const bool pauseEdge = keys.pause && !g.prevPause;
    const bool jumpEdge = keys.jump;
    const bool fullscreenEdge = keys.fullscreen && !g.prevFullscreen;
    g.prevUse = keys.use;
    g.prevTorch = keys.torch;
    g.prevPause = keys.pause;
    g.prevFullscreen = keys.fullscreen;
    // During the kiss staging the player stands still and the camera is
    // scripted: no walking, no stick look (the mouse look is gated below).
    if (g.staging) {
        keys.move = glm::vec2(0.f);
        keys.look = glm::vec2(0.f);
    }
    if (fullscreenEdge)
        gameMenu("toggle fullscreen");

    if (pauseEdge) {
        if (g.chatting) {
            gameChatClose();
        } else if (g.screen == GameScreen::Playing) {
            g.screen = GameScreen::Paused;
            gameSave();
        } else if (g.screen == GameScreen::ConfirmNew) {
            gameMenu("no");
        } else if (g.screen == GameScreen::Options || g.screen == GameScreen::Slots) {
            gameMenu("back");
        } else if (g.screen != GameScreen::Title && g.screen != GameScreen::GameOver) {
            g.screen = GameScreen::Playing;
        }
    } else if (g.screen == GameScreen::Inventory && bagEdge) {
        g.screen = GameScreen::Playing;
    } else if (g.screen == GameScreen::Missions && bookEdge) {
        g.screen = GameScreen::Playing;
    } else if (g.screen == GameScreen::Intro && (useEdge || jumpEdge)) {
        gameMenu("begin");
        return; // the key that closed the panel does nothing else
    } else if (g.screen == GameScreen::Title && useEdge) {
        gameMenu("continue");
        return;
    } else if (g.screen == GameScreen::Note && useEdge) {
        gameMenu("close");
        return;
    }
    // Losing the window pauses, so a captured pointer is never held hostage.
    // A script needs no pointer and must not take the user's.
    const bool interactive = !g.headless && !g.scripted;
    const bool focused = glfwGetWindowAttrib(m_window.handle(), GLFW_FOCUSED) != 0;
    if (interactive && g.screen == GameScreen::Playing && !focused)
        g.screen = GameScreen::Paused;

    const bool capture =
        interactive && focused && g.screen == GameScreen::Playing && !g.chatting;
    if (m_window.mouseCaptured() != capture)
        m_window.setMouseCaptured(capture);
    ImGuiIO& io = ImGui::GetIO();
    if (capture)
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    double dx = 0, dy = 0;
    m_window.getMouseDelta(dx, dy);
    if (capture && !g.staging)
        vf::Camera::applyLook(m_camera.yaw, m_camera.pitch, float(dx), float(dy));
    if (g.screen == GameScreen::Playing) {
        // the right stick at full tilt: 160 degrees a second round, 115 up and down
        m_camera.yaw -= keys.look.x * 2.8f * dt;
        m_camera.pitch = std::clamp(m_camera.pitch - keys.look.y * 2.0f * dt, -1.5533f, 1.5533f);
    }

    if (g.screen == GameScreen::Playing) {
        vf::game::PlayerInput in;
        in.move = keys.move;
        in.run = keys.run && !g.state.weak();
        in.jump = keys.jump;
        in.dive = keys.dive && g.data.dive.enabled;
        in.pitch = m_camera.pitch;
        in.panic = g.panic;
        in.yaw = m_camera.yaw;
        in.mayClimb = !g.state.weak();
        if (g.nutT >= 0.f)
            in.move = glm::vec2(0.f);
        const float walkedBefore = g.player.walked;
        if (g.sitting) {
            // Seated by the fire: any move key or jump stands back up;
            // otherwise the body stays planted (the camera block below
            // pins the eye to the seat).
            if (glm::length(keys.move) > 0.1f || jumpEdge) {
                g.sitting = false;
                gameMessage("You stand up.");
            } else {
                g.player.pos = g.sitPos;
                g.player.vel = glm::vec3(0.f);
            }
        }
        const vf::voxel::SolidTest solid = gameSolid(g.player.pos);
        // geometry can arrive around the body (a layer hot-reload): lift it out
        if (!g.player.onTrunk &&
            vf::game::boxBlocked(solid, g.player.pos, g.data.player.radius,
                                 g.data.player.height))
            g.player.unstick(solid, g.data.player);
        if (!g.sitting && !g.chatting &&
            !g.player.stepClimb(solid, g.data.climbables, in, g.data.player, dt))
            g.player.step(solid, in, g.data.player, dt);
        g.player.pos.x = std::clamp(g.player.pos.x, -kEdgeOfWorld, kEdgeOfWorld);
        g.player.pos.z = std::clamp(g.player.pos.z, -kEdgeOfWorld, kEdgeOfWorld);
        if (g.player.pos.y < kFallenOut) {
            spdlog::warn("game: fell out of the world - back to the start");
            gameReturnToStart();
        }
        if (!m_args.camSet)
            m_camera.pos = g.player.eyePos(g.data.player);
        if (g.sitting) {
            // Seated eye: lower than standing, look clamped around the fire
            // so she and the flames stay in frame while seated beside her.
            m_camera.pos = g.sitPos + glm::vec3(0.f, g.data.player.eye * 0.62f, 0.f);
            const float rel = std::remainder(m_camera.yaw - g.sitYaw, 6.28318531f);
            m_camera.yaw = g.sitYaw + std::clamp(rel, -2.0f, 2.0f);
            m_camera.pitch = std::clamp(m_camera.pitch, -0.45f, 0.5f);
        }
        if (g.staging) {
            // The kiss shot: her face recomputed every frame (she may turn),
            // the camera eased to it and back by the pure pose helper. She is
            // asked to watch the player each frame, so she turns this way and
            // holds still for the shot instead of strolling out of it.
            g.stagingT -= dt;
            bool found = false;
            for (size_t k = 0; k < m_microOccluders.size(); ++k) {
                const vf::voxel::MicroOccluder& o = m_microOccluders[k];
                if (o.layerFile != g.stagingLayerFile)
                    continue;
                glm::vec3 c = 0.5f * (o.aabbMin + o.aabbMax);
                // Her face sits near the TOP of the coarse box: the box is
                // 0.8 of her height plus a 0.2 m margin each side (the GLB
                // branch in loadMicroObjects), so undo that instead of aiming
                // at 88% of the box - which is her chin.
                const float boxH = std::max(0.f, o.aabbMax.y - o.aabbMin.y);
                const float raise = 0.2f + 1.163f * std::max(0.f, boxH - 0.4f);
                glm::vec3 face(c.x, o.aabbMin.y + raise, c.z);
                if (k < m_microBehaviours.size() && m_microBehaviours[k].active) {
                    const glm::vec3 off = m_microBehaviours[k].renderOffset();
                    c += off;
                    face = glm::vec3(c.x, o.aabbMin.y + off.y + raise, c.z);
                    m_microBehaviours[k].notice(
                        glm::vec2(g.player.pos.x - c.x, g.player.pos.z - c.z), false);
                }
                const float u = 1.f - std::clamp(g.stagingT / g.stagingLen, 0.f, 1.f);
                const vf::game::KissShot shot = vf::game::kissShotPose(
                    u, g.stagingFromPos, g.stagingFromYaw, g.stagingFromPitch, face);
                m_camera.pos = shot.pos;
                m_camera.yaw = shot.yaw;
                m_camera.pitch = shot.pitch;
                found = true;
                break;
            }
            if (!found)
                g.stagingT = 0.f;
            if (g.stagingT <= 0.f)
                g.staging = false;
        }
        if (g.chatting && !g.staging && m_sophiaMicro >= 0 &&
            size_t(m_sophiaMicro) < m_microOccluders.size()) {
            // Conversation framing: face her head (same raise math as the
            // kiss staging); the converse hold keeps her turned to us, so
            // the eyes meet while typing.
            const vf::voxel::MicroOccluder& oc = m_microOccluders[size_t(m_sophiaMicro)];
            const glm::vec3 c = 0.5f * (oc.aabbMin + oc.aabbMax);
            const float boxH = std::max(0.f, oc.aabbMax.y - oc.aabbMin.y);
            const float raise = 0.2f + 1.163f * std::max(0.f, boxH - 0.4f);
            glm::vec3 face(c.x, oc.aabbMin.y + raise, c.z);
            if (size_t(m_sophiaMicro) < m_microBehaviours.size()) {
                const glm::vec3 off =
                    m_microBehaviours[size_t(m_sophiaMicro)].renderOffset();
                face = glm::vec3(c.x + off.x, oc.aabbMin.y + off.y + raise,
                                 c.z + off.z);
            }
            const glm::vec3 d = face - m_camera.pos;
            const float dl = glm::length(d);
            if (dl > 1e-4f) {
                m_camera.yaw = std::atan2(d.z, d.x);
                m_camera.pitch = std::clamp(std::asin(std::clamp(d.y / dl, -1.f, 1.f)),
                                            -0.45f, 0.5f);
            }
        }
        gameChatUpdate();
        g.running = in.run && g.player.walked - walkedBefore > 1.2f * g.data.player.walkSpeed * dt;
        gameFootsteps(glm::length(keys.move) > 0.1f, keys.run, walkedBefore, dt);
        if (!g.staging)
            gameFindTargets();
        else {
            g.targetInteract.clear();
            g.prompt.clear();
        }
        if (useEdge && !g.staging)
            gameUse();
        if (drinkEdge)
            gameDrink();
        if (mealEdge)
            gameEat();
        if (torchEdge)
            gameToggleTorch();
        if (slotEdge > 0) {
            const std::vector<std::string> carried = g.state.tools(g.data);
            if (size_t(slotEdge) <= carried.size())
                gameEquip(carried[size_t(slotEdge) - 1], true);
        } else if (keys.wheel != 0 && g.state.tools(g.data).size() > 1) {
            g.state.cycleTool(g.data, keys.wheel);
            gameEquip(g.state.equipped);
        }
        if (bagEdge)
            g.screen = GameScreen::Inventory;
        else if (bookEdge)
            g.screen = GameScreen::Missions;
        gameCheckMissions();
        g.digCooldown -= dt;
        playerNutTick(dt, keys);
        if (keys.dig && g.digCooldown <= 0.0f && !g.reloadPending && !g.staging) {
            gameDig();
            g.digCooldown = kDigCooldown;
        }
        g.autosaveIn -= dt;
        if (g.autosaveIn <= 0.0f)
            gameSave();
        gameAdvanceBreath(dt);
        gameAdvanceNeeds(dt);
        sophiaWorkTick(dt);
        sophiaMindTick(dt);
        sophiaLoveTick();
        for (GameMessage& m : g.messages)
            m.ttl -= dt;
        std::erase_if(g.messages, [](const GameMessage& m) { return m.ttl <= 0.0f; });
        if (g.winDelay >= 0.0f && !g.reloadPending) {
            g.winDelay -= dt;
            if (g.winDelay < 0.0f)
                g.screen = GameScreen::Win;
        }
    }
    g.prevDig = keys.dig;
    // the first talk comes of itself to two who sit side by side
    static const bool testOpening = std::getenv("VF_TEST_OPENING") != nullptr;
    if (g.openingTalkIn >= 0.f && g.screen == GameScreen::Playing && g.worldReady &&
        (!g.scripted || testOpening)) {
        g.openingTalkIn -= dt;
        if (g.openingTalkIn < 0.f && g.sitting && !g.state.has("done:sophia_talk")) {
            g.targetItem.clear();
            g.targetDoor = -1;
            g.targetInteract = "sophia_talk";
            gameUse();
        }
    }
    gameSyncProps();
    gameUpdateHeld(dt);
    playerHands(dt);
    playerChopProps(dt);
    sophiaHoldTool();
    gameUpdateAudio(dt);
    gameUpdateTorch();
}



void App::shutdownGame()
{
    // Stop the embedding guard and reload what was loaded at start
    // (game_chat.cpp; the App destructor repeats this as a safety net
    // for exits that skip this epilogue).
    gameRestoreEmbeddingModels();
    if (m_game.sophiaSteerThread.joinable())
        m_game.sophiaSteerThread.join();
    // Quitting must not wait out a reply in the making: tell the workers it
    // is over and take the voice server away from them first.
    m_game.mind.quit = true;
    {
        std::lock_guard<std::mutex> lk(m_game.chatMtx);
        ++m_game.chatGen;
    }
    gameChatStopTtsServer();
    if (m_game.chatThread.joinable())
        m_game.chatThread.join();
    sophiaMindStop();
    gameChatStopTtsServer(); // one a worker started meanwhile
    GameRuntime& g = m_game;
    if (!g.active)
        return;
    gameSave();
    m_overlayWriter.flush();
    g.audio.shutdown();
    if (g.scripted && !g.script.passed) {
        if (!g.script.finished)
            spdlog::error("game script: FAIL - the run ended before the script did");
        g.exitStatus = 1;
    }
}

} // namespace app
} // namespace vf

