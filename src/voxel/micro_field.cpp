// micro_field.cpp - dense fine-lattice field + signed distance for microvoxel
// objects. See micro_field.hpp for the design and the why.
#include "voxel/micro_field.hpp"
#include "voxel/common.hpp"
#include "voxel/world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace vf::voxel {

glm::ivec3 MicroField::cellOf(glm::vec3 p) const
{
    glm::vec3 f = glm::floor((p - origin) / voxel);
    return glm::ivec3(f);
}

bool MicroField::solidAtWorld(glm::vec3 p) const
{
    glm::ivec3 c = cellOf(p);
    if (!inside(c.x, c.y, c.z))
        return false;
    return solid[idx(c.x, c.y, c.z)] != 0;
}

float MicroField::sdfAtWorld(glm::vec3 p) const
{
    glm::ivec3 c = cellOf(p);
    if (!inside(c.x, c.y, c.z))
        return std::numeric_limits<float>::max();
    return sdf[idx(c.x, c.y, c.z)];
}

float MicroField::sampleSdf(glm::vec3 p) const
{
    // OUTSIDE THE GRID there is no field at all: the trilinear stencil below
    // would find no cell in range and return 0 - and a tracer that reads 0
    // steps 0. The pick march then crawls at the minimum step (a quarter of
    // the object's own voxel) and covers about a metre in its whole step
    // budget, so a ray from the camera NEVER reaches an object a few metres
    // away. Measured: 0 of 81 rays hit the real alpaca, while the AABB test
    // passed on every one of them - the box was found, the field was not.
    //
    // So outside the grid this returns the TRUE distance to the grid box,
    // exactly as the shader's microMapWorld does (the two must agree: the
    // CPU pick and the GPU render read the same field). The box CONTAINS the
    // object, so the distance to the box is a lower bound on the distance to
    // the object and 0.85 * it is a safe sphere-trace step. The floor keeps
    // the step positive on the box face itself.
    const glm::vec3 lo = origin;
    const glm::vec3 hi = origin + extent();
    if (p.x < lo.x || p.y < lo.y || p.z < lo.z ||
        p.x >= hi.x || p.y >= hi.y || p.z >= hi.z) {
        const glm::vec3 q = glm::max(lo - p, p - hi);
        const float d = glm::length(glm::max(q, glm::vec3(0.0f))) +
                        std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f);
        return std::max(d, 1e-4f);
    }
    // Trilinear over cell centres, clamped at the border so an outside query
    // degrades to the edge value rather than reading garbage. The SVO tracer
    // walks a SDF to sphere-step, so a smooth field matters more than speed.
    glm::vec3 g = (p - origin) / voxel - 0.5f;
    glm::ivec3 i = glm::ivec3(glm::floor(g));
    glm::vec3 f = g - glm::vec3(i);
    float acc = 0.0f;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                glm::ivec3 c = i + glm::ivec3(dx, dy, dz);
                if (!inside(c.x, c.y, c.z))
                    continue;
                float w = (dx ? f.x : 1.f - f.x) * (dy ? f.y : 1.f - f.y) *
                          (dz ? f.z : 1.f - f.z);
                acc += w * sdf[idx(c.x, c.y, c.z)];
            }
    return acc;
}

// ---------------------------------------------------------------------------
// Signed distance: a 6-neighbour BFS per side (from solid, from air), each
// giving an exact grid-space Chebyshev-ish distance, then combined into a
// signed field. A micro object is tiny (a vase is ~13 k cells) so the exact,
// obviously-correct BFS is cheaper and far less error-prone than the world's
// jump-flood EDT -- and correctness of the SDF is load-bearing here: the tracer
// sphere-steps on it, so an under-estimate makes the tracer tunnel and an
// over-estimate makes it stall. BFS is never wrong either way.
// ---------------------------------------------------------------------------
namespace {

struct BfsDist {
    std::vector<float> dist;
    // `limit` caps the expansion: cells past it keep INF and the caller's
    // clamp produces exactly the same field (the SDF byte cannot represent
    // more than kMicroSdfMaxSteps anyway), while mostly-air grids stop
    // walking the moment the band is covered.
    void run(const std::vector<uint8_t>& occ, glm::ivec3 dim, bool seedOnOccupied,
             float limit)
    {
        const size_t n = occ.size();
        const float INF = std::numeric_limits<float>::infinity();
        dist.assign(n, INF);
        std::vector<uint32_t> queue;
        queue.reserve(n);
        for (int z = 0; z < dim.z; ++z)
            for (int y = 0; y < dim.y; ++y)
                for (int x = 0; x < dim.x; ++x) {
                    const size_t i = (size_t(z) * size_t(dim.y) + size_t(y)) *
                                         size_t(dim.x) + size_t(x);
                    if ((occ[i] != 0) == seedOnOccupied) {
                        dist[i] = 0.0f;
                        queue.push_back(uint32_t(i));
                    }
                }
        // The queue GROWS during the walk, so the bound must be re-read each
        // iteration. Capturing the seed count up front (the tempting `const
        // size_t lim = queue.size()`) silently truncates the BFS to one level:
        // only the seeds are ever expanded, every deeper cell stays INF. That
        // reads as "deep inside the object the distance clamps to the ceiling",
        // which is exactly how it showed up here.
        //
        // 26 NEIGHBOURS, not 6. A 6-neighbour walk measures the L1 (Manhattan)
        // distance, which is LARGER than the Euclidean one - up to sqrt(3) in a
        // diagonal direction. A sphere tracer steps by 0.85 * d, so an
        // over-estimating field lets the ray jump clean through a thin
        // diagonal wall. The 26-neighbour walk measures the Chebyshev
        // distance, which is never larger than the Euclidean one, so the
        // tracer's step is always conservative.
        for (size_t head = 0; head < queue.size(); ++head) {
            const uint32_t cur = queue[head];
            const int cx = int(cur % uint32_t(dim.x));
            const int cy = int((cur / uint32_t(dim.x)) % uint32_t(dim.y));
            const int cz = int(cur / (uint32_t(dim.x) * uint32_t(dim.y)));
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (!dx && !dy && !dz)
                            continue;
                        const int nx = cx + dx, ny = cy + dy, nz = cz + dz;
                        if (nx < 0 || ny < 0 || nz < 0 || nx >= dim.x ||
                            ny >= dim.y || nz >= dim.z)
                            continue;
                        const size_t ni = (size_t(nz) * size_t(dim.y) +
                                           size_t(ny)) *
                                              size_t(dim.x) + size_t(nx);
                        if (dist[ni] == INF && dist[cur] < limit) {
                            dist[ni] = dist[cur] + 1.0f;
                            queue.push_back(uint32_t(ni));
                        }
                    }
        }
    }
};

} // namespace

void buildMicroSdf(MicroField& out)
{
    const size_t n = out.size3();
    if (n == 0) {
        out.sdf.clear();
        out.solidMin = glm::ivec3(0);
        out.solidMax = glm::ivec3(-1);
        return;
    }

    // The SOLID cell range, inclusive. Every caller that asks "where is the
    // body" (footprint, ground clamp, union grid) reads these, and a
    // MESH-built field has no record list to derive them from - so the band
    // builder owns them for both paths, and the two can never disagree.
    out.solidMin = glm::ivec3(out.dim);
    out.solidMax = glm::ivec3(-1);
    for (int z = 0; z < out.dim.z; ++z)
        for (int y = 0; y < out.dim.y; ++y)
            for (int x = 0; x < out.dim.x; ++x)
                if (out.solid[out.idx(x, y, z)]) {
                    out.solidMin = glm::min(out.solidMin, glm::ivec3(x, y, z));
                    out.solidMax = glm::max(out.solidMax, glm::ivec3(x, y, z));
                }

    // Signed distance: BFS from the solid set (distance to surface from air)
    // and from the air set (depth from a solid cell), combined by the cell's
    // own occupancy. Padded by a one-cell air ring so surface distances are
    // measured to the object, not to the grid border.
    {
        const glm::ivec3 pd = out.dim + glm::ivec3(2);
        std::vector<uint8_t> pad(size_t(pd.x) * size_t(pd.y) * size_t(pd.z), 0);
        auto pidx = [&](int x, int y, int z) {
            return (size_t(z) * size_t(pd.y) + size_t(y)) * size_t(pd.x) +
                   size_t(x);
        };
        for (int z = 0; z < out.dim.z; ++z)
            for (int y = 0; y < out.dim.y; ++y)
                for (int x = 0; x < out.dim.x; ++x)
                    pad[pidx(x + 1, y + 1, z + 1)] = out.solid[out.idx(x, y, z)];

        BfsDist fromSolid, fromAir;
        fromSolid.run(pad, pd, true, float(kMicroSdfMaxSteps));  // 0 on solid
        fromAir.run(pad, pd, false, float(kMicroSdfMaxSteps));   // 0 on air

        out.sdf.assign(n, 0.0f);
        for (int z = 0; z < out.dim.z; ++z)
            for (int y = 0; y < out.dim.y; ++y)
                for (int x = 0; x < out.dim.x; ++x) {
                    const size_t i = out.idx(x, y, z);
                    // Signed distance: air cells hold the distance to the surface
                // (positive), solid cells the depth below it (negative). The
                // -0.5 offsets the half-cell so the zero crossing lands on the
                // object's real boundary rather than one cell inside, which is
                // what keeps the brick's trilinear field continuous across the
                // surface. Getting the sign wrong here is invisible in a
                // screenshot but makes every tracer step straight through the
                // object, so it is asserted in tests/test_micro_surfel.cpp.
                //
                // The depth is capped at kMicroSdfMaxSteps BFS STEPS (not
                // metres): (steps - 0.5) * quantum has to fit the int8 byte.
                if (out.solid[i])
                    out.sdf[i] = -(std::min(fromAir.dist[pidx(x + 1, y + 1, z + 1)],
                                            float(kMicroSdfMaxSteps)) - 0.5f) *
                                 out.voxel;
                else
                    out.sdf[i] = (std::min(fromSolid.dist[pidx(x + 1, y + 1, z + 1)],
                                           float(kMicroSdfMaxSteps)) - 0.5f) *
                                 out.voxel;
                }
    }
}

bool buildMicroField(const std::vector<VoxelRecord>& records,
                     const WorldFileMeta& meta, MicroField& out,
                     std::string* err)
{
    auto fail = [&](const char* msg) {
        if (err)
            *err = msg;
        return false;
    };
    if (records.empty())
        return fail("micro layer has no records");
    if (!(meta.voxelSize > 0.0f) || !std::isfinite(meta.voxelSize))
        return fail("micro layer meta.voxelSize must be a positive finite size");

    // Derive the grid extent from the record extents. Records are in the
    // layer's own coordinates, so the grid is tight around them and cell (0,0,0)
    // is the layer's min corner: the micro world is positioned entirely by its
    // explicit world `origin`, never by the world lattice.
    glm::ivec3 lo(INT32_MAX), hi(INT32_MIN);
    for (const VoxelRecord& r : records) {
        lo.x = std::min(lo.x, int(r.x));
        lo.y = std::min(lo.y, int(r.y));
        lo.z = std::min(lo.z, int(r.z));
        hi.x = std::max(hi.x, int(r.x));
        hi.y = std::max(hi.y, int(r.y));
        hi.z = std::max(hi.z, int(r.z));
    }
    out.voxel = meta.voxelSize;
    const glm::ivec3 objDim = hi - lo + 1;
    if (objDim.x <= 0 || objDim.y <= 0 || objDim.z <= 0)
        return fail("micro layer has an empty grid extent");
    if (size_t(objDim.x + 2 * kMicroMarginCells) *
            size_t(objDim.y + 2 * kMicroMarginCells) *
            size_t(objDim.z + 2 * kMicroMarginCells) > kMicroMaxCells)
        return fail("micro layer grid exceeds the cell budget");

    // The grid is the object's cells plus an AIR MARGIN of kMicroMarginCells
    // on every side. The margin is not cosmetic:
    //
    //  - The world AABB IS this grid, and outside it the shader has no field
    //    to sample - it falls back to the distance to the box, which is 0 on
    //    the box face. Without a margin the object's own surface sits ON the
    //    box face, so a ray approaching the object converges onto the box and
    //    the trace reports a hit on the box, not on the object (the object
    //    renders as its own bounding box).
    //  - The shader's field stencil reaches one cell past the sample point.
    //    At the grid's edge that is a FILLER cell, and a filler carrying the
    //    maximum distance would make the interpolated field explode there -
    //    a huge step, straight through the object.
    //
    // So the margin gives the field real air to interpolate in, and the
    // object's world position is preserved by moving the grid's origin back
    // by the margin (the object's cells move FORWARD inside the grid).
    const int M = kMicroMarginCells;
    out.dim = objDim + glm::ivec3(2 * M);
    out.origin = glm::vec3(-float(M) * out.voxel);
    // The records occupy `objDim` cells starting M cells inside the grid. The
    // range is inclusive, which is exactly what the footprint/ground code
    // needs: the lowest solid cell and the two horizontal extents.
    out.solidMin = lo + glm::ivec3(M);
    out.solidMax = hi + glm::ivec3(M);
    const size_t n = out.size3();
    out.solid.assign(n, 0);
    out.mat.assign(n, 0);
    out.r.assign(n, 0);
    out.g.assign(n, 0);
    out.b.assign(n, 0);
    out.refl.assign(n, 0);
    out.rough.assign(n, 0);
    out.tex.assign(n, 0);
    for (const VoxelRecord& rec : records) {
        const int x = int(rec.x) - lo.x + M, y = int(rec.y) - lo.y + M,
                  z = int(rec.z) - lo.z + M;
        const size_t i = out.idx(x, y, z);
        out.solid[i] = 1;
        out.mat[i] = std::min(rec.materialId, uint8_t(kPaletteN - 1));
        out.r[i] = rec.r;
        out.g[i] = rec.g;
        out.b[i] = rec.b;
        out.refl[i] = rec.reflectivity;
        out.rough[i] = rec.roughness;
        out.tex[i] = rec.reserved;
    }

    buildMicroSdf(out);
    return true;
}

MicroPick pickMicroField(const MicroField& field, glm::vec3 worldOffset,
                         glm::vec3 ro, glm::vec3 rd, float tMax, int maxSteps)
{
    MicroPick out;
    if (field.size3() == 0 || !(field.voxel > 0.0f))
        return out;
    // Into the object's own frame: the layer's world offset only. The field's
    // own origin is applied INSIDE sampleSdf, so subtracting it here too would
    // offset the sample twice - the ray then misses the object by the margin.
    const glm::vec3 lo = ro - worldOffset;
    const float minStep = 0.25f * field.voxel;
    float t = 0.0f;
    float prevT = 0.0f;
    for (int i = 0; i < maxSteps; ++i) {
        if (t > tMax)
            break;
        const glm::vec3 p = lo + rd * t;
        const float d = field.sampleSdf(p);
        if (d < 0.0f) {
            // Inside the object. The hit point is on the surface, so bisect
            // between the PREVIOUS sample (which was outside) and this one.
            // The bracket must be the previous sample, not a fixed step back:
            // the march can step 0.85*d, which is much further than the
            // minimum step, and a bracket that does not contain the crossing
            // makes the bisection converge to the bracket's edge - the hit
            // lands cells inside the object.
            float lo_t = prevT, hi_t = t;
            for (int b = 0; b < 12; ++b) {
                const float mid = 0.5f * (lo_t + hi_t);
                if (field.sampleSdf(lo + rd * mid) > 0.0f)
                    lo_t = mid;
                else
                    hi_t = mid;
            }
            const glm::vec3 hit = lo + rd * lo_t;
            out.hit = true;
            out.dist = t;
            // The local point is already in the field's frame (sampleSdf
            // applies the field's own origin), so the world position is the
            // local point plus the layer's offset - the field's origin must
            // NOT be added again.
            out.pos = hit + worldOffset;
            out.cell = field.cellOf(hit);
            // The normal: the field's gradient at the hit (pointing OUT, so
            // negate the inward gradient).
            const float e = field.voxel;
            glm::vec3 g(field.sampleSdf(hit + glm::vec3(e, 0, 0)) -
                            field.sampleSdf(hit - glm::vec3(e, 0, 0)),
                        field.sampleSdf(hit + glm::vec3(0, e, 0)) -
                            field.sampleSdf(hit - glm::vec3(0, e, 0)),
                        field.sampleSdf(hit + glm::vec3(0, 0, e)) -
                            field.sampleSdf(hit - glm::vec3(0, 0, e)));
            const float gl = glm::length(g);
            out.normal = gl > 1e-9f ? -g / gl : glm::vec3(0.f, 1.f, 0.f);
            return out;
        }
        prevT = t;
        t += std::max(d * 0.85f, minStep);
    }
    return out;
}

bool rotateMicroRecords(const std::vector<VoxelRecord>& src,
                         const WorldFileMeta& meta, float yawDeg, float pitchDeg,
                         float rollDeg, std::vector<VoxelRecord>& out,
                         glm::ivec3& outMinShift)
{
    out.clear();
    outMinShift = glm::ivec3(0);
    if (src.empty() || !(meta.voxelSize > 0.0f))
        return false;
    if (yawDeg == 0.0f && pitchDeg == 0.0f && rollDeg == 0.0f)
        return false;

    const float vox = meta.voxelSize;
    // The record's own position in the FINE lattice, as a cell coordinate
    // (not the meta's centred world space: the difference cancels in the
    // pivot-relative maths, and staying in cell units keeps the quantisation
    // exact).
    const auto cellOf = [&](const VoxelRecord& v) {
        return glm::vec3(float(v.x), float(v.y), float(v.z));
    };
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const VoxelRecord& v : src) {
        const glm::vec3 c = cellOf(v);
        lo = glm::min(lo, c);
        hi = glm::max(hi, c);
    }
    // The BOTTOM-CENTRE pivot, the same convention the world uses: the centre
    // in x/z, the base in y.
    const glm::vec3 pivot(0.5f * (lo.x + hi.x), lo.y, 0.5f * (lo.z + hi.z));

    const glm::mat3 R = worldfile::placementRotation(yawDeg, pitchDeg, rollDeg);
    const glm::mat3 Rinv = glm::transpose(R);

    // The source as a lookup, so a destination cell can find its pre-image.
    std::unordered_map<uint32_t, const VoxelRecord*> cell;
    cell.reserve(src.size() * 2);
    const auto keyOf = [](int x, int y, int z) {
        return (uint32_t(x) << 20) | (uint32_t(y) << 10) | uint32_t(z);
    };
    for (const VoxelRecord& v : src)
        cell.emplace(keyOf(int(v.x), int(v.y), int(v.z)), &v);

    // The rotated footprint. Every source cell is swept about the pivot, so
    // the union of the swept corners bounds it exactly.
    glm::vec3 dmn(1e30f), dmx(-1e30f);
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 corner((i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y,
                               (i & 4) ? hi.z : lo.z);
        const glm::vec3 r = pivot + R * (corner - pivot);
        dmn = glm::min(dmn, r);
        dmx = glm::max(dmx, r);
    }
    const glm::ivec3 c0 = glm::ivec3(glm::floor(dmn)) - glm::ivec3(1);
    const glm::ivec3 c1 = glm::ivec3(glm::ceil(dmx)) + glm::ivec3(1);

    // The destination cell's CENTRE, in cell units, mapped back through R^-1.
    const auto preImage = [&](const glm::ivec3& d) {
        const glm::vec3 p(float(d.x) + 0.5f, float(d.y) + 0.5f, float(d.z) + 0.5f);
        return pivot + Rinv * (p - pivot);
    };
    out.reserve(src.size() * 2);
    // The destination cells are in the SOURCE's frame, and a rotation can put
    // them at NEGATIVE indices - a 90 degree yaw of an object that is much
    // longer in z than in x sweeps the footprint past zero (measured: x down
    // to -35). A record's coordinates are uint16, so writing a negative cell
    // wraps it to 65535 and the object turns into a 65 k cell mess. The
    // records are therefore emitted REBASED by c0 (so they are never
    // negative), and the shift the caller needs to keep the pivot fixed is
    // reported separately.
    glm::ivec3 gotLo(INT32_MAX);
    for (int y = c0.y; y <= c1.y; ++y)
        for (int z = c0.z; z <= c1.z; ++z)
            for (int x = c0.x; x <= c1.x; ++x) {
                const glm::vec3 pre = preImage(glm::ivec3(x, y, z));
                const glm::ivec3 sc(glm::floor(pre));
                const auto it = cell.find(keyOf(sc.x, sc.y, sc.z));
                if (it == cell.end())
                    continue;
                VoxelRecord t = *it->second;
                t.x = uint16_t(x - c0.x);
                t.y = uint16_t(y - c0.y);
                t.z = uint16_t(z - c0.z);
                gotLo = glm::min(gotLo, glm::ivec3(x, y, z));
                out.push_back(t);
            }
    if (out.empty())
        return false;
    // How far the shape's min corner moved, in the SOURCE's frame, so the
    // caller can keep the pivot fixed in world space.
    outMinShift = gotLo - glm::ivec3(glm::floor(lo));
    return true;
}

int microGridN(glm::vec3 extent, float voxel)
{
    // One chunk spans BRICK_N (8) bricks; a brick spans BRICK_N (8) voxels, so
    // a chunk holds 8*8 = 64 voxels on a side. Round the object extent UP to a
    // whole number of chunks so the grid always contains it.
    const float chunkM = 16.0f * voxel;
    const float maxE = std::max({ extent.x, extent.y, extent.z });
    if (!(maxE > 0.0f) || !(chunkM > 0.0f))
        return 1;
    return std::max(1, int(std::ceil(maxE / chunkM)));
}

void fillMicroBrick(const MicroField& f, uint32_t* data, int bx0, int by0, int bz0)
{
    for (int bz = 0; bz < BRICK_N; ++bz)
        for (int by = 0; by < BRICK_N; ++by)
            for (int bx = 0; bx < BRICK_N; ++bx) {
                const int cx = bx0 + bx, cy = by0 + by, cz = bz0 + bz;
                uint32_t w[2] = { 0u, 0u };
                if (f.inside(cx, cy, cz)) {
                    const size_t i = f.idx(cx, cy, cz);
                    const uint8_t mat = f.mat[i];
                    const float d = f.sdf[i];
                    // The sdf byte is a signed count of EIGHTHS of a voxel
                    // (kMicroSdfQuantum), not whole voxels - see the header for
                    // why the world's whole-voxel convention cannot be reused
                    // here. The BFS distances are whole steps, so
                    // (steps - 0.5) * 8 is an exact integer and the round
                    // never loses anything.
                    int sraw = int(std::lround(d * float(kMicroSdfQuantum) /
                                                f.voxel));
                    sraw = std::clamp(sraw, -kMicroSdfMaxEighths,
                                      kMicroSdfMaxEighths);
                    // bit 7 of the material byte = object surface (drives the
                    // SVO gradient normal and brick material).
                    w[0] = uint32_t(f.r[i]) | (uint32_t(f.g[i]) << 8) |
                           (uint32_t(f.b[i]) << 16) |
                           (uint32_t(uint8_t(sraw)) << 24);
                    // low byte: the cell's surface pattern (241..253), else 255
                    const uint32_t pattern = f.tex[i] > 240 && f.tex[i] < 254 ? f.tex[i] : 255u;
                    w[1] = pattern | (uint32_t(f.refl[i]) << 8) |
                           (uint32_t(f.rough[i]) << 16) |
                           (uint32_t(mat | 0x80u) << 24);
                } else {
                    // Outside the authored grid: air, at a distance that is a
                    // CONSERVATIVE lower bound on the true distance to the
                    // object. The grid's edge cells are (margin - 0.5) voxels
                    // from the surface, so anything beyond the grid is at
                    // least that far away. The maximum distance would be an
                    // OVER-estimate, and the shader's field stencil would
                    // interpolate it next to a real edge cell, exploding the
                    // field there into a huge (and tunnelling) step.
                    const int fillerEighths =
                        int(std::lround((float(kMicroMarginCells) - 0.5f) *
                                        float(kMicroSdfQuantum)));
                    w[0] = 0u | (uint32_t(uint8_t(fillerEighths)) << 24);
                    w[1] = 255u;
                }
                const size_t bi = (size_t(bz) * BRICK_N + size_t(by)) * BRICK_N +
                                   size_t(bx);
                data[bi * 2] = w[0];
                data[bi * 2 + 1] = w[1];
            }
}

} // namespace vf::voxel