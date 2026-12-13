#pragma once
// A route on foot over the voxel ground, for whoever walks the island on its
// own: A* on a square grid, each step found by asking what is solid, then the
// grid's staircase pulled straight wherever a body fits past.
#include <functional>
#include <glm/glm.hpp>
#include <limits>
#include <vector>

namespace vf::game {

struct WalkRules {
    float cell = 0.5f;    // grid spacing (m)
    float stepUp = 0.45f; // highest step up, and
    float stepDown = 0.9f; // drop down, from one cell to the next
    float height = 1.6f;  // clear air the walker needs
    float radius = 0.26f; // and room to each side
    float tight = 0.18f;  // room accepted when there is no wider way
    float fine = 0.1f;    // spacing of the clearance checks (a voxel)
    float floorY = 0.3f;  // ground lower than this is water
    int maxCells = 6000;  // search budget
};

// Turning points (x, z) from `start` (feet) to within `reach` metres of `goal`,
// excluding the start; a body can walk straight from each to the next. If the goal cannot be reached, the way to the nearest
// cell that can; empty when there is none better than standing still.
// `goalY` (feet height at the goal) makes the reach three-dimensional: a cell
// under a loft floor is NOT at the goal, so the search keeps looking for the
// stairs instead of stopping beneath the room (NaN = any height counts).
std::vector<glm::vec2> findWalkPath(const std::function<bool(const glm::vec3&)>& solid,
                                    glm::vec3 start, glm::vec2 goal, float reach,
                                    float goalY = std::numeric_limits<float>::quiet_NaN(),
                                    const WalkRules& rules = {});

// The turning point to make for next: path[step] until she is at it or has gone
// by it (path.size() once the last is reached).
size_t nextTurnPoint(const std::vector<glm::vec2>& path, size_t step, glm::vec2 here);

// Facing someone `angle` radians off: the head does it while it can, the body
// follows only past that - and then turns right round to them.
bool turnsBody(float angle, bool turning);

} // namespace vf::game
