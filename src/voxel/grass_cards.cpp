#include "voxel/grass_cards.hpp"
#include "voxel/common.hpp"
#include "voxel/heightmap.hpp"

#include <cmath>
#include <iterator>
#include <algorithm>
#include <cstdint>
#include <random>

namespace vf::voxel {
namespace {

// Per-candidate randomness. The old code drew one sequential mt19937 stream,
// which made a card's position depend on every candidate before it — so a
// partial rebuild could not reproduce the same cards without walking (and
// shading) the whole world. A hash keyed by the candidate index makes each
// card independent of its neighbours: a brush-sized region can be regenerated
// exactly, with the same positions the full bake produced.
float hash01(uint32_t i, uint32_t salt)
{
    uint32_t h = i * 747796405u + salt * 2891336453u + 7331u;
    h = (h ^ (h >> 16)) * 2246822519u;
    h = (h ^ (h >> 13)) * 3266489917u;
    h ^= h >> 16;
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

// Smooth value noise in 0..1 over the ground plane; `scale` is the feature
// size in metres. A pure function of position, so a region rebuild matches.
float vnoise(float x, float z, float scale, uint32_t salt)
{
    const float fx = x / scale, fz = z / scale;
    const float ix = std::floor(fx), iz = std::floor(fz);
    float tx = fx - ix, tz = fz - iz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    const auto at = [&](float dx, float dz) {
        return hash01(uint32_t(int32_t(ix + dx) * 73856093) ^ uint32_t(int32_t(iz + dz) * 19349663), salt);
    };
    return (at(0, 0) * (1 - tx) + at(1, 0) * tx) * (1 - tz) +
           (at(0, 1) * (1 - tx) + at(1, 1) * tx) * tz;
}

} // namespace

std::vector<GrassCard> buildGrassCards(const GrassCardLayerFn& layerForCard,
                                       float spacing, int perCell, const glm::vec4* region)
{
    std::vector<GrassCard> out;
    const HeightMap& hm = sharedHeightmap();
    if (!hm.loaded() || perCell <= 0)
        return out;

    const float half = WORLD * 0.5f;
    // UNGRIDDED placement. A regular cell grid - even with jitter - leaves a
    // visible lattice at close range (the reference has no such pattern).
    // Sample positions uniformly at random and keep those whose ground
    // material has a binding; the rejected ones cost one height lookup.
    const int attempts = std::max(1, int(WORLD * WORLD / (spacing * spacing)) * perCell);
    for (int i = 0; i < attempts; ++i) {
        const uint32_t id = uint32_t(i);
        const float x = hash01(id, 0u) * WORLD - half;
        const float z = hash01(id, 1u) * WORLD - half;
        // Region-only rebuild: skip the expensive height/material/field
        // lookups for every candidate outside the painted rectangle. The
        // hash keys are index-based, so the kept cards are bit-identical to
        // the ones a full rebuild would emit at these very positions.
        if (region && (x < region->x || x > region->z ||
                       z < region->y || z > region->w))
            continue;
        // The live texture/store decides both the layer and the root height.
        // Nothing here is baked into the scene: change the texture binding or
        // paint the ground and the next rebuild moves the grass with it.
        float H = 0.0f;
        int mat = 0;
        const int layer = layerForCard(x, z, 0, H, mat);
        if (layer < 0 || H < WATER_LEVEL + 0.02f)
            continue;

        const bool sheet = layer == kMeadowSheetLayer;
        // The sheet's plants are whole clumps, not single blades: far fewer
        // of them, each large enough to show its photographed detail.
        // Density drifts over tens of metres: thick stands, thin spots.
        if (sheet && hash01(id, 11u) > 0.17f * (0.35f + 1.1f * vnoise(x, z, 9.0f, 90u)))
            continue;

        const glm::vec2 g = hm.gradient(x, z);
        const glm::vec3 nrm = glm::normalize(glm::vec3(-g.x, 1.0f, -g.y));
        const float ang = hash01(id, 2u) * 6.2831853f;
        // Wide length/width ranges: a meadow has tall seed heads and short
        // cut blades side by side, not a uniform carpet.
        float len = 0.24f + 0.78f * hash01(id, 3u) * hash01(id, 3u);
        float wid = 0.018f + 0.050f * hash01(id, 4u);
        float lean = 0.05f + 0.28f * hash01(id, 5u);
        float layerCode = float(layer);
        if (sheet) {
            // One table for both sheets: plant, weight, height range (m). Cells
            // are square, so a card is as wide as it is tall.
            // plant, weight, height range (m), patch size (m; 0 = even) - the
            // plants grow in patches of their own, so the meadow changes from
            // place to place: a clover lawn here, a stand of tall grass there,
            // a drift of dandelions beyond.
            struct Plant { int layerA, layerB, cell; float weight, lo, hi, patch; };
            static const Plant kPlants[] = {
                { kMeadowSheetLayer, kMeadowSheetLayerB, 0, 0.18f, 0.30f, 0.55f, 15.0f }, // grass tuft
                { kMeadowSheetLayer, kMeadowSheetLayerB, 1, 0.015f, 0.30f, 0.44f, 5.0f },  // clover
                { kMeadowSheetLayer, kMeadowSheetLayerB, 2, 0.01f, 0.30f, 0.52f, 7.0f },  // broad-leaf weed
                { kMeadowSheetLayer, kMeadowSheetLayerB, 3, 0.01f, 0.30f, 0.52f, 8.0f },  // fern
                { kWildSheetLayer, kWildSheetLayerB, 0, 0.08f, 0.50f, 0.85f, 11.0f },     // tall fine grass
                { kWildSheetLayer, kWildSheetLayerB, 1, 0.50f, 0.20f, 0.36f, 10.0f },     // short fine grass
                { kWildSheetLayer, kWildSheetLayerB, 2, 0.10f, 0.30f, 0.50f, 4.0f },      // daisies and small yellow
                { kWildSheetLayer, kWildSheetLayerB, 3, 0.08f, 0.30f, 0.50f, 4.5f },      // purple clover and pink spikes
            };
            constexpr size_t kN = std::size(kPlants);
            float w[kN], total = 0.0f;
            for (size_t i = 0; i < kN; ++i) {
                const float n = vnoise(x, z, kPlants[i].patch, 100u + uint32_t(i));
                const float m = (n - 0.3f) / 0.45f;               // 0 off the patch, 1 in it
                const float patchy = 0.08f + 2.4f * std::clamp(m, 0.0f, 1.0f);
                w[i] = kPlants[i].weight * (i == 0 ? 0.6f + 0.8f * n : patchy);
                total += w[i];
            }
            const float pick = hash01(id, 12u) * total;
            size_t k = 0;
            for (float acc = w[0]; k + 1 < kN && pick >= acc; acc += w[++k]) {}
            const Plant& pl = kPlants[k];
            len = pl.lo + (pl.hi - pl.lo) * hash01(id, 3u);
            wid = len * (0.75f + 0.5f * hash01(id, 13u));
            lean = (pl.lo > 0.5f ? 0.22f : 0.10f) * hash01(id, 5u);
            const int variant = hash01(id, 14u) < 0.5f ? pl.layerA : pl.layerB;
            layerCode = float(variant) + float(pl.cell + 1) * 0.125f;
        }
        const glm::vec3 dir = glm::vec3(std::cos(ang) * lean, 1.0f,
                                        std::sin(ang) * lean) * len;
        // sunk a little: the foot of the plant is hidden in the turf
        const glm::vec3 root { x, H - 0.02f - 0.05f * len, z };
        // Per-channel tone: a clump is not a clone. Red drifts toward dry
        // straw, blue stays low for green foliage, and all three vary
        // independently so the meadow keeps its colour spread.
        GrassCard c;
        c.rootLayer = glm::vec4(root, layerCode);
        c.dirWidth = glm::vec4(dir, wid);
        c.normAlpha = glm::vec4(nrm, (sheet ? 0.95f : 0.78f) + 0.04f * hash01(id, 6u));
        // Wide, independent per-channel spread: some clumps stay deep green,
        // others drift to dry gold/straw (the reference meadow is full of
        // sun-bleached blades). The same rule is data, not a material id.
        c.tintMat = glm::vec4(0.55f + 1.15f * hash01(id, 7u),
                              0.62f + 0.60f * hash01(id, 8u),
                              0.35f + 0.75f * hash01(id, 9u), float(mat));
        out.push_back(c);
    }
    return out;
}

} // namespace vf::voxel
