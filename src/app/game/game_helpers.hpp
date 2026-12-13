#pragma once
// Shared constants + ray helpers for the game-mode translation units
// (game_mode / game_targets / game_save / game_update), split out of
// game_mode.cpp's anonymous namespace so the groups can compile separately.
#include <algorithm>

#include <glm/glm.hpp>

#include "app/game/player_work.hpp"
#include "voxel/common.hpp"

namespace vf {
namespace app {
namespace game_detail {


constexpr float kStrokeSeconds = ::vf::app::kWorkStroke;
constexpr float kDigCooldown = 0.28f;  // seconds between spade strokes
constexpr float kSwingSeconds = 0.34f; // one blow of the tool in the hand
// Where the models of the tools wait while they are not in a hand: a corner
// of the world high over the sea (open sky, where the light is) (the game poses them in front of the camera).
const glm::vec3 kHeldParking(-49.0f, 38.0f, -49.0f);
constexpr float kSophiaToolRow = 7.0f; // her things wait this far along z,
constexpr float kSophiaSlot = 3.0f;    // one slot apart
inline float sophiaSlotZ(int slot) { return kSophiaToolRow + kSophiaSlot * float(slot); }
constexpr float kMessageTime = 7.0f;
constexpr float kAutosaveEvery = 5.0f;
constexpr float kPickPad = 0.12f;      // small items get this much aim slack (m)
constexpr float kDugOutShare = 0.15f;  // a buried item may keep this much ground over it
constexpr float kMicroMargin = 0.05f;  // empty rim of a micro object's bounds (m)
constexpr float kEdgeOfWorld = 0.5f * ::vf::voxel::WORLD - 0.8f;
constexpr float kFallenOut = -0.5f * ::vf::voxel::WORLD + 3.0f;

// Distance along the ray to a box, or a negative value for a miss.
inline float rayBox(glm::vec3 ro, glm::vec3 rd, glm::vec3 lo, glm::vec3 hi)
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
inline bool spotInView(glm::vec3 at, float radius, glm::vec3 ro, glm::vec3 rd, float reach)
{
    const glm::vec3 to = at - ro;
    const float t = glm::dot(to, rd);
    return t > 0.f && glm::length(to) <= reach && glm::length(to - rd * t) <= radius;
}


} // namespace game_detail
} // namespace app
} // namespace vf
