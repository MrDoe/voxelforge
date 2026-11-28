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
