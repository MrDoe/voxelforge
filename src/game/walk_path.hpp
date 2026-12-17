#pragma once
// A route on foot over the voxel ground, for whoever walks the island on its
// own: A* on a square grid, each step found by asking what is solid, then the
// grid's staircase pulled straight wherever a body fits past.
#include <functional>
#include <glm/glm.hpp>
#include <limits>
#include <vector>

namespace vf::game {

// Sophia's walking body. The planner, the reactive probe and the movement
// collision all use these numbers, so a route that fits the search also fits
// the walker (and a narrow doorway is searched on a finer GRID, never with a
// magically thinner body).
inline constexpr float kWalkBodyRadius = 0.22f;
inline constexpr float kWalkStepUp = 0.45f;
inline constexpr float kWalkHeight = 1.6f;

struct WalkRules {
    float cell = 0.5f;    // grid spacing (m)
    float stepUp = kWalkStepUp; // highest step up, and
    float stepDown = 0.9f; // drop down, from one cell to the next
    float height = kWalkHeight; // clear air the walker needs
    float radius = kWalkBodyRadius; // and room to each side
    float tight = 0.18f;  // legacy narrower fallback (planWalkPath keeps the body radius)
    float fine = 0.1f;    // spacing of the clearance checks (a voxel)
    float floorY = 0.3f;  // ground lower than this is water
    int maxCells = 6000;  // search budget
};

// A searched way and whether it actually reached the goal. `points` are the
// turning points excluding the start (empty when already within `reach`).
// `reached` distinguishes a complete route from the way to the nearest cell
// the search could find; `metric` is the height-aware distance of its end.
struct WalkPlan {
    std::vector<glm::vec2> points;
    bool alreadyThere = false;
    bool reached = false;
    float metric = 0.f;
};

// Plan a route from `start` (feet) to within `reach` metres of `goal`.
// `goalY` (feet height at the goal) makes the reach three-dimensional: a cell
// under a loft floor is NOT at the goal, so the search keeps looking for the
// stairs instead of stopping beneath the room (NaN = any height counts).
WalkPlan planWalkPath(const std::function<bool(const glm::vec3&)>& solid,
                      glm::vec3 start, glm::vec2 goal, float reach,
                      float goalY = std::numeric_limits<float>::quiet_NaN(),
                      const WalkRules& rules = {});

// The turning-point form retained for callers that only need the points.
std::vector<glm::vec2> findWalkPath(const std::function<bool(const glm::vec3&)>& solid,
                                    glm::vec3 start, glm::vec2 goal, float reach,
                                    float goalY = std::numeric_limits<float>::quiet_NaN(),
                                    const WalkRules& rules = {});

// The turning point to make for next: path[step] until she is at it or has gone
// by it (path.size() once the last is reached).
size_t nextTurnPoint(const std::vector<glm::vec2>& path, size_t step, glm::vec2 here);

// What a follower should aim at on a polyline. `segmentStart` is where the
// current segment began (her position when the path was adopted, for step 0);
// `here` is her current position. The lookahead is measured along the route
// from the projection onto the current segment, and a sharp corner clamps it
// to the corner itself so a smooth walk cannot cut through an obstacle the
// search went around. `crossTrack` is her perpendicular distance from the
// current segment.
struct WalkFollow {
    glm::vec2 aim { 0.f };
    glm::vec2 projected { 0.f };
    float crossTrack = 0.f;
    float lookahead = 0.f;
    float cornerDistance = 1e9f;
    bool done = true;
};

WalkFollow followWalkPath(const std::vector<glm::vec2>& path, size_t step,
                          glm::vec2 segmentStart, glm::vec2 here, float lookahead);

// Facing someone `angle` radians off: the head does it while it can, the body
// follows only past that - and then turns right round to them.
bool turnsBody(float angle, bool turning);

} // namespace vf::game
