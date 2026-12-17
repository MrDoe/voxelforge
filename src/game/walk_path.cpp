#include "game/walk_path.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <queue>
#include <tuple>

namespace vf::game {
namespace {

struct Node {
    float ground = 0.f, cost = 0.f;
    int from = -1;
    glm::ivec2 at { 0 };
    bool done = false;
};

// The ground to stand on in the column (x, z), coming from height `y`.
bool footing(const std::function<bool(const glm::vec3&)>& solid, float x, float z, float y,
             const WalkRules& r, float& ground)
{
    const float top = y + r.stepUp;
    if (solid({ x, top + 0.05f, z }))
        return false; // a wall, a trunk: higher than a step
    float g = top;
    while (g > y - r.stepDown && !solid({ x, g - 0.05f, z }))
        g -= 0.05f;
    if (!solid({ x, g - 0.05f, z }) || g < r.floorY)
        return false; // a hole, or water
    ground = g;
    return true;
}

// Is there room for a body? Asked column by column on a lattice as fine as the
// voxels, so that neither a rail nor a thin wall slips between two questions;
// each column is looked at once.
class Room {
public:
    Room(const std::function<bool(const glm::vec3&)>& solid, const WalkRules& rules)
        : m_solid(solid), m_rules(rules)
    {
    }

    // A disc of `radius` about p, over ground at height `ground`.
    bool at(glm::vec2 p, float ground, float radius)
    {
        const float f = m_rules.fine;
        const glm::ivec2 lo = glm::floor((p - radius) / f), hi = glm::floor((p + radius) / f);
        for (int ix = lo.x; ix <= hi.x; ++ix)
            for (int iz = lo.y; iz <= hi.y; ++iz) {
                const glm::vec2 c((float(ix) + 0.5f) * f, (float(iz) + 0.5f) * f);
                // every column the disc reaches into, not only those centred in it
                if (glm::distance(c, p) <= radius + 0.5f * f && !column(ix, iz, c, ground))
                    return false;
            }
        return true;
    }

    // Straight from a to b: ground to walk on and room all the way.
    bool along(glm::vec2 a, float ga, glm::vec2 b, float radius, float* gb = nullptr)
    {
        const float len = glm::distance(a, b);
        const int n = std::max(1, int(std::ceil(len / (1.5f * m_rules.fine))));
        float ground = ga;
        for (int i = 1; i <= n; ++i) {
            const glm::vec2 q = glm::mix(a, b, float(i) / float(n));
            float next = 0.f;
            if (!stand(q, ground, next) || !at(q, next, radius))
                return false;
            ground = next;
        }
        if (gb)
            *gb = ground;
        return true;
    }

    // footing(), remembered for each lattice square and height
    bool stand(glm::vec2 p, float from, float& out)
    {
        const float f = m_rules.fine;
        const auto key = std::make_tuple(int(std::floor(p.x / f)), int(std::floor(p.y / f)),
                                         int(std::lround(from / 0.2f)));
        auto it = m_ground.find(key);
        if (it == m_ground.end()) {
            float g = 0.f;
            const bool ok = footing(m_solid, p.x, p.y, from, m_rules, g);
            it = m_ground.emplace(key, ok ? g : -1e9f).first;
        }
        out = it->second;
        return out > -1e8f;
    }

private:
    bool column(int ix, int iz, glm::vec2 c, float ground)
    {
        const auto key = std::make_tuple(ix, iz, int(std::lround(ground / 0.2f)));
        const auto it = m_seen.find(key);
        if (it != m_seen.end())
            return it->second;
        bool clear = true;
        for (float h = m_rules.stepUp + 0.03f; h <= m_rules.height && clear; h += m_rules.fine)
            clear = !m_solid({ c.x, ground + h, c.y });
        m_seen.emplace(key, clear);
        return clear;
    }

    const std::function<bool(const glm::vec3&)>& m_solid;
    const WalkRules& m_rules;
    std::map<std::tuple<int, int, int>, bool> m_seen;
    std::map<std::tuple<int, int, int>, float> m_ground;
};

// The search counts the way still to go a little high: it looks at far fewer
// cells, and the straightening afterwards takes out what that costs in length.
constexpr float kLean = 1.6f;

struct Route {
    std::vector<glm::vec2> cells; // grid points from the start (excluded)
    std::vector<float> ground;    // and the ground at each
    float left = 0.f;             // height-aware distance from the end to the goal
    bool reached = false;         // the end is inside reach at the goal's height
};

Route search(const std::function<bool(const glm::vec3&)>& solid, Room& room, glm::vec3 start,
             glm::vec2 goal, float reach, float radius, const WalkRules& r, float goalY)
{
    const bool heightAware = goalY == goalY; // not NaN
    // Distance that counts for "nearest" and for reaching: flat distance plus
    // the height miss — a cell under the goal's floor is far, not arrived.
    const auto metric = [&](glm::vec2 at, float ground) {
        float m = glm::distance(at, goal);
        if (heightAware)
            m += std::abs(ground - goalY);
        return m;
    };
    const auto reached = [&](glm::vec2 at, float ground) {
        return glm::distance(at, goal) <= reach &&
               (!heightAware || std::abs(ground - goalY) <= 0.6f);
    };
    const glm::vec2 origin(start.x, start.z);
    const auto world = [&](glm::ivec2 c) { return origin + glm::vec2(c) * r.cell; };
    // A cell is not one place: under a deck and on it share (x, z) but not the
    // ground. Keying by cell alone let the low visit claim the cell forever,
    // so no way up a stair ever reached the floor above (the loft bug).
    const auto keyAt = [&](glm::ivec2 c, float ground) {
        return std::make_tuple(c.x, c.y, int(std::floor(ground / (2.f * r.stepUp))));
    };
    // footing from a given height, remembered: multi-level cells are asked
    // about from several parents, and the solid test is the expensive part.
    std::map<std::tuple<int, int, int>, float> footingCache;
    const auto footingAt = [&](glm::ivec2 c, float from) {
        const auto k = std::make_tuple(c.x, c.y, int(std::lround(from / 0.2f)));
        const auto it = footingCache.find(k);
        if (it != footingCache.end())
            return it->second;
        float ground = 0.f;
        const bool ok = footing(solid, world(c).x, world(c).y, from, r, ground);
        return footingCache.emplace(k, ok ? ground : -1e9f).first->second;
    };
    // close by the start she may brush what she is already standing against
    const auto fits = [&](glm::vec2 p, float ground) {
        return room.at(p, ground, glm::distance(p, origin) < 0.6f ? r.fine : radius);
    };
    std::vector<Node> nodes { { start.y, 0.f, -1, glm::ivec2(0), false } };
    std::map<std::tuple<int, int, int>, int> seen { { keyAt(glm::ivec2(0), start.y), 0 } };
    using Entry = std::pair<float, int>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
    // The priority is the same measure as "nearest": with a goal height, a
    // cell on the way UP is closer than one loitering below it, and the
    // budget is spent climbing instead of wandering the ground floor.
    const auto heur = [&](glm::vec2 at, float ground) {
        return heightAware ? metric(at, ground) : glm::distance(at, goal);
    };
    open.push({ heur(origin, start.y), 0 });
    int best = 0;
    float nearest = metric(origin, start.y);
    bool hit = false;
    int looked = 0;
    while (!open.empty() && looked < r.maxCells) {
        const int i = open.top().second;
        open.pop();
        if (nodes[size_t(i)].done)
            continue;
        nodes[size_t(i)].done = true;
        ++looked;
        const Node n = nodes[size_t(i)];
        const float left = metric(world(n.at), n.ground);
        if (left < nearest) {
            nearest = left;
            best = i;
        }
        if (reached(world(n.at), n.ground)) {
            // The goal node wins even when an earlier cell had a smaller
            // partial metric (it can, briefly, on a stair): the route is
            // complete, not merely near in plan.
            nearest = left;
            best = i;
            hit = true;
            break;
        }
        for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz) {
                if (!dx && !dz)
                    continue;
                const glm::ivec2 c = n.at + glm::ivec2(dx, dz);
                const float cost = n.cost + r.cell * (dx && dz ? 1.414f : 1.f);
                const glm::vec2 mid = 0.5f * (world(n.at) + world(c));
                const float ground = footingAt(c, n.ground);
                if (ground < -1e8f)
                    continue;
                const auto k = keyAt(c, ground);
                const auto it = seen.find(k);
                if (it != seen.end()) {
                    Node& o = nodes[size_t(it->second)];
                    if (!o.done && cost < o.cost && std::abs(o.ground - n.ground) <= r.stepUp &&
                        fits(mid, std::max(o.ground, n.ground))) {
                        o.cost = cost;
                        o.from = i;
                        open.push({ cost + kLean * heur(world(c), o.ground), it->second });
                    }
                    continue;
                }
                if (!fits(world(c), ground) || !fits(mid, std::max(ground, n.ground)))
                    continue;
                seen.emplace(k, int(nodes.size()));
                nodes.push_back({ ground, cost, i, c, false });
                open.push({ cost + kLean * heur(world(c), ground), int(nodes.size()) - 1 });
            }
    }
    Route out;
    out.left = nearest;
    out.reached = hit;
    for (int i = best; i > 0; i = nodes[size_t(i)].from) {
        out.cells.push_back(world(nodes[size_t(i)].at));
        out.ground.push_back(nodes[size_t(i)].ground);
    }
    std::reverse(out.cells.begin(), out.cells.end());
    std::reverse(out.ground.begin(), out.ground.end());
    return out;
}

} // namespace

WalkPlan planWalkPath(const std::function<bool(const glm::vec3&)>& solid,
                      glm::vec3 start, glm::vec2 goal, float reach, float goalY,
                      const WalkRules& rules)
{
    // someone already standing in the surf may wade out of it
    WalkRules r = rules;
    r.floorY = std::min(r.floorY, start.y - 0.05f);
    Room room(solid, r);
    WalkPlan plan;
    // Mostly there is nothing in the way: one straight look, stopping short of
    // the goal (which may be a thing, or him).
    const glm::vec2 here(start.x, start.z);
    const float away = glm::distance(here, goal);
    const bool heightAware = goalY == goalY;
    if (away <= reach && (!heightAware || std::abs(start.y - goalY) <= 0.6f)) {
        plan.alreadyThere = true;
        plan.reached = true;
        return plan;
    }
    const glm::vec2 short_ = goal - (goal - here) / away * (0.8f * reach);
    float endGround = start.y;
    if (room.along(here, start.y, short_, r.radius, &endGround) &&
        (!heightAware || std::abs(endGround - goalY) <= 0.6f)) {
        plan.points = { short_ };
        plan.reached = true;
        plan.metric = glm::distance(short_, goal) +
                      (heightAware ? std::abs(endGround - goalY) : 0.f);
        return plan;
    }
    // The body keeps its full width. If the coarse lattice missed a doorway
    // between its centres, search the same radius on a finer grid instead of
    // magically thinning the walker and walking her through a gap she does
    // not really fit.
    const float radius = r.radius;
    Route route = search(solid, room, start, goal, reach, radius, r, goalY);
    if (!route.reached && route.left > reach) {
        WalkRules fine = r;
        fine.cell = std::max(r.fine, r.cell * 0.5f);
        fine.maxCells = std::min(48000, std::max(24000, r.maxCells * 4));
        Route retried = search(solid, room, start, goal, reach, radius, fine, goalY);
        if (retried.reached || retried.left < route.left - 0.1f)
            route = std::move(retried);
    }
    // Pull the string tight: go as far down the grid route as can be walked in
    // a straight line, turn there, and so on.
    std::vector<glm::vec2> path;
    glm::vec2 from(start.x, start.z);
    float ground = start.y;
    for (size_t i = 0; i < route.cells.size();) {
        size_t far = i;
        while (far + 1 < route.cells.size() &&
               room.along(from, ground, route.cells[far + 1], radius))
            ++far;
        from = route.cells[far];
        ground = route.ground[far];
        path.push_back(from);
        i = far + 1;
    }
    plan.points = std::move(path);
    plan.reached = route.reached;
    plan.metric = route.left;
    return plan;
}

std::vector<glm::vec2> findWalkPath(const std::function<bool(const glm::vec3&)>& solid,
                                    glm::vec3 start, glm::vec2 goal, float reach, float goalY,
                                    const WalkRules& rules)
{
    return planWalkPath(solid, start, goal, reach, goalY, rules).points;
}

size_t nextTurnPoint(const std::vector<glm::vec2>& path, size_t step, glm::vec2 here)
{
    while (step < path.size()) {
        const float away = glm::distance(here, path[step]);
        const bool there = away < 0.3f;
        const bool gone = away < 0.8f && step + 1 < path.size() &&
                          glm::dot(here - path[step], path[step + 1] - path[step]) > 0.f;
        if (!there && !gone)
            break;
        ++step;
    }
    return step;
}

WalkFollow followWalkPath(const std::vector<glm::vec2>& path, size_t step,
                          glm::vec2 segmentStart, glm::vec2 here, float lookahead)
{
    WalkFollow out;
    if (path.empty() || step >= path.size()) {
        out.aim = path.empty() ? here : path.back();
        out.projected = out.aim;
        out.crossTrack = glm::distance(here, out.aim);
        out.lookahead = 0.f;
        return out;
    }
    const glm::vec2 segFrom = step == 0 ? segmentStart : path[step - 1];
    const glm::vec2 segTo = path[step];
    const glm::vec2 seg = segTo - segFrom;
    const float segLen = glm::length(seg);
    float t = 0.f;
    if (segLen > 1e-6f)
        t = glm::clamp(glm::dot(here - segFrom, seg) / (segLen * segLen), 0.f, 1.f);
    out.projected = segFrom + seg * t;
    out.crossTrack = glm::distance(here, out.projected);
    out.cornerDistance = glm::distance(here, segTo);
    out.done = false;
    // Pure pursuit on the CURRENT segment only: aim `lookahead` ahead from
    // the projection, never across the next waypoint. Crossing a bend cut
    // 0.2-0.4 m into obstacles the search had routed around, which put the
    // follower in a pocket its own avoidance probe could not leave.
    const float remain = segLen * (1.f - t);
    const float ahead = std::clamp(lookahead, 0.1f, std::max(0.1f, remain));
    if (segLen <= 1e-6f)
        out.aim = segTo;
    else
        out.aim = out.projected + seg * (ahead / segLen);
    out.lookahead = ahead;
    return out;
}

bool turnsBody(float angle, bool turning)
{
    return std::abs(angle) > (turning ? 0.15f : 0.8f);
}

} // namespace vf::game
