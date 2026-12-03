#pragma once
// Indexed levels of detail for the micro mesh actors.
//
// A mesh arrives as a triangle soup (three corners per triangle). Drawn that
// way every corner runs the vertex stage's skinning, and a marching-cubes
// animal at a few metres has triangles smaller than a pixel, which a GPU shades
// in 2x2 blocks. Welding gives the post-transform cache something to reuse and
// the coarser levels keep the triangles near pixel size.
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace vf::voxel {

// One level's run in the index buffer. `error` is how far its surface may lie
// from the full mesh, in metres.
struct MeshLevel {
    uint32_t first = 0;
    uint32_t count = 0;
    float error = 0.0f;
};

struct MeshLods {
    std::vector<glm::vec4> verts;  // shared by every level
    std::vector<uint32_t> indices; // all levels, one after another
    std::vector<MeshLevel> levels; // [0] is the full mesh, finest first
};

// `corners` is a soup of (rest.xyz, packed word) records. Corners are welded
// only when all 16 bytes agree. Level 0 keeps the authored triangle and corner
// order (the first corner of a triangle names its material). Coarser levels
// are built on the mesh joined by position and reuse welded vertices, so they
// need no new skinning or appearance data.
MeshLods buildMeshLods(const std::vector<glm::vec4>& corners);

// The coarsest level whose error covers at most one pixel at `distance` metres;
// `pixelAngle` is the angle one rendered pixel subtends, in radians. Level 0
// when the camera is at or inside the object, or when `pixelAngle` is zero.
size_t selectMeshLevel(const std::vector<MeshLevel>& levels, float distance,
                       float pixelAngle);

struct SimplifiedMesh {
    std::vector<uint32_t> indices; // into the caller's positions
    float error = 0.0f;            // metres
};

// Reduce an indexed mesh towards `ratio` of its triangles without moving the
// surface further than `maxError` metres; whichever limit is reached first
// stops it. Keeps a closed surface closed. For authoring tools.
SimplifiedMesh simplifyMesh(const std::vector<glm::vec3>& positions,
                            const std::vector<uint32_t>& indices, float ratio,
                            float maxError);

} // namespace vf::voxel
