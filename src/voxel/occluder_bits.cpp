#include "voxel/occluder_bits.hpp"

#include <cstring>

namespace vf::voxel {

void addOccluder(OccluderSet& set, glm::vec3 lo, glm::vec3 hi,
                 const std::function<float(glm::vec3)>& sdf)
{
    set.boxes.emplace_back(lo, 0.f);
    set.boxes.emplace_back(hi, 0.f);
    const size_t base = set.bits.size();
    set.bits.resize(base + size_t(kOccluderWords), 0u);
    const glm::vec3 cell = (hi - lo) / float(kOccluderGrid);
    // a cell counts when the surface comes within about half of it, so that a
    // plate thinner than a cell does not fall between two cell centres
    const float near = (cell.x + cell.y + cell.z) / 6.f;
    size_t i = 0;
    for (int z = 0; z < kOccluderGrid; ++z)
        for (int y = 0; y < kOccluderGrid; ++y)
            for (int x = 0; x < kOccluderGrid; ++x, ++i)
                if (sdf(lo + (glm::vec3(x, y, z) + 0.5f) * cell) <= near)
                    set.bits[base + i / 32] |= 1u << (i % 32);
}

std::vector<uint32_t> packOccluders(const OccluderSet& set)
{
    const size_t count = set.boxes.size() / 2;
    std::vector<uint32_t> out(4 + count * 8 + set.bits.size(), 0u);
    out[0] = uint32_t(count);
    if (count) {
        std::memcpy(&out[4], set.boxes.data(), set.boxes.size() * sizeof(glm::vec4));
        std::memcpy(&out[4 + count * 8], set.bits.data(), set.bits.size() * sizeof(uint32_t));
    }
    return out;
}

} // namespace vf::voxel
