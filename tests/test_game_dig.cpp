// Spade, mark and region rules (game/dig.hpp) on synthetic cell worlds.
#include <doctest/doctest.h>

#include <game/dig.hpp>

#include <set>

using vf::game::cellCentre;
using vf::game::cellOf;
using vf::game::CellQuery;
using vf::game::DigCell;
using vf::game::planCross;
using vf::game::planDig;
using vf::game::planRegion;

namespace {
constexpr int kSand = 3, kRock = 4, kWood = 6;
}

TEST_CASE("game dig: cell mapping round-trips around the origin")
{
    CHECK(cellOf({ 0.01f, 0.01f, 0.01f }) == glm::ivec3(512, 512, 512));
    CHECK(cellOf({ -0.01f, 0.f, 0.f }).x == 511);
    const glm::ivec3 c(100, 600, 900);
    CHECK(cellOf(cellCentre(c)) == c);
}

TEST_CASE("game dig: only diggable terrain is removed and counted by material")
{
    // y <= 10: sand for x < 0, rock for x >= 0; one wooden object cell at origin
    const CellQuery q = [](int x, int y, int z) {
        DigCell c;
        c.solid = y <= 10;
        c.mat = x < 0 ? kSand : kRock;
        if (x == -1 && y == 10 && z == 0) {
            c.object = true;
            c.mat = kSand;
        }
        return c;
    };
    const auto plan = planDig(q, { 0, 10, 0 }, 0.6f, { kSand });
    CHECK_FALSE(plan.cells.empty());
    for (const glm::ivec3& c : plan.cells) {
        CHECK(c.x < 0);
        CHECK(c.y <= 10);
        CHECK_FALSE((c.x == -1 && c.y == 10 && c.z == 0));
        CHECK(glm::length(glm::vec3(c - glm::ivec3(0, 10, 0))) <= 3.01f);
    }
    CHECK(plan.removed.at(kSand) == int(plan.cells.size()));
    CHECK(plan.removed.count(kRock) == 0);
    CHECK(plan.refused > 0);
    const auto none = planDig(q, { 0, 10, 0 }, 0.6f, {});
    CHECK(none.cells.empty());
    const auto air = planDig(q, { 0, 100, 0 }, 0.6f, { kSand });
    CHECK(air.cells.empty());
    CHECK(air.refused == 0);
}

TEST_CASE("game dig: a cross follows the slope and skips objects")
{
    // terrain top rises one cell per x; a wood object covers z == 2
    const CellQuery q = [](int x, int y, int z) {
        DigCell c;
        c.solid = y <= x;
        c.mat = kSand;
        if (z == 2 && y == x + 1) {
            c.solid = true;
            c.object = true;
            c.mat = kWood;
        }
        return c;
    };
    const auto cells = planCross(q, { 0, 0, 0 }, 3);
    CHECK_FALSE(cells.empty());
    std::set<std::pair<int, int>> columns;
    for (const glm::ivec3& c : cells) {
        CHECK(c.y == c.x); // the surface cell of that column
        CHECK(c.z != 2);
        CHECK(columns.insert({ c.x, c.z }).second); // no duplicates
    }
    CHECK(columns.count({ 3, 3 }) == 1);
    CHECK(columns.count({ 3, -3 }) == 1);
    CHECK(columns.count({ 3, 0 }) == 0);
    CHECK(planCross(q, { 0, 0, 0 }, 3, 4).size() > cells.size());
}

TEST_CASE("game dig: a disk covers the terrain surface within its radius")
{
    const CellQuery q = [](int, int y, int) {
        DigCell c;
        c.solid = y <= 4;
        return c;
    };
    const auto cells = vf::game::planDisk(q, { 0, 6, 0 }, 3);
    CHECK(cells.size() == 29);
    for (const glm::ivec3& c : cells) {
        CHECK(c.y == 4);
        CHECK(c.x * c.x + c.z * c.z <= 9);
    }
}

TEST_CASE("game dig: a region paint picks one material inside the box")
{
    const CellQuery q = [](int x, int, int) {
        DigCell c;
        c.solid = true;
        c.object = true;
        c.mat = (x % 2) ? kRock : kWood;
        return c;
    };
    const auto cells = planRegion(q, { 0, 0, 0 }, { 3, 1, 1 }, kRock);
    CHECK(cells.size() == 8);
    for (const glm::ivec3& c : cells)
        CHECK((c.x == 1 || c.x == 3));
}
