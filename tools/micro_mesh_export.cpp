// micro_mesh_export.cpp - derive a closed MESH from a micro layer's own field.
//
// The geometry policy says an object whose parts move RELATIVE to each other
// is a mesh actor: a traced field poses its rest SDF through per-bone inverse
// transforms, and that map is discontinuous at every bone seam (the
// no-claimer shell -> holes and black pixels when a grazer lowers its head).
// The alpaca was migrated by authoring an STL; the procedurally authored isle
// animals have no separate art - their voxels ARE the art. This tool closes
// that gap: it extracts the surface of the layer's OWN dense SDF, so the mesh
// is the surface the tracer was drawing, in the object's own frame.
//
// WHY MARCHING CUBES (table-free, face-pairing loops), not surface nets:
//   - vertices sit exactly ON the trilinear zero crossings (no averaging), so
//     every lattice sample keeps its sign and the parity fill reproduces the
//     field EXACTLY - including 1-cell-thin features (a goat's horns), which
//     surface nets' averaged vertices pinch off (measured: 286 field cells
//     lost on the goat, 98.4% agreement; the sheep, with no thin feature,
//     hit 100%);
//   - closed by construction ACROSS cubes: each cube face pairs its crossings
//     by a rule that reads only that face's four corner signs, which both
//     neighbouring cubes share, so the extracted patches meet along the face
//     and the surface is watertight. (Marching TETRAHEDRA with a fixed 6-tet
//     split looks simpler but fails exactly here: its shared-face diagonals
//     disagree between neighbours, measured 66,800 open edges on the sheep.)
//
// FRAME: vertices are emitted in the RECORDS' coordinate system (the object's
// own lattice, min corner ~0), Y-up - the same frame `loadMicroMesh` expects
// and the same frame `voxelizeMicroMesh` compares against when it is handed
// the field's `origin` (which carries the kMicroMarginCells margin). Do NOT
// "normalize" the output here: loadMicroMesh rebases the AABB min itself and
// records the shift in restOffset.
//
// OUTPUT: ASCII STL next to the layer, named `<stem>_from_voxels.stl`. The
// `from_voxels` token is load-bearing: `vf_micro_mesh_check` keys its 99%
// (derived) agreement bound off it, versus 95% for independently authored art.
//
// Usage:
//   ./build/vf_micro_mesh_export <layer.vxw> [--out file.stl]
//                                [--simplify RATIO] [--max-error CELLS]
//
// Marching cubes spends many triangles on flat and gently curved patches.
// `--simplify 0.5` collapses towards half of them, never moving the surface
// further than `--max-error` cells (default 0.2), so the result still
// voxelizes back to the layer's cells (check with vf_micro_mesh_check).
//
// The .vxw is NEVER modified. This tool only reads it.

#include "voxel/mesh_lod.hpp"
#include "voxel/micro_field.hpp"
#include "voxel/worldfile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include <glm/glm.hpp>

using namespace vf::voxel;

namespace {

// Cube corner numbering: c = dx + 2*dy + 4*dz. The 12 edges (a < b).
const int kEdge[12][2] = {
    { 0, 1 }, { 0, 2 }, { 0, 4 }, { 1, 3 }, { 1, 5 }, { 2, 3 },
    { 2, 6 }, { 3, 7 }, { 4, 5 }, { 4, 6 }, { 5, 7 }, { 6, 7 },
};

// The six faces, each as its four edges in CYCLIC order around the face.
// Every cube edge lies on exactly two faces, which is what closes the loops.
const int kFace[6][4] = {
    { 2, 9, 6, 1 },   // x = 0: corners 0,4,6,2
    { 3, 7, 10, 4 },  // x = 1: corners 1,3,7,5
    { 0, 4, 8, 2 },   // y = 0: corners 0,1,5,4
    { 6, 11, 7, 5 },  // y = 1: corners 2,6,7,3
    { 1, 5, 3, 0 },   // z = 0: corners 0,2,3,1
    { 8, 10, 11, 9 }, // z = 1: corners 4,5,7,6
};

struct Mesh {
    std::vector<glm::vec3> verts;
    std::vector<uint32_t> tris;
};

bool writeAsciiStl(const std::string& path, const Mesh& m)
{
    std::ofstream out(path);
    if (!out)
        return false;
    out << "solid micro_from_voxels\n";
    for (size_t t = 0; t + 2 < m.tris.size(); t += 3) {
        const glm::vec3& a = m.verts[m.tris[t + 0]];
        const glm::vec3& b = m.verts[m.tris[t + 1]];
        const glm::vec3& c = m.verts[m.tris[t + 2]];
        glm::vec3 n = glm::cross(b - a, c - a);
        const float len = glm::length(n);
        n = len > 1e-12f ? n / len : glm::vec3(0.f, 1.f, 0.f);
        out << "  facet normal " << n.x << ' ' << n.y << ' ' << n.z << '\n';
        out << "    outer loop\n";
        for (const glm::vec3& p : { a, b, c })
            out << "      vertex " << p.x << ' ' << p.y << ' ' << p.z << '\n';
        out << "    endloop\n  endfacet\n";
    }
    out << "endsolid micro_from_voxels\n";
    return bool(out);
}

// Weld coincident vertices by QUANTISED POSITION - the same convention
// `orientMeshWinding` and `vf_micro_mesh_check` use. Marching cubes emits each
// cube's loop independently, so a crossing shared by two cubes appears twice
// as bit-identical (or ulp-different) positions; without this step the index
// mesh reports every shared edge as "open" even though the surface is closed.
// The tolerance is 1/1000 of a cell: far below any real feature, far above
// float noise.
Mesh weld(const Mesh& in, float voxel)
{
    Mesh out;
    const double q = 1.0 / (double(std::max(voxel, 1e-6f)) * 1e-3);
    std::map<std::tuple<long long, long long, long long>, uint32_t> seen;
    std::vector<uint32_t> remap(in.verts.size());
    for (size_t i = 0; i < in.verts.size(); ++i) {
        const glm::vec3& p = in.verts[i];
        const auto key = std::make_tuple(
            (long long)std::llround(double(p.x) * q),
            (long long)std::llround(double(p.y) * q),
            (long long)std::llround(double(p.z) * q));
        auto it = seen.find(key);
        if (it == seen.end()) {
            const uint32_t id = uint32_t(out.verts.size());
            out.verts.push_back(p);
            seen.emplace(key, id);
            remap[i] = id;
        } else {
            remap[i] = it->second;
        }
    }
    out.tris.reserve(in.tris.size());
    for (uint32_t t : in.tris)
        out.tris.push_back(remap[t]);
    return out;
}

// A cheap closedness check on the welded index mesh: every undirected edge
// must be shared by exactly two triangles. Marching cubes with the face rule
// is closed by construction; anything else means the extraction is wrong, and
// the loader's parity fill would then leak (or the derived gate would fail).
void printEdgeCensus(const Mesh& m)
{
    std::vector<std::pair<uint32_t, uint32_t>> edges;
    edges.reserve(m.tris.size());
    const size_t n = m.tris.size() / 3;
    for (size_t t = 0; t < n; ++t) {
        const uint32_t v[3] = { m.tris[t * 3], m.tris[t * 3 + 1],
                                m.tris[t * 3 + 2] };
        for (int e = 0; e < 3; ++e) {
            uint32_t a = v[e], b = v[(e + 1) % 3];
            if (a > b)
                std::swap(a, b);
            edges.emplace_back(a, b);
        }
    }
    std::sort(edges.begin(), edges.end());
    size_t open = 0, manifold = 0, nonManifold = 0;
    for (size_t i = 0; i < edges.size();) {
        size_t j = i;
        while (j < edges.size() && edges[j] == edges[i])
            ++j;
        const size_t mult = j - i;
        if (mult == 2)
            ++manifold;
        else if (mult == 1)
            ++open;
        else
            ++nonManifold;
        i = j;
    }
    std::printf("  edges: manifold %zu, open %zu, non-manifold %zu\n",
                manifold, open, nonManifold);
}

// One cube's surface patch: connect the crossing edges into loops, then fan
// each loop. `cornerPos` are the 8 corner positions, `cornerVal` their SDF
// values (negative inside).
//
// The per-face pairing reads ONLY the face's four corner signs, so the two
// cubes sharing a face build the same segment across it - that is the
// watertightness guarantee. On a checkerboard face (four crossings) the
// crossings are paired around the two outside corners (indices 1 and 3 of the
// cyclic order), a fixed choice that keeps the surface closed.
void addCubePatch(const glm::vec3 cornerPos[8], const float cornerVal[8],
                  Mesh& mesh, size_t& surfaceCubes)
{
    bool cross[12];
    int nCross = 0;
    for (int e = 0; e < 12; ++e) {
        const float va = cornerVal[kEdge[e][0]];
        const float vb = cornerVal[kEdge[e][1]];
        cross[e] = (va < 0.f) != (vb < 0.f);
        nCross += cross[e];
    }
    if (nCross == 0)
        return;
    ++surfaceCubes;

    // Link each crossing edge to its partners through the faces. Every edge
    // has up to two links; a crossing edge always ends with exactly two (it
    // lies on two faces, and on each of them its partner is another edge).
    int link[12][2];
    int linkN[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    for (int e = 0; e < 12; ++e)
        link[e][0] = link[e][1] = -1;

    for (const auto& face : kFace) {
        int pos[4];
        int np = 0;
        for (int k = 0; k < 4; ++k)
            if (cross[face[k]])
                pos[np++] = k;
        if (np == 2) {
            const int a = face[pos[0]], b = face[pos[1]];
            if (linkN[a] < 2)
                link[a][linkN[a]++] = b;
            if (linkN[b] < 2)
                link[b][linkN[b]++] = a;
        } else if (np == 4) {
            // Checkerboard: pair the crossings adjacent in the cyclic order.
            const int a = face[pos[0]], b = face[pos[1]];
            const int c = face[pos[2]], d = face[pos[3]];
            if (linkN[a] < 2)
                link[a][linkN[a]++] = b;
            if (linkN[b] < 2)
                link[b][linkN[b]++] = a;
            if (linkN[c] < 2)
                link[c][linkN[c]++] = d;
            if (linkN[d] < 2)
                link[d][linkN[d]++] = c;
        }
    }

    // The edge crossing position, in the object frame.
    auto edgePos = [&](int e) {
        const int a = kEdge[e][0], b = kEdge[e][1];
        const float va = cornerVal[a], vb = cornerVal[b];
        const float t = std::abs(va - vb) > 1e-20f ? va / (va - vb) : 0.5f;
        return cornerPos[a] + t * (cornerPos[b] - cornerPos[a]);
    };

    // Walk the loops. Each crossing edge belongs to exactly one loop.
    bool used[12] = { false, false, false, false, false, false, false,
                      false, false, false, false, false };
    // Outward direction for the whole patch: inside -> outside centroids.
    glm::vec3 inC(0.f), outC(0.f);
    int nIn = 0, nOut = 0;
    for (int c = 0; c < 8; ++c) {
        if (cornerVal[c] < 0.f) {
            inC += cornerPos[c];
            ++nIn;
        } else {
            outC += cornerPos[c];
            ++nOut;
        }
    }
    if (nIn == 0 || nOut == 0)
        return;
    const glm::vec3 outward = outC / float(nOut) - inC / float(nIn);

    for (int start = 0; start < 12; ++start) {
        if (!cross[start] || used[start])
            continue;
        // Collect the loop: alternate edge -> face-link -> edge.
        std::vector<int> loop;
        int prev = -1, cur = start;
        for (int guard = 0; guard < 16; ++guard) {
            used[cur] = true;
            loop.push_back(cur);
            // The partner that is not where we came from.
            int nxt = link[cur][0];
            if (nxt == prev || nxt < 0)
                nxt = link[cur][1];
            if (nxt < 0 || used[nxt])
                break;
            prev = cur;
            cur = nxt;
        }
        if (loop.size() < 3)
            continue;

        // The loop's vertices, in walk order.
        std::vector<uint32_t> vi;
        vi.reserve(loop.size());
        for (int e : loop) {
            vi.push_back(uint32_t(mesh.verts.size()));
            mesh.verts.push_back(edgePos(e));
        }
        // Fan from the first vertex, oriented so the normal points outward.
        const glm::vec3& p0 = mesh.verts[vi[0]];
        bool flip = false;
        {
            // Test the fan's first non-degenerate triangle against `outward`.
            for (size_t k = 1; k + 1 < vi.size(); ++k) {
                const glm::vec3 n =
                    glm::cross(mesh.verts[vi[k]] - p0,
                               mesh.verts[vi[k + 1]] - p0);
                if (glm::dot(n, n) > 1e-24f) {
                    flip = glm::dot(n, outward) < 0.f;
                    break;
                }
            }
        }
        for (size_t k = 1; k + 1 < vi.size(); ++k) {
            const uint32_t a = vi[0];
            const uint32_t b = flip ? vi[k + 1] : vi[k];
            const uint32_t c = flip ? vi[k] : vi[k + 1];
            const glm::vec3 n = glm::cross(mesh.verts[b] - mesh.verts[a],
                                           mesh.verts[c] - mesh.verts[a]);
            if (glm::dot(n, n) < 1e-24f)
                continue; // degenerate sliver
            mesh.tris.push_back(a);
            mesh.tris.push_back(b);
            mesh.tris.push_back(c);
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    std::string layerPath;
    std::string outPath;
    float ratio = 1.0f;    // share of the triangles to keep
    float maxCells = 0.2f; // how far simplification may move the surface
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--out" && i + 1 < argc)
            outPath = argv[++i];
        else if (a == "--simplify" && i + 1 < argc)
            ratio = std::strtof(argv[++i], nullptr);
        else if (a == "--max-error" && i + 1 < argc)
            maxCells = std::strtof(argv[++i], nullptr);
        else if (a == "--help" || a == "-h") {
            std::printf("usage: vf_micro_mesh_export <layer.vxw> [--out file.stl]"
                        " [--simplify RATIO] [--max-error CELLS]\n"
                        "  Extracts a closed STL from the layer's SDF (marching\n"
                        "  cubes, table-free) in the object's own Y-up frame.\n");
            return 0;
        } else
            layerPath = a;
    }
    if (layerPath.empty()) {
        std::printf("FAIL no layer path (usage: vf_micro_mesh_export <layer.vxw> "
                    "[--out file.stl])\n");
        return 1;
    }

    WorldFileData data;
    if (!worldfile::read(layerPath, data)) {
        std::printf("FAIL cannot read layer %s\n", layerPath.c_str());
        return 1;
    }
    MicroField f;
    std::string err;
    if (!buildMicroField(data.voxels, data.meta, f, &err)) {
        std::printf("FAIL field: %s\n", err.c_str());
        return 1;
    }
    std::printf("layer   %s\n", layerPath.c_str());
    std::printf("  records %zu, cell %.4f m, grid %dx%dx%d\n",
                data.voxels.size(), f.voxel, f.dim.x, f.dim.y, f.dim.z);

    if (outPath.empty()) {
        const std::filesystem::path lp(layerPath);
        outPath =
            (lp.parent_path() / (lp.stem().string() + "_from_voxels.stl"))
                .string();
    }

    // ---- marching cubes over the field's own zero crossing ----------------
    //
    // The SDF is sampled at CELL CENTRES: lattice point (i,j,k) sits at
    // origin + (i + 0.5) * voxel, exactly where the tracer reads it.
    const glm::ivec3 dim = f.dim;
    auto latticePos = [&](int x, int y, int z) {
        return f.origin +
               (glm::vec3(float(x), float(y), float(z)) + 0.5f) * f.voxel;
    };

    Mesh mesh;
    size_t cubes = 0, surfaceCubes = 0;
    for (int z = 0; z + 1 < dim.z; ++z)
        for (int y = 0; y + 1 < dim.y; ++y)
            for (int x = 0; x + 1 < dim.x; ++x) {
                ++cubes;
                glm::vec3 pos[8];
                float val[8];
                for (int c = 0; c < 8; ++c) {
                    const int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
                    pos[c] = latticePos(x + dx, y + dy, z + dz);
                    val[c] = f.sdf[f.idx(x + dx, y + dy, z + dz)];
                }
                addCubePatch(pos, val, mesh, surfaceCubes);
            }

    // ---- write + report --------------------------------------------------
    Mesh welded = weld(mesh, f.voxel);
    if (ratio < 1.0f) {
        const size_t before = welded.tris.size() / 3;
        const SimplifiedMesh s =
            simplifyMesh(welded.verts, welded.tris, ratio, maxCells * f.voxel);
        welded.tris = s.indices;
        // keep only the vertices the remaining triangles use
        std::vector<uint32_t> remap(welded.verts.size(), UINT32_MAX);
        std::vector<glm::vec3> used;
        for (uint32_t& t : welded.tris) {
            if (remap[t] == UINT32_MAX) {
                remap[t] = uint32_t(used.size());
                used.push_back(welded.verts[t]);
            }
            t = remap[t];
        }
        welded.verts = std::move(used);
        std::printf("  simplified %zu -> %zu tris, surface moved <= %.1f mm\n", before,
                    welded.tris.size() / 3, double(s.error) * 1000.0);
    }
    if (!writeAsciiStl(outPath, welded)) {
        std::printf("FAIL cannot write %s\n", outPath.c_str());
        return 1;
    }
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const glm::vec3& p : welded.verts) {
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    std::printf("  cubes %zu (%zu on the surface), %zu verts, %zu tris\n",
                cubes, surfaceCubes, welded.verts.size(),
                welded.tris.size() / 3);
    std::printf(
        "  bounds (object frame) min %.4f %.4f %.4f  max %.4f %.4f %.4f\n",
        lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
    printEdgeCensus(welded);
    std::printf("  wrote %s (%.1f MB)\n", outPath.c_str(),
                double(std::filesystem::file_size(outPath)) / 1e6);

    // The manifest snippet, with meshUp explicit: the derived mesh is Y-up.
    std::filesystem::path sp(outPath);
    std::error_code ec;
    const auto rel = std::filesystem::relative(
        sp, std::filesystem::path(layerPath).parent_path().parent_path(), ec);
    std::printf("  manifest: \"meshSource\": \"%s\", \"meshUp\": \"y\"\n",
                ec ? outPath.c_str() : rel.generic_string().c_str());
    return 0;
}
