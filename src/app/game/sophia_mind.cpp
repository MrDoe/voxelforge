// Sophia's mind: what she does when asked, and what she does of her own
// accord. The local model (llama-swap) answers with a sentence and one action
// from game.json `sophia.actions`; this file turns the action into walking,
// working with her tool and bringing the result back, and lets her walk up and
// speak unprompted. Parsing lives in game/sophia_intent.
//
// Env: VF_SOPHIA_TALK=0 stops her speaking on her own. Scripted runs never do;
// VF_TEST_SOPHIA_ORDER=<action> gives one order at the start (tests, captures).
#include "app/app.hpp"

#include "ai/ollama_client.hpp"
#include "audio/clip.hpp"
#include "game/sophia_intent.hpp"
#include "game/walk_path.hpp"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <unistd.h>

namespace vf {
namespace app {
namespace {

using Phase = SophiaMind::Phase;

const vf::game::SophActionDef* actionDef(const vf::game::GameData& d, const std::string& id)
{
    for (const vf::game::SophActionDef& a : d.sophiaActions)
        if (a.id == id)
            return &a;
    return nullptr;
}

bool isJob(const vf::game::SophActionDef* a) { return a && a->hasSpot; }

std::string envOr(const char* name, const char* def)
{
    const char* e = std::getenv(name);
    return e && *e ? e : def;
}

} // namespace

std::vector<std::string> App::sophiaActionIds()
{
    std::vector<std::string> ids;
    for (const vf::game::SophActionDef& a : m_game.data.sophiaActions) {
        bool ok = true;
        for (const std::string& n : a.needs)
            ok = ok && m_game.state.has(n);
        if (ok)
            ids.push_back(a.id);
    }
    return ids;
}

// The instruction that makes the model answer with words and a deed.
std::string App::sophiaMindPrompt()
{
    std::string s = "\n\nAnswer ONLY with one JSON object: {\"say\": \"one or two short "
                    "spoken sentences\", \"action\": \"ID\"}. action is what you now DO, "
                    "one of: none (only talk)";
    for (const std::string& id : sophiaActionIds())
        if (const vf::game::SophActionDef* a = actionDef(m_game.data, id))
            s += "; " + a->id + " (" + a->hint + ")";
    s += ". Use an action only when he asks for it or you have decided to do it now, "
         "and then say so in your sentence. You may refuse, with action none.";
    const SophiaMind& m = m_game.mind;
    if (m.order != "none")
        s += " Right now you are doing: " + m.order + ".";
    return s;
}

void App::sophiaOrder(const std::string& id)
{
    GameRuntime& g = m_game;
    SophiaMind& m = g.mind;
    const vf::game::SophActionDef* a = actionDef(g.data, id);
    if (!a)
        return;
    for (const std::string& n : a->needs)
        if (!g.state.has(n))
            return;
    // what she already carries for him is handed over first
    if (isJob(a) && !g.sophiaPendingLine.empty())
        return;
    g.sophiaFireSit = false; // asked to do something: she leaves her seat
    m.order = a->id;
    m.phase = isJob(a) ? Phase::Going : Phase::Idle;
    m.t = 0.f;
    m.stuck = 0.f;
    m.path.clear();
    m.pathGoal = glm::vec2(1e9f);
    m.best = 1e9f;
    m.lost = 0.f;
    // asked while still sitting on the beach: she gets up
    g.state.flags.insert("stood:" + m_sophiaFile);
    spdlog::info("game: sophia order '{}'", m.order);
}

// Walk her to p along a way searched for her body; true within `arrive` metres.
// Errands and the seat by the fire walk the same way.
bool App::sophiaWalkTo(size_t i, vf::voxel::MicroBehaviour& b, float dt, glm::vec2 p, float arrive)
{
    SophiaMind& m = m_game.mind;
    using Command = vf::voxel::MicroBehaviour::Command;
    const vf::voxel::MicroOccluder& oc = m_microOccluders[i];
    const glm::vec3 centre = 0.5f * (oc.aabbMin + oc.aabbMax) + b.offset;
    const glm::vec2 here(centre.x, centre.z);
    const auto clipNamed = [&](const std::string& name) {
        const vf::voxel::MicroClip* found = nullptr;
        if (i < m_microClips.size())
            for (const auto& c : m_microClips[i])
                if (c->name == name) {
                    found = c.get();
                    break;
                }
        return found;
    };
        const glm::vec2 d = p - here;
        const float len = glm::length(d);
        if (len < arrive)
            return true;
        // seated: up first, the stand clip plays through
        if (b.clip && b.clipActive && b.clip->name == "sit") {
            b.startClip(clipNamed("stand"));
            b.clipReleased = true;
        }
        if (b.clip && b.clipActive && b.clip->name == "stand" &&
            b.clipTime < b.clip->length)
            return false;
        if (m.working) {
            b.startClip(nullptr);
            m.working = false;
        }
        if (b.clip && b.clipActive)
            b.startClip(nullptr);
        // The way there, searched again when the goal has moved or she is held up.
        m.stuck = glm::distance(here, m.last) > 0.5f ? 0.f : m.stuck + dt;
        if (m.stuck == 0.f)
            m.last = here;
        const bool ranOut = !m.path.empty() && m.step >= m.path.size() && m.stuck > 0.6f;
        m.searchWait -= dt;
        // at most one search a second: a goal she cannot reach costs the most
        if (m.searchWait <= 0.f &&
            (glm::distance(p, m.pathGoal) > 1.2f || ranOut || m.stuck > 2.5f)) {
            m.searchWait = 1.f;
            glm::vec3 feet(here.x, terrainTopAt(here.x, here.y), here.y);
            // what is solid, collected tile by tile along the way
            std::map<std::pair<int, int>, vf::voxel::SolidTest> tiles;
            const glm::vec3 body = m_game.player.pos;
            const auto solid = [&](const glm::vec3& q) {
                // he is in the way like anything else: she walks round him
                if (std::abs(q.x - body.x) < 0.3f && std::abs(q.z - body.z) < 0.3f &&
                    q.y > body.y && q.y < body.y + 1.7f)
                    return true;
                const auto tile = std::make_pair(int(std::floor(q.x / 2.f)),
                                                 int(std::floor(q.z / 2.f)));
                auto it = tiles.find(tile);
                if (it == tiles.end())
                {
                    m_solidSkip = int(i);
                    it = tiles
                             .emplace(tile, gameSolid({ 2.f * tile.first + 1.f, feet.y,
                                                        2.f * tile.second + 1.f }))
                             .first;
                    m_solidSkip = -1;
                }
                return it->second(q);
            };
            // the ground she really stands on (sand lies on the terrain)
            float y = std::max(feet.y, 0.4f) + 0.9f;
            while (y > -1.f && !solid({ here.x, y - 0.05f, here.y }))
                y -= 0.05f;
            if (y > -1.f)
                feet.y = y;
            m.path = vf::game::findWalkPath(solid, feet, p, arrive * 0.8f);
            m.step = 0;
            m.pathGoal = p;
            m.stuck = 0.f;
            spdlog::debug("game: sophia finds a way ({} steps, from height {:.2f})", m.path.size(),
                         feet.y);
        }
        m.step = vf::game::nextTurnPoint(m.path, m.step, here);
        // straight for the next turning point: the way there has been checked
        const glm::vec2 to = (m.step < m.path.size() ? m.path[m.step] : p) - here;
        b.command = Command::Walk;
        b.speed = len > 6.f ? 1.8f : 1.2f;
        b.hasHeadingTarget = true;
        b.headingTarget = std::atan2(to.x, to.y);
        if (len < m.best - 0.5f) {
            m.best = len;
            m.lost = 0.f;
        } else
            m.lost += dt;
        return false;
}

// Drive her body for this frame. True while an order owns her feet.
bool App::sophiaMindSteer(size_t i, vf::voxel::MicroBehaviour& b, float dt, bool dialogue)
{
    GameRuntime& g = m_game;
    SophiaMind& m = g.mind;
    using Command = vf::voxel::MicroBehaviour::Command;
    if (m.baseSpeed < 0.f)
        m.baseSpeed = b.speed;
    const vf::voxel::MicroOccluder& oc = m_microOccluders[i];
    const glm::vec3 centre = 0.5f * (oc.aabbMin + oc.aabbMax) + b.offset;
    const glm::vec2 here(centre.x, centre.z);
    const glm::vec2 him(g.player.pos.x, g.player.pos.z);
    const float toHim = glm::length(him - here);
    const auto clipNamed = [&](const std::string& name) {
        const vf::voxel::MicroClip* found = nullptr;
        if (i < m_microClips.size())
            for (const auto& c : m_microClips[i])
                if (c->name == name) {
                    found = c.get();
                    break;
                }
        return found;
    };
    const auto release = [&]() {
        if (m.working) {
            b.startClip(nullptr);
            m.working = false;
        }
    };
    const auto rest = [&](bool done) {
        release();
        b.command = done ? Command::Auto : Command::Stop;
        b.hasHeadingTarget = false;
        b.speed = m.baseSpeed;
        if (done) {
            b.homeOffset = b.offset; // she stays where the errand left her
            m.order = "none";
            m.phase = Phase::Idle;
        }
    };
    // Turn to p. To someone near, the head does it while it can (sophiaStance);
    // `square` turns the whole body, for work at a spot.
    const auto face = [&](glm::vec2 p, bool square = false) {
        const glm::vec2 to = p - here;
        if (glm::length(to) < 1e-3f)
            return;
        m.turning = vf::game::turnsBody(
            std::remainder(std::atan2(to.x, to.y) - b.heading, 6.28318531f), m.turning);
        if (square || m.turning)
            b.converse(to);
    };
    const auto walk = [&](glm::vec2 p, float arrive) {
        return sophiaWalkTo(i, b, dt, p, arrive);
    };

    if (dialogue && m.order != "follow")
        return m.order != "none"; // she finishes what she is saying first

    if (m.order == "none") {
        // calling across to him: a raised hand (only when already on her feet)
        if (m.wave > 0.f) {
            m.wave -= dt;
            if (!m.working && !(b.clip && b.clipActive)) {
                if (const vf::voxel::MicroClip* c = clipNamed("wave")) {
                    b.startClip(c);
                    m.working = true;
                }
            }
            if (m.wave <= 0.f)
                release();
            face(him);
            return true;
        }
        if (m.attention > 0.f) {
            m.attention -= dt;
            face(him);
            if (m.attention <= 0.f)
                rest(true);
            return true;
        }
        return false;
    }
    if (m.order == "come") {
        const glm::vec3 f = m_camera.forward();
        const glm::vec2 ahead =
            glm::length(glm::vec2(f.x, f.z)) > 1e-3f ? glm::normalize(glm::vec2(f.x, f.z))
                                                     : glm::vec2(1.f, 0.f);
        if (walk(him + ahead * 1.4f, 0.8f) || toHim < 1.6f) {
            rest(true);
            m.attention = 12.f;
        } else if (m.lost > 40.f)
            rest(true); // no way to him: she lets it be
    } else if (m.order == "follow" && g.sitting) {
        rest(false);
        return false; // he sat down: the seat by the fire takes over
    } else if (m.order == "follow") {
        if (toHim > 2.6f || (b.command == Command::Walk && toHim > 1.9f))
            walk(him, 1.9f);
        else {
            rest(false);
            face(him);
        }
    } else if (m.order == "stay") {
        rest(false);
        if (toHim < 4.f)
            face(him);
    } else if (m.order == "sit_by_fire") {
        m.order = "none"; // the fire-side seat takes over
        return false;
    } else if (m.order == "kiss") {
        // No kiss interactable any more: the chat (or her own initiative)
        // asks, and sophiaOrder already gated on the needs
        // (done:sophia_hint + love:inlove). Re-check anyway: an order must
        // never outlive the trust it was given under.
        if (!g.state.has("done:sophia_hint") || !g.state.has("love:inlove")) {
            rest(true);
        } else {
            face(him, true);
            if (!g.staging) {
                g.staging = true;
                g.stagingT = g.stagingLen;
                g.stagingFromPos = m_camera.pos;
                g.stagingFromYaw = m_camera.yaw;
                g.stagingFromPitch = m_camera.pitch;
                g.stagingLayerFile = m_sophiaFile;
                g.stagingBehaviour = int(i);
                spdlog::info("game: kiss staging {} s via chat", g.stagingLen);
            }
            rest(true);
        }
    } else if (const vf::game::SophActionDef* a = actionDef(g.data, m.order); isJob(a)) {
        if (m.phase == Phase::Going) {
            if (walk(a->spot, 0.9f)) {
                m.phase = Phase::Working;
                m.t = 0.f;
                m.best = 1e9f; // the way back is a new one
                m.lost = 0.f;
                if (const vf::voxel::MicroClip* c = clipNamed(a->clip)) {
                    b.startClip(c);
                    m.working = true;
                }
            }
        } else if (m.phase == Phase::Working) {
            b.command = Command::Stop;
            b.hasHeadingTarget = false;
            face(a->face, true);
            // her axe is heard where it falls: once a swing, at the stroke
            if (a->clip == "chop" && m.working && b.clip) {
                const float swing = std::max(0.1f, b.clip->length);
                if (std::fmod(m.t, swing) < 0.78f && std::fmod(m.t + dt, swing) >= 0.78f)
                    g.audio.mixer()->playAt(
                        "chop", { glm::vec3(a->face.x, centre.y, a->face.y), 2.f, 30.f });
            }
            m.t += dt;
            if (m.t >= a->seconds) {
                release();
                if (a->fuel > 0.f && g.state.fireBurns())
                    g.state.fireLeft += a->fuel * 60.f * g.data.fire.burnMinutes;
                g.sophiaPendingLine = a->line;
                g.sophiaPendingMsg = a->message;
                g.sophiaPendingItem = a->item;
                g.sophiaPendingWood = a->wood;
                g.sophiaPendingWater = a->water;
                m.phase = Phase::Returning;
                spdlog::info("game: sophia finished '{}'", a->id);
            }
        } else { // Returning: sophiaWorkTick hands it over when she is near
            walk(him, 2.2f);
            if (toHim < 2.4f) {
                rest(false);
                face(him);
            }
            if (g.sophiaPendingLine.empty()) {
                rest(true);
                m.attention = 6.f;
            }
        }
        // a way she cannot find: give it up rather than walk into a wall for good
        if (m.lost > 40.f) {
            spdlog::warn("game: sophia cannot reach the goal of '{}'", m.order);
            gameMessage("Sophia can't find a way there.");
            rest(true);
        }
    } else {
        rest(true);
    }
    return m.order != "none" || m.attention > 0.f;
}

// Standing about like a person, not a grazing animal: upright, arms hanging,
// breathing, a slow shift of weight, and her head turned to him when he is near.
void App::sophiaStance(vf::voxel::MicroBehaviour& b, float dt)
{
    const bool clip = b.clip && b.clipActive;
    // turning on the spot she steps round: a held pose would slide her feet
    const bool walking = (b.command != vf::voxel::MicroBehaviour::Command::Stop &&
                          b.state == vf::voxel::MicroBehaviour::State::Walk) ||
                         std::abs(b.yawVel) > 0.25f;
    b.poseActive = !clip && !walking;
    if (!b.poseActive)
        return;
    SophiaMind& m = m_game.mind;
    m.breath += dt;
    b.poseRot.assign(b.rig.bones.size(), glm::mat3(1.f));
    // the way to him in her own frame: how far the head turns
    const glm::vec3 to = b.dirToLocal(m_game.player.pos - b.toWorld(b.rig.center));
    float look = 0.f;
    if (glm::length(glm::vec2(to.x, to.z)) < 6.f)
        look = std::clamp(glm::degrees(std::atan2(to.x, to.z)), -46.f, 46.f);
    m.look += (look - m.look) * std::min(1.f, dt * 2.5f);
    for (size_t k = 0; k < b.rig.bones.size(); ++k) {
        const std::string& n = b.rig.bones[k].name;
        const float side = b.rig.bones[k].a.x < b.rig.center.x ? -1.f : 1.f; // -1: her right
        glm::vec3 deg(0.f);
        if (n.rfind("upperarm", 0) == 0)
            deg = { 1.2f * std::sin(m.breath * 1.7f), 0.f, -13.f * side };
        else if (n.rfind("forearm", 0) == 0)
            deg = { -7.f, 0.f, -3.f * side };
        else if (n == "chest")
            deg = { 1.3f * std::sin(m.breath * 1.7f), 0.f, 0.f };
        else if (n == "spine")
            deg = { 0.f, 0.f, 1.6f * std::sin(m.breath * 0.37f) };
        else if (n == "neck")
            deg = { 0.f, m.look * 0.4f, 0.f };
        else if (n == "head")
            deg = { 2.f * std::sin(m.breath * 0.53f), m.look * 0.6f,
                    -1.6f * std::sin(m.breath * 0.37f) };
        else
            continue;
        b.poseRot[k] = vf::voxel::boneEulerMatrix(deg);
    }
}

// Ask the model off-thread; the answer (and her voice) lands in the mailbox.
void App::sophiaThink(const std::string& system, const std::string& user)
{
    GameRuntime& g = m_game;
    SophiaMind& m = g.mind;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lk(m.mtx);
        if (m.busy)
            return;
        m.busy = true;
        m.ready = false;
        gen = m.gen;
    }
    if (m.thread.joinable())
        m.thread.join();
    const std::vector<std::string> known = sophiaActionIds();
    m.thread = std::thread([this, system, user, known, gen]() {
        SophiaMind& mm = m_game.mind;
        vf::ai::OllamaClient client(envOr("VF_LLM_URL", "http://127.0.0.1:8080/v1"),
                                    envOr("VF_LLM_MODEL", "gemma-4-12b-uncensored"), 30000);
        client.setBearer(envOr("VF_LLM_KEY", "sk-llama-local"));
        const vf::ai::ChatResult res = client.chat({ { "user", user } }, system, false);
        vf::game::SophReply r;
        std::string wav, err;
        if (res.ok)
            r = vf::game::parseSophiaReply(res.content, known);
        else
            spdlog::warn("game: sophia is lost in thought ({})", res.error);
        if (r.say.size() > 300)
            r.say.resize(r.say.find_last_of(' ', 300));
        if (!r.say.empty() &&
            !sophiaSynthesize(r.say, "own", wav, err, [this] { return m_game.mind.quit.load(); }))
            spdlog::warn("game: sophia's voice: {}", err);
        std::lock_guard<std::mutex> lk(mm.mtx);
        mm.say = r.say;
        mm.action = r.action;
        mm.wav = wav;
        mm.ready = gen == mm.gen; // an answer for a game that is gone is dropped
        mm.busy = false;
    });
}

void App::sophiaUtter(const std::string& say, const std::string& wav)
{
    GameRuntime& g = m_game;
    g.chatLog.push_back({ "Sophia", say });
    g.mind.said.push_back(say);
    if (g.mind.said.size() > 6)
        g.mind.said.erase(g.mind.said.begin());
    gameMessage("Sophia: " + say);
    // once: how to answer her
    if (!g.mind.toldHowToAnswer && g.state.has("done:sophia_talk")) {
        g.mind.toldHowToAnswer = true;
        gameMessage("(Look at her close by and press E to answer.)");
    }
    if (m_sophiaMicro >= 0 && m_sophiaMicro < int(m_microBehaviours.size()) &&
        g.mind.order == "none") {
        const vf::voxel::MicroBehaviour& b = m_microBehaviours[size_t(m_sophiaMicro)];
        const float apart = glm::length(g.player.pos - b.toWorld(b.rig.center));
        if (apart > 3.f && !(b.clip && b.clipActive))
            g.mind.wave = 2.4f;
    }
    spdlog::info("game: sophia says of her own accord: {}", say);
    vf::audio::Clip clip;
    std::string err;
    if (!wav.empty() && vf::audio::decodeClip(wav, 1, clip, err)) {
        g.audio.mixer()->define("voice:sophia_own", { std::move(clip) });
        gameSpeak("sophia_own");
    }
}

void App::sophiaMindTick(float dt)
{
    GameRuntime& g = m_game;
    SophiaMind& m = g.mind;
    if (m_sophiaMicro < 0 || m_sophiaMicro >= int(m_microBehaviours.size()) ||
        m_sophiaMicro >= int(m_microOccluders.size()))
        return;
    static const char* testOrder = std::getenv("VF_TEST_SOPHIA_ORDER");
    if (testOrder && !m.testGiven) {
        m.testGiven = true;
        sophiaOrder(testOrder);
    }
    const vf::voxel::MicroBehaviour& b = m_microBehaviours[size_t(m_sophiaMicro)];
    const vf::voxel::MicroOccluder& oc = m_microOccluders[size_t(m_sophiaMicro)];
    const glm::vec3 her = 0.5f * (oc.aabbMin + oc.aabbMax) + b.renderOffset();
    const float dist = glm::length(g.player.pos - her);

    // She stays where she sits until he gets up: then she does too.
    if (g.state.has("done:sophia_talk") && !g.sitting && !g.state.has("stood:" + m_sophiaFile) &&
        g.audio.mixer()->speaking().empty()) {
        g.state.flags.insert("stood:" + m_sophiaFile);
        gameSave();
    }
    // The first talk changes everything between them: a call still on its way
    // ("hey, over there") is out of date once he has answered it.
    if (const bool talked = g.state.has("done:sophia_talk"); talked != m.talked) {
        m.talked = talked;
        std::lock_guard<std::mutex> lk(m.mtx);
        ++m.gen;
        m.ready = false;
        m.pendingSay.clear();
        m.talkIn = 25.f;
    }

    // an answer of her own arrived
    bool arrived = false;
    std::string say, action, wav;
    {
        std::lock_guard<std::mutex> lk(m.mtx);
        if (m.ready) {
            m.ready = false;
            arrived = true;
            say = m.say;
            action = m.action;
            wav = m.wav;
        }
    }
    // the same sentence twice is worse than silence
    if (arrived && std::find(m.said.begin(), m.said.end(), say) != m.said.end())
        say.clear();
    // rooting herself to the spot is only ever done when asked
    if (action == "stay" || g.sitting) // seated with him, she stays put
        action = "none";
    const bool keeping = m.order == "stay" || m.order == "follow"; // his standing wish
    if (arrived && !g.chatting) {
        if (action != "none")
            sophiaOrder(action);
        if (!say.empty()) {
            // far off and only talking: she comes to him first
            if (dist > 3.8f && g.state.has("done:sophia_talk") && !keeping &&
                (action == "none" || action == "come")) {
                sophiaOrder("come");
                m.pendingSay = say;
                m.pendingWav = wav;
                m.pendingAge = 0.f;
            } else
                sophiaUtter(say, wav);
        }
    }
    if (!m.pendingSay.empty()) {
        m.pendingAge += dt;
        if (dist < 3.8f || m.pendingAge > 30.f) {
            sophiaUtter(m.pendingSay, m.pendingWav);
            m.pendingSay.clear();
        }
    }

    // he has been gone a while: she comes to find him, then speaks
    static const bool mute = [] {
        const char* e = std::getenv("VF_SOPHIA_TALK");
        return e && e[0] == '0';
    }();
    static const bool forced = std::getenv("VF_TEST_SOPHIA_MIND") != nullptr;
    const bool own = !mute && (!g.scripted || forced);
    if (own && g.state.has("done:sophia_talk") && !g.chatting && !g.sitting &&
        m.order == "none" && dist > g.data.sophiaTalkNear && dist < 3.f * g.data.sophiaTalkNear &&
        !g.player.inWater) {
        m.away += dt;
        if (m.away > g.data.sophiaTalkMax) {
            m.away = 0.f;
            m.talkIn = 2.f;
            spdlog::info("game: sophia goes looking for him");
            sophiaOrder("come");
        }
    } else
        m.away = 0.f;

    // the urge to say something
    if (!own || g.data.sophiaChat.system.empty())
        return;
    // side by side - on the sand or at the fire - there is more to say
    const bool together =
        dist < 4.f && (g.sitting || (g.data.fire.enabled && g.state.fireBurns() &&
                                     glm::distance(her, g.data.fire.pos) < 3.5f));
    if (together)
        m.talkIn = std::min(m.talkIn, g.data.sophiaSeatedMax);
    // (waiting or walking with him is no reason to fall silent)
    const bool busyNow = m.order != "none" && m.order != "stay" && m.order != "follow";
    if (g.chatting || dist > g.data.sophiaTalkNear || busyNow ||
        !m.pendingSay.empty() || !g.sophiaPendingLine.empty() ||
        !g.audio.mixer()->speaking().empty())
        return;
    m.talkIn -= dt;
    if (m.talkIn > 0.f)
        return;
    m.seed = m.seed * 1664525u + 1013904223u;
    const float lo = together ? g.data.sophiaSeatedMin : g.data.sophiaTalkMin;
    const float hi = together ? g.data.sophiaSeatedMax : g.data.sophiaTalkMax;
    m.talkIn = lo + (hi - lo) * (float(m.seed >> 8) / 16777216.f);
    const std::vector<std::string>& moods =
        together && !g.data.sophiaSeatedMoods.empty() ? g.data.sophiaSeatedMoods
                                                      : g.data.sophiaMoods;
    std::string system = g.data.sophiaChat.system + "\n\nCurrent situation: " + sophiaSteerState();
    system += " You are " + std::to_string(int(dist)) + " metres from him.";
    if (g.sitting)
        system += " He is sitting by the fire.";
    if (!g.state.has("done:sophia_talk"))
        system += " You are hurt, sitting on the beach, and he has not spoken with you yet: "
                  "call him over in a few words. Use action none.";
    else
        system += " He has not said anything. Decide for yourself what is on your mind: a "
                  "worry, a question, a memory, something you want to do together, or a job "
                  "that is needed (start it with its action). You want to be in contact "
                  "with him. Say \"\" if it is better to stay quiet.";
    if (g.state.has("done:sophia_talk") && !moods.empty())
        system += " On your mind this time: " + moods[(m.seed >> 4) % moods.size()] + ".";
    if (together)
        system += " You two are sitting side by side and have time: talk, start no work, "
                  "stay where you are (action none).";
    if (!m.said.empty()) {
        system += " Do not repeat what you already said:";
        for (const std::string& s : m.said)
            system += " \"" + s + "\"";
    }
    system += sophiaMindPrompt();
    sophiaThink(system, "(Nobody has spoken. It is your move.)");
}

// A new or a loaded game: whatever she was doing or about to say belongs to
// the old one.
void App::sophiaMindReset()
{
    GameRuntime& g = m_game;
    SophiaMind& m = g.mind;
    {
        std::lock_guard<std::mutex> lk(m.mtx);
        ++m.gen;
        m.ready = false;
    }
    m.order = "none";
    m.phase = Phase::Idle;
    m.working = false;
    m.attention = m.wave = 0.f;
    m.talkIn = 25.f;
    m.said.clear();
    m.pendingSay.clear();
    m.talked = false;
    m.path.clear();
    m.pathGoal = glm::vec2(1e9f);
    g.sophiaPendingLine.clear();
    g.sophiaPendingMsg.clear();
    g.sophiaPendingItem.clear();
    g.sophiaPendingWood = 0;
    g.sophiaPendingWater = false;
    g.chatLog.clear();
}

void App::sophiaMindStop()
{
    SophiaMind& m = m_game.mind;
    m.quit = true;
    if (m.thread.joinable())
        m.thread.join();
}

} // namespace app
} // namespace vf
