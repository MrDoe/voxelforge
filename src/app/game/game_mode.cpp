// Game mode: start-up, the per-frame update that replaces the editor's camera
// and input slices, interaction and the effects on the world. Every rule comes
// from src/game/; every scenery fact comes from <scenery>/game.json.
#include "app/app.hpp"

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

namespace vf {
namespace app {

namespace {

constexpr float kDigCooldown = 0.28f;  // seconds between spade strokes
constexpr float kSwingSeconds = 0.34f; // one blow of the tool in the hand
// Where the models of the tools wait while they are not in a hand: a corner
// of the world high over the sea (open sky, where the light is) (the game poses them in front of the camera).
const glm::vec3 kHeldParking(-49.0f, 38.0f, -49.0f);
constexpr float kMessageTime = 7.0f;
constexpr float kAutosaveEvery = 5.0f;
constexpr float kPickPad = 0.12f;      // small items get this much aim slack (m)
constexpr float kDugOutShare = 0.15f;  // a buried item may keep this much ground over it
constexpr float kMicroMargin = 0.05f;  // empty rim of a micro object's bounds (m)
constexpr float kEdgeOfWorld = 0.5f * vf::voxel::WORLD - 0.8f;
constexpr float kFallenOut = -0.5f * vf::voxel::WORLD + 3.0f;

// Distance along the ray to a box, or a negative value for a miss.
float rayBox(glm::vec3 ro, glm::vec3 rd, glm::vec3 lo, glm::vec3 hi)
{
    const glm::vec3 inv = glm::vec3(1.0f) / rd;
    const glm::vec3 t0 = (lo - ro) * inv, t1 = (hi - ro) * inv;
    const glm::vec3 a = glm::min(t0, t1), b = glm::max(t0, t1);
    const float enter = std::max({ a.x, a.y, a.z });
    const float leave = std::min({ b.x, b.y, b.z });
    if (leave < std::max(enter, 0.0f))
        return -1.0f;
    return std::max(enter, 0.0f);
}

// Is the sphere of `radius` about `at` under the view ray, within `reach`?
bool spotInView(glm::vec3 at, float radius, glm::vec3 ro, glm::vec3 rd, float reach)
{
    const glm::vec3 to = at - ro;
    const float t = glm::dot(to, rd);
    return t > 0.f && glm::length(to) <= reach && glm::length(to - rd * t) <= radius;
}

} // namespace

bool App::initGame()
{
    if (!m_args.game)
        return true;
    GameRuntime& g = m_game;
    g.root = vf::voxel::scenery::root();
    std::string err;
    if (!vf::game::loadGameData(g.root + "/game.json", g.data, err)) {
        spdlog::critical("game: {} (try ./play.sh or --scenery LighthouseIsle)", err);
        return false;
    }
    g.headless = m_args.selftest || m_args.smokeFrames > 0 || !m_args.shot.empty() ||
                 !m_args.shots.empty();
    const char* dir = getenv("VF_SAVE_DIR");
    const bool ownDir = dir && *dir;
    // the settings sit beside the slots and say which one is played
    g.saveBase = ownDir ? std::string(dir) : g.root + "/saves";
    g.settingsFile = g.saveBase + "/settings.json";
    vf::game::Settings chosen = g.settings;
    vf::game::loadSettings(g.settingsFile, chosen);
    g.slot = chosen.saveSlot;
    g.saveDir = gameSlotDir(g.slot);

    if (m_args.newGame && !vf::game::retireSave(g.saveDir, "old")) {
        spdlog::critical("game: cannot set the old save aside - not starting over it");
        return false;
    }
    bool fresh = false;
    if (!gameReadSlot(g.saveDir, g.state, fresh))
        return false;
    g.prepareWorld = fresh;
    std::error_code ec;
    std::filesystem::create_directories(g.saveDir, ec);
    if (ec) {
        spdlog::critical("game: cannot create '{}': {}", g.saveDir, ec.message());
        return false;
    }
    // terrain edits of this game live in the save slot, never in the editor's
    // runtime_edits.vxw
    setOverlayPathOverride(g.saveDir + "/" + vf::game::kEditsFile);
    if (!gameRefreshProps())
        return false;
    g.state.advanceClock(g.data.clock, 0.f); // pull an odd saved time into the day
    // the player's own time of day, if any, before the first load bakes the
    // shadows (the other settings are applied once the engine is up)
    vf::game::Settings saved = g.settings;
    vf::game::loadSettings(g.settingsFile, saved);
    g.settings.timeOfDay = saved.timeOfDay;
    if (g.data.clock.enabled)
        gameApplyClock(); // before the first load, which bakes the shadows
    else if (g.state.night)
        setSunAngles(kSunNightElev, kSunNightAzim);
    g.scripted = getenv("VF_GAME_SCRIPT") != nullptr;
    if (g.scripted && !gameLoadScript(getenv("VF_GAME_SCRIPT")))
        return false;
    g.active = true;
    g.started = !fresh;
    g.screen = g.scripted ? GameScreen::Playing : GameScreen::Title;
    m_editActive = false;
    if (!gameLoadAudio())
        return false;
    if (!g.headless)
        g.audio.init();
    return true;
}

// Slot 1 is where the only save has always been; VF_SAVE_DIR is that folder
// itself, with the other slots inside it.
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
void App::gameApplyClock()
{
    if (!m_game.data.clock.enabled || m_args.sunSet)
        return;
    float elev = 0.f, azim = 0.f;
    sunAnglesForTime(m_game.settings.shownTime(m_game.state.clock), elev, azim);
    setSunAngles(elev, azim);
    // Where the shadows do not follow the sun (frame/relight.cpp), say how
    // stale the baked ones are: 1 at the bake's sun, 0 from 12 degrees off.
    if (sunShadowsMove()) {
        m_splatPass.setShadowFade(1.f);
        return;
    }
    const float off = glm::dot(glm::vec3(m_sunDir), m_surfelBakeSun);
    m_splatPass.setShadowFade(glm::smoothstep(std::cos(glm::radians(12.f)),
                                              std::cos(glm::radians(2.f)), off));
}

// The props that are still lying around become extra micro layers. game.json
// places a prop by its BASE CENTRE; the loader wants the min corner.
bool App::gameRefreshProps()
{
    GameRuntime& g = m_game;
    std::vector<vf::voxel::worldfile::WorldLayer> layers;
    for (const vf::game::PropDef& p : g.data.props) {
        // every prop is loaded, taken or not: gameSyncProps hides the taken ones
        vf::voxel::WorldFileData file;
        vf::voxel::MicroField field;
        std::string err;
        if (!vf::voxel::worldfile::read(g.root + "/" + p.file, file) ||
            !vf::voxel::buildMicroField(file.voxels, file.meta, field, &err)) {
            spdlog::critical("game: prop '{}': cannot load '{}' {}", p.id, p.file, err);
            return false;
        }
        const glm::vec3 ext = field.extent();
        const glm::vec3 corner = p.pos - glm::vec3(0.5f * ext.x, 0.0f, 0.5f * ext.z);
        vf::voxel::worldfile::WorldLayer l;
        l.file = p.file;
        l.role = "micro";
        l.name = "game:" + p.id;
        for (int c = 0; c < 3; ++c)
            l.pos[c] = corner[c];
        l.rotDeg = p.yawDeg;
        l.rotX = p.tiltDeg;
        l.scale = p.scale;
        layers.push_back(std::move(l));
    }
    for (const vf::game::ItemDef& item : g.data.items) {
        if (item.held.empty())
            continue;
        vf::voxel::worldfile::WorldLayer l;
        l.file = item.held;
        l.role = "micro";
        l.name = "game:held:" + item.id;
        for (int c = 0; c < 3; ++c)
            l.pos[c] = kHeldParking[c];
        layers.push_back(std::move(l));
    }
    g.heldWorld.clear(); // the worlds are renumbered by the reload
    g.propWorld.clear();
    m_extraMicroLayers = std::move(layers);
    m_microOverrides.clear();
    for (const vf::game::MachineDef& m : g.data.machines)
        if (!g.state.has(m.runsWhen))
            m_microOverrides[m.layer] = { m.brokenFile, "" };
    return true;
}

// Rebuild the micro objects after the set of props or machines changed. The
// frames in flight still read the old buffers, hence the wait.
void App::gameReloadMicro()
{
    vkDeviceWaitIdle(m_ctx.device());
    gameRefreshProps();
    loadMicroObjects();
    uploadLightSources(); // a lamp among the micro objects may have changed
    m_taaFirstFrame = true;
}

vf::game::CellQuery App::gameCellQuery()
{
    auto& store = m_layers.store();
    const int n = store.latN();
    return [&store, n](int x, int y, int z) {
        vf::game::DigCell out;
        if (x < 0 || y < 0 || z < 0 || x >= n || y >= n || z >= n)
            return out;
        const vf::voxel::StoreCell c = store.cellAt(x, y, z);
        out.solid = c.solid;
        out.object = c.obj;
        out.mat = c.mat;
        return out;
    };
}

// World + the micro objects near `feet` (the full micro list is too much to
// test at every sample point).
vf::voxel::SolidTest App::gameSolid(glm::vec3 feet)
{
    std::vector<size_t> near;
    const glm::vec3 lo = feet - glm::vec3(2.0f, 1.5f, 2.0f);
    const glm::vec3 hi = feet + glm::vec3(2.0f, 3.5f, 2.0f);
    for (size_t i = 0; i < m_microFields.size(); ++i) {
        // what swims gets out of a diver's way: solid, the shark crossing the
        // channel counted as ground grown around the body and lifted it out
        if (i < m_microBehaviours.size() && m_microBehaviours[i].active &&
            m_microBehaviours[i].kind == vf::voxel::MicroBehaviour::Kind::Swim)
            continue;
        glm::vec3 a, b;
        if (microWorldBounds(i, a, b) && glm::all(glm::lessThanEqual(a, hi)) &&
            glm::all(glm::greaterThanEqual(b, lo)))
            near.push_back(i);
    }
    // An animal stands as a wall as high as the player, so nobody climbs or
    // jumps onto it. Where one has turned into the player, only the way further
    // towards its middle stays shut: stepping back out is always possible.
    struct Animal {
        size_t index;
        glm::vec2 centre;
        float keep; // nothing of the animal nearer its middle than this is entered
    };
    std::vector<Animal> animals;
    const float r = m_game.data.player.radius;
    for (const size_t i : near) {
        glm::vec3 a, b;
        if (!microWorldBounds(i, a, b))
            continue;
        const glm::vec2 centre(0.5f * (a.x + b.x), 0.5f * (a.z + b.z));
        bool inside = false;
        for (const float dy : { 0.1f, 0.9f, 1.6f })
            for (const float dx : { -r, 0.f, r })
                for (const float dz : { -r, 0.f, r })
                    inside = inside || microAnimalAt(i, feet + glm::vec3(dx, dy, dz));
        const glm::vec2 own = glm::clamp(centre, glm::vec2(feet.x, feet.z) - r,
                                         glm::vec2(feet.x, feet.z) + r);
        animals.push_back({ i, centre,
                            inside ? glm::distance(own, centre) - 0.02f : 1e9f });
    }
    return [this, near, animals](const glm::vec3& p) {
        if (worldSolidAt(p))
            return true;
        for (const size_t i : near)
            if (microFieldSolidAt(i, p))
                return true;
        for (const Animal& a : animals)
            if (glm::distance(glm::vec2(p.x, p.z), a.centre) < a.keep &&
                microAnimalAt(a.index, p))
                return true;
        return false;
    };
}

void App::gamePlacePlayer()
{
    GameRuntime& g = m_game;
    g.player = {};
    g.player.pos = g.state.pos;
    if (!g.player.unstick(gameSolid(g.player.pos), g.data.player)) {
        spdlog::warn("game: the saved position is inside solid ground - back to the start");
        g.player.pos = g.data.spawn;
        g.player.unstick(gameSolid(g.player.pos), g.data.player);
    }
    if (!m_args.camSet) {
        m_camera.pos = g.player.eyePos(g.data.player);
        m_camera.yaw = g.state.yaw;
        m_camera.pitch = g.state.pitch;
    }
    m_taaFirstFrame = true;
    g.worldReady = true;
    spdlog::info("game: player at {:.2f} {:.2f} {:.2f}", g.player.pos.x,
                 g.player.pos.y, g.player.pos.z);
}

// One batch of voxel edits through the brush's own path, then persisted.
void App::gameCommit(std::vector<vf::voxel::StoreEdit>& edits)
{
    if (edits.empty())
        return;
    glm::vec2 lo(1e30f), hi(-1e30f);
    for (const vf::voxel::StoreEdit& e : edits) {
        const glm::vec3 w = vf::game::cellCentre({ e.x, e.y, e.z });
        lo = glm::min(lo, glm::vec2(w.x, w.z));
        hi = glm::max(hi, glm::vec2(w.x, w.z));
    }
    // ground foliage follows the new materials
    m_foliagePaintDirty = true;
    m_foliageRegion = glm::vec4(lo - 0.2f, hi + 0.2f);
    commitStoreEdits(edits, 2, " game");
    finishStroke();
    queueOverlaySave();
}

namespace {

std::vector<vf::voxel::StoreEdit> paintEdits(const std::vector<glm::ivec3>& cells, int mat)
{
    std::vector<vf::voxel::StoreEdit> out;
    out.reserve(cells.size());
    for (const glm::ivec3& c : cells) {
        vf::voxel::StoreEdit e;
        e.x = c.x;
        e.y = c.y;
        e.z = c.z;
        e.mode = vf::voxel::StoreEdit::Mode::Paint;
        e.mat = uint8_t(mat);
        out.push_back(e);
    }
    return out;
}

} // namespace

// Swap a region between its unlit and lit material.
void App::gamePaintRegion(const std::string& id, bool lit)
{
    const vf::game::RegionDef* r = m_game.data.region(id);
    if (!r)
        return;
    const auto cells = vf::game::planRegion(gameCellQuery(), vf::game::cellOf(r->min),
                                            vf::game::cellOf(r->max),
                                            lit ? r->unlit : r->lit);
    if (cells.empty())
        spdlog::warn("game: region '{}' holds no voxel of material {}", id,
                     lit ? r->unlit : r->lit);
    else
        spdlog::info("game: region '{}' {} ({} voxels)", id, lit ? "lit" : "dark",
                     cells.size());
    auto edits = paintEdits(cells, lit ? r->lit : r->unlit);
    gameCommit(edits);
}

// The game's changes to the authored world: lamps dark (or lit, when the save
// says so) and marks painted.
void App::gamePrepareWorld()
{
    GameRuntime& g = m_game;
    for (const vf::game::RegionDef& r : g.data.regions)
        gamePaintRegion(r.id, g.state.litRegions.count(r.id) != 0);
    for (const vf::game::MarkDef& m : g.data.marks) {
        const glm::ivec3 centre = vf::game::cellOf(m.center);
        const int half = std::max(1, int(std::lround(m.half / vf::voxel::VOXEL)));
        const int width = std::max(1, int(std::lround(m.width / vf::voxel::VOXEL)));
        const auto cells =
            m.shape == vf::game::MarkDef::Shape::Disk
                ? vf::game::planDisk(gameCellQuery(), centre, half)
                : vf::game::planCross(gameCellQuery(), centre, half, width);
        spdlog::info("game: mark at {:.1f} {:.1f} {:.1f} ({} voxels)", m.center.x,
                     m.center.y, m.center.z, cells.size());
        auto edits = paintEdits(cells, m.mat);
        gameCommit(edits);
    }
    g.prepareWorld = false;
    gameSave();
}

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

void App::gameMessage(const std::string& text)
{
    const float ttl = std::max(kMessageTime, 0.06f * float(text.size()));
    for (GameMessage& m : m_game.messages) {
        if (m.text == text) {
            m.ttl = ttl;
            return;
        }
    }
    m_game.messages.push_back({ text, ttl });
    if (m_game.messages.size() > 3)
        m_game.messages.erase(m_game.messages.begin());
    spdlog::info("game: message \"{}\"", text);
}

void App::gameApply(const std::vector<vf::game::Effect>& effects)
{
    using Kind = vf::game::Effect::Kind;
    GameRuntime& g = m_game;
    bool sunChanged = false, lampsChanged = false;
    for (const vf::game::Effect& e : effects) {
        switch (e.kind) {
        case Kind::Sound: g.audio.play(e.arg); break;
        case Kind::Message: gameMessage(e.arg); break;
        case Kind::Light:
            gamePaintRegion(e.arg, true);
            lampsChanged = true;
            break;
        case Kind::Sun: sunChanged = true; break;
        case Kind::Win:
            g.winText = e.arg;
            g.winDelay = 3.0f;
            spdlog::info("game: won");
            break;
        case Kind::Voice: gameSpeak(e.arg); break;
        case Kind::Flag:
        case Kind::Drink: // the meters are the state's own
        case Kind::Eat: break;
        }
    }
    gameSave();
    if (lampsChanged) { // the bounced light of the lamps just switched on
        vkDeviceWaitIdle(m_ctx.device());
        uploadLightSources();
    }
    // With a day clock the night simply comes on (advanceClock). Without one
    // the sun jumps, which rebuilds the world to rebake its shadows. Last: the
    // reload re-reads the overlay the effects above just queued.
    if (sunChanged && !g.data.clock.enabled) {
        setSunPhase(g.state.night);
        g.reloadPending = true;
    }
}

// What the crosshair is on, within reach and not behind geometry.
void App::gameFindTargets()
{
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
    for (const vf::game::InteractDef& it : g.data.interactables) {
        if (g.state.has("done:" + it.id))
            continue;
        const glm::vec3 to = it.pos - ro;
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
            break;
        default: break;
        }
    }
}

void App::gameDig()
{
    GameRuntime& g = m_game;
    const glm::vec3 ro = m_camera.pos, rd = m_camera.forward();
    const vf::voxel::PickHit hit = vf::voxel::rayPickStore(m_layers.store(), ro, rd, g.data.reach);
    const bool inReach = hit.hit && hit.dist <= g.data.reach;
    g.swing = 0.f; // the tool in the hand swings
    // A tool is never used on an animal.
    if (animalOnRay(ro, rd, inReach ? hit.dist : g.data.reach)) {
        gameMessage(g.data.animalRefusal);
        gameSay("refuse", 25.f);
        return;
    }
    const std::string tool = g.state.heldTool(g.data);
    if (tool.empty()) {
        gameMessage(g.state.tools(g.data).empty() ? "You have nothing to work with yet."
                                                  : "Your hands are empty. Open the bag (I) "
                                                    "or press 1 to take a tool.");
        return;
    }
    if (tool == "chop") { // the axe works at a chopping block and nowhere else
        if (!gameChop(ro, rd))
            g.audio.play("click");
        return;
    }
    if (!inReach)
        return;
    // The spade takes the soft ground; the pickaxe that and the rock.
    const bool pick = tool == "pick";
    std::set<int> diggable;
    for (const vf::game::SurfaceDef& s : g.data.surfaces)
        if (s.diggable || (pick && s.hard))
            diggable.insert(s.mat);
    const vf::game::DigPlan plan = vf::game::planDig(
        gameCellQuery(), hit.voxel, pick ? g.data.pickDiameter : g.data.digDiameter, diggable);
    if (plan.cells.empty()) {
        g.audio.play("click");
        if (plan.refused > 0)
            gameMessage(pick ? "Even the pickaxe can't break this."
                             : "The spade can't dig this. Rock needs a pickaxe.");
        return;
    }
    std::vector<vf::voxel::StoreEdit> edits;
    edits.reserve(plan.cells.size());
    for (const glm::ivec3& c : plan.cells) {
        vf::voxel::StoreEdit e;
        e.x = c.x;
        e.y = c.y;
        e.z = c.z;
        e.mode = vf::voxel::StoreEdit::Mode::Clear;
        edits.push_back(e);
    }
    gameCommit(edits);
    for (const auto& [mat, n] : plan.removed)
        if (const vf::game::SurfaceDef* s = g.data.surface(mat))
            g.state.resources[s->name] += n;
    // rock broken loose gives stones: every few blows one
    bool rock = false;
    for (const auto& [mat, n] : plan.removed)
        rock |= n > 0 && std::find(g.data.quarry.mats.begin(), g.data.quarry.mats.end(), mat) !=
                             g.data.quarry.mats.end();
    if (pick && rock) {
        int mat = -1;
        for (const auto& [m, n] : plan.removed)
            if (n > 0 && std::find(g.data.quarry.mats.begin(), g.data.quarry.mats.end(), m) !=
                             g.data.quarry.mats.end())
                mat = m;
        g.audio.play("step_stone");
        if (g.state.strikeRock(g.data.quarry, mat)) {
            g.audio.play("pickup");
            gameMessage("A stone breaks loose (" + std::to_string(g.state.stones) + " of " +
                        std::to_string(g.data.quarry.need) + ").");
            gameSay(g.state.stones >= g.data.quarry.need ? "stones_enough" : "stone", 150.f);
        } else if (g.state.stones >= g.data.quarry.need) {
            gameMessage("You have all the stones you need.");
        }
    } else {
        g.audio.play("dig");
    }
    spdlog::info("game: dug {} voxels with the {}", plan.cells.size(), tool);
    gameCheckWell(hit.voxel, plan.removed);
    gameSave();
}

void App::gameDrink()
{
    GameRuntime& g = m_game;
    if (g.state.drinkBottle()) {
        g.audio.play("click");
        gameMessage("Cool, fresh water.");
        gameSave();
    } else if (g.state.has("item:bottle")) {
        gameMessage("The bottle is empty. Fill it at the well.");
    }
}

// F: break open a coconut with the pickaxe, or grill a cob at the burning fire.
void App::gameEat()
{
    GameRuntime& g = m_game;
    const vf::game::FireDef& fire = g.data.fire;
    const bool atFire =
        fire.enabled && glm::distance(g.player.pos, fire.pos) <= fire.radius + 1.2f;
    std::string eaten;
    if (!g.player.onTrunk && g.state.openMeal(g.data, atFire, &eaten)) {
        const vf::game::ItemDef* item = g.data.item(eaten);
        g.audio.play(item && item->cook ? "pickup" : "step_stone");
        gameMessage(item && !item->eatMessage.empty() ? item->eatMessage : "You eat it.");
        gameSay("eat_" + eaten, 20.f); // e.g. eat_corn: the grilled cob
        gameSave();
    } else if (!g.player.onTrunk) {
        bool corn = false, nut = false;
        for (const std::string& id : g.state.inventory)
            if (const vf::game::ItemDef* item = g.data.item(id); item && item->meal)
                (item->cook ? corn : nut) = true;
        if (corn && !atFire)
            gameMessage("Grill the corn over a fire first.");
        else if (nut && !g.state.can("pick"))
            gameMessage("You need the pickaxe to break the coconut open.");
        else if (!corn && !nut)
            gameMessage("You carry nothing to eat.");
    }
}

void App::gameSyncProps()
{
    GameRuntime& g = m_game;
    if (g.propWorld.empty()) {
        for (const vf::game::PropDef& p : g.data.props) {
            if (!g.data.itemForProp(p.id))
                continue;
            for (size_t i = 0; i < m_microOccluders.size(); ++i) {
                const vf::voxel::MicroOccluder& o = m_microOccluders[i];
                const glm::vec3 base(0.5f * (o.aabbMin.x + o.aabbMax.x), o.aabbMin.y,
                                     0.5f * (o.aabbMin.z + o.aabbMax.z));
                if (o.layerFile == p.file && glm::distance(base, p.pos) <= 0.5f)
                    g.propWorld[p.id] = i;
            }
        }
        if (g.propWorld.empty())
            return;
    }
    for (const auto& [id, index] : g.propWorld) {
        const vf::game::ItemDef* item = g.data.itemForProp(id);
        if (!item || index >= m_microOccluders.size())
            continue;
        if (m_microHidden.size() <= index)
            m_microHidden.resize(m_microOccluders.size(), 0);
        const bool hide = g.state.taken(*item);
        if (bool(m_microHidden[index]) == hide)
            continue;
        m_microHidden[index] = hide;
        m_furnitureCells.reset();
        // its shadow goes with it: leave it out of the sun test and test again
        m_microOccluders[index].castsBaked = !hide;
        m_relightOccludersStale = true;
        m_sunSweep.invalidate();
        m_meshSweep.invalidate();
        const vf::voxel::MicroOccluder& o = m_microOccluders[index];
        const glm::vec3 base(0.5f * (o.aabbMin.x + o.aabbMax.x), o.aabbMin.y,
                             0.5f * (o.aabbMin.z + o.aabbMax.z));
        m_microSvoPass.setWorldAnimation(index, hide ? glm::vec3(0.f, -400.f, 0.f) : glm::vec3(0.f),
                                         glm::mat3(1.f), base, hide);
    }
}

// The tool in the right hand and the torch in the left: each a micro object
// parked high over the sea and moved in front of the camera by its animation
// transform (the same one that walks the animals). A blow swings it.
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
                    m_microOccluders[i].aabbMin.x < -40.f)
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
        if (!visible || (!inHand && !torch)) {
            m_microSvoPass.setWorldAnimation(index, glm::vec3(0.f), glm::mat3(1.f), base,
                                             false);
            continue;
        }
        // the blow: wind up, strike, come back
        float angle = torch ? 0.30f + 0.04f * std::sin(g.time * 7.f)
                            : glm::radians(60.f);
        if (inHand && g.swing < kSwingSeconds) {
            const float t = g.swing / kSwingSeconds;
            const float back = glm::radians(-30.f), hit = glm::radians(80.f);
            const float delta = t < 0.3f   ? back * ease(t / 0.3f)
                                : t < 0.55f ? back + (hit - back) * ease((t - 0.3f) / 0.25f)
                                            : hit * (1.f - ease((t - 0.55f) / 0.45f));
            angle += delta;
        }
        const float c = std::cos(angle), sn = std::sin(angle);
        // tool axes in the camera frame: x right, y up (the haft), z ahead
        const glm::vec3 ax = right, ay = up * c + fwd * sn, az = fwd * c - up * sn;
        const glm::mat3 R(ax, ay, az);
        const glm::vec3 hand = m_camera.pos + right * (torch ? -0.32f : 0.30f) +
                               up * (torch ? -0.42f : -0.46f) + fwd * (torch ? 0.50f : 0.58f);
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
    m_taaFirstFrame = true;
}

// The state has been replaced (a new game, another saved game): forget what
// belonged to the old one and rebuild the world for it. `fresh`: a new game.
void App::gameEnterState(bool fresh)
{
    GameRuntime& g = m_game;
    g.player = {}; // not still up a palm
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
    s.taa = m_taaEnabled;
    s.fog = m_volFogEnabled;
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
    if (m_taaEnabled != s.taa)
        m_taaFirstFrame = true;
    m_taaEnabled = s.taa;
    m_volFogEnabled = s.fog;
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
    if (fullscreenEdge)
        gameMenu("toggle fullscreen");

    if (pauseEdge) {
        if (g.screen == GameScreen::Playing) {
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

    const bool capture = interactive && focused && g.screen == GameScreen::Playing;
    if (m_window.mouseCaptured() != capture)
        m_window.setMouseCaptured(capture);
    ImGuiIO& io = ImGui::GetIO();
    if (capture)
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    double dx = 0, dy = 0;
    m_window.getMouseDelta(dx, dy);
    if (capture)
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
        const float walkedBefore = g.player.walked;
        const vf::voxel::SolidTest solid = gameSolid(g.player.pos);
        // geometry can arrive around the body (a layer hot-reload): lift it out
        if (!g.player.onTrunk &&
            vf::game::boxBlocked(solid, g.player.pos, g.data.player.radius,
                                 g.data.player.height))
            g.player.unstick(solid, g.data.player);
        if (!g.player.stepClimb(solid, g.data.climbables, in, g.data.player, dt))
            g.player.step(solid, in, g.data.player, dt);
        g.player.pos.x = std::clamp(g.player.pos.x, -kEdgeOfWorld, kEdgeOfWorld);
        g.player.pos.z = std::clamp(g.player.pos.z, -kEdgeOfWorld, kEdgeOfWorld);
        if (g.player.pos.y < kFallenOut) {
            spdlog::warn("game: fell out of the world - back to the start");
            gameReturnToStart();
        }
        if (!m_args.camSet)
            m_camera.pos = g.player.eyePos(g.data.player);
        g.running = in.run && g.player.walked - walkedBefore > 1.2f * g.data.player.walkSpeed * dt;
        gameFootsteps(glm::length(keys.move) > 0.1f, keys.run, walkedBefore, dt);
        gameFindTargets();
        if (useEdge)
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
        if (keys.dig && g.digCooldown <= 0.0f && !g.reloadPending) {
            gameDig();
            g.digCooldown = kDigCooldown;
        }
        g.autosaveIn -= dt;
        if (g.autosaveIn <= 0.0f)
            gameSave();
        gameAdvanceBreath(dt);
        gameAdvanceNeeds(dt);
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
    gameSyncProps();
    gameUpdateHeld(dt);
    gameUpdateAudio(dt);
    gameUpdateTorch();
}


void App::shutdownGame()
{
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
