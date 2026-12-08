#include "game/player.hpp"

#include "voxel/common.hpp"

#include <algorithm>
#include <cmath>

namespace vf::game {

namespace {

constexpr float kMaxStep = 0.5f;     // a longer frame is simulated as this long
constexpr float kMaxFall = 20.0f;    // terminal speed (m/s)
constexpr float kSwimSpeed = 0.6f;   // fraction of the walking speed
constexpr float kSwimDepth = 1.25f;  // feet below the surface where one floats
constexpr float kSkin = 0.001f;      // keeps cell centres off the box faces
// The view's spring after a step: stiffer the faster one walks, so it trails by
// about the same height; never further than these.
constexpr float kViewStiffness = 8.0f; // per m/s of walking speed
constexpr float kViewSlowest = 2.5f;   // m/s the stiffness is never below
constexpr float kViewBelow = 0.45f;    // metres, climbing
constexpr float kViewAbove = 0.45f;    // metres, descending

// Move one axis by `d`; false (and no motion) when the target is blocked.
bool tryAxis(const vf::voxel::SolidTest& solid, glm::vec3& pos, int axis, float d,
             const PlayerParams& p)
{
    glm::vec3 next = pos;
    next[axis] += d;
    if (boxBlocked(solid, next, p.radius, p.height))
        return false;
    pos = next;
    return true;
}

// The part of a blocked vertical move that is still free (bisected to < 1 mm),
// so the feet rest ON a surface instead of hovering a sub-step above it.
float freeFall(const vf::voxel::SolidTest& solid, glm::vec3 pos, float freeD,
               float blockedD, const PlayerParams& p)
{
    for (int i = 0; i < 7; ++i) {
        const float mid = 0.5f * (freeD + blockedD);
        if (boxBlocked(solid, pos + glm::vec3(0.f, mid, 0.f), p.radius, p.height))
            blockedD = mid;
        else
            freeD = mid;
    }
    return freeD;
}

// Is the body walled in at height `y`: ground within reach on all sides but at
// most one of eight? A hole too deep to jump out of looks like that.
bool walledIn(const vf::voxel::SolidTest& solid, glm::vec3 pos, float y,
              const PlayerParams& p)
{
    int walls = 0;
    for (int k = 0; k < 8; ++k) {
        const float a = float(k) * 0.78539816f;
        for (float r = p.radius + 0.05f; r <= p.radius + 0.9f; r += 0.1f)
            if (solid(glm::vec3(pos.x + std::cos(a) * r, y, pos.z + std::sin(a) * r))) {
                ++walls;
                break;
            }
    }
    return walls >= 7;
}

// Raise in small increments until the move is free (the body then settles).
bool tryStepUp(const vf::voxel::SolidTest& solid, glm::vec3& pos, int axis, float d,
               const PlayerParams& p)
{
    for (float h = kSubStep; h <= p.stepHeight + 1e-4f; h += kSubStep) {
        glm::vec3 up = pos;
        up.y += h;
        if (boxBlocked(solid, up, p.radius, p.height))
            return false; // no headroom
        if (!tryAxis(solid, up, axis, d, p))
            continue;
        pos = up;
        return true;
    }
    return false;
}

} // namespace

bool boxBlocked(const vf::voxel::SolidTest& solid, glm::vec3 feet, float radius,
                float height)
{
    using vf::voxel::VOXEL;
    // Sample the centres of the world cells the box overlaps. The lattice is
    // aligned to multiples of VOXEL (the world is centred on a whole cell).
    const auto first = [](float lo) { return int(std::floor((lo + kSkin) / VOXEL)); };
    const auto last = [](float hi) { return int(std::floor((hi - kSkin) / VOXEL)); };
    for (int y = first(feet.y); y <= last(feet.y + height); ++y)
        for (int x = first(feet.x - radius); x <= last(feet.x + radius); ++x)
            for (int z = first(feet.z - radius); z <= last(feet.z + radius); ++z)
                if (solid(glm::vec3((float(x) + 0.5f) * VOXEL, (float(y) + 0.5f) * VOXEL,
                                    (float(z) + 0.5f) * VOXEL)))
                    return true;
    return false;
}

bool Player::unstick(const vf::voxel::SolidTest& solid, const PlayerParams& p,
                     float maxRise)
{
    for (float h = 0.f; h <= maxRise; h += kSubStep) {
        const glm::vec3 q = pos + glm::vec3(0.f, h, 0.f);
        if (!boxBlocked(solid, q, p.radius, p.height)) {
            pos = q;
            vel = glm::vec3(0.f);
            settleView();
            return true;
        }
    }
    return false;
}

bool Player::stepClimb(const vf::voxel::SolidTest& solid, const std::vector<Climbable>& trunks,
                       const PlayerInput& in, const PlayerParams& p, float dt)
{
    constexpr float kClimbSpeed = 1.2f;
    constexpr float kHeadRoom = 2.2f; // the eyes stop under the crown
    constexpr float kStandOff = 0.25f; // from the bark, so the nuts are in view
    const glm::vec2 facing(std::cos(in.yaw), std::sin(in.yaw));
    const Climbable* at = nullptr;
    glm::vec2 toTrunk(0.f);
    for (const Climbable& c : trunks) {
        const glm::vec2 d(c.base.x - pos.x, c.base.z - pos.z);
        const float reach = c.radius + p.radius + 0.35f;
        if (glm::length(d) <= reach && pos.y > c.base.y - 0.6f &&
            pos.y < c.base.y + c.height) {
            at = &c;
            toTrunk = d;
        }
    }
    const bool start = at && !onTrunk && in.move.y > 0.5f &&
                       glm::dot(facing, glm::normalize(toTrunk + glm::vec2(1e-5f))) > 0.6f;
    if (!at || !in.mayClimb || in.jump || (!onTrunk && !start)) {
        onTrunk = false;
        return false;
    }
    onTrunk = true;
    onGround = false;
    inWater = false;
    vel = glm::vec3(0.f);
    // held by the trunk, on the side one came from
    const float hold = at->radius + p.radius + kStandOff;
    const glm::vec2 out = glm::length(toTrunk) > 1e-4f ? -glm::normalize(toTrunk)
                                                       : -facing;
    pos.x = at->base.x + out.x * hold;
    pos.z = at->base.z + out.y * hold;
    const float was = pos.y;
    pos.y += std::clamp(in.move.y, -1.f, 1.f) * kClimbSpeed * std::min(dt, kMaxStep);
    pos.y = std::min(pos.y, std::max(was, at->base.y + at->height - kHeadRoom));
    settleView();
    // down again: on the trunk's foot, or on ground that lies higher there
    if (in.move.y < 0.f && (pos.y <= at->base.y || boxBlocked(solid, pos, p.radius, p.height))) {
        pos.y = boxBlocked(solid, pos, p.radius, p.height) ? was : at->base.y;
        onTrunk = false;
        onGround = true;
    }
    return true;
}

void Player::step(const vf::voxel::SolidTest& solid, const PlayerInput& in,
                  const PlayerParams& p, float dt)
{
    landed = false;
    jumped = false;
    float left = std::clamp(dt, 0.f, kMaxStep);
    glm::vec2 move = in.move;
    if (glm::length(move) > 1.f)
        move = glm::normalize(move);
    const glm::vec3 fwd(std::cos(in.yaw), 0.f, std::sin(in.yaw));
    const glm::vec3 right(-fwd.z, 0.f, fwd.x);
    bool wantJump = in.jump;

    while (left > 1e-6f) {
        inWater = pos.y < p.waterLevel - 0.35f;
        const bool floating = pos.y < p.waterLevel - kSwimDepth;
        float speed = in.run ? p.runSpeed : p.walkSpeed;
        if (inWater)
            speed = p.walkSpeed * (in.run ? 0.8f : kSwimSpeed);
        const glm::vec3 wish = (fwd * move.y + right * move.x) * speed;
        vel.x = wish.x;
        vel.z = wish.z;

        // the largest slice in which no axis moves further than kSubStep
        const float fastest = std::max({ std::abs(vel.x), std::abs(vel.z),
                                         std::abs(vel.y) + p.gravity / 60.f, 1.f });
        const float h = std::min({ left, kSubStep / fastest, 1.f / 120.f });
        left -= h;

        // holding jump in a deep pit climbs its side until the feet are over
        // the rim, so that no hole can hold the player
        climbing = in.jump && (climbing ? walledIn(solid, pos, pos.y - 0.2f, p)
                                        : walledIn(solid, pos, pos.y + 0.9f, p));
        if (climbing) {
            vel.y = 1.8f;
            onGround = false;
            wantJump = false;
        } else if (inWater) {
            // Buoyancy pulls toward the floating depth; water damps the fall.
            const float rest = p.waterLevel - kSwimDepth - 0.05f;
            float target = std::clamp((rest - pos.y) * 3.f, -1.5f, 1.5f);
            if (wantJump)
                target = 2.2f;
            if (!floating && !wantJump && onGround)
                target = -1.0f; // wading: stay on the bed
            // DIVING: with the head under (or the dive key held in deep water) one swims in
            // three dimensions: forward goes where the eyes look, space rises, the dive key
            // sinks, and a lungful of air is a little lighter than water, so one drifts up
            // when one lets go. Out of air, a stroke for the surface.
            const bool headUnder = pos.y + p.eye < p.waterLevel - 0.1f;
            const bool dived = floating && (in.dive || headUnder);
            if (dived) {
                const float pace = p.diveSpeed * (in.run ? 1.35f : 1.f);
                target = 0.25f + std::sin(in.pitch) * pace * std::clamp(move.y, -1.f, 1.f);
                if (in.dive)
                    target -= pace * 0.8f;
                if (wantJump)
                    target += pace;
                if (in.panic)
                    target = 3.2f;
                target = std::clamp(target, -pace * 1.3f, 3.4f);
            }
            vel.y += (target - vel.y) * std::min(1.f, h * (dived ? 4.f : 6.f));
            if (dived)
                wantJump = false; // the jump was the stroke up; there is no shore under the head
            if (wantJump && !floating) {
                vel.y = p.jumpSpeed; // climb out at the shore
                jumped = true;
                wantJump = false;
            }
        } else {
            if (wantJump && onGround) {
                vel.y = p.jumpSpeed;
                onGround = false;
                jumped = true;
                wantJump = false;
            }
            vel.y = std::max(vel.y - p.gravity * h, -kMaxFall);
        }
        if (climbing)
            inWater = false;

        // horizontal, one axis at a time so a wall leaves the other free
        const glm::vec3 before = pos;
        const bool stood = onGround && !inWater;
        for (const int axis : { 0, 2 }) {
            const float d = vel[axis] * h;
            // the sea has a limit: no stroke leads further out than that
            if (inWater && p.swimLimit > 0.f && std::abs(pos[axis] + d) > p.swimLimit &&
                std::abs(pos[axis] + d) > std::abs(pos[axis])) {
                vel[axis] = 0.f;
                continue;
            }
            if (d == 0.f || tryAxis(solid, pos, axis, d, p))
                continue;
            if ((onGround || inWater) && tryStepUp(solid, pos, axis, d, p))
                continue;
            vel[axis] = 0.f;
        }
        if (onGround && !inWater)
            walked += glm::length(glm::vec2(pos.x - before.x, pos.z - before.z));

        // vertical
        const bool grounded = onGround;
        float dy = vel.y * h;
        // ... and no dive goes below the deepest one
        const float deepest = p.waterLevel - p.maxDive;
        if (inWater && p.maxDive > 0.f && dy < 0.f && pos.y + dy < deepest) {
            dy = std::min(0.f, deepest - pos.y);
            vel.y = 0.f;
        }
        if (tryAxis(solid, pos, 1, dy, p)) {
            onGround = false;
            // keep contact walking down stairs and gentle slopes
            if (grounded && !jumped && !inWater && vel.y <= 0.f) {
                for (float drop = kSubStep; drop <= p.stepHeight; drop += kSubStep) {
                    if (boxBlocked(solid, pos - glm::vec3(0.f, drop, 0.f), p.radius,
                                   p.height)) {
                        pos.y += freeFall(solid, pos, -(drop - kSubStep), -drop, p);
                        onGround = true;
                        vel.y = 0.f;
                        break;
                    }
                }
            }
        } else {
            pos.y += freeFall(solid, pos, 0.f, dy, p);
            if (vel.y <= 0.f) {
                if (!grounded && vel.y < -2.f)
                    landed = true;
                onGround = true;
            }
            vel.y = 0.f;
        }

        // A step up or down while walking moves the body at once: leave the
        // eye where it was and let a critically damped spring bring it along.
        if (stood && onGround && !jumped && std::abs(pos.y - before.y) > 0.005f)
            lift -= pos.y - before.y;
        const float w = kViewStiffness *
                        std::max(kViewSlowest, glm::length(glm::vec2(vel.x, vel.z)));
        liftSpeed += (-w * w * lift - 2.f * w * liftSpeed) * h;
        lift += liftSpeed * h;
        if (lift < -kViewBelow || lift > kViewAbove) {
            lift = std::clamp(lift, -kViewBelow, kViewAbove);
            liftSpeed = 0.f;
        }
    }
}

} // namespace vf::game
