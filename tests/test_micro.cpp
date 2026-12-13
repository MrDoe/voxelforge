// Micro-voxel field + SVO tests.
//
// The micro subsystem (a high-detail object on its own fine lattice, rendered
// as a SEPARATE SVO world) had NO automated coverage, and that is how a whole
// class of bugs shipped: the field's byte encoding was a whole-voxel
// truncation, which the world bake can afford (its raymarcher is a DDA that
// tests the byte's SIGN) but a sphere tracer cannot (it needs a real
// distance), so the field was flat zero across the surface and the material
// lookup read air cells - the vase rendered black.
//
// These tests pin the parts that actually bit:
//   * the SDF's sign convention and its half-cell offset,
//   * the EIGHTH-VOXEL quantisation (the exact distances, not a truncation),
//   * the margin that keeps the object off the grid's boundary,
//   * the DENSE field matching the CPU field cell for cell,
//   * the brick packing carrying the same distances,
//   * a CPU replica of the shader's trace finding the object's SURFACE (and
//     not the world's bounding box),
//   * the material lookup landing on the SOLID cell, not on air filler.
#include "voxel/fur_cards.hpp"
#include "voxel/glb_mesh.hpp"
#include "voxel/micro_behaviour.hpp"
#include "voxel/micro_clip.hpp"
#include "voxel/micro_field.hpp"
#include "voxel/micro_mesh.hpp"
#include "voxel/micro_svo.hpp"
#include "voxel/surfelize.hpp"
#include "voxel/worldfile.hpp"

#include <doctest/doctest.h>

#include <array>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace vf::voxel;
using namespace glm;

namespace {

// A solid cube occupying cells [0, 2*half] on each axis, on a 5 mm lattice.
// It is anchored at the layer's ORIGIN so the object's first cell lands on
// field index kMicroMarginCells and the object's near surface sits exactly on
// the world offset - which makes every expectation below a plain number.
WorldFileData cubeLayer(int half, float voxel, uint8_t material = 20)
{
    WorldFileData d;
    const int side = 2 * half + 1;
    d.meta.worldSize = float(side) * voxel;
    d.meta.voxelSize = voxel;
    d.meta.waterLevel = -0.9f;
    d.meta.gridN = 1;
    d.meta.brickN = 8;
    for (int z = 0; z < side; ++z)
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) {
                VoxelRecord v;
                v.x = uint16_t(x);
                v.y = uint16_t(y);
                v.z = uint16_t(z);
                v.r = 188;
                v.g = 179;
                v.b = 164;
                v.a = 255;
                v.materialId = material;
                d.voxels.push_back(v);
            }
    return d;
}

// The signed distance the shader reads back out of a byte: eighth-voxels.
float decodeByte(uint8_t raw, float voxel)
{
    int r = int(raw);
    if (r >= 128)
        r -= 256;
    return float(r) * voxel / float(kMicroSdfQuantum);
}

// --- a CPU replica of the shader's field sampling and trace -----------------
// This mirrors micro_overlay.comp. It is the same code the GPU runs, in a form
// a unit test can call: the bug it exists to catch (the trace converging on
// the world's bounding box instead of the object) is only observable end to
// end.

struct FieldWorld {
    const MicroWorld* w = nullptr;
    ivec3 dim { 0 };
    uint off = 0;

    float cell(ivec3 c) const
    {
        c = glm::clamp(c, ivec3(0), dim - ivec3(1));
        const size_t i = off + size_t((c.z * dim.y + c.y) * dim.x + c.x);
        return decodeByte(w->field[i], w->voxel);
    }

    // The same sample, but with the stencil CLAMPED TO ITS OWN 8-CELL BRICK -
    // which is what reading the field out of the bricks forces, because a
    // brick can only be indexed inside itself. Used as a negative control.
    float mapBrickClamped(vec3 p) const
    {
        const vec3 wmin = w->worldMin;
        const vec3 wsize = w->worldMax - wmin;
        const vec3 rp = p - wmin;
        if (rp.x < 0 || rp.y < 0 || rp.z < 0 || rp.x >= wsize.x || rp.y >= wsize.y ||
            rp.z >= wsize.z) {
            const vec3 q = glm::max(wmin - p, p - (wmin + wsize));
            return std::max(glm::length(glm::max(q, vec3(0.0f))) +
                                std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f),
                            1e-4f);
        }
        const vec3 g = rp / w->voxel - 0.5f;
        const ivec3 i0 = ivec3(glm::floor(g));
        const vec3 f = g - vec3(i0);
        // The brick the sample lands in, and the clamp to it.
        const ivec3 b0 = (i0 / 8) * 8;
        auto clamped = [&](ivec3 c) {
            return glm::clamp(c, b0, b0 + ivec3(7));
        };
        const float s000 = cell(clamped(i0 + ivec3(0, 0, 0)));
        const float s100 = cell(clamped(i0 + ivec3(1, 0, 0)));
        const float s010 = cell(clamped(i0 + ivec3(0, 1, 0)));
        const float s110 = cell(clamped(i0 + ivec3(1, 1, 0)));
        const float s001 = cell(clamped(i0 + ivec3(0, 0, 1)));
        const float s101 = cell(clamped(i0 + ivec3(1, 0, 1)));
        const float s011 = cell(clamped(i0 + ivec3(0, 1, 1)));
        const float s111 = cell(clamped(i0 + ivec3(1, 1, 1)));
        const float c00 = s000 + (s100 - s000) * f.x;
        const float c10 = s010 + (s110 - s010) * f.x;
        const float c01 = s001 + (s101 - s001) * f.x;
        const float c11 = s011 + (s111 - s011) * f.x;
        const float c0 = c00 + (c10 - c00) * f.y;
        const float c1 = c01 + (c11 - c01) * f.y;
        return c0 + (c1 - c0) * f.z;
    }

    // The shader's trilinear sample of the dense field.
    float map(vec3 p) const
    {
        const vec3 wmin = w->worldMin;
        const vec3 wsize = w->worldMax - wmin;
        const vec3 rp = p - wmin;
        if (rp.x < 0 || rp.y < 0 || rp.z < 0 || rp.x >= wsize.x || rp.y >= wsize.y ||
            rp.z >= wsize.z) {
            const vec3 q = glm::max(wmin - p, p - (wmin + wsize));
            return std::max(glm::length(glm::max(q, vec3(0.0f))) +
                                std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f),
                            1e-4f);
        }
        const vec3 g = rp / w->voxel - 0.5f;
        const ivec3 i0 = ivec3(glm::floor(g));
        const vec3 f = g - vec3(i0);
        const float s000 = cell(i0 + ivec3(0, 0, 0));
        const float s100 = cell(i0 + ivec3(1, 0, 0));
        const float s010 = cell(i0 + ivec3(0, 1, 0));
        const float s110 = cell(i0 + ivec3(1, 1, 0));
        const float s001 = cell(i0 + ivec3(0, 0, 1));
        const float s101 = cell(i0 + ivec3(1, 0, 1));
        const float s011 = cell(i0 + ivec3(0, 1, 1));
        const float s111 = cell(i0 + ivec3(1, 1, 1));
        const float c00 = s000 + (s100 - s000) * f.x;
        const float c10 = s010 + (s110 - s010) * f.x;
        const float c01 = s001 + (s101 - s001) * f.x;
        const float c11 = s011 + (s111 - s011) * f.x;
        const float c0 = c00 + (c10 - c00) * f.y;
        const float c1 = c01 + (c11 - c01) * f.y;
        return c0 + (c1 - c0) * f.z;
    }

    // The shader's microTrace: sphere-trace, then bisect to the crossing.
    bool trace(vec3 ro, vec3 rd, float tMax, float& tHit) const
    {
        tHit = 0.0f;
        if (map(ro) < 0.0f)
            return false;
        const float kMaxStep = 0.25f;
        const float minStep = 0.25f * w->voxel;
        float t = 1e-5f, prevT = t;
        for (int i = 0; i < 512; ++i) {
            if (t > tMax)
                return false;
            const float d = map(ro + rd * t);
            if (d < 0.0f) {
                float lo = prevT, hi = t;
                for (int b = 0; b < 16; ++b) {
                    const float mid = 0.5f * (lo + hi);
                    if (map(ro + rd * mid) > 0.0f)
                        lo = mid;
                    else
                        hi = mid;
                }
                tHit = hi;
                return true;
            }
            prevT = t;
            t += std::clamp(d * 0.85f, minStep, kMaxStep);
        }
        return false;
    }
};

} // namespace

TEST_CASE("micro field: the surface sits half a voxel out, with the right sign")
{
    const float vox = 0.005f;
    WorldFileData d = cubeLayer(3, vox);
    MicroField f;
    std::string err;
    REQUIRE(buildMicroField(d.voxels, d.meta, f, &err));
    REQUIRE(err.empty());

    const int m = kMicroMarginCells;
    // The outermost solid cell is half a voxel inside the surface.
    const size_t corner = f.idx(m, m, m);
    REQUIRE(f.solid[corner] == 1);
    CHECK(f.sdf[corner] == doctest::Approx(-0.5f * vox));

    // The cell just outside it is half a voxel outside the surface.
    const size_t outside = f.idx(m - 1, m, m);
    REQUIRE(f.solid[outside] == 0);
    CHECK(f.sdf[outside] == doctest::Approx(+0.5f * vox));

    // Two cells out is one and a half voxels.
    CHECK(f.sdf[f.idx(m - 2, m, m)] == doctest::Approx(+1.5f * vox));

    // One cell in, but still on the object's EDGE (y and z are the object's
    // minimum), so the nearest air is one step away: the depth is still half a
    // voxel.
    REQUIRE(f.solid[f.idx(m + 1, m, m)] == 1);
    CHECK(f.sdf[f.idx(m + 1, m, m)] == doctest::Approx(-0.5f * vox));

    // The cell diagonally in from the corner is the INTERIOR's first layer:
    // two steps from the nearest air, so a voxel and a half inside.
    REQUIRE(f.solid[f.idx(m + 1, m + 1, m + 1)] == 1);
    CHECK(f.sdf[f.idx(m + 1, m + 1, m + 1)] == doctest::Approx(-1.5f * vox));
}

TEST_CASE("micro world: the dense field matches the CPU field cell for cell")
{
    const float vox = 0.005f;
    WorldFileData d = cubeLayer(3, vox);
    MicroField f;
    std::string err;
    REQUIRE(buildMicroField(d.voxels, d.meta, f, &err));

    MicroWorld w;
    synthesizeMicroSvo(f, glm::vec3(3.0f, 1.0f, 5.0f), w);
    REQUIRE(w.field.size() == f.size3());
    for (size_t i = 0; i < f.size3(); ++i) {
        const int raw = int(std::lround(f.sdf[i] * kMicroSdfQuantum / vox));
        CHECK(decodeByte(w.field[i], vox) ==
              doctest::Approx(float(raw) * vox / float(kMicroSdfQuantum)));
    }
    // The world is placed where it was asked to be, margin included.
    CHECK(w.worldMin.x == doctest::Approx(3.0f - float(kMicroMarginCells) * vox));
}

TEST_CASE("micro world: the trace finds the OBJECT's surface, not the box's face")
{
    // The bug this pins: outside the world's AABB the shader falls back to the
    // distance to the box, which is ZERO on the box face. A trace that treats
    // "within eps of the surface" as a hit therefore stops on the BOX and the
    // object renders as its own bounding box - a flat slab, with the material
    // lookup landing on air. The hit must be the object's own surface.
    const float vox = 0.005f;
    const int half = 3;
    WorldFileData d = cubeLayer(half, vox);
    MicroField f;
    std::string err;
    REQUIRE(buildMicroField(d.voxels, d.meta, f, &err));

    MicroWorld w;
    synthesizeMicroSvo(f, glm::vec3(10.0f, 10.0f, 10.0f), w);
    FieldWorld fw;
    fw.w = &w;
    fw.dim = w.fieldDim;
    fw.off = 0;

    // The cube is anchored at the layer origin and is 2*half+1 cells wide, so
    // it spans [offset, offset + (2*half+1)*voxel] and the ray (coming from
    // +x) meets its FAR face first. The field's zero crossing is exactly on
    // that face: the SDF puts the surface half a voxel outside the outermost
    // solid cell's centre, i.e. on the cell's outer face.
    const float farFace = 10.0f + float(2 * half + 1) * vox;
    const float centre = 10.0f + float(half) * vox;

    // Look at the cube from +x, level with its centre.
    const vec3 ro(centre + 0.30f, centre, centre);
    const vec3 rd(-1.0f, 0.0f, 0.0f);
    float tHit = 0.0f;
    REQUIRE(fw.trace(ro, rd, 2.0f, tHit));
    const vec3 hit = ro + rd * tHit;
    // The hit is the cube's surface, NOT the AABB's face. The AABB's near face
    // is the margin (4 cells) further out, and a trace that stopped there
    // would be off by a whole margin.
    CHECK(std::abs(hit.x - farFace) < 0.25f * vox);
    CHECK(hit.x < w.worldMax.x - 2.0f * vox);
    // ... and the cell it lands in is solid.
    const ivec3 c = ivec3(glm::floor((hit - w.worldMin) / vox));
    CHECK(f.solid[f.idx(c.x, c.y, c.z)] == 1);
}

// ---------------------------------------------------------------------------
// The FUR CARDS.
//
// The fur is a translucent layer of hair cards over a micro object, and the
// three things that can go wrong are all silent: a coat that grows on an
// object that has no fur material, cards whose roots float off the surface
// (the coat then hangs in the air), and cards that differ between two builds
// of the same object (the same scene would render differently from one run
// to the next).
// ---------------------------------------------------------------------------

// The MESH ACTOR's vertex lane. This is a cross-language contract - the CPU
// writer below and TWO shaders (micro_mesh.vert decodes it, micro_mesh.frag
// reads the material) - so a drift has to be caught here, not by looking at a
// grey alpaca. Byte order: bone+1, material (255 = "look it up"), AO, reserved.
TEST_CASE("micro mesh: the packed vertex lane")
{
    CHECK(meshVertexWord(-1, 255, 255) == 0x00FFFF00u);
    CHECK(meshVertexWord(0, 0, 0) == 0x00000001u);
    CHECK(meshVertexWord(8, 21, 128) == ((128u << 16) | (21u << 8) | 9u));
    // A bone index past 254 must saturate the byte, never wrap into "unskinned"
    // or into the material byte.
    CHECK((meshVertexWord(300, 0, 0) & 0xFFu) == 255u);

    // A mesh whose appearance pass has not run still uploads a VALID record:
    // unskinned and "look it up in the field" - never material 0, which would
    // shade the whole body as rock.
    MicroMesh mesh;
    mesh.rest.push_back(glm::vec3(0.1f, 0.2f, 0.3f));
    const glm::vec4 rec = meshVertexRecord(mesh, 0, glm::vec3(1.f, 2.f, 3.f));
    CHECK(rec.x == doctest::Approx(1.1f));
    CHECK(rec.y == doctest::Approx(2.2f));
    CHECK(rec.z == doctest::Approx(3.3f));
    const uint32_t bits = glm::floatBitsToUint(rec.w);
    CHECK((bits & 0xFFu) == 0u);
    CHECK(((bits >> 8) & 0xFFu) == 255u);
}

// ---- winding -----------------------------------------------------------
//
// The mesh raster pass writes its G-buffer from the FRAGMENT stage with
// `imageStore`, so a pixel covered TWICE (the near and the far wall of a closed
// shell) has two racing writers and the frame differs run to run. Culling
// removes the second writer, and culling is only correct if the winding is
// consistent and outward. The shipped alpaca arrived with 26.1 % of its shared
// edges traversed the same way by both neighbours, i.e. a quarter of the body
// faced inward - and the loader did not care, so this is the pin.
namespace {

// A unit cube at the origin, 12 triangles, CCW seen from OUTSIDE.
std::vector<MeshTri> unitCube()
{
    const glm::vec3 p[8] = {
        { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 },
        { 0, 0, 1 }, { 1, 0, 1 }, { 1, 1, 1 }, { 0, 1, 1 },
    };
    // corner index triples per face, in an order whose cross product is the
    // OUTWARD normal (checked by the assertions below, not by eye).
    const int f[12][3] = {
        { 0, 3, 2 }, { 0, 2, 1 }, // z = 0
        { 4, 5, 6 }, { 4, 6, 7 }, // z = 1
        { 0, 4, 7 }, { 0, 7, 3 }, // x = 0
        { 1, 2, 6 }, { 1, 6, 5 }, // x = 1
        { 0, 1, 5 }, { 0, 5, 4 }, // y = 0
        { 3, 7, 6 }, { 3, 6, 2 }, // y = 1
    };
    std::vector<MeshTri> tris(12);
    for (int t = 0; t < 12; ++t)
        for (int k = 0; k < 3; ++k)
            tris[size_t(t)].v[k] = p[f[t][k]];
    return tris;
}

double signedVolume(const std::vector<MeshTri>& tris)
{
    double v = 0.0;
    for (const MeshTri& t : tris)
        v += double(glm::dot(t.v[0], glm::cross(t.v[1], t.v[2]))) / 6.0;
    return v;
}

// Distance of each triangle's plane from the centre, measured along its own
// normal: positive for every face of an outward-wound convex solid.
float minOutwardDot(const std::vector<MeshTri>& tris)
{
    const glm::vec3 c(0.5f, 0.5f, 0.5f);
    float worst = std::numeric_limits<float>::max();
    for (const MeshTri& t : tris) {
        const glm::vec3 n = glm::cross(t.v[1] - t.v[0], t.v[2] - t.v[0]);
        const glm::vec3 mid = (t.v[0] + t.v[1] + t.v[2]) / 3.f;
        worst = std::min(worst, glm::dot(glm::normalize(n), mid - c));
    }
    return worst;
}

} // namespace

TEST_CASE("micro mesh: the winding is made consistent and OUTWARD")
{
    std::vector<MeshTri> tris = unitCube();
    // A clean cube is the control: the pass must not touch it.
    {
        MeshWindingStats s;
        CHECK(orientMeshWinding(tris, &s));
        CHECK(s.sameDirectionEdges == 0);
        CHECK(s.flipped == 0);
        CHECK(s.consistent);
        CHECK(s.outward);
        CHECK(s.closed);
        CHECK(s.components == 1);
        CHECK(signedVolume(tris) == doctest::Approx(1.0).epsilon(1e-4));
        CHECK(minOutwardDot(tris) == doctest::Approx(0.5f).epsilon(1e-3));
    }

    // Now invert a third of the faces, the way the shipped STL is broken.
    std::vector<MeshTri> broken = unitCube();
    for (int t : { 1, 4, 7, 10 })
        std::swap(broken[size_t(t)].v[1], broken[size_t(t)].v[2]);
    CHECK(signedVolume(broken) != doctest::Approx(1.0).epsilon(1e-3));

    MeshWindingStats s;
    REQUIRE(orientMeshWinding(broken, &s));
    CHECK(s.sameDirectionEdges > 0);        // the defect WAS there
    CHECK(s.sameDirectionEdgesAfter == 0);  // and is gone
    CHECK(s.flipped > 0);
    CHECK(s.consistent);
    CHECK(s.closed);
    CHECK(s.nonManifoldEdges == 0);
    CHECK(signedVolume(broken) == doctest::Approx(1.0).epsilon(1e-4));
    CHECK(minOutwardDot(broken) == doctest::Approx(0.5f).epsilon(1e-3));

    // Idempotent: a second pass has nothing left to do. A pass that keeps
    // flipping would re-aim every face normal the AO pass samples along.
    MeshWindingStats again;
    CHECK(orientMeshWinding(broken, &again));
    CHECK(again.flipped == 0);
    CHECK(again.sameDirectionEdges == 0);
}

// ---- the skinning weight kernel ----------------------------------------
//
// THE one skinning rule: `poseMicroMesh`, the fur-card build, the deformer's
// dirty set and the shader's `microBoneWeights` all read this kernel, so the
// body and the coat cannot be bound to different bones for the same surface
// point. Three properties have to hold or the animal tears again:
//
//   1. the weights SUM to 1 at every point, so the blend is an average and not
//      a shrink;
//   2. the weight is CONTINUOUS at the band's edge, so no crease forms where a
//      bone enters or leaves the blend;
//   3. past `kMicroWeightReach * radius` a bone contributes NOTHING and the
//      nearest bone carries the point rigidly - which is what keeps a hoof
//      moving 0.0 mm when the spine bends.
TEST_CASE("micro rig: the weight kernel sums to 1, is smooth, and is rigid past its reach")
{
    auto bone = [](glm::vec3 a, glm::vec3 b, float r, BoneRole role) {
        MicroBone B;
        B.a = a;
        B.b = b;
        B.radius = r;
        B.role = role;
        return B;
    };
    auto rig = [&](std::vector<MicroBone> bs) {
        MicroRig R;
        R.bones = std::move(bs);
        return R;
    };

    // A spine at the origin plus one leg hanging off its far end.
    const MicroRig R = rig({
        bone({ -0.30f, 0.f, 0.f }, { 0.30f, 0.f, 0.f }, 0.10f, BoneRole::Spine),
        bone({ 0.25f, -0.02f, 0.f }, { 0.25f, -0.45f, 0.f }, 0.06f, BoneRole::Leg),
    });

    // (1) normalized everywhere, including points no bone reaches.
    for (float x = -0.6f; x <= 0.6001f; x += 0.05f) {
        for (float y = -0.6f; y <= 0.3001f; y += 0.05f) {
            const BoneInfluences inf = R.boneInfluences({ x, y, 0.f });
            REQUIRE(inf.count >= 1);
            REQUIRE(inf.count <= kMicroMaxInfluences);
            float sum = 0.f;
            for (int i = 0; i < inf.count; ++i)
                sum += inf.weight[i];
            CHECK(sum == doctest::Approx(1.0f).epsilon(1e-4));
            // Descending, so bone[0] really is the dominant bone.
            for (int i = 1; i < inf.count; ++i)
                CHECK(inf.weight[i - 1] >= inf.weight[i]);
            for (int i = 0; i < inf.count; ++i) {
                CHECK(inf.bone[i] >= 0);
                CHECK(inf.bone[i] < int(R.bones.size()));
                CHECK(inf.weight[i] >= 0.f);
            }
            // `boneAt` is defined as the head of that list, never a re-derivation.
            CHECK(R.boneAt({ x, y, 0.f }) == inf.bone[0]);
        }
    }

    // (2) rigid on one bone where nothing else reaches.
    {
        // The hoof: on the leg's axis, 0.45 m below the spine, outside its band.
        const BoneInfluences hoof = R.boneInfluences({ 0.25f, -0.45f, 0.f });
        CHECK(hoof.count == 1);
        CHECK(hoof.bone[0] == 1);
        CHECK(hoof.weight[0] == doctest::Approx(1.0f));
        // Mid-spine: on the spine's axis, outside the leg's band.
        const BoneInfluences back = R.boneInfluences({ 0.f, 0.f, 0.f });
        CHECK(back.count == 1);
        CHECK(back.bone[0] == 0);
    }

    // (3) THE TEAR FIX: at the shoulder both bones must contribute. A single
    // dominant bone there is exactly the hard crease the kernel replaced.
    {
        const BoneInfluences sh = R.boneInfluences({ 0.25f, 0.10f, 0.f });
        CHECK(sh.count >= 2);
        CHECK(sh.weight[0] > 0.05f);
        CHECK(sh.weight[1] > 0.05f);
        CHECK(sh.weight[0] < 0.95f); // it is a BLEND, not a rigid attachment
    }

    // (4) the band edge is smooth. This has to be measured with TWO bones: the
    // weights are NORMALIZED, so a lone contributing bone always comes back
    // with weight 1 however small its raw kernel value is - which is exactly
    // what makes the weights a partition of unity and what an earlier version
    // of this check got wrong. The real property is that a bone's normalized
    // share goes to zero CONTINUOUSLY as it leaves its band, with the other
    // bone taking over.
    {
        const MicroRig two = rig({
            bone({ 0.f, 0.f, 0.f }, { 0.4f, 0.f, 0.f }, 0.05f, BoneRole::Spine),
            bone({ 0.f, 0.30f, 0.f }, { 0.4f, 0.30f, 0.f }, 0.05f, BoneRole::Neck),
        });
        const float reach = kMicroWeightReach * 0.05f;
        // On the spine's axis the neck is outside its band: A owns the point.
        const BoneInfluences onAxis = two.boneInfluences({ 0.2f, 0.f, 0.f });
        REQUIRE(onAxis.count == 1);
        CHECK(onAxis.bone[0] == 0);
        CHECK(onAxis.weight[0] == doctest::Approx(1.0f));

        // Walk out of the spine's band. ITS share must fall monotonically to
        // (near) nothing, never step. The list is sorted by weight, so once the
        // neck overtakes it the spine is no longer slot 0 - follow the bone id,
        // not the index. The range starts where the neck's band begins reaching,
        // so both contribute throughout and the rigid fallback cannot mask the
        // shape of the decay.
        float prev = 2.f;
        for (float y = 0.13f; y <= 0.174f; y += 0.004f) {
            const BoneInfluences inf = two.boneInfluences({ 0.2f, y, 0.f });
            REQUIRE(inf.count == 2); // both reach here, so no fallback can mask it
            int si = -1;
            for (int i = 0; i < inf.count; ++i)
                if (inf.bone[i] == 0)
                    si = i;
            REQUIRE(si >= 0);
            CHECK(inf.weight[si] <= prev);
            CHECK(inf.weight[0] + inf.weight[1]
                  == doctest::Approx(1.0f).epsilon(1e-4));
            prev = inf.weight[si];
        }
        const BoneInfluences atEdge =
            two.boneInfluences({ 0.2f, 0.999f * reach, 0.f });
        // The neck has taken over and the spine's share is smooth at the edge.
        CHECK(atEdge.bone[0] == 1);
        CHECK(atEdge.weight[0] > 0.99f);
        CHECK(atEdge.weight[1] < 1e-4f);
    }

    // (5) past every band the nearest bone carries the point RIGIDLY, which is
    // what keeps a hoof at 0.0 mm while the spine bends.
    {
        const MicroRig one = rig({ bone({ 0.f, 0.f, 0.f }, { 0.4f, 0.f, 0.f },
                                        0.05f, BoneRole::Spine) });
        const float reach = kMicroWeightReach * 0.05f;
        const BoneInfluences outside = one.boneInfluences({ 0.2f, 1.001f * reach, 0.f });
        CHECK(outside.count == 1);
        CHECK(outside.weight[0] == doctest::Approx(1.0f));
    }

    // (6) a rig with no bones is inert, not a crash.
    {
        const MicroRig empty;
        const BoneInfluences inf = empty.boneInfluences({ 0.f, 0.f, 0.f });
        CHECK(inf.count == 0);
        CHECK(empty.boneAt({ 0.f, 0.f, 0.f }) == -1);
    }
}

namespace {

// The isle sheep's derived rig (13 bones: spine, four legs split at the knee
// and hock, a neck chain of three, the tail), as the derivation gives it,
// legs down their middle.
vf::voxel::MicroRig isleSheepRig()
{
    using namespace vf::voxel;
    MicroRig r;
    r.center = { 0.247f, 0.472f, 0.577f };
    r.up = { 0, 1, 0 };
    r.forward = { 0, 0, 1 };
    const float B[13][10] = {
        { 0.247f, 0.472f, 0.262f, 0.247f, 0.472f, 0.892f, 0, -1, -1, 0.15f },
        { 0.172f, 0.397f, 0.352f, 0.128f, 0.234f, 0.296f, 1, 0, 0, 0.099f },
        { 0.412f, 0.397f, 0.352f, 0.368f, 0.234f, 0.296f, 1, 1, 0, 0.109f },
        { 0.172f, 0.397f, 0.772f, 0.12f, 0.202f, 0.712f, 1, 2, 0, 0.069f },
        { 0.412f, 0.397f, 0.772f, 0.33f, 0.202f, 0.712f, 1, 3, 0, 0.063f },
        { 0.247f, 0.472f, 0.892f, 0.245f, 0.577f, 0.977f, 4, -1, 0, 0.15f },
        { 0.245f, 0.577f, 0.977f, 0.242f, 0.683f, 1.062f, 4, -1, 5, 0.15f },
        { 0.242f, 0.683f, 1.062f, 0.24f, 0.788f, 1.147f, 2, -1, 6, 0.14f },
        { 0.247f, 0.472f, 0.262f, 0.24f, 0.382f, 0.007f, 3, -1, 0, 0.134f },
        { 0.128f, 0.234f, 0.296f, 0.067f, 0.007f, 0.218f, 6, 0, 1, 0.041f },
        { 0.368f, 0.234f, 0.296f, 0.308f, 0.007f, 0.218f, 6, 1, 2, 0.043f },
        { 0.12f, 0.202f, 0.712f, 0.067f, 0.007f, 0.652f, 6, 2, 3, 0.048f },
        { 0.33f, 0.202f, 0.712f, 0.247f, 0.007f, 0.652f, 6, 3, 4, 0.081f },
    };
    float B2[13][10];
    std::memcpy(B2, B, sizeof(B));
    for (int leg = 1; leg <= 4; ++leg) { // the legs run down their middle (rig v7)
        const int lo = leg + 8;
        const float cx = 0.5f * (B[leg][0] + B[lo][3]), cz = 0.5f * (B[leg][2] + B[lo][5]);
        B2[leg][0] = B2[leg][3] = B2[lo][0] = B2[lo][3] = cx;
        B2[leg][2] = B2[leg][5] = B2[lo][2] = B2[lo][5] = cz;
    }
    for (const auto& b : B2) {
        MicroBone m;
        m.a = { b[0], b[1], b[2] };
        m.b = { b[3], b[4], b[5] };
        m.role = BoneRole(int(b[6]));
        m.legIndex = int(b[7]);
        m.parent = int(b[8]);
        m.radius = b[9];
        r.bones.push_back(m);
    }
    r.legCount = 4;
    return r;
}

// A synthetic quadruped: one spine bone plus four legs at the AABB corners
// (front = +Z, the rig's forward; side = +X). The gait reads the leg's own
// position, so this is enough to pin the beat order and the sweep.
vf::voxel::MicroRig testQuadRig()
{
    using namespace vf::voxel;
    MicroRig r;
    r.center = glm::vec3(0.f);
    r.up = glm::vec3(0.f, 1.f, 0.f);
    r.forward = glm::vec3(0.f, 0.f, 1.f);
    r.length = 1.f;
    MicroBone spine;
    spine.a = { 0.f, 0.f, -0.5f };
    spine.b = { 0.f, 0.f, 0.5f };
    spine.role = BoneRole::Spine;
    spine.radius = 0.2f;
    r.bones.push_back(spine);
    for (float z : { -0.3f, 0.3f })
        for (float x : { -0.2f, 0.2f }) {
            MicroBone leg;
            leg.a = { x, 0.f, z };
            leg.b = { x, -0.4f, z };
            leg.role = BoneRole::Leg;
            leg.radius = 0.08f;
            leg.parent = 0;
            r.bones.push_back(leg);
        }
    r.legCount = 4;
    return r;
}

// The signed rotation a bone applies about the rig's side axis (+X for the
// test rig). axisRotation(X, a) puts cos in column 1 row 1 and sin in column
// 1 row 2, so atan2 recovers the sign that `acos` would lose.
float boneAngleX(const glm::mat3& R)
{
    return std::atan2(R[1][2], R[1][1]);
}

} // namespace

TEST_CASE("micro behaviour: the four hooves take four beats and the stance "
          "sweep is monotone")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.rig = testQuadRig();
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    b.legMotion = 1.f; // under way (update() eases it in)

    // (1) All four legs do not share a phase: at gait 0 the beats are 0, 1/4,
    // 1/2, 3/4, so their local angles span a wide range and no two are
    // exactly equal (a pace/trot would pair them).
    b.gait = 0.f;
    b.animateBones();
    float lo = 1e9f, hi = -1e9f;
    for (size_t i = 1; i < b.rig.bones.size(); ++i) {
        const float a = boneAngleX(b.boneRot[i]);
        lo = std::min(lo, a);
        hi = std::max(hi, a);
    }
    CHECK(hi - lo > 0.15f); // four distinct beats, not one shared swing

    // (2) STANCE: the leg's angle advances monotonically from -A to +A while
    // the body covers the stride, i.e. the hoof sweeps backwards at constant
    // speed and stays planted. The leg with beat 0 is the back-left one
    // (constructed second: z=-0.3, x=+0.2).
    const size_t leg = 2;
    float prev = -1e9f;
    bool increasing = true;
    for (int k = 0; k <= 10; ++k) {
        const float u = 0.05f + 0.05f * float(k); // 0.05 .. 0.60 (inside stance)
        b.gait = u * 6.28318531f;
        b.animateBones();
        const float a = boneAngleX(b.boneRot[leg]);
        if (a < prev - 1e-4f)
            increasing = false;
        prev = a;
    }
    CHECK(increasing);
    // (3) SWING: the return is fast and monotone the other way.
    prev = 1e9f;
    bool decreasing = true;
    for (int k = 0; k <= 6; ++k) {
        const float u = 0.70f + 0.045f * float(k); // 0.70 .. 0.97 (inside swing)
        b.gait = u * 6.28318531f;
        b.animateBones();
        const float a = boneAngleX(b.boneRot[leg]);
        if (a > prev + 1e-4f)
            decreasing = false;
        prev = a;
    }
    CHECK(decreasing);

    // (4) A longer stride asks for a larger sweep (up to the clamp), so the
    // planted foot matches the distance actually travelled.
    auto sweepFor = [](float stride) {
        MicroBehaviour c;
        c.configure("grazer 0.2 2 " + std::to_string(stride));
        c.rig = testQuadRig();
        c.reset(glm::vec3(0.f), 0.f);
        c.command = MicroBehaviour::Command::Walk;
        c.legMotion = 1.f;
        c.gait = 0.35f * 6.28318531f;
        c.animateBones();
        return std::abs(boneAngleX(c.boneRot[2]));
    };
    CHECK(sweepFor(0.8f) > sweepFor(0.3f) + 1e-3f);
}

TEST_CASE("micro behaviour: a grazer holds its head down far longer than it walks")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.reset(glm::vec3(0.f), 3.7f);
    b.command = MicroBehaviour::Command::Auto;

    float t = 0.f;
    while (t < 30.f && b.state == MicroBehaviour::State::Walk) {
        b.update(1.f / 60.f);
        t += 1.f / 60.f;
    }
    REQUIRE(b.state == MicroBehaviour::State::Graze);
    CHECK(t <= 11.1f); // the walk phase is 5-11 s
    // The new graze is a long one: 12-20 s, not the old 3-8 s.
    CHECK(b.grazeSeconds() >= 12.f);
    CHECK(b.grazeSeconds() <= 20.f);

    float held = 0.f;
    float maxBlend = 0.f;
    while (held < 30.f && b.state == MicroBehaviour::State::Graze) {
        b.update(1.f / 60.f);
        held += 1.f / 60.f;
        maxBlend = std::max(maxBlend, b.grazeBlend());
    }
    CHECK(b.state == MicroBehaviour::State::Walk);
    CHECK(held >= 11.9f);
    CHECK(held <= 20.2f);
    CHECK(maxBlend > 0.9f); // it really does put its head down
}

TEST_CASE("micro behaviour: a conversation holds a walker still and turns it "
          "to the speaker, clip stance included")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.rig = testQuadRig();
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    b.heading = 0.f;
    for (int i = 0; i < 30; ++i)
        b.update(1.f / 60.f);
    const glm::vec3 before = b.offset;
    REQUIRE(glm::length(before) > 1e-3f); // it was under way

    // The speaker is at -Z: talk holds it in place and turns the WHOLE body
    // (a head-only turn would leave a seated actor facing the sea).
    for (int i = 0; i < 40; ++i) {
        b.converse(glm::vec2(0.f, -1.f));
        b.update(1.f / 60.f);
    }
    CHECK(b.state == MicroBehaviour::State::Graze);
    // 40 frames = 0.67 s at the 1.05 rad/s body rate: it is well round the
    // turn without having arrived.
    CHECK(b.heading > 0.25f);
    // It stays where it stood (the step is zero in the Graze stance).
    CHECK(glm::length(b.offset - before) < 0.02f);
    // And the hold expires on its own.
    for (int i = 0; i < 40; ++i)
        b.update(1.f / 60.f);
    CHECK(b.talkLeft == 0.f);

    // A SEATED actor (a clip owns the stance) still turns to the speaker:
    // in clip mode the talk hold is the only turn authority there is.
    MicroClip sit;
    sit.name = "sit";
    sit.loop = true;
    sit.clock = ClipClock::Time;
    sit.length = 1.f;
    b.startClip(&sit);
    b.heading = 0.f;
    b.hasHeadingTarget = false;
    b.yawVel = 0.f; // no carry-over turn from the walk above
    for (int i = 0; i < 60; ++i) {
        b.converse(glm::vec2(-1.f, 0.f));
        b.update(1.f / 60.f);
    }
    CHECK(b.clipActive); // the clip is still the stance...
    CHECK(std::abs(b.heading) > 0.5f); // ...but the body has turned
}

TEST_CASE("micro behaviour: a one-shot clip ends and hands the stance back "
          "to the gait")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.rig = testQuadRig();
    b.reset(glm::vec3(0.f), 0.f);

    MicroClip stand;
    stand.name = "stand";
    stand.loop = false;
    stand.clock = ClipClock::Time;
    stand.length = 0.25f;
    BoneTrack tr;
    tr.boneId = 1;
    tr.name = "leg";
    tr.keys.push_back({ 0.f, glm::vec3(-60.f, 0.f, 0.f), ClipEase::Linear });
    tr.keys.push_back({ 0.25f, glm::vec3(0.f), ClipEase::Linear });
    stand.tracks.push_back(tr);

    b.startClip(&stand);
    REQUIRE(b.clipActive);
    for (int i = 0; i < 10; ++i) // 10 frames = 0.17 s, still inside
        b.update(1.f / 60.f);
    CHECK(b.clipActive);
    CHECK_FALSE(b.clipReleased);
    for (int i = 0; i < 10; ++i) // past the length: it ENDS
        b.update(1.f / 60.f);
    CHECK_FALSE(b.clipActive);
    CHECK(b.clip == nullptr);
    CHECK(b.clipReleased);
    CHECK(b.state == MicroBehaviour::State::Walk); // up, and off it walks
}


TEST_CASE("micro behaviour: a turn banks the body and leads with the head")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.rig = testQuadRig();
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    b.heading = 0.f;
    b.headingTarget = 1.0f;
    b.hasHeadingTarget = true;
    // The turn is rate limited (2 rad/s), so give the lean/head smoothing a
    // moment to build. A single frame would only show a fraction.
    for (int i = 0; i < 15; ++i)
        b.update(1.f / 60.f);
    CHECK(std::abs(b.turnLean) > 1e-3f);   // the body leans into the corner
    CHECK(std::abs(b.headTurnCur) > 1e-3f); // and the head leads it
}

TEST_CASE("micro behaviour: an escape re-homes without moving the animal")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    b.offset = { 0.5f, 0.f, 0.5f };
    b.escapeValid = true;
    b.escapeTarget = { 1.5f, 0.f, 0.5f }; // 1 m out along +X
    for (int i = 0; i < 300 && b.escapeValid; ++i)
        b.update(1.f / 60.f);
    CHECK(b.escapeValid == false);
    // The animal STAYS where it walked: `offset` is the world transform, so
    // it must remain at the reached pose (resetting it would teleport the
    // animal back). Only the wander home follows it, so the pull cannot drag
    // it back into the shape.
    CHECK(b.offset.x == doctest::Approx(1.5f).epsilon(0.05));
    CHECK(b.offset.z == doctest::Approx(0.5f).epsilon(0.05));
    CHECK(glm::length(b.homeOffset - b.offset) < 0.01f);
}

TEST_CASE("micro behaviour: the gait bob never overwrites the ground clamp")
{
    // The App's ground clamp accumulates its correction in `offset.y`. The
    // gait bob is cosmetic and must NOT be assigned there: the old
    // `offset.y = bob` wiped the accumulated lift every frame, so a walker
    // authored above the terrain stayed floating (one frame's clamp step was
    // undone by the next update()).
    vf::voxel::MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.9"));
    b.reset(glm::vec3(0.f), 0.f);
    b.command = vf::voxel::MicroBehaviour::Command::Walk;
    b.offset.y = -0.25f; // a clamp correction that must survive the walk
    bool bobbed = false;
    for (int i = 0; i < 30; ++i) {
        b.update(1.0f / 60.f);
        CHECK(b.offset.y == doctest::Approx(-0.25f));
        CHECK(glm::length(b.bodyOffset) == doctest::Approx(0.f));
        CHECK(b.renderOffset().y == doctest::Approx(b.offset.y + b.gaitBob));
        bobbed = bobbed || std::abs(b.gaitBob) > 1e-5f;
    }
    CHECK(bobbed); // the bob is still part of the rendered pose
}

TEST_CASE("micro behaviour: on a slope the hooves plant on the slope, not above it")
{
    // The App feed + per-hoof clamp, simulated in-process (micro_objects.cpp):
    // a sheep on a tilted plane (0.25 rise per metre in x, 0.10 in z). With
    // groundAt + slope targets the body tilts onto the slope and every planted
    // hoof stands on ITS ground. The control arm (no feed) keeps the flat
    // rest plane: the per-hoof clamp can then only touch the highest hoof and
    // the downhill hooves hover by the slope's drop across the stance.
    using namespace vf::voxel;
    const auto ground = [](float x, float z) { return 0.25f * x + 0.10f * z; };
    const auto run = [&](bool feedSlope, float& worstStance, float& worstSink,
                         float& tilt) {
        MicroBehaviour b;
        REQUIRE(b.configure("grazer 0.18 2.5 0.5"));
        b.rig = isleSheepRig();
        b.pivot = glm::vec3(0.247f, 0.f, 0.577f);
        b.reset(glm::vec3(0.f), 1.7f);
        b.command = MicroBehaviour::Command::Walk;
        b.offset.y = 0.30f; // authored above the terrain, like the isle sheep
        if (feedSlope)
            b.groundAt = ground;
        // stance half-extents from the rest hoof tips, as the App measures them
        std::vector<glm::vec3> restTips, posedTips;
        REQUIRE(b.hoofTips(restTips, posedTips) == 4);
        float halfL = 0.f, halfW = 0.f;
        for (const glm::vec3& t : restTips) {
            const glm::vec3 d = t - b.rig.center;
            halfL = std::max(halfL, std::abs(d.z));
            halfW = std::max(halfW, std::abs(d.x));
        }
        worstStance = 0.f;
        worstSink = 0.f;
        tilt = 0.f;
        const int frames = 30 * 60;
        for (int fr = 0; fr < frames; ++fr) {
            if (feedSlope) {
                const float yaw = b.heading;
                const glm::vec3 fwdW(std::sin(yaw), 0.f, std::cos(yaw));
                const glm::vec3 sideW(std::cos(yaw), 0.f, -std::sin(yaw));
                const float cx = b.pivot.x + b.offset.x;
                const float cz = b.pivot.z + b.offset.z;
                const float gF = ground(cx + fwdW.x * halfL, cz + fwdW.z * halfL);
                const float gB = ground(cx - fwdW.x * halfL, cz - fwdW.z * halfL);
                const float gS = ground(cx + sideW.x * halfW, cz + sideW.z * halfW);
                const float gO = ground(cx - sideW.x * halfW, cz - sideW.z * halfW);
                b.slopePitchTarget =
                    std::clamp(-std::atan2(gF - gB, 2.f * halfL), -0.35f, 0.35f);
                b.slopeRollTarget =
                    std::clamp(std::atan2(gS - gO, 2.f * halfW), -0.35f, 0.35f);
            }
            b.update(1.f / 60.f);
            b.animateBones();
            // the per-hoof clamp (lo.y = 0: the rig rests on y=0, tips at 0.007)
            const int nh = b.hoofTips(restTips, posedTips);
            float deficit = -1e9f;
            std::vector<float> clears(size_t(nh), 0.f);
            std::vector<char> planted(size_t(nh), 0);
            for (int k = 0; k < nh; ++k) {
                const float skirt = restTips[size_t(k)].y;
                const glm::vec3 w =
                    b.rot * (posedTips[size_t(k)] - b.pivot) + b.pivot;
                const float g = ground(w.x + b.offset.x, w.z + b.offset.z);
                clears[size_t(k)] = (w.y - skirt + b.renderOffset().y) - g;
                deficit = std::max(deficit, 0.002f - clears[size_t(k)]);
                // which leg owns this tip: the LowerLeg's parent is the Leg
                planted[size_t(k)] = 0;
            }
            for (size_t k = 0; k < b.rig.bones.size(); ++k)
                if (b.rig.bones[k].role == BoneRole::LowerLeg && b.rig.bones[k].parent >= 0)
                    planted[k - 9] = b.feet[size_t(b.rig.bones[k].parent)].stance ? 1 : 0;
            b.offset.y += std::clamp(deficit, -0.02f, 0.03f);
            if (fr >= frames - 5 * 60) {
                tilt = std::max(tilt, std::hypot(b.slopePitch, b.slopeRoll));
                for (int k = 0; k < nh; ++k) {
                    const float c = clears[size_t(k)];
                    if (planted[size_t(k)])
                        worstStance = std::max(worstStance, std::abs(c));
                    worstSink = std::min(worstSink, c);
                }
            }
        }
    };
    float stance = 0.f, sink = 0.f, tilt = 0.f;
    run(true, stance, sink, tilt);
    MESSAGE("slope: worst planted-hoof error " << stance << " m, worst sink "
            << sink << " m, max tilt " << tilt << " rad");
    CHECK(stance < 0.03f);  // every planted hoof on its own ground
    CHECK(sink > -0.02f);   // no hoof (swinging included) buried
    CHECK(tilt > 0.15f);    // the body really laid itself onto the slope

    float cStance = 0.f, cSink = 0.f, cTilt = 0.f;
    run(false, cStance, cSink, cTilt);
    MESSAGE("flat control: worst planted-hoof error " << cStance << " m");
    CHECK(cStance > 0.07f); // the flat plane hovers downhill hooves: the test can tell
    CHECK(cTilt < 1e-6f);
}

TEST_CASE("micro behaviour: an animal turns round with weight - eased, slowly, and before it walks off")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    b.heading = 0.f;
    b.headingTarget = 3.0f; // nearly about face
    b.hasHeadingTarget = true;
    float lastRate = 0.f, peak = 0.f, biggestJump = 0.f;
    float t = 0.f, walked = 0.f;
    glm::vec3 was = b.offset;
    while (t < 8.f && b.hasHeadingTarget) {
        b.update(1.f / 60.f);
        t += 1.f / 60.f;
        peak = std::max(peak, std::abs(b.yawVel));
        biggestJump = std::max(biggestJump, std::abs(b.yawVel - lastRate));
        lastRate = b.yawVel;
        if (t < 1.5f)
            walked += glm::length(b.offset - was);
        was = b.offset;
    }
    CHECK_FALSE(b.hasHeadingTarget);                  // it got round
    CHECK(b.heading == doctest::Approx(3.0f).epsilon(0.02));
    CHECK(peak <= 1.1f);                              // never a spin
    CHECK(peak > 0.5f);                               // but a real turn
    CHECK(biggestJump <= 3.3f / 60.f + 1e-4f);        // the rate is eased, never jumps
    CHECK(t > 2.0f);                                  // a body that size takes its time
    // in the first second and a half it hardly leaves its place: 0.2 m/s would be 0.3 m
    CHECK(walked < 0.12f);
    CHECK(std::abs(b.yawTotal - 3.0f) < 0.1f);        // the yaw it went through is on record
}

TEST_CASE("micro behaviour: turning on the spot, the sheep steps round on short steps and no foot slides")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.18 2.5 0.5"));
    b.rig = isleSheepRig();
    b.pivot = glm::vec3(0.247f, 0.f, 0.577f);
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Graze; // it stays where it is
    b.heading = 0.f;
    b.headingTarget = 2.5f;
    b.hasHeadingTarget = true;
    b.update(1.f / 60.f);
    b.animateBones();
    glm::vec3 plant[4];
    bool was[4] = {};
    int landings = 0;
    float slip = 0.f;
    for (int fr = 0; fr < 5 * 60; ++fr) {
        b.update(1.f / 60.f);
        b.animateBones();
        for (int k = 0; k < 4; ++k) {
            const size_t i = size_t(9 + k);
            const glm::vec3 p = b.toWorld(b.boneRot[i] * b.rig.bones[i].b + b.boneXform[i]);
            const bool planted = b.feet[size_t(b.rig.bones[i].parent)].stance;
            if (planted && !was[k]) {
                plant[k] = p;
                ++landings;
            }
            if (planted) {
                const float sl = glm::length(glm::vec2(p.x - plant[k].x, p.z - plant[k].z));
                slip = std::max(slip, sl);
            }
            was[k] = planted;
        }
    }
    CHECK(std::abs(std::remainder(b.heading - 2.5f, 6.28318531f)) < 0.05f); // it came round
    CHECK(glm::length(glm::vec2(b.offset.x, b.offset.z)) < 1e-4f);         // on the spot
    CHECK(landings >= 6);  // stepping round, every leg more than once
    CHECK(slip < 0.01f);   // and a planted hoof stays planted
}

TEST_CASE("micro behaviour: a grazing animal steps its legs while it turns, and stands still otherwise")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.rig = testQuadRig();
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Graze;
    b.heading = 0.f;
    b.headingTarget = 2.5f;
    b.hasHeadingTarget = true;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 150; ++i) { // 2.5 s: in the middle of the turn
        b.update(1.f / 60.f);
        b.animateBones();
        lo = std::min(lo, boneAngleX(b.boneRot[1]));
        hi = std::max(hi, boneAngleX(b.boneRot[1]));
    }
    CHECK(hi - lo > 0.1f); // the leg swung to and fro
    b.turnStep = 0.f;      // standing: four still legs, as before
    b.animateBones();
    const float stood = boneAngleX(b.boneRot[1]); // (the body's slight bow is in it)
    b.yawTotal += 0.7f;
    b.animateBones();
    CHECK(std::abs(boneAngleX(b.boneRot[1]) - stood) < 1e-3f);
}

TEST_CASE("micro behaviour: the swinging hoof is folded up at the knee, a fleeing animal trots, a crab goes sideways")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5"));
    b.rig = testQuadRig();
    // split each leg halfway, the lower part a child of the upper (as the
    // derivation does), appended after the other bones
    for (size_t i = 1; i <= 4; ++i) {
        MicroBone lower;
        lower.role = BoneRole::LowerLeg;
        lower.parent = int(i);
        lower.legIndex = b.rig.bones[i].legIndex;
        lower.a = 0.5f * (b.rig.bones[i].a + b.rig.bones[i].b);
        lower.b = b.rig.bones[i].b;
        lower.radius = 0.06f;
        b.rig.bones[i].b = lower.a;
        b.rig.bones.push_back(lower);
    }
    b.reset(glm::vec3(0.f), 0.f);
    const size_t hipBone = 1, hoofBone = 5;
    float hipLo = 1e9f, hipHi = -1e9f, hoofLo = 1e9f, hoofHi = -1e9f;
    for (int i = 0; i < 40; ++i) { // one gait cycle in steps, on the pinned stride
        b.pinPose(glm::vec3(0.f), 0.f, i * 0.157f);
        const float hip = (b.boneRot[hipBone] * b.rig.bones[hipBone].a + b.boneXform[hipBone]).y;
        const float hoof = (b.boneRot[hoofBone] * b.rig.bones[hoofBone].b + b.boneXform[hoofBone]).y;
        hipLo = std::min(hipLo, hip);
        hipHi = std::max(hipHi, hip);
        hoofLo = std::min(hoofLo, hoof);
        hoofHi = std::max(hoofHi, hoof);
    }
    CHECK(hipHi - hipLo < 1e-4f); // the hip stays where it is on the body
    CHECK(hoofHi - hoofLo > 0.04f); // and the hoof is picked up by the fold
    // standing, the legs come to rest straight under the body
    b.legMotion = 0.f;
    b.gait = 0.9f * 6.28318531f; // where a moving leg would be mid-swing
    b.animateBones();
    for (size_t i = 1; i < b.rig.bones.size(); ++i)
        CHECK(std::abs(boneAngleX(b.boneRot[i])) < 1e-4f);
    b.footLock = true;
    b.fleeLeft = 2.f;
    for (int i = 0; i < 60; ++i)
        b.update(1.f / 60.f);
    CHECK(b.trot > 0.9f);

    MicroBehaviour crab;
    REQUIRE(crab.configure("scuttle 0.14 1.0"));
    crab.reset(glm::vec3(0.f), 0.f);
    crab.command = MicroBehaviour::Command::Walk;
    glm::vec3 was = crab.offset;
    float along = 0.f, across = 0.f;
    for (int i = 0; i < 600; ++i) {
        crab.update(1.f / 60.f);
        const glm::vec3 d = crab.offset - was;
        along += std::abs(glm::dot(d, crab.rot * glm::vec3(0, 0, 1)));
        across += std::abs(glm::dot(d, crab.rot * glm::vec3(1, 0, 0)));
        was = crab.offset;
    }
    CHECK(across > 5.f * along);
}

TEST_CASE("micro rig: a derived quadruped's legs are split at the knee, after the other bones")
{
    using namespace vf::voxel;
    // a voxel sheep: a body box on four posts, a head at +z, a tail at -z
    MicroField f;
    f.voxel = 0.02f;
    f.dim = glm::ivec3(30, 40, 60);
    f.solid.assign(f.size3(), 0);
    const auto box = [&](glm::ivec3 lo, glm::ivec3 hi) {
        for (int z = lo.z; z <= hi.z; ++z)
            for (int y = lo.y; y <= hi.y; ++y)
                for (int x = lo.x; x <= hi.x; ++x)
                    f.solid[f.idx(x, y, z)] = 1;
    };
    box({ 8, 18, 12 }, { 21, 28, 45 });  // the body
    for (int z : { 14, 41 })
        for (int x : { 9, 18 })
            box({ x, 2, z }, { x + 2, 17, z + 2 }); // the legs
    box({ 12, 24, 46 }, { 17, 33, 55 });  // neck and head
    box({ 13, 22, 8 }, { 16, 25, 11 });   // the tail
    f.solidMin = glm::ivec3(8, 2, 8);
    f.solidMax = glm::ivec3(21, 33, 55);
    MicroRig rig;
    REQUIRE(deriveMicroRig(f, rig));
    CHECK(rig.legCount == 4);
    int lower = 0;
    size_t firstLower = rig.bones.size();
    for (size_t i = 0; i < rig.bones.size(); ++i) {
        const MicroBone& b = rig.bones[i];
        if (b.role != BoneRole::LowerLeg)
            continue;
        ++lower;
        firstLower = std::min(firstLower, i);
        REQUIRE(b.parent >= 0);
        const MicroBone& up = rig.bones[size_t(b.parent)];
        CHECK(up.role == BoneRole::Leg);
        CHECK(glm::length(up.b - b.a) < 1e-5f); // the knee joins them
        CHECK(b.b.y < up.a.y);                 // the hoof is below the hip
    }
    CHECK(lower == 4);
    // every other bone comes first, so its id is what it was before the split
    for (size_t i = firstLower; i < rig.bones.size(); ++i)
        CHECK(rig.bones[i].role == BoneRole::LowerLeg);
    CHECK(rig.bones.size() <= size_t(kMicroMaxInfluences));
    CHECK(validateRig(rig).empty());
}

TEST_CASE("micro behaviour: a flock keeps together, follows a mate off, and runs when one runs")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.2 2 0.5 flock sheep"));
    CHECK(b.flock == "sheep");
    CHECK(b.speed == doctest::Approx(0.2f));
    b.reset(glm::vec3(0.f), 1.3f);
    b.command = MicroBehaviour::Command::Auto;

    // the others are 8 m off to +x: it drifts that way rather than staying home
    MicroBehaviour::FlockView v;
    v.mates = 2;
    for (int i = 0; i < 60 * 40; ++i) {
        v.toCentre = glm::vec2(8.f - b.offset.x, -b.offset.z);
        v.toNearest = v.toCentre;
        v.nearest = glm::length(v.toCentre);
        b.flockWith(v);
        b.update(1.f / 60.f);
    }
    CHECK(b.offset.x > 3.f);

    // grazing a while, it gets up when a mate walks off
    MicroBehaviour g;
    REQUIRE(g.configure("grazer 0.2 2 0.5 flock sheep"));
    g.reset(glm::vec3(0.f), 0.4f);
    g.state = MicroBehaviour::State::Graze;
    g.stateT = 0.5f * g.grazeSeconds();
    MicroBehaviour::FlockView w;
    w.mates = 1;
    w.toCentre = glm::vec2(3.f, 0.f);
    w.mateWalking = true;
    g.flockWith(w);
    g.update(1.f / 60.f);
    CHECK(g.state == MicroBehaviour::State::Walk);

    // one bolts: the others run too, roughly the same way
    MicroBehaviour h;
    REQUIRE(h.configure("grazer 0.2 2 0.5 flock sheep"));
    h.reset(glm::vec3(0.f), 0.9f);
    MicroBehaviour::FlockView f;
    f.mates = 1;
    f.mateFleeing = true;
    f.mateFleeYaw = 1.0f;
    h.flockWith(f);
    CHECK(h.fleeLeft > 2.f);
    CHECK(std::abs(std::remainder(h.fleeYaw - 1.0f, 6.28318531f)) < 0.3f);
}

TEST_CASE("micro behaviour: a curious goat comes over to a quiet walker and stops short; a runner frightens it")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.24 2.5 0.45 curious"));
    CHECK(b.curious);
    b.reset(glm::vec3(0.f), 2.2f);
    b.command = MicroBehaviour::Command::Auto;
    const glm::vec2 him(0.f, 5.f); // standing still, 5 m off
    float closest = 1e9f;
    for (int i = 0; i < 60 * 11; ++i) { // it stays interested 9-14 s
        const glm::vec2 to = him - glm::vec2(b.offset.x, b.offset.z);
        b.notice(to, false);
        b.update(1.f / 60.f);
        closest = std::min(closest, glm::length(to));
    }
    CHECK(closest < 2.2f);  // it came over
    CHECK(closest > 1.2f);  // and stopped a little short
    b.notice(him - glm::vec2(b.offset.x, b.offset.z), true);
    CHECK(b.fleeLeft > 0.f); // a runner still frightens it
    CHECK(!b.approaching);
}

TEST_CASE("micro behaviour: a fish swims a circle about its place, rising and sinking, tail beating")
{
    using namespace vf::voxel;
    MicroBehaviour b;
    CHECK_FALSE(b.configure("swim 0 1"));       // a circle needs a radius
    REQUIRE(b.configure("swim 2.5 0.8 40 0.3"));
    CHECK(b.kind == MicroBehaviour::Kind::Swim);
    CHECK(b.rigid);
    b.reset(glm::vec3(0.f), 0.f);
    float lo = 1e9f, hi = -1e9f, farthest = 0.f, headingSwing = 0.f;
    float lastHeading = b.heading;
    for (int i = 0; i < 2000; ++i) {
        b.update(1.f / 30.f);
        const glm::vec3 o = b.renderOffset();
        lo = std::min(lo, o.y);
        hi = std::max(hi, o.y);
        farthest = std::max(farthest, std::hypot(o.x, o.z));
        headingSwing = std::max(headingSwing, std::abs(b.heading - lastHeading));
        lastHeading = b.heading;
    }
    CHECK(farthest == doctest::Approx(2.5f).epsilon(0.02));   // stays on its circle
    CHECK(hi - lo > 0.3f);                                    // rises and sinks about its depth
    CHECK(hi - lo < 0.7f);                                    // within the bob it was given
    CHECK(headingSwing > 0.01f);                              // the body beats from side to side
}

namespace {
// a sheep standing at its home, head down in the middle of a graze
vf::voxel::MicroBehaviour grazingSheep()
{
    vf::voxel::MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.24 2.5 0.45"));
    b.reset(glm::vec3(0.0f), 1.7f);
    b.state = vf::voxel::MicroBehaviour::State::Graze;
    b.stateT = 4.0f;
    b.heading = 0.0f; // facing +z
    return b;
}
float wrapped(float a) { return std::remainder(a, 6.28318531f); }
} // namespace

TEST_CASE("micro behaviour: a grazer looks up at someone close by and stays put")
{
    auto b = grazingSheep();
    CHECK(b.grazeBlend() > 0.9f);
    const glm::vec2 him(1.5f, 0.0f); // beside it, towards +x
    float previous = b.grazeBlend(), jump = 0.0f;
    for (int i = 0; i < 240; ++i) {
        b.notice(him, false);
        b.update(1.0f / 60.0f);
        jump = std::max(jump, std::abs(b.grazeBlend() - previous));
        previous = b.grazeBlend();
    }
    CHECK(b.grazeBlend() < 0.05f); // head up
    CHECK(jump < 0.05f);           // raised, not snapped
    CHECK(glm::length(glm::vec2(b.offset.x, b.offset.z)) < 0.01f);
    // body and head together look his way (+x is a quarter turn)
    CHECK(std::abs(wrapped(b.heading + b.headTurnCur - 1.5708f)) < 0.15f);
}

TEST_CASE("micro behaviour: a grazer makes off from someone running at it")
{
    auto b = grazingSheep();
    const glm::vec2 him(0.0f, 2.0f); // in front of it
    for (int i = 0; i < 360; ++i) {
        b.notice(him, true);
        b.update(1.0f / 60.0f);
    }
    CHECK(b.offset.z < -1.0f); // away from him
}

TEST_CASE("micro behaviour: far away, or told what to do, a grazer pays no heed")
{
    auto far = grazingSheep(), told = grazingSheep();
    told.command = vf::voxel::MicroBehaviour::Command::Graze;
    for (int i = 0; i < 60; ++i) {
        far.notice(glm::vec2(8.0f, 0.0f), true);
        told.notice(glm::vec2(1.0f, 0.0f), true);
        far.update(1.0f / 60.0f);
        told.update(1.0f / 60.0f);
    }
    CHECK(far.grazeBlend() > 0.9f);
    CHECK(told.grazeBlend() == 1.0f);
    CHECK(glm::length(glm::vec2(told.offset.x, told.offset.z)) < 0.01f);
}

TEST_CASE("micro behaviour: a walking sheep's planted hooves stay put, on the ground, two or three at a time")
{
    // The reference's own check: follow each hoof in the WORLD while the gait
    // says it is down. On the one-piece legs a planted hoof slid 0.19 m on
    // average (0.71 m at worst) and rose 21 cm in its swing.
    using namespace vf::voxel;
    for (int mode = 0; mode < 2; ++mode) {
        MicroBehaviour b;
        REQUIRE(b.configure("grazer 0.18 2.5 0.5"));
        b.rig = isleSheepRig();
        b.pivot = glm::vec3(0.247f, 0.f, 0.577f);
        b.reset(glm::vec3(0.f), 1.7f);
        // a steady walk, then the animal's own walking, grazing and turning
        b.command = mode == 0 ? MicroBehaviour::Command::Walk : MicroBehaviour::Command::Auto;
        const int hoofs[4] = { 9, 10, 11, 12 };
        glm::vec3 plant[4];
        bool was[4] = {};
        float slipSum = 0.f, offGround = 0.f, lift = 0.f;
        int stanceFrames = 0, landings = 0, fewerThanTwo = 0;
        const int frames = 30 * 60;
        for (int fr = 0; fr < frames; ++fr) {
            b.update(1.f / 60.f);
            b.animateBones();
            int down = 0;
            for (int k = 0; k < 4; ++k) {
                const size_t i = size_t(hoofs[k]);
                const glm::vec3 p = b.toWorld(b.boneRot[i] * b.rig.bones[i].b + b.boneXform[i]);
                const bool planted = b.feet[size_t(b.rig.bones[i].parent)].stance;
                const float h = p.y - b.offset.y - 0.007f; // the rest hoof stands at 0.007
                if (planted && !was[k]) {
                    plant[k] = p;
                    ++landings;
                }
                if (planted && fr > 0) {
                    slipSum += glm::length(glm::vec2(p.x - plant[k].x, p.z - plant[k].z));
                    offGround = std::max(offGround, std::abs(h));
                    ++stanceFrames;
                }
                lift = std::max(lift, h);
                down += planted;
                was[k] = planted;
            }
            fewerThanTwo += down < 2;
        }
        INFO("mode " << mode);
        CHECK(slipSum / float(stanceFrames) < 0.005f); // a few millimetres at most
        CHECK(offGround < 0.01f); // (a hair, once, while it sets off)
        CHECK(lift > 0.03f);  // the swinging hoof is picked up...
        CHECK(lift < 0.10f);  // ...not hauled up to the belly
        CHECK(fewerThanTwo == 0);
        // the steps follow the way walked: a sheep at 0.18 m/s on a 0.5 m stride
        // takes about 0.36 steps a second with each leg, not one or two
        CHECK(float(landings) / 30.f / 4.f < 0.45f);
    }
}

TEST_CASE("micro behaviour: a sheep walks in a horse's order - each hind hoof is followed by the front one on the same side")
{
    // Left hind, left front, right hind, right front. The beats were added to
    // the clock instead of taken from it, which ran them backwards: after the
    // left hind came the RIGHT front.
    //
    // Run twice: with the rig where it was derived, and PLACED in the world as
    // the app places it. Placed with its centre left behind, every leg read as
    // hind left (all four stepped together) and each foot stood 12 m from the
    // middle, so the least turn raced the legs.
    using namespace vf::voxel;
    for (const glm::vec3 at : { glm::vec3(0.f), glm::vec3(4.75f, 2.4f, -10.58f) }) {
    INFO("placed at " << at.x << " " << at.z);
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.18 2.5 0.5"));
    b.rig = isleSheepRig();
    placeMicroRig(b.rig, at);
    b.pivot = glm::vec3(0.247f, 0.f, 0.577f) + glm::vec3(at.x, 0.f, at.z);
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    const glm::vec3 left = glm::cross(b.rig.up, b.rig.forward);
    // hind-left 0, front-left 1, hind-right 2, front-right 3
    std::vector<std::pair<size_t, int>> legs;
    for (size_t i = 0; i < b.rig.bones.size(); ++i)
        if (b.rig.bones[i].role == BoneRole::Leg) {
            const glm::vec3 d = b.rig.bones[i].a - b.rig.center;
            legs.push_back({ i, (glm::dot(d, left) > 0.f ? 0 : 2) + (glm::dot(d, b.rig.forward) > 0.f ? 1 : 0) });
        }
    REQUIRE(legs.size() == 4);
    bool was[4] = { true, true, true, true };
    std::vector<int> landings;
    for (int fr = 0; fr < 20 * 60; ++fr) {
        b.update(1.f / 60.f);
        b.animateBones();
        for (size_t k = 0; k < 4; ++k) {
            const bool down = b.feet[legs[k].first].stance;
            if (down && !was[k] && fr > 5 * 60)
                landings.push_back(legs[k].second);
            was[k] = down;
        }
    }
    REQUIRE(landings.size() >= 12);
    int outOfOrder = 0;
    for (size_t k = 1; k < landings.size(); ++k)
        outOfOrder += landings[k] != (landings[k - 1] + 1) % 4;
    CHECK(outOfOrder == 0);
    CHECK(b.footArm < 0.6f); // a sheep's hoof is a hand's breadth or two from its middle
    }
}

TEST_CASE("glb mesh: the isle sheep loads with its colours and walks on its own joints")
{
    using namespace vf::voxel;
    GlbModel model;
    std::string err;
    REQUIRE_MESSAGE(loadGlb(std::string(VOXELFORGE_ASSET_DIR) +
                                "/../scenery/LighthouseIsle/micro/isle_sheep_1.glb",
                            model, err),
                    err);
    CHECK(model.joints.size() == 14);
    CHECK(model.materials.size() == 6);
    CHECK(model.indices.size() / 3 == 29064);

    GlbActor actor;
    REQUIRE_MESSAGE(makeGlbActor(model, 0.7f, actor, err), err);
    CHECK(glm::length(actor.model.lo) < 1e-6f);
    CHECK(actor.model.hi.z > actor.model.hi.x); // longer than wide: it faces +Z
    const MicroRig& rig = actor.rig;
    CHECK(rig.legCount == 4);
    int lowers = 0, necks = 0;
    float headZ = 0.f, tailZ = 0.f;
    for (const MicroBone& b : rig.bones) {
        lowers += b.role == BoneRole::LowerLeg;
        necks += b.role == BoneRole::Neck;
        if (b.role == BoneRole::Head)
            headZ = b.b.z;
        if (b.role == BoneRole::Tail)
            tailZ = b.b.z;
        if (b.role == BoneRole::LowerLeg)
            CHECK(b.b.y < 0.03f); // the hoof stands on the ground
    }
    CHECK(lowers == 4);
    CHECK(necks == 1);
    CHECK(headZ > tailZ);
    CHECK(validateRig(rig).empty());

    // and it walks like the isle's other animals, wherever it is put
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.18 2.5 0.5"));
    b.rig = rig;
    const glm::vec3 at(4.75f, 2.4f, -10.58f);
    placeMicroRig(b.rig, at);
    b.pivot = glm::vec3(rig.center.x + at.x, 0.f, rig.center.z + at.z);
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    // follow every hoof in the world for as long as the gait says it is down
    std::vector<size_t> hooves;
    for (size_t i = 0; i < b.rig.bones.size(); ++i)
        if (b.rig.bones[i].role == BoneRole::LowerLeg)
            hooves.push_back(i);
    REQUIRE(hooves.size() == 4);
    glm::vec3 plant[4];
    bool was[4] = {};
    float slip = 0.f, worst = 0.f, lift = 0.f;
    int stance = 0, fewerThanTwo = 0, over1cm = 0;
    for (int fr = 0; fr < 30 * 60; ++fr) {
        b.update(1.f / 60.f);
        b.animateBones();
        int down = 0;
        for (int k = 0; k < 4; ++k) {
            const size_t i = hooves[size_t(k)];
            const glm::vec3 hoof = b.toWorld(b.boneRot[i] * b.rig.bones[i].b + b.boneXform[i]);
            const bool planted = b.feet[size_t(b.rig.bones[i].parent)].stance;
            if (planted && !was[k])
                plant[k] = hoof;
            if (planted && fr > 5 * 60) {
                const float d = glm::length(glm::vec2(hoof.x - plant[k].x, hoof.z - plant[k].z));
                slip += d;
                worst = std::max(worst, d);
                over1cm += d > 0.01f;
                ++stance;
            }
            if (fr > 5 * 60)
                lift = std::max(lift, hoof.y - b.offset.y - b.rig.bones[i].b.y);
            down += planted;
            was[k] = planted;
        }
        fewerThanTwo += fr > 5 * 60 && down < 2;
    }
    MESSAGE("glb sheep: slip mean " << 1000.f * slip / float(stance) << " mm, worst "
            << 1000.f * worst << " mm, over 1 cm in " << 100.f * float(over1cm) / float(stance)
            << " % of stance, hoof lift " << 100.f * lift << " cm");
    CHECK(slip / float(stance) < 0.005f);
    CHECK(fewerThanTwo == 0);
    CHECK(lift < 0.12f);
    CHECK(b.footArm < 0.6f);
    const std::vector<GlbGpuVertex> verts = glbGpuVertices(actor, at);
    REQUIRE(verts.size() == actor.model.verts.size());
    int unskinned = 0;
    for (const GlbGpuVertex& v : verts)
        unskinned += v.weight[0] == 0;
    CHECK(unskinned == 0);
}

TEST_CASE("glb mesh: a biped walks on two legs, textured, toes forward")
{
    using namespace vf::voxel;
    GlbModel model;
    std::string err;
    REQUIRE_MESSAGE(loadGlb(std::string(VOXELFORGE_ASSET_DIR) +
                                "/../scenery/LighthouseIsle/micro/sophia.glb",
                            model, err),
                    err);
    // 29 joints: 21 authored primary + 6 head leaves (head_end/jaw/brow/eye)
    // + hips.002/hips.003 (user bone corrections, 2026-12-13 re-export).
    // The leaves pad the neck subtree so findChains' body path stays on the
    // spine; head verts weight to the head bone alone (see rigging notes).
    CHECK(model.joints.size() == 29);
    REQUIRE(glbAlbedoTexture(model) != nullptr);
    CHECK(glbAlbedoTexture(model)->width == 8192); // Tripo source at native res (was 4096)
    CHECK(glbNormalTexture(model) != nullptr);
    CHECK(glbNormalTexture(model)->width == 4096);

    GlbActor actor;
    REQUIRE_MESSAGE(makeGlbActor(model, 1.15f, actor, err), err);
    const MicroRig& rig = actor.rig;
    CHECK(rig.legCount == 2);
    CHECK(actor.model.hi.y > 1.9f); // 1.73 m authored, grown a little
    int lowers = 0;
    for (const MicroBone& b : rig.bones)
        lowers += b.role == BoneRole::LowerLeg;
    CHECK(lowers == 2);
    CHECK(validateRig(rig).empty());

    // and she walks like the isle's other animals, feet planted in turn
    MicroBehaviour b;
    REQUIRE(b.configure("grazer 0.65 3.5 0.6 curious"));
    b.rig = rig;
    const glm::vec3 at(-2.0f, 0.55f, -21.0f);
    placeMicroRig(b.rig, at);
    b.pivot = glm::vec3(rig.center.x + at.x, 0.f, rig.center.z + at.z);
    b.reset(glm::vec3(0.f), 0.f);
    b.command = MicroBehaviour::Command::Walk;
    std::vector<size_t> hooves;
    for (size_t i = 0; i < b.rig.bones.size(); ++i)
        if (b.rig.bones[i].role == BoneRole::LowerLeg)
            hooves.push_back(i);
    REQUIRE(hooves.size() == 2);
    std::vector<glm::vec3> plant(hooves.size());
    std::vector<bool> was(hooves.size(), false);
    float slip = 0.f, worst = 0.f, lift = 0.f;
    int stance = 0, fewerThanOne = 0;
    for (int fr = 0; fr < 30 * 60; ++fr) {
        b.update(1.f / 60.f);
        b.animateBones();
        int down = 0;
        for (size_t k = 0; k < hooves.size(); ++k) {
            const size_t i = hooves[k];
            const glm::vec3 hoof = b.toWorld(b.boneRot[i] * b.rig.bones[i].b + b.boneXform[i]);
            const bool planted = b.feet[size_t(b.rig.bones[i].parent)].stance;
            if (planted && !was[k])
                plant[k] = hoof;
            if (planted && fr > 5 * 60) {
                const float d = glm::length(glm::vec2(hoof.x - plant[k].x, hoof.z - plant[k].z));
                slip += d;
                worst = std::max(worst, d);
                ++stance;
            }
            if (fr > 5 * 60)
                lift = std::max(lift, hoof.y - b.offset.y - b.rig.bones[i].b.y);
            down += planted;
            was[k] = planted;
        }
        fewerThanOne += fr > 5 * 60 && down < 1;
    }
    MESSAGE("glb biped: slip mean " << 1000.f * slip / float(stance) << " mm, worst "
            << 1000.f * worst << " mm, hoof lift " << 100.f * lift << " cm, footArm "
            << b.footArm << ", travelled "
            << glm::length(glm::vec2(b.offset.x - at.x, b.offset.z - at.z)) << " m");
    CHECK(slip / float(stance) < 0.008f);
    CHECK(fewerThanOne == 0);
    CHECK(lift < 0.15f);
    CHECK(b.footArm < 0.6f);
    CHECK(glm::length(glm::vec2(b.offset.x - at.x, b.offset.z - at.z)) > 0.5f);
    const std::vector<GlbGpuVertex> verts = glbGpuVertices(actor, at);
    REQUIRE(verts.size() == actor.model.verts.size());
    int unskinned = 0;
    for (const GlbGpuVertex& v : verts)
        unskinned += v.weight[0] == 0;
    CHECK(unskinned == 0);
    CHECK(verts[0].uv.x >= 0.f);
    CHECK(verts[0].uv.x <= 1.f);
}

TEST_CASE("micro clip from pose: a saved pose reproduces the pose path exactly")
{
    using namespace vf::voxel;
    MicroRig rig = testQuadRig();
    // two bones bent, one zero (skipped: identity is the sampler's default),
    // one out of range (ignored, like the load path ignores it)
    const std::vector<float> pose = { 1.f, -90.f, 0.f,  0.f, 2.f, 10.f, 0.f, 0.f,
                                      3.f, 0.f,   0.f,  0.f, 99.f, 45.f, 0.f, 0.f };
    MicroClip clip = microClipFromPose(rig, pose, "sit", "micro/test.vxw", "unit");
    CHECK(clip.name == "sit");
    CHECK(clip.layer == "micro/test.vxw");
    CHECK_FALSE(clip.empty());
    CHECK(clip.tracks.size() == 2);
    CHECK(clip.validate(rig).empty());
    // the sampler's matrices equal the pose path's, at every clip time: one
    // key holds for the whole clip, so the saved sit cannot drift from it
    const std::vector<glm::mat3> want = poseRotFromQuads(rig.bones.size(), pose);
    for (float t : { 0.f, 0.37f, 1.f }) {
        std::vector<glm::mat3> got;
        glm::vec3 off(0.f);
        float hdg = 0.f;
        clip.sample(t, rig, got, off, hdg);
        REQUIRE(got.size() == want.size());
        for (size_t i = 0; i < want.size(); ++i)
            CHECK(got[i] == want[i]);
        CHECK(off == glm::vec3(0.f));
    }
    // serialize -> parse round trip preserves the pose
    MicroClip back;
    REQUIRE(parseMicroClip(serializeMicroClip(clip), back));
    CHECK(back.name == "sit");
    CHECK(back.tracks.size() == clip.tracks.size());
    std::vector<glm::mat3> got2;
    glm::vec3 off2(0.f);
    float hdg2 = 0.f;
    back.sample(0.25f, rig, got2, off2, hdg2);
    REQUIRE(got2.size() == want.size());
    for (size_t i = 0; i < want.size(); ++i)
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r)
                CHECK(got2[i][c][r] == doctest::Approx(want[i][c][r]));
    // stable rig ids are used when the rig carries them (index+1 fallback
    // otherwise, the same rule sample uses to resolve a track)
    CHECK(clip.tracks[0].boneId == 2u);
    rig.bones[1].id = 41;
    rig.bones[2].id = 42;
    MicroClip clip2 = microClipFromPose(rig, pose, "sit", "micro/test.vxw", "unit");
    CHECK(clip2.tracks[0].boneId == 41u);
    CHECK(clip2.tracks[1].boneId == 42u);
    CHECK(clip2.validate(rig).empty());
}

TEST_CASE("weathered glb: wet darkening plus a low matte grime band")
{
    using namespace vf::voxel;
    // amount 0 is the identity (existing callers and renders unchanged)
    {
        glm::vec3 c(0.8f, 0.7f, 0.6f);
        float r = 0.55f;
        weatherGlbVertex(c, r, 0.1f, glm::vec3(0.f, 1.f, 0.f), 0.f);
        CHECK(c == glm::vec3(0.8f, 0.7f, 0.6f));
        CHECK(r == 0.55f);
    }
    // wet alone (high up, no grime): albedo scales, roughness falls
    {
        glm::vec3 c(1.f);
        float r = 0.55f;
        weatherGlbVertex(c, r, 2.f, glm::vec3(0.f, 1.f, 0.f), 0.65f);
        CHECK(c.x == doctest::Approx(0.818f));
        CHECK(r == doctest::Approx(0.55f + (0.22f - 0.55f) * 0.5525f));
    }
    // the sand band: a sole darkens more and turns matte, a shoulder does not
    {
        glm::vec3 sole(1.f), shoulder(1.f);
        float rSole = 0.55f, rSh = 0.55f;
        weatherGlbVertex(sole, rSole, 0.02f, glm::vec3(0.f, 1.f, 0.f), 0.65f);
        weatherGlbVertex(shoulder, rSh, 1.5f, glm::vec3(0.f, 1.f, 0.f), 0.65f);
        CHECK(sole.x < shoulder.x);       // extra grime darkening low down
        CHECK(rSole > rSh);               // matte dirt over the wet sheen
        CHECK(rSole == doctest::Approx(0.627f).epsilon(0.01));
        // sideways faces collect less than upward ones at the same height
        glm::vec3 side(1.f);
        float rSide = 0.55f;
        weatherGlbVertex(side, rSide, 0.02f, glm::vec3(1.f, 0.f, 0.f), 0.65f);
        CHECK(side.x > sole.x);
    }
    // out-of-range amounts clamp instead of inverting
    {
        glm::vec3 c(1.f);
        float r = 0.55f;
        weatherGlbVertex(c, r, 0.f, glm::vec3(0.f, 1.f, 0.f), 5.f);
        CHECK(c.x == doctest::Approx(0.72f * (1.f - 0.30f)));
        CHECK(r >= 0.f);
        CHECK(r <= 1.f);
    }
}
