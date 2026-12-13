// The walking body (game/player.hpp) against analytic solidity predicates:
// gravity, walls, steps, jumping, thin floors under a frame hitch, water and
// the embedded-start rescue.
#include <doctest/doctest.h>

#include <game/player.hpp>

#include <cmath>
#include <functional>

using vf::game::boxBlocked;
using vf::game::Player;
using vf::game::PlayerInput;
using vf::game::PlayerParams;
using vf::voxel::SolidTest;

namespace {

constexpr float kDt = 1.0f / 60.0f;

// Ground at y < 0 plus an optional extra solid.
SolidTest ground(std::function<bool(const glm::vec3&)> extra = nullptr)
{
    return [extra](const glm::vec3& p) { return p.y < 0.f || (extra && extra(p)); };
}

PlayerInput forwardX()
{
    PlayerInput in;
    in.move = { 0.f, 1.f };
    in.yaw = 0.f; // +X
    return in;
}

void run(Player& pl, const SolidTest& s, const PlayerInput& in, float seconds,
         const PlayerParams& p = {})
{
    for (float t = 0.f; t < seconds; t += kDt)
        pl.step(s, in, p, kDt);
}

} // namespace

TEST_CASE("game player: falls and comes to rest on the floor")
{
    Player pl;
    pl.pos = { 0.f, 3.f, 0.f };
    run(pl, ground(), {}, 2.0f);
    CHECK(pl.onGround);
    CHECK(pl.pos.y == doctest::Approx(0.f).epsilon(0.01));
    CHECK(std::abs(pl.pos.y) < 0.06f);
    CHECK(pl.vel.y == doctest::Approx(0.f));
}

TEST_CASE("game player: walks forward along the yaw and strafes right")
{
    Player pl;
    run(pl, ground(), forwardX(), 1.0f);
    CHECK(pl.pos.x == doctest::Approx(3.0f).epsilon(0.1));
    CHECK(std::abs(pl.pos.z) < 0.01f);
    CHECK(pl.walked == doctest::Approx(3.0f).epsilon(0.1));

    Player side;
    PlayerInput in;
    in.move = { 1.f, 0.f };
    run(side, ground(), in, 1.0f); // facing +X, right is +Z
    CHECK(side.pos.z > 2.5f);
}

TEST_CASE("game player: a wall stops the body and it slides along it")
{
    const SolidTest s = ground([](const glm::vec3& p) { return p.x > 1.0f; });
    Player pl;
    PlayerInput in = forwardX();
    in.yaw = 0.7853982f; // 45 degrees towards +Z
    run(pl, s, in, 2.0f);
    CHECK(pl.pos.x <= 1.0f - 0.25f + 0.06f);
    CHECK(pl.pos.x > 0.6f);
    CHECK(pl.pos.z > 2.0f);
}

TEST_CASE("game player: climbs a 0.4 m step but not a 0.6 m one")
{
    const auto stepAt = [](float h) {
        return ground([h](const glm::vec3& p) { return p.x > 1.0f && p.y < h; });
    };
    Player low;
    run(low, stepAt(0.4f), forwardX(), 1.0f);
    CHECK(low.pos.x > 2.0f);
    CHECK(low.pos.y == doctest::Approx(0.4f).epsilon(0.15));
    Player high;
    run(high, stepAt(0.6f), forwardX(), 1.0f);
    CHECK(high.pos.x < 1.0f);
    CHECK(high.pos.y < 0.1f);
}

TEST_CASE("game player: a jump rises about 0.8 m and lands again")
{
    Player pl;
    run(pl, ground(), {}, 0.2f);
    PlayerInput jump;
    jump.jump = true;
    pl.step(ground(), jump, {}, kDt);
    CHECK(pl.jumped);
    float top = 0.f;
    bool landed = false;
    for (int i = 0; i < 120; ++i) {
        pl.step(ground(), {}, {}, kDt);
        top = std::max(top, pl.pos.y);
        landed = landed || pl.landed;
    }
    CHECK(top > 0.6f);
    CHECK(top < 1.0f);
    CHECK(landed);
    CHECK(pl.onGround);
}

TEST_CASE("game player: no step-up while airborne")
{
    const SolidTest s = ground([](const glm::vec3& p) { return p.x > 1.0f && p.y < 3.0f; });
    Player pl;
    pl.pos = { 0.6f, 2.7f, 0.f }; // 0.3 m below the ledge top, falling
    run(pl, s, forwardX(), 0.15f);
    CHECK(pl.pos.x < 0.80f);
}

TEST_CASE("game player: a one-voxel floor survives a half-second hitch")
{
    const SolidTest s = [](const glm::vec3& p) { return p.y > -0.1f && p.y < 0.f; };
    Player pl;
    pl.pos = { 0.f, 4.f, 0.f };
    for (int i = 0; i < 12; ++i)
        pl.step(s, {}, {}, 0.5f);
    CHECK(pl.pos.y > -0.05f);
    CHECK(pl.onGround);
}

TEST_CASE("game player: floats in deep water with the eye above the surface")
{
    const SolidTest s = [](const glm::vec3& p) { return p.y < -6.f; };
    PlayerParams prm;
    Player pl;
    pl.pos = { 0.f, 0.f, 0.f }; // water surface at -0.9
    run(pl, s, {}, 6.0f, prm);
    CHECK(pl.inWater);
    CHECK(pl.eyePos(prm).y > prm.waterLevel);
    CHECK(pl.pos.y < prm.waterLevel - 0.8f);
    // swimming is slower than walking
    const float x0 = pl.pos.x;
    run(pl, s, forwardX(), 1.0f, prm);
    CHECK(pl.pos.x - x0 < prm.walkSpeed * 0.85f);
    CHECK(pl.pos.x - x0 > 0.5f);
}

TEST_CASE("game player: the dive key takes the head under, look and forward swim in three dimensions")
{
    const SolidTest s = [](const glm::vec3& p) { return p.y < -6.f; };
    PlayerParams prm;
    Player pl;
    pl.pos = { 0.f, 0.f, 0.f };
    run(pl, s, {}, 6.0f, prm);
    REQUIRE(pl.eyePos(prm).y > prm.waterLevel); // floating, the head out
    // hold the dive key: the head goes below the surface and keeps going
    PlayerInput dive;
    dive.dive = true;
    run(pl, s, dive, 2.5f, prm);
    CHECK(pl.eyePos(prm).y < prm.waterLevel - 0.3f);
    // let go: a lungful of air is lighter than water, so one drifts up
    const float deep = pl.pos.y;
    run(pl, s, {}, 3.5f, prm); // the sink stops first, then it floats up
    CHECK(pl.pos.y > deep);
    // forward while looking down swims down; looking up swims up
    PlayerInput down = forwardX();
    down.pitch = -0.9f;
    const float y0 = pl.pos.y;
    run(pl, s, down, 1.5f, prm);
    CHECK(pl.pos.y < y0 - 0.5f);
    PlayerInput up = forwardX();
    up.pitch = 0.9f;
    const float y1 = pl.pos.y;
    run(pl, s, up, 1.5f, prm);
    CHECK(pl.pos.y > y1 + 0.5f);
    // out of air: a stroke for the surface, and the feet end up where one floats
    PlayerInput panic;
    panic.panic = true;
    run(pl, s, dive, 2.0f, prm);
    run(pl, s, panic, 6.0f, prm);
    CHECK(pl.eyePos(prm).y > prm.waterLevel - 0.1f);
}

TEST_CASE("game player: a swimmer cannot dive too deep or swim too far out")
{
    const SolidTest s = [](const glm::vec3& p) { return p.y < -20.f; };
    PlayerParams prm;
    prm.maxDive = 3.f;
    prm.swimLimit = 4.f;
    Player pl;
    pl.pos = { 0.f, -2.f, 0.f };
    PlayerInput dive;
    dive.dive = true;
    run(pl, s, dive, 6.0f, prm);
    CHECK(pl.pos.y == doctest::Approx(prm.waterLevel - prm.maxDive).epsilon(0.02));
    run(pl, s, forwardX(), 8.0f, prm);
    CHECK(pl.pos.x <= prm.swimLimit);
    CHECK(pl.pos.x > prm.swimLimit - 0.2f);
    // someone already outside (an old save) can swim back, not further out
    pl.pos.x = 6.f;
    run(pl, s, forwardX(), 1.0f, prm);
    CHECK(pl.pos.x == doctest::Approx(6.f));
    PlayerInput back = forwardX();
    back.move.y = -back.move.y;
    run(pl, s, back, 1.0f, prm);
    CHECK(pl.pos.x < 5.5f);
}

TEST_CASE("game player: an embedded start is lifted free")
{
    const SolidTest s = ground();
    Player pl;
    pl.pos = { 0.f, -1.0f, 0.f };
    REQUIRE(boxBlocked(s, pl.pos, 0.25f, 1.7f));
    REQUIRE(pl.unstick(s, {}));
    CHECK_FALSE(boxBlocked(s, pl.pos, 0.25f, 1.7f));
    CHECK(pl.pos.y < 0.2f);
    Player stuck;
    CHECK_FALSE(stuck.unstick([](const glm::vec3&) { return true; }, {}, 1.f));
}

namespace {

// Treads 0.22 m deep and 0.2 m high from x = 0.5 on, ten of them.
SolidTest stairs()
{
    return ground([](const glm::vec3& p) {
        if (p.x < 0.5f)
            return false;
        const float n = std::min(10.f, std::floor((p.x - 0.5f) / 0.22f) + 1.f);
        return p.y < 0.2f * n;
    });
}

struct Ride {
    float worstJump = 0.f; // largest change of the eye height in one frame
    float worstKink = 0.f; // largest change of that change
};

Ride rideEyes(Player& pl, const SolidTest& s, const PlayerInput& in, float seconds)
{
    const PlayerParams p;
    Ride r;
    float last = pl.eyePos(p).y, lastStep = 0.f;
    for (float t = 0.f; t < seconds; t += kDt) {
        pl.step(s, in, p, kDt);
        const float y = pl.eyePos(p).y;
        r.worstJump = std::max(r.worstJump, std::abs(y - last));
        r.worstKink = std::max(r.worstKink, std::abs((y - last) - lastStep));
        lastStep = y - last;
        last = y;
    }
    return r;
}

} // namespace

TEST_CASE("game player: the view climbs and descends stairs without jerks")
{
    const PlayerParams p;
    Player pl;
    run(pl, stairs(), {}, 0.2f);
    const Ride up = rideEyes(pl, stairs(), forwardX(), 1.2f);
    CAPTURE(up.worstJump);
    CAPTURE(up.worstKink);
    CHECK(pl.pos.y == doctest::Approx(2.0f).epsilon(0.02)); // it is at the top
    // the body steps 0.2 m at a time; the view must not
    CHECK(up.worstJump < 0.08f);
    CHECK(up.worstKink < 0.045f);
    run(pl, stairs(), {}, 0.6f); // standing still, the view settles on the body
    CHECK(pl.eyePos(p).y - pl.pos.y == doctest::Approx(p.eye).epsilon(0.01));

    PlayerInput back = forwardX();
    back.yaw = 3.14159265f;
    const Ride down = rideEyes(pl, stairs(), back, 1.2f);
    CAPTURE(down.worstJump);
    CAPTURE(down.worstKink);
    CHECK(pl.pos.y < 0.05f);
    CHECK(down.worstJump < 0.08f);
    CHECK(down.worstKink < 0.045f);
}

TEST_CASE("game player: a jump and a rescue move the view with the body")
{
    const PlayerParams p;
    Player pl;
    run(pl, ground(), {}, 0.5f);
    PlayerInput jump;
    jump.jump = true;
    pl.step(ground(), jump, p, kDt);
    for (int i = 0; i < 60; ++i) {
        pl.step(ground(), {}, p, kDt);
        CHECK(pl.eyePos(p).y - pl.pos.y == doctest::Approx(p.eye).epsilon(0.001));
    }
    Player stuck;
    run(stuck, stairs(), forwardX(), 0.5f); // mid-stair: the view still lags
    stuck.pos = { 0.f, -0.5f, 0.f };
    REQUIRE(stuck.unstick(ground(), p));
    CHECK(stuck.eyePos(p).y - stuck.pos.y == doctest::Approx(p.eye).epsilon(0.001));
}

namespace {
// a pit 1 m wide: floor at 0, rim at 2 m
SolidTest pit()
{
    return [](const glm::vec3& p) {
        return p.y < 0.f || (p.y < 2.f && std::hypot(p.x, p.z) > 0.5f);
    };
}
} // namespace

TEST_CASE("game player: holding jump in a deep pit climbs out of it")
{
    Player pl;
    pl.pos = { 0.f, 0.f, 0.f };
    PlayerInput in = forwardX();
    in.jump = true;
    float best = 0.f;
    for (int i = 0; i < 300; ++i) {
        pl.step(pit(), in, {}, kDt);
        if (pl.pos.x > 0.8f)
            break;
        best = std::max(best, pl.pos.y);
    }
    CHECK(pl.pos.x > 0.8f);  // out over the rim
    CHECK(pl.pos.y > 1.9f);
}

TEST_CASE("game player: without jump the pit holds, and a jump on open ground stays a jump")
{
    Player pl;
    pl.pos = { 0.f, 0.f, 0.f };
    run(pl, pit(), forwardX(), 2.f);
    CHECK(pl.pos.y < 0.5f);
    Player open;
    PlayerInput hop;
    hop.jump = true;
    float high = 0.f;
    for (int i = 0; i < 120; ++i) {
        open.step(ground(), hop, {}, kDt);
        high = std::max(high, open.pos.y);
    }
    CHECK(high < 1.1f);
}

namespace {
const std::vector<vf::game::Climbable> kPalm { { { 1.0f, 0.f, 0.f }, 6.f, 0.2f } };
}

TEST_CASE("game player: forward at a palm climbs it, back comes down, the top holds")
{
    Player pl;
    pl.pos = { 0.4f, 0.f, 0.f };
    PlayerInput in = forwardX(); // facing the trunk
    bool handled = false;
    for (int i = 0; i < 60; ++i)
        handled = pl.stepClimb(ground(), kPalm, in, {}, kDt);
    CHECK(handled);
    CHECK(pl.onTrunk);
    CHECK(pl.pos.y > 0.8f);
    for (int i = 0; i < 600; ++i)
        pl.stepClimb(ground(), kPalm, in, {}, kDt);
    CHECK(pl.pos.y == doctest::Approx(6.f - 2.2f).epsilon(0.02));
    in.move = { 0.f, -1.f };
    for (int i = 0; i < 600; ++i)
        pl.stepClimb(ground(), kPalm, in, {}, kDt);
    CHECK_FALSE(pl.onTrunk);
    CHECK(pl.pos.y == doctest::Approx(0.f).epsilon(0.02));
}

TEST_CASE("game player: coming down, the climb ends on ground higher than the palm's foot")
{
    // the ground on this side of the trunk lies 0.5 m above its base
    const SolidTest bank = ground([](const glm::vec3& q) { return q.y < 0.5f; });
    Player pl;
    pl.pos = { 0.4f, 0.5f, 0.f };
    PlayerInput in = forwardX();
    for (int i = 0; i < 90; ++i)
        pl.stepClimb(bank, kPalm, in, {}, kDt);
    REQUIRE(pl.pos.y > 1.5f);
    in.move = { 0.f, -1.f };
    for (int i = 0; i < 300 && pl.stepClimb(bank, kPalm, in, {}, kDt); ++i) {
    }
    CHECK_FALSE(pl.onTrunk);
    CHECK(pl.onGround);
    CHECK_FALSE(boxBlocked(bank, pl.pos, PlayerParams {}.radius, PlayerParams {}.height));
    CHECK(pl.pos.y == doctest::Approx(0.5f).epsilon(0.1));
}

TEST_CASE("game player: jumping lets go of the palm; a weak or far player cannot climb")
{
    Player pl;
    pl.pos = { 0.4f, 0.f, 0.f };
    PlayerInput in = forwardX();
    for (int i = 0; i < 120; ++i)
        pl.stepClimb(ground(), kPalm, in, {}, kDt);
    in.jump = true;
    CHECK_FALSE(pl.stepClimb(ground(), kPalm, in, {}, kDt));
    CHECK_FALSE(pl.onTrunk);
    const float from = pl.pos.y;
    run(pl, ground(), {}, 2.f); // falls, unharmed
    CHECK(from > 1.5f);
    CHECK(pl.onGround);

    Player weak;
    weak.pos = { 0.4f, 0.f, 0.f };
    PlayerInput tired = forwardX();
    tired.mayClimb = false;
    CHECK_FALSE(weak.stepClimb(ground(), kPalm, tired, {}, kDt));
    Player far;
    far.pos = { -2.f, 0.f, 0.f };
    CHECK_FALSE(far.stepClimb(ground(), kPalm, forwardX(), {}, kDt));
    Player away;
    away.pos = { 0.4f, 0.f, 0.f };
    PlayerInput back = forwardX();
    back.yaw = 3.14159f; // looking away
    CHECK_FALSE(away.stepClimb(ground(), kPalm, back, {}, kDt));
}

TEST_CASE("game player: the kiss shot eases to her face and back")
{
    const glm::vec3 from(2.0f, 1.6f, 0.0f);
    const glm::vec3 face(0.0f, 1.85f, 0.0f);
    const vf::game::KissShot start = vf::game::kissShotPose(0.f, from, 3.13f, 0.05f, face);
    CHECK(glm::length(start.pos - from) < 1e-5f);
    CHECK(std::abs(start.yaw - 3.13f) < 1e-5f);
    const vf::game::KissShot mid = vf::game::kissShotPose(0.5f, from, 3.13f, 0.05f, face);
    const float dist = glm::length(mid.pos - face);
    CHECK(dist > 0.47f);
    CHECK(dist < 0.63f);
    // looking at her face (core/camera forward convention)
    const glm::vec3 fwd(std::cos(mid.pitch) * std::cos(mid.yaw), std::sin(mid.pitch),
                        std::cos(mid.pitch) * std::sin(mid.yaw));
    const glm::vec3 toFace = glm::normalize(face - mid.pos);
    CHECK(glm::dot(fwd, toFace) > 0.99f);
    const vf::game::KissShot end = vf::game::kissShotPose(1.f, from, 3.13f, 0.05f, face);
    CHECK(glm::length(end.pos - from) < 1e-4f);
    CHECK(std::abs(end.yaw - 3.13f) < 1e-4f);
    // yaw takes the short way round (never spins the long way through her)
    const vf::game::KissShot wrap = vf::game::kissShotPose(0.5f, from, -3.13f, 0.f, face);
    CHECK(std::abs(wrap.yaw) > 3.0f);
}
