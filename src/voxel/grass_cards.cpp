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

// The meadow is not one meadow. Over tens of metres the isle changes from a dry
// pasture to a flower meadow, a clover lawn and a stand of tall lush grass; each
// has its own mix of the plants on the sheets and of the original grass, its own
// heights and its own colour.
struct Biome {
    float sheetDensity;   // how many of the sheets' clumps stand here
    float oldShare;       // how much of the ground between them the original grass fills
    float oldLen;         // the original grass's height, against its usual
    float plant[8];       // the weights of kPlants (grass tuft, clover, weed, fern, tall fine grass,
                          // short fine grass, daisies, purple clover and pink spikes)
    float tint[3];        // the colour of the blades
};
constexpr Biome kBiomes[4] = {
    // dry pasture: straw, few flowers
    { 0.40f, 1.00f, 0.85f, { 0.3f, 0.2f, 0.3f, 0.1f, 0.6f, 0.9f, 0.5f, 0.4f }, { 1.15f, 1.00f, 0.80f } },
    // flower meadow: what the meadow sheets were made for
    { 1.00f, 0.75f, 1.00f, { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f }, { 1.00f, 1.00f, 1.00f } },
    // clover lawn: short, weeds and clover, little else
    { 1.00f, 0.30f, 0.55f, { 0.4f, 3.0f, 2.0f, 0.3f, 0.2f, 2.2f, 1.0f, 1.0f }, { 0.88f, 1.08f, 0.80f } },
    // tall lush grass and ferns, the dark green of the wetter ground
    { 0.80f, 0.95f, 1.15f, { 1.0f, 0.3f, 0.6f, 3.0f, 1.8f, 0.4f, 0.3f, 0.4f }, { 0.68f, 0.92f, 0.70f } },
};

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

int grassBiomeAt(float x, float z, int mat, float blur)
{
    const float bn = vnoise(x, z, 60.0f, 300u) + blur * 0.10f - (mat == 1 ? 0.10f : 0.0f);
    return bn < 0.54f ? 0 : bn < 0.62f ? 1 : bn < 0.70f ? 2 : 3;
}

bool grassFreshAt(float x, float z, float blur)
{
    return vnoise(x, z, 24.0f, 812u) + blur * 0.12f > 0.69f;
}

bool grassStalksAt(float x, float z)
{
    return vnoise(x, z, 38.0f, 555u) > 0.73f;
}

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

        bool sheet = layer == kMeadowSheetLayer;
        int cardLayer = layer;
        // Which meadow this is. The coastal grass (a sandy ground) leans dry; the
        // card's own hash blurs the borders.
        const Biome& bio = kBiomes[grassBiomeAt(x, z, mat, hash01(id, 16u) - 0.5f)];
        // The sheet's plants are whole clumps, not single blades: far fewer
        // of them, each large enough to show its photographed detail.
        // Density drifts over tens of metres: thick stands, thin spots. Where
        // no clump stands, the original grass cards fill the ground, more of
        // them in some places than in others, so the meadow is the one we had
        // with the flowers and weeds of the sheets in it.
        // In some stretches (about a third of the isle) the old ground cover grows in
        // place of most of it: the nandina stalks, dense, with only a few flowers.
        const bool stalks = grassStalksAt(x, z);
        const bool fresh = grassFreshAt(x, z, hash01(id, 18u) - 0.5f);
        if (sheet && hash01(id, 11u) > (stalks ? 0.4f : 1.0f) * bio.sheetDensity * (fresh ? 0.17f : 0.27f) *
                                          (0.35f + 1.1f * vnoise(x, z, 9.0f, 90u))) {
            const float share = stalks ? 0.6f : bio.oldShare * 0.75f * (0.55f + 0.9f * vnoise(x, z, 14.0f, 77u));
            if (hash01(id, 15u) >= share)
                continue;
            sheet = false;
            cardLayer = stalks ? kNandinaLayer : kOldGrassLayer;
        }

        const glm::vec2 g = hm.gradient(x, z);
        const glm::vec3 nrm = glm::normalize(glm::vec3(-g.x, 1.0f, -g.y));
        const float ang = hash01(id, 2u) * 6.2831853f;
        // Wide length/width ranges: a meadow has tall seed heads and short
        // cut blades side by side, not a uniform carpet.
        float len = ((fresh ? 0.24f : 0.20f) + (fresh ? 0.78f : 0.62f) * hash01(id, 3u) * hash01(id, 3u)) *
                    (sheet ? 1.0f : bio.oldLen);
        float wid = 0.018f + 0.050f * hash01(id, 4u);
        float lean = 0.05f + 0.28f * hash01(id, 5u);
        float layerCode = float(cardLayer);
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
                w[i] = kPlants[i].weight * bio.plant[i] * (i == 0 ? 0.6f + 0.8f * n : patchy);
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
        // The target picture's meadow is olive with a good share of dry brown blades
        // and some dark tufts: about one card in three is dried out, one in six is dark.
        glm::vec3 tone(0.92f, 1.00f, 0.78f); // the green of the living blades
        const float dry = hash01(id, 17u);
        if (dry < 0.32f)
            tone = glm::vec3(1.70f, 1.52f, 1.22f); // dry, grey-beige straw
        else if (dry > 0.84f)
            tone = glm::vec3(0.52f, 0.86f, 0.62f); // dark green tufts
        // the fresh stretches: no straw, and bright enough to undo grass.frag's olive
        // (its multiplier is 0.27 0.28 0.38 where it was 0.84 0.92 0.76)
        if (fresh)
            tone = glm::vec3(3.11f, 3.29f, 2.00f);
        c.tintMat = glm::vec4(bio.tint[0] * tone.x * (0.90f + 0.20f * hash01(id, 7u)),
                              bio.tint[1] * tone.y * (0.94f + 0.12f * hash01(id, 8u)),
                              bio.tint[2] * tone.z * (0.88f + 0.24f * hash01(id, 9u)), float(mat));
        out.push_back(c);
    }
    return out;
}

} // namespace vf::voxel
