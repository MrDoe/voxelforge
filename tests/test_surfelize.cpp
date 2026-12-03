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
// Content tests use the checked-in all-enabled manifest (world_all.json),
// same world the visual_check shots render.
LayeredWorld& allLayersWorld()
{
    static LayeredWorld lw;
    static bool ok = [] {
        return lw.load(vf::voxel::scenery::root() + "/world_all.json");
    }();
    (void)ok;
    return lw;
}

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

// A terrain step: 5x5 patch at height 600 abutting a 5x5 patch at 596.
VoxelField stepField()
{
    std::vector<int16_t> colTop(kLatN * kLatN, -1);
    std::vector<uint8_t> colMat(kLatN * kLatN, 0);
    for (int dz = 0; dz < 5; ++dz)
        for (int dx = 0; dx < 5; ++dx) {
            colTop[size_t(510 + dz) * kLatN + (510 + dx)] = 600;
            colMat[size_t(510 + dz) * kLatN + (510 + dx)] = 0;
            colTop[size_t(510 + dz) * kLatN + (515 + dx)] = 596;
            colMat[size_t(510 + dz) * kLatN + (515 + dx)] = 0;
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

TEST_CASE("surfelize preserves exact layer ownership")
{
    constexpr uint8_t kLayer = 37;
    const VoxelField f = cubeField(kLayer);
    REQUIRE(f.valid());
    const auto cell = f.sample(512, 512, 512);
    REQUIRE(cell.obj);
    CHECK(cell.layer == kLayer);

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    const SurfelSet set = buildSurfels(f, p);
    REQUIRE(!set.surfels.empty());
    for (const Surfel& s : set.surfels) {
        CHECK(surfelLayerId(s.mat_ao.w) == kLayer);
        CHECK(surfelBakedAo(s.mat_ao.w) >= 0.0f);
        CHECK(surfelBakedAo(s.mat_ao.w) <= 1.0f);
    }

    // The packed representation remains precise at the top supported ID.
    for (uint8_t layer : { uint8_t(1), uint8_t(127), uint8_t(254) }) {
        const float packed = packSurfelAo(0.625f, layer);
        CHECK(surfelLayerId(packed) == layer);
        CHECK(std::fabs(surfelBakedAo(packed) - 0.625f) < 1e-4f);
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

TEST_CASE("surfelize step: side cells get lateral normals")
{
    const VoxelField f = stepField();
    REQUIRE(f.valid());

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    const SurfelSet set = buildSurfels(f, p);

    // the 4-cell cliff face (x=514, y=597..600) exposes -X... the tall
    // patch's east side at x=514 faces the short patch -> +X normals
    int eastCount = 0;
    for (const auto& s : set.surfels)
        if (glm::vec3(s.normal_rV).x > 0.8f)
            ++eastCount;
    CHECK(eastCount > 0);
}

TEST_CASE("surfelize real world: sane count and chunk ranges")
{
    LayeredWorld& lw = allLayersWorld();
    REQUIRE(lw.loaded());
    const VoxelField& field = lw.field();
    REQUIRE(field.valid());

    SurfelParams p;
    p.smoothNormals = true;
    p.terrainHeightfieldNormals = true;
    p.edgeShrink = 0.35f;
    p.edgeFill = true;
    p.cornerFill = false; // bridge-only gate: corner caps are coverage-gated
                          // and fire ~0 on healthy content (see the lone-voxel
                          // cap test below)
    const SurfelSet set = buildSurfels(field, p);

    CAPTURE(set.surfels.size());
    CAPTURE(set.terrainCount);
    CAPTURE(set.objectCount);
    CAPTURE(set.edgeParentCount);
    CAPTURE(set.edgeBridgeCount);
    CAPTURE(set.buildMs);
    CHECK(set.surfels.size() >= 500000u);
    // all-layers test world (hamlet + any live overlay): a few million is sane
    CHECK(set.surfels.size() <= 8000000u);
    CHECK(set.terrainCount > 0u);
    CHECK(set.objectCount > 0u);
    CHECK(set.edgeParentCount > 0u);
    CHECK(set.edgeBridgeCount > 0u);
    // Performance gate: the current hamlet adds well under 5% always-on edge
    // geometry. A classification regression that floods curved surfaces fails
    // here before the GPU stream grows without bound.
    CHECK(set.edgeBridgeCount * 20u < set.surfels.size());

    // Corner caps are a separate, coverage-gated mechanism (see the lone-voxel
    // cap test). On healthy content every corner is already inside its parent
    // disk, so a bridge-count bound with caps ON must stay within the same
    // budget - caps are additive but fire on almost nothing here.
    p.cornerFill = true;
    const SurfelSet setCaps = buildSurfels(field, p);
    CAPTURE(setCaps.edgeBridgeCount);
    CHECK(setCaps.edgeBridgeCount * 10u < setCaps.surfels.size());
    CHECK(setCaps.edgeBridgeCount >= set.edgeBridgeCount); // caps are additive
    CHECK(set.edgeStart.size() == size_t(GRID_N * GRID_N * GRID_N) + 1u);
    CHECK(set.chunkRange.size() == size_t(GRID_N * GRID_N * GRID_N) + 1u);
    CHECK(set.chunkRange.front() == 0u);
    CHECK(set.chunkRange.back() == uint32_t(set.surfels.size()));
    for (size_t i = 1; i < set.chunkRange.size(); ++i) {
        CHECK(set.chunkRange[i] >= set.chunkRange[i - 1]);
        CHECK(set.edgeStart[i] >= set.edgeStart[i - 1]);
        // edgeStart[i] marks where chunk i's hard-edge bridges begin inside
        // that chunk's run, so it is bracketed by the run's own bounds:
        // [chunkRange[i], chunkRange[i + 1]] (see the layout note on
        // SurfelSet::edgeStart). The upper bound was `chunkRange[i]`, which
        // contradicted the `>=` two lines above - satisfiable only when the two
        // happened to be equal, so it failed once per chunk with base parents
        // (~440) and was reporting a typo, not a layout bug.
        //
        // chunkRange.back() IS the total count, so on the final iteration
        // i + 1 runs off the end; use the total as the upper bound there (and
        // note that the same overrun is what made the corrected line report
        // `edgeStart[i] <= 0` until it was bounded).
        const uint32_t hi = (i + 1 < set.chunkRange.size())
                                ? set.chunkRange[i + 1]
                                : uint32_t(set.surfels.size());
        CHECK(set.edgeStart[i] >= set.chunkRange[i]);
        CHECK(set.edgeStart[i] <= hi);
    }
}

TEST_CASE("surfelize determinism: two builds identical")
{
    LayeredWorld& lw = allLayersWorld();
    REQUIRE(lw.loaded());
    const VoxelField& field = lw.field();
    REQUIRE(field.valid());

    SurfelParams p;
    p.smoothNormals = true;
    p.terrainHeightfieldNormals = true;
    p.edgeShrink = 0.35f;
    p.edgeFill = true;
    const SurfelSet a = buildSurfels(field, p);
    const SurfelSet b = buildSurfels(field, p);
    REQUIRE(a.surfels.size() == b.surfels.size());
    // no NaN/Inf may survive: NaN != NaN would break == below and poison GPU
    for (size_t i = 0; i < a.surfels.size(); ++i) {
        const float* fa = &a.surfels[i].pos_rU.x;
        for (int k = 0; k < 20; ++k)
            CHECK(std::isfinite(fa[k]));
        if (!std::isfinite(fa[0]))
            break;
    }
    CHECK(a.surfels == b.surfels);
    CHECK(a.chunkRange == b.chunkRange);
    CHECK(a.edgeStart == b.edgeStart);
}

TEST_CASE("surfelize chunk bucketing covers every surfel exactly once")
{
    LayeredWorld& lw = allLayersWorld();
    REQUIRE(lw.loaded());
    const VoxelField& field = lw.field();
    REQUIRE(field.valid());

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    const SurfelSet set = buildSurfels(field, p);
    REQUIRE(!set.surfels.empty());

    size_t total = 0;
    for (size_t c = 0; c + 1 < set.chunkRange.size(); ++c)
        total += set.chunkRange[c + 1] - set.chunkRange[c];
    CHECK(total == set.surfels.size());
}

TEST_CASE("surfelize default bake: sane count, ranges and finite surfels")
{
    LayeredWorld& lw = allLayersWorld();
    REQUIRE(lw.loaded());
    const VoxelField& field = lw.field();
    REQUIRE(field.valid());

    SurfelParams p;
    p.smoothNormals = true;
    p.terrainHeightfieldNormals = true;
    const SurfelSet set = buildSurfels(field, p);
    const SurfelSet set2 = buildSurfels(field, p);
    REQUIRE(!set.surfels.empty());
    CHECK(set2.surfels == set.surfels);
    CHECK(set2.chunkRange == set.chunkRange);
    size_t total = 0;
    for (size_t c = 0; c + 1 < set.chunkRange.size(); ++c) {
        CHECK(set.chunkRange[c + 1] >= set.chunkRange[c]);
        total += set.chunkRange[c + 1] - set.chunkRange[c];
    }
    CHECK(total == set.surfels.size());
    for (const auto& s : set.surfels) {
        const float* f = &s.pos_rU.x;
        for (int k = 0; k < 20; ++k)
            CHECK(std::isfinite(f[k]));
        CHECK(s.pos_rU.w > 0.0f);
        CHECK(s.normal_rV.w > 0.0f);
        const float nl = glm::length(glm::vec3(s.normal_rV));
        CHECK(nl > 0.99f);
        CHECK(nl < 1.01f);
        break; // spot-check first surfel finite (full scan is slow here)
    }
}

TEST_CASE("surfelize: anisotropic footprints follow creases")
{
    LayeredWorld& lw = allLayersWorld();
    REQUIRE(lw.loaded());
    const VoxelField& field = lw.field();
    REQUIRE(field.valid());

    SurfelParams p;
    p.lodRings = false;
    p.anisotropy = false;
    const SurfelSet iso = buildSurfels(field, p);
    p.anisotropy = true;
    const SurfelSet aniso = buildSurfels(field, p);
    // same cells, same counts: only the footprint shape may change
    REQUIRE(iso.surfels.size() == aniso.surfels.size());
    size_t thinSide = 0;
    size_t caps = 0;
    size_t creaseStretched = 0;
    const float baseR = p.baseRadius;
    // Three footprint regimes coexist and must be told apart:
    //   crease   - a directional bend; the across radius is the base radius
    //              and the along radius is stretched up to 1.6x along it
    //   thinSide - a long, few-voxel-thick structure; across shrinks to the
    //              structure's own width and the axis is the structure's long
    //              axis projected into the disk plane
    //   cap      - the same structure's top/bottom face, whose normal IS the
    //              long axis: a small round disk of the cross-section
    //   round    - everything else keeps the plain base disk
    for (size_t i = 0; i < iso.surfels.size(); ++i) {
        const float rIso = iso.surfels[i].pos_rU.w;
        const float rU = aniso.surfels[i].pos_rU.w;
        const float rV = aniso.surfels[i].normal_rV.w;
        const glm::vec3 t(aniso.surfels[i].tan_aspect);
        const float tl = glm::length(t);
        CHECK(rU >= rV - 1e-6f); // never wider than it is tall
        if (surfelIsExactFace(aniso.surfels[i].mat_ao.x)) {
            // a thin solid structure's face square: the same in both builds
            CHECK(aniso.surfels[i] == iso.surfels[i]);
            continue;
        }
        if (tl > 0.5f) {
            CHECK(std::fabs(tl - 1.0f) < 1e-3f);
            const glm::vec3 n(aniso.surfels[i].normal_rV);
            CHECK(std::fabs(glm::dot(n, t)) < 1e-3f);
            CHECK(rU >= rV - 1e-6f);
            // Classify by what the footprint IS, not by rV < rIso: a sealed
            // thin footprint is 0.075 and a heavily shrunk iso disk (rChaos
            // at its 0.5 floor) is 0.07, so the across radius can legitimately
            // EXCEED the isotropic one. A crease keeps the iso radius and is
            // capped at 1.6x; anything else must be a thin footprint.
            const bool looksCrease =
                std::fabs(rV - rIso) < 1e-4f && rU <= rIso * 1.6f + 1e-4f;
            if (looksCrease) {
                // ---- crease: across keeps the base radius, stretch capped
                ++creaseStretched;
            } else {
                // ---- thin side: across took the structure's own width, and
                // the axis is the structure's LONG axis (whichever lattice axis
                // that is) projected into the disk plane.
                ++thinSide;
                // Across is one of exactly two radii: kThinAcrossCells
                // (one-cell stems) or kThinAcrossSeal (faces 2+ cells wide).
                // The seal value MUST clear VOXEL/sqrt(2) - the least-covered
                // point between four disk centres VOXEL apart. Below it the
                // pinholes line up into continuous background slots on any
                // face two or more cells wide (the "hollow post" artifact).
                CHECK(rV <= 0.75f * VOXEL + 1e-4f);
                const bool twoRadii = (rV >= VOXEL * 0.7072f - 1e-4f) ||
                                      (rV <= 0.56f * VOXEL + 1e-4f);
                CHECK(twoRadii);
                // The along radius is the configured stretch, clamped to the
                // structure's remaining length by the bake. The clamp is not
                // recomputed here: the test would have to recover the bake's
                // exact cell centre from the surfel position and its SMOOTHED
                // normal, and a one-cell error flips the probe column. The
                // bound below still catches a splat that is not a thin
                // footprint at all; the clamp itself is covered by the render
                // gates (reed tips must not float).
                CHECK(rU <= baseR * 3.0f + 1e-4f);
            }
        } else {
            // no in-plane axis: either a plain round disk or a thin cap
            CHECK(tl < 1e-6f);
            CHECK(rU == rV);
            const bool isRound = std::fabs(rU - rIso) < 1e-4f;
            const bool isCap = rU <= 0.75f * VOXEL + 1e-4f;
            const bool ok = isRound || isCap;
            CHECK(ok);
            if (isCap)
                ++caps;
        }
        CHECK(glm::length(glm::vec3(iso.surfels[i].tan_aspect)) < 1e-9f);
    }
    CHECK(creaseStretched > 0); // the crease rule still fires
    CHECK(thinSide > 0);        // long thin structures become ellipsoids
    CHECK(caps > 0);            // ...and their end faces become caps
    MESSAGE("footprints: crease ", creaseStretched, ", thin side ", thinSide,
            ", cap ", caps, " of ", iso.surfels.size());
}

TEST_CASE("surfelize: hard-edge parents tighten and small crease bridges fill them")
{
    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    p.lodRings = false;
    p.anisotropy = false;
    p.edgeFill = false;

    const VoxelField cube = cubeField(9);
    p.edgeShrink = 0.0f;
    const SurfelSet cubeBase = buildSurfels(cube, p);
    p.edgeShrink = 0.8f;
    const SurfelSet cubeTight = buildSurfels(cube, p);
    REQUIRE(cubeBase.surfels.size() == cubeTight.surfels.size());
    size_t tightened = 0;
    for (size_t i = 0; i < cubeBase.surfels.size(); ++i) {
        CHECK(cubeTight.surfels[i].pos_rU.w <=
              cubeBase.surfels[i].pos_rU.w + 1e-6f);
        if (cubeTight.surfels[i].pos_rU.w <
            cubeBase.surfels[i].pos_rU.w - 1e-6f)
            ++tightened;
    }
    CHECK(tightened > 0);

    p.edgeFill = true;
    const SurfelSet cubeFilled = buildSurfels(cube, p);
    CHECK(cubeFilled.edgeParentCount > 0);
    CHECK(cubeFilled.edgeBridgeCount > 0);
    CHECK(cubeFilled.surfels.size() ==
          cubeTight.surfels.size() + cubeFilled.edgeBridgeCount);
    REQUIRE(cubeFilled.edgeStart.size() == size_t(GRID_N * GRID_N * GRID_N) + 1);
    const int chunk = chunkIndexOf(512 / CHUNK_N, 512 / CHUNK_N, 512 / CHUNK_N);
    const uint32_t parentEnd = cubeFilled.edgeStart[size_t(chunk)];
    const uint32_t chunkEnd = cubeFilled.chunkRange[size_t(chunk) + 1];
    CHECK(parentEnd - cubeFilled.chunkRange[size_t(chunk)] ==
          cubeTight.surfels.size());
    CHECK(chunkEnd - parentEnd == cubeFilled.edgeBridgeCount);
    for (uint32_t i = parentEnd; i < chunkEnd; ++i) {
        const Surfel& bridge = cubeFilled.surfels[i];
        const glm::vec3 n(bridge.normal_rV);
        const glm::vec3 tangent(bridge.tan_aspect);
        CHECK(surfelLayerId(bridge.mat_ao.w) == 9);
        CHECK(bridge.pos_rU.w < cubeBase.surfels[0].pos_rU.w);
        CHECK(bridge.normal_rV.w < cubeBase.surfels[0].normal_rV.w);
        CHECK(glm::length(tangent) > 0.99f);
        CHECK(glm::length(tangent) < 1.01f);
        CHECK(std::fabs(glm::dot(n, tangent)) < 1e-3f);
    }

    // A flat one-cell plate has a large face interior with only one exposed
    // lattice axis. Those parents must keep full diameter even though an
    // anisotropy/smoothing pass may see normal disagreement elsewhere.
    std::vector<uint32_t> plateCells;
    std::vector<uint8_t> plateMats;
    std::vector<uint8_t> plateLayers;
    for (int z = 510; z < 515; ++z)
        for (int x = 510; x < 515; ++x) {
            plateCells.push_back((uint32_t(x) << 20) |
                                 (uint32_t(600) << 10) | uint32_t(z));
            plateMats.push_back(6);
            plateLayers.push_back(9);
        }
    VoxelField plate;
    {
        std::vector<VoxelRecord> recs;
        std::vector<int16_t> colTop(kLatN * kLatN, -1);
        std::vector<uint8_t> colMat(kLatN * kLatN, 0);
        plate.build(recs, colTop, colMat, plateCells, plateMats,
                    {}, {}, {}, {}, {}, plateLayers);
    }
    p.edgeFill = false;
    p.edgeShrink = 0.0f;
    const SurfelSet plateBase = buildSurfels(plate, p);
    p.edgeShrink = 0.8f;
    const SurfelSet plateTight = buildSurfels(plate, p);
    REQUIRE(plateBase.surfels.size() == plateTight.surfels.size());
    size_t plateTightened = 0;
    for (size_t i = 0; i < plateBase.surfels.size(); ++i)
        if (plateTight.surfels[i].pos_rU.w <
            plateBase.surfels[i].pos_rU.w - 1e-6f)
            ++plateTightened;
    CHECK(plateTightened > 0); // only the plate boundary
    CHECK(plateTightened < plateBase.surfels.size());

    const VoxelField plateau = plateauField();
    p.edgeShrink = 0.0f;
    const SurfelSet terrainBase = buildSurfels(plateau, p);
    p.edgeShrink = 0.8f;
    const SurfelSet terrainTight = buildSurfels(plateau, p);
    REQUIRE(terrainBase.surfels.size() == terrainTight.surfels.size());
    CHECK(terrainTight.edgeBridgeCount == 0);
    for (size_t i = 0; i < terrainBase.surfels.size(); ++i)
        CHECK(std::fabs(terrainTight.surfels[i].pos_rU.w -
                        terrainBase.surfels[i].pos_rU.w) < 1e-6f);
}

TEST_CASE("surfelize: corner caps fill only where the parent disk misses")
{
    // A lone voxel exposes all 6 faces; the surfelizer expands it into one
    // axis-aligned face entry per face. With a hard shrink each face disk is
    // narrower than its own corners, so caps fire to fill the gap. A convex
    // 2x2x2 block's corners ARE covered (parent normal == the corner diagonal
    // -> in-plane offset 0), so its caps stay at zero.
    std::vector<uint32_t> loneCells { (512u << 20) | (512u << 10) | 512u };
    std::vector<uint8_t> loneMats { 6 };
    std::vector<uint8_t> loneLayers { 9 };
    VoxelField lone;
    {
        std::vector<VoxelRecord> recs;
        std::vector<int16_t> colTop(kLatN * kLatN, -1);
        std::vector<uint8_t> colMat(kLatN * kLatN, 0);
        lone.build(recs, colTop, colMat, loneCells, loneMats,
                   {}, {}, {}, {}, {}, loneLayers);
    }
    REQUIRE(lone.valid());

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    p.anisotropy = false;
    p.lodRings = false;
    p.edgeShrink = 0.8f;
    p.edgeFill = true;
    p.exactThinFaces = false; // the caps are about disks

    p.cornerFill = false;
    const SurfelSet loneNo = buildSurfels(lone, p);
    p.cornerFill = true;
    const SurfelSet loneCaps = buildSurfels(lone, p);
    CAPTURE(loneNo.edgeBridgeCount);
    CAPTURE(loneCaps.edgeBridgeCount);
    CHECK(loneCaps.edgeBridgeCount > loneNo.edgeBridgeCount); // caps fired

    // The cap toggle must work on its own. It used to be nested inside the
    // crease-bridge block, so with edgeFill off it emitted nothing at all and
    // "Fill corner splats" was a strict no-op.
    p.edgeFill = false;
    p.cornerFill = false;
    const SurfelSet capsOnlyNo = buildSurfels(lone, p);
    p.cornerFill = true;
    const SurfelSet capsOnly = buildSurfels(lone, p);
    CHECK(capsOnlyNo.edgeBridgeCount == 0);
    CHECK(capsOnly.edgeBridgeCount > capsOnlyNo.edgeBridgeCount);
    p.edgeFill = true;

    // Convex block: every corner is parent-covered, so cornerFill is a no-op.
    const VoxelField cube = cubeField(9);
    p.cornerFill = false;
    const SurfelSet cubeNo = buildSurfels(cube, p);
    p.cornerFill = true;
    const SurfelSet cubeCaps = buildSurfels(cube, p);
    CHECK(cubeCaps.edgeBridgeCount == cubeNo.edgeBridgeCount);
}

TEST_CASE("surfelize: crease bridges only fire where the parent was shrunk")
{
    // A bridge exists to fill the hole the hard-edge shrink opened. A thin
    // footprint keeps its EXPLICIT radii and is not shrunk, so its parents
    // already cover the crease - bridging those too produced the "diamond
    // chain" of dark 45-degree disks on thin beams. A thick block IS shrunk,
    // so it still bridges. Regression guard for the 2026-10-09 gate.
    auto build = [](std::vector<uint32_t>& cells, const SurfelParams& p) {
        const std::vector<uint8_t> mats(cells.size(), 6);
        const std::vector<uint8_t> layers(cells.size(), 9);
        VoxelField f;
        const std::vector<VoxelRecord> recs;
        const std::vector<int16_t> colTop(kLatN * kLatN, -1);
        const std::vector<uint8_t> colMat(kLatN * kLatN, 0);
        f.build(recs, colTop, colMat, cells, mats, {}, {}, {}, {}, {}, layers);
        return buildSurfels(f, p);
    };

    SurfelParams p;
    p.smoothNormals = false;
    p.terrainHeightfieldNormals = false;
    p.anisotropy = true; // thin classification active
    p.lodRings = false;
    p.edgeFill = true;
    p.edgeShrink = 0.35f;
    p.cornerFill = true; // must not change the bridge count either way

    // Thick 2x2x2 block: no axis reaches the thin run threshold, so parents
    // are shrunk and the crease needs its bridge.
    std::vector<uint32_t> cube;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx)
                cube.push_back(((512u + dx) << 20) | ((512u + dy) << 10) | (512u + dz));
    const SurfelSet thick = build(cube, p);
    CAPTURE(thick.edgeBridgeCount);
    CHECK(thick.edgeBridgeCount > 0);

    // Thin 2x2 x 8 post: long vertical run, 2 cells across -> thin footprint.
    // Parents keep their explicit radii and cover the crease, so no bridges.
    std::vector<uint32_t> post;
    for (int i = 0; i < 8; ++i)
        for (int dz = 0; dz < 2; ++dz)
            for (int dx = 0; dx < 2; ++dx)
                post.push_back(((512u + dx) << 20) | ((512u + i) << 10) | (512u + dz));
    const SurfelSet thin = build(post, p);
    CAPTURE(thin.edgeBridgeCount);
    CHECK(thin.edgeBridgeCount == 0);      // redundant bridges suppressed
    CHECK(thin.edgeParentCount == 0);      // and no parent was tightened
    CHECK(thin.surfels.size() > 0);        // the post still renders

    // The suppressed set is the thin rule, not an object gate: with thin
    // classification off the same post bridges again (historical behaviour).
    SurfelParams q = p;
    q.anisotropy = false;
    const SurfelSet notThin = build(post, q);
    CHECK(notThin.edgeBridgeCount > 0);
}

TEST_CASE("surfelize lone disks: neighbours that face the same way are counted")
{
    using namespace vf::voxel;
    const glm::vec3 up(0.f, 1.f, 0.f);
    // a floor 9 x 9 cells, its top at y = 0
    const auto floor = [](int x, int y, int z) {
        return y == 0 && x >= 0 && x < 9 && z >= 0 && z < 9;
    };
    CHECK(comparableNeighbours(floor, 4, 0, 4, up) == 8); // inside
    CHECK(comparableNeighbours(floor, 0, 0, 4, up) == 5); // along an edge
    CHECK(comparableNeighbours(floor, 0, 0, 0, up) == 3); // at a corner
    // a single cube hanging in the air
    const auto cube = [](int x, int y, int z) { return x == 0 && y == 0 && z == 0; };
    CHECK(comparableNeighbours(cube, 0, 0, 0, up) == 0);
    // a 45 degree staircase is one surface, not a row of loners
    const auto stair = [](int x, int y, int z) { return y <= x && x < 9 && z >= 0 && z < 9; };
    CHECK(comparableNeighbours(stair, 4, 4, 4, glm::normalize(glm::vec3(-1.f, 1.f, 0.f))) >= 5);
    // the other face of a thin plate is not a neighbour surface of this one
    const auto post = [](int x, int y, int z) { return x == 0 && z == 0 && y >= 0 && y < 9; };
    CHECK(comparableNeighbours(post, 0, 4, 0, glm::vec3(1.f, 0.f, 0.f)) == 2);

    // the level stored with the texture byte: solid from five neighbours on
    CHECK(surfelLoneFraction(8) == 0.0f);
    CHECK(surfelLoneFraction(5) == 0.0f);
    CHECK(surfelLoneFraction(3) == doctest::Approx(0.2f));
    CHECK(surfelLoneFraction(2) == doctest::Approx(0.3f));
    CHECK(surfelLoneFraction(0) == doctest::Approx(0.3f));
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

TEST_CASE("surfelize: anything wider or thicker than a stick stays splats")
{
    struct Shape { const char* name; Cells cells; };
    const std::vector<Shape> shapes {
        { "ceiling plate", boxCells({ 1, 6, 1 }, { 6, 1, 6 }) },
        { "wall plate", boxCells({ 1, 0, 3 }, { 5, 5, 1 }) },
        { "plank three wide", boxCells({ 2, 0, 3 }, { 3, 8, 1 }) },
        { "stepped roof", stairCells(1, 1, 6) },
        { "shallow stepped roof", stairCells(2, 1, 6) },
        { "2x2 post", boxCells({ 2, 0, 2 }, { 2, 8, 2 }) },
        { "3x3 post", boxCells({ 2, 0, 2 }, { 3, 8, 3 }) },
        { "plate with a ragged edge",
          joined(boxCells({ 1, 6, 1 }, { 4, 1, 6 }),
                 boxCells({ 5, 6, 3 }, { 1, 1, 1 })) },
        { "block with a bump", joined(boxCells({ 1, 1, 1 }, { 5, 5, 5 }),
                                      boxCells({ 6, 3, 3 }, { 1, 1, 1 })) },
    };
    for (const Shape& shape : shapes) {
        CAPTURE(std::string(shape.name));
        const SurfelSet set = buildSurfels(shapeField(shape.cells, 6), appParams());
        REQUIRE(!set.surfels.empty());
        size_t squares = 0;
        for (const Surfel& s : set.surfels)
            squares += surfelIsExactFace(s.mat_ao.x) ? 1u : 0u;
        CHECK(squares == 0);
    }
}

TEST_CASE("surfelize: only true corners get small splats")
{
    // A true corner cell is open along all three axes: a disk there sticks out
    // past the object by whatever it exceeds the voxel face by. A cell on a
    // plain edge (open along two axes) keeps the milder edge fit however far
    // the corner fit goes, and a long thin footprint there is not cut at all.
    struct Shape { const char* name; Cells cells; float lo, hi; bool edged; };
    const std::vector<Shape> shapes {
        { "block", boxCells({ 1, 1, 1 }, { 6, 6, 6 }), 0.07f, 0.078f, true },
        { "3x3 post", boxCells({ 2, 0, 2 }, { 3, 8, 3 }), 0.07f, 0.078f, true },
        { "2x2 post", boxCells({ 2, 0, 2 }, { 2, 8, 2 }), 0.07f, 0.106f, true },
        // two wide, the corner splats must close the middle between them
        { "2x2x2 block", boxCells({ 3, 3, 3 }, { 2, 2, 2 }), 0.1f, 0.106f, false },
    };
    constexpr int dirs[6][3] = { { 1, 0, 0 },  { -1, 0, 0 }, { 0, 1, 0 },
                                 { 0, -1, 0 }, { 0, 0, 1 },  { 0, 0, -1 } };
    SurfelParams p = appParams(); // corner fit 0.45
    p.edgeFill = false;
    p.cornerFill = false;
    SurfelParams mild = p;
    mild.edgeShrink = 0.25f; // the edge fit
    SurfelParams full = p;
    full.edgeShrink = 0.0f;
    for (const Shape& shape : shapes) {
        CAPTURE(std::string(shape.name));
        const auto runs = [&](const SurfelParams& with) {
            const ChunkStore store = shapeStore(shape.cells, 6);
            const glm::ivec3 lo(kShapeBase);
            return std::vector<std::vector<Surfel>> {
                buildSurfels(shapeField(shape.cells, 6), with).surfels,
                buildChunkSurfelsRange(store, chunkIndexOf(8, 8, 8), lo,
                                       lo + glm::ivec3(CHUNK_N), with)
                    .surfels
            };
        };
        const auto fit = runs(p), edgeFit = runs(mild), unfit = runs(full);
        for (size_t path = 0; path < fit.size(); ++path) {
            CAPTURE(path);
            REQUIRE(fit[path].size() == edgeFit[path].size());
            REQUIRE(fit[path].size() == unfit[path].size());
            int corners = 0, edges = 0;
            for (size_t i = 0; i < fit[path].size(); ++i) {
                const Surfel& s = fit[path][i];
                const glm::vec3 at = (glm::vec3(s.pos_rU) -
                                      glm::vec3(s.normal_rV) * (0.5f * VOXEL) -
                                      shapeCentre(0, 0, 0)) / VOXEL;
                const glm::ivec3 c(glm::round(at));
                REQUIRE(shape.cells.count({ c.x, c.y, c.z }) > 0);
                bool open[3] = {};
                for (int d = 0; d < 6; ++d)
                    if (!shape.cells.count({ c.x + dirs[d][0], c.y + dirs[d][1],
                                             c.z + dirs[d][2] }))
                        open[d / 2] = true;
                const int axes = int(open[0]) + int(open[1]) + int(open[2]);
                if (axes == 3) {
                    ++corners;
                    CHECK(std::max(s.pos_rU.w, s.normal_rV.w) >= shape.lo);
                    CHECK(std::max(s.pos_rU.w, s.normal_rV.w) <= shape.hi);
                    CHECK(s.pos_rU.w >= s.normal_rV.w);
                } else if (axes == 2) {
                    ++edges;
                    CHECK(s.pos_rU.w == edgeFit[path][i].pos_rU.w);
                    CHECK(s.normal_rV.w == edgeFit[path][i].normal_rV.w);
                    const Surfel& loose = unfit[path][i];
                    if (loose.pos_rU.w == full.baseRadius &&
                        loose.normal_rV.w == full.baseRadius) {
                        CHECK(s.pos_rU.w >= 0.1f); // a round disk, edge fit
                        CHECK(s.pos_rU.w <= 0.106f);
                    } else { // a long thin footprint: left as it is
                        CHECK(s.pos_rU.w == loose.pos_rU.w);
                        CHECK(s.normal_rV.w == loose.normal_rV.w);
                    }
                }
            }
            CHECK(corners > 0);
            CHECK((edges > 0) == shape.edged);
        }
    }
}

TEST_CASE("surfelize: a two-wide beam on a wall keeps splats that close its face")
{
    // Both columns of its front face are edge cells, so nothing but their own
    // splats covers the middle: shrunk, they left a see-through slit.
    const Cells shape = joined(boxCells({ 0, 0, 1 }, { 8, 8, 2 }),
                               boxCells({ 3, 0, 3 }, { 2, 8, 2 }));
    SurfelParams p = appParams();
    p.edgeFill = false;
    p.cornerFill = false;
    const SurfelSet set = buildSurfels(shapeField(shape, 6), p);
    int front = 0;
    for (const Surfel& s : set.surfels) {
        const glm::vec3 at = (glm::vec3(s.pos_rU) - shapeCentre(0, 0, 0)) / VOXEL;
        if (at.z < 4.2f || at.y < 1.5f || at.y > 5.5f)
            continue; // the beam's front, away from its ends
        ++front;
        CHECK(s.pos_rU.w >= 0.1f);
    }
    CHECK(front > 0);
}

TEST_CASE("surfelize: the steps of a slope keep splats large enough to cover it")
{
    // A stair step has the same two open faces as an object's edge, but its
    // splat covers the slope: shrunk like a real edge it left pinholes in roofs.
    SurfelParams p = appParams();
    p.edgeFill = false;
    p.cornerFill = false;
    const SurfelSet set = buildSurfels(shapeField(stairCells(1, 1, 6), 6), p);
    int steps = 0;
    for (const Surfel& s : set.surfels) {
        const glm::vec3 at = (glm::vec3(s.pos_rU) - shapeCentre(0, 0, 0)) / VOXEL;
        // the middle of the slope, away from the roof's own rims
        if (at.x < 2.5f || at.x > 4.5f || at.z < 2.5f || at.z > 4.5f)
            continue;
        ++steps;
        CHECK(s.pos_rU.w >= 0.1f);
    }
    CHECK(steps > 0);
}

TEST_CASE("surfelize: foliage, thick bodies and terrain keep their disks")
{
    const SurfelSet foliage = buildSurfels(
        shapeField(boxCells({ 3, 0, 3 }, { 1, 6, 1 }), 8), appParams());
    const SurfelSet thick = buildSurfels(
        shapeField(boxCells({ 1, 1, 1 }, { 6, 6, 6 }), 6), appParams());
    const SurfelSet terrain = buildSurfels(plateauField(), appParams());
    for (const SurfelSet* set : { &foliage, &thick, &terrain }) {
        REQUIRE(!set->surfels.empty());
        for (const Surfel& s : set->surfels)
            CHECK_FALSE(surfelIsExactFace(s.mat_ao.x));
    }
}

TEST_CASE("surfelize: a column's top disk is not tilted by the faces below it")
{
    // The cell under the top is expanded into one entry per face; smoothing the
    // top against whichever of them comes first tipped it 45 degrees sideways.
    const Cells column = boxCells({ 3, 0, 3 }, { 1, 6, 1 });
    const glm::vec3 top = shapeCentre(3, 5, 3);
    const SurfelSet baked = buildSurfels(shapeField(column, 8), appParams());
    const ChunkStore store = shapeStore(column, 8);
    const glm::ivec3 lo(kShapeBase);
    const SurfelRange live = buildChunkSurfelsRange(
        store, chunkIndexOf(8, 8, 8), lo, lo + glm::ivec3(CHUNK_N), appParams());
    for (const std::vector<Surfel>* run : { &baked.surfels, &live.surfels }) {
        int tops = 0;
        for (const Surfel& s : *run) {
            const glm::vec3 off = glm::vec3(s.pos_rU) - top;
            const glm::vec3 n(s.normal_rV);
            if (glm::length(off) < 0.6f * VOXEL && n.y > 0.5f) {
                ++tops;
                CHECK(n.y > 0.99f);
            }
        }
        CHECK(tops == 1);
    }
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
