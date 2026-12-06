#pragma once
// VoxelField: records-derived geometry oracle - the single runtime source of
// truth for world geometry.
//
// Everything is derived from .vxw voxel records (no analytic scene(), no
// heightmap PNG):
//   - terrain: per-column top record (lattice y) + its material, collected
//     from the landscape layer,
//   - objects: connected components of object records flood-filled to solid
//     volumes. Each component gets an exact-ish signed distance transform on
//     its bounding grid (two 26-neighbour Dijkstra passes + an exterior air
//     flood for the sign), quantised to int8 voxels and stored in a sparse
//     hash keyed by lattice cell.
//
// Consumers: chunked-SVO brick baking (LayeredWorld::synthesize), the GPU
// terrain-height texture, picking, probes and tests.
#include "voxel/common.hpp"
#include "voxel/worldfile.hpp"
#include <cstdint>
#include <functional>
#include <vector>

namespace vf::voxel {

class VoxelField {
public:
    // colTop/colMat: per-column landscape tops (lattice y, -1 = none) and the
    // top record's material. objCells/objMats/objTexs: packed keys + material
    // (and per-cell texture override, i.e. the record's reserved byte) of every
    // non-landscape record cell (priority-merged union). carveCells/carveMats:
    // packed keys + material of subtractive "carve" cells (role "carve"); the
    // field lowers the terrain heightfield where carved and subtracts the carve
    // volume from BOTH terrain and objects so the hole reads as air.
    void build(const std::vector<VoxelRecord>& records,
               const std::vector<int16_t>& colTop, const std::vector<uint8_t>& colMat,
               const std::vector<uint32_t>& objCells, const std::vector<uint8_t>& objMats,
               const std::vector<uint8_t>& objTexs = {},
               const std::vector<uint32_t>& carveCells = {},
               const std::vector<uint8_t>& carveMats = {},
               const std::vector<uint32_t>& raiseCells = {},
               const std::vector<uint8_t>& raiseMats = {},
               const std::vector<uint8_t>& objLayers = {});

    bool valid() const { return m_built; }

    struct Sample {
        float d = 1e9f;
        uint8_t mat = 0;
        bool obj = false; // true when the object field is the closest surface
        uint8_t tex = 0;  // per-cell texture override (atlas layer; 0 = none)
        uint8_t layer = 0; // owning .vxw layer (1..254; 0 = terrain/unowned)
    };

    // Cached component distance-transform output (content-keyed reuse across
    // builds). Public so the free helper in voxel_field.cpp can fill it.
    struct CompOut {
        std::vector<uint32_t> keys; // packed lattice cells
        std::vector<uint32_t> vals; // uint8(sdfRaw) | mat << 8
    };

    // Signed distance (meters, negative inside solids) + material at a lattice
    // cell centre / world point. Terrain-less columns report +1e9.
    Sample sample(int cx, int cy, int cz) const;
    Sample sampleWorld(glm::vec3 p) const;

    // Terrain queries (records-derived replacement for the analytic heightmap).
    bool terrainColumn(int x, int z) const {
        return x >= 0 && z >= 0 && x < m_latN && z < m_latN &&
               m_colTop[size_t(z) * m_latN + size_t(x)] >= 0;
    }
    float terrainTopY(int x, int z) const { // world Y of the top surface plane
        return -0.5f * WORLD + (float(m_colTop[size_t(z) * m_latN + size_t(x)]) + 1.0f) * VOXEL;
    }
    uint8_t terrainMat(int x, int z) const { return m_colMat[size_t(z) * m_latN + size_t(x)]; }
    int latN() const { return m_latN; }
    const std::vector<int16_t>& colTops() const { return m_colTop; }

    // Smoothed terrain height in world space (+ bilinear), -1e9 where the
    // landscape layer has no records.
    float terrainHeightAtWorld(float wx, float wz) const {
        int cx = int(std::floor((wx + 0.5f * WORLD) / VOXEL));
        int cz = int(std::floor((wz + 0.5f * WORLD) / VOXEL));
        return anyTerrainNear(cx, cz) ? smoothTerrainY(wx, wz) : -1e9f;
    }

    // Terrain-height texture for the GPU (latN x latN, RG32F):
    // R = world Y of the column's top surface, G = material / 255.
    const std::vector<glm::vec2>& heightTexture() const { return m_heightTex; }

    // Byte grid (kGBlocks^3): 1 where the block holds any object-field cell.
    // OR-ed into LayeredWorld's presence grid for octree subdivision.
    const std::vector<uint8_t>& objectBlockMask() const { return m_objBlock; }
    static constexpr int blockSize() { return 4; } // must match LayeredWorld kBlockSize
    static constexpr int blocksPerChunkAxis() { return 64 / 4; }
    static constexpr int globalBlocks() { return 16 * blocksPerChunkAxis(); }

    // Coarse object-only signed distance volume for GPU shadows:
    // kObjVolN^3 texels over the whole world, int8 snorm metres
    // (see kObjVolScale). Empty space stores +127 (= far away).
    static constexpr int kObjVolN = 256;
    static constexpr float kObjVolMax = 1.26f; // metres encoded at +-127
    const std::vector<int8_t>& objectVolume() const { return m_objVol; }

    size_t objectCellsStored() const { return m_stored; }

    // ---- emissive materials -> point lights -------------------------------
    // One light per spatial cluster of emitter cells. matEmission[mat] is the
    // emission colour for a material (black = does not emit); its magnitude
    // becomes the light's intensity, its hue the light's colour.
    //   * cells are bucketed on a 1 m grid;
    //   * buckets are sorted count-desc, then key asc (so the same content
    //     always yields the same lights, across reloads and backends);
    //   * greedily thinned to a 1.5 m separation (a 20-cell ember bed is one
    //     hearth, not twenty lights);
    //   * each centroid is LIFTED to the nearest air cell: a light buried in
    //     its own emitter is occluded by every shadow march from any
    //     receiver, so it would contribute exactly nothing.
    struct EmissiveCluster {
        glm::vec3 pos;    // world position, in air
        glm::vec3 color;  // linear colour, max component normalised to 1
        float intensity;  // max component of the cluster's average emission
        float radius;     // falloff radius, metres (cluster extent + margin)
    };
    void collectEmissive(const std::vector<glm::vec3>& matEmission,
                         std::vector<EmissiveCluster>& out) const;

private:
    int m_latN = int(WORLD / VOXEL);
    bool m_built = false;

    std::vector<int16_t> m_colTop;
    std::vector<int16_t> m_colTopBase; // column tops before carve/raise: the turf depth reference
    std::vector<uint8_t> m_colMat;
    std::vector<glm::vec2> m_heightTex;

    // sparse object field: key = packed lattice cell (+1), value =
    // uint8(sdfRaw) | mat << 8 | texture << 16 | layerId << 24
    std::vector<uint32_t> m_okey;
    std::vector<uint32_t> m_oval;
    size_t m_omask = 0;
    size_t m_stored = 0;

    std::vector<uint8_t> m_objBlock;
    std::vector<int8_t> m_objVol;

    // subtractive carve field: same sparse layout as the object field, but its
    // signed distance is negated in sample() so the carved volume reads as air
    // (cutting holes through terrain and objects alike).
    std::vector<uint32_t> m_carveKey, m_carveVal;
    size_t m_carveMask = 0;
    size_t m_carveStored = 0;
    void carveInsert(uint32_t k, uint32_t v);
    inline bool carveFind(uint32_t k, uint32_t& v) const;

    inline size_t oslot(uint32_t k) const { return (size_t(k) * 2654435761u) & m_omask; }
    inline bool ofind(uint32_t k, uint32_t& v) const {
        if (m_omask == 0)
            return false;
        size_t i = oslot(k);
        while (m_okey[i]) {
            if (m_okey[i] - 1u == k) {
                v = m_oval[i];
                return true;
            }
            i = (i + 1) & m_omask;
        }
        return false;
    }
    void oinsert(uint32_t k, uint32_t v);

    // Bilinearly interpolated terrain height at a lattice cell centre - mirrors
    // the GPU heightAt() over m_heightTex, so baked bricks and the shader see
    // the SAME smooth terrain (no stair-step divergence).
    float smoothTerrainY(float wx, float wz) const;
    bool anyTerrainNear(int cx, int cz) const;

    // component result cache (content-keyed): distance transforms of unchanged
    // components are reused verbatim across builds, so small edits only pay
    // for the components whose cells actually changed
    std::vector<CompOut> m_prevOuts;
    std::vector<uint64_t> m_prevHashes;
    bool m_hasPrev = false;
};

// Greedy cluster separation shared by the emission tail and the live
// trigger's survivor merge (a region-fresh cluster too close to a surviving
// baked one is dropped, never duplicated). Flip both call sites together.
inline constexpr float kEmissiveThinDist = 1.5f;
// One emissive surface cell feeding the shared cluster tail below.
struct EmissiveCell {
    glm::vec3 pos;      // world position, metres
    glm::vec3 emission; // emission colour (magnitude = intensity)
};
// Shared cluster tail for both emission enumerators (field + store): 1 m
// buckets, deterministic count-desc/key-asc order, greedy 1.5 m thinning,
// lift-to-air via isAir, cluster build. `budget` caps the output (<= 0 =
// empty); callers keeping the old truncate-loudly contract pass INT_MAX.
// Identical input cells always yield identical clusters.
// Fill a LightUBO authored-first from an explicit manifest list, then from
// derived clusters, truncating both at `budget` (warn loudly when anything
// is dropped only if `warn`). Returns the slot count. Both the bake upload
// and the live trigger route through here so slot order, gain and the
// truncation rule cannot drift apart.
int fillLightUBO(const std::vector<worldfile::LightSource>& authored,
                 const std::vector<VoxelField::EmissiveCluster>& derived,
                 int budget, worldfile::LightUBO& ubo, bool warn);
void clusterEmissiveCells(const std::vector<EmissiveCell>& cells, int budget,
                          const std::function<bool(const glm::vec3&)>& isAir,
                          std::vector<VoxelField::EmissiveCluster>& out);

} // namespace vf::voxel
