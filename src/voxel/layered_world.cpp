#include "voxel/layered_world.hpp"
#include "voxel/common.hpp"
#include <algorithm>
#include <array>
#include <spdlog/spdlog.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>
#include <unordered_set>

namespace vf::voxel {

namespace {

constexpr int kLatN = int(WORLD / VOXEL);
constexpr int kBlockSize = 4; // presence-block granularity (cells)
constexpr int kBlocksPerAxis = CHUNK_N / kBlockSize;
constexpr int kGBlocks = GRID_N * kBlocksPerAxis; // global blocks per world axis

inline uint32_t cellKey(uint32_t x, uint32_t y, uint32_t z)
{
    return (x << 20) | (y << 10) | z;
}

// Open-addressing key -> packed appearance map, read-only after build so
// worker threads can query it lock-free.
struct CellMap {
    std::vector<uint32_t> keys; // key + 1; 0 = empty slot
    std::vector<uint64_t> vals; // r|g<<8|b<<16|refl<<24|rough<<32|mat<<40
    std::vector<uint32_t> idxs; // record index per slot (appearance inheritance)
    size_t mask = 0;

    static uint64_t pack(const VoxelRecord& v)
    {
        return uint64_t(v.r) | (uint64_t(v.g) << 8) | (uint64_t(v.b) << 16) |
               (uint64_t(v.reflectivity) << 24) | (uint64_t(v.roughness) << 32) |
               (uint64_t(v.materialId) << 40) | (uint64_t(v.reserved) << 48);
    }
    void build(const std::vector<VoxelRecord>& recs)
    {
        size_t cap = 1024;
        while (cap < recs.size() * 2)
            cap <<= 1;
        keys.assign(cap, 0);
        vals.assign(cap, 0);
        idxs.assign(cap, 0);
        mask = cap - 1;
        for (size_t i = 0; i < recs.size(); ++i)
            insert(cellKey(recs[i].x, recs[i].y, recs[i].z), pack(recs[i]), uint32_t(i));
    }
    inline size_t slot(uint32_t k) const { return (size_t(k) * 2654435761u) & mask; }
    void insert(uint32_t k, uint64_t val, uint32_t idx)
    {
        size_t i = slot(k);
        while (keys[i]) {
            if (keys[i] - 1 == k) {
                vals[i] = val;
                idxs[i] = idx;
                return;
            }
            i = (i + 1) & mask;
        }
        keys[i] = k + 1;
        vals[i] = val;
        idxs[i] = idx;
    }
    // found: appearance packed into `out`, record index into `idx`
    inline bool find(uint32_t k, uint64_t& out, uint32_t& idx) const
    {
        size_t i = slot(k);
        while (keys[i]) {
            if (keys[i] - 1 == k) {
                out = vals[i];
                idx = idxs[i];
                return true;
            }
            i = (i + 1) & mask;
        }
        return false;
    }
};

inline uint32_t paletteWordLo(uint8_t mat)
{
    const glm::vec3& c = kPalette[std::min(int(mat), kPaletteN - 1)];
    return uint32_t(c.r * 255.f) | (uint32_t(c.g * 255.f) << 8) |
           (uint32_t(c.b * 255.f) << 16);
}
// word1 layout: a|refl<<8|rough<<16|(mat|objFlag)<<24. The `a` byte is
// otherwise unused (255): the SVO shader reads only refl/rough/mat from word1,
// so it carries the per-cell texture override (0 = none) for phase 2. The
// store decode maps it onto StoreCell::tags, which the store surfel path
// forwards to tan_aspect.w.
inline uint32_t paletteWordHi(uint8_t mat, bool isObj = false, uint8_t tex = 0)
{
    const glm::vec2& rr = kMaterialReflection[std::min(int(mat), kPaletteN - 1)];
    return uint32_t(tex) | (uint32_t(rr.x) << 8) | (uint32_t(rr.y) << 16) |
           (uint32_t(mat) | (isObj ? 0x80u : 0u)) << 24;
}

inline void wordsFromPacked(uint64_t p, int sdfRaw, bool isObj, uint8_t tex,
                            uint32_t w[2])
{
    w[0] = uint32_t(p & 0xFFFFFFu) | (uint32_t(sdfRaw & 0xFF) << 24);
    w[1] = uint32_t(tex) | (uint32_t((p >> 24) & 0xFFu) << 8) |
           (uint32_t((p >> 32) & 0xFFu) << 16) |
           ((uint32_t((p >> 40) & 0xFFu) | (isObj ? 0x80u : 0u)) << 24);
}

unsigned long long sigOf(const std::filesystem::path& p)
{
    std::error_code ec;
    auto t = std::filesystem::last_write_time(p, ec);
    if (ec)
        return 0;
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch())
                  .count();
    return static_cast<unsigned long long>(ns) * 0x9E3779B97F4A7C15ull;
}

// Preferred owner slot for a layer file. IDs are persisted for the lifetime
// of a loaded world; this hash only chooses an initial slot after restart.
// The parser resolves the astronomically rare 8-bit collision by probing.
uint8_t preferredLayerId(const std::string& file)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : file) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return uint8_t(1 + (h % 254));
}

struct BuildCtx {
    const std::vector<VoxelRecord>* records = nullptr;
    const CellMap* map = nullptr;
    const VoxelField* field = nullptr;                // records-derived geometry oracle
    const uint8_t* blockSolid = nullptr;              // global presence grid (records+interior)
    std::vector<std::vector<uint32_t>> chunkRecords;  // per-chunk record indices
    uint32_t ugLo = 0, ugHi = 0;                      // underground interior words
    uint32_t waterLo = 0, waterHi = 0;                // submerged volume words
};

// 0 = empty, 1 = fully underground-solid, 2 = mixed (subdivide / brick).
// `blocks` may be null when the caller already knows the box holds no records.
int classifyBox(const BuildCtx& c, const uint8_t* blocks, bool anyKnown, int x0, int y0,
                int z0, int side)
{
    bool any = anyKnown;
    if (!any && blocks) {
        const int bn = side / kBlockSize;
        const int bx0 = x0 / kBlockSize, by0 = y0 / kBlockSize, bz0 = z0 / kBlockSize;
        for (int gz = bz0; gz < bz0 + bn && !any; ++gz)
            for (int gy = by0; gy < by0 + bn && !any; ++gy)
                for (int gx = bx0; gx < bx0 + bn && !any; ++gx)
                    any |= blocks[(size_t(gz) * kGBlocks + size_t(gy)) * kGBlocks +
                                  size_t(gx)] != 0;
    }
    if (any)
        return 2;
    // no geometry here: solid iff entirely below the lowest landscape top
    int topMin = 32767;
    for (int z = z0; z < z0 + side; ++z)
        for (int x = x0; x < x0 + side; ++x) {
            int16_t t = c.field->colTops()[size_t(z) * kLatN + size_t(x)];
            if (t < 0) {
                topMin = -1;
                goto noTerrain;
            }
            if (t < topMin)
                topMin = t;
        }
noTerrain:
    if (topMin < 0)
        return 0; // no landscape layer anywhere under this box
    return y0 + side - 1 < topMin ? 1 : 0;
}

void fillBrick(const BuildCtx& c, uint32_t* data, int bx0, int by0, int bz0)
{
    // Bake the VoxelField signed distance into the brick. The field is derived
    // purely from the layer records: terrain columns give the vertical distance,
    // object components contribute a flood-filled signed grid - negative inside
    // every solid (shells and enclosed interiors), so objects read solid at
    // every distance and there is no hollow-voxel / flood-leak hole. Appearance
    // is the exact record colour where one exists, otherwise the palette of the
    // field's material.
    for (int bz = 0; bz < BRICK_N; ++bz)
        for (int by = 0; by < BRICK_N; ++by)
            for (int bx = 0; bx < BRICK_N; ++bx) {
                int cx = bx0 + bx, cy = by0 + by, cz = bz0 + bz;
                VoxelField::Sample h = c.field->sample(cx, cy, cz);
                float worldYc = -0.5f * WORLD + (float(cy) + 0.5f) * VOXEL;
                uint32_t w[2];

                if (h.d < 0.0f) {
                    // solid: exact record colour if present, else palette material
                    uint64_t p;
                    uint32_t ridx;
                    if (c.map->find(cellKey(uint32_t(cx), uint32_t(cy), uint32_t(cz)), p,
                                    ridx))
                        wordsFromPacked(p, int(h.d / VOXEL), h.obj, h.tex, w);
                    else {
                        w[0] = paletteWordLo(h.mat) |
                               (uint32_t(int32_t(int(h.d / VOXEL)) & 0xFF) << 24);
                        w[1] = paletteWordHi(h.mat, h.obj, h.tex);
                    }
                } else if (worldYc < WATER_LEVEL) {
                    // water volume (shader-only surface at y = WATER_LEVEL).
                    // Water is AIR: the distance is at least 1, because 0
                    // reads as solid (raw <= 0) and a solid cell of the water
                    // marker (mat 9, an emitter) lights up the moment a live
                    // edit re-surfels the shore.
                    int sraw = h.d > 32.0f * VOXEL ? 32 : std::max(1, int(h.d / VOXEL));
                    w[0] = c.waterLo | (uint32_t(sraw & 0xFF) << 24);
                    w[1] = c.waterHi;
                } else {
                    // air: distance to nearest surface + material for hit shading
                    int sraw = h.d > 32.0f * VOXEL ? 32 : int(h.d / VOXEL);
                    w[0] = paletteWordLo(h.mat) | (uint32_t(sraw & 0xFF) << 24);
                    w[1] = paletteWordHi(h.mat, h.obj, h.tex);
                }
                size_t i = (size_t(bz) * BRICK_N + size_t(by)) * BRICK_N + bx;
                data[i * 2] = w[0];
                data[i * 2 + 1] = w[1];
            }
}

// World-space AABB -> set of chunk indices (with a margin so SDF tails at the
// chunk boundary are rebuilt too).
inline std::vector<int> chunkRangeFromAABB(const WorldAABB& b)
{
    std::vector<int> out;
    auto clampC = [](int c) { return c < 0 ? 0 : (c > GRID_N - 1 ? GRID_N - 1 : c); };
    // b is in world meters; a chunk spans CHUNK_N cells = CHUNK_N * VOXEL m
    const float chunkW = float(CHUNK_N) * VOXEL;
    auto toChunk = [&](float x) {
        int c = int(std::floor((x + 0.5f * WORLD) / chunkW));
        return clampC(c);
    };
    int margin = 2;
    int cx0 = clampC(toChunk(b.lo.x) - margin), cx1 = clampC(toChunk(b.hi.x) + margin);
    int cy0 = clampC(toChunk(b.lo.y) - margin), cy1 = clampC(toChunk(b.hi.y) + margin);
    int cz0 = clampC(toChunk(b.lo.z) - margin), cz1 = clampC(toChunk(b.hi.z) + margin);
    for (int cz = cz0; cz <= cz1; ++cz)
        for (int cy = cy0; cy <= cy1; ++cy)
            for (int cx = cx0; cx <= cx1; ++cx)
                out.push_back(cx + cy * GRID_N + cz * GRID_N * GRID_N);
    return out;
}

} // namespace

bool LayeredWorld::load(const std::string& manifestPath)
{
    m_manifestPath = manifestPath;
    bool full = true;
    std::vector<int> dirty;
    double readMs = 0, fieldMs = 0;
    if (!parseAndComputeDirty(full, dirty, readMs, fieldMs)) {
        m_loaded = false;
        return false;
    }
    auto tSvo = std::chrono::steady_clock::now();
    if (!rebuildNow(full, dirty, glm::vec3(0))) {
        m_loaded = false;
        return false;
    }
    double svoMs = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - tSvo)
                       .count();
    spdlog::info("layered_world: load {:.0f} ms (read {:.0f}, field {:.0f}, svo {:.0f})",
                 readMs + fieldMs + svoMs, readMs, fieldMs, svoMs);
    m_hasFullBuild = true;
    m_loaded = true;
    return true;
}

bool LayeredWorld::parseAndComputeDirty(bool& outFull, std::vector<int>& outDirty,
                                        double& outReadMs, double& outFieldMs)
{
    auto tLoad = std::chrono::steady_clock::now();
    std::vector<worldfile::WorldLayer> manifest;
    if (!worldfile::loadManifest(m_manifestPath, manifest))
        return false;

    std::string dir = m_manifestPath;
    size_t slash = dir.find_last_of("/\\");
    dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);

    WorldFileMeta expected{ WORLD, VOXEL, WATER_LEVEL, uint32_t(GRID_N), 8 };
    m_layersMeta.clear();
    m_signatures.clear();
    m_records.clear();
    m_colTop.assign(size_t(kLatN) * kLatN, -1);
    m_colMat.assign(size_t(kLatN) * kLatN, 0);
    m_objCells.clear();
    m_objMats.clear();
    m_objTexs.clear();
    m_objLayerIds.clear();
    m_carveCells.clear();
    m_carveMats.clear();
    m_raiseCells.clear();
    m_raiseMats.clear();
    m_blockSolid.clear();

    std::unordered_set<uint32_t> claimed;
    claimed.reserve(1u << 22);

    auto addSig = [&](const std::string& file) -> unsigned long long {
        std::filesystem::path p = std::filesystem::path(dir) / file;
        std::error_code ec;
        unsigned long long sz = static_cast<unsigned long long>(
            ec ? 0ull : std::filesystem::file_size(p, ec));
        unsigned long long sig = sigOf(p) ^ (sz * 0x9E3779B97F4A7C15ull);
        m_signatures.push_back({ p.string(), sigOf(p), sz });
        return sig;
    };

    addSig(m_manifestPath);

    // per-layer record AABB + enabled-state + content signature, used to
    // derive the dirty chunk set for incremental rebuilds.
    std::map<std::string, WorldAABB> curBox;
    std::map<std::string, bool> curEnabled;
    std::map<std::string, unsigned long long> curSig;
    std::map<std::string, uint64_t> curPlace;
    std::map<std::string, uint8_t> curLayerIds;
    std::map<std::string, glm::vec3> curPivots;
    std::string landscapeFile;
    for (const auto& l : manifest) {
        curEnabled[l.file] = l.enabled;
        if (l.name == "landscape" || l.file == "landscape.vxw")
            landscapeFile = l.file;
    }

    // Stable owner IDs are allocated only for enabled object/scatter layers —
    // the same roles transformRecords can place. Sorted filenames make a fresh
    // process deterministic; retaining m_prevLayerIds keeps IDs stable while
    // layers are toggled or new files are added during a session.
    {
        std::vector<std::string> ownerFiles;
        for (const auto& l : manifest)
            if (l.enabled && !l.role.empty() && l.role != "packed" &&
                (l.role == "object" || l.role == "scatter"))
                ownerFiles.push_back(l.file);
        std::sort(ownerFiles.begin(), ownerFiles.end());
        ownerFiles.erase(std::unique(ownerFiles.begin(), ownerFiles.end()),
                         ownerFiles.end());
        std::array<bool, 255> used{};
        for (const std::string& file : ownerFiles) {
            uint8_t id = 0;
            const auto old = m_prevLayerIds.find(file);
            if (old != m_prevLayerIds.end() && old->second != 0 &&
                !used[old->second]) {
                id = old->second;
            } else {
                const uint8_t start = preferredLayerId(file);
                for (unsigned step = 0; step < 254; ++step) {
                    const uint8_t candidate =
                        uint8_t(1 + ((unsigned(start) - 1 + step) % 254));
                    if (!used[candidate]) {
                        id = candidate;
                        break;
                    }
                }
            }
            if (id == 0) {
                spdlog::warn("layered_world: no owner id left for '{}'; rotation disabled",
                             file);
                continue;
            }
            used[id] = true;
            curLayerIds[file] = id;
        }
    }

    for (const worldfile::WorldLayer& l : manifest) {
        // remember every non-packed layer (enabled or not) so GUI persistence
        // can never silently delete a temporarily disabled layer; dedupe by
        // file (first entry wins) so corrupt manifests cannot multiply rows.
        // "micro" layers are REMEMBERED (so persistWorldLayers keeps them) but
        // never merged here: they live on their own fine lattice and are loaded
        // into separate SVO worlds by App::loadMicroObjects.
        if (l.role == "packed")
            continue;
        bool known = false;
        for (const auto& k : m_layersMeta)
            known |= (k.file == l.file);
        if (!known)
            m_layersMeta.push_back(l);
        if (!l.enabled)
            continue;
        if (l.role == "micro")
            continue; // never enters the world record set
        // parse-cache: only re-read layers whose mtime+size changed
        const std::string path = dir + l.file;
        std::error_code ec;
        unsigned long long sz =
            static_cast<unsigned long long>(std::filesystem::file_size(path, ec));
        unsigned long long mt = sigOf(path);
        LayerCacheEntry& ce = m_layerCache[l.file];
        const std::vector<VoxelRecord>* vox = nullptr;
        if (ce.valid && ce.mtime == mt && ce.size == sz && ce.scale == l.scale) {
            vox = &ce.voxels;
        } else {
            WorldFileData data;
            if (!worldfile::read(path, data)) {
                spdlog::error("layered_world: cannot read layer '{}'", l.file);
                ce.valid = false;
                continue;
            }
            const bool isPlaceable = l.role == "object" || l.role == "scatter";
            const bool metaMatch =
                data.meta.worldSize == expected.worldSize &&
                data.meta.voxelSize == expected.voxelSize &&
                data.meta.gridN == expected.gridN;
            if (!metaMatch && !isPlaceable) {
                spdlog::error("layered_world: layer '{}' meta mismatch", l.file);
                ce.valid = false;
                continue;
            }
            // A layer FINER than the world lattice is a high-detail micro
            // object, not world geometry. Silently resampling it onto the 0.1 m
            // lattice would throw away every feature it exists to carry and
            // look like it worked, so refuse instead. Listing such a file as
            // role "micro" is the supported path (it is loaded into its own
            // SVO world); role "object" here is a manifest mistake.
            if (isPlaceable && data.meta.voxelSize < expected.voxelSize) {
                spdlog::error("layered_world: layer '{}' has voxelSize {} < world "
                              "voxel {} - refusing to resample it onto the world "
                              "lattice (list it as role \"micro\" to render it at "
                              "its own resolution)",
                              l.file, data.meta.voxelSize, expected.voxelSize);
                ce.valid = false;
                continue;
            }
            ce.mtime = mt;
            ce.size = sz;
            ce.scale = l.scale;
            if (isPlaceable && (!metaMatch || l.scale != 1.f)) {
                std::vector<VoxelRecord> normalized;
                worldfile::resampleRecords(data.voxels, data.meta, expected,
                                           l.scale, normalized);
                ce.voxels = std::move(normalized);
            } else {
                ce.voxels = std::move(data.voxels);
            }
            ce.valid = true;
            vox = &ce.voxels;
        }
        curSig[l.file] = addSig(l.file);
        const bool isLandscape = (l.name == "landscape" || l.file == "landscape.vxw");
        const bool isCarve = (l.role == "carve");
        const bool isRaise = (l.role == "raise");
        const bool isPlaceable = l.role == "object" || l.role == "scatter";
        uint8_t layerId = 0;
        if (isPlaceable) {
            const auto id = curLayerIds.find(l.file);
            if (id != curLayerIds.end())
                layerId = id->second;
            glm::vec3 pivot;
            if (worldfile::recordBottomCenter(*vox, expected, pivot))
                curPivots[l.file] =
                    pivot + glm::vec3(l.pos[0], l.pos[1], l.pos[2]);
        }
        // Runtime placement (manifest pos/rot): object and scatter layers may
        // be translated and rotated about their bottom-center on the fly. The
        // record AABB below follows the placed records, so a placement change
        // marks both the old and the new footprint dirty (the moved layer's
        // chunks rebuild, the rest is reused verbatim).
        const std::vector<VoxelRecord>* layerVox = vox;
        std::vector<VoxelRecord> placed;
        const float rot[3] = { l.rotDeg, l.rotX, l.rotZ };
        if ((l.role == "object" || l.role == "scatter") &&
            (l.pos[0] != 0.f || l.pos[1] != 0.f || l.pos[2] != 0.f ||
             rot[0] != 0.f || rot[1] != 0.f || rot[2] != 0.f)) {
            worldfile::transformRecords(*vox, expected,
                                        glm::vec3(l.pos[0], l.pos[1], l.pos[2]),
                                        rot[0], rot[1], rot[2], placed);
            layerVox = &placed;
        }
        // placement hash: a rotation that leaves the AABB unchanged (a
        // near-symmetric footprint) still rebuilds - the box check alone
        // would miss it
        uint64_t placeKey = 1469598103934665603ULL;
        for (int c = 0; c < 3; ++c) {
            uint32_t bits;
            std::memcpy(&bits, &l.pos[c], 4);
            placeKey ^= bits;
            placeKey *= 1099511628211ULL;
        }
        for (int c = 0; c < 3; ++c) {
            uint32_t bits;
            std::memcpy(&bits, &rot[c], 4);
            placeKey ^= bits;
            placeKey *= 1099511628211ULL;
        }
        {
            uint32_t bits;
            std::memcpy(&bits, &l.scale, 4);
            placeKey ^= bits;
            placeKey *= 1099511628211ULL;
        }
        curPlace[l.file] = placeKey;

        WorldAABB& box = curBox[l.file];
        for (const VoxelRecord& v : *layerVox) {
            uint32_t key = cellKey(v.x, v.y, v.z);
            glm::vec3 wp = v.position(expected);
            box.lo = glm::min(box.lo, wp);
            box.hi = glm::max(box.hi, wp);
            if (isCarve) {
                // subtractive field: carve cells are fed to VoxelField::build as a
                // separate (carved) volume and never enter the merged record set.
                m_carveCells.push_back(key);
                m_carveMats.push_back(v.materialId);
                continue;
            }
            if (isRaise) {
                // additive field: raise cells lift the terrain heightfield and
                // never enter the merged record set.
                m_raiseCells.push_back(key);
                m_raiseMats.push_back(v.materialId);
                continue;
            }
            if (claimed.insert(key).second)
                m_records.push_back(v);
            if (isLandscape) {
                int16_t& top = m_colTop[size_t(v.z) * kLatN + size_t(v.x)];
                if (v.y > top) {
                    top = int16_t(v.y);
                    m_colMat[size_t(v.z) * kLatN + size_t(v.x)] = v.materialId;
                }
            } else {
                m_objCells.push_back(key);
                m_objMats.push_back(v.materialId);
                m_objTexs.push_back(v.reserved);
                m_objLayerIds.push_back(layerId);
            }
        }
    }

    // --- decide full vs incremental rebuild -------------------------------
    // Toggles stay incremental: only layers whose enabled-state, record AABB
    // or file content changed mark their chunk range dirty.
    const double readMs = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - tLoad)
                              .count();
    auto tField = std::chrono::steady_clock::now();
    bool full = !m_hasFullBuild;
    WorldAABB dirty;
    bool dirtyValid = false;
    for (const auto& kv : curEnabled) {
        bool changed = true;
        auto pit = m_prevEnabled.find(kv.first);
        if (pit != m_prevEnabled.end() && pit->second == kv.second) {
            auto pbox = m_prevBox.find(kv.first);
            auto cbox = curBox.find(kv.first);
            auto psig = m_prevSig.find(kv.first);
            auto csig = curSig.find(kv.first);
            bool sigSame =
                (psig == m_prevSig.end()) == (csig == curSig.end()) &&
                (psig == m_prevSig.end() || psig->second == csig->second);
            bool placeSame = false;
            auto pplace = m_prevPlace.find(kv.first);
            auto cplace = curPlace.find(kv.first);
            placeSame = (pplace == m_prevPlace.end()) == (cplace == curPlace.end()) &&
                        (pplace == m_prevPlace.end() || pplace->second == cplace->second);
            if (sigSame && placeSame && pbox != m_prevBox.end() && cbox != curBox.end() &&
                pbox->second.lo == cbox->second.lo && pbox->second.hi == cbox->second.hi)
                changed = false;
        }
        if (changed) {
            if (kv.first == landscapeFile)
                full = true;
            // dirty whatever box we know: the current one (enabled / content
            // change) or the previous one (layer just disabled - its chunks
            // must be rebuilt or the old geometry would linger). A placement
            // change needs BOTH: the new footprint to build the moved layer
            // and the old one to erase the geometry it left behind.
            const auto cbox = curBox.find(kv.first);
            const auto pbox = m_prevBox.find(kv.first);
            if (cbox != curBox.end()) {
                dirty.lo = glm::min(dirty.lo, cbox->second.lo);
                dirty.hi = glm::max(dirty.hi, cbox->second.hi);
                dirtyValid = true;
            }
            if (pbox != m_prevBox.end()) {
                dirty.lo = glm::min(dirty.lo, pbox->second.lo);
                dirty.hi = glm::max(dirty.hi, pbox->second.hi);
                dirtyValid = true;
            }
        }
    }
    for (const auto& kv : m_prevEnabled) {
        if (curEnabled.find(kv.first) == curEnabled.end()) {
            auto pbox = m_prevBox.find(kv.first);
            if (pbox != m_prevBox.end()) {
                dirty.lo = glm::min(dirty.lo, pbox->second.lo);
                dirty.hi = glm::max(dirty.hi, pbox->second.hi);
                dirtyValid = true;
            }
            if (kv.first == landscapeFile)
                full = true;
        }
    }

    std::vector<int> dirtyChunks;
    if (dirtyValid && !full) {
        dirtyChunks = chunkRangeFromAABB(dirty);
        if (dirtyChunks.empty() || dirtyChunks.size() > 1024)
            full = true;
    }
    if (full)
        dirtyChunks.clear();

    const double fieldMs = std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - tField)
                               .count();

    outFull = full;
    outDirty = std::move(dirtyChunks);
    outReadMs = readMs;
    outFieldMs = fieldMs;

    m_prevBox = std::move(curBox);
    m_prevEnabled = std::move(curEnabled);
    m_prevSig = std::move(curSig);
    m_prevPlace = std::move(curPlace);
    m_prevLayerIds = std::move(curLayerIds);
    m_prevPivots = std::move(curPivots);
    return true;
}

LayeredWorld::ReloadResult LayeredWorld::reloadIfChanged(glm::vec3 cam)
{
    if (!m_loaded)
        return kNone;
    // A running rebuild thread is READING the shared record arrays
    // (m_records, m_colTop, m_objCells, ...) that parseAndComputeDirty
    // below REWRITES - it clears and refills them. Bail out BEFORE the
    // rewrite, not after: kick() checks m_rebuildRunning too late, by which
    // point the arrays have already been swapped under the running thread's
    // feet (a use-after-free that surfaces much later as heap corruption).
    // requestReload() has the same guard in the same place. The change is
    // picked up on the next poll (~0.5 s) once the rebuild has finished.
    if (m_rebuildRunning)
        return kNone;
    for (const Signature& s : m_signatures) {
        std::error_code ec;
        unsigned long long sz = static_cast<unsigned long long>(
            ec ? 0ull : std::filesystem::file_size(s.path, ec));
        if (ec || sigOf(s.path) != s.mtime || sz != s.size) {
            spdlog::info("layered_world: '{}' changed on disk, rebuilding", s.path);
            bool full = true;
            std::vector<int> dirty;
            double r = 0, f = 0;
            if (!parseAndComputeDirty(full, dirty, r, f))
                return kNone;
            if (!full && dirty.empty()) {
                // Manifest-only edit that touches no layer (e.g. a GUI texture
                // swap rewriting the "textures" key): the parse above already
                // refreshed the signatures, so there is nothing to rebuild and
                // no reason to pay a full VoxelField rebuild for it.
                spdlog::info("layered_world: manifest-only change, layers unchanged");
                return kNone;
            }
            return kick(full, std::move(dirty), cam);
        }
    }
    return kNone;
}

bool LayeredWorld::rebuildNow(bool full, const std::vector<int>& dirty, glm::vec3 cam)
{
    std::vector<std::unique_ptr<ChunkPool>> newPools;
    Stats s;
    if (!buildInto(full, dirty, &m_pools, cam, m_gpu, newPools, m_field, s))
        return false;
    m_pools = std::move(newPools);
    m_stats = s;
    m_storeStale = true;
    return true;
}

LayeredWorld::ReloadResult LayeredWorld::kick(bool full, std::vector<int> dirty, glm::vec3 cam)
{
    if (m_rebuildRunning)
        return kNone;
    if (m_rebuildThread.joinable())
        m_rebuildThread.join();
    if (getenv("VF_SYNC_RELOAD")) {
        if (!rebuildNow(full, dirty, cam))
            return kNone;
        return kSyncDone;
    }
    m_rebuildRunning = true;
    m_rebuildDone = false;
    m_rebuildThread = std::thread([this, full, dirty, cam]() {
        std::vector<std::unique_ptr<ChunkPool>> newPools;
        GpuWorld g;
        VoxelField f;
        Stats s;
        std::vector<uint8_t> reused;
        // Borrow (never move) unchanged pools: the main thread may read
        // m_pools concurrently (store() -> adopt after Clear).
        const bool ok = buildInto(full, dirty, &m_pools, cam, g, newPools, f, s, &reused);
        if (ok) {
            std::lock_guard<std::mutex> lk(m_pendingMtx);
            m_pending = std::make_unique<PendingBuild>();
            m_pending->gpu = std::move(g);
            m_pending->pools = std::move(newPools);
            m_pending->reused = std::move(reused);
            m_pending->field = std::move(f);
            m_pending->stats = s;
        }
        // A refused build publishes NOTHING: an empty PendingBuild used to be
        // installed as an empty world (no GPU geometry, no pools).
        m_rebuildDone = true;
        m_rebuildRunning = false;
    });
    return kStartedAsync;
}

void LayeredWorld::requestReload(glm::vec3 cam, bool full)
{
    if (m_rebuildRunning)
        return;
    std::vector<int> dirty; // empty => full
    bool f = full;
    double r = 0, ff = 0;
    if (parseAndComputeDirty(f, dirty, r, ff))
        kick(full, std::move(dirty), cam);
}

bool LayeredWorld::consumeRebuild()
{
    if (!m_rebuildDone.load(std::memory_order_acquire))
        return false;
    std::unique_lock<std::mutex> lk(m_pendingMtx);
    if (!m_pending) {
        m_rebuildDone = false;
        return false;
    }
    m_gpu = std::move(m_pending->gpu);
    for (size_t ci = 0; ci < m_pending->reused.size() && ci < m_pools.size(); ++ci)
        if (m_pending->reused[ci] && !m_pending->pools[ci])
            m_pending->pools[ci] = std::move(m_pools[ci]);
    m_pools = std::move(m_pending->pools);
    m_field = std::move(m_pending->field);
    m_stats = m_pending->stats;
    m_storeStale = true;
    m_pending.reset();
    lk.unlock();
    m_rebuildDone = false;
    return true;
}

bool LayeredWorld::buildInto(bool full, const std::vector<int>& dirty,
                              std::vector<std::unique_ptr<ChunkPool>>* prevPools,
                              glm::vec3 camPos, GpuWorld& outGpu,
                              std::vector<std::unique_ptr<ChunkPool>>& outPools,
                              VoxelField& outField, Stats& outStats,
                              std::vector<uint8_t>* reusedOut)
{
    auto t0 = std::chrono::steady_clock::now();
    if (m_records.empty()) {
        spdlog::warn("layered_world: no records - refusing to synthesize");
        return false;
    }

    CellMap map;
    map.build(m_records);

    BuildCtx ctx;
    ctx.records = &m_records;
    ctx.map = &map;
    ctx.field = &outField;
    ctx.chunkRecords.resize(size_t(GRID_N) * GRID_N * GRID_N);
    ctx.ugLo = paletteWordLo(2);
    ctx.ugHi = paletteWordHi(2);
    {
        glm::vec3 wc(0.06f, 0.22f, 0.28f); // matches analytic water tint
        ctx.waterLo = uint32_t(wc.r * 255.f) | (uint32_t(wc.g * 255.f) << 8) |
                      (uint32_t(wc.b * 255.f) << 16);
        // byte 0 of word1 is the texture override slot: 0 = none (water is
        // shaded analytically and never carries a texture)
        ctx.waterHi = (130u << 8) | (25u << 16) | (9u << 24); // shiny, mat 9
    }

    // records-derived geometry oracle: terrain columns + flood-filled object
    // components with a signed distance transform. Replaces the old analytic
    // scene() sampling entirely.
    outField.build(m_records, m_colTop, m_colMat, m_objCells, m_objMats,
                   m_objTexs, m_carveCells, m_carveMats, m_raiseCells,
                   m_raiseMats, m_objLayerIds);

    // global presence grid (record cells + object interiors) for the SVO builder
    const size_t gBlocks = size_t(kGBlocks) * kGBlocks * kGBlocks;
    std::vector<uint8_t> blockSolid(gBlocks, 0);
    auto markBlock = [&](int x, int y, int z) {
        size_t bi = (size_t(z / kBlockSize) * kGBlocks + size_t(y / kBlockSize)) *
                        kGBlocks +
                    size_t(x / kBlockSize);
        blockSolid[bi] = 1;
    };
    for (const VoxelRecord& v : m_records)
        markBlock(v.x, v.y, v.z);
    const std::vector<uint8_t>& objMask = outField.objectBlockMask();
    for (size_t i = 0; i < gBlocks; ++i)
        blockSolid[i] |= objMask[i];

    ctx.blockSolid = blockSolid.data();

    for (size_t i = 0; i < m_records.size(); ++i) {
        const VoxelRecord& v = m_records[i];
        size_t ci = (size_t(v.z) / CHUNK_N) * GRID_N * GRID_N +
                    (size_t(v.y) / CHUNK_N) * GRID_N + size_t(v.x) / CHUNK_N;
        ctx.chunkRecords[ci].push_back(uint32_t(i));
    }

    const size_t numChunks = ctx.chunkRecords.size();
    outPools.clear();
    outPools.resize(numChunks);
    if (reusedOut)
        reusedOut->assign(numChunks, 0);

    std::unordered_set<int> dirtySet(dirty.begin(), dirty.end());

    // camera-distance-priority visit order: nearest chunks are built first so a
    // rebuild (especially an incremental one) makes the visible volume correct
    // before the far field.
    std::vector<size_t> order(numChunks);
    for (size_t ci = 0; ci < numChunks; ++ci)
        order[ci] = ci;
    {
        const float chunkM = CHUNK_N * VOXEL;
        const float half = WORLD * 0.5f;
        std::vector<float> dist(numChunks);
        for (size_t ci = 0; ci < numChunks; ++ci) {
            int cz = int(ci / (GRID_N * GRID_N));
            int cy = int((ci / GRID_N) % GRID_N);
            int cx = int(ci % GRID_N);
            glm::vec3 c = (glm::vec3(float(cx), float(cy), float(cz)) + 0.5f) * chunkM -
                          glm::vec3(half);
            glm::vec3 d = c - camPos;
            dist[ci] = glm::dot(d, d);
        }
        std::sort(order.begin(), order.end(),
                  [&](size_t a, size_t b) { return dist[a] < dist[b]; });
    }

    std::atomic<size_t> next{ 0 };
    unsigned hc = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < hc; ++t)
        threads.emplace_back([&] {
            for (;;) {
                size_t oi = next.fetch_add(1);
                if (oi >= numChunks)
                    return;
                size_t ci = order[oi];
                // reuse the cached pool unless this chunk must be rebuilt
                if (!full && dirtySet.find(int(ci)) == dirtySet.end()) {
                    if (prevPools && (*prevPools)[ci]) {
                        if (reusedOut)
                            (*reusedOut)[ci] = 1; // borrowed, see PendingBuild
                        else
                            outPools[ci] = std::move((*prevPools)[ci]);
                    }
                    continue;
                }
                if (ctx.chunkRecords[ci].empty()) {
                    // no records: drop any previous geometry (the post-process
                    // step may promote fully-below-ground chunks to solid)
                    outPools[ci].reset();
                    continue;
                }
                int cz = int(ci / (GRID_N * GRID_N));
                int cy = int((ci / GRID_N) % GRID_N);
                int cx = int(ci % GRID_N);
                int x0 = cx * CHUNK_N, y0 = cy * CHUNK_N, z0 = cz * CHUNK_N;

                auto pool = std::make_unique<ChunkPool>();

                std::function<int32_t(int, int, int, int)> build =
                    [&](int bx, int by, int bz, int side) -> int32_t {
                    int cls = classifyBox(ctx, ctx.blockSolid, false, bx, by, bz, side);
                    if (cls == 1)
                        return int32_t(kSolidHandle);
                    if (cls == 0)
                        return -1;
                    if (side == BRICK_N) {
                        uint32_t data[BRICK_WORDS];
                        fillBrick(ctx, data, bx, by, bz);
                        return int32_t(pool->emitBrick(data));
                    }
                    int half = side / 2;
                    uint32_t nodeH = pool->allocNode();
                    uint32_t base = pool->childBase[nodeIndexOf(nodeH)];
                    uint32_t validMask = 0, solidMask = 0;
                    for (int i = 0; i < 8; ++i) {
                        int ox = bx + (i & 1) * half;
                        int oy = by + ((i >> 1) & 1) * half;
                        int oz = bz + ((i >> 2) & 1) * half;
                        int32_t ch = build(ox, oy, oz, half);
                        pool->handles[base + i] = uint32_t(ch);
                        if (ch >= 0 || ch == int32_t(kSolidHandle))
                            validMask |= 1u << i;
                        if (ch == int32_t(kSolidHandle))
                            solidMask |= 1u << i;
                    }
                    if (validMask == 0)
                        return -1;
                    if (solidMask == 0xFF)
                        return int32_t(kSolidHandle);
                    pool->payload[nodeIndexOf(nodeH)] = validMask | (solidMask << 8);
                    return int32_t(nodeH);
                };
                pool->root = build(x0, y0, z0, CHUNK_N);
                outPools[ci] = std::move(pool);
            }
        });
    for (auto& th : threads)
        th.join();

    // --- deterministic merge across per-chunk pools (non-mutating) ---
    // Handles stay CHUNK-LOCAL: each chunk records its base offsets into the
    // merged arrays (GpuChunkInfo), so a single chunk's pool can later be
    // relocated/patched without touching any other chunk's handles.
    outGpu = GpuWorld{};
    outGpu.chunkGrid.assign(numChunks, -1);
    outGpu.chunkInfo.assign(numChunks, GpuChunkInfo {});
    size_t nodeOff = 0, hOff = 0, bOff = 0;
    for (size_t ci = 0; ci < numChunks; ++ci) {
        ChunkPool* pp = outPools[ci].get();
        if (!pp && reusedOut && (*reusedOut)[ci])
            pp = (*prevPools)[ci].get();
        if (!pp || pp->root < 0) {
            outGpu.chunkGrid[ci] = -1;
            continue;
        }
        outGpu.chunkGrid[ci] = int32_t(uint32_t(pp->root)); // chunk-local root
        outGpu.chunkInfo[ci].nodeBase = uint32_t(nodeOff);
        outGpu.chunkInfo[ci].childBase = uint32_t(hOff);
        outGpu.chunkInfo[ci].brickBase = uint32_t(bOff);
        outGpu.handles.insert(outGpu.handles.end(), pp->handles.begin(),
                              pp->handles.end());
        outGpu.childBase.insert(outGpu.childBase.end(), pp->childBase.begin(),
                                pp->childBase.end());
        outGpu.payload.insert(outGpu.payload.end(), pp->payload.begin(),
                              pp->payload.end());
        outGpu.bricks.insert(outGpu.bricks.end(), pp->bricks.begin(),
                             pp->bricks.end());
        nodeOff += pp->payload.size();
        hOff += pp->handles.size();
        bOff += pp->bricks.size() / BRICK_WORDS;
    }

    // chunks without any record: fully-below-ground becomes a solid terminal,
    // everything else stays an empty root
    for (size_t ci = 0; ci < numChunks; ++ci) {
        if (outGpu.chunkGrid[ci] != -1 || !ctx.chunkRecords[ci].empty())
            continue;
        int cz = int(ci / (GRID_N * GRID_N));
        int cy = int((ci / GRID_N) % GRID_N);
        int cx = int(ci % GRID_N);
        int cls = classifyBox(ctx, nullptr, false, cx * CHUNK_N, cy * CHUNK_N,
                              cz * CHUNK_N, CHUNK_N);
        outGpu.chunkGrid[ci] = cls == 1 ? int32_t(kSolidHandle) : -1;
        if (cls == 1) {
            // keep a pool for the promoted chunk too: incremental rebuilds and
            // the runtime ChunkStore adopt from pools, not from GpuWorld
            auto solid = std::make_unique<ChunkPool>();
            solid->root = int32_t(kSolidHandle);
            outPools[ci] = std::move(solid);
            if (reusedOut)
                (*reusedOut)[ci] = 0; // replaced, not borrowed
        }
    }

    outStats.records = m_records.size();
    outStats.nodes = outGpu.payload.size();
    outStats.bricks = outGpu.bricks.size() / BRICK_WORDS;
    outStats.activeChunks =
        size_t(std::count_if(outGpu.chunkGrid.begin(), outGpu.chunkGrid.end(),
                             [](int32_t v) { return v >= 0; }));
    outStats.memoryBytes = outGpu.memoryBytes();
    outStats.buildSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    if (getenv("VF_TRACE")) {
        auto vecHash = [](const std::vector<uint32_t>& v) {
            uint64_t h = 1469598103934665603ull;
            for (uint32_t x : v)
                h = (h ^ x) * 1099511628211ull;
            return h;
        };
        std::vector<uint32_t> gridWords(outGpu.chunkGrid.begin(), outGpu.chunkGrid.end());
        spdlog::info("layered_world hash: grid={:x} nodes={:x} handles={:x} bricks={:x}",
                     vecHash(gridWords), vecHash(outGpu.payload),
                     vecHash(outGpu.handles), vecHash(outGpu.bricks));
    }

    spdlog::info("layered_world: {} records -> {} nodes, {} bricks, {}/{} chunks"
                 " active, {:.1f} MB in {:.2f}s{}",
                 outStats.records, outStats.nodes, outStats.bricks, outStats.activeChunks,
                 GRID_N * GRID_N * GRID_N,
                 double(outStats.memoryBytes) / (1024.0 * 1024.0), outStats.buildSeconds,
                 full ? "" : " (incremental)");
    return true;
}

LayeredWorld::~LayeredWorld()
{
    if (m_rebuildThread.joinable())
        m_rebuildThread.join();
}

} // namespace vf::voxel
