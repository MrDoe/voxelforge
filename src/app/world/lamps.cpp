// lamps.cpp - which point lights exist. The world's emissive cells are
// clustered from the live store; micro objects are not part of the store, so
// their glowing cells are clustered here and put in front. Every light upload
// (load, live edit, move preview) goes through fillSceneLights.
#include "app/app.hpp"

#include "voxel/common.hpp"
#include "voxel/voxel_field.hpp"

#include <algorithm>
#include <cmath>

namespace vf {
namespace app {

void App::collectMicroEmitters(const std::vector<glm::vec3>& emission)
{
    m_microClusters.clear();
    const size_t n = std::min(m_microFields.size(), m_microOccluders.size());
    for (size_t i = 0; i < n; ++i) {
        const vf::voxel::MicroField& f = m_microFields[i];
        const glm::vec3 origin = m_microOccluders[i].worldOffset + f.origin;
        std::vector<vf::voxel::EmissiveCell> cells;
        for (int z = 1; z + 1 < f.dim.z; ++z)
            for (int y = 1; y + 1 < f.dim.y; ++y)
                for (int x = 1; x + 1 < f.dim.x; ++x) {
                    const size_t c = f.idx(x, y, z);
                    if (!f.solid[c] || size_t(f.mat[c]) >= emission.size())
                        continue;
                    const glm::vec3 e = emission[f.mat[c]];
                    if (e.r <= 0.0f && e.g <= 0.0f && e.b <= 0.0f)
                        continue;
                    if (f.solid[f.idx(x + 1, y, z)] && f.solid[f.idx(x - 1, y, z)] &&
                        f.solid[f.idx(x, y + 1, z)] && f.solid[f.idx(x, y - 1, z)] &&
                        f.solid[f.idx(x, y, z + 1)] && f.solid[f.idx(x, y, z - 1)])
                        continue; // buried inside the object
                    cells.push_back({ origin + (glm::vec3(x, y, z) + 0.5f) * f.voxel, e });
                }
        if (cells.empty())
            continue;
        // one light per object, at the middle of its glow
        std::vector<vf::voxel::VoxelField::EmissiveCluster> own;
        vf::voxel::clusterEmissiveCells(
            cells, 1, [this](const glm::vec3& p) { return !worldSolidAt(p); }, own);
        m_microClusters.insert(m_microClusters.end(), own.begin(), own.end());
    }
}

int App::fillSceneLights(
    const std::vector<vf::voxel::VoxelField::EmissiveCluster>& world,
    vf::voxel::LightUBO& ubo, bool warn)
{
    std::vector<vf::voxel::VoxelField::EmissiveCluster> all = m_microClusters;
    const float thin2 = vf::voxel::kEmissiveThinDist * vf::voxel::kEmissiveThinDist;
    for (const auto& c : world) {
        const bool near = std::any_of(
            m_microClusters.begin(), m_microClusters.end(), [&](const auto& m) {
                const glm::vec3 d = m.pos - c.pos;
                return glm::dot(d, d) < thin2;
            });
        if (!near)
            all.push_back(c);
    }
    for (auto& c : all)
        c.radius = std::min(c.radius * m_lampTuning.reach, 12.0f);
    const int budget = std::clamp(m_lightBudget, 1, vf::voxel::kMaxLights);
    const std::vector<vf::voxel::LightSource> noAuthored;
    const int count = vf::voxel::fillLightUBO(noAuthored, all, budget, ubo, warn);
    ubo.perPixelK = std::clamp(m_lightK, 1, vf::voxel::worldfile::kLightKMax);
    ubo.bodyCm = int(std::lround(m_lampTuning.body * 100.0f));
    ubo.dayDimPct = int(std::lround((1.0f - m_lampTuning.day) * 100.0f));
    return count;
}

} // namespace app
} // namespace vf
