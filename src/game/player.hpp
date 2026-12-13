#pragma once
// The walking body of game mode: an upright box that falls, walks, climbs
// steps, jumps and swims against a point solidity predicate (the same oracle
// the fly camera uses, see voxel/collision.hpp). It knows nothing about the
// world's storage, so the unit tests pin it against analytic geometry.
//
// `pos` is the FEET centre. Collision samples the centre of every 0.1 m cell
// the box overlaps, which is exact for world voxels. Movement is cut into
// sub-steps of at most kSubStep so no frame hitch can tunnel through a floor
// one voxel thick.
#include "voxel/collision.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace vf::game {

struct PlayerParams {
    float height = 1.7f;
    float radius = 0.25f;     // half width of the body box
    float eye = 1.6f;         // eye height above the feet
    float walkSpeed = 3.0f;   // m/s
    float runSpeed = 5.5f;
    float jumpSpeed = 4.8f;
    float gravity = 14.0f;
    float stepHeight = 0.45f; // climbed without jumping
    float waterLevel = -0.9f;
    float diveSpeed = 2.0f;   // m/s down or up below the surface
    float maxDive = 0.f;      // how far under the surface the feet can go (m, 0 = no limit)
    float swimLimit = 0.f;    // a swimmer stays within this of x = 0 and z = 0 (m, 0 = no limit)
};

// A trunk the player can go up (a palm). `base` is its foot, `radius` its
// thickness.
struct Climbable {
    glm::vec3 base { 0.f };
    float height = 6.f;
    float radius = 0.2f;
};

struct PlayerInput {
    glm::vec2 move { 0.f }; // x = strafe right, y = forward; length <= 1
    bool run = false;
    bool jump = false;
    float yaw = 0.f;        // camera yaw (radians, 0 = +X)
    bool mayClimb = true;   // false when too weak
    bool dive = false;      // held: sink below the surface
    float pitch = 0.f;      // camera pitch (radians): below the surface forward swims where one looks
    bool panic = false;     // out of air: struck for the surface
};

inline constexpr float kSubStep = 0.05f;

bool boxBlocked(const vf::voxel::SolidTest& solid, glm::vec3 feet, float radius,
                float height);

struct Player {
    glm::vec3 pos { 0.f };
    glm::vec3 vel { 0.f };
    bool onGround = false;
    bool inWater = false;
    bool landed = false;      // set for the one step() that touched down
    bool jumped = false;      // set for the one step() that left the ground
    bool climbing = false;    // working up the side of a deep pit
    bool onTrunk = false;     // holding on to a Climbable
    float walked = 0.f;       // horizontal metres on the ground (footsteps)
    // The view trails the body over steps: how far the eye is from its place
    // (metres, below it while climbing) and how fast that is changing. The body
    // moves a whole step at once; the eye glides after it.
    float lift = 0.f;
    float liftSpeed = 0.f;
    void settleView() { lift = liftSpeed = 0.f; } // after a teleport

    void step(const vf::voxel::SolidTest& solid, const PlayerInput& in,
              const PlayerParams& p, float dt);
    // Climbing a trunk: forward at it goes up, back comes down, jump lets go.
    // True while it holds the body; step() is then not to be called.
    bool stepClimb(const vf::voxel::SolidTest& solid, const std::vector<Climbable>& trunks,
                   const PlayerInput& in, const PlayerParams& p, float dt);
    glm::vec3 eyePos(const PlayerParams& p) const
    {
        return pos + glm::vec3(0.f, p.eye + lift, 0.f);
    }
    // Lift a body that starts inside geometry straight up until it is free.
    // False when no free spot exists within `maxRise` metres.
    bool unstick(const vf::voxel::SolidTest& solid, const PlayerParams& p,
                 float maxRise = 12.f);
};

// The first-person kiss staging, as pure pose math (the binding in
// app/game/game_mode.cpp owns the timer and recomputes `face` every frame):
// ease from the player's view to just in front of her face, hold with a
// breath of sway, ease back to exactly the starting view. `u` is the elapsed
// fraction of the whole shot; yaw/pitch follow core/camera's convention
// (forward = (cos p · cos y, sin p, cos p · sin y)).
struct KissShot {
    glm::vec3 pos { 0.f };
    float yaw = 0.f, pitch = 0.f;
};

inline KissShot kissShotPose(float u, const glm::vec3& fromPos, float fromYaw, float fromPitch,
                             const glm::vec3& face)
{
    u = std::clamp(u, 0.f, 1.f);
    const auto smoother = [](float x) {
        x = std::clamp(x, 0.f, 1.f);
        return x * x * x * (x * (x * 6.f - 15.f) + 10.f);
    };
    const float blend = smoother(u / 0.30f) * (1.f - smoother((u - 0.70f) / 0.30f));
    // The end pose: 0.55 m in front of her face, on the side the player
    // approached from, at her eye height. (0.38 m put the camera inside her
    // hair volume on the reference-model close-up: a dark fill, no face.)
    glm::vec3 toEnd = fromPos - face;
    toEnd.y = 0.f;
    toEnd = glm::length(toEnd) > 1e-4f ? glm::normalize(toEnd) : glm::vec3(0.f, 0.f, 1.f);
    const glm::vec3 endPos = face + toEnd * 0.55f + glm::vec3(0.f, 0.03f, 0.f);
    const glm::vec3 d = face - endPos;
    const float endYaw = std::atan2(d.z, d.x);
    const float len = glm::length(d);
    const float endPitch = len > 1e-6f ? std::asin(std::clamp(d.y / len, -1.f, 1.f)) : 0.f;
    KissShot s;
    s.pos = glm::mix(fromPos, endPos, blend);
    s.yaw = fromYaw + std::remainder(endYaw - fromYaw, 6.28318531f) * blend;
    s.pitch = fromPitch + (endPitch - fromPitch) * blend;
    // A breath of sway while held close (never while travelling).
    const float hold = std::sin(3.14159265f * std::clamp((u - 0.30f) / 0.40f, 0.f, 1.f));
    s.pos.y += 0.004f * std::sin(u * 25.f) * hold;
    s.yaw += 0.004f * std::sin(u * 19.f + 1.3f) * hold;
    return s;
}

} // namespace vf::game
