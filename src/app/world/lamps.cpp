// lamps.cpp - which point lights exist. The world's emissive cells are
// clustered from the live store; micro objects are not part of the store, so
// their glowing cells are clustered here and put in front. Every light upload
// (load, live edit, move preview) goes through fillSceneLights.
#include "app/app.hpp"

#include "voxel/common.hpp"
#include "voxel/voxel_field.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_set>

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

vf::voxel::LightBlocker App::lampBlocker()
{
    const vf::voxel::ChunkStore& store = m_layers.store();
    // Furniture is drawn from fine objects, which the store does not hold: a
    // cell it passes through stops the light too, or a table casts no shadow.
    const auto key = [](int x, int y, int z) {
        return (uint64_t(uint32_t(x)) << 42) | (uint64_t(uint32_t(y)) << 21) |
               uint64_t(uint32_t(z));
    };
    // a staged move or turn changes the cells without a reload: sample, keep nothing
    const bool previewing = m_moving || m_moveStaged || m_rotating || m_rotationStaged ||
                            m_rotationPreviewPending;
    std::shared_ptr<const std::unordered_set<uint64_t>> cells = m_furnitureCells;
    if (!cells || previewing) {
        auto furniture = std::make_shared<std::unordered_set<uint64_t>>();
        for (const size_t i : m_microFurniture) {
            if (i >= m_microOccluders.size() || i >= m_microFields.size())
                continue;
            const glm::vec3 lo = m_microOccluders[i].aabbMin;
            const glm::vec3 hi = lo + m_microFields[i].extent();
            const glm::ivec3 a = glm::ivec3(glm::floor((lo + 0.5f * vf::voxel::WORLD) / vf::voxel::VOXEL));
            const glm::ivec3 b = glm::ivec3(glm::floor((hi + 0.5f * vf::voxel::WORLD) / vf::voxel::VOXEL));
            for (int z = a.z; z <= b.z; ++z)
                for (int y = a.y; y <= b.y; ++y)
                    for (int x = a.x; x <= b.x; ++x) {
                        // 27 points per cell, so a thin leg is not stepped past
                        bool solid = false;
                        for (int k = 0; k < 27 && !solid; ++k) {
                            const glm::vec3 at(float(k % 3), float(k / 3 % 3), float(k / 9));
                            const glm::vec3 p = (glm::vec3(x, y, z) + (at + 0.5f) / 3.0f) *
                                                    vf::voxel::VOXEL -
                                                0.5f * vf::voxel::WORLD;
                            solid = microFieldSolidAt(i, p);
                        }
                        if (solid)
                            furniture->insert(key(x, y, z));
                    }
        }
        if (!furniture->empty())
            spdlog::info("lamps: furniture stops light in {} cells", furniture->size());
        cells = std::move(furniture);
        if (!previewing)
            m_furnitureCells = cells;
    }
    return [this, &store, key, cells = std::move(cells)](int x, int y, int z) {
        if (cells->count(key(x, y, z)) != 0)
            return true;
        const vf::voxel::StoreCell c = store.cellAt(x, y, z);
        if (!c.solid)
            return false;
        // lamps' own glass and ironwork let their light out
        const glm::vec3 e = size_t(c.mat) < m_lampEmission.size() ? m_lampEmission[c.mat]
                                                                  : glm::vec3(0.f);
        return e.r + e.g + e.b <= 0.f &&
               std::find(m_lampTuning.open.begin(), m_lampTuning.open.end(),
                         int(c.mat)) == m_lampTuning.open.end();
    };
}

void App::bakeLampShadows(const vf::voxel::LightUBO& ubo)
{
    std::vector<glm::vec4> lamps(ubo.posRadius,
                                 ubo.posRadius + std::clamp(ubo.count, 0,
                                                            vf::voxel::kShadowCarried));
    vf::voxel::lampShadows().bake(lampBlocker(), lamps);
}

void App::refreshLampShadows()
{
    if (!vf::voxel::lampShadows().anyStale())
        return;
    bakeLampShadows(m_baseLights);
    ++m_baseLightsSerial;
    m_svoPass.setLights(m_baseLights);
    m_splatPass.setLights(m_baseLights);
    m_microSvoPass.setLights(m_baseLights);
    m_furPass.setLights(m_baseLights);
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
    bakeLampShadows(ubo);
    return count;
}

} // namespace app
} // namespace vf
