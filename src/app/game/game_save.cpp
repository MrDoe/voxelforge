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

std::string App::gameSlotDir(int slot) const
{
    const char* dir = getenv("VF_SAVE_DIR");
    if (dir && *dir)
        return slot == 1 ? m_game.saveBase : m_game.saveBase + "/slot" + std::to_string(slot);
    return m_game.saveBase + "/slot" + std::to_string(slot);
}


bool App::gameReadSlot(const std::string& dir, vf::game::GameState& state, bool& fresh)
{
    fresh = false;
    switch (vf::game::loadGame(dir, state)) {
    case vf::game::LoadResult::Loaded:
        spdlog::info("game: continuing the save in '{}'", dir);
        break;
    case vf::game::LoadResult::Corrupt:
        spdlog::warn("game: the save in '{}' cannot be read - setting it aside", dir);
        if (!vf::game::retireSave(dir, "unreadable"))
            return false;
        fresh = true;
        break;
    case vf::game::LoadResult::Outdated:
        spdlog::warn("game: the island has changed since the save in '{}' - setting "
                     "it aside and starting over", dir);
        if (!vf::game::retireSave(dir, "old"))
            return false;
        fresh = true;
        break;
    case vf::game::LoadResult::None:
        // terrain edits without a save belong to an unfinished start
        if (!vf::game::retireSave(dir, "orphan"))
            return false;
        fresh = true;
        break;
    }
    state.normaliseEquipped(m_game.data);
    if (fresh) {
        state = vf::game::GameState::newGame(m_game.data);
        spdlog::info("game: new game, saving to '{}'", dir);
    }
    return true;
}

// Only reads: a save that cannot be used is set aside when its slot is chosen.

void App::gameListSlots()
{
    GameRuntime& g = m_game;
    g.slotText.clear();
    for (int n = 1; n <= vf::game::kSaveSlots; ++n) {
        vf::game::GameState s;
        std::string text = "Slot " + std::to_string(n) + ":  ";
        switch (vf::game::loadGame(gameSlotDir(n), s)) {
        case vf::game::LoadResult::Loaded: {
            const int minutes = int(std::lround(s.clock * 60.f)) % (24 * 60);
            text += s.won() ? std::string("the lamp is lit")
                            : fmt::format("{:02d}:{:02d}, {} things found", minutes / 60,
                                          minutes % 60, s.inventory.size());
            break;
        }
        case vf::game::LoadResult::None: text += "empty"; break;
        case vf::game::LoadResult::Outdated: text += "from an older island"; break;
        case vf::game::LoadResult::Corrupt: text += "cannot be read"; break;
        }
        g.slotText.push_back(std::move(text));
    }
}


void App::gameSwitchSlot(int slot)
{
    GameRuntime& g = m_game;
    if (slot == g.slot) {
        g.screen = GameScreen::Title;
        return;
    }
    gameSave();              // what was played stays in its slot
    m_overlayWriter.flush(); // nothing of it may land after the switch
    const std::string dir = gameSlotDir(slot);
    vf::game::GameState state;
    bool fresh = false;
    std::error_code ec;
    if (!gameReadSlot(dir, state, fresh) ||
        (std::filesystem::create_directories(dir, ec), ec)) {
        gameMessage("That saved game could not be opened.");
        return;
    }
    g.slot = slot;
    g.saveDir = dir;
    g.settings.saveSlot = slot;
    vf::game::saveSettings(g.settingsFile, g.settings);
    setOverlayPathOverride(g.saveDir + "/" + vf::game::kEditsFile);
    g.state = std::move(state);
    g.state.advanceClock(g.data.clock, 0.f);
    gameEnterState(fresh);
    g.screen = GameScreen::Title;
}

// The sun follows the day clock; an explicit --sun wins (for screenshots).
// Only the direction moves: sky, sunlight and moon follow at once, while the
// baked shadows stay those of the time the world was loaded.

void App::gameSave()
{
    GameRuntime& g = m_game;
    // before the world is prepared there is nothing consistent to save; a game
    // that has ended was set aside and must not come back
    if (!g.active || !g.worldReady || g.prepareWorld || g.reloadPending || g.state.dead())
        return;
    g.state.pos = g.player.pos;
    if (!m_args.camSet) {
        g.state.yaw = m_camera.yaw;
        g.state.pitch = m_camera.pitch;
    }
    vf::game::saveGame(g.saveDir, g.state);
    g.autosaveIn = kAutosaveEvery;
}


void App::gameReturnToStart()
{
    GameRuntime& g = m_game;
    g.player = {};
    g.player.pos = g.data.spawn;
    g.player.unstick(gameSolid(g.player.pos), g.data.player);
    m_camera.pos = g.player.eyePos(g.data.player);
    m_camera.yaw = glm::radians(g.data.spawnYawDeg);
    m_camera.pitch = 0.0f;
    g.screen = GameScreen::Playing;
}

// The state has been replaced (a new game, another saved game): forget what
// belonged to the old one and rebuild the world for it. `fresh`: a new game.

void App::gameEnterState(bool fresh)
{
    GameRuntime& g = m_game;
    g.player = {}; // not still up a palm
    sophiaMindReset();
    g.prepareWorld = fresh;
    g.worldReady = false;
    g.started = !fresh;
    g.messages.clear();
    g.winText.clear();
    g.audio.mixer()->hush();
    g.heardScreen = GameScreen::Win; // the intro is read again
    g.winDelay = -1.0f;
    g.prompt.clear();
    g.hint.clear();
    gameRefreshProps();
    float elev = 0.f, azim = 0.f;
    if (!m_args.sunSet &&
        vf::voxel::worldfile::loadSunManifest(m_manifestPath, elev, azim))
        setSunAngles(elev, azim);
    else
        setSunAngles(m_args.sunElev, m_args.sunAzim);
    gameApplyClock();
    // pristine terrain: drop the edited store and rebuild the world; the
    // reload then replays the blocks stored in the slot, if any
    m_layers.invalidateStore();
    m_liveEditor.clear();
    requestWorldReload();
    g.reloadPending = true;
}


void App::gameNewGame()
{
    GameRuntime& g = m_game;
    m_overlayWriter.flush(); // nothing of the old game may land after the move
    if (!vf::game::retireSave(g.saveDir, "old")) {
        gameMessage("The old save could not be set aside.");
        return;
    }
    g.state = vf::game::GameState::newGame(g.data);
    gameEnterState(true);
    g.screen = GameScreen::Intro;
    spdlog::info("game: starting over");
}


} // namespace app
} // namespace vf
