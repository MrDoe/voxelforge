#include "game/well.hpp"

#include "voxel/common.hpp"

#include <algorithm>
#include <cmath>

namespace vf::game {

namespace {

constexpr int kReach = 7;      // columns searched around the dug cell
constexpr int kRim = 10;       // the ground is judged this far from the centre
constexpr int kAboveWater = 60; // cells: higher ground than this is no well
constexpr int kWallCells = 6;  // half width of the box the wall is sought in

struct Rim {
    int top = 0;
    int grass = 0, samples = 0;
};

Rim rimAround(const CellQuery& query, glm::ivec3 centre, int water, const WellDef& def)
{
    Rim rim;
    std::vector<int> tops;
    for (int k = 0; k < 16; ++k) {
        const float a = float(k) * 6.2831853f / 16.f;
        const int x = centre.x + int(std::lround(std::cos(a) * kRim));
        const int z = centre.z + int(std::lround(std::sin(a) * kRim));
        for (int y = water + kAboveWater; y >= water - 5; --y) {
            const DigCell c = query(x, y, z);
            if (!c.solid || c.object)
                continue;
            tops.push_back(y);
            ++rim.samples;
            rim.grass += std::find(def.ground.begin(), def.ground.end(), c.mat) !=
                         def.ground.end();
            break;
        }
    }
    if (!tops.empty()) {
        std::nth_element(tops.begin(), tops.begin() + long(tops.size() / 2), tops.end());
        rim.top = tops[tops.size() / 2];
    }
    return rim;
}

float across(int dx, int dz)
{
    return std::sqrt(float(dx * dx + dz * dz)) * vf::voxel::VOXEL;
}

} // namespace

std::optional<WellSite> findWellSite(const CellQuery& query, glm::ivec3 dug,
                                     const WellDef& def)
{
    if (!def.enabled)
        return std::nullopt;
    const int water = cellOf({ 0.f, def.waterLevel - 0.05f, 0.f }).y;
    const Rim near = rimAround(query, dug, water, def);
    if (near.samples == 0 || near.top - water < 5)
        return std::nullopt; // the ground here is at the water's level
    glm::ivec2 sum(0);
    int open = 0;
    for (int dx = -kReach; dx <= kReach; ++dx)
        for (int dz = -kReach; dz <= kReach; ++dz) {
            bool air = true;
            for (int y = water; air && y <= near.top; ++y)
                air = !query(dug.x + dx, y, dug.z + dz).solid;
            if (air) {
                sum += glm::ivec2(dug.x + dx, dug.z + dz);
                ++open;
            }
        }
    if (!open)
        return std::nullopt;
    WellSite site;
    site.centre = { int(std::lround(float(sum.x) / float(open))), water,
                    int(std::lround(float(sum.y) / float(open))) };
    const Rim rim = rimAround(query, site.centre, water, def);
    site.top = rim.top;
    site.bottom = water - 2;
    site.spot = rim.grass * 2 > rim.samples ? WellSpot::Ready : WellSpot::NotGrass;
    return site;
}

std::vector<glm::ivec3> planRing(const WellSite& site, int ring, const WellDef& def)
{
    std::vector<glm::ivec3> out;
    const int last = site.top + 3;
    const int n = last - site.bottom + 1;
    if (ring < 0 || ring >= def.rings || n <= 0)
        return out;
    const int from = site.bottom + ring * n / def.rings;
    const int to = site.bottom + (ring + 1) * n / def.rings;
    for (int y = from; y < to; ++y)
        for (int dx = -kWallCells; dx <= kWallCells; ++dx)
            for (int dz = -kWallCells; dz <= kWallCells; ++dz) {
                const float r = across(dx, dz);
                if (r >= def.radius && r <= def.radius + 0.2f)
                    out.emplace_back(site.centre.x + dx, y, site.centre.z + dz);
            }
    return out;
}

std::vector<glm::ivec3> planShaft(const WellSite& site, const WellDef& def)
{
    std::vector<glm::ivec3> out;
    for (int y = site.bottom; y <= site.top + 3; ++y)
        for (int dx = -kWallCells; dx <= kWallCells; ++dx)
            for (int dz = -kWallCells; dz <= kWallCells; ++dz)
                if (across(dx, dz) < def.radius)
                    out.emplace_back(site.centre.x + dx, y, site.centre.z + dz);
    return out;
}

bool ringBlocks(const std::vector<glm::ivec3>& cells, glm::vec3 feet, float radius,
                float height)
{
    const float half = 0.5f * vf::voxel::VOXEL;
    for (const glm::ivec3& c : cells) {
        const glm::vec3 p = cellCentre(c);
        if (std::abs(p.x - feet.x) < radius + half && std::abs(p.z - feet.z) < radius + half &&
            p.y + half > feet.y && p.y - half < feet.y + height)
            return true;
    }
    return false;
}

} // namespace vf::game
