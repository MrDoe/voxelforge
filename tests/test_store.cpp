// Unit tests for the runtime-explicit ChunkStore (M0 foundation):
// canonical chunk indexing, adoption from the synthesized pools, queries vs
// the VoxelField oracle, cell edits and the incremental chunk rebuild.
#include "voxel/chunk_index.hpp"
#include "voxel/chunk_store.hpp"
#include "voxel/layered_world.hpp"
#include "voxel/scenery.hpp"
#include "voxel/live_editor.hpp"
#include "voxel/picking.hpp" // voxelCenter: world position of a lattice cell
#include "voxel/surfelize.hpp"
#include "voxel/worldfile.hpp"
#include <doctest/doctest.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <vector>

using namespace vf::voxel;

namespace {

// One shared load of the default scenery for the cases that need a real world.
LayeredWorld& testLayeredWorld()
{
    static LayeredWorld lw;
    static const bool ok = lw.load(scenery::root() + "/world.json");
    REQUIRE(ok);
    return lw;
}

int latN() { return int(WORLD / VOXEL); }

// --- synthetic pool for fast, isolated edit tests ---------------------------
// One chunk with a single 8^3 brick: solid for ly < 4, air above. Block (0,0,0)
// so the editable surface sits at chunk-local y = 4.
std::vector<std::unique_ptr<ChunkPool>> syntheticPools(int ci, bool object)
{
    std::vector<std::unique_ptr<ChunkPool>> pools(kChunkCount);
    auto p = std::make_unique<ChunkPool>();
    uint32_t data[BRICK_WORDS];
    for (int z = 0; z < BRICK_N; ++z)
        for (int y = 0; y < BRICK_N; ++y)
            for (int x = 0; x < BRICK_N; ++x) {
                const size_t i = (size_t(z) * BRICK_N + y) * BRICK_N + x;
                const bool solid = y < 4;
                const int8_t sdf = solid ? -1 : 2;
                data[i * 2] = 0x40u | (0x80u << 8) | (0x20u << 16) |
                              (uint32_t(uint8_t(sdf)) << 24);
                data[i * 2 + 1] = 255u | (0u << 8) | (200u << 16) |
                                   ((4u | (object ? 0x80u : 0u)) << 24);
            }
    p->emitBrick(data);
    p->root = int32_t(p->bricks.empty() ? -1 : ((p->bricks.size() / BRICK_WORDS - 1) << 2 | 1));
    pools[size_t(ci)] = std::move(p);
    return pools;
}

ChunkStore makeSyntheticStore(int ci, bool object = false)
{
    ChunkStore s;
    const int n = latN();
    std::vector<int16_t> colTop(size_t(n) * n, 400);
    std::vector<uint8_t> colMat(size_t(n) * n, 3);
    s.adopt(syntheticPools(ci, object), colTop, colMat);
    return s;
}

// Structural validation of a rebuilt octree pool: every handle resolves and
// every brick index is in range.
bool validatePool(const ChunkPool& p)
{
    if (p.root < 0)
        return true;
    std::vector<uint32_t> stack { uint32_t(p.root) };
    while (!stack.empty()) {
        const uint32_t h = stack.back();
        stack.pop_back();
        if (h == kEmptyHandle || h == kSolidHandle)
            continue;
        if (handleIsBrick(h)) {
            if (size_t(h >> 2) * BRICK_WORDS + BRICK_WORDS > p.bricks.size())
                return false;
            continue;
        }
        const uint32_t ni = h >> 2;
        if (ni >= p.payload.size() || ni >= p.childBase.size())
            return false;
        const uint32_t base = p.childBase[ni];
        if (size_t(base) + 8 > p.handles.size())
            return false;
        for (int i = 0; i < 8; ++i) {
            const uint32_t pl = p.payload[ni];
            if (((pl & 0xFFu) >> i & 1u) == 0)
                continue; // invalid child
            stack.push_back(p.handles[base + uint32_t(i)]);
        }
    }
    return true;
}

} // namespace

TEST_CASE("chunk index: z-major round trip and cell mapping")
{
    CHECK(chunkIndexOf(0, 0, 0) == 0);
    CHECK(chunkIndexOf(1, 0, 0) == 1);
    CHECK(chunkIndexOf(0, 1, 0) == kChunkGridN);
    CHECK(chunkIndexOf(0, 0, 1) == kChunkGridN * kChunkGridN);
    for (int i = 0; i < 64; ++i) {
        const int cx = (i * 7) % kChunkGridN, cy = (i * 5) % kChunkGridN,
                  cz = (i * 3) % kChunkGridN;
        int ox, oy, oz;
        chunkCoordsOf(chunkIndexOf(cx, cy, cz), ox, oy, oz);
        CHECK(ox == cx);
        CHECK(oy == cy);
        CHECK(oz == cz);
    }
    CHECK(chunkIndexOfCell(5, 6, 7) == 0);
    CHECK(chunkIndexOfCell(CHUNK_N, 0, 0) == 1);
    CHECK(chunkIndexOfCell(0, 0, CHUNK_N) == kChunkGridN * kChunkGridN);
}

TEST_CASE("chunk store: synthetic adoption, query and pool validity")
{
    const int ci = chunkIndexOf(2, 1, 3);
    ChunkStore s = makeSyntheticStore(ci);
    CHECK(s.loaded());

    const int gx = 2 * CHUNK_N, gy = 1 * CHUNK_N, gz = 3 * CHUNK_N;
    // below the surface: solid; above: air
    CHECK(s.cellAt(gx + 2, gy + 2, gz + 3).solid);
    CHECK_FALSE(s.cellAt(gx + 2, gy + 5, gz + 3).solid);
    // solid material comes from the brick
    CHECK(s.cellAt(gx + 2, gy + 2, gz + 3).mat == 4);
    CHECK(s.sample(gx + 2, gy + 2, gz + 3).d < 0.0f);
    CHECK(s.sample(gx + 2, gy + 5, gz + 3).d > 0.0f);
    // far away: empty air, still a valid query
    CHECK_FALSE(s.cellAt(0, 0, 0).solid);
    // adopted pool is exposed and structurally valid
    REQUIRE(s.pool(ci) != nullptr);
    CHECK(validatePool(*s.pool(ci)));
    CHECK(s.stats().chunks == 1);
    CHECK(s.stats().bricks == 1);
}

// Minimal octree builder for the terrain fixtures: leaves are BRICK_N^3 cells,
// an internal node of side S has 8 children of side S/2, and a node is emitted
// only when it contains at least one non-empty brick. `topAt` returns the
// column height in CHUNK-LOCAL cells, or -1 for a void column. Mirrors
// ChunkStore::buildPoolOnly's handle encoding (child index bits: x, y, z).
int32_t buildTestOctree(ChunkPool& p, int side, int ox0, int oy0, int oz0,
                        const std::function<int(int, int)>& topAt)
{
    if (side == BRICK_N) {
        uint32_t data[BRICK_WORDS];
        bool any = false;
        for (int z = 0; z < BRICK_N; ++z)
            for (int y = 0; y < BRICK_N; ++y)
                for (int x = 0; x < BRICK_N; ++x) {
                    const size_t i = (size_t(z) * BRICK_N + y) * BRICK_N + x;
                    // Both the height lookup and the test must be in the SAME
                    // (chunk-local) space. Comparing a chunk-local top against
                    // the leaf-LOCAL y (0..7) silently fills every brick in a
                    // column whose top is >= 7, which is how a "ramp" fixture
                    // came out solid to the chunk ceiling. makeRidgeStore used
                    // to mask it with a `y > 7` guard inside its lambda; taking
                    // the origin as a parameter removes the whole class of bug.
                    const int top = topAt(ox0 + x, oz0 + z);
                    const bool solid = top >= 0 && (oy0 + y) <= top;
                    any |= solid;
                    const int8_t sdf = solid ? -1 : 2;
                    data[i * 2] = 0x40u | (0x80u << 8) | (0x20u << 16) |
                                  (uint32_t(uint8_t(sdf)) << 24);
                    data[i * 2 + 1] = 255u | (0u << 8) | (200u << 16) |
                                       (4u << 24);
                }
        return any ? int32_t(p.emitBrick(data)) : -1;
    }
    const int half = side / 2;
    const uint32_t nodeH = p.allocNode();
    const uint32_t base = p.childBase[nodeIndexOf(nodeH)];
    uint32_t validMask = 0;
    for (int i = 0; i < 8; ++i) {
        const int ox = (i & 1) * half, oy = ((i >> 1) & 1) * half,
                  oz = ((i >> 2) & 1) * half;
        const int32_t child = buildTestOctree(p, half, ox0 + ox, oy0 + oy,
                                              oz0 + oz, topAt);
        p.handles[base + i] = uint32_t(child);
        if (child >= 0)
            validMask |= 1u << i;
    }
    if (validMask == 0)
        return -1;
    // validMask only: the children are BRICKS, not solid terminals, so setting
    // solidMask would make adopt() promote them to -2 (fully solid).
    p.payload[nodeIndexOf(nodeH)] = validMask;
    return int32_t(nodeH);
}

// A square terrain patch centred on the chunk, 2*halfCells cells across and 8
// cells tall, with a RIDGE of half-width `ridgeHalf` running along z through
// the chunk's mid-x at height `ridgeTop`; the rest is flat at `baseTop`.
// Deliberately wider than any brush kernel support: a patch narrower than the
// kernel makes every outer sample a void, the coverage guard then skips the
// whole footprint, and the test would pass for the wrong reason.
ChunkStore makeRidgeStore(int ci, int halfCells, int ridgeHalf,
                          int baseTop = 4, int ridgeTop = 7)
{
    const int baseY = (ci / kChunkGridN % kChunkGridN) * CHUNK_N;
    int ccx, ccy, ccz;
    chunkCoordsOf(ci, ccx, ccy, ccz);
    const int gx0 = ccx * CHUNK_N, gz0 = ccz * CHUNK_N;
    auto p = std::make_unique<ChunkPool>();
    // Clamped to the chunk: a patch cannot extend outside it, and the negative
    // index would be a wild colTop write.
    const int lo = std::max(0, CHUNK_N / 2 - halfCells);
    const int hi = std::min(CHUNK_N, CHUNK_N / 2 + halfCells);
    const int mid = CHUNK_N / 2;
    auto topAt = [&](int x, int z) {
        if (x < lo || x >= hi || z < lo || z >= hi)
            return -1; // outside the patch: void, not terrain
        return (x >= mid - ridgeHalf && x <= mid + ridgeHalf) ? ridgeTop
                                                              : baseTop;
    };
    p->root = buildTestOctree(*p, CHUNK_N, 0, 0, 0, topAt);

    std::vector<std::unique_ptr<ChunkPool>> pools(kChunkCount);
    pools[size_t(ci)] = std::move(p);

    ChunkStore s;
    const int n = latN();
    // colTop is the landscape truth; -1 marks "no terrain record", which is
    // what keeps the void outside the patch from reading as editable.
    std::vector<int16_t> colTop(size_t(n) * size_t(n), int16_t(-1));
    std::vector<uint8_t> colMat(size_t(n) * size_t(n), 3);
    for (int z = lo; z < hi; ++z)
        for (int x = lo; x < hi; ++x) {
            const int top = (x >= mid - ridgeHalf && x <= mid + ridgeHalf)
                                ? ridgeTop
                                : baseTop;
            // m_colTop is indexed by GLOBAL lattice coords, not chunk-local:
            // ChunkStore::findColumn looks the adopted top up at the sample's
            // own (x,z). Writing chunk-local indices here leaves every real
            // column at -1 ("no terrain record") and the brush finds nothing.
            colTop[size_t(gz0 + z) * size_t(n) + size_t(gx0 + x)] =
                int16_t(baseY + top);
        }
    s.adopt(pools, colTop, colMat);
    return s;
}

// A staircase RAMP: the top steps down one cell every `run` columns along x,
// over a square patch. This is the shape a voxel slope always has, and the one
// a surfel normal has to describe. Taller than makeRidgeStore's 8 cells so the
// ramp has room to run.
ChunkStore makeRampStore(int ci, int halfCells, int run, int topBase = 20)
{
    int ccx, ccy, ccz;
    chunkCoordsOf(ci, ccx, ccy, ccz);
    const int baseY = ccy * CHUNK_N;
    const int gx0 = ccx * CHUNK_N, gz0 = ccz * CHUNK_N;
    const int lo = std::max(0, CHUNK_N / 2 - halfCells);
    const int hi = std::min(CHUNK_N, CHUNK_N / 2 + halfCells);
    auto p = std::make_unique<ChunkPool>();
    auto topAt = [&](int x, int z) {
        if (x < lo || x >= hi || z < lo || z >= hi)
            return -1;
        return std::max(1, topBase - (x - lo) / std::max(1, run));
    };
    p->root = buildTestOctree(*p, CHUNK_N, 0, 0, 0, topAt);

    std::vector<std::unique_ptr<ChunkPool>> pools(kChunkCount);
    pools[size_t(ci)] = std::move(p);

    ChunkStore s;
    const int n = latN();
    std::vector<int16_t> colTop(size_t(n) * size_t(n), int16_t(-1));
    std::vector<uint8_t> colMat(size_t(n) * size_t(n), 3);
    for (int z = lo; z < hi; ++z)
        for (int x = lo; x < hi; ++x)
            colTop[size_t(gz0 + z) * size_t(n) + size_t(gx0 + x)] =
                int16_t(baseY + topAt(x, z));
    s.adopt(pools, colTop, colMat);
    return s;
}

TEST_CASE("chunk store: clear edit removes cells and rebuilds locally")
{
    const int ci = chunkIndexOf(2, 1, 3);
    ChunkStore s = makeSyntheticStore(ci);
    const int gx = 2 * CHUNK_N, gy = 1 * CHUNK_N, gz = 3 * CHUNK_N;

    const uint64_t before = s.chunkHash(ci);
    // clear the top solid layer of the 8^3 block
    std::vector<StoreEdit> edits;
    for (int z = 0; z < BRICK_N; ++z)
        for (int x = 0; x < BRICK_N; ++x) {
            StoreEdit e;
            e.mode = StoreEdit::Mode::Clear;
            e.x = gx + x; e.y = gy + 3; e.z = gz + z;
            edits.push_back(e);
        }
    s.apply(edits);
    CHECK(s.chunkDirty(ci));
    s.rebuildDirty();
    CHECK_FALSE(s.chunkDirty(ci));
    CHECK(s.chunkHash(ci) != before);

    // cleared cells read air, the layer below stays solid
    CHECK_FALSE(s.cellAt(gx + 3, gy + 3, gz + 3).solid);
    CHECK(s.cellAt(gx + 3, gy + 2, gz + 3).solid);
    // the rebuilt pool is valid and the chunk-local edit did not touch others
    REQUIRE(s.pool(ci) != nullptr);
    CHECK(validatePool(*s.pool(ci)));
    CHECK(s.stats().chunks == 1);

    // put the layer back: solid again, same material
    std::vector<StoreEdit> restore;
    for (int z = 0; z < BRICK_N; ++z)
        for (int x = 0; x < BRICK_N; ++x) {
            StoreEdit e;
            e.mode = StoreEdit::Mode::Set;
            e.x = gx + x; e.y = gy + 3; e.z = gz + z;
            e.mat = 4;
            restore.push_back(e);
        }
    s.apply(restore);
    s.rebuildDirty();
    const StoreCell back = s.cellAt(gx + 3, gy + 3, gz + 3);
    CHECK(back.solid);
    CHECK(back.mat == 4);
    REQUIRE(s.pool(ci) != nullptr);
    CHECK(validatePool(*s.pool(ci)));
}

TEST_CASE("chunk store: set then clear round-trips the chunk (undo path)")
{
    // Undo replays the pre-stroke state of every touched cell as Set/Clear
    // edits (App::undoEdit). The store must return to the exact canonical
    // state - hash and surfels included - or an undone stroke lingers.
    const int ci = 0;
    ChunkStore s = makeSyntheticStore(ci);
    const SurfelParams sp;
    auto maxY = [](const std::vector<Surfel>& v) {
        float m = -1e9f;
        for (const Surfel& x : v)
            m = std::max(m, x.pos_rU.y);
        return m;
    };
    const uint64_t h0 = s.chunkHash(ci);
    const std::vector<Surfel> run0 = buildChunkSurfels(s, ci, sp);

    // raise material above the synthetic surface (solid for ly < 4)
    std::vector<StoreEdit> set;
    for (int dz = 1; dz <= 2; ++dz)
        for (int y = 5; y <= 7; ++y) {
            StoreEdit e;
            e.mode = StoreEdit::Mode::Set;
            e.x = 2; e.y = y; e.z = dz;
            e.mat = 6;
            e.hasColor = true;
            e.r = 10; e.g = 200; e.b = 30;
            set.push_back(e);
        }
    s.apply(set);
    s.rebuildDirty();
    for (const StoreEdit& e : set)
        CHECK(s.cellAt(e.x, e.y, e.z).solid);
    CHECK(s.chunkHash(ci) != h0);
    const std::vector<Surfel> run1 = buildChunkSurfels(s, ci, sp);
    CHECK(run1 != run0);
    CHECK(maxY(run1) > maxY(run0) + 0.2f);

    // undo: clear exactly the cells that were air before (the recorded inverse)
    std::vector<StoreEdit> clear;
    for (const StoreEdit& e : set) {
        StoreEdit inv;
        inv.mode = StoreEdit::Mode::Clear;
        inv.x = e.x; inv.y = e.y; inv.z = e.z;
        clear.push_back(inv);
    }
    s.apply(clear);
    s.rebuildDirty();
    for (const StoreEdit& e : clear)
        CHECK(!s.cellAt(e.x, e.y, e.z).solid);
    // The added geometry is gone: nothing sits above the original surface.
    // (Byte-exact equality would be too strict: the edited chunk's SDF band is
    // recomputed with the store's chamfer, so its shading differs from the
    // bake's until a full rebuild - see the live-editor round-trip test.)
    const std::vector<Surfel> after = buildChunkSurfels(s, ci, sp);
    CHECK(maxY(after) <= maxY(run0) + 0.01f);
    CHECK(s.chunkHash(ci) != 0); // still a valid, loaded chunk
}

TEST_CASE("chunk store: localized rebuild matches a full rebuild")
{
    LayeredWorld& lw = testLayeredWorld();
    ChunkStore& store = lw.store();
    const int n = latN();
    const int gx = 6 * CHUNK_N + 20, gz = 6 * CHUNK_N + 20;
    int topY = -1;
    for (int y = n - 2; y > 0; --y)
        if (store.cellAt(gx, y, gz).sdfRaw <= 0) {
            topY = y;
            break;
        }
    REQUIRE(topY > 10);
    const int ci = chunkIndexOf(6, topY / CHUNK_N, 6);

    // a small plateau edit
    std::vector<StoreEdit> edits;
    for (int dy = 1; dy <= 4; ++dy)
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx) {
                StoreEdit e;
                e.mode = StoreEdit::Mode::Set;
                e.x = gx + dx; e.y = topY + dy; e.z = gz + dz;
                e.mat = 2;
                edits.push_back(e);
            }
    // a carve nearby (both add + remove in the same rebuild)
    for (int dy = 0; dy >= -3; --dy) {
        StoreEdit e;
        e.mode = StoreEdit::Mode::Clear;
        e.x = gx + 8; e.y = topY + dy; e.z = gz + 8;
        edits.push_back(e);
    }
    // normalize the chunk to the rebuild convention first (the adopted bake
    // used an exact-ish Dijkstra; the live rebuild uses a chamfer transform)
    store.rebuildFull(ci);
    store.apply(edits);
    store.rebuildDirty(); // localized

    // snapshot the localized chunk cell by cell
    struct CellRec {
        bool solid;
        uint8_t mat;
        int8_t raw;
    };
    std::vector<CellRec> localized;
    const int cx0 = (ci % kChunkGridN) * CHUNK_N;
    const int cy0 = ((ci / kChunkGridN) % kChunkGridN) * CHUNK_N;
    const int cz0 = (ci / (kChunkGridN * kChunkGridN)) * CHUNK_N;
    for (int z = cz0; z < cz0 + CHUNK_N; ++z)
        for (int y = cy0; y < cy0 + CHUNK_N; ++y)
            for (int x = cx0; x < cx0 + CHUNK_N; ++x) {
                const StoreCell c = store.cellAt(x, y, z);
                localized.push_back({ c.solid, c.mat, c.sdfRaw });
            }

    store.rebuildFull(ci); // force the full-chunk path

    // Geometry AND distances must agree exactly: the localized rebuild only
    // touches the region that the edit can affect, and the full rebuild
    // re-derives the same bytes (verified cell by cell below).
    size_t idx = 0, signDiff = 0, matDiff = 0, distDiff = 0;
    for (int z = cz0; z < cz0 + CHUNK_N; ++z)
        for (int y = cy0; y < cy0 + CHUNK_N; ++y)
            for (int x = cx0; x < cx0 + CHUNK_N; ++x) {
                const StoreCell c = store.cellAt(x, y, z);
                const CellRec& r = localized[idx++];
                if (c.solid != r.solid)
                    ++signDiff;
                else if (c.solid && c.mat != r.mat)
                    ++matDiff;
                else if (c.sdfRaw != r.raw)
                    ++distDiff;
            }
    fprintf(stderr, "localized vs full: signDiff %zu matDiff %zu distDiff %zu\n",
            signDiff, matDiff, distDiff);
    CHECK(signDiff == 0);
    CHECK(matDiff == 0);
    CHECK(distDiff == 0);

    // the edit is still visible: a solid cell on top of the plateau
    CHECK(store.cellAt(gx, topY + 4, gz).solid);
    // and the carve reads air
    CHECK_FALSE(store.cellAt(gx + 8, topY, gz + 8).solid);
}

TEST_CASE("chunk store: overlay serialize/apply round trip")
{
    LayeredWorld& lw = testLayeredWorld();
    ChunkStore& store = lw.store();
    const int n = latN();
    const int gx = 7 * CHUNK_N + 15, gz = 7 * CHUNK_N + 15;
    int topY = -1;
    for (int y = n - 2; y > 0; --y)
        if (store.cellAt(gx, y, gz).sdfRaw <= 0) {
            topY = y;
            break;
        }
    REQUIRE(topY > 10);
    const int ci = chunkIndexOf(7, topY / CHUNK_N, 7);

    // edit, rebuild, snapshot
    std::vector<StoreEdit> edits;
    for (int dy = 1; dy <= 4; ++dy)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                StoreEdit e;
                e.mode = StoreEdit::Mode::Set;
                e.x = gx + dx; e.y = topY + dy; e.z = gz + dz;
                e.mat = 4;
                edits.push_back(e);
            }
    store.apply(edits);
    store.rebuildDirty();
    CHECK(store.hasEditedChunks());
    CHECK(std::find(store.editedChunks().begin(), store.editedChunks().end(), ci) !=
          store.editedChunks().end());
    const uint64_t wanted = store.chunkHash(ci);
    const std::vector<uint8_t> bytes = store.serializeEdited();
    CHECK(!bytes.empty());

    // clobber the chunk differently, then restore from the section payload
    StoreEdit clobber;
    clobber.mode = StoreEdit::Mode::Clear;
    clobber.x = gx; clobber.y = topY + 1; clobber.z = gz;
    store.apply({ clobber });
    store.rebuildDirty();
    CHECK(store.chunkHash(ci) != wanted);
    REQUIRE(store.applyEdited(bytes));
    CHECK(store.chunkHash(ci) == wanted);
    CHECK(store.cellAt(gx, topY + 4, gz).solid);

    // save/load through a real VXW v2 file (atomic writer path)
    const std::string path =
        (std::filesystem::temp_directory_path() / "vf_test_overlay.vxw").string();
    REQUIRE(store.saveOverlay(path));
    store.apply({ clobber });
    store.rebuildDirty();
    CHECK(store.chunkHash(ci) != wanted);
    REQUIRE(store.loadOverlay(path));
    CHECK(store.chunkHash(ci) == wanted);
    std::remove(path.c_str());

    // ALL OR NOTHING: a truncated section must be refused WITHOUT touching
    // the store. The old applier reset each chunk (bricks cleared) before
    // reading its payload, so a bad record left a half-applied store that
    // the next stroke then persisted over the whole session.
    store.apply({ clobber });
    store.rebuildDirty();
    const uint64_t before = store.chunkHash(ci);
    REQUIRE(before != wanted);
    std::vector<uint8_t> truncated(bytes.begin(), bytes.end() - 16);
    CHECK_FALSE(store.applyEdited(truncated));
    CHECK(store.chunkHash(ci) == before);
}

TEST_CASE("worldfile: temp paths are unique and the writer leaves none behind")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "vf_test_atomic";
    fs::create_directories(dir);
    const std::string path = (dir / "layer.vxw").string();
    // two writers (app + vf_mcp) must never share a temp name
    CHECK(worldfile::tempPathFor(path) != worldfile::tempPathFor(path));
    WorldFileData d;
    d.meta = { WORLD, VOXEL, WATER_LEVEL, uint32_t(GRID_N), 8 };
    d.voxels.push_back(VoxelRecord{});
    REQUIRE(worldfile::write(path, d));
    REQUIRE(worldfile::write(path, d)); // replace an existing file
    WorldFileData back;
    CHECK(worldfile::read(path, back));
    CHECK(back.voxels.size() == 1);
    size_t files = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        (void)e;
        ++files;
    }
    CHECK(files == 1); // no stray *.tmp
    fs::remove_all(dir);
}

TEST_CASE("chunk store: live editor patched run carries the stamp to the chunk")
{
    LayeredWorld& lw = testLayeredWorld();
    ChunkStore& store = lw.store();
    const int n = latN();
    const int gx = 5 * CHUNK_N + 12, gz = 5 * CHUNK_N + 12;
    int topY = -1;
    for (int y = n - 2; y > 0; --y)
        if (store.cellAt(gx, y, gz).sdfRaw <= 0) {
            topY = y;
            break;
        }
    REQUIRE(topY > 10);
    const int ci = chunkIndexOf(5, topY / CHUNK_N, 5);

    LiveEditor ed;
    ed.attach(&store);
    SurfelParams sp;

    // the pre-stamp run: chunkRun seeds from the store on first touch
    const size_t preN = ed.chunkRun(ci, sp).size();
    REQUIRE(preN > 0);

    std::vector<StoreEdit> edits;
    for (int dy = 1; dy <= 3; ++dy)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                StoreEdit e;
                e.mode = StoreEdit::Mode::Set;
                e.x = gx + dx;
                e.y = topY + dy;
                e.z = gz + dz;
                e.mat = 2;
                edits.push_back(e);
            }
    const std::vector<int> changed = ed.stamp(edits, sp);
    REQUIRE(std::find(changed.begin(), changed.end(), ci) != changed.end());

    // the stamp reached the GPU-side chunk run: non-empty, changed by the
    // stamp, and sealed (base parents + edge bridges regenerate together)
    const std::vector<Surfel>& run = ed.chunkRun(ci, sp);
    CHECK(!run.empty());
    CHECK(run.size() != preN);
    CHECK(run.size() ==
          ed.chunkSurfels(ci, sp).size() + ed.edgeCountOf(ci));
    const std::vector<Surfel>* runPtr = &ed.chunkRun(ci, sp);
    CHECK(runPtr == &run); // cached, no spurious rebuild

    // a second stamp re-marks the run dirty and rebuilds a sealed run
    StoreEdit paint;
    paint.mode = StoreEdit::Mode::Paint;
    paint.x = gx + 1;
    paint.y = topY + 3;
    paint.z = gz + 1;
    paint.hasColor = true;
    paint.r = 200;
    paint.g = 10;
    paint.b = 10;
    const std::vector<int> changed2 = ed.stamp({ paint }, sp);
    CHECK(std::find(changed2.begin(), changed2.end(), ci) != changed2.end());
    const std::vector<Surfel>& run2 = ed.chunkRun(ci, sp);
    CHECK(!run2.empty());
    CHECK(run2.size() ==
          ed.chunkSurfels(ci, sp).size() + ed.edgeCountOf(ci));
}

// --- re-derivation parity: a live edit must not re-aim untouched splats -----
namespace {

const int kFaceDir[6][3] = { { 1, 0, 0 },  { -1, 0, 0 }, { 0, 1, 0 },
                             { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

} // namespace

