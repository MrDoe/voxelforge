// Indexed levels of detail for the micro mesh actors (voxel/mesh_lod.hpp).
#include <doctest/doctest.h>

#include <voxel/mesh_lod.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>
#include <utility>

#include <glm/glm.hpp>

namespace {

constexpr float kPi = 3.14159265358979f;

// A closed UV sphere as a triangle soup of (position, packed word) corners,
// the shape `MicroSvoPass::setMeshes` is handed.
std::vector<glm::vec4> sphereSoup(float radius, int slices, int stacks, float word = 7.0f)
{
    auto point = [&](int s, int t) {
        if (t == 0)
            return glm::vec4(0.f, radius, 0.f, word);
        if (t == stacks)
            return glm::vec4(0.f, -radius, 0.f, word);
        const float phi = kPi * float(t) / float(stacks);
        const float th = 2.f * kPi * float(s % slices) / float(slices);
        return glm::vec4(radius * std::sin(phi) * std::cos(th), radius * std::cos(phi),
                         radius * std::sin(phi) * std::sin(th), word);
    };
    std::vector<glm::vec4> out;
    auto tri = [&](glm::vec4 a, glm::vec4 b, glm::vec4 c) {
        out.push_back(a);
        out.push_back(b);
        out.push_back(c);
    };
    for (int t = 0; t < stacks; ++t)
        for (int s = 0; s < slices; ++s) {
            if (t > 0)
                tri(point(s, t), point(s + 1, t), point(s, t + 1));
            if (t + 1 < stacks)
                tri(point(s + 1, t), point(s + 1, t + 1), point(s, t + 1));
        }
    return out;
}

// True when every edge of the level is shared by exactly two triangles,
// matching corners by position.
bool closed(const std::vector<glm::vec4>& verts, const uint32_t* idx, size_t count)
{
    using P = std::tuple<float, float, float>;
    std::map<std::pair<P, P>, int> edges;
    auto at = [&](uint32_t i) { return P(verts[i].x, verts[i].y, verts[i].z); };
    for (size_t t = 0; t + 2 < count; t += 3)
        for (int e = 0; e < 3; ++e) {
            P a = at(idx[t + e]), b = at(idx[t + (e + 1) % 3]);
            if (b < a)
                std::swap(a, b);
            ++edges[{ a, b }];
        }
    return std::all_of(edges.begin(), edges.end(),
                       [](const auto& e) { return e.second == 2; });
}

} // namespace

TEST_CASE("mesh lod: level 0 shares vertices and keeps every authored triangle in order")
{
    const auto soup = sphereSoup(0.5f, 48, 32);
    const vf::voxel::MeshLods lods = vf::voxel::buildMeshLods(soup);

    REQUIRE_FALSE(lods.levels.empty());
    CHECK(lods.levels[0].first == 0);
    REQUIRE(lods.levels[0].count == soup.size());
    CHECK(lods.levels[0].error == 0.0f);
    CHECK(lods.verts.size() < soup.size() / 4);
    // the provoking vertex carries the material, so order must survive
    bool same = true;
    for (size_t i = 0; i < soup.size(); ++i)
        same = same && std::memcmp(&lods.verts[lods.indices[i]], &soup[i], 16) == 0;
    CHECK(same);
}

TEST_CASE("mesh lod: corners that differ only in their packed word stay apart")
{
    auto soup = sphereSoup(0.5f, 8, 6, 1.0f);
    const auto other = sphereSoup(0.5f, 8, 6, 2.0f);
    const size_t one = vf::voxel::buildMeshLods(soup).verts.size();
    soup.insert(soup.end(), other.begin(), other.end());
    CHECK(vf::voxel::buildMeshLods(soup).verts.size() == 2 * one);
}

TEST_CASE("mesh lod: coarser levels have fewer triangles, more error and stay closed")
{
    const vf::voxel::MeshLods lods = vf::voxel::buildMeshLods(sphereSoup(0.5f, 96, 64));
    REQUIRE(lods.levels.size() >= 3);
    for (size_t l = 0; l < lods.levels.size(); ++l) {
        const auto& lv = lods.levels[l];
        CAPTURE(l);
        REQUIRE(lv.count % 3 == 0);
        REQUIRE(size_t(lv.first) + lv.count <= lods.indices.size());
        const uint32_t* idx = lods.indices.data() + lv.first;
        bool valid = true;
        for (size_t t = 0; t < lv.count; t += 3)
            valid = valid && idx[t] < lods.verts.size() && idx[t + 1] < lods.verts.size() &&
                    idx[t + 2] < lods.verts.size() && idx[t] != idx[t + 1] &&
                    idx[t + 1] != idx[t + 2] && idx[t] != idx[t + 2];
        CHECK(valid);
        CHECK(closed(lods.verts, idx, lv.count));
        if (l > 0) {
            CHECK(lv.count < lods.levels[l - 1].count * 3 / 4);
            CHECK(lv.error >= lods.levels[l - 1].error);
            CHECK(lv.error > 0.0f);
            CHECK(lv.error < 0.1f); // metres, on a 1 m sphere
        }
    }
}

TEST_CASE("mesh lod: per-corner appearance does not stop the coarser levels")
{
    // the isle animals: corners at one position differ in baked occlusion
    auto soup = sphereSoup(0.5f, 96, 64);
    for (size_t i = 0; i < soup.size(); ++i)
        soup[i].w = float(i / 3 % 5);
    const vf::voxel::MeshLods lods = vf::voxel::buildMeshLods(soup);
    REQUIRE(lods.levels.size() >= 3);
    CHECK(lods.levels.back().count < soup.size() / 8);
    for (size_t l = 1; l < lods.levels.size(); ++l) {
        CAPTURE(l);
        CHECK(closed(lods.verts, lods.indices.data() + lods.levels[l].first,
                     lods.levels[l].count));
    }
}

TEST_CASE("mesh lod: the coarsest level whose error stays under a pixel is chosen")
{
    const std::vector<vf::voxel::MeshLevel> levels {
        { 0, 300, 0.0f }, { 300, 120, 0.004f }, { 420, 60, 0.012f }, { 480, 30, 0.03f }
    };
    const float pixel = 0.004f; // radians per pixel
    CHECK(vf::voxel::selectMeshLevel(levels, 0.5f, pixel) == 0);
    CHECK(vf::voxel::selectMeshLevel(levels, 1.5f, pixel) == 1);
    CHECK(vf::voxel::selectMeshLevel(levels, 4.0f, pixel) == 2);
    CHECK(vf::voxel::selectMeshLevel(levels, 50.0f, pixel) == 3);
    // inside or behind the object: full detail
    CHECK(vf::voxel::selectMeshLevel(levels, -1.0f, pixel) == 0);
    CHECK(vf::voxel::selectMeshLevel({}, 4.0f, pixel) == 0);
    // a threshold of zero means full detail, whatever a level claims
    CHECK(vf::voxel::selectMeshLevel({ { 0, 300, 0.0f }, { 300, 150, 0.0f } }, 4.0f,
                                     0.0f) == 0);
}

TEST_CASE("mesh lod: simplifying an asset keeps it closed and within the error bound")
{
    const vf::voxel::MeshLods base = vf::voxel::buildMeshLods(sphereSoup(0.5f, 96, 64));
    std::vector<glm::vec3> pos;
    pos.reserve(base.verts.size());
    for (const glm::vec4& v : base.verts)
        pos.emplace_back(v);
    const std::vector<uint32_t> idx(base.indices.begin(),
                                    base.indices.begin() + base.levels[0].count);

    const auto out = vf::voxel::simplifyMesh(pos, idx, 0.5f, 0.004f);

    CHECK(out.indices.size() % 3 == 0);
    CHECK(out.indices.size() < idx.size() * 6 / 10);
    CHECK(out.indices.size() > idx.size() * 3 / 10);
    CHECK(out.error <= 0.004f);
    CHECK(closed(base.verts, out.indices.data(), out.indices.size()));
}
