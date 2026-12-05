// The small objects as the GPU's sun test sees them (voxel/occluder_bits.hpp).
#include <doctest/doctest.h>

#include <voxel/occluder_bits.hpp>

#include <cmath>
#include <cstring>

using vf::voxel::addOccluder;
using vf::voxel::kOccluderGrid;
using vf::voxel::kOccluderWords;
using vf::voxel::OccluderSet;
using vf::voxel::packOccluders;

namespace {
bool bitAt(const std::vector<uint32_t>& bits, int x, int y, int z)
{
    const int i = (z * kOccluderGrid + y) * kOccluderGrid + x;
    return (bits[size_t(i / 32)] >> (i % 32)) & 1u;
}
// a 3 cm plate standing at x = 0.5
float plate(glm::vec3 p) { return std::fabs(p.x - 0.5f) - 0.015f; }
} // namespace

TEST_CASE("occluder bits: a thin plate is solid where it stands and nowhere else")
{
    OccluderSet set;
    addOccluder(set, glm::vec3(0.f), glm::vec3(1.f), plate);
    REQUIRE(set.bits.size() == size_t(kOccluderWords));
    const int mid = kOccluderGrid / 2;
    // no ray along x can pass: every (y, z) column has a set cell at the plate
    for (int z = 0; z < kOccluderGrid; z += 7)
        for (int y = 0; y < kOccluderGrid; y += 7)
            CHECK((bitAt(set.bits, mid - 1, y, z) || bitAt(set.bits, mid, y, z)));
    CHECK_FALSE(bitAt(set.bits, 4, mid, mid));
    CHECK_FALSE(bitAt(set.bits, kOccluderGrid - 4, mid, mid));
}

TEST_CASE("occluder bits: packed as count, boxes, then the bit grids")
{
    OccluderSet set;
    addOccluder(set, glm::vec3(1.f, 2.f, 3.f), glm::vec3(4.f, 5.f, 6.f),
                [](glm::vec3) { return 1.f; });
    addOccluder(set, glm::vec3(0.f), glm::vec3(1.f), [](glm::vec3) { return -1.f; });
    const std::vector<uint32_t> p = packOccluders(set);
    REQUIRE(p.size() == 4 + 2 * 8 + 2 * size_t(kOccluderWords));
    CHECK(p[0] == 2u);
    float loX, hiZ;
    std::memcpy(&loX, &p[4], 4);
    std::memcpy(&hiZ, &p[4 + 6], 4);
    CHECK(loX == 1.f);
    CHECK(hiZ == 6.f);
    CHECK(p[4 + 16] == 0u);                           // first grid: empty
    CHECK(p[4 + 16 + kOccluderWords] == 0xFFFFFFFFu); // second: full
}

TEST_CASE("occluder bits: no occluders still packs a readable header")
{
    const std::vector<uint32_t> p = packOccluders(OccluderSet {});
    REQUIRE(p.size() >= 4);
    CHECK(p[0] == 0u);
}
