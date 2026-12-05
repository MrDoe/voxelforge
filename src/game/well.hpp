#pragma once
// The well the player builds: when a dug hole can become one, and which cells
// its stone wall takes. Pure functions over a cell query.
#include "game/dig.hpp"
#include "game/game_data.hpp"

#include <glm/glm.hpp>

#include <optional>
#include <vector>

namespace vf::game {

enum class WellSpot { NotGrass, Ready };

struct WellSite {
    WellSpot spot = WellSpot::NotGrass;
    glm::ivec3 centre { 0 };  // the shaft's column; y = the cell at the water
    int bottom = 0, top = 0;  // lowest wall cell, the ground around the hole
};

// A hole near `dug` that is open down to below the water level, with ground
// around it well above. Nothing while it is not deep enough.
std::optional<WellSite> findWellSite(const CellQuery& query, glm::ivec3 dug,
                                     const WellDef& def);

// The stone cells of one of def.rings rings (0 = lowest). The wall stands from
// below the water to 0.3 m above the ground.
std::vector<glm::ivec3> planRing(const WellSite& site, int ring, const WellDef& def);
// The cells inside the wall, to be kept clear.
std::vector<glm::ivec3> planShaft(const WellSite& site, const WellDef& def);
// Would any of these cells close on a body standing at `feet`?
bool ringBlocks(const std::vector<glm::ivec3>& cells, glm::vec3 feet, float radius,
                float height);

} // namespace vf::game
