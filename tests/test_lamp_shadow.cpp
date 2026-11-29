// Lamp shadow maps (voxel/lamp_shadow.hpp): thin walls must stop light.
#include <doctest/doctest.h>

#include <voxel/common.hpp>
#include <voxel/lamp_shadow.hpp>
#include <voxel/voxel_field.hpp>

#include <cmath>
#include <vector>

using namespace vf::voxel;

namespace {
int cellOf(float m) { return int(std::floor((m + 0.5f * WORLD) / VOXEL)); }

std::vector<uint8_t> baked(const LightBlocker& blocks, glm::vec3 pos, float radius)
{
    std::vector<uint8_t> map(kShadowMapBytes);
    bakeLampShadow(blocks, pos, radius, map.data());
    return map;
}
const glm::vec3 kLamp(0.05f, 0.05f, 0.05f);
}

TEST_CASE("lamp shadow: a one-cell wall stops the light, open sides do not")
{
    const int wall = cellOf(1.05f);
    const auto map = baked([&](int x, int, int) { return x == wall; }, kLamp, 6.0f);
    const auto at = [&](glm::vec3 p) { return lampMapVisibility(map.data(), p - kLamp, 6.0f); };
    CHECK(at({ 0.8f, 0.0f, 0.0f }) == doctest::Approx(1.0f));
    CHECK(at({ 0.9f, 0.5f, -0.4f }) == doctest::Approx(1.0f)); // just in front of it
    CHECK(at({ -2.0f, 0.3f, 0.2f }) == doctest::Approx(1.0f));
    CHECK(at({ 1.5f, 0.0f, 0.0f }) == doctest::Approx(0.0f));
    for (float y = -1.2f; y <= 1.2f; y += 0.37f)
        for (float z = -1.2f; z <= 1.2f; z += 0.41f)
            CHECK(at({ 2.0f, y, z }) == doctest::Approx(0.0f));
}

TEST_CASE("lamp shadow: a thin slanted wall has no holes")
{
    // steps sideways one cell every three, like the shell of a turned building
    const auto map = baked(
        [](int x, int, int z) { return x == 524 + (z - 512) / 3; }, kLamp, 6.0f);
    for (float y = -1.0f; y <= 1.0f; y += 0.23f)
        for (float z = -1.5f; z <= 1.5f; z += 0.19f)
            CHECK(lampMapVisibility(map.data(), glm::vec3(3.0f, y, z) - kLamp, 6.0f) < 0.01f);
}

TEST_CASE("lamp shadow: the atlas keeps maps and redoes the ones an edit touches")
{
    bool wall = false;
    const LightBlocker blocks = [&](int x, int, int) { return wall && x == cellOf(1.05f); };
    LampShadowAtlas atlas;
    const glm::vec4 near(kLamp, 6.0f), far(30.f, 2.f, 30.f, 4.0f);
    atlas.bake(blocks, { near, far });
    const int a = atlas.slotOf(near), b = atlas.slotOf(far);
    REQUIRE(a >= 0);
    REQUIRE(b >= 0);
    CHECK(a != b);
    CHECK(atlas.slotOf(glm::vec4(9.f, 9.f, 9.f, 3.f)) == -1);
    const glm::vec3 behind = glm::vec3(1.8f, 0.f, 0.f) - kLamp;
    CHECK(lampMapVisibility(atlas.map(a), behind, 6.0f) == doctest::Approx(1.0f));
    wall = true;
    atlas.invalidate(glm::vec3(1.0f, -1.f, -1.f), glm::vec3(1.1f, 1.f, 1.f));
    CHECK(atlas.anyStale());
    atlas.bake(blocks, { near, far });
    CHECK_FALSE(atlas.anyStale());
    CHECK(atlas.slotOf(near) == a);
    CHECK(lampMapVisibility(atlas.map(a), behind, 6.0f) == doctest::Approx(0.0f));
}

TEST_CASE("lamp lights: a lit window pane shines out on both sides")
{
    // a wall in the plane x = 0 with a lit pane three cells wide and high
    const auto centre = [](int x, int y, int z) {
        return glm::vec3(x, y, z) * VOXEL + 0.5f * VOXEL;
    };
    const auto isAir = [](const glm::vec3& p) { return std::abs(p.x - 0.05f) > 0.06f; };
    std::vector<EmissiveCell> pane;
    for (int y = 0; y < 3; ++y)
        for (int z = 0; z < 3; ++z)
            pane.push_back({ centre(0, y, z), glm::vec3(2.4f, 0.5f, 0.1f) });
    std::vector<VoxelField::EmissiveCluster> out;
    clusterEmissiveCells(pane, 64, isAir, out);
    int west = 0, east = 0;
    for (const auto& c : out) {
        west += c.pos.x < -0.2f;
        east += c.pos.x > 0.3f;
    }
    CHECK(west == 1);
    CHECK(east == 1);

    // a free lamp, open all round, stays one light
    clusterEmissiveCells({ { centre(0, 0, 0), glm::vec3(2.f) } }, 64,
                         [](const glm::vec3&) { return true; }, out);
    CHECK(out.size() == 1);
}
