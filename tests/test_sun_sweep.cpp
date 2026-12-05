// Which surfels have their sun shadow retested this frame (voxel/sun_sweep.hpp).
#include <doctest/doctest.h>

#include <voxel/sun_sweep.hpp>

#include <glm/glm.hpp>

#include <cmath>
#include <vector>

using vf::voxel::SunSweep;
using vf::voxel::SweepRange;

namespace {
glm::vec3 sunAt(float degrees)
{
    const float r = glm::radians(degrees);
    return { std::cos(r), std::sin(r), 0.f };
}
} // namespace

TEST_CASE("sun sweep: nothing to do while the sun stands where it was baked")
{
    SunSweep s;
    s.reset(sunAt(30.f), 1000);
    CHECK(s.next(sunAt(30.f), 100).count == 0);
    CHECK(s.next(sunAt(30.3f), 100).count == 0); // under half a degree
}

TEST_CASE("sun sweep: a turned sun covers every slot once, with one fixed direction")
{
    SunSweep s;
    s.reset(sunAt(30.f), 250);
    std::vector<int> hits(250, 0);
    for (int frame = 0; frame < 3; ++frame) {
        // the sun creeps on while the sweep runs
        const SweepRange r = s.next(sunAt(32.f + 0.1f * float(frame)), 100);
        REQUIRE(r.count > 0);
        for (uint32_t i = r.first; i < r.first + r.count; ++i)
            ++hits[i];
        CHECK(glm::dot(s.sweepSun(), sunAt(32.f)) == doctest::Approx(1.f));
    }
    for (int h : hits)
        CHECK(h == 1);
    CHECK(s.next(sunAt(32.2f), 100).count == 0);
}

TEST_CASE("sun sweep: a turn during a sweep is picked up by the next one")
{
    SunSweep s;
    s.reset(sunAt(30.f), 200);
    CHECK(s.next(sunAt(32.f), 100).first == 0);
    CHECK(s.next(sunAt(40.f), 100).first == 100);
    const SweepRange r = s.next(sunAt(40.f), 100);
    CHECK(r.first == 0);
    CHECK(r.count == 100);
    CHECK(glm::dot(s.sweepSun(), sunAt(40.f)) == doctest::Approx(1.f));
}

TEST_CASE("sun sweep: rewritten surfels are swept again from the first slot")
{
    SunSweep s;
    s.reset(sunAt(30.f), 200);
    s.invalidate();
    CHECK(s.next(sunAt(30.f), 150).count == 150);
    s.invalidate(); // an edit lands half way through
    const SweepRange r = s.next(sunAt(30.f), 150);
    CHECK(r.first == 0);
    CHECK(r.count == 150);
}

TEST_CASE("sun sweep: no slots, no budget, nothing to do")
{
    SunSweep s;
    s.reset(sunAt(30.f), 0);
    s.invalidate();
    CHECK(s.next(sunAt(60.f), 100).count == 0);
    s.reset(sunAt(30.f), 10);
    s.invalidate();
    CHECK(s.next(sunAt(60.f), 0).count == 0);
}

TEST_CASE("sun sweep: a grown surfel buffer is swept again")
{
    SunSweep s;
    s.reset(sunAt(30.f), 100);
    CHECK(s.next(sunAt(30.f), 100).count == 0);
    s.resize(160);
    CHECK(s.next(sunAt(30.f), 1000).count == 160);
}
