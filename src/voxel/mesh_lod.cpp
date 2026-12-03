#include "voxel/mesh_lod.hpp"

#include <meshoptimizer.h>

#include <algorithm>

namespace vf::voxel {

namespace {

// Triangle budgets of the coarser levels, as shares of the full mesh.
constexpr float kLevelRatios[] = { 0.40f, 0.15f, 0.05f };
// Never simplify further than this share of the mesh's size: past it the
// silhouette falls apart however far away the object is.
constexpr float kMaxRelativeError = 0.06f;

} // namespace

MeshLods buildMeshLods(const std::vector<glm::vec4>& corners)
{
    MeshLods out;
    const size_t count = corners.size() - corners.size() % 3;
    if (count == 0)
        return out;

    std::vector<uint32_t> remap(count);
    const size_t unique = meshopt_generateVertexRemap(
        remap.data(), nullptr, count, corners.data(), count, sizeof(glm::vec4));
    out.verts.resize(unique);
    meshopt_remapVertexBuffer(out.verts.data(), corners.data(), count, sizeof(glm::vec4),
                              remap.data());
    // without a source index buffer the remap table IS the index buffer
    out.indices = remap;
    out.levels.push_back({ 0, uint32_t(count), 0.0f });

    // The coarser levels are built on the mesh welded by position alone. Corners
    // that differ only in baked occlusion or material would otherwise be seams
    // the simplifier has to keep, and a distant level needs one appearance per
    // point anyway.
    std::vector<uint32_t> joined(count);
    meshopt_generateShadowIndexBuffer(joined.data(), out.indices.data(), count,
                                      out.verts.data(), unique, sizeof(glm::vec3),
                                      sizeof(glm::vec4));

    const float* positions = &out.verts[0].x;
    const float scale = meshopt_simplifyScale(positions, unique, sizeof(glm::vec4));
    std::vector<uint32_t> level(count);
    for (const float ratio : kLevelRatios) {
        const size_t target = size_t(float(count) * ratio) / 3 * 3;
        float error = 0.0f;
        // always from the full mesh, so `error` is measured against it
        const size_t n = meshopt_simplify(level.data(), joined.data(), count, positions,
                                          unique, sizeof(glm::vec4), target,
                                          // the unused duplicates must not count as
                                          // seams of the joined mesh
                                          kMaxRelativeError, meshopt_SimplifySparse, &error);
        const MeshLevel previous = out.levels.back();
        if (n == 0 || n >= size_t(previous.count) * 3 / 4)
            continue; // not worth its memory
        meshopt_optimizeVertexCache(level.data(), level.data(), n, unique);
        out.levels.push_back({ uint32_t(out.indices.size()), uint32_t(n),
                               std::max(previous.error, error * scale) });
        out.indices.insert(out.indices.end(), level.begin(), level.begin() + long(n));
    }
    return out;
}

size_t selectMeshLevel(const std::vector<MeshLevel>& levels, float distance, float pixelAngle)
{
    size_t chosen = 0;
    if (distance <= 0.0f || pixelAngle <= 0.0f)
        return chosen;
    for (size_t i = 1; i < levels.size(); ++i)
        if (levels[i].error <= distance * pixelAngle)
            chosen = i;
    return chosen;
}

SimplifiedMesh simplifyMesh(const std::vector<glm::vec3>& positions,
                            const std::vector<uint32_t>& indices, float ratio, float maxError)
{
    SimplifiedMesh out;
    if (positions.empty() || indices.size() < 3)
        return out;
    out.indices.resize(indices.size());
    const size_t target = size_t(float(indices.size()) * ratio) / 3 * 3;
    const size_t n = meshopt_simplify(out.indices.data(), indices.data(), indices.size(),
                                      &positions[0].x, positions.size(), sizeof(glm::vec3),
                                      target, maxError, meshopt_SimplifyErrorAbsolute,
                                      &out.error);
    out.indices.resize(n);
    return out;
}

} // namespace vf::voxel
