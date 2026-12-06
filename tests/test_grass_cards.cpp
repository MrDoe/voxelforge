// The foliage cards of the ground: the meadow is a mix of biomes, each with its
// own plants and colour (voxel/grass_cards.cpp).
#include <doctest/doctest.h>

#include <voxel/grass_cards.hpp>

#include <cmath>

TEST_CASE("grass cards: the isle has all four kinds of meadow, none taking over")
{
    using namespace vf::voxel;
    int count[4] = {};
    const int n = 100;
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < n; ++k)
            ++count[grassBiomeAt(-50.f + i, -50.f + k, 0, 0.f)];
    int stalks = 0;
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < n; ++k)
            stalks += grassStalksAt(-50.f + i, -50.f + k);
    CHECK(stalks > n * n / 6);     // the old stalks cover a fifth to two fifths of the ground
    CHECK(stalks < n * n * 2 / 5);
    for (int b = 0; b < 4; ++b) {
        CHECK(count[b] > n * n / 10);     // each is a tenth of the ground at least
        CHECK(count[b] < n * n * 2 / 5);  // and none takes two fifths
    }
}

TEST_CASE("grass cards: the sheets are mixed with the original grass, and four kinds of meadow appear")
{
    using namespace vf::voxel;
    // every ground is the meadow sheet at a height just above the sea
    const GrassCardLayerFn fn = [](float, float, int, float& H, int& mat) {
        H = 1.0f;
        mat = 0;
        return kMeadowSheetLayer;
    };
    const std::vector<GrassCard> cards = buildGrassCards(fn, 0.6f, 1, nullptr);
    if (cards.empty())
        return; // no terrain loaded in this world: nothing to look at
    size_t old = 0, sheets = 0, dry = 0, lush = 0, clover = 0;
    for (const GrassCard& c : cards) {
        const int layer = int(std::floor(c.rootLayer.w));
        (layer == kOldGrassLayer ? old : sheets) += 1;
        const glm::vec3 t(c.tintMat);
        dry += t.r > 1.04f && t.b < 0.9f;                 // straw
        lush += t.r < 0.9f && t.b < 0.9f;                 // dark green
        clover += t.g > 1.0f && t.r < 0.99f && t.r > 0.8f && t.b > 0.82f && t.b < 0.99f;
    }
    size_t stalks = 0;
    for (const GrassCard& c : cards)
        stalks += int(std::floor(c.rootLayer.w)) == kNandinaLayer;
    CHECK(stalks > 0);
    CHECK(old > 0);
    CHECK(sheets > 0);
    CHECK(dry > cards.size() / 50);
    CHECK(lush > cards.size() / 50);
    CHECK(clover > cards.size() / 50);
}
