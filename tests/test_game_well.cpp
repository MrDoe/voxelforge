// The well (game/well.hpp): when a dug hole can become one, and its wall.
#include <doctest/doctest.h>

#include <game/well.hpp>

#include <cmath>
#include <set>
#include <tuple>

using vf::game::CellQuery;
using vf::game::cellCentre;
using vf::game::cellOf;
using vf::game::DigCell;
using vf::game::findWellSite;
using vf::game::planRing;
using vf::game::planShaft;
using vf::game::ringBlocks;
using vf::game::WellDef;
using vf::game::WellSite;
using vf::game::WellSpot;

namespace {

// Level ground at y = `top` of material `mat`, with a round hole of `radius`
// at the origin down to `floor`.
CellQuery land(float top, int mat, float radius, float floor)
{
    return [=](int x, int y, int z) {
        const glm::vec3 p = cellCentre({ x, y, z });
        DigCell c;
        c.solid = p.y < top && !(std::hypot(p.x, p.z) < radius && p.y > floor);
        c.mat = mat;
        return c;
    };
}

const glm::ivec3 kAt = cellOf({ 0.05f, 0.2f, 0.05f });

WellDef wellDef()
{
    WellDef w;
    w.enabled = true;
    return w;
}

} // namespace

TEST_CASE("well: a hole in the grass that reaches water is a site")
{
    const auto s = findWellSite(land(0.5f, 0, 0.5f, -1.3f), kAt, wellDef());
    REQUIRE(s);
    CHECK(s->spot == WellSpot::Ready);
    const glm::vec3 c = cellCentre(s->centre);
    CHECK(std::hypot(c.x, c.z) < 0.12f);
    CHECK(cellCentre({ 0, s->top, 0 }).y == doctest::Approx(0.45f).epsilon(0.01));
    CHECK(cellCentre({ 0, s->bottom, 0 }).y < -0.9f);
}

TEST_CASE("well: the same hole in sand is refused, a shallow one is not yet a site")
{
    const auto sand = findWellSite(land(0.5f, 3, 0.5f, -1.3f), kAt, wellDef());
    REQUIRE(sand);
    CHECK(sand->spot == WellSpot::NotGrass);
    CHECK_FALSE(findWellSite(land(0.5f, 0, 0.5f, -0.4f), kAt, wellDef()));
    // open sea or beach below the water level is no hole
    CHECK_FALSE(findWellSite(land(-1.5f, 3, 0.f, -2.f), kAt, wellDef()));
}

TEST_CASE("well: the wall is four rings around the shaft, from the water to above the ground")
{
    const WellDef def = wellDef();
    const auto s = findWellSite(land(0.5f, 0, 0.5f, -1.3f), kAt, def);
    REQUIRE(s);
    std::set<std::tuple<int, int, int>> seen;
    int lowest = 1 << 20, highest = -(1 << 20);
    for (int ring = 0; ring < def.rings; ++ring) {
        const auto cells = planRing(*s, ring, def);
        REQUIRE_FALSE(cells.empty());
        for (const glm::ivec3& c : cells) {
            CHECK(seen.insert({ c.x, c.y, c.z }).second);
            const glm::vec3 p = cellCentre(c) - cellCentre(s->centre);
            const float r = std::hypot(p.x, p.z);
            CHECK(r >= def.radius - 0.001f);
            CHECK(r <= def.radius + 0.2f + 0.001f);
            lowest = std::min(lowest, c.y);
            highest = std::max(highest, c.y);
        }
    }
    CHECK(lowest == s->bottom);
    CHECK(highest == s->top + 3);
    for (const glm::ivec3& c : planShaft(*s, def))
        CHECK_FALSE(seen.count({ c.x, c.y, c.z }));
}

TEST_CASE("well: a ring that would close on the player is noticed")
{
    const WellDef def = wellDef();
    const auto s = findWellSite(land(0.5f, 0, 0.5f, -1.3f), kAt, def);
    REQUIRE(s);
    const auto top = planRing(*s, def.rings - 1, def);
    const glm::vec3 c = cellCentre(s->centre);
    // standing where the wall comes
    CHECK(ringBlocks(top, { c.x + 0.45f, 0.5f, c.z }, 0.25f, 1.7f));
    // standing a metre away
    CHECK_FALSE(ringBlocks(top, { c.x + 1.2f, 0.5f, c.z }, 0.25f, 1.7f));
}
