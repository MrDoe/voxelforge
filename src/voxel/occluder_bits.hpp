#pragma once
// The small detailed objects as the GPU's sun test sees them. They are not in
// the world's voxel octree, so each gets a box and a grid of solid bits that
// shaders/sun_relight.comp walks. Coarse on purpose: it only answers "does
// this object stand between a world surfel and the sun".
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <vector>

namespace vf::voxel {

inline constexpr int kOccluderGrid = 64; // cells per axis of an object's box
inline constexpr int kOccluderWords = kOccluderGrid * kOccluderGrid * kOccluderGrid / 32;

struct OccluderSet {
    std::vector<glm::vec4> boxes; // two per object: low corner, high corner
    std::vector<uint32_t> bits;   // kOccluderWords per object
};

// `sdf` takes a world point and returns metres, negative inside.
void addOccluder(OccluderSet& set, glm::vec3 lo, glm::vec3 hi,
                 const std::function<float(glm::vec3)>& sdf);

// [0] = object count, [1..3] unused, then 8 floats per box, then the grids.
std::vector<uint32_t> packOccluders(const OccluderSet& set);

} // namespace vf::voxel
