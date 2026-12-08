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

} // namespace vf::game
