#include "voxel/voxel_field.hpp"
#include <unordered_set>
#include <map>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <queue>
#include <spdlog/spdlog.h>
#include <thread>
#include <unordered_map>

namespace vf::voxel {

namespace {

constexpr int kBlock = 4; // presence-block granularity (cells)
constexpr int kMargin = 2;       // cells of context around the shell
constexpr float kStore = 6.f;    // store air band up to 6 voxels from solids
constexpr int kPad = int(kStore) + kMargin;

inline uint32_t cellKey(uint32_t x, uint32_t y, uint32_t z)
{
    return (x << 20) | (y << 10) | z;
}

struct Nb {
    int dx, dy, dz;
    float len;
};
inline const std::vector<Nb>& neighbours()
{
    static const std::vector<Nb> nb = [] {
        std::vector<Nb> v;
        v.reserve(26);
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (!dx && !dy && !dz)
                        continue;
                    v.push_back({dx, dy, dz, std::sqrt(float(dx * dx + dy * dy + dz * dz))});
                }
        return v;
    }();
    return nb;
}

// One connected component of solid record cells (26-neighbourhood).
struct Comp {
    int lo[3], hi[3];
    std::vector<uint32_t> cellIdx; // indices into the source cells array
};

// scratch buffers for the two-pass Dijkstra signed distance transform
struct Scratch {
    std::vector<float> distOcc, distAir;
    std::vector<uint8_t> occupied, exterior, argmat;
    std::vector<uint8_t> argtex, arglayer;
    std::vector<uint32_t> bfs;
    using QE = std::pair<float, uint32_t>; // dist, cell index
    std::priority_queue<QE, std::vector<QE>, std::greater<QE>> pq;
};

// Group packed cell keys into connected components.
static void groupComponents(const std::vector<uint32_t>& cells, int N, std::vector<Comp>& comps)
{
    size_t cap = 1024;
    while (cap < cells.size() * 2)
        cap <<= 1;
    std::vector<uint32_t> okey(cap, 0), oval(cap, 0);
    const size_t omask = cap - 1;
    auto oplace = [&](uint32_t k, uint32_t v) {
        size_t i = (size_t(k) * 2654435761u) & omask;
        while (okey[i]) {
            if (okey[i] - 1u == k)
                return;
            i = (i + 1) & omask;
        }
        okey[i] = k + 1;
        oval[i] = v;
    };
    auto ofind = [&](uint32_t k) -> int {
        size_t i = (size_t(k) * 2654435761u) & omask;
        while (okey[i]) {
            if (okey[i] - 1u == k)
                return int(oval[i]);
            i = (i + 1) & omask;
        }
        return -1;
    };
    for (size_t i = 0; i < cells.size(); ++i)
        oplace(cells[i], uint32_t(i));

    auto xyz = [](uint32_t k, int& x, int& y, int& z) {
        x = int(k >> 20);
        y = int((k >> 10) & 0x3FFu);
        z = int(k & 0x3FFu);
    };
    std::vector<uint32_t> comp(cells.size(), 0xFFFFFFFFu);
    std::vector<uint32_t> queue;
    for (size_t s = 0; s < cells.size(); ++s) {
        if (comp[s] != 0xFFFFFFFFu)
            continue;
        uint32_t id = uint32_t(comps.size());
        comps.emplace_back();
        Comp& c = comps.back();
        int x, y, z;
        xyz(cells[s], x, y, z);
        c.lo[0] = c.hi[0] = x;
        c.lo[1] = c.hi[1] = y;
        c.lo[2] = c.hi[2] = z;
        comp[s] = id;
        queue.clear();
        queue.push_back(uint32_t(s));
        for (size_t qi = 0; qi < queue.size(); ++qi) {
            int cx, cy, cz;
            xyz(cells[queue[qi]], cx, cy, cz);
            if (cx < c.lo[0]) c.lo[0] = cx;
            if (cy < c.lo[1]) c.lo[1] = cy;
            if (cz < c.lo[2]) c.lo[2] = cz;
            if (cx > c.hi[0]) c.hi[0] = cx;
            if (cy > c.hi[1]) c.hi[1] = cy;
            if (cz > c.hi[2]) c.hi[2] = cz;
            c.cellIdx.push_back(queue[qi]);
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (!dx && !dy && !dz)
                            continue;
                        int nx = cx + dx, ny = cy + dy, nz = cz + dz;
                        if (nx < 0 || ny < 0 || nz < 0 || nx >= N || ny >= N || nz >= N)
                            continue;
                        int ni = ofind(cellKey(uint32_t(nx), uint32_t(ny), uint32_t(nz)));
                        if (ni < 0 || comp[size_t(ni)] != 0xFFFFFFFFu)
                            continue;
                        comp[size_t(ni)] = id;
                        queue.push_back(uint32_t(ni));
                    }
        }
    }
}

// Two-pass Dijkstra signed distance transform for a single component.
// `cells`/`mats` are the source arrays; result (packed keys + int8 sdf|mat) is
// written into `out`. Returns false if the component's grid is too large.
static bool processComponent(const std::vector<uint32_t>& cells, const std::vector<uint8_t>& mats,
                             const Comp& c, int N, Scratch& s, VoxelField::CompOut& out)
{
    const int nx = c.hi[0] - c.lo[0] + 1 + 2 * kPad;
    const int ny = c.hi[1] - c.lo[1] + 1 + 2 * kPad;
    const int nz = c.hi[2] - c.lo[2] + 1 + 2 * kPad;
    const long long vol = (long long)nx * ny * nz;
    if (vol > 32'000'000)
        return false;
    const int gx0 = c.lo[0] - kPad, gy0 = c.lo[1] - kPad, gz0 = c.lo[2] - kPad;
    const size_t ncells = size_t(vol);

    s.occupied.assign(ncells, 0);
    s.argmat.assign(ncells, 0);
    s.argtex.assign(ncells, 0); // carve cells carry no texture override
    for (uint32_t ci : c.cellIdx) {
        uint32_t k = cells[ci];
        int x = int(k >> 20), y = int((k >> 10) & 0x3FFu), z = int(k & 0x3FFu);
        size_t i = (size_t(z - gz0) * ny + size_t(y - gy0)) * nx + size_t(x - gx0);
        s.occupied[i] = 1;
        s.argmat[i] = mats[ci];
    }

    auto idx = [&](int lx, int ly, int lz) {
        return (size_t(lz) * ny + size_t(ly)) * nx + size_t(lx);
    };

    // pass 1: distance to nearest occupied cell (+ its material)
    s.distOcc.assign(ncells, 1e30f);
    s.pq = {};
    for (size_t i = 0; i < ncells; ++i)
        if (s.occupied[i]) {
            s.distOcc[i] = 0.f;
            s.pq.push({0.f, uint32_t(i)});
        }
    while (!s.pq.empty()) {
        auto [dcur, i] = s.pq.top();
        s.pq.pop();
        if (dcur > s.distOcc[i])
            continue;
        int lz = int(i / (size_t(nx) * ny)), ly = int((i / nx) % ny), lx = int(i % nx);
        for (const Nb& n : neighbours()) {
            int ax = lx + n.dx, ay = ly + n.dy, az = lz + n.dz;
            if (ax < 0 || ay < 0 || az < 0 || ax >= nx || ay >= ny || az >= nz)
                continue;
            float nd = dcur + n.len;
            size_t j = idx(ax, ay, az);
            if (nd < s.distOcc[j]) {
                s.distOcc[j] = nd;
                s.argmat[j] = s.argmat[i];
                s.pq.push({nd, uint32_t(j)});
            }
        }
    }

    // exterior air flood from the grid boundary through unoccupied cells
    s.exterior.assign(ncells, 0);
    {
        s.bfs.clear();
        auto visit = [&](size_t i) {
            if (!s.occupied[i] && !s.exterior[i]) {
                s.exterior[i] = 1;
                s.bfs.push_back(uint32_t(i));
            }
        };
        for (int ly = 0; ly < ny; ++ly)
            for (int lx = 0; lx < nx; ++lx) {
                visit(idx(lx, ly, 0));
                visit(idx(lx, ly, nz - 1));
            }
        for (int lz = 1; lz < nz - 1; ++lz)
            for (int lx = 0; lx < nx; ++lx) {
                visit(idx(lx, 0, lz));
                visit(idx(lx, ny - 1, lz));
            }
        for (int lz = 1; lz < nz - 1; ++lz)
            for (int ly = 1; ly < ny - 1; ++ly) {
                visit(idx(0, ly, lz));
                visit(idx(nx - 1, ly, lz));
            }
        for (size_t qi = 0; qi < s.bfs.size(); ++qi) {
            int lz = int(s.bfs[qi] / (size_t(nx) * ny)),
                ly = int((s.bfs[qi] / nx) % ny), lx = int(s.bfs[qi] % nx);
            for (const Nb& n : neighbours()) {
                int ax = lx + n.dx, ay = ly + n.dy, az = lz + n.dz;
                if (ax < 0 || ay < 0 || az < 0 || ax >= nx || ay >= ny || az >= nz)
                    continue;
                visit(idx(ax, ay, az));
            }
        }
    }

    // pass 2: distance from solid cells to the nearest exterior-air cell
    s.distAir.assign(ncells, 255.f);
    s.pq = {};
    for (size_t i = 0; i < ncells; ++i)
        if (s.exterior[i]) {
            s.distAir[i] = 0.f;
            s.pq.push({0.f, uint32_t(i)});
        }
    while (!s.pq.empty()) {
        auto [dcur, i] = s.pq.top();
        s.pq.pop();
        if (dcur > s.distAir[i])
            continue;
        int lz = int(i / (size_t(nx) * ny)), ly = int((i / nx) % ny), lx = int(i % nx);
        for (const Nb& n : neighbours()) {
            int ax = lx + n.dx, ay = ly + n.dy, az = lz + n.dz;
            if (ax < 0 || ay < 0 || az < 0 || ax >= nx || ay >= ny || az >= nz)
                continue;
            float nd = dcur + n.len;
            size_t j = idx(ax, ay, az);
            if (nd < s.distAir[j]) {
                s.distAir[j] = nd;
                s.pq.push({nd, uint32_t(j)});
            }
        }
    }

    // collect signed field cells
    out.keys.clear();
    out.vals.clear();
    for (int lz = 0; lz < nz; ++lz)
        for (int ly = 0; ly < ny; ++ly)
            for (int lx = 0; lx < nx; ++lx) {
                size_t i = idx(lx, ly, lz);
                bool solid = s.occupied[i] || !s.exterior[i];
                float dCell = solid ? -(s.distAir[i] * VOXEL) : +(s.distOcc[i] * VOXEL);
                if (!solid && dCell > kStore * VOXEL)
                    continue;
                int raw = int(std::lround(dCell / VOXEL));
                raw = std::clamp(raw, -127, 127);
                uint32_t wx = gx0 + lx, wy = gy0 + ly, wz = gz0 + lz;
                if (wx >= uint32_t(N) || wy >= uint32_t(N) || wz >= uint32_t(N))
                    continue;
                out.keys.push_back(cellKey(wx, wy, wz));
                out.vals.push_back(uint32_t(uint8_t(raw & 0xFF)) |
                                   (uint32_t(s.argmat[i]) << 8) |
                                   (uint32_t(s.argtex[i]) << 16));
            }
    return true;
}

} // namespace

void VoxelField::oinsert(uint32_t k, uint32_t v)
{
    if (m_omask == 0 || (m_stored + 1) * 2 >= m_omask) {
        // grow at 50% load: rehash into a table of double capacity (or the
        // initial 2k slots when the estimate was clamped)
        size_t ncap = m_omask ? (m_omask + 1) * 2 : 2048;
        std::vector<uint32_t> nkey(ncap, 0), nval(ncap, 0);
        size_t nmask = ncap - 1;
        for (size_t i = 0; i <= m_omask; ++i) {
            if (!m_okey[i])
                continue;
            uint32_t ok = m_okey[i] - 1u;
            size_t j = (size_t(ok) * 2654435761u) & nmask;
            while (nkey[j])
                j = (j + 1) & nmask;
            nkey[j] = ok + 1;
            nval[j] = m_oval[i];
        }
        m_okey.swap(nkey);
        m_oval.swap(nval);
        m_omask = nmask;
    }
    size_t i = oslot(k);
    while (m_okey[i]) {
        if (m_okey[i] - 1u == k) {
            m_oval[i] = v;
            return;
        }
        i = (i + 1) & m_omask;
    }
    m_okey[i] = k + 1;
    m_oval[i] = v;
    ++m_stored;
}

void VoxelField::build(const std::vector<VoxelRecord>& records,
                       const std::vector<int16_t>& colTop, const std::vector<uint8_t>& colMat,
                       const std::vector<uint32_t>& objCells,
                       const std::vector<uint8_t>& objMats,
                       const std::vector<uint8_t>& objTexs,
                       const std::vector<uint32_t>& carveCells,
                       const std::vector<uint8_t>& carveMats,
                       const std::vector<uint32_t>& raiseCells,
                       const std::vector<uint8_t>& raiseMats,
                       const std::vector<uint8_t>& objLayers)
{
    auto tStart = std::chrono::steady_clock::now();
    m_latN = int(WORLD / VOXEL);
    const int N = m_latN;
    (void)raiseMats; // raise volume only deforms the heightfield; material is unused

    // ---- terrain columns ---------------------------------------------------
    m_colTop = colTop;
    m_colTopBase = colTop;
    m_colMat = colMat;
    m_heightTex.resize(size_t(N) * N);
    for (size_t i = 0; i < m_heightTex.size(); ++i) {
        int16_t t = m_colTop[i];
        float topY = t >= 0 ? (-0.5f * WORLD + (float(t) + 1.0f) * VOXEL) : -1e30f;
        m_heightTex[i] = glm::vec2(topY, float(m_colMat[i]) / 255.0f);
    }

    // ---- carve depression: lower the terrain heightfield where carved --------
    // The carve volume is a set of solid cells (the removed material). For each
    // (x,z) column we take the lowest carve cell as the new terrain top, so the
    // rendered landscape slumps into a depression of the carved diameter.
    if (!carveCells.empty()) {
        std::vector<float> colBottom(size_t(N) * N, 1e30f);
        for (uint32_t k : carveCells) {
            int x = int(k >> 20), y = int((k >> 10) & 0x3FFu), z = int(k & 0x3FFu);
            float by = -0.5f * WORLD + (float(y) + 0.5f) * VOXEL;
            size_t ci = size_t(z) * N + x;
            if (by < colBottom[ci])
                colBottom[ci] = by;
        }
        for (size_t i = 0; i < m_heightTex.size(); ++i) {
            if (colBottom[i] < m_heightTex[i].x) {
                m_heightTex[i].x = colBottom[i];
                int16_t ny = int16_t(std::floor((colBottom[i] + 0.5f * WORLD) / VOXEL - 1.0f));
                if (ny < m_colTop[i])
                    m_colTop[i] = ny;
            }
        }
    }

    // ---- raise (dome): lift the terrain heightfield where added -----------------
    // The raise volume is a solid half-ellipsoid (the added material). For each
    // (x,z) column we take the highest raise cell as the new terrain top, so the
    // landscape bulges into a half-sphere bump of the carved diameter (max at the
    // centre, tapering to the rim).
    if (!raiseCells.empty()) {
        std::vector<float> colTopR(size_t(N) * N, -1e30f);
        for (uint32_t k : raiseCells) {
            int x = int(k >> 20), y = int((k >> 10) & 0x3FFu), z = int(k & 0x3FFu);
            float ty = -0.5f * WORLD + (float(y) + 0.5f) * VOXEL;
            size_t ci = size_t(z) * N + x;
            if (ty > colTopR[ci])
                colTopR[ci] = ty;
        }
        for (size_t i = 0; i < m_heightTex.size(); ++i) {
            if (colTopR[i] > m_heightTex[i].x) {
                m_heightTex[i].x = colTopR[i];
                int16_t ny = int16_t(std::floor((colTopR[i] + 0.5f * WORLD) / VOXEL));
                if (ny > m_colTop[i])
                    m_colTop[i] = ny;
            }
        }
    }

    // ---- group object cells into connected components -----------------------
    std::vector<Comp> comps;
    groupComponents(objCells, N, comps);

    // ---- signed distance transform per component ---------------------------
    const size_t gBlocks = size_t(globalBlocks());
    m_objBlock.assign(gBlocks * gBlocks * gBlocks, 0);

    // hash capacity: rough lower-bound estimate, clamped small - oinsert()
    // grows the table on demand, so a too-small start only costs rehashes
    {
        size_t est = 1024;
        for (const Comp& c : comps)
            est += c.cellIdx.size() * 8 + 1024;
        size_t cap = 2048;
        while (cap < est && cap < (4u << 20))
            cap <<= 1;
        m_okey.assign(cap, 0);
        m_oval.assign(cap, 0);
        m_omask = cap - 1;
        m_stored = 0;
    }

    auto markObjBlock = [&](int x, int y, int z) {
        size_t bi = (size_t(z / kBlock) * globalBlocks() + size_t(y / kBlock)) *
                        globalBlocks() +
                    size_t(x / kBlock);
        m_objBlock[bi] = 1;
    };

    // ---- coarse object-only volume for GPU shadow marching -----------------
    // Filled inline while emitting field cells below: every stored cell is
    // splatted into its nearest texel, keeping the most occluding (smallest)
    // distance. Texels never touched stay +127 = clear.
    m_objVol.assign(size_t(kObjVolN) * kObjVolN * kObjVolN, int8_t(127));
    auto objVolSplat = [&](int x, int y, int z, int raw) {
        float d = float(raw) * VOXEL;
        if (d > kObjVolMax)
            return;
        auto toTexel = [](int c) {
            float w = -0.5f * WORLD + (float(c) + 0.5f) * VOXEL;
            return std::clamp(int((w / WORLD + 0.5f) * kObjVolN), 0, kObjVolN - 1);
        };
        int8_t enc = int8_t(std::clamp(int(std::lround(d / kObjVolMax * 127.0f)), -127, 127));
        size_t ti = (size_t(toTexel(z)) * kObjVolN + size_t(toTexel(y))) * kObjVolN +
                    size_t(toTexel(x));
        if (enc < m_objVol[ti])
            m_objVol[ti] = enc;
    };

    // ---- signed distance transform, parallel over components ---------------
    // Components are independent: workers keep private scratch buffers and
    // fill per-comp outputs; the shared hash / presence blocks / shadow volume
    // are merged serially in component order afterwards (deterministic).
    // Results are cached content-keyed: components whose cells (coords +
    // materials) are unchanged since the previous build are reused verbatim,
    // so small edits only pay Dijkstra for the affected neighbourhoods.
    auto compHash = [&](const Comp& c) {
        uint64_t h = c.cellIdx.size();
        for (uint32_t ci : c.cellIdx) {
            uint64_t x = (uint64_t(objCells[ci]) << 8) ^
                         (uint64_t(objMats[ci]) * 0xff51afd7ed558ccdull) ^
                         (uint64_t(objTexs.size() > ci ? objTexs[ci] : 0) * 0x9e3779b97f4a7c15ull) ^
                         (uint64_t(objLayers.size() > ci ? objLayers[ci] : 0) * 0xd6e8feb86659fd93ull);
            x ^= x >> 33;
            x *= 0xff51afd7ed558ccdull;
            x ^= x >> 33;
            h += x; // order-independent accumulate
        }
        return h;
    };
    std::vector<CompOut> outs(comps.size());
    std::vector<uint64_t> hashes(comps.size());
    std::unordered_map<uint64_t, size_t> prevLookup;
    if (m_hasPrev)
        for (size_t i = 0; i < m_prevHashes.size(); ++i)
            prevLookup.emplace(m_prevHashes[i], i);
    std::vector<size_t> todo;
    for (size_t ci = 0; ci < comps.size(); ++ci) {
        hashes[ci] = compHash(comps[ci]);
        auto it = prevLookup.find(hashes[ci]);
        if (it != prevLookup.end()) {
            outs[ci] = std::move(m_prevOuts[it->second]);
            prevLookup.erase(it);
        } else {
            todo.push_back(ci);
        }
    }

    auto processComp = [&](const Comp& c, Scratch& s, CompOut& out) {
        const int nx = c.hi[0] - c.lo[0] + 1 + 2 * kPad;
        const int ny = c.hi[1] - c.lo[1] + 1 + 2 * kPad;
        const int nz = c.hi[2] - c.lo[2] + 1 + 2 * kPad;
        const long long vol = (long long)nx * ny * nz;
        if (vol > 32'000'000) { // safety valve (~128 MB of float scratch)
            return false;
        }
        const int gx0 = c.lo[0] - kPad, gy0 = c.lo[1] - kPad, gz0 = c.lo[2] - kPad;
        const size_t cells = size_t(vol);

        s.occupied.assign(cells, 0);
        s.argmat.assign(cells, 0);
        s.argtex.assign(cells, 0);
        s.arglayer.assign(cells, 0);
        for (uint32_t ci : c.cellIdx) {
            uint32_t k = objCells[ci];
            int x = int(k >> 20), y = int((k >> 10) & 0x3FFu), z = int(k & 0x3FFu);
            size_t i = (size_t(z - gz0) * ny + size_t(y - gy0)) * nx + size_t(x - gx0);
            s.occupied[i] = 1;
            s.argmat[i] = objMats[ci];
            s.argtex[i] = objTexs.size() > ci ? objTexs[ci] : uint8_t(0);
            s.arglayer[i] = objLayers.size() > ci ? objLayers[ci] : uint8_t(0);
        }

        auto idx = [&](int lx, int ly, int lz) {
            return (size_t(lz) * ny + size_t(ly)) * nx + size_t(lx);
        };

        // pass 1: distance to nearest occupied cell (+ its material)
        s.distOcc.assign(cells, 1e30f);
        s.pq = {};
        for (size_t i = 0; i < cells; ++i)
            if (s.occupied[i]) {
                s.distOcc[i] = 0.f;
                s.pq.push({0.f, uint32_t(i)});
            }
        while (!s.pq.empty()) {
            auto [dcur, i] = s.pq.top();
            s.pq.pop();
            if (dcur > s.distOcc[i])
                continue;
            int lz = int(i / (size_t(nx) * ny)), ly = int((i / nx) % ny), lx = int(i % nx);
            for (const Nb& n : neighbours()) {
                int ax = lx + n.dx, ay = ly + n.dy, az = lz + n.dz;
                if (ax < 0 || ay < 0 || az < 0 || ax >= nx || ay >= ny || az >= nz)
                    continue;
                float nd = dcur + n.len;
                size_t j = idx(ax, ay, az);
                if (nd < s.distOcc[j]) {
                    s.distOcc[j] = nd;
                    s.argmat[j] = s.argmat[i]; // inherit nearest record's material
                    s.argtex[j] = s.argtex[i]; // ...texture override
                    s.arglayer[j] = s.arglayer[i]; // ...and owning .vxw layer
                    s.pq.push({nd, uint32_t(j)});
                }
            }
        }

        // exterior air flood from the grid boundary through unoccupied cells
        s.exterior.assign(cells, 0);
        {
            s.bfs.clear();
            auto visit = [&](size_t i) {
                if (!s.occupied[i] && !s.exterior[i]) {
                    s.exterior[i] = 1;
                    s.bfs.push_back(uint32_t(i));
                }
            };
            for (int ly = 0; ly < ny; ++ly)
                for (int lx = 0; lx < nx; ++lx) {
                    visit(idx(lx, ly, 0));
                    visit(idx(lx, ly, nz - 1));
                }
            for (int lz = 1; lz < nz - 1; ++lz)
                for (int lx = 0; lx < nx; ++lx) {
                    visit(idx(lx, 0, lz));
                    visit(idx(lx, ny - 1, lz));
                }
            for (int lz = 1; lz < nz - 1; ++lz)
                for (int ly = 1; ly < ny - 1; ++ly) {
                    visit(idx(0, ly, lz));
                    visit(idx(nx - 1, ly, lz));
                }
            for (size_t qi = 0; qi < s.bfs.size(); ++qi) {
                int lz = int(s.bfs[qi] / (size_t(nx) * ny)),
                    ly = int((s.bfs[qi] / nx) % ny), lx = int(s.bfs[qi] % nx);
                for (const Nb& n : neighbours()) {
                    int ax = lx + n.dx, ay = ly + n.dy, az = lz + n.dz;
                    if (ax < 0 || ay < 0 || az < 0 || ax >= nx || ay >= ny || az >= nz)
                        continue;
                    visit(idx(ax, ay, az));
                }
            }
        }

        // pass 2: distance from solid cells to the nearest exterior-air cell
        s.distAir.assign(cells, 255.f);
        s.pq = {};
        for (size_t i = 0; i < cells; ++i)
            if (s.exterior[i]) {
                s.distAir[i] = 0.f;
                s.pq.push({0.f, uint32_t(i)});
            }
        while (!s.pq.empty()) {
            auto [dcur, i] = s.pq.top();
            s.pq.pop();
            if (dcur > s.distAir[i])
                continue;
            int lz = int(i / (size_t(nx) * ny)), ly = int((i / nx) % ny), lx = int(i % nx);
            for (const Nb& n : neighbours()) {
                int ax = lx + n.dx, ay = ly + n.dy, az = lz + n.dz;
                if (ax < 0 || ay < 0 || az < 0 || ax >= nx || ay >= ny || az >= nz)
                    continue;
                float nd = dcur + n.len;
                size_t j = idx(ax, ay, az);
                if (nd < s.distAir[j]) {
                    s.distAir[j] = nd;
                    s.pq.push({nd, uint32_t(j)});
                }
            }
        }

        // collect: signed field cells (merged into the shared state later)
        out.keys.clear();
        out.vals.clear();
        for (int lz = 0; lz < nz; ++lz)
            for (int ly = 0; ly < ny; ++ly)
                for (int lx = 0; lx < nx; ++lx) {
                    size_t i = idx(lx, ly, lz);
                    bool solid = s.occupied[i] || !s.exterior[i];
                    float dCell =
                        solid ? -(s.distAir[i] * VOXEL) : +(s.distOcc[i] * VOXEL);
                    if (!solid && dCell > kStore * VOXEL)
                        continue;
                    int raw = int(std::lround(dCell / VOXEL));
                    raw = std::clamp(raw, -127, 127);
                    uint32_t wx = gx0 + lx, wy = gy0 + ly, wz = gz0 + lz;
                    if (wx >= uint32_t(N) || wy >= uint32_t(N) || wz >= uint32_t(N))
                        continue;
                    out.keys.push_back(cellKey(wx, wy, wz));
                    // bits 0..7 = signed SDF (voxel units), 8..15 = material,
                    // 16..23 = texture override, 24..31 = owning layer ID.
                    out.vals.push_back(uint32_t(uint8_t(raw & 0xFF)) |
                                       (uint32_t(s.argmat[i]) << 8) |
                                       (uint32_t(s.argtex[i]) << 16) |
                                       (uint32_t(s.arglayer[i]) << 24));
                }
        return true;
    };

    size_t skipped = 0;
    if (!todo.empty()) {
        std::atomic<size_t> next{ 0 };
        std::atomic<size_t> skippedAtomic{ 0 };
        unsigned hc = std::max(1u, std::thread::hardware_concurrency());
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < hc; ++t)
            threads.emplace_back([&] {
                Scratch s;
                for (;;) {
                    size_t ti = next.fetch_add(1);
                    if (ti >= todo.size())
                        return;
                    size_t ci = todo[ti];
                    if (!processComp(comps[ci], s, outs[ci]))
                        skippedAtomic.fetch_add(1);
                }
            });
        for (auto& th : threads)
            th.join();
        skipped = skippedAtomic.load();
    }

    // deterministic merge into hash + presence blocks + shadow volume.
    // Collision rule: a solid cell (negative SDF) always beats an air-band
    // cell (positive SDF) for the same key, so one component's air band can
    // never erase another component's shell (e.g. a pebble next to a cabin
    // wall). Solid-vs-solid keeps first-wins (layer priority: ai_edits and
    // earlier manifest layers claim shared cells); air-vs-air keeps first.
    for (const CompOut& o : outs) {
        for (size_t i = 0; i < o.keys.size(); ++i) {
            uint32_t k = o.keys[i];
            uint32_t nv = o.vals[i];
            uint32_t ev = 0;
            if (ofind(k, ev)) {
                int8_t ed = int8_t(ev & 0xFF), nd = int8_t(nv & 0xFF);
                if (ed < 0 || nd >= 0)
                    continue; // existing solid wins; air-vs-air keeps first
            }
            oinsert(k, nv);
            int x = int(k >> 20), y = int((k >> 10) & 0x3FFu), z = int(k & 0x3FFu);
            markObjBlock(x, y, z);
            objVolSplat(x, y, z, int(int8_t(o.vals[i] & 0xFF)));
        }
    }
    if (skipped)
        spdlog::warn("voxel_field: {} oversized component(s) skipped", skipped);
    // ---- carve field: subtractive volume cut through terrain + objects ---------
    // Built from the same component/Dijkstra machinery as the object field, then
    // its signed distance is negated in sample() so the carved region reads as
    // air (a hole). Not cached (carves are small and infrequent).
    m_carveKey.clear();
    m_carveVal.clear();
    m_carveMask = 0;
    m_carveStored = 0;
    if (!carveCells.empty()) {
        std::vector<Comp> ccomps;
        groupComponents(carveCells, N, ccomps);
        size_t est = 1024;
        for (const Comp& c : ccomps)
            est += c.cellIdx.size() * 8 + 1024;
        size_t cap = 2048;
        while (cap < est && cap < (4u << 20))
            cap <<= 1;
        m_carveKey.assign(cap, 0);
        m_carveVal.assign(cap, 0);
        m_carveMask = cap - 1;
        m_carveStored = 0;
        Scratch s;
        CompOut out;
        for (const Comp& c : ccomps) {
            if (!processComponent(carveCells, carveMats, c, N, s, out)) {
                spdlog::warn("voxel_field: carve component skipped (too large)");
                continue;
            }
            for (size_t i = 0; i < out.keys.size(); ++i)
                carveInsert(out.keys[i], out.vals[i]);
        }
    }

    m_prevOuts = std::move(outs);
    m_prevHashes = std::move(hashes);
    m_hasPrev = true;

    m_built = true;
    spdlog::info("voxel_field: {} components, {} object cells stored ({:.0f} ms)",
                 comps.size(), m_stored,
                 std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - tStart)
                     .count());
}

float VoxelField::smoothTerrainY(float wx, float wz) const
{
    // continuous lattice coordinate of the sample point; texel i is centred on
    // cell i, matching the shader's heightAt() uv mapping
    float fx = (wx + 0.5f * WORLD) / VOXEL - 0.5f;
    float fz = (wz + 0.5f * WORLD) / VOXEL - 0.5f;
    int x0 = int(std::floor(fx)), z0 = int(std::floor(fz));
    float tx = fx - float(x0), tz = fz - float(z0);
    auto const clampi = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
    int x1 = clampi(x0 + 1, 0, m_latN - 1), z1 = clampi(z0 + 1, 0, m_latN - 1);
    x0 = clampi(x0, 0, m_latN - 1);
    z0 = clampi(z0, 0, m_latN - 1);
    float h00 = m_heightTex[size_t(z0) * m_latN + size_t(x0)].x;
    float h10 = m_heightTex[size_t(z0) * m_latN + size_t(x1)].x;
    float h01 = m_heightTex[size_t(z1) * m_latN + size_t(x0)].x;
    float h11 = m_heightTex[size_t(z1) * m_latN + size_t(x1)].x;
    return glm::mix(glm::mix(h00, h10, tx), glm::mix(h01, h11, tx), tz);
}

bool VoxelField::anyTerrainNear(int cx, int cz) const
{
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            int x = cx + dx, z = cz + dz;
            if (x >= 0 && z >= 0 && x < m_latN && z < m_latN &&
                m_colTop[size_t(z) * m_latN + size_t(x)] >= 0)
                return true;
        }
    return false;
}

VoxelField::Sample VoxelField::sample(int cx, int cy, int cz) const
{
    Sample out;
    out.d = 1e9f;
    out.mat = 0;
    out.obj = false;
    if (cx < 0 || cy < 0 || cz < 0 || cx >= m_latN || cy >= m_latN || cz >= m_latN)
        return out;

    // terrain: vertical distance to the bilinear-smoothed column surface
    if (anyTerrainNear(cx, cz)) {
        float wx = -0.5f * WORLD + (float(cx) + 0.5f) * VOXEL;
        float wz = -0.5f * WORLD + (float(cz) + 0.5f) * VOXEL;
        float py = -0.5f * WORLD + (float(cy) + 0.5f) * VOXEL;
        out.d = py - smoothTerrainY(wx, wz);
        int ix = std::clamp(cx, 0, m_latN - 1), iz = std::clamp(cz, 0, m_latN - 1);
        out.mat = terrainMatAtDepth(terrainMat(ix, iz),
                                    int(m_colTopBase[size_t(iz) * m_latN + size_t(ix)]) - cy);
    }

    // objects: sparse signed field (overrides terrain when closer)
    uint32_t v;
    if (ofind(cellKey(uint32_t(cx), uint32_t(cy), uint32_t(cz)), v)) {
        float d = float(int8_t(v & 0xFF)) * VOXEL;
        if (d < out.d) {
            out.d = d;
            out.mat = uint8_t(v >> 8);
            out.tex = uint8_t(v >> 16); // per-cell texture override (0 = none)
            out.layer = uint8_t(v >> 24); // owning .vxw layer (0 = unowned)
            out.obj = true;
        }
    }

    // carve: subtractive field - the carved volume reads as air, so a hole is cut
    // through whichever surface (terrain or object) was otherwise closest.
    if (m_carveMask && carveFind(cellKey(uint32_t(cx), uint32_t(cy), uint32_t(cz)), v)) {
        float cd = float(int8_t(v & 0xFF)) * VOXEL; // negative inside the carve
        float cAir = -cd;                            // positive inside -> air
        if (cAir > out.d)
            out.d = cAir; // material/obj flag kept from the carved surface
    }
    return out;
}

VoxelField::Sample VoxelField::sampleWorld(glm::vec3 p) const
{
    int cx = int(std::floor((p.x + 0.5f * WORLD) / VOXEL));
    int cy = int(std::floor((p.y + 0.5f * WORLD) / VOXEL));
    int cz = int(std::floor((p.z + 0.5f * WORLD) / VOXEL));
    return sample(cx, cy, cz);
}

void VoxelField::carveInsert(uint32_t k, uint32_t v)
{
    if (m_carveMask == 0 || (m_carveStored + 1) * 2 >= m_carveMask) {
        size_t ncap = m_carveMask ? (m_carveMask + 1) * 2 : 2048;
        std::vector<uint32_t> nkey(ncap, 0), nval(ncap, 0);
        size_t nmask = ncap - 1;
        for (size_t i = 0; i <= m_carveMask; ++i) {
            if (!m_carveKey[i])
                continue;
            uint32_t ok = m_carveKey[i] - 1u;
            size_t j = (size_t(ok) * 2654435761u) & nmask;
            while (nkey[j])
                j = (j + 1) & nmask;
            nkey[j] = ok + 1;
            nval[j] = m_carveVal[i];
        }
        m_carveKey.swap(nkey);
        m_carveVal.swap(nval);
        m_carveMask = nmask;
    }
    size_t i = (size_t(k) * 2654435761u) & m_carveMask;
    while (m_carveKey[i]) {
        if (m_carveKey[i] - 1u == k) {
            m_carveVal[i] = v;
            return;
        }
        i = (i + 1) & m_carveMask;
    }
    m_carveKey[i] = k + 1;
    m_carveVal[i] = v;
    ++m_carveStored;
}

inline bool VoxelField::carveFind(uint32_t k, uint32_t& v) const
{
    if (m_carveMask == 0)
        return false;
    size_t i = (size_t(k) * 2654435761u) & m_carveMask;
    while (m_carveKey[i]) {
        if (m_carveKey[i] - 1u == k) {
            v = m_carveVal[i];
            return true;
        }
        i = (i + 1) & m_carveMask;
    }
    return false;
}

void VoxelField::collectEmissive(const std::vector<glm::vec3>& matEmission,
                                 std::vector<EmissiveCluster>& out) const
{
    out.clear();
    if (!m_built || matEmission.empty())
        return;

    auto emissionOf = [&](int mat) -> const glm::vec3* {
        if (mat < 0 || mat >= int(matEmission.size()))
            return nullptr;
        const glm::vec3& e = matEmission[size_t(mat)];
        return (e.r > 0.0f || e.g > 0.0f || e.b > 0.0f) ? &e : nullptr;
    };

    std::vector<EmissiveCell> cells;
    auto exposedToAir = [&](uint32_t k) {
        const int x = int(k >> 20);
        const int y = int((k >> 10) & 0x3FFu);
        const int z = int(k & 0x3FFu);
        static const int kD[6][3] = { { 1, 0, 0 }, { -1, 0, 0 },
                                      { 0, 1, 0 }, { 0, -1, 0 },
                                      { 0, 0, 1 }, { 0, 0, -1 } };
        for (const auto& d : kD)
            if (sample(x + d[0], y + d[1], z + d[2]).d >= 0.02f)
                return true;
        return false;
    };
    // object cells: value = sdfRaw | mat << 8 | tex << 16 | layerId << 24
    for (size_t i = 0; i < m_okey.size(); ++i) {
        if (!m_okey[i])
            continue;
        const glm::vec3* e = emissionOf(int((m_oval[i] >> 8) & 0xFFu));
        if (!e)
            continue;
        const uint32_t k = m_okey[i] - 1u;
        const glm::vec3 pos(
            -0.5f * WORLD + (float(k >> 20) + 0.5f) * VOXEL,
            -0.5f * WORLD + (float((k >> 10) & 0x3FFu) + 0.5f) * VOXEL,
            -0.5f * WORLD + (float(k & 0x3FFu) + 0.5f) * VOXEL);
        // A submerged emitter may glow, but it must not become an invisible
        // point light above the opaque water plane.
        if (pos.y <= WATER_LEVEL + 0.02f)
            continue;
        if (!exposedToAir(k))
            continue;
        cells.push_back({ pos, *e });
    }

    // terrain columns emit from the centre of their top cell
    for (int z = 0; z < m_latN; ++z) {
        for (int x = 0; x < m_latN; ++x) {
            const size_t idx = size_t(z) * m_latN + size_t(x);
            if (m_colTop[idx] < 0)
                continue;
            const glm::vec3* e = emissionOf(int(m_colMat[idx]));
            if (!e)
                continue;
            const glm::vec3 pos(
                -0.5f * WORLD + (float(x) + 0.5f) * VOXEL,
                -0.5f * WORLD + (float(m_colTop[idx]) + 0.5f) * VOXEL,
                -0.5f * WORLD + (float(z) + 0.5f) * VOXEL);
            if (pos.y <= WATER_LEVEL + 0.02f)
                continue;
            cells.push_back({ pos, *e });
        }
    }

    // No truncation here: the caller (uploadLightSources) owns the slot
    // budget and logs the truncation loudly.
    clusterEmissiveCells(cells, std::numeric_limits<int>::max(),
                         [&](const glm::vec3& p) { return sampleWorld(p).d >= 0.02f; },
                         out);
}

void clusterEmissiveCells(const std::vector<EmissiveCell>& cells, int budget,
                          const std::function<bool(const glm::vec3&)>& isAir,
                          std::vector<VoxelField::EmissiveCluster>& out)
{
    out.clear();
    if (budget <= 0 || cells.empty())
        return;

    // 1 m buckets, sparse: emitter cells are rare, so hashing beats a dense
    // 103^3 grid (35 MB) for the same job
    struct Acc {
        glm::vec3 sumPos { 0.0f };
        glm::vec3 sumEmis { 0.0f };
        glm::vec3 lo { 1e9f };
        glm::vec3 hi { -1e9f };
        int n = 0;
    };
    std::unordered_map<uint32_t, Acc> buckets;
    for (const EmissiveCell& c : cells) {
        const uint32_t key =
            uint32_t(int(std::floor(c.pos.x + 0.5f * WORLD)) & 0x3FF) |
            (uint32_t(int(std::floor(c.pos.y + 0.5f * WORLD)) & 0x3FF) << 10) |
            (uint32_t(int(std::floor(c.pos.z + 0.5f * WORLD)) & 0x3FF) << 20);
        Acc& a = buckets[key];
        a.sumPos += c.pos;
        a.sumEmis += c.emission;
        a.lo = glm::min(a.lo, c.pos);
        a.hi = glm::max(a.hi, c.pos);
        a.n += 1;
    }

    if (buckets.empty())
        return;

    // deterministic order: most-populated bucket first, ties by key, so the
    // same content yields the same lights in the same slots on every reload
    std::vector<std::pair<uint32_t, Acc>> ordered;
    ordered.reserve(buckets.size());
    for (const auto& kv : buckets)
        ordered.push_back(kv);
    std::sort(ordered.begin(), ordered.end(),
              [](const std::pair<uint32_t, Acc>& a,
                 const std::pair<uint32_t, Acc>& b) {
                  return a.second.n != b.second.n ? a.second.n > b.second.n
                                                  : a.first < b.first;
              });

    // Lift a centroid out of its own emitter: a light buried in solid is
    // occluded by the emitter itself on EVERY receiver's march, so it would
    // contribute nothing while still occupying a slot.
    auto liftToAir = [&](const glm::vec3& p, glm::vec3& out) -> bool {
        if (isAir(p)) {
            out = p;
            return true;
        }
        for (float up = 0.1f; up < 0.85f; up += 0.1f) {
            const glm::vec3 q = p + glm::vec3(0.0f, up, 0.0f);
            if (isAir(q)) {
                out = q;
                return true;
            }
        }
        // Never invent a light position above a buried emitter. The old
        // last-resort +0.9 m could remain inside solid (or leap through a
        // roof), producing warm light with no visible source.
        return false;
    };

    constexpr float kMinSep2 = kEmissiveThinDist * kEmissiveThinDist;
    for (const auto& kv : ordered) {
        if (int(out.size()) >= budget)
            break;
        const Acc& a = kv.second;
        const glm::vec3 centroid = a.sumPos / float(a.n);
        bool tooClose = false;
        for (const VoxelField::EmissiveCluster& c : out) {
            const glm::vec3 d = c.pos - centroid;
            if (glm::dot(d, d) < kMinSep2) {
                tooClose = true;
                break;
            }
        }
        if (tooClose)
            continue;

        VoxelField::EmissiveCluster c;
        const glm::vec3 avg = a.sumEmis / float(a.n);
        const float mag = std::max({ avg.r, avg.g, avg.b });
        c.color = mag > 0.0f ? avg / mag : glm::vec3(1.0f);
        c.intensity = mag;
        const glm::vec3 ext = a.hi - a.lo;
        // Reach grows with emitter strength, not just cluster extent: a
        // compact white-hot hearth (extent ~1 m) used to get r = 1.0-1.5 m,
        // and applyLights hard-culls beyond radius, so open ground a few
        // metres away got exactly zero direct light. Brighter emitters now
        // reach further (white-hot ~4.6 m, ember ~3.6 m), capped at 8 m.
        // Cost stays bounded: a bigger radius only adds phase-1 ALU over all
        // count lights; visibility marches stay capped at K nearest.
        c.radius = std::clamp(
            0.5f * std::max({ ext.r, ext.g, ext.b }) + 1.0f + mag, 1.0f, 8.0f);
        if (!liftToAir(centroid, c.pos))
            continue;
        out.push_back(c);
    }

    // A lit window pane - a thin upright sheet of glowing cells, with air in
    // front and behind - shines out of both faces. Its single middle light above cannot:
    // walls stop it. These are not thinned against the lamps, or a lantern
    // beside a window would leave the ground outside dark.
    constexpr float kPaneOut = 0.45f; // in front of the pane, metres
    constexpr int kPaneCells = 3;     // fewer is a lamp's glass, not a window
    constexpr int kPaneDepth = 2;     // cells a pane may be thick
    const auto cellKey = [](const glm::vec3& p) {
        const glm::ivec3 c(glm::floor((p + 0.5f * WORLD) / VOXEL));
        return uint32_t(c.x & 0x3FF) | (uint32_t(c.y & 0x3FF) << 10) |
               (uint32_t(c.z & 0x3FF) << 20);
    };
    std::unordered_set<uint32_t> glowing;
    for (const EmissiveCell& c : cells)
        glowing.insert(cellKey(c.pos));
    // glowing cells from p to the air in direction `step`; -1 = too deep or walled
    const auto toAir = [&](const glm::vec3& p, const glm::vec3& step) {
        for (int k = 0; k < kPaneDepth; ++k) {
            const glm::vec3 q = p + step * float(k + 1);
            if (isAir(q))
                return k;
            if (!glowing.count(cellKey(q)))
                break;
        }
        return -1;
    };
    for (const int axis : { 0, 2 }) {
        glm::vec3 through(0.f), along(0.f);
        through[axis] = VOXEL;
        along[2 - axis] = VOXEL;
        std::map<uint32_t, Acc> panes; // ordered: the same slots every reload
        for (const EmissiveCell& c : cells) {
            const int front = toAir(c.pos, through), back = toAir(c.pos, -through);
            if (front < 0 || back < 0 || front + back + 1 > kPaneDepth ||
                (isAir(c.pos + along) && isAir(c.pos - along)))
                continue;
            const glm::ivec3 b(glm::floor(c.pos + 0.5f * WORLD));
            Acc& a = panes[uint32_t(b.x & 0x3FF) | (uint32_t(b.y & 0x3FF) << 10) |
                           (uint32_t(b.z & 0x3FF) << 20)];
            a.sumPos += c.pos;
            a.sumEmis += c.emission;
            a.lo = glm::min(a.lo, c.pos);
            a.hi = glm::max(a.hi, c.pos);
            a.n += 1;
        }
        for (const auto& kv : panes) {
            const Acc& a = kv.second;
            if (a.n < kPaneCells || a.hi.y - a.lo.y < 0.5f * VOXEL)
                continue; // a lamp, or a flat pool of glow
            const glm::vec3 avg = a.sumEmis / float(a.n);
            const float mag = std::max({ avg.r, avg.g, avg.b });
            for (const float side : { -1.f, 1.f }) {
                VoxelField::EmissiveCluster c;
                c.pos = a.sumPos / float(a.n);
                c.pos[axis] += side * kPaneOut;
                const bool crowded = std::any_of(
                    out.begin(), out.end(), [&](const VoxelField::EmissiveCluster& o) {
                        return glm::distance(o.pos, c.pos) < 0.7f;
                    });
                if (int(out.size()) >= budget || crowded || !isAir(c.pos))
                    continue;
                c.color = mag > 0.0f ? avg / mag : glm::vec3(1.0f);
                c.intensity = 0.22f * mag; // a soft spill, not a second lamp
                c.radius = std::min(1.8f + 0.3f * mag, 8.0f);
                out.push_back(c);
            }
        }
    }
}

int fillLightUBO(const std::vector<worldfile::LightSource>& authored,
                 const std::vector<VoxelField::EmissiveCluster>& derived,
                 int budget, worldfile::LightUBO& ubo, bool warn)
{
    ubo = worldfile::LightUBO{};
    int n = 0;
    const int nAuthored = std::min<int>(int(authored.size()), budget);
    for (; n < nAuthored; ++n) {
        ubo.posRadius[n] = glm::vec4(authored[size_t(n)].pos,
                                     authored[size_t(n)].radius);
        ubo.colorIntensity[n] = glm::vec4(authored[size_t(n)].color,
                                          authored[size_t(n)].intensity);
    }
    if (warn && int(authored.size()) > nAuthored)
        spdlog::warn("lighting: {} lights in world.json, only the first {} are used",
                     int(authored.size()), nAuthored);
    int nDerived = 0;
    for (const VoxelField::EmissiveCluster& c : derived) {
        if (n >= budget)
            break;
        ubo.posRadius[n] = glm::vec4(c.pos, c.radius);
        ubo.colorIntensity[n] = glm::vec4(c.color, c.intensity * kEmissiveGain);
        ++n;
        ++nDerived;
    }
    if (warn && nDerived < int(derived.size()))
        spdlog::warn("lighting: {} emissive clusters but only {} slots left in the "
                     "{}-light budget - {} emitters cast no light",
                     int(derived.size()), budget - nAuthored,
                     budget, int(derived.size()) - nDerived);
    ubo.count = n;
    return n;
}

} // namespace vf::voxel
