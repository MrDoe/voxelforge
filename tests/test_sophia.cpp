// Sophia's answers (game/sophia_intent) and the mixer's mouth level.
#include "audio/mixer.hpp"
#include "game/sophia_intent.hpp"
#include "game/walk_path.hpp"
#include "voxel/glb_mesh.hpp"
#include "voxel/micro_behaviour.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <vector>

using namespace vf::game;

TEST_CASE("sophia: a model answer is words and a known deed")
{
    const std::vector<std::string> known { "come", "chop_wood" };
    SophReply r = parseSophiaReply(R"({"say": "On it.", "action": "chop_wood"})", known);
    CHECK(r.say == "On it.");
    CHECK(r.action == "chop_wood");
    r = parseSophiaReply("```json\n{\"action\":\"COME\",\"say\":\"Sophia: \\\"Here\\\" I am\"}\n```",
                         known);
    CHECK(r.say == "\"Here\" I am");
    CHECK(r.action == "come");
    r = parseSophiaReply(R"({"say": "No.", "action": "fly"})", known);
    CHECK(r.action == "none"); // an invented deed does nothing
    r = parseSophiaReply("I am only talking.", known);
    CHECK(r.say == "I am only talking.");
    CHECK(r.action == "none");
    r = parseSophiaReply(R"({"say": "cut off)", known);
    CHECK(r.say.empty()); // a broken object is never read aloud
}

TEST_CASE("sophia: a plain request is understood without the model")
{
    const std::vector<SophPhrase> words { { "chop_wood", { "wood" } }, { "follow", { "follow" } } };
    CHECK(sophiaActionFromRequest("Could you get some WOOD?", words) == "chop_wood");
    CHECK(sophiaActionFromRequest("follow me", words) == "follow");
    CHECK(sophiaActionFromRequest("nice day", words) == "none");
}

TEST_CASE("mixer: the speaking level follows the loudness of the line")
{
    vf::audio::Mixer m;
    // half a second loud, half a second silent
    vf::audio::Clip c;
    const size_t half = 24000;
    c.pcm.assign(half * 2, 0);
    for (size_t i = 0; i < half; ++i)
        c.pcm[i] = int16_t(i % 2 ? 12000 : -12000);
    m.define("voice:x", { c });
    CHECK(m.speakingLevel() < 0.f); // silent: no line
    m.say("voice:x");
    std::vector<float> out(2 * 4800);
    m.render(out.data(), 4800);
    CHECK(m.speakingLevel() > 0.8f);
    for (int i = 0; i < 6; ++i)
        m.render(out.data(), 4800);
    CHECK(m.speakingLevel() < 0.2f);
}

TEST_CASE("walk path: round a wall, never over water")
{
    // flat ground at 0.5, a wall along z = 0 with its gap far to the east
    const auto solid = [](const glm::vec3& p) {
        if (p.y < 0.5f)
            return true;
        return std::abs(p.z) < 0.3f && p.x < 3.f && p.y < 3.f;
    };
    const auto path = findWalkPath(solid, { 0.f, 0.5f, -3.f }, { 0.f, 3.f }, 0.4f);
    REQUIRE(!path.empty());
    CHECK(glm::distance(path.back(), glm::vec2(0.f, 3.f)) <= 0.4f);
    float east = 0.f;
    for (const glm::vec2 p : path)
        east = std::max(east, p.x);
    CHECK(east > 3.f); // it went round
    const auto pond = [](const glm::vec3& p) { return p.y < (std::abs(p.z) < 1.f ? 0.1f : 0.5f); };
    const auto dry = findWalkPath(pond, { 0.f, 0.5f, -3.f }, { 0.f, 3.f }, 0.4f);
    for (const glm::vec2 p : dry)
        CHECK(p.y < -0.9f); // it stops at the shore
}

namespace {

using Solid = std::function<bool(const glm::vec3&)>;

// Flat ground at 0.5.
bool ground(const glm::vec3& p) { return p.y < 0.5f; }

// Sweep a body 0.4 m wide along the route, much finer than the search looks,
// and count the places where it is inside something.
int bodyHits(const Solid& solid, glm::vec2 at, const std::vector<glm::vec2>& path)
{
    int hits = 0;
    for (const glm::vec2 next : path) {
        const float len = glm::distance(at, next);
        for (float t = 0.f; t <= len; t += 0.03f) {
            const glm::vec2 q = len > 0.f ? glm::mix(at, next, t / len) : at;
            bool in = false;
            for (float dx = -0.2f; dx <= 0.2f && !in; dx += 0.04f)
                for (float dz = -0.2f; dz <= 0.2f && !in; dz += 0.04f)
                    for (float y = 1.0f; y <= 2.0f && !in; y += 0.05f)
                        in = dx * dx + dz * dz <= 0.04f && solid({ q.x + dx, y, q.y + dz });
            hits += in ? 1 : 0;
        }
        at = next;
    }
    return hits;
}

} // namespace

TEST_CASE("walk path: open ground is crossed in a straight line")
{
    const auto path = findWalkPath(ground, { 0.f, 0.5f, 0.f }, { 7.f, 3.f }, 0.4f);
    REQUIRE(!path.empty());
    CHECK(path.size() <= 2); // not a staircase of grid steps
    CHECK(glm::distance(path.back(), glm::vec2(7.f, 3.f)) <= 0.4f);
}

TEST_CASE("walk path: a thin wall between two grid cells is not walked through")
{
    const Solid wall = [](const glm::vec3& p) {
        return ground(p) || (p.z > 0.32f && p.z < 0.42f && p.x < 2.f && p.y < 3.f);
    };
    const auto path = findWalkPath(wall, { 0.f, 0.5f, -2.f }, { 0.f, 2.5f }, 0.4f);
    REQUIRE(!path.empty());
    CHECK(glm::distance(path.back(), glm::vec2(0.f, 2.5f)) <= 0.4f);
    CHECK(bodyHits(wall, { 0.f, -2.f }, path) == 0);
}

TEST_CASE("walk path: a rail at hip height is gone round")
{
    const Solid rail = [](const glm::vec3& p) {
        return ground(p) ||
               (std::abs(p.z) < 0.08f && p.x > -3.f && p.x < 1.5f && p.y > 1.16f && p.y < 1.3f);
    };
    const auto path = findWalkPath(rail, { 0.f, 0.5f, -2.f }, { 0.f, 2.f }, 0.4f);
    REQUIRE(!path.empty());
    CHECK(glm::distance(path.back(), glm::vec2(0.f, 2.f)) <= 0.4f);
    CHECK(bodyHits(rail, { 0.f, -2.f }, path) == 0);
}

TEST_CASE("walk path: no corner of a trunk is clipped")
{
    // trunks 0.3 m across, scattered (edges on the voxel grid, as in the world)
    const Solid grove = [](const glm::vec3& p) {
        if (ground(p))
            return true;
        for (const glm::vec2 c : { glm::vec2(1.35f, 1.15f), glm::vec2(2.25f, 2.65f),
                                   glm::vec2(3.65f, 2.25f), glm::vec2(2.95f, 0.75f),
                                   glm::vec2(4.45f, 3.95f), glm::vec2(3.15f, 3.85f) })
            if (std::abs(p.x - c.x) < 0.15f && std::abs(p.z - c.y) < 0.15f && p.y < 3.f)
                return true;
        return false;
    };
    const auto path = findWalkPath(grove, { 0.f, 0.5f, 0.f }, { 5.f, 4.5f }, 0.4f);
    REQUIRE(!path.empty());
    CHECK(glm::distance(path.back(), glm::vec2(5.f, 4.5f)) <= 0.4f);
    CHECK(bodyHits(grove, { 0.f, 0.f }, path) == 0);
}

TEST_CASE("walk path: a goal on a deck is not reached under the deck")
{
    // Deck slab top at 2.5 over open ground (1.8 m clear beneath it), with a
    // ramp up its east side. The goal is ON the deck; the ground beneath it is
    // plan-identical. In plan view only, the search used to stop under the
    // deck ("arrived") and she then pushed at the wall/floor from there.
    const Solid deck = [](const glm::vec3& p) {
        if (ground(p))
            return true;
        if (p.x > -3.f && p.x < 3.f && p.z > -3.f && p.z < 3.f && p.y > 2.3f &&
            p.y < 2.5f)
            return true; // the deck slab
        if (p.z > -0.5f && p.z < 0.5f && p.x >= 3.f && p.x <= 7.f) {
            const float top = 2.5f - (p.x - 3.f) * 0.4f; // ramp down eastward
            if (p.y < top)
                return true;
        }
        return false;
    };
    const auto under = findWalkPath(deck, { -6.f, 0.5f, 0.f }, { 0.f, 0.f }, 0.4f);
    REQUIRE(!under.empty());
    float eastPlan = 0.f;
    for (const glm::vec2 p : under)
        eastPlan = std::max(eastPlan, p.x);
    CHECK(eastPlan < 1.f); // plan-only: straight under the deck

    const auto path =
        findWalkPath(deck, { -6.f, 0.5f, 0.f }, { 0.f, 0.f }, 0.4f, 2.5f);
    REQUIRE(!path.empty());
    CHECK(glm::distance(path.back(), glm::vec2(0.f, 0.f)) <= 0.4f);
    float east = 0.f;
    for (const glm::vec2 p : path)
        east = std::max(east, p.x);
    CHECK(east > 4.f); // height-aware: round and up the ramp, back on the deck
}

TEST_CASE("walk plan: a door-sized gap missed by the coarse grid is found at full body width")
{
    // A 0.7 m gap centred at x = 0.25: the 0.5 m grid's centres (x = 0, 0.5,
    // ...) all miss the 0.26 m body band, while a 0.25 m grid reaches it.
    // The walker must keep its full radius rather than thinning to thread it.
    const Solid wall = [](const glm::vec3& p) {
        if (ground(p))
            return true;
        if (p.y >= 3.f || std::abs(p.z) > 0.08f)
            return false;
        return p.x < -0.1f || p.x > 0.6f;
    };
    const WalkPlan plan = planWalkPath(wall, { 0.f, 0.5f, -2.f }, { 0.f, 2.f }, 0.4f);
    REQUIRE(!plan.points.empty());
    CHECK(plan.reached);
    CHECK(glm::distance(plan.points.back(), glm::vec2(0.f, 2.f)) <= 0.4f);
    CHECK(bodyHits(wall, { 0.f, -2.f }, plan.points) == 0);
}

TEST_CASE("walk plan: tells a reached goal from the nearest reachable shore")
{
    const Solid pond = [](const glm::vec3& p) {
        return p.y < (std::abs(p.z) < 1.f ? 0.1f : 0.5f);
    };
    const WalkPlan stopped = planWalkPath(pond, { 0.f, 0.5f, -3.f }, { 0.f, 3.f }, 0.4f);
    CHECK_FALSE(stopped.reached);
    CHECK(!stopped.points.empty()); // it still finds the way to the shore
    const WalkPlan open = planWalkPath(ground, { 0.f, 0.5f, -3.f }, { 0.f, 3.f }, 0.4f);
    CHECK(open.reached);
    REQUIRE(!open.points.empty());
    CHECK(glm::distance(open.points.back(), glm::vec2(0.f, 3.f)) <= 0.4f);
    const WalkPlan here = planWalkPath(ground, { 0.f, 0.5f, 0.f }, { 0.2f, 0.f }, 0.4f);
    CHECK(here.alreadyThere);
    CHECK(here.reached);
    CHECK(here.points.empty());
}

TEST_CASE("walking a route: the follower aims ahead and does not cut a sharp corner")
{
    const WalkFollow straight =
        followWalkPath({ { 5.f, 0.f } }, 0, { 0.f, 0.f }, { 1.f, 0.f }, 1.f);
    CHECK_FALSE(straight.done);
    CHECK(straight.aim.x == doctest::Approx(2.f).epsilon(1e-4));
    CHECK(straight.aim.y == doctest::Approx(0.f).epsilon(1e-4));
    CHECK(straight.crossTrack == doctest::Approx(0.f).epsilon(1e-4));

    const std::vector<glm::vec2> corner { { 2.f, 0.f }, { 2.f, 2.f } };
    const WalkFollow turn =
        followWalkPath(corner, 0, { 0.f, 0.f }, { 1.f, 0.f }, 1.2f);
    CHECK(turn.aim.x == doctest::Approx(2.f).epsilon(1e-4));
    CHECK(turn.aim.y == doctest::Approx(0.f).epsilon(1e-4)); // corner, not past it

    const WalkFollow off =
        followWalkPath({ { 0.f, 4.f } }, 0, { 0.f, 1.f }, { 0.4f, 1.f }, 1.f);
    CHECK(off.crossTrack == doctest::Approx(0.4f).epsilon(1e-4));
    CHECK(off.aim.x == doctest::Approx(0.f).epsilon(1e-4));
    CHECK(off.aim.y == doctest::Approx(2.f).epsilon(1e-4));

    const WalkFollow done = followWalkPath(corner, 2, { 2.f, 0.f }, { 2.f, 2.f }, 1.f);
    CHECK(done.done);
    CHECK(done.aim.x == doctest::Approx(2.f).epsilon(1e-4));
    CHECK(done.aim.y == doctest::Approx(2.f).epsilon(1e-4));
}

TEST_CASE("micro behaviour: a person turns round briskly, but not on a pin")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 1.2 2 1.15"));
    b.reset(glm::vec3(0.f), 0.f);
    b.rig.legCount = 2;
    b.command = MicroBehaviour::Command::Walk;
    b.heading = 0.f;
    b.headingTarget = 3.0f;
    b.hasHeadingTarget = true;
    float t = 0.f, peak = 0.f, jump = 0.f, last = 0.f;
    while (t < 8.f && b.hasHeadingTarget) {
        b.update(1.f / 60.f);
        t += 1.f / 60.f;
        peak = std::max(peak, std::abs(b.yawVel));
        jump = std::max(jump, std::abs(b.yawVel - last));
        last = b.yawVel;
    }
    CHECK(t < 2.2f);             // about two seconds for an about-face
    CHECK(peak > 2.0f);
    CHECK(peak < 2.5f);          // never a spin: the feet must keep up
    CHECK(jump <= 8.5f / 60.f); // eased into and out of
}

TEST_CASE("micro behaviour: a person walks on through a gentle corner")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 1.2 2 1.15"));
    b.reset(glm::vec3(0.f), 0.f);
    b.rig.legCount = 2;
    b.command = MicroBehaviour::Command::Walk;
    b.heading = 0.f;
    b.headingTarget = 0.6f;
    b.hasHeadingTarget = true;
    for (int i = 0; i < 60; ++i)
        b.update(1.f / 60.f);
    CHECK(glm::length(glm::vec2(b.offset.x, b.offset.z)) > 0.95f); // of 1.2 m
}

TEST_CASE("walking a route: on to the next turning point, not before she is at this one")
{
    const std::vector<glm::vec2> path { { 2.f, 0.f }, { 2.f, 2.f } };
    CHECK(nextTurnPoint(path, 0, { 0.f, 0.f }) == 0);
    CHECK(nextTurnPoint(path, 0, { 1.5f, 0.f }) == 0);   // half a metre short: keep on
    CHECK(nextTurnPoint(path, 0, { 1.8f, 0.05f }) == 1); // there
    CHECK(nextTurnPoint(path, 0, { 2.2f, 0.4f }) == 1);  // gone past it: do not go back
    CHECK(nextTurnPoint(path, 1, { 2.f, 1.9f }) == 2);   // the end
}

TEST_CASE("facing someone: the head follows first, the body only when it must")
{
    CHECK_FALSE(turnsBody(0.5f, false));  // a glance over the shoulder does it
    CHECK(turnsBody(1.0f, false));        // too far round for the neck
    CHECK(turnsBody(0.5f, true));         // once turning, finish the turn
    CHECK_FALSE(turnsBody(0.1f, true));   // there
    CHECK(turnsBody(-1.0f, false));       // either way
}

TEST_CASE("micro behaviour: her feet hold while she turns briskly")
{
    using namespace vf::voxel;
    GlbModel model;
    std::string err;
    REQUIRE(loadGlb(std::string(VOXELFORGE_ASSET_DIR) +
                        "/../scenery/LighthouseIsle/micro/sophia.glb",
                    model, err));
    GlbActor actor;
    REQUIRE(makeGlbActor(model, 1.15f, actor, err));
    // about-faces on the spot, then a walk with a sharp corner every 1.5 s:
    // the mean slide of a planted foot while the body is turning
    for (int walking = 0; walking < 2; ++walking) {
        MicroBehaviour b;
        REQUIRE(b.configure("grazer 1.2 3.5 1.15"));
        b.rig = actor.rig;
        const glm::vec3 at(-2.f, 0.55f, -21.f);
        placeMicroRig(b.rig, at);
        b.pivot = glm::vec3(actor.rig.center.x + at.x, 0.f, actor.rig.center.z + at.z);
        b.reset(glm::vec3(0.f), 0.f);
        b.command = walking ? MicroBehaviour::Command::Walk : MicroBehaviour::Command::Stop;
        std::vector<size_t> feet;
        for (size_t i = 0; i < b.rig.bones.size(); ++i)
            if (b.rig.bones[i].role == BoneRole::LowerLeg)
                feet.push_back(i);
        REQUIRE(feet.size() == 2);
        std::vector<glm::vec3> plant(feet.size());
        std::vector<bool> was(feet.size(), false);
        float slip = 0.f, side = 1.f;
        int n = 0;
        for (int fr = 0; fr < 20 * 60; ++fr) {
            if (fr % (walking ? 90 : 180) == 0) {
                b.headingTarget = b.heading + side * (walking ? 1.2f : 3.0f);
                b.hasHeadingTarget = true;
                side = -side;
            }
            b.update(1.f / 60.f);
            b.animateBones();
            for (size_t k = 0; k < feet.size(); ++k) {
                const size_t i = feet[k];
                const glm::vec3 foot = b.toWorld(b.boneRot[i] * b.rig.bones[i].b + b.boneXform[i]);
                const bool down = b.feet[size_t(b.rig.bones[i].parent)].stance;
                if (down && !was[k])
                    plant[k] = foot;
                if (down && std::abs(b.yawVel) > 0.3f) {
                    slip += glm::length(glm::vec2(foot.x - plant[k].x, foot.z - plant[k].z));
                    ++n;
                }
                was[k] = down;
            }
        }
        REQUIRE(n > 0);
        CAPTURE(walking);
        CHECK(slip / float(n) < (walking ? 0.013f : 0.006f));
    }
}

TEST_CASE("walk path: a search asks sparingly")
{
    int asked = 0;
    const Solid open = [&](const glm::vec3& p) {
        ++asked;
        return ground(p);
    };
    REQUIRE(!findWalkPath(open, { 0.f, 0.5f, 0.f }, { 12.f, 9.f }, 0.7f).empty());
    MESSAGE("open ground: " << asked);
    CHECK(asked < 20000);
    asked = 0;
    const Solid wall = [&](const glm::vec3& p) {
        ++asked;
        return ground(p) || (std::abs(p.z - 6.f) < 0.3f && p.x < 8.f && p.y < 3.f);
    };
    REQUIRE(!findWalkPath(wall, { 0.f, 0.5f, 0.f }, { 0.f, 14.f }, 0.7f).empty());
    MESSAGE("round a wall: " << asked);
    CHECK(asked < 200000); // detours cost the most: some 60 ms in the game
}

TEST_CASE("micro behaviour: turning back, a person does not swing wide")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 1.8 2 1.15"));
    b.reset(glm::vec3(0.f), 0.f);
    b.rig.legCount = 2;
    b.command = MicroBehaviour::Command::Walk;
    b.heading = 0.f; // facing +z, wanted: back the way she came
    float side = 0.f, ahead = 0.f;
    for (int i = 0; i < 180; ++i) {
        b.headingTarget = 3.1f;
        b.hasHeadingTarget = std::abs(std::remainder(3.1f - b.heading, 6.28318531f)) > 0.01f;
        b.update(1.f / 60.f);
        side = std::max(side, std::abs(b.offset.x));
        ahead = std::max(ahead, b.offset.z);
    }
    CHECK(side < 0.2f);  // a route keeps about this much room to a wall
    CHECK(ahead < 0.2f);
    CHECK(b.offset.z < -1.0f); // and then she is on her way
}

#include "voxel/arm_reach.hpp"

TEST_CASE("arm reach: the wrists of the first-person body go where the work is")
{
    using namespace vf::voxel;
    GlbModel model;
    std::string err;
    REQUIRE(loadGlb(std::string(VOXELFORGE_ASSET_DIR) + "/models/player_body.glb", model, err));
    GlbActor actor;
    REQUIRE(makeGlbActor(model, 1.0f, actor, err));
    const MicroRig& rig = actor.rig;
    // the arm links, by role: upper arm, forearm (child of an arm), hand
    std::vector<int> upper, fore;
    int chest = -1;
    for (size_t i = 0; i < rig.bones.size(); ++i) {
        const MicroBone& b = rig.bones[i];
        if (b.role != BoneRole::Arm)
            continue;
        if (rig.bones[size_t(b.parent)].role == BoneRole::Arm)
            fore.push_back(int(i));
        else {
            upper.push_back(int(i));
            chest = b.parent;
        }
    }
    REQUIRE(upper.size() == 2);
    REQUIRE(fore.size() == 2);
    for (size_t side = 0; side < 2; ++side) {
        const MicroBone& u = rig.bones[size_t(upper[side])];
        const MicroBone& f = rig.bones[size_t(fore[side])];
        const glm::vec3 shoulder = u.a, elbow = f.a;
        glm::vec3 wrist = f.b;
        for (const MicroBone& h : rig.bones)
            if (h.role == BoneRole::Hand && h.parent == fore[side])
                wrist = h.a;
        const float reach = glm::length(elbow - shoulder) + glm::length(wrist - elbow);
        const float out = shoulder.x < rig.center.x ? -1.f : 1.f;
        // chest high ahead, low ahead, down by the hip - with the chest bowed
        for (const glm::vec3 to : { glm::vec3(-0.12f * out, -0.12f, 0.33f),
                                    glm::vec3(-0.1f * out, -0.3f, 0.25f),
                                    glm::vec3(0.05f * out, -0.4f, 0.1f) }) {
            std::vector<glm::mat3> local(rig.bones.size(), glm::mat3(1.f));
            local[size_t(chest)] = boneEulerMatrix({ 20.f, 0.f, 0.f });
            std::vector<glm::mat3> rot;
            std::vector<glm::vec3> xform;
            composeBoneChain(rig, local, rot, xform);
            const glm::mat3 R = rot[size_t(chest)];
            const glm::vec3 t = xform[size_t(chest)];
            const glm::vec3 target = R * shoulder + t + to; // from the bowed shoulder
            const ArmPose arm = reachArm(shoulder, elbow, wrist,
                                         glm::transpose(R) * (target - t),
                                         { 0.6f * out, -1.f, -0.4f });
            local[size_t(upper[side])] = arm.upper;
            local[size_t(fore[side])] = arm.fore;
            composeBoneChain(rig, local, rot, xform);
            const glm::vec3 got = rot[size_t(fore[side])] * wrist + xform[size_t(fore[side])];
            CAPTURE(side);
            CAPTURE(to.z);
            CHECK(glm::distance(got, target) < 0.01f);
        }
        // out of reach: a straight arm towards it, and no nonsense
        const glm::vec3 far_ = shoulder + glm::vec3(0.f, 0.f, 3.f);
        const ArmPose arm = reachArm(shoulder, elbow, wrist, far_, { out, -1.f, 0.f });
        const glm::vec3 e = arm.upper * (elbow - shoulder) + shoulder;
        const glm::vec3 w = arm.upper * (arm.fore * (wrist - elbow)) + e;
        CHECK(glm::distance(w, shoulder) == doctest::Approx(reach).epsilon(0.01));
        CHECK(glm::distance(glm::normalize(w - shoulder), glm::vec3(0.f, 0.f, 1.f)) < 0.05f);
    }
}
