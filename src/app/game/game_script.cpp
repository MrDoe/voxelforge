// A scripted playthrough: VF_GAME_SCRIPT=<file>, one command per line. It
// drives the same per-frame input the keyboard does, with a fixed 60 Hz step,
// so a headless run (--game --smoke N) can prove a quest is completable on
// foot. The run ends with "game script: PASS" or "game script: FAIL line N"
// and the exit status follows.
//
//   walk X Z [TIMEOUT]     steer there on foot (jumps when stuck)
//   teleport X Y Z         move the feet (set-up only)
//   lookat X Y Z           aim the view at a point
//   screenshot             what F12 does (VF_SCREENSHOT_DIR)
//   snaplater N            the same, N frames on (mid-walk pictures)
//   order ACTION           ask Sophia to do it (expect log lines / wood N)
//   flag NAME              set a story flag
//   use                    press the use key
//   dig N                  N spade strokes
//   clock HH:MM            set the time of day (expect clock FROM TO)
//   menu ACTION            press a menu button (expect setting NAME on|off,
//                          expect renderer surfels|voxels|3dgs|hybrid,
//                          expect faces some|none, expect bounce current,
//                          menu splatsize X, expect splatsize X, expect
//                          fur on|off)
//   torch                  press the torch key
//   charge LAYER SECONDS   walk and jump straight at an animal; fails if the
//                          player gets onto it (or never reaches it)
//   pause                  press the menu key (opens / closes the menu)
//   wait SECONDS
//   settle                 wait for a pending world reload
//   newgame                the menu's "New game" (follow with settle, use)
//   log                    print the player's position and the prompt
//   expect flag F | noflag F | near X Z R | height LO HI | prompt TEXT |
//          noprompt | stuck | nostuck (an item still buried in view) |
//          resource NAME MIN | nodig | screen NAME |
//          solid X Y Z | air X Y Z | material X Y Z M |
//          light X Y Z R | nolight X Y Z R   (a lamp shining within R) |
//          sophia sitting|standing|near M|moved M  (stance, distance, wander)
#include "app/app.hpp"

#include "app/ui/sun_time.hpp"
#include "game/dig.hpp"

#include <spdlog/spdlog.h>

#include <cmath>
#include <fstream>
#include <sstream>

namespace vf {
namespace app {

namespace {

const char* screenName(GameScreen s)
{
    switch (s) {
    case GameScreen::Title: return "title";
    case GameScreen::Options: return "options";
    case GameScreen::Intro: return "intro";
    case GameScreen::Playing: return "playing";
    case GameScreen::Paused: return "paused";
    case GameScreen::ConfirmNew: return "confirm";
    case GameScreen::Win: return "win";
    case GameScreen::Note: return "note";
    case GameScreen::GameOver: return "gameover";
    case GameScreen::Rest: return "rest";
    case GameScreen::Inventory: return "bag";
    case GameScreen::Missions: return "book";
    case GameScreen::Slots: return "slots";
    }
    return "?";
}

} // namespace

bool App::gameLoadScript(const char* path)
{
    std::ifstream in(path ? path : "");
    if (!in) {
        spdlog::critical("game script: cannot open '{}'", path ? path : "");
        return false;
    }
    std::string line;
    for (int n = 1; std::getline(in, line); ++n) {
        if (const size_t hash = line.find('#'); hash != std::string::npos)
            line.erase(hash);
        if (line.find_first_not_of(" \t\r") != std::string::npos)
            m_game.script.steps.push_back({ n, line });
    }
    spdlog::info("game script: {} steps from '{}'", m_game.script.steps.size(), path);
    return true;
}

GameKeys App::gameScriptKeys(float dt)
{
    GameRuntime& g = m_game;
    GameScript& s = g.script;
    GameKeys keys;
    if (s.finished)
        return keys;
    if (s.at >= s.steps.size()) {
        s.finished = s.passed = true;
        g.quit = true;
        spdlog::info("game script: PASS ({} steps)", s.steps.size());
        return keys;
    }
    const GameScript::Step step = s.steps[s.at];
    std::istringstream is(step.text);
    std::string cmd;
    is >> cmd;
    const glm::vec3 feet = g.player.pos;
    if (s.snapIn >= 0 && s.snapIn-- == 0)
        m_screenshotPending = true; // snaplater: whatever is going on now
    bool done = false;
    std::string failure;

    if (cmd == "walk") {
        glm::vec2 target(0.f);
        float timeout = 30.f;
        is >> target.x >> target.y;
        if (!is)
            failure = "walk needs X Z";
        is >> timeout;
        const glm::vec2 d = target - glm::vec2(feet.x, feet.z);
        if (failure.empty() && glm::length(d) < 0.3f) {
            done = true;
        } else if (failure.empty() && s.elapsed > timeout) {
            failure = "did not arrive";
        } else if (failure.empty()) {
            m_camera.yaw = std::atan2(d.y, d.x);
            m_camera.pitch = 0.f;
            keys.move = { 0.f, 1.f };
            keys.run = glm::length(d) > 2.5f;
            if (s.tick == 0)
                s.lastPos = { feet.x, feet.z };
            s.stuckFor += dt;
            if (s.stuckFor > 0.8f) {
                if (glm::distance(s.lastPos, glm::vec2(feet.x, feet.z)) < 0.2f)
                    keys.jump = true;
                s.lastPos = { feet.x, feet.z };
                s.stuckFor = 0.f;
            }
            if (g.player.inWater)
                keys.jump = true; // swim up and over the shore
        }
    } else if (cmd == "dive" || cmd == "rise") {
        // hold the dive key (or space) for SECONDS: the head goes under, or comes up
        float seconds = 0.f;
        is >> seconds;
        if (!is) {
            failure = cmd + " needs SECONDS";
        } else {
            (cmd == "dive" ? keys.dive : keys.jump) = true;
            done = s.elapsed >= seconds;
        }
    } else if (cmd == "teleport") {
        glm::vec3 p(0.f);
        is >> p.x >> p.y >> p.z;
        g.player = {};
        g.sitting = false; // put somewhere else, he is on his feet
        g.player.pos = p;
        m_camera.pos = g.player.eyePos(g.data.player);
        done = bool(is);
        if (!done)
            failure = "teleport needs X Y Z";
    } else if (cmd == "lookat") {
        glm::vec3 p(0.f);
        is >> p.x >> p.y >> p.z;
        const glm::vec3 d = p - g.player.eyePos(g.data.player);
        m_camera.yaw = std::atan2(d.z, d.x);
        m_camera.pitch = std::clamp(
            std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z)), -1.55f, 1.55f);
        // one frame to aim, so the next command sees the new target
        done = s.tick >= 1;
        if (!is)
            failure = "lookat needs X Y Z";
    } else if (cmd == "use") {
        keys.use = s.tick == 1;
        done = s.tick >= 2;
    } else if (cmd == "charge") {
        std::string layer;
        float seconds = 0.f;
        is >> layer >> seconds;
        size_t animal = m_microOccluders.size();
        for (size_t i = 0; i < m_microOccluders.size(); ++i)
            if (m_microOccluders[i].layerFile.starts_with("micro/" + layer + "."))
                animal = i;
        glm::vec3 lo, hi;
        if (!is || !microWorldBounds(animal, lo, hi)) {
            failure = "charge needs the micro layer of an animal and a time";
        } else {
            const glm::vec3 to = 0.5f * (lo + hi) - feet;
            if (s.tick == 0)
                s.closest = 1e9f;
            s.closest = std::min(s.closest, glm::length(glm::vec2(to.x, to.z)));
            m_camera.yaw = std::atan2(to.z, to.x);
            m_camera.pitch = 0.f;
            keys.move = { 0.f, 1.f };
            keys.jump = s.tick % 50 == 25;
            if (microAnimalAt(animal, feet + glm::vec3(0.f, 0.5f, 0.f)))
                failure = "walked onto the animal";
            done = s.elapsed >= seconds;
            if (done && s.closest > 1.2f)
                failure = "never reached the animal";
        }
    } else if (cmd == "faceanimal") {
        // stand a step away from an animal (a micro layer) and look at it
        std::string layer;
        is >> layer;
        size_t animal = m_microOccluders.size();
        for (size_t i = 0; i < m_microOccluders.size(); ++i)
            if (m_microOccluders[i].layerFile.starts_with("micro/" + layer + "."))
                animal = i;
        glm::vec3 lo, hi;
        if (!is || !microWorldBounds(animal, lo, hi)) {
            failure = "faceanimal needs the micro layer of an animal";
        } else {
            const glm::vec3 mid = 0.5f * (lo + hi);
            g.player = {};
            g.player.pos = glm::vec3(mid.x - 1.4f, lo.y + 0.2f, mid.z);
            m_camera.pos = g.player.eyePos(g.data.player);
            const glm::vec3 d = mid - m_camera.pos;
            m_camera.yaw = std::atan2(d.z, d.x);
            m_camera.pitch = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
            done = true;
        }
    } else if (cmd == "stones") {
        int n = -1;
        is >> n;
        done = n >= 0;
        if (done)
            g.state.stones = n;
        else
            failure = "stones needs a count";
    } else if (cmd == "carry") {
        // takes an item at once, without the walk to it and the reload of the
        // micro objects that a real pickup costs
        std::string id;
        is >> id;
        std::vector<vf::game::Effect> ignored;
        done = g.data.item(id) != nullptr;
        if (done)
            g.state.collect(g.data, id, ignored);
        else
            failure = "carry needs an item of the game";
    } else if (cmd == "fill") {
        g.state.bottleFull = g.state.has("item:bottle");
        done = true;
    } else if (cmd == "equip") {
        std::string id;
        is >> id;
        done = gameEquip(id);
        if (!done)
            failure = "equip needs a tool that is carried";
    } else if (cmd == "wood") {
        int n = -1;
        is >> n;
        done = n >= 0;
        if (done)
            g.state.wood = n;
        else
            failure = "wood needs a count";
    } else if (cmd == "needs") {
        float thirst = 0.f, hunger = 0.f;
        is >> thirst >> hunger;
        done = bool(is);
        if (done) {
            g.state.thirst = std::clamp(thirst, 0.f, 1.f);
            g.state.hunger = std::clamp(hunger, 0.f, 1.f);
        } else {
            failure = "needs wants two levels from 0 to 1";
        }
    } else if (cmd == "drink") {
        keys.drink = s.tick == 1;
        done = s.tick >= 2;
    } else if (cmd == "meal") {
        keys.meal = s.tick == 1;
        done = s.tick >= 2;
    } else if (cmd == "climb") {
        // hold forward (or, with "down", back) for the given seconds
        std::string way;
        float seconds = 0.f;
        is >> way >> seconds;
        keys.move = { 0.f, way == "down" ? -1.f : 1.f };
        done = s.elapsed >= seconds;
    } else if (cmd == "torch") {
        keys.torch = s.tick == 1;
        done = s.tick >= 2;
    } else if (cmd == "pause") {
        keys.pause = s.tick == 1;
        done = s.tick >= 2;
    } else if (cmd == "dig") {
        int n = 1;
        is >> n;
        if (g.digCooldown <= 0.f && s.count < n) {
            keys.dig = true;
            ++s.count;
        }
        done = s.count >= n && !keys.dig && g.digCooldown <= 0.f;
    } else if (cmd == "wait") {
        float t = 0.f;
        is >> t;
        done = s.elapsed >= t;
    } else if (cmd == "menu") {
        std::string action;
        std::getline(is >> std::ws, action);
        done = gameMenu(action);
        if (!done)
            failure = "no such menu action on this screen";
    } else if (cmd == "clock") {
        std::string at;
        float hours = 0.f;
        is >> at;
        done = parseSunTime(at.c_str(), hours);
        if (done) {
            g.state.clock = hours;
            gameApplyClock();
        } else {
            failure = "clock needs HH:MM";
        }
    } else if (cmd == "newgame") {
        gameNewGame();
        done = true;
    } else if (cmd == "flag") {
        // set a story flag (to start a check part-way into the story)
        std::string name;
        is >> name;
        g.state.flags.insert(name);
        done = !name.empty();
        if (!done)
            failure = "flag needs a name";
    } else if (cmd == "order") {
        // what she would be asked to do (game.json sophia.actions)
        std::string id;
        is >> id;
        sophiaOrder(id);
        done = !id.empty();
        if (!done)
            failure = "order needs an action id";
    } else if (cmd == "snaplater") {
        is >> s.snapIn; // a picture N frames on, taken while later steps run
        done = bool(is);
        if (!done)
            failure = "snaplater needs FRAMES";
    } else if (cmd == "screenshot") {
        // what F12 does: the frame being made now (VF_SCREENSHOT_DIR)
        if (s.tick == 0)
            m_screenshotPending = true;
        done = s.tick >= 1;
    } else if (cmd == "settle") {
        done = !g.reloadPending && g.worldReady && s.tick >= 10;
    } else if (cmd == "log") {
        spdlog::info("game script: at {:.2f} {:.2f} {:.2f} screen {} prompt \"{}\"",
                     feet.x, feet.y, feet.z, screenName(g.screen), g.prompt);
        done = true;
    } else if (cmd == "expect") {
        std::string what, arg;
        is >> what;
        bool ok = false;
        if (what == "flag" || what == "noflag") {
            is >> arg;
            ok = g.state.has(arg) == (what == "flag");
        } else if (what == "near") {
            glm::vec2 c(0.f);
            float r = 0.f;
            is >> c.x >> c.y >> r;
            ok = glm::distance(c, glm::vec2(feet.x, feet.z)) <= r;
        } else if (what == "height") {
            float lo = 0.f, hi = 0.f;
            is >> lo >> hi;
            ok = feet.y >= lo && feet.y <= hi;
        } else if (what == "prompt") {
            std::getline(is >> std::ws, arg);
            ok = !arg.empty() && g.prompt.find(arg) != std::string::npos;
        } else if (what == "noprompt") {
            ok = g.prompt.empty();
        } else if (what == "stuck" || what == "nostuck") {
            ok = g.hint.empty() == (what == "nostuck");
        } else if (what == "resource") {
            int min = 0;
            is >> arg >> min;
            const auto it = g.state.resources.find(arg);
            ok = it != g.state.resources.end() && it->second >= min;
        } else if (what == "clock") {
            std::string from, to;
            float lo = 0.f, hi = 0.f;
            is >> from >> to;
            ok = parseSunTime(from.c_str(), lo) && parseSunTime(to.c_str(), hi) &&
                 g.state.clock >= lo - 1e-3f && g.state.clock <= hi + 1e-3f;
            if (!ok) {
                char now[8] = "";
                formatSunTime(g.state.clock, now, sizeof(now));
                spdlog::info("game script: it is {}", now);
            }
        } else if (what == "stones") {
            int n = -1;
            is >> n;
            ok = g.state.stones == n;
            if (!ok)
                spdlog::info("game script: {} stones", g.state.stones);
        } else if (what == "said") {
            std::getline(is >> std::ws, arg);
            for (const GameMessage& m : g.messages)
                ok = ok || m.text.find(arg) != std::string::npos;
        } else if (what == "equipped") {
            is >> arg;
            ok = g.state.equipped == arg;
            if (!ok)
                spdlog::info("game script: '{}' in hand", g.state.equipped);
        } else if (what == "hands") { // "expect hands free"
            ok = g.state.heldTool(g.data).empty();
        } else if (what == "tool") {
            is >> arg;
            ok = g.state.heldTool(g.data) == arg;
        } else if (what == "wood") {
            int n = -1;
            is >> n;
            ok = g.state.wood == n;
            if (!ok)
                spdlog::info("game script: {} logs", g.state.wood);
        } else if (what == "fire") {
            is >> arg;
            ok = g.state.fireBurns() == (arg == "on");
        } else if (what == "breath") { // "expect breath LOW HIGH": the air left, 0..1
            float lo = 0.f, hi = 1.f;
            is >> lo >> hi;
            ok = g.air >= lo - 1e-3f && g.air <= hi + 1e-3f;
            if (!ok)
                spdlog::info("game script: breath {:.3f}", g.air);
        } else if (what == "underwater") { // the head below the surface
            ok = g.player.inWater &&
                 g.player.pos.y + g.data.player.eye < g.data.player.waterLevel - 0.08f;
        } else if (what == "dead") {
            ok = g.state.dead();
        } else if (what == "nodig") {
            ok = g.state.resources.empty();
        } else if (what == "sophia") {
            // "expect sophia sitting | standing | moved METRES": the character
            // layer's clip stance and how far she has wandered from her home,
            // logged in WORLD coordinates so a move is visible in the run log.
            is >> arg;
            ok = false;
            if (m_sophiaMicro >= 0 &&
                m_sophiaMicro < int(m_microBehaviours.size())) {
                const auto& b = m_microBehaviours[size_t(m_sophiaMicro)];
                const glm::vec3 home = b.homeOffset;
                const glm::vec3 d = b.offset - home;
                const float wandered = std::sqrt(d.x * d.x + d.z * d.z);
                if (arg == "sitting")
                    ok = b.clip && b.clipActive;
                else if (arg == "standing")
                    ok = !(b.clip && b.clipActive);
                else if (arg == "near") { // within METRES of the player
                    float metres = 0.f;
                    is >> metres;
                    const glm::vec3 her = b.toWorld(b.rig.center);
                    const float apart = glm::distance(glm::vec2(her.x, her.z),
                                                      glm::vec2(feet.x, feet.z));
                    ok = bool(is) && apart <= metres;
                    spdlog::info("game script: sophia is {:.2f} m away", apart);
                } else if (arg == "moved") {
                    float metres = 0.f;
                    is >> metres;
                    ok = bool(is) && wandered >= metres;
                }
                spdlog::info("game script: sophia {} clip \"{}\" at "
                             "{:.2f} {:.2f} {:.2f}, {:.2f} m from home",
                             ok ? "OK" : "not met",
                             b.clip ? b.clip->name : std::string("none"),
                             double(b.pivot.x + b.offset.x),
                             double(b.pivot.y + b.offset.y),
                             double(b.pivot.z + b.offset.z), double(wandered));
            }
        } else if (what == "solid" || what == "air" || what == "material") {
            glm::vec3 at(0.f);
            int mat = -1;
            is >> at.x >> at.y >> at.z;
            if (what == "material")
                is >> mat;
            const glm::ivec3 c = vf::game::cellOf(at);
            const vf::game::DigCell cell = gameCellQuery()(c.x, c.y, c.z);
            ok = bool(is) && (what == "air" ? !cell.solid
                              : cell.solid && (mat < 0 || cell.mat == mat));
            if (!ok)
                spdlog::info("game script: cell is {} material {}",
                             cell.solid ? "solid" : "air", cell.mat);
        } else if (what == "light" || what == "nolight") {
            glm::vec3 at(0.f);
            float r = 0.f;
            is >> at.x >> at.y >> at.z >> r;
            bool found = false;
            for (int i = 0; i < m_baseLights.count; ++i)
                found |= glm::distance(glm::vec3(m_baseLights.posRadius[i]), at) <= r;
            ok = bool(is) && found == (what == "light");
        } else if (what == "setting") {
            std::string name, value;
            is >> name >> value;
            const bool* flag = g.settings.option(name);
            ok = flag && *flag == (value == "on");
        } else if (what == "renderer") {
            // both the stored choice and what the engine actually draws with
            is >> arg;
            const RenderMode drawn = arg == "voxels"   ? RenderMode::Svo
                                     : arg == "3dgs"   ? RenderMode::Dgs
                                     : arg == "hybrid" ? RenderMode::Hybrid
                                                       : RenderMode::Splats;
            ok = arg == vf::game::rendererName(g.settings.renderer) &&
                 m_renderMode == drawn;
        } else if (what == "bounce") { // indirect light of the current lamps
            is >> arg;
            ok = arg == "current" && m_bounceSerial == m_baseLightsSerial;
        } else if (what == "faces") { // voxel-face squares in the surfel bake
            is >> arg;
            ok = arg == "some" ? m_exactFaceSurfels > 0
                               : arg == "none" && m_exactFaceSurfels == 0;
        } else if (what == "resolution") {
            // both the stored choice and the size the engine draws at
            float want = 0.f;
            is >> want;
            const vf::game::RenderSize size = vf::game::renderSize(
                m_swapchain.extent().width, m_swapchain.extent().height, want);
            ok = bool(is) && std::abs(g.settings.resolutionScale - want) < 0.005f &&
                 m_offscreen.extent.width == size.width &&
                 m_offscreen.extent.height == size.height;
            if (!ok)
                spdlog::info("game script: drawing at {}x{}", m_offscreen.extent.width,
                             m_offscreen.extent.height);
        } else if (what == "grass") {
            // the switch and what is drawn: "off" must leave no cards behind
            is >> arg;
            const bool on = arg == "on";
            ok = (on || arg == "off") && g.settings.grass == on &&
                 m_furPass.hasGrass() == on;
        } else if (what == "timeofday") {
            // the choice, and the sun it gives ("story" = the story's clock)
            is >> arg;
            float want = -1.0f, elev = 0.f, azim = 0.f;
            ok = arg == "story" || parseSunTime(arg.c_str(), want);
            sunAnglesForTime(want >= 0.f ? want : g.state.clock, elev, azim);
            ok = ok && std::abs(g.settings.timeOfDay - want) < 0.01f &&
                 std::abs(m_sunDir.y - std::sin(glm::radians(elev))) < 0.01f;
        } else if (what == "splatsize") {
            float want = 0.f;
            is >> want;
            ok = bool(is) && std::abs(g.settings.splatSize - want) < 0.005f &&
                 std::abs(m_splatPass.radiusScale() - want) < 0.005f;
        } else if (what == "fur") {
            // the choice and what is drawn: "on" needs coats to draw
            is >> arg;
            const bool on = arg == "on";
            ok = (on || arg == "off") && g.settings.animalFur == on &&
                 m_furPass.coatsDrawn() == on;
        } else if (what == "voice" || what == "said" || what == "music" ||
                   what == "played" || what == "loop" || what == "noloop") {
            // what the mixer was asked to play (nothing needs a sound card)
            is >> arg;
            auto mix = g.audio.mixer();
            if (what == "voice") // speaking now or waiting its turn; "none"
                ok = arg == "none" ? mix->speaking().empty()
                                   : mix->queued("voice:" + arg);
            else if (what == "said")
                ok = mix->timesPlayed("voice:" + arg) > 0;
            else if (what == "music")
                ok = mix->musicName() == "music:" + arg;
            else if (what == "played")
                ok = mix->timesPlayed(arg) > 0;
            else {
                // an ambience by its own name, or a looping emitter by sound
                std::string key = arg;
                for (size_t i = 0; i < g.data.audio.emitters.size(); ++i)
                    if (g.data.audio.emitters[i].loop &&
                        g.data.audio.emitters[i].sound == arg)
                        key = "emitter" + std::to_string(i);
                ok = mix->looping(key) == (what == "loop");
            }
        } else if (what == "volume") {
            std::string name;
            float want = 0.f;
            is >> name >> want;
            const float* v = g.settings.volume(name);
            ok = bool(is) && v && std::abs(*v - want) < 0.005f;
        } else if (what == "screen") {
            is >> arg;
            ok = arg == screenName(g.screen);
        } else {
            failure = "unknown expectation";
        }
        done = ok;
        if (!ok && failure.empty())
            failure = "expectation not met";
    } else {
        failure = "unknown command";
    }

    if (!failure.empty()) {
        spdlog::error("game script: FAIL line {} '{}': {} (at {:.2f} {:.2f} {:.2f}, "
                      "prompt \"{}\", screen {})",
                      step.line, step.text, failure, feet.x, feet.y, feet.z, g.prompt,
                      screenName(g.screen));
        s.finished = true;
        g.quit = true;
        g.exitStatus = 1;
        return {};
    }
    s.elapsed += dt;
    ++s.tick;
    if (done) {
        ++s.at;
        s.elapsed = 0.f;
        s.tick = 0;
        s.count = 0;
        s.stuckFor = 0.f;
    }
    return keys;
}

} // namespace app
} // namespace vf
