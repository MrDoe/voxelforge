#include "game/dig.hpp"

#include "voxel/common.hpp"

#include <algorithm>
#include <cmath>

namespace vf::game {

namespace {
constexpr int kSearchUp = 10;   // cells above the mark centre to look for ground
constexpr int kSearchDown = 20;
} // namespace

glm::ivec3 cellOf(glm::vec3 world)
{
    const glm::vec3 c =
        (world + glm::vec3(0.5f * vf::voxel::WORLD)) / vf::voxel::VOXEL;
    return glm::ivec3(glm::floor(c));
}

glm::vec3 cellCentre(glm::ivec3 cell)
{
    return (glm::vec3(cell) + 0.5f) * vf::voxel::VOXEL -
           glm::vec3(0.5f * vf::voxel::WORLD);
}

DigPlan planDig(const CellQuery& query, glm::ivec3 centre, float diameterM,
                const std::set<int>& diggable)
{
    DigPlan plan;
    const float r = std::max(0.5f, 0.5f * diameterM / vf::voxel::VOXEL);
    const int n = int(std::ceil(r));
    for (int dy = -n; dy <= n; ++dy) {
        for (int dx = -n; dx <= n; ++dx) {
            for (int dz = -n; dz <= n; ++dz) {
                if (float(dx * dx + dy * dy + dz * dz) > r * r)
                    continue;
                const glm::ivec3 c = centre + glm::ivec3(dx, dy, dz);
                const DigCell cell = query(c.x, c.y, c.z);
                if (!cell.solid)
                    continue;
                if (cell.object || diggable.count(cell.mat) == 0) {
                    ++plan.refused;
                    continue;
                }
                plan.cells.push_back(c);
                ++plan.removed[cell.mat];
            }
        }
    }
    return plan;
}

namespace {

// The highest solid cell with air above it in each column, near `centreY`;
// columns whose top belongs to an object are left out.
std::vector<glm::ivec3> surfaceCells(const CellQuery& query,
                                     const std::set<std::pair<int, int>>& columns,
                                     int centreY)
{
    std::vector<glm::ivec3> out;
    for (const auto& [x, z] : columns) {
        bool airAbove = !query(x, centreY + kSearchUp + 1, z).solid;
        for (int y = centreY + kSearchUp; y >= centreY - kSearchDown; --y) {
            const DigCell c = query(x, y, z);
            if (c.solid && airAbove) {
                if (!c.object)
                    out.emplace_back(x, y, z);
                break;
            }
            airAbove = !c.solid;
        }
    }
    return out;
}

} // namespace

float coveredShare(const CellQuery& query, glm::vec3 lo, glm::vec3 hi)
{
    // cells whose centre lies in the footprint and above the box
    const glm::ivec3 first = cellOf({ lo.x, hi.y, lo.z });
    const glm::ivec3 last = cellOf(hi + glm::vec3(0.f, 0.4f, 0.f));
    int columns = 0, covered = 0;
    for (int x = first.x; x <= last.x; ++x) {
        const float cx = cellCentre({ x, 0, 0 }).x;
        if (cx < lo.x || cx > hi.x)
            continue;
        for (int z = first.z; z <= last.z; ++z) {
            const float cz = cellCentre({ 0, 0, z }).z;
            if (cz < lo.z || cz > hi.z)
                continue;
            ++columns;
            for (int y = first.y; y <= last.y; ++y) {
                if (cellCentre({ 0, y, 0 }).y <= hi.y)
                    continue;
                const DigCell c = query(x, y, z);
                if (c.solid && !c.object) {
                    ++covered;
                    break;
                }
            }
        }
    }
    return columns ? float(covered) / float(columns) : 0.f;
}

bool clearView(const CellQuery& query, glm::vec3 from, glm::vec3 to)
{
    const float length = glm::length(to - from);
    const int steps = int(length / 0.025f) + 1;
    for (int i = 0; i <= steps; ++i) {
        const glm::ivec3 c = cellOf(glm::mix(from, to, float(i) / float(steps)));
        if (query(c.x, c.y, c.z).solid)
            return false;
    }
    return true;
}

std::vector<glm::ivec3> planDisk(const CellQuery& query, glm::ivec3 centre, int radiusCells)
{
    std::set<std::pair<int, int>> columns;
    for (int dx = -radiusCells; dx <= radiusCells; ++dx)
        for (int dz = -radiusCells; dz <= radiusCells; ++dz)
            if (dx * dx + dz * dz <= radiusCells * radiusCells)
                columns.insert({ centre.x + dx, centre.z + dz });
    return surfaceCells(query, columns, centre.y);
}

std::vector<glm::ivec3> planCross(const CellQuery& query, glm::ivec3 centre, int halfCells,
                                  int widthCells)
{
    std::set<std::pair<int, int>> columns;
    for (int i = -halfCells; i <= halfCells; ++i) {
        for (int w = 0; w < widthCells; ++w) {
            columns.insert({ centre.x + i + w, centre.z + i });
            columns.insert({ centre.x + i + w, centre.z - i });
        }
    }
    return surfaceCells(query, columns, centre.y);
}

std::vector<glm::ivec3> planRegion(const CellQuery& query, glm::ivec3 lo, glm::ivec3 hi,
                                   int mat)
{
    std::vector<glm::ivec3> out;
    for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x)
            for (int z = lo.z; z <= hi.z; ++z) {
                const DigCell c = query(x, y, z);
                if (c.solid && c.mat == mat)
                    out.emplace_back(x, y, z);
            }
    return out;
}

} // namespace vf::game
