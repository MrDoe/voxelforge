#pragma once
// Which cells a game action touches. Pure functions over a cell query, so the
// rules are unit-tested without a world:
//   - a spade stroke removes only diggable TERRAIN (never object cells),
//   - a mark paints the top surface along an X,
//   - a region paint swaps one material inside a box (the beacon).
#include <glm/glm.hpp>

#include <functional>
#include <map>
#include <set>
#include <vector>

namespace vf::game {

struct DigCell {
    bool solid = false;
    bool object = false;
    int mat = 0;
};
using CellQuery = std::function<DigCell(int, int, int)>;

// World metres <-> lattice cells (the world is centred on the origin).
glm::ivec3 cellOf(glm::vec3 world);
glm::vec3 cellCentre(glm::ivec3 cell);

struct DigPlan {
    std::vector<glm::ivec3> cells; // to clear
    std::map<int, int> removed;    // material -> count
    int refused = 0;               // solid cells the spade may not take
};
DigPlan planDig(const CellQuery& query, glm::ivec3 centre, float diameterM,
                const std::set<int>& diggable);

// Top terrain cells along both diagonals through `centre`, arms `halfCells`
// long and `widthCells` wide. Object cells are never marked.
std::vector<glm::ivec3> planCross(const CellQuery& query, glm::ivec3 centre, int halfCells,
                                  int widthCells = 2);

// Top terrain cells within `radiusCells` (horizontally) of `centre`.
std::vector<glm::ivec3> planDisk(const CellQuery& query, glm::ivec3 centre, int radiusCells);

// Cells of material `mat` inside the inclusive box.
std::vector<glm::ivec3> planRegion(const CellQuery& query, glm::ivec3 lo, glm::ivec3 hi,
                                   int mat);

} // namespace vf::game
