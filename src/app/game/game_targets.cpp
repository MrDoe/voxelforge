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

void App::gameFindTargets()
{
    sophiaSteerKick(); // refresh the cached topic choice (no-op when fresh/off)
    GameRuntime& g = m_game;
    g.targetItem.clear();
    g.targetInteract.clear();
    g.targetWell = false;
    g.targetSpot = 0;
    g.prompt.clear();
    g.hint.clear();
    g.targetDoor = -1;
    const glm::vec3 ro = m_camera.pos;
    const glm::vec3 rd = m_camera.forward();
    const float reach = g.data.reach;
    const vf::voxel::PickHit world =
        vf::voxel::rayPickStore(m_layers.store(), ro, rd, reach + 2.0f);
    const float worldT = world.hit ? world.dist : 1e9f;

    float best = 1e9f;
    for (const vf::game::ItemDef& item : g.data.items) {
        if (g.state.taken(item))
            continue;
        const vf::game::PropDef* prop = g.data.prop(item.prop);
        for (const vf::voxel::MicroOccluder& o : m_microOccluders) {
            if (!prop || o.layerFile != prop->file)
                continue;
            const glm::vec3 base(0.5f * (o.aabbMin.x + o.aabbMax.x), o.aabbMin.y,
                                 0.5f * (o.aabbMin.z + o.aabbMax.z));
            if (glm::distance(base, prop->pos) > 0.5f)
                continue; // another instance of the same file
            const float t = rayBox(ro, rd, o.aabbMin - kPickPad, o.aabbMax + kPickPad);
            if (t >= 0.0f && t <= reach && t <= worldT + 0.05f && t < best) {
                const glm::vec3 rim(kMicroMargin, 0.0f, kMicroMargin);
                if (item.buried &&
                    vf::game::coveredShare(gameCellQuery(), o.aabbMin + rim,
                                           o.aabbMax - rim) > kDugOutShare) {
                    g.hint = "Still buried. Dig it free.";
                    continue;
                }
                best = t;
                g.targetItem = item.id;
                g.prompt = item.prompt;
            }
        }
    }
    if (!g.targetItem.empty())
        return;
    g.targetDoor = aimedDoor(ro, rd, reach);
    if (g.targetDoor >= 0) {
        g.prompt = m_microBehaviours[size_t(g.targetDoor)].open ? "Close the door"
                                                                 : "Open the door";
        return;
    }
    const std::string steerId = sophiaSteerChoice();
    std::string steeredHit;
    int liveIdx = -1; // sophia_livechat index when it is in view-range data
    for (size_t ii = 0; ii < g.data.interactables.size(); ++ii) {
        const vf::game::InteractDef& it = g.data.interactables[ii];
        if (!it.enabled)
            continue; // disabled in data (kept for later): never offered
        if (it.id == "sophia_livechat")
            liveIdx = int(ii);
        if (it.id == "firesit") {
            const vf::game::FireDef& fire = g.data.fire;
            if (!g.state.fireBurns())
                continue; // cold pit: the spot prompt offers lighting instead
            // An actionable fire-spot prompt (cook / refuel) wins over
            // sitting down; while seated firesit stays reachable as the
            // stand toggle.
            const bool actionable = !g.sitting &&
                                    (g.state.canCook(g.data) ||
                                     g.state.wood >= fire.logs);
            if (actionable)
                continue;
        }
        if (g.scripted && it.id == "sophia_livechat" &&
            !std::getenv("VF_TEST_CHAT"))
            continue; // live chat is interactive-only (deterministic gates)
        if (!it.repeat && g.state.has("done:" + it.id))
            continue;
        // A layer-bound interactable (a person) is aimed at where its object
        // stands now, not at its authored home.
        glm::vec3 at = it.pos;
        if (ii < g.interactLayerFile.size() && !g.interactLayerFile[ii].empty()) {
            bool found = false;
            for (size_t k = 0; k < m_microOccluders.size(); ++k) {
                const vf::voxel::MicroOccluder& o = m_microOccluders[k];
                if (o.layerFile != g.interactLayerFile[ii])
                    continue;
                at = 0.5f * (o.aabbMin + o.aabbMax);
                if (k < m_microBehaviours.size() && m_microBehaviours[k].active)
                    at += m_microBehaviours[k].renderOffset();
                found = true;
                break;
            }
            if (!found)
                continue;
        }
        const glm::vec3 to = at - ro;
        const float t = glm::dot(to, rd);
        if (t <= 0.0f || glm::length(to) > std::max(reach, it.radius + 1.0f))
            continue;
        if (glm::length(to - rd * t) > it.radius || worldT < t - it.radius - 0.1f ||
            t >= best)
            continue;
        // the ray above may slip through a one-cell shell: walls hide things
        if (!vf::game::clearView(gameCellQuery(), ro,
                                 ro + rd * std::max(0.f, t - it.radius - 0.15f)))
            continue;
        best = t;
        g.targetInteract = it.id;
        g.prompt = it.prompt;
        if (it.id == steerId)
            steeredHit = it.id;
    }
    if (!steeredHit.empty()) {
        g.targetInteract = steeredHit;
        g.prompt = g.data.interactable(steeredHit)->prompt;
    }
    static const bool testChatHook = std::getenv("VF_TEST_CHAT") != nullptr;
    if ((!g.scripted || testChatHook) && !g.chatting && liveIdx >= 0 &&
        g.state.has("done:sophia_talk")) {
        // Free conversation wins up close: within reach of her, the authored
        // topics step aside for typed talk.
        const std::string& lf = g.interactLayerFile[size_t(liveIdx)];
        for (size_t k = 0; k < m_microOccluders.size(); ++k) {
            if (m_microOccluders[k].layerFile != lf)
                continue;
            const glm::vec3 centre = 0.5f * (m_microOccluders[k].aabbMin +
                                             m_microOccluders[k].aabbMax);
            const glm::vec3 cur = centre + m_microBehaviours[k].offset;
            if (glm::length(glm::vec2(cur.x - g.player.pos.x,
                                      cur.z - g.player.pos.z)) < 2.4f) {
                g.targetInteract = "sophia_livechat";
                g.prompt = "Talk freely";
            }
            break;
        }
    }
    if (g.targetInteract.empty())
        gameFindWell(ro, rd);
    if (g.prompt.empty() && g.targetInteract.empty())
        gameFindSpot(ro, rd);
    if (g.prompt.empty() && g.hint.empty() && !g.player.onTrunk && !g.state.weak())
        for (const vf::game::Climbable& c : g.data.climbables) {
            const glm::vec2 to(c.base.x - g.player.pos.x, c.base.z - g.player.pos.z);
            if (glm::length(to) < c.radius + g.data.player.radius + 0.35f &&
                std::abs(g.player.pos.y - c.base.y) < 0.8f)
                g.hint = "Hold forward at the trunk to climb.";
        }
}

// The kitchen's table and barrel, when there is something to do at them.

void App::gameFindSpot(glm::vec3 ro, glm::vec3 rd)
{
    GameRuntime& g = m_game;
    const auto inView = [&](const vf::game::SpotDef& s) {
        const glm::vec3 to = s.pos - ro;
        const float t = glm::dot(to, rd);
        return s.enabled && t > 0.f && glm::length(to) <= g.data.reach &&
               glm::length(to - rd * t) <= s.radius;
    };
    if (inView(g.data.barrel)) {
        if (g.state.bottleFull && !g.state.barrelFull)
            g.prompt = "Pour your bottle into the barrel";
        else if (!g.state.bottleFull && g.state.barrelFull && g.state.has("item:bottle"))
            g.prompt = "Fill your bottle from the barrel";
        else
            g.hint = g.state.barrelFull ? "The barrel holds a bottleful."
                                        : "An empty water barrel.";
        g.targetSpot = g.prompt.empty() ? 0 : 2;
    } else if (inView(g.data.table)) {
        bool meal = false;
        for (const std::string& id : g.state.inventory)
            if (const vf::game::ItemDef* item = g.data.item(id))
                meal |= item->meal && !item->cook;
        if (meal && g.state.can("pick"))
            g.prompt = "Break open the coconut and eat";
        else if (g.state.bottleFull)
            g.prompt = "Sit and drink";
        g.targetSpot = g.prompt.empty() ? 0 : 1;
    } else if (const vf::game::FireDef& fire = g.data.fire;
               fire.enabled && spotInView(fire.pos, fire.radius, ro, rd, g.data.reach + 0.8f)) {
        const std::string logs = std::to_string(fire.logs);
        if (g.state.canCook(g.data)) {
            g.prompt = "Cook " + g.data.recipe.name;
            g.targetSpot = 4;
        } else if (g.state.wood >= fire.logs) {
            g.prompt = g.state.fireBurns() ? "Put logs on the fire" : "Light the fire";
            g.targetSpot = 3;
        } else if (g.state.fireBurns()) {
            g.hint = "The fire burns. Corn can be grilled over it (F).";
        } else {
            g.hint = "A fire pit. It takes " + logs + " logs (you carry " +
                     std::to_string(g.state.wood) + ").";
        }
    } else if (g.data.chop.enabled) {
        for (const vf::game::SpotDef& b : g.data.chop.blocks)
            if (spotInView(b.pos, b.radius, ro, rd, g.data.reach)) {
                g.hint = g.state.can(g.data.chop.ability)
                             ? "Hold the left mouse button to chop wood (" +
                                   std::to_string(g.state.wood) + " / " +
                                   std::to_string(g.data.chop.need) + ")."
                             : "A chopping block. You would need an axe.";
                break;
            }
    }
}

// The fire's flames follow its state: lit voxels while it burns, charcoal after.

void App::gameSetFire(bool lit)
{
    GameRuntime& g = m_game;
    const std::string& region = g.data.fire.region;
    if (region.empty())
        return;
    if (lit)
        g.state.litRegions.insert(region);
    else
        g.state.litRegions.erase(region);
    gamePaintRegion(region, lit);
    gameSay(lit ? "fire_lit" : "fire_out", 60.f);
    vkDeviceWaitIdle(m_ctx.device());
    uploadLightSources(); // the flames are a light now (or no longer)
}

// A blow at the chopping block under the crosshair. False when none is there.

bool App::gameChop(glm::vec3 ro, glm::vec3 rd)
{
    GameRuntime& g = m_game;
    const vf::game::ChopDef& chop = g.data.chop;
    if (!chop.enabled || !g.state.can(chop.ability))
        return false;
    const bool onBlock = std::any_of(chop.blocks.begin(), chop.blocks.end(),
                                     [&](const vf::game::SpotDef& b) {
                                         return spotInView(b.pos, b.radius, ro, rd, g.data.reach);
                                     });
    if (!onBlock)
        return false;
    if (g.state.wood >= chop.need) {
        gameMessage("You carry all the wood you can.");
        return true;
    }
    g.audio.play("chop");
    if (g.state.chopLog(chop)) {
        g.splitT = 0.f; // the round on the block falls apart
        g.audio.play("pickup");
        gameMessage("A log falls apart (" + std::to_string(g.state.wood) + " of " +
                    std::to_string(chop.need) + ").");
        gameSay(g.state.wood >= chop.need ? "wood_enough" : "chop", 120.f);
        gameSave();
    }
    return true;
}


void App::gameUseSpot()
{
    GameRuntime& g = m_game;
    if (g.targetSpot == 4) {
        if (!g.state.cook(g.data))
            return;
        g.audio.play("pickup");
        gameMessage(g.data.recipe.message.empty() ? "You cook " + g.data.recipe.name + " and eat it."
                                                  : g.data.recipe.message);
        if (!g.data.recipe.voice.empty())
            gameSpeak(g.data.recipe.voice);
    } else if (g.targetSpot == 3) {
        const vf::game::FireDef& fire = g.data.fire;
        const bool burning = g.state.fireBurns();
        switch (g.state.layFire(fire)) {
        case vf::game::FireResult::Missing:
            g.audio.play("click");
            gameMessage(fire.missing);
            return;
        case vf::game::FireResult::NoWood: return;
        case vf::game::FireResult::Laid: break;
        }
        if (!burning)
            gameSetFire(true);
        g.audio.play("pickup");
        gameMessage(burning ? "You put more logs on the fire."
                            : "The logs catch. A fire crackles in the pit.");
    } else if (g.targetSpot == 2) {
        const vf::game::BarrelUse used = g.state.useBarrel();
        if (used == vf::game::BarrelUse::Nothing)
            return;
        gameMessage(used == vf::game::BarrelUse::Stored
                        ? "You pour the water into the barrel for later."
                        : "You fill the bottle from the barrel.");
        g.audio.play("pickup");
    } else if (g.state.openMeal(g.data)) {
        g.audio.play("step_stone");
        gameMessage("You split the coconut at the table and eat it.");
    } else if (g.state.drinkBottle()) {
        g.audio.play("click");
        gameMessage("Cool, fresh water.");
    } else {
        return;
    }
    gameSave();
}

// The unfinished well in view: offer to lay its next ring of stones.

void App::gameFindWell(glm::vec3 ro, glm::vec3 rd)
{
    GameRuntime& g = m_game;
    const vf::game::WellDef& def = g.data.well;
    if (!def.enabled || !g.state.hasWell)
        return;
    const glm::vec3 mouth =
        vf::game::cellCentre({ g.state.wellCentre.x, g.state.wellTop, g.state.wellCentre.z });
    const glm::vec3 to = mouth - ro;
    const float t = glm::dot(to, rd);
    if (t <= 0.f || glm::length(to) > g.data.reach + 0.8f || glm::length(to - rd * t) > 0.8f)
        return;
    if (g.state.wellRings >= def.rings) { // finished: water to take
        if (g.state.bottleFull)
            return;
        if (!g.state.has("item:bottle")) {
            g.hint = "You need a bottle to take the water with you.";
            return;
        }
        g.targetWell = true;
        g.prompt = "Fill the bottle";
        return;
    }
    const int cost = (g.data.quarry.need + def.rings - 1) / def.rings;
    if (g.state.stones < cost) {
        g.hint = "Your well needs " + std::to_string(cost - g.state.stones) +
                 " more stones from the volcano.";
        return;
    }
    g.targetWell = true;
    g.prompt = "Lay stones (ring " + std::to_string(g.state.wellRings + 1) + " of " +
               std::to_string(def.rings) + ")";
}


void App::gameBuildWell()
{
    GameRuntime& g = m_game;
    const vf::game::WellDef& def = g.data.well;
    if (g.state.wellRings >= def.rings) {
        if (!g.state.wellReady(g.data)) { // the well asks for more (a rope)
            g.audio.play("click");
            gameMessage(def.missing);
            if (!def.missingVoice.empty() && !g.audio.mixer()->queued("voice:" + def.missingVoice)) {
                g.audio.mixer()->hush();
                gameSpeak(def.missingVoice);
            }
            return;
        }
        if (g.state.fillBottle(g.data)) {
            g.audio.play("pickup");
            gameMessage("You lower the bottle on the rope. It comes up full. Press Q to drink.");
            gameSave();
        }
        return;
    }
    vf::game::WellSite site;
    site.centre = g.state.wellCentre;
    site.bottom = g.state.wellBottom;
    site.top = g.state.wellTop;
    const std::vector<glm::ivec3> ring = vf::game::planRing(site, g.state.wellRings, def);
    if (vf::game::ringBlocks(ring, g.player.pos, g.data.player.radius, g.data.player.height)) {
        gameMessage("Climb out of the way first.");
        return;
    }
    std::vector<vf::voxel::StoreEdit> edits;
    if (g.state.wellRings == 0) { // the shaft, cleared down to the water
        const vf::game::CellQuery query = gameCellQuery();
        for (const glm::ivec3& c : vf::game::planShaft(site, def)) {
            if (!query(c.x, c.y, c.z).solid)
                continue;
            vf::voxel::StoreEdit e;
            e.x = c.x;
            e.y = c.y;
            e.z = c.z;
            e.mode = vf::voxel::StoreEdit::Mode::Clear;
            edits.push_back(e);
        }
    }
    for (const glm::ivec3& c : ring) {
        vf::voxel::StoreEdit e;
        e.x = c.x;
        e.y = c.y;
        e.z = c.z;
        e.mode = vf::voxel::StoreEdit::Mode::Set; // object cells: no spade takes them
        e.mat = uint8_t(def.stone);
        edits.push_back(e);
    }
    gameCommit(edits);
    g.state.stones -= (g.data.quarry.need + def.rings - 1) / def.rings;
    ++g.state.wellRings;
    g.audio.play("step_stone");
    g.audio.play("pickup");
    spdlog::info("game: well ring {} of {}", g.state.wellRings, def.rings);
    if (g.state.wellRings >= def.rings) {
        g.state.flags.insert("done:well");
        gameMessage("The wall is built. Fresh water stands in your well.");
        if (!g.data.well.voice.empty())
            gameSpeak(g.data.well.voice);
    }
    gameSave();
}

// After a spade stroke: has the hole become a place for the well?

void App::gameCheckWell(glm::ivec3 dug, const std::map<int, int>& removed)
{
    GameRuntime& g = m_game;
    const vf::game::WellDef& def = g.data.well;
    if (!def.enabled || (g.state.hasWell && g.state.wellRings > 0))
        return; // one well; once begun it stays where it is
    const auto site = vf::game::findWellSite(gameCellQuery(), dug, def);
    if (site && site->spot == vf::game::WellSpot::Ready) {
        const bool first = !g.state.hasWell;
        g.state.hasWell = true;
        g.state.wellCentre = site->centre;
        g.state.wellBottom = site->bottom;
        g.state.wellTop = site->top;
        if (first) {
            g.state.flags.insert("done:wellsite");
            g.audio.play("pickup");
            gameMessage("Water! This can be your well. Line it with stones from the volcano.");
            spdlog::info("game: well site found");
        }
        return;
    }
    const auto any = [&](const std::vector<int>& mats) {
        for (const int m : mats)
            if (removed.count(m))
                return true;
        return false;
    };
    if (site || (any(def.sand) && !g.state.hasWell && g.grassStrokes != -1)) {
        gameMessage("Water from sand would be salty. Dig your well on the grass.");
        g.grassStrokes = -1; // said once, until there is grass again
        return;
    }
    if (!g.state.hasWell && any(def.ground)) {
        g.grassStrokes = std::max(g.grassStrokes, 0) + 1;
        if (g.grassStrokes == 6)
            gameMessage("Keep digging until water shows. Lower ground is nearer the water.");
    }
}


std::vector<glm::vec3> App::gameVisibleItems()
{
    constexpr float kGlintRange = 7.0f;
    std::vector<glm::vec3> out;
    GameRuntime& g = m_game;
    for (const vf::game::ItemDef& item : g.data.items) {
        const vf::game::PropDef* prop = g.data.prop(item.prop);
        if (!prop || g.state.taken(item))
            continue;
        for (const vf::voxel::MicroOccluder& o : m_microOccluders) {
            if (o.layerFile != prop->file)
                continue;
            const glm::vec3 at = 0.5f * (o.aabbMin + o.aabbMax);
            const glm::vec3 to = at - m_camera.pos;
            const float dist = glm::length(to);
            if (dist > kGlintRange || dist < 0.1f ||
                glm::distance(glm::vec2(at.x, at.z),
                              glm::vec2(prop->pos.x, prop->pos.z)) > 0.5f)
                continue;
            // buried or behind a wall: no glint
            const vf::voxel::PickHit hit =
                vf::voxel::rayPickStore(m_layers.store(), m_camera.pos, to / dist, dist);
            if (!hit.hit || hit.dist > dist - 0.25f)
                out.push_back(glm::vec3(at.x, o.aabbMax.y, at.z));
        }
    }
    return out;
}


void App::gameUse()
{
    GameRuntime& g = m_game;
    std::vector<vf::game::Effect> effects;
    if (g.targetItem.empty() && g.targetDoor >= 0) {
        toggleDoor(g.targetDoor);
        g.audio.play("barn_open");
    } else if (!g.targetItem.empty()) {
        const std::string id = g.targetItem;
        if (!g.state.collect(g.data, id, effects))
            return;
        spdlog::info("game: picked up '{}'", id);
        g.targetItem.clear();
        g.prompt.clear();
        g.hint.clear();
        gameSyncProps(); // without the prop
        g.audio.mixer()->hush(); // a new remark replaces the old
        if (const vf::game::ItemDef* item = g.data.item(id); item && !item->note.empty()) {
            g.noteTitle = item->name;
            g.noteText = item->note;
            g.screen = GameScreen::Note;
        }
        gameApply(effects);
    } else if (g.targetSpot != 0 && g.targetInteract.empty()) {
        gameUseSpot();
    } else if (g.targetWell && g.targetInteract.empty()) {
        gameBuildWell();
    } else if (!g.targetInteract.empty()) {
        const std::string id = g.targetInteract;
        if (id == "firesit") { // engine-handled: sit by the fire (toggle)
            if (!g.data.fire.enabled || !g.state.fireBurns()) {
                gameMessage("A cold fire pit. Light it first.");
                return;
            }
            if (g.sitting) {
                g.sitting = false;
                gameMessage("You stand up by the fire.");
            } else {
                const vf::game::FireDef& fire = g.data.fire;
                glm::vec2 dir(g.player.pos.x - fire.pos.x,
                              g.player.pos.z - fire.pos.z);
                if (glm::length(dir) < 1e-4f)
                    dir = glm::vec2(1.f, 0.f);
                dir = glm::normalize(dir);
                const bool bench = glm::length(fire.seatDir) > 0.f;
                if (bench) // onto the log, whichever side he came from
                    dir = fire.seatDir;
                const float out = fire.radius + (bench ? 0.45f : 0.30f);
                g.sitPos = glm::vec3(fire.pos.x + dir.x * out, g.player.pos.y,
                                     fire.pos.z + dir.y * out);
                if (bench) { // its top, found from above
                    const vf::voxel::SolidTest solid = gameSolid(g.sitPos);
                    float y = g.player.pos.y + 1.2f;
                    while (y > g.player.pos.y - 1.5f &&
                           !solid({ g.sitPos.x, y - 0.05f, g.sitPos.z }))
                        y -= 0.05f;
                    g.sitPos.y = y;
                }
                g.sitYaw = std::atan2(fire.pos.z - g.sitPos.z,
                                      fire.pos.x - g.sitPos.x);
                g.sitting = true;
                g.player.settleView();
                gameMessage("You settle down by the fire.");
                spdlog::info("game: player sits by the fire");
            }
            gameSave();
            return;
        }
        if (id == "sophia_livechat") { // engine-handled: live conversation
            if (!g.state.has("done:sophia_talk")) {
                gameMessage("She is still watching the sea flatten out. Talk to her first.");
                return;
            }
            gameChatOpen();
            return;
        }
        if (id == "bed") { // engine-handled: rest alone or beside her
            gameUseBed();
            return;
        }
        switch (g.state.interact(g.data, id, effects)) {
        case vf::game::InteractResult::Missing:
            g.audio.play("click");
            gameMessage(g.data.interactable(id)->missing);
            if (const std::string& line = g.data.interactable(id)->missingVoice;
                !line.empty() && !g.audio.mixer()->queued("voice:" + line)) {
                g.audio.mixer()->hush();
                gameSpeak(line);
            }
            break;
        case vf::game::InteractResult::TooEarly:
            g.audio.play("click");
            g.screen = GameScreen::Rest; // offer to sleep until dusk
            break;
        case vf::game::InteractResult::Done:
            spdlog::info("game: used '{}'", id);
            g.targetInteract.clear();
            g.prompt.clear();
            // a repair swaps a broken machine for the running one
            if (std::any_of(g.data.machines.begin(), g.data.machines.end(),
                            [&](const vf::game::MachineDef& m) {
                                return m.runsWhen == "done:" + id;
                            }))
                gameReloadMicro();
            g.audio.mixer()->hush();
            gameApply(effects);
            // A staged effect: the kiss takes the camera to her face, the
            // stand gets her up once the talking is over. Only an
            // interactable knows whose layer it is, so both are bound here.
            for (const vf::game::Effect& e : effects) {
                if (e.kind != vf::game::Effect::Kind::Stage)
                    continue;
                const vf::game::InteractDef* it = g.data.interactable(id);
                size_t ii = 0;
                while (ii < g.data.interactables.size() && g.data.interactables[ii].id != id)
                    ++ii;
                if (!it || it->layer.empty() || ii >= g.interactLayerFile.size() ||
                    g.interactLayerFile[ii].empty())
                    continue;
                if (e.arg == "stand") {
                    // Persistent intent, not a transient request: a micro
                    // reload or a saved game must keep her on her feet. The
                    // per-frame binding gets her up once the dialogue is
                    // quiet (micro_objects.cpp).
                    g.state.flags.insert("stood:" + g.interactLayerFile[ii]);
                    gameSave();
                    spdlog::info("game: '{}' will stand up after the talk",
                                 it->layer);
                    continue;
                }
                if (e.arg != "kiss")
                    continue;
                g.staging = true;
                g.stagingT = g.stagingLen;
                g.stagingFromPos = m_camera.pos;
                g.stagingFromYaw = m_camera.yaw;
                g.stagingFromPitch = m_camera.pitch;
                g.stagingLayerFile = g.interactLayerFile[ii];
                g.stagingBehaviour = -1;
                for (size_t k = 0; k < m_microOccluders.size(); ++k)
                    if (m_microOccluders[k].layerFile == g.stagingLayerFile) {
                        g.stagingBehaviour = int(k);
                        break;
                    }
                spdlog::info("game: kiss staging {} s to layer '{}'", g.stagingLen, it->layer);
            }
            break;
        default: break;
        }
    }
}


} // namespace app
} // namespace vf
