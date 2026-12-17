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

// VF_TRACE_NAV=1 prints route search/adoption decisions (debugging stalls).
static const bool navTrace = [] {
    const char* e = std::getenv("VF_TRACE_NAV");
    return e && e[0] != '0';
}();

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
    m.step = 0;
    m.stepFrom = glm::vec2(0.f);
    m.pathGoal = glm::vec2(1e9f);
    m.pathReached = false;
    m.pathMetric = 1e9f;
    m.pathBlocked = false;
    m.navStepUp = 0.45f;
    m.avoidHold = 0.f;
    m.avoidSide = 0.f;
    m.best = 1e9f;
    m.lost = 0.f;
    m.doorWait = 0.f;
    m.doorCooldown = 0.f;
    m.doorGoal = glm::vec2(1e9f);
    m.doorIndex = -1;
    m.progPos = glm::vec3(1e9f);
    m.progClock = 0.f;
    m.detourGoal = glm::vec2(1e9f);
    m.detourCooldown = 0.f;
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
    // This function owns her heading while it runs. The generic animal
    // obstacle scan is disabled for her (it would fight this controller);
    // movement still refuses a blocked step and sets `pathBlocked`.
    m.navDriving = true;
    m.navWantWalk = false;
    const bool blockedLast = m.pathBlocked;
    m.pathBlocked = false;
    m.avoidHold = std::max(0.f, m.avoidHold - dt);
    if (m.avoidHold <= 0.f)
        m.avoidSide = 0.f;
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
        // Sub-goals first: a shut door's step, or a sidestep around an
        // obstacle she stalls at (progress monitor below).
        const bool toDoor = m.doorGoal.x < 1e8f;
        const bool toDetour = !toDoor && m.detourGoal.x < 1e8f;
        const glm::vec2 wp = toDoor ? m.doorGoal : toDetour ? m.detourGoal : p;
        const float warrive = toDoor ? 1.6f : toDetour ? 0.45f : arrive;
        const glm::vec2 d = wp - here;
        const float len = glm::length(d);
        // Her feet height and the goal's: "arrived" in plan view under a loft
        // floor is not arrived — the way up the stairs is the way there.
        const glm::vec2 him(m_game.player.pos.x, m_game.player.pos.z);
        float goalY = glm::distance(wp, him) < 2.f
                          ? m_game.player.pos.y
                          : terrainTopAt(wp.x, wp.y);
        const float feetY = b.pivot.y + b.renderOffset().y;
        if (toDoor || toDetour) {
            const float s = supportTopAt(wp.x, wp.y, feetY, int(i));
            if (s > -1e8f)
                goalY = s;
        }
        if (len < warrive && std::abs(feetY - goalY) <= (toDoor ? 1.0f : 0.6f)) {
            if (toDetour) {
                // Sidestep reached: the obstacle is now beside her, not in
                // front — search the real goal again from here.
                m.detourGoal = glm::vec2(1e9f);
                m.path.clear();
                m.pathGoal = glm::vec2(1e9f);
                m.searchWait = 0.f;
                m.stuck = 0.f;
                m.lost = 0.f;
                m.progPos = glm::vec3(1e9f);
                return false;
            }
            if (!toDoor)
                return true;
            // At the step: open it (unless he opened it first), ask him along.
            const int door = m.doorIndex;
            m.doorGoal = glm::vec2(1e9f);
            m.doorIndex = -1;
            m.path.clear();
            m.pathGoal = glm::vec2(1e9f);
            m.searchWait = 0.f;
            m.lost = 0.f;
            if (door >= 0 && size_t(door) < m_microBehaviours.size() &&
                m_microBehaviours[size_t(door)].active &&
                m_microBehaviours[size_t(door)].kind ==
                    vf::voxel::MicroBehaviour::Kind::Hinge &&
                !m_microBehaviours[size_t(door)].open) {
                toggleDoor(door);
                m.doorCooldown = 4.f;
                // Already beyond the leaf (he is inside, she outside — or
                // the reverse): she opened it for herself, no invitation
                // to wait out. Sides of the leaf plane (its thin axis).
                bool beyond = false;
                {
                    glm::vec3 blo, bhi;
                    if (microWorldBounds(size_t(door), blo, bhi)) {
                        const float ex = bhi.x - blo.x, ez = bhi.z - blo.z;
                        if (ez < ex)
                            beyond = (here.y - 0.5f * (blo.z + bhi.z)) *
                                         (him.y - 0.5f * (blo.z + bhi.z)) < 0.f;
                        else
                            beyond = (here.x - 0.5f * (blo.x + bhi.x)) *
                                         (him.x - 0.5f * (blo.x + bhi.x)) < 0.f;
                    }
                }
                if (!beyond) {
                    m.doorWait = 10.f;
                    sophiaUtter("Come with me — through here.", "");
                    b.converse(him - here, 3.f);
                } else {
                    // He is already beyond the leaf: no invitation to wait
                    // out, but let the swing finish before searching through
                    // (a mid-swing leaf blocks the disc checks).
                    m.doorWait = 1.6f;
                }
                spdlog::info("game: sophia opens a door herself");
            }
            b.command = Command::Stop;
            return false;
        }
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
        if (b.clip && b.clipActive &&
            !(m.doorWait > 0.f && b.clip->name == "wave"))
            b.startClip(nullptr);
        // The invitation after opening a door herself: stand at the step and
        // ask him along, but only wait so long — an order must not hang on
        // him dawdling a lifetime away. Near enough (or timed out): through.
        m.doorCooldown = std::max(0.f, m.doorCooldown - dt);
        if (m.doorWait > 0.f) {
            m.doorWait -= dt;
            const float apart = glm::length(m_game.player.pos - centre);
            if (apart < 3.f || m.doorWait <= 0.f) {
                m.doorWait = 0.f;
                m.path.clear();
                m.pathGoal = glm::vec2(1e9f);
                m.searchWait = 0.f;
                m.lost = 0.f;
                m.stuck = 0.f;
            } else {
                m.lost = 0.f; // waiting on purpose is not being lost
                // too far to hear: beckon him over while she waits
                if (apart > 3.5f && !(b.clip && b.clipActive)) {
                    if (const vf::voxel::MicroClip* w = clipNamed("wave")) {
                        b.startClip(w);
                        spdlog::info("game: sophia waves him through");
                    }
                }
                b.command = Command::Stop;
                b.hasHeadingTarget = true;
                b.headingTarget = std::atan2(him.x - here.x, him.y - here.y);
                return false;
            }
        }
        // PROGRESS MONITOR. On a searched way she can still end up facing
        // an obstacle the disc checks missed (a threshold, a leaf edge, a
        // stone the string-pulled segment grazes): the step is refused or
        // withdrawn every frame and she jitters in place while the
        // re-search (stuck > 2.5 s below) hands back the same way. Measure
        // her actual displacement: under 0.35 m in a 3 s window while meant
        // to be walking => sidestep sub-goal around the obstacle at a
        // distance, then a fresh search from there. Inviting at a door and
        // doorstep/detour sub-goals are not stalls.
        m.detourCooldown = std::max(0.f, m.detourCooldown - dt);
        // One sidestep search, shared by the progress monitor and the
        // path-exhausted give-up below: candidates around her at a distance,
        // scored by forwardness, each probed for support + body room along
        // the way and at the point itself.
        const auto tryDetour = [&]() -> bool {
            const glm::vec2 fwd = len > 1e-4f ? d / len : glm::vec2(1.f, 0.f);
            m_solidSkip = int(i);
            const vf::voxel::SolidTest solidAt = gameSolid(centre);
            m_solidSkip = -1;
            glm::vec2 bestPt { 0.f };
            float bestScore = -1e9f;
            const float angs[4] = { -0.96f, 0.96f, -1.57f, 1.57f };
            const float dists[2] = { 1.5f, 1.1f };
            for (float ang : angs) {
                const float ca = std::cos(ang), sa = std::sin(ang);
                const glm::vec2 dir(fwd.x * ca - fwd.y * sa, fwd.x * sa + fwd.y * ca);
                for (float dist : dists) {
                    const glm::vec2 cand = here + dir * dist;
                    const float sup = supportTopAt(cand.x, cand.y, feetY, int(i));
                    if (sup <= -1e8f || std::abs(sup - feetY) > 0.75f)
                        continue;
                    bool freeNow = true;
                    for (float t = 0.25f; t <= 1.f && freeNow; t += 0.25f) {
                        const glm::vec2 q = glm::mix(here, cand, t);
                        for (float h : { 0.25f, 0.9f, 1.5f })
                            freeNow = freeNow && !solidAt({ q.x, sup + h, q.y });
                    }
                    for (float a = 0.f; a < 6.2832f && freeNow; a += 0.7854f)
                        for (float h : { 0.9f, 1.5f })
                            freeNow = freeNow &&
                                      !solidAt({ cand.x + std::cos(a) * 0.26f,
                                                 sup + h,
                                                 cand.y + std::sin(a) * 0.26f });
                    if (!freeNow)
                        continue;
                    const float score = glm::dot(dir, fwd) - 0.15f * dist;
                    if (score > bestScore) {
                        bestScore = score;
                        bestPt = cand;
                    }
                }
            }
            if (bestScore <= -1e8f) {
                spdlog::debug("game: sophia detour search found no sidestep");
                m.detourCooldown = 3.f;
                return false;
            }
            m.detourGoal = bestPt;
            m.path.clear();
            m.pathGoal = glm::vec2(1e9f);
            m.searchWait = 0.f;
            m.detourCooldown = 6.f;
            spdlog::info("game: sophia sidesteps an obstacle she stalls at");
            return true;
        };
        if (m.progPos.x > 1e8f) {
            m.progPos = centre;
            m.progClock = 0.f;
        }
        m.progClock += dt;
        if (m.progClock >= 3.f) {
            const float disp = glm::length(centre - m.progPos);
            m.progPos = centre;
            m.progClock = 0.f;
            // A doorstep approach can stall against porch/garden geometry
            // just as the main way can; allow the same recovery (cancel the
            // door sub-goal first so the sidestep is actually followed).
            if (!toDetour && disp < 0.35f &&
                len > warrive * (toDoor ? 1.25f : 2.f) &&
                m.detourCooldown <= 0.f) {
                if (toDoor) {
                    m.doorGoal = glm::vec2(1e9f);
                    m.doorIndex = -1;
                }
                if (!tryDetour()) { // no sidestep found: at least search afresh
                    m.path.clear();
                    m.pathGoal = glm::vec2(1e9f);
                    m.searchWait = 0.f;
                }
                return false;
            }
        }
        // The way there, searched again when the goal has moved or she is held up.
        m.stuck = glm::distance(here, m.last) > 0.5f ? 0.f : m.stuck + dt;
        if (m.stuck == 0.f)
            m.last = here;
        // A refused movement step is a stronger signal than the 3 s rolling
        // displacement window: trigger a fresh search soon, not after the
        // stuck timer has run out (the follower also steers around it).
        if (blockedLast) {
            m.stuck = std::max(m.stuck, 2.6f);
            m.searchWait = std::min(m.searchWait, 0.15f);
        }
        const bool ranOut = !m.path.empty() &&
                            m.step >= m.path.size() &&
                            (m.stuck > 0.6f || std::abs(feetY - m.pathFromY) > 1.f);
        m.searchWait -= dt;
        // at most one search a second: a goal she cannot reach costs the most
        if (m.searchWait <= 0.f &&
            (glm::distance(wp, m.pathGoal) > 1.2f || ranOut || m.stuck > 2.5f)) {
            m.searchWait = 1.f;
            // The search starts at the height her feet ACTUALLY stand on
            // (support clamp / stairs / floors), not the terrain voxel
            // staircase top above the smooth heightfield: the staircase top
            // is up to 0.1 m higher, and using it let the planner climb a
            // fine-rule 0.55 step that the collision band (measured from her
            // real feet) refused. While a stand clip is finishing the clip
            // body pose can still sit below the ground, so clamp up to the
            // current support surface.
            float startY = feetY;
            const float supHere = supportTopAt(here.x, here.y, feetY, int(i));
            if (supHere > -1e8f && supHere > startY)
                startY = supHere;
            glm::vec3 feet(here.x, startY, here.y);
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
            // A goal floors away needs finer footing than the default grid:
            // the barn's upper flight rises 0.25 m per 0.2 m tread, which is
            // 0.625 m per default 0.5 m cell — more than stepUp allows, so
            // the coarse search can never climb it no matter the budget.
            vf::game::WalkRules rules;
            if (std::abs(goalY - feet.y) > 1.f) {
                rules.cell = 0.25f;
                rules.stepUp = 0.55f;
                rules.maxCells = 16000;
            }
            // Keep the last good way: a re-search that comes back worse
            // (budget spent on a moved goal, a phase-unlucky doorway) must
            // not replace a working route with an empty/shorter one — that
            // hand-off is where doorway stalls and jitter came from. A
            // complete plan wins over a partial one; otherwise adopt only
            // when its end is genuinely closer on the height-aware metric.
            vf::game::WalkPlan plan =
                vf::game::planWalkPath(solid, feet, wp, warrive * 0.8f, goalY, rules);
            const auto viaMetric = [&](const std::vector<glm::vec2>& pth, float fromY) {
                if (pth.empty())
                    return 1e9f;
                const glm::vec2& bk = pth.back();
                float g = supportTopAt(bk.x, bk.y, fromY, int(i));
                if (g <= -1e8f)
                    g = terrainTopAt(bk.x, bk.y);
                float m = glm::distance(bk, wp);
                if (goalY == goalY && g > -1e8f)
                    m += std::abs(g - goalY);
                return m;
            };
            const size_t plannedPoints = plan.points.size();
            bool adopted = false;
            if (plan.alreadyThere) {
                // Within reach at the goal's height: the direct step is all
                // that is left (the last metre onto a seat or beside him).
                m.path.clear();
                m.step = 0;
                m.stepFrom = here;
                m.pathReached = true;
                m.pathMetric = 0.f;
                m.navStepUp = rules.stepUp;
                adopted = true;
            } else if (!plan.points.empty()) {
                const float newMetric = viaMetric(plan.points, feet.y);
                const float oldMetric = viaMetric(m.path, m.pathFromY);
                const bool oldSpent = m.path.empty() || m.step >= m.path.size();
                const bool completes = plan.reached && !m.pathReached;
                const bool closer = newMetric < oldMetric - 0.05f;
                const bool goalMoved = plan.reached && m.pathReached &&
                                       glm::distance(wp, m.pathGoal) > 1.2f &&
                                       newMetric < oldMetric - 0.05f;
                // A refused step means the kept route no longer starts
                // cleanly from where she is: a complete plan from HERE
                // supersedes it even when its endpoint metric is equal.
                const bool blockedFresh = blockedLast && plan.reached;
                if (oldSpent || completes || closer || goalMoved || blockedFresh) {
                    m.path = std::move(plan.points);
                    m.step = 0;
                    m.stepFrom = here;
                    m.pathFromY = feet.y;
                    m.pathReached = plan.reached;
                    m.pathMetric = plan.metric;
                    m.navStepUp = rules.stepUp;
                    adopted = true;
                }
            }
            if (navTrace)
                spdlog::info("nav: search at ({:.2f},{:.2f},{:.2f}) -> goal ({:.2f},{:.2f}) "
                             "planned={} reached={} metric={:.2f} adopted={} path={} step={} "
                             "blockedLast={}",
                             here.x, feet.y, here.y, wp.x, wp.y, plannedPoints,
                             plan.reached, plan.metric, adopted, m.path.size(), m.step,
                             blockedLast);
            m.pathGoal = wp;
            m.stuck = 0.f;
            spdlog::debug("game: sophia finds a way ({} steps, from height {:.2f}, reached {})",
                         m.path.size(), feet.y, m.pathReached);
        }
        {
            const size_t next = vf::game::nextTurnPoint(m.path, m.step, here);
            if (next != m.step) {
                m.step = next;
                if (m.step > 0 && m.step <= m.path.size())
                    m.stepFrom = m.path[m.step - 1];
            }
        }
        // No way to the goal and a shut door somewhere near: go and open it
        // herself (sub-goal at its step, handled at the top). Only on an
        // errand — never while merely wandering — and not in a flap of
        // toggles: one door, swing, invite, then on.
        const bool noWay = m.path.empty() ||
                           (m.step >= m.path.size() && len > warrive * 2.5f);
        if (!toDoor && noWay && m.doorCooldown <= 0.f && m.doorWait <= 0.f) {
            int door = -1;
            float bestD = 1e9f;
            glm::vec2 stepPt { 0.f };
            for (size_t k = 0; k < m_microBehaviours.size(); ++k) {
                const auto& hb = m_microBehaviours[k];
                if (!hb.active || hb.kind != vf::voxel::MicroBehaviour::Kind::Hinge ||
                    hb.open)
                    continue;
                glm::vec3 lo, hi;
                if (!microWorldBounds(k, lo, hi))
                    continue;
                if (feetY > hi.y + 0.5f || feetY + 1.8f < lo.y)
                    continue; // a door on another floor is not hers to open here
                const glm::vec2 c(0.5f * (lo.x + hi.x), 0.5f * (lo.z + hi.z));
                const float dist = glm::distance(here, c);
                if (dist < bestD) {
                    // The step is on the door's EXTERIOR face, not merely
                    // outside the leaf AABB: clamping to the box corner put
                    // it INSIDE the cottage for a southeast approach, so
                    // reaching it depended on slipping through a window.
                    // A door opens outward, so rotate the leaf's centre
                    // about its hinge by openAngle: the perpendicular
                    // component of that swing is the exterior normal.
                    glm::vec2 tangent = c - hb.hinge;
                    if (glm::length(tangent) < 1e-3f)
                        tangent = glm::vec2(hi.x - lo.x >= hi.z - lo.z ? 1.f : 0.f,
                                            hi.x - lo.x >= hi.z - lo.z ? 0.f : 1.f);
                    tangent = glm::normalize(tangent);
                    const float ca = std::cos(hb.openAngle), sa = std::sin(hb.openAngle);
                    const glm::vec2 ct = c - hb.hinge;
                    const glm::vec2 openT(ca * ct.x + sa * ct.y, -sa * ct.x + ca * ct.y);
                    glm::vec2 normal = (openT - ct) - tangent *
                                                           glm::dot(openT - ct, tangent);
                    if (glm::length(normal) > 1e-4f) {
                        normal = glm::normalize(normal);
                        const float dx = hi.x - lo.x, dz = hi.z - lo.z;
                        const float halfT = 0.5f * (std::abs(tangent.x) * dx +
                                                    std::abs(tangent.y) * dz);
                        const float halfN = 0.5f * (std::abs(normal.x) * dx +
                                                    std::abs(normal.y) * dz);
                        const float along = glm::clamp(
                            glm::dot(here - c, tangent), -(halfT + 0.35f), halfT + 0.35f);
                        stepPt = c + tangent * along + normal * (halfN + 0.9f);
                    } else {
                        // degenerate config: stay outside the leaf box on
                        // the near side
                        const float ex = 0.5f * (hi.x - lo.x) + 0.7f;
                        const float ez = 0.5f * (hi.z - lo.z) + 0.7f;
                        stepPt = glm::vec2(glm::clamp(here.x, c.x - ex, c.x + ex),
                                           glm::clamp(here.y, c.y - ez, c.y + ez));
                    }
                    bestD = dist;
                    door = int(k);
                }
            }
            if (door >= 0 && bestD < 15.f) {
                // The step can still land tight against a wall corner or in
                // a planter: pull it back toward her until support, body
                // clearance and point-solid checks all pass.
                m_solidSkip = int(i);
                const vf::voxel::SolidTest solidAt = gameSolid(centre);
                m_solidSkip = -1;
                for (int t = 0; t < 4; ++t) {
                    const float sup = supportTopAt(stepPt.x, stepPt.y, feetY, int(i));
                    bool ok = sup > -1e8f && !solidAt({ stepPt.x, sup + 0.9f, stepPt.y });
                    if (ok) {
                        glm::vec3 off = b.offset;
                        off.x += stepPt.x - here.x;
                        off.z += stepPt.y - here.y;
                        off.y += sup - feetY;
                        ok = !sophiaFootprintBlocked(int(i), off, m.navStepUp, nullptr);
                    }
                    if (ok)
                        break;
                    stepPt = glm::mix(stepPt, here, 0.35f);
                }
                m.detourGoal = glm::vec2(1e9f);
                m.doorGoal = stepPt;
                m.doorIndex = door;
                m.path.clear();
                m.pathGoal = glm::vec2(1e9f);
                m.searchWait = 0.f;
                m.lost = 0.f;
                spdlog::info("game: sophia goes to open a door herself");
                return false;
            }
        }
        // Path exhausted: she is at the nearest reachable point. Only push
        // straight at the goal from here when it is close on the SAME floor
        // (the last step onto a seat); far away — or a floor away, where the
        // straight push would slide her down the next flight — she stops.
        if (m.step >= m.path.size() && !m.path.empty() &&
            glm::distance(here, m.path.back()) < 0.45f &&
            (len > warrive * 2.5f || std::abs(feetY - goalY) > 1.f)) {
            // Before giving up at the barrier: one sidestep around whatever
            // she is stuck at, then search again from beside it. Only when
            // she is genuinely FAR: plan-close at the goal on the wrong
            // floor (unreachable loft) she stands there — sidestepping
            // would walk her away from the arrival spot (measured: cottage
            // loft-spawn ping-pong out through the east wall).
            if (!toDoor && !toDetour && len > warrive * 2.5f &&
                m.detourCooldown <= 0.f && tryDetour())
                return false;
            m.doorGoal = glm::vec2(1e9f);
            m.doorIndex = -1;
            m.detourGoal = glm::vec2(1e9f);
            return true;
        }
        if (m.path.empty() && len > warrive * 2.5f && m.lost > 6.f) {
            m.doorGoal = glm::vec2(1e9f);
            m.doorIndex = -1;
            m.detourGoal = glm::vec2(1e9f);
            return true; // searched, no way at all: stop at the barrier
        }
        if (toDoor && m.path.empty() && m.lost > 6.f) {
            // The step itself proved unreachable: give up the door rather
            // than push into the corner until the order's lost-timer does.
            m.doorGoal = glm::vec2(1e9f);
            m.doorIndex = -1;
            return true;
        }
        // No way at her height (searched from this floor already, or none at
        // all): stand rather than push straight across a floor boundary —
        // the straight line here slides down the next flight instead.
        if ((m.path.empty() || m.step >= m.path.size()) &&
            std::abs(feetY - goalY) > 1.f && std::abs(feetY - m.pathFromY) <= 1.f) {
            b.command = Command::Stop;
            return false;
        }
        // He is standing in her way: wait, don't walk through him. (The
        // searched way avoids where he stood at search time; a player who
        // steps into the path afterwards is yielded to, briefly.)
        if (len > warrive && glm::distance(here, him) < 0.6f &&
            std::abs(feetY - m_game.player.pos.y) < 1.4f) {
            b.command = Command::Stop;
            return false;
        }
        // Route tracking: project onto the CURRENT segment and aim a short
        // lookahead ahead along that segment only (never across a bend).
        // Off the line by more than a narrow corridor, aim straight back at
        // the projection: the route is only validated for a 0.22 m body, so
        // letting tracking lag 0.4 m off it walks through unvalidated space.
        glm::vec2 to = wp - here;
        float crossTrack = 0.f;
        float cornerDist = 1e9f;
        if (m.step < m.path.size()) {
            const float look = glm::clamp(0.55f + 0.35f * b.speed, 0.7f, 1.35f);
            const vf::game::WalkFollow f =
                vf::game::followWalkPath(m.path, m.step, m.stepFrom, here, look);
            crossTrack = f.crossTrack;
            cornerDist = f.cornerDistance;
            to = f.aim - here;
            if (crossTrack > 0.12f) {
                const glm::vec2 rejoin = f.projected - here;
                if (glm::length(rejoin) > 0.05f)
                    to = rejoin;
            }
        }
        b.command = Command::Walk;
        m.navWantWalk = true;
        // Pace, smoothed: an instant 1.8<->1.2 switch pops the stride, and
        // arriving at full stride reads as gliding into him. Ease in on
        // approach, ease around turns and on steep support (stairs).
        float want = len > 6.f ? 1.8f : 1.2f;
        if (len < 3.f) {
            const float t = len / 3.f;
            want *= 0.45f + 0.55f * t * t;
        }
        if (m.step < m.path.size() && cornerDist < 1.2f)
            want = std::min(want, 0.7f);
        if (crossTrack > 0.30f)
            want = std::min(want, 0.85f);
        {
            const glm::vec2 fwd = glm::length(to) > 1e-4f
                                      ? glm::normalize(to)
                                      : glm::vec2(1.f, 0.f);
            const float sAhead = supportTopAt(here.x + fwd.x * 0.5f,
                                              here.y + fwd.y * 0.5f, feetY, int(i));
            const float sHere = supportTopAt(here.x, here.y, feetY, int(i));
            if (sAhead > -1e8f && sHere > -1e8f && std::abs(sAhead - sHere) > 0.18f)
                want = std::min(want, 0.85f);
        }
        const glm::vec2 wantDir = glm::length(to) > 1e-4f
                                      ? glm::normalize(to)
                                      : glm::vec2(1.f, 0.f);
        float headingWant = std::atan2(wantDir.x, wantDir.y);
        // Local avoidance with the SAME footprint as the planner. Probe a
        // short distance ahead along the wanted direction; if blocked, score
        // a fan of sides by forwardness and keep the chosen side for a moment
        // so two nearly equal paths cannot flip-frame and jitter. If no side
        // is clear, stop smoothly and let the follower re-search instead of
        // pushing into the obstacle and letting the generic scan take over.
        if (len > warrive * 1.5f && !(b.clip && b.clipActive)) {
            const float probeDist = m.step < m.path.size()
                                        ? std::min(0.60f, std::max(0.20f, cornerDist))
                                        : 0.60f;
            const auto aheadFree = [&](float ang, float dist) {
                const glm::vec2 dir(std::sin(ang), std::cos(ang));
                const glm::vec2 cand = here + dir * dist;
                const float sup = supportTopAt(cand.x, cand.y, feetY, int(i));
                if (sup <= -1e8f || std::abs(sup - feetY) > 0.9f)
                    return false;
                for (const float frac : { 0.5f, 1.f }) {
                    const glm::vec2 q = glm::mix(here, cand, frac);
                    const float s =
                        frac >= 1.f ? sup : supportTopAt(q.x, q.y, feetY, int(i));
                    if (s <= -1e8f || std::abs(s - feetY) > 0.9f)
                        return false;
                    glm::vec3 off = b.offset;
                    off.x += q.x - here.x;
                    off.z += q.y - here.y;
                    off.y += s - feetY;
                    if (sophiaFootprintBlocked(int(i), off, m.navStepUp, nullptr))
                        return false;
                }
                return true;
            };
            if (!aheadFree(headingWant, probeDist)) {
                // Full-circle fan (not only ±72 deg), and retry closer if
                // the far ring is hemmed in. Backing out of a garden bed or
                // pocket can be the only free direction; the corridor pull
                // above takes her back to the route on the next frames.
                const float offs[] = { 0.45f, -0.45f, 0.85f, -0.85f, 1.25f, -1.25f,
                                       1.6f, -1.6f, 2.0f, -2.0f, 3.14159f };
                const float scales[] = { 1.f, 0.6f, 0.3f };
                float bestAng = headingWant;
                float bestScore = -1e9f;
                bool found = false;
                for (const float sc : scales) {
                    const float dist = std::max(0.12f, probeDist * sc);
                    for (const float off : offs) {
                        const float a2 = headingWant + off;
                        if (!aheadFree(a2, dist))
                            continue;
                        const glm::vec2 dir2(std::sin(a2), std::cos(a2));
                        float score = glm::dot(dir2, wantDir) - 0.10f * std::abs(off) -
                                      0.05f * (1.f - sc);
                        if (m.avoidHold > 0.f && m.avoidSide != 0.f) {
                            const float side = off > 0.f ? 1.f : -1.f;
                            score += side == m.avoidSide ? 0.18f : -0.05f;
                        }
                        if (score > bestScore) {
                            bestScore = score;
                            bestAng = a2;
                            found = true;
                        }
                    }
                    if (found)
                        break;
                }
                if (found) {
                    const float off = std::remainder(bestAng - headingWant, 6.28318531f);
                    m.avoidHold = 0.65f;
                    m.avoidSide = off >= 0.f ? 1.f : -1.f;
                    headingWant = bestAng;
                    want = std::min(want, 0.75f);
                } else {
                    // Truly hemmed in: do not keep walking into the pocket.
                    // Mark the way exhausted/clear so the next search can
                    // adopt a fresh partial plan out, and let the progress
                    // monitor/door logic take over.
                    want = 0.f;
                    m.stuck = std::max(m.stuck, 2.6f);
                    m.searchWait = 0.f;
                    m.pathGoal = glm::vec2(1e9f);
                    m.step = m.path.size();
                    if (navTrace && m.progClock < dt * 1.5f)
                        spdlog::info("nav: no clear side at ({:.2f},{:.2f}) heading {:.2f} "
                                     "want {:.2f} step {}/{} cross={:.2f} corner={:.2f}",
                                     here.x, here.y, headingWant, std::atan2(wantDir.x, wantDir.y),
                                     m.step, m.path.size(), crossTrack, cornerDist);
                }
            }
        }
        const float dv = want - b.speed;
        const float rate = (dv > 0.f ? 2.2f : 4.0f) * dt;
        b.speed += glm::clamp(dv, -rate, rate);
        b.hasHeadingTarget = true;
        b.headingTarget = headingWant;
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
    // Plan distance alone lies across floors: under his loft she is "next to
    // him" in plan while a floor away in fact — finishing the order there
    // (and the attention freeze after it) left her parked in the doorway.
    const float dyHim = std::abs((b.pivot.y + b.renderOffset().y) - g.player.pos.y);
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
        if (walk(him + ahead * 1.4f, 0.8f) || (toHim < 1.6f && dyHim <= 0.6f)) {
            rest(true);
            m.attention = 12.f;
        } else if (m.lost > 40.f)
            rest(true); // no way to him: she lets it be
    } else if (m.order == "follow" && g.sitting) {
        rest(false);
        return false; // he sat down: the seat by the fire takes over
    } else if (m.order == "follow") {
        if (toHim > 2.6f || dyHim > 0.6f || (b.command == Command::Walk && toHim > 1.9f))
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
            if (toHim < 2.4f && dyHim <= 0.6f) {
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
            deg = { 1.2f * std::sin(m.breath * 1.7f), 0.f, -17.f * side };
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
    m.step = 0;
    m.stepFrom = glm::vec2(0.f);
    m.pathGoal = glm::vec2(1e9f);
    m.pathReached = false;
    m.pathMetric = 1e9f;
    m.pathBlocked = false;
    m.navDriving = false;
    m.navWantWalk = false;
    m.navStepUp = 0.45f;
    m.avoidHold = 0.f;
    m.avoidSide = 0.f;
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
