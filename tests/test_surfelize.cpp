// Surfelize tests: extraction correctness, determinism, chunk bucketing.
#include <doctest/doctest.h>
#include "voxel/surfelize.hpp"
#include "voxel/chunk_index.hpp"
#include "voxel/layered_world.hpp"
#include "voxel/scenery.hpp"
#include <cmath>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace vf::voxel;

namespace {
constexpr int kLatN = 1024;

// A VoxelField holding a single solid 2x2x2 object block at lattice
// (512,512,512), no terrain. All 8 cells are surface cells.
VoxelField cubeField(uint8_t layer = 0)
{
    std::vector<uint32_t> cells;
    std::vector<uint8_t> mats;
    std::vector<uint8_t> layers;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                const uint32_t x = 512 + dx, y = 512 + dy, z = 512 + dz;
                cells.push_back((x << 20) | (y << 10) | z);
                mats.push_back(6);
                layers.push_back(layer);
            }
    VoxelField f;
    std::vector<VoxelRecord> recs;
    std::vector<int16_t> colTop(kLatN * kLatN, -1);
    std::vector<uint8_t> colMat(kLatN * kLatN, 0);
    f.build(recs, colTop, colMat, cells, mats, {}, {}, {}, {}, {}, layers);
    return f;
}

// A flat 5x5 terrain plateau at lattice height 600, no objects.
VoxelField plateauField()
{
    std::vector<int16_t> colTop(kLatN * kLatN, -1);
    std::vector<uint8_t> colMat(kLatN * kLatN, 0);
    for (int dz = 0; dz < 5; ++dz)
        for (int dx = 0; dx < 5; ++dx) {
            colTop[size_t(510 + dz) * kLatN + (510 + dx)] = 600;
            colMat[size_t(510 + dz) * kLatN + (510 + dx)] = 0;
        }
    VoxelField f;
    std::vector<VoxelRecord> recs;
    f.build(recs, colTop, colMat, {}, {});
    return f;
}

// A terrain plateau over lattice [x0,x1) x [z0,z1) with per-column top from
// `top(x, z)` (lattice coords), for LOD ring fixtures.
template <typename F>
VoxelField terrainField(int x0, int x1, int z0, int z1, F&& top)
{
    std::vector<int16_t> colTop(kLatN * kLatN, -1);
    std::vector<uint8_t> colMat(kLatN * kLatN, 0);
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) {
            colTop[size_t(z) * kLatN + size_t(x)] = int16_t(top(x, z));
            colMat[size_t(z) * kLatN + size_t(x)] = 0;
        }
    VoxelField f;
    std::vector<VoxelRecord> recs;
    f.build(recs, colTop, colMat, {}, {});
    return f;
}

// ---- small object shapes, buildable by both surfel paths -------------------
// Cells are chunk-local (0..7: one brick) in chunk (8,8,8).
using Cells = std::set<std::tuple<int, int, int>>;
constexpr int kShapeBase = 512;

Cells boxCells(glm::ivec3 lo, glm::ivec3 size)
{
    Cells c;
    for (int z = lo.z; z < lo.z + size.z; ++z)
        for (int y = lo.y; y < lo.y + size.y; ++y)
            for (int x = lo.x; x < lo.x + size.x; ++x)
                c.insert({ x, y, z });
    return c;
}

// A 6-connected staircase climbing along x, `rise` cells of x per step up,
// from z0 for `depth` cells: a diagonal brace at depth 1, a stepped roof beyond.
Cells stairCells(int rise, int z0, int depth)
{
    Cells c;
    for (int x = 1; x < 7; ++x)
        for (int z = z0; z < z0 + depth; ++z) {
            c.insert({ x, 1 + x / rise, z });
            c.insert({ x, 1 + (x - 1) / rise, z });
        }
    return c;
}

Cells joined(Cells a, const Cells& b)
{
    a.insert(b.begin(), b.end());
    return a;
}

VoxelField shapeField(const Cells& shape, uint8_t mat)
{
    std::vector<uint32_t> cells;
    for (const auto& [x, y, z] : shape)
        cells.push_back((uint32_t(kShapeBase + x) << 20) |
                        (uint32_t(kShapeBase + y) << 10) |
                        uint32_t(kShapeBase + z));
    const std::vector<uint8_t> mats(cells.size(), mat);
    const std::vector<uint8_t> layers(cells.size(), 9);
    VoxelField f;
    const std::vector<VoxelRecord> recs;
    const std::vector<int16_t> colTop(kLatN * kLatN, -1);
    const std::vector<uint8_t> colMat(kLatN * kLatN, 0);
    f.build(recs, colTop, colMat, cells, mats, {}, {}, {}, {}, {}, layers);
    return f;
}

ChunkStore shapeStore(const Cells& shape, uint8_t mat)
{
    std::vector<std::unique_ptr<ChunkPool>> pools(kChunkCount);
    auto p = std::make_unique<ChunkPool>();
    uint32_t data[BRICK_WORDS];
    for (int z = 0; z < BRICK_N; ++z)
        for (int y = 0; y < BRICK_N; ++y)
            for (int x = 0; x < BRICK_N; ++x) {
                const size_t i = (size_t(z) * BRICK_N + y) * BRICK_N + x;
                const bool solid = shape.count({ x, y, z }) > 0;
                const int8_t sdf = solid ? -1 : 2;
                data[i * 2] = 0x40u | (0x80u << 8) | (0x20u << 16) |
                              (uint32_t(uint8_t(sdf)) << 24);
                data[i * 2 + 1] =
                    255u | (200u << 16) |
                    ((uint32_t(mat) | (solid ? 0x80u : 0u)) << 24);
            }
    p->root = int32_t(p->emitBrick(data));
    pools[size_t(chunkIndexOf(8, 8, 8))] = std::move(p);
    ChunkStore s;
    const std::vector<int16_t> colTop(kLatN * kLatN, -1);
    const std::vector<uint8_t> colMat(kLatN * kLatN, 0);
    s.adopt(pools, colTop, colMat);
    return s;
}

// The parameters the app bakes with.
SurfelParams appParams()
{
    SurfelParams p;
    p.anisotropy = true;
    p.edgeShrink = 0.45f;
    p.edgeFill = true;
    p.cornerFill = true;
    p.lodRings = false;
    return p;
}

glm::vec3 shapeCentre(int x, int y, int z)
{
    return glm::vec3(-51.2f + (kShapeBase + x + 0.5f) * VOXEL,
                     -51.2f + (kShapeBase + y + 0.5f) * VOXEL,
                     -51.2f + (kShapeBase + z + 0.5f) * VOXEL);
}

bool isLatticeAxis(glm::vec3 v)
{
    const glm::vec3 a = glm::abs(v);
    return std::fabs(a.x + a.y + a.z - 1.0f) < 1e-4f &&
           std::max(a.x, std::max(a.y, a.z)) > 0.9999f;
}
} // namespace

TEST_CASE("surfelize cube: 8 surfels with unit normals")
{
    const VoxelField f = cubeField();
    REQUIRE(f.valid());

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    const SurfelSet set = buildSurfels(f, p);

    // every cell of a 2x2x2 block touches air -> all 8 emit surfels
    CHECK(set.surfels.size() == 8u);
    for (const auto& s : set.surfels) {
        const glm::vec3 n(s.normal_rV);
        const float len = glm::length(n);
        CHECK(len > 0.99f);
        CHECK(len < 1.01f);
        CHECK(s.pos_rU.w > 0.0f);
        CHECK(s.normal_rV.w > 0.0f);
    }
}

TEST_CASE("surfelize flat plateau: top normals ~+Y")
{
    const VoxelField f = plateauField();
    REQUIRE(f.valid());

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    const SurfelSet set = buildSurfels(f, p);

    int upCount = 0;
    for (const auto& s : set.surfels)
        if (glm::vec3(s.normal_rV).y > 0.5f)
            ++upCount;
    // all 25 top-face cells face up-ish (9 interior straight up, 16 edge
    // cells diagonal); the freestanding sides face sideways/down
    CHECK(upCount == 25);
}

TEST_CASE("surfelize LOD: flat plateaus merge with uncapped radii, steps do not merge")
{
    // 64x64-column plateaus (interior 4x4/8x8 blocks fully inside), lattice
    // [480,544)^2. Flat: top 600 everywhere. Stepped: top 600 for x<512,
    // 604 after (a 4-cell riser the 4x4 blocks straddle).
    auto lodParams = [](bool flatGate) {
        SurfelParams p;
        p.lodRings = true;
        p.lodFlat = flatGate;
        p.lodRing3 = true;
        return p;
    };
    auto maxRadius = [](const SurfelSet& s, const std::vector<uint32_t>& range) {
        float m = 0.f;
        if (range.size() < 2)
            return m;
        for (size_t i = range.front(); i < range.back(); ++i)
            m = std::max(m, s.surfels[i].pos_rU.w);
        return m;
    };
    auto minRadius = [](const SurfelSet& s, const std::vector<uint32_t>& range) {
        float m = 1e9f;
        if (range.size() < 2)
            return m;
        for (size_t i = range.front(); i < range.back(); ++i)
            m = std::min(m, s.surfels[i].pos_rU.w);
        return m;
    };

    const VoxelField flat =
        terrainField(480, 544, 480, 544, [](int, int) { return 600; });
    REQUIRE(flat.valid());
    const SurfelSet flatGated = buildSurfels(flat, lodParams(true));
    const SurfelSet flatLegacy = buildSurfels(flat, lodParams(false));
    REQUIRE(flatGated.lod3Count > 0);
    // lod3 (8x8) on a flat plane: covering radius ~0.64-0.81 m — the flat
    // gate's uncapped radius exceeds the legacy 0.5 m cap.
    CHECK(maxRadius(flatGated, flatGated.lod3Range) > 0.55f);
    CHECK(maxRadius(flatLegacy, flatLegacy.lod3Range) <= 0.5f);
    // lod2 floor: merged disks respect 1.4*s*0.72 = 0.40 m at s = 0.4 m.
    CHECK(maxRadius(flatGated, flatGated.lod2Range) >= 0.40f);
    // lod3 still thins overall vs the base run (boundary blocks that fail the
    // gate emit members, so lod3Count can exceed lod2Count on a small plateau
    // — the coarser gate fails on more of the perimeter).
    CHECK(flatGated.lod3Count < flatGated.chunkRange.back());

    const VoxelField step = terrainField(
        480, 544, 480, 544, [](int x, int) { return x < 512 ? 600 : 604; });
    REQUIRE(step.valid());
    const SurfelSet stepGated = buildSurfels(step, lodParams(true));
    const SurfelSet stepLegacy = buildSurfels(step, lodParams(false));
    // The gate refuses the riser blocks: their members ride unmerged inside
    // the ring, so the gated lod2 run is LARGER than the legacy merged one.
    CHECK(stepGated.lod2Count > stepLegacy.lod2Count);
    // Discriminator: legacy lod2 disks are all merged (r >= coverBase 0.30);
    // gated fallback members keep base radii (~0.14).
    CHECK(minRadius(stepLegacy, stepLegacy.lod2Range) >= 0.29f);
    CHECK(minRadius(stepGated, stepGated.lod2Range) < 0.2f);
}

TEST_CASE("surfelize: a one-voxel-thick stick is exactly its voxel faces")
{
    struct Shape { const char* name; Cells cells; };
    const std::vector<Shape> shapes {
        { "1x1 post", boxCells({ 3, 0, 3 }, { 1, 6, 1 }) },
        { "2x1 post", boxCells({ 2, 0, 3 }, { 2, 6, 1 }) },
        { "post with an arm", joined(boxCells({ 3, 0, 3 }, { 1, 6, 1 }),
                                     boxCells({ 0, 4, 3 }, { 3, 1, 1 })) },
        { "diagonal brace", stairCells(1, 3, 1) },
        { "shallow brace", stairCells(2, 3, 1) },
        { "lone voxel", boxCells({ 3, 3, 3 }, { 1, 1, 1 }) },
    };
    constexpr int dirs[6][3] = { { 1, 0, 0 },  { -1, 0, 0 }, { 0, 1, 0 },
                                 { 0, -1, 0 }, { 0, 0, 1 },  { 0, 0, -1 } };
    for (const Shape& shape : shapes) {
        CAPTURE(std::string(shape.name));
        std::set<std::tuple<int, int, int, int>> expected, got;
        for (const auto& [x, y, z] : shape.cells)
            for (int d = 0; d < 6; ++d)
                if (!shape.cells.count(
                        { x + dirs[d][0], y + dirs[d][1], z + dirs[d][2] }))
                    expected.insert({ x, y, z, d });

        const SurfelSet set = buildSurfels(shapeField(shape.cells, 6), appParams());
        // one square per exposed face: no disk besides them, no bridge, no cap
        CHECK(set.edgeBridgeCount == 0);
        CHECK(set.surfels.size() == expected.size());
        for (const Surfel& s : set.surfels) {
            const glm::vec3 n(s.normal_rV);
            const glm::vec3 t(s.tan_aspect);
            CHECK(surfelIsExactFace(s.mat_ao.x));
            CHECK(int(s.mat_ao.x + 0.5f) == 6);
            REQUIRE(isLatticeAxis(n));
            CHECK(isLatticeAxis(t));
            CHECK(std::fabs(glm::dot(n, t)) < 1e-4f);
            // covers the square's corners
            CHECK(s.pos_rU.w == s.normal_rV.w);
            CHECK(s.pos_rU.w >= VOXEL * 0.7072f);
            // never a lone disk: 3DGS mode must not fade it
            CHECK(s.tan_aspect.w == 0.0f);
            const glm::vec3 cell = (glm::vec3(s.pos_rU) - n * (0.5f * VOXEL) -
                                    shapeCentre(0, 0, 0)) / VOXEL;
            const glm::ivec3 c(glm::round(cell));
            CHECK(glm::length(cell - glm::vec3(c)) < 1e-2f);
            for (int d = 0; d < 6; ++d)
                if (glm::dot(n, glm::vec3(dirs[d][0], dirs[d][1], dirs[d][2])) > 0.5f)
                    got.insert({ c.x, c.y, c.z, d });
        }
        CHECK(got == expected);
    }
}

TEST_CASE("surfelize: 3DGS sticks are long splats lying along the stick")
{
    SurfelParams p = appParams();
    p.gaussianSticks = true;

    // a post: eight cells up, one thick
    const Cells post = boxCells({ 3, 0, 3 }, { 1, 8, 1 });
    const SurfelSet set = buildSurfels(shapeField(post, 6), p);
    CHECK(set.surfels.size() == 34); // one per exposed face, no extra disks
    const float bottom = shapeCentre(3, 0, 3).y - 0.5f * VOXEL;
    const float top = shapeCentre(3, 7, 3).y + 0.5f * VOXEL;
    for (const Surfel& s : set.surfels) {
        const glm::vec3 n(s.normal_rV), t(s.tan_aspect);
        CHECK_FALSE(surfelIsExactFace(s.mat_ao.x));
        // a mild lone level: solid middle, soft rim
        CHECK(s.tan_aspect.w == doctest::Approx(kSurfelLoneStep));
        if (std::fabs(n.y) > 0.5f) { // the end caps stay round and small
            CHECK(s.pos_rU.w == s.normal_rV.w);
            CHECK(s.pos_rU.w <= 0.075f);
            continue;
        }
        CHECK(std::fabs(t.y) > 0.99f);   // long axis along the post
        CHECK(s.normal_rV.w <= 0.07f);   // no wider than the face asks
        CHECK(s.pos_rU.w >= 0.08f);
        CHECK(s.pos_rU.w > 1.25f * s.normal_rV.w);
        // and it does not stick out past the ends of the post
        CHECK(s.pos_rU.y - s.pos_rU.w >= bottom - 0.025f);
        CHECK(s.pos_rU.y + s.pos_rU.w <= top + 0.025f);
    }

    // two wide: where two splats share a face of the object they overlap and
    // stay opaque, or a dark seam runs down the middle
    const SurfelSet wide = buildSurfels(
        shapeField(boxCells({ 2, 0, 3 }, { 2, 8, 1 }), 6), p);
    int broad = 0;
    for (const Surfel& s : wide.surfels) {
        const glm::vec3 n(s.normal_rV);
        if (std::fabs(n.z) < 0.5f)
            continue;
        ++broad;
        CHECK(s.tan_aspect.w == 0.0f);
        CHECK(s.normal_rV.w >= 0.072f);
    }
    CHECK(broad == 32);

    // a diagonal brace: the splats on its flat sides lie along the diagonal
    const SurfelSet brace = buildSurfels(shapeField(stairCells(1, 3, 1), 6), p);
    int diagonal = 0, sides = 0;
    for (const Surfel& s : brace.surfels) {
        const glm::vec3 n(s.normal_rV), t(s.tan_aspect);
        if (std::fabs(n.z) < 0.5f)
            continue;
        ++sides;
        if (std::fabs(t.x) > 0.45f && std::fabs(t.y) > 0.45f)
            ++diagonal;
    }
    CHECK(sides > 0);
    CHECK(diagonal * 2 > sides);
}

TEST_CASE("surfelize: thin structures build the same surfels live as baked")
{
    struct Shape { const char* name; uint8_t mat; Cells cells; };
    const std::vector<Shape> shapes {
        { "post with an arm", 6, joined(boxCells({ 3, 0, 3 }, { 1, 6, 1 }),
                                        boxCells({ 0, 4, 3 }, { 3, 1, 1 })) },
        { "stepped roof", 6, stairCells(2, 1, 6) },
        { "ceiling plate", 6, boxCells({ 1, 6, 1 }, { 6, 1, 6 }) },
        { "foliage column", 8, boxCells({ 3, 0, 3 }, { 1, 6, 1 }) },
        { "post on a block", 6, joined(boxCells({ 1, 0, 1 }, { 5, 4, 5 }),
                                       boxCells({ 3, 4, 3 }, { 1, 4, 1 })) },
    };
    // geometry only: position, normal, radii, face flag, tangent
    using Row = std::tuple<int, int, int, int, int, int, int, int, int, int, int, int>;
    const auto rows = [](const std::vector<Surfel>& run) {
        std::multiset<Row> out;
        const auto q = [](float v) { return int(std::lround(v * 1000.0f)); };
        for (const Surfel& s : run)
            out.insert({ q(s.pos_rU.x), q(s.pos_rU.y), q(s.pos_rU.z),
                         q(s.normal_rV.x), q(s.normal_rV.y), q(s.normal_rV.z),
                         q(s.pos_rU.w), q(s.normal_rV.w), q(s.mat_ao.x),
                         q(s.tan_aspect.x), q(s.tan_aspect.y), q(s.tan_aspect.z) });
        return out;
    };
    for (const bool gaussian : { false, true })
    for (const Shape& shape : shapes) {
        CAPTURE(std::string(shape.name));
        CAPTURE(gaussian);
        SurfelParams p = appParams();
        p.gaussianSticks = gaussian;
        p.edgeFill = false; // bridges live in a separate list on the live path
        p.cornerFill = false;
        const SurfelSet baked = buildSurfels(shapeField(shape.cells, shape.mat), p);
        const ChunkStore store = shapeStore(shape.cells, shape.mat);
        const glm::ivec3 lo(kShapeBase);
        const SurfelRange live = buildChunkSurfelsRange(
            store, chunkIndexOf(8, 8, 8), lo, lo + glm::ivec3(CHUNK_N), p);
        CHECK(live.surfels.size() == baked.surfels.size());
        const auto a = rows(baked.surfels);
        const auto b = rows(live.surfels);
        std::vector<Row> onlyBake, onlyLive;
        std::set_difference(a.begin(), a.end(), b.begin(), b.end(),
                            std::back_inserter(onlyBake));
        std::set_difference(b.begin(), b.end(), a.begin(), a.end(),
                            std::back_inserter(onlyLive));
        CHECK(onlyBake.size() == 0);
        CHECK(onlyLive.size() == 0);
    }
}
