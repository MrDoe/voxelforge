// glb_mesh.cpp - see glb_mesh.hpp.
#include "voxel/glb_mesh.hpp"
#include "voxel/parallel_for.hpp"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>

namespace vf::voxel {

namespace {

glm::mat4 worldOf(const cgltf_node* node)
{
    float m[16];
    cgltf_node_transform_world(node, m);
    return glm::make_mat4(m);
}

const cgltf_accessor* attribute(const cgltf_primitive& p, cgltf_attribute_type type, int index = 0)
{
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type && p.attributes[i].index == index)
            return p.attributes[i].data;
    return nullptr;
}

} // namespace

bool loadGlb(const std::string& path, GlbModel& out, std::string& err)
{
    out = GlbModel {};
    cgltf_options options {};
    cgltf_data* raw = nullptr;
    if (cgltf_parse_file(&options, path.c_str(), &raw) != cgltf_result_success) {
        err = "cannot read " + path + " as glTF";
        return false;
    }
    const std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, path.c_str()) != cgltf_result_success ||
        cgltf_validate(raw) != cgltf_result_success) {
        err = path + " is damaged or incomplete";
        return false;
    }

    // The joints of every skin, once each, in the order first met.
    std::map<const cgltf_node*, int> jointOf;
    for (cgltf_size s = 0; s < raw->skins_count; ++s)
        for (cgltf_size j = 0; j < raw->skins[s].joints_count; ++j) {
            const cgltf_node* n = raw->skins[s].joints[j];
            if (!jointOf.emplace(n, int(out.joints.size())).second)
                continue;
            GlbJoint joint;
            joint.name = n->name ? n->name : "";
            joint.pos = glm::vec3(worldOf(n)[3]);
            out.joints.push_back(joint);
        }
    for (const auto& [node, index] : jointOf)
        for (const cgltf_node* p = node->parent; p; p = p->parent)
            if (const auto it = jointOf.find(p); it != jointOf.end()) {
                out.joints[size_t(index)].parent = it->second;
                break;
            }

    std::map<const cgltf_material*, uint16_t> materialOf;
    auto materialIndex = [&](const cgltf_material* m) {
        const auto [it, added] = materialOf.emplace(m, uint16_t(out.materials.size()));
        if (added) {
            out.materials.push_back(m && m->name ? m->name : "");
            if (m && m->has_pbr_metallic_roughness &&
                m->pbr_metallic_roughness.base_color_texture.texture)
                out.warnings.push_back("material '" + out.materials.back() +
                                       "' has a texture, which is not drawn");
        }
        return it->second;
    };

    for (cgltf_size ni = 0; ni < raw->nodes_count; ++ni) {
        const cgltf_node& node = raw->nodes[ni];
        if (!node.mesh)
            continue;
        const glm::mat4 placed = worldOf(&node);
        // a skinned mesh is placed by its joints alone (glTF 2.0, "Skins")
        std::vector<glm::mat4> skin;
        if (node.skin) {
            skin.resize(node.skin->joints_count, glm::mat4(1.f));
            for (cgltf_size j = 0; j < node.skin->joints_count; ++j) {
                float ibm[16];
                glm::mat4 inverseBind(1.f);
                if (node.skin->inverse_bind_matrices &&
                    cgltf_accessor_read_float(node.skin->inverse_bind_matrices, j, ibm, 16))
                    inverseBind = glm::make_mat4(ibm);
                skin[j] = worldOf(node.skin->joints[j]) * inverseBind;
            }
        }
        for (cgltf_size pi = 0; pi < node.mesh->primitives_count; ++pi) {
            const cgltf_primitive& prim = node.mesh->primitives[pi];
            const cgltf_accessor* pos = attribute(prim, cgltf_attribute_type_position);
            if (prim.type != cgltf_primitive_type_triangles || !pos) {
                out.warnings.push_back("a part that is not triangles was left out");
                continue;
            }
            const cgltf_accessor* nrm = attribute(prim, cgltf_attribute_type_normal);
            const cgltf_accessor* col = attribute(prim, cgltf_attribute_type_color);
            const cgltf_accessor* joints = attribute(prim, cgltf_attribute_type_joints);
            const cgltf_accessor* weights = attribute(prim, cgltf_attribute_type_weights);
            glm::vec3 base(1.f);
            float rough = 1.f;
            if (prim.material && prim.material->has_pbr_metallic_roughness) {
                const auto& pbr = prim.material->pbr_metallic_roughness;
                base = glm::make_vec3(pbr.base_color_factor);
                rough = pbr.roughness_factor;
            }
            const uint16_t material = materialIndex(prim.material);
            const uint32_t first = uint32_t(out.verts.size());
            bool mirrored = false;
            for (cgltf_size v = 0; v < pos->count; ++v) {
                GlbModel::Vertex vert;
                float f[4] = { 0.f, 0.f, 0.f, 1.f };
                cgltf_accessor_read_float(pos, v, f, 3);
                const glm::vec3 p(f[0], f[1], f[2]);
                glm::mat4 m = placed;
                if (!skin.empty() && joints && weights) {
                    cgltf_uint j[4] = {};
                    float w[4] = {};
                    cgltf_accessor_read_uint(joints, v, j, 4);
                    cgltf_accessor_read_float(weights, v, w, 4);
                    const float sum = w[0] + w[1] + w[2] + w[3];
                    if (sum > 1e-6f) {
                        m = glm::mat4(0.f);
                        for (int k = 0; k < 4; ++k) {
                            if (w[k] <= 0.f || j[k] >= skin.size())
                                continue;
                            m += skin[j[k]] * (w[k] / sum);
                            vert.joint[size_t(k)] =
                                uint16_t(jointOf.at(node.skin->joints[j[k]]));
                            vert.weight[size_t(k)] = w[k] / sum;
                        }
                    }
                }
                vert.pos = glm::vec3(m * glm::vec4(p, 1.f));
                const glm::mat3 linear(m);
                const float det = glm::determinant(linear);
                mirrored = det < 0.f;
                if (nrm && std::abs(det) > 1e-12f) {
                    cgltf_accessor_read_float(nrm, v, f, 3);
                    const glm::vec3 n =
                        glm::transpose(glm::inverse(linear)) * glm::vec3(f[0], f[1], f[2]);
                    if (glm::dot(n, n) > 1e-12f)
                        vert.nrm = glm::normalize(n);
                }
                vert.color = base;
                if (col) {
                    float c[4] = { 1.f, 1.f, 1.f, 1.f };
                    cgltf_accessor_read_float(col, v, c, cgltf_num_components(col->type));
                    vert.color *= glm::vec3(c[0], c[1], c[2]);
                }
                vert.rough = rough;
                vert.material = material;
                out.verts.push_back(vert);
            }
            const cgltf_size count = prim.indices ? prim.indices->count : pos->count;
            for (cgltf_size i = 0; i + 2 < count; i += 3) {
                uint32_t tri[3];
                for (int k = 0; k < 3; ++k)
                    tri[k] = first + uint32_t(prim.indices
                                                  ? cgltf_accessor_read_index(prim.indices, i + k)
                                                  : i + k);
                if (mirrored)
                    std::swap(tri[1], tri[2]);
                out.indices.insert(out.indices.end(), tri, tri + 3);
            }
            if (!nrm) {
                // no normals in the file: each corner takes its faces' mean
                std::vector<glm::vec3> sum(out.verts.size() - first, glm::vec3(0.f));
                for (size_t i = out.indices.size() - (count / 3) * 3; i < out.indices.size(); i += 3) {
                    const glm::vec3 a = out.verts[out.indices[i]].pos;
                    const glm::vec3 face = glm::cross(out.verts[out.indices[i + 1]].pos - a,
                                                      out.verts[out.indices[i + 2]].pos - a);
                    for (int k = 0; k < 3; ++k)
                        sum[out.indices[i + k] - first] += face;
                }
                for (size_t v = 0; v < sum.size(); ++v)
                    if (glm::dot(sum[v], sum[v]) > 1e-20f)
                        out.verts[first + v].nrm = glm::normalize(sum[v]);
            }
        }
    }
    if (out.indices.empty()) {
        err = path + " has no triangles";
        return false;
    }
    out.lo = glm::vec3(std::numeric_limits<float>::max());
    out.hi = -out.lo;
    for (const auto& v : out.verts) {
        out.lo = glm::min(out.lo, v.pos);
        out.hi = glm::max(out.hi, v.pos);
    }
    return true;
}

namespace {

// Which joint chain is which, found from the joints' places.
struct Chains {
    int root = -1;
    std::vector<std::vector<int>> legs; // hip first
    std::vector<int> front;             // neck links, the head last
    int tail = -1;
    glm::vec3 forward { 0.f, 0.f, 1.f };
};

Chains findChains(const GlbModel& m)
{
    Chains c;
    const size_t n = m.joints.size();
    std::vector<std::vector<int>> kids(n);
    for (size_t i = 0; i < n; ++i)
        if (m.joints[i].parent >= 0)
            kids[size_t(m.joints[i].parent)].push_back(int(i));

    // per joint: the lowest point it carries, and the size of its subtree
    std::vector<float> lowest(n, std::numeric_limits<float>::max());
    for (const auto& v : m.verts)
        for (int k = 0; k < 4; ++k)
            if (v.weight[size_t(k)] > 0.5f)
                lowest[v.joint[size_t(k)]] = std::min(lowest[v.joint[size_t(k)]], v.pos.y);
    std::function<int(int)> size = [&](int j) {
        int s = 1;
        for (int k : kids[size_t(j)])
            s += size(k);
        return s;
    };
    int best = 0;
    for (size_t i = 0; i < n; ++i)
        if (m.joints[i].parent < 0 && size(int(i)) > best) {
            best = size(int(i));
            c.root = int(i);
        }
    if (c.root < 0)
        return c;

    // LEGS: a joint that carries the ground, and the single-child joints above it
    const float ground = m.lo.y + 0.12f * (m.hi.y - m.lo.y);
    std::vector<bool> inLeg(n, false);
    for (size_t i = 0; i < n; ++i) {
        if (lowest[i] > ground || int(i) == c.root || inLeg[i])
            continue;
        std::vector<int> chain { int(i) };
        for (int p = m.joints[i].parent;
             p >= 0 && p != c.root && kids[size_t(p)].size() == 1; p = m.joints[size_t(p)].parent)
            chain.insert(chain.begin(), p);
        bool taken = false;
        for (int k : chain)
            taken = taken || inLeg[size_t(k)];
        if (taken)
            continue;
        for (int k : chain)
            inLeg[size_t(k)] = true;
        c.legs.push_back(chain);
    }

    // FRONT: the longest chain off the root that is no leg (then the highest)
    int frontStart = -1, frontSize = 0;
    for (int k : kids[size_t(c.root)]) {
        if (inLeg[size_t(k)])
            continue;
        const int s = size(k);
        if (s > frontSize ||
            (s == frontSize && frontStart >= 0 && m.joints[size_t(k)].pos.y > m.joints[size_t(frontStart)].pos.y)) {
            frontStart = k;
            frontSize = s;
        }
    }
    for (int j = frontStart; j >= 0; j = kids[size_t(j)].size() == 1 ? kids[size_t(j)][0] : -1)
        c.front.push_back(j);

    // which way it faces: from the middle of the hips towards the front chain
    glm::vec3 middle = m.joints[size_t(c.root)].pos;
    if (!c.legs.empty()) {
        middle = glm::vec3(0.f);
        for (const auto& leg : c.legs)
            middle += m.joints[size_t(leg[0])].pos;
        middle /= float(c.legs.size());
    }
    if (!c.front.empty()) {
        const glm::vec3 d = m.joints[size_t(c.front.back())].pos - middle;
        c.forward = std::abs(d.x) > std::abs(d.z)
                        ? glm::vec3(d.x < 0.f ? -1.f : 1.f, 0.f, 0.f)
                        : glm::vec3(0.f, 0.f, d.z < 0.f ? -1.f : 1.f);
    }
    // TAIL: the other chain off the root that reaches furthest back
    float back = 0.f;
    for (int k : kids[size_t(c.root)]) {
        if (inLeg[size_t(k)] || k == frontStart)
            continue;
        const float behind = -glm::dot(m.joints[size_t(k)].pos - middle, c.forward);
        if (behind > back) {
            back = behind;
            c.tail = k;
        }
    }
    return c;
}

void turn(GlbModel& m, glm::vec3 forward)
{
    // the quarter turn about Y that takes `forward` to +Z
    auto apply = [&](glm::vec3 v) {
        if (forward.z < -0.5f)
            return glm::vec3(-v.x, v.y, -v.z);
        if (forward.x > 0.5f)
            return glm::vec3(-v.z, v.y, v.x);
        if (forward.x < -0.5f)
            return glm::vec3(v.z, v.y, -v.x);
        return v;
    };
    for (auto& v : m.verts) {
        v.pos = apply(v.pos);
        v.nrm = apply(v.nrm);
    }
    for (auto& j : m.joints)
        j.pos = apply(j.pos);
}

} // namespace

namespace {

// Ambient occlusion per vertex from the model's own triangles: rays over the
// hemisphere, a hand's breadth long, with the triangles sorted into buckets.
void bakeOcclusion(GlbModel& m)
{
    constexpr float kReach = 0.12f, kBucket = 0.04f;
    constexpr int kRays = 24;
    const glm::ivec3 dim = glm::ivec3(glm::floor((m.hi - m.lo) / kBucket)) + 1;
    if (int64_t(dim.x) * dim.y * dim.z > 4'000'000)
        return; // a very large model keeps its surfaces open
    std::vector<std::vector<uint32_t>> bucket(size_t(dim.x) * dim.y * dim.z);
    auto cellOf = [&](glm::vec3 p) {
        return glm::clamp(glm::ivec3(glm::floor((p - m.lo) / kBucket)), glm::ivec3(0), dim - 1);
    };
    auto at = [&](glm::ivec3 c) { return size_t(c.x) + size_t(dim.x) * (c.y + size_t(dim.y) * c.z); };
    for (uint32_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const glm::vec3 a = m.verts[m.indices[t]].pos, b = m.verts[m.indices[t + 1]].pos,
                        c = m.verts[m.indices[t + 2]].pos;
        const glm::ivec3 lo = cellOf(glm::min(a, glm::min(b, c))),
                         hi = cellOf(glm::max(a, glm::max(b, c)));
        for (int z = lo.z; z <= hi.z; ++z)
            for (int y = lo.y; y <= hi.y; ++y)
                for (int x = lo.x; x <= hi.x; ++x)
                    bucket[at({ x, y, z })].push_back(t);
    }
    parallelFor(m.verts.size(), [&](size_t vi) {
        GlbModel::Vertex& v = m.verts[vi];
        const glm::vec3 n = v.nrm;
        const glm::vec3 side = std::abs(n.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
        const glm::vec3 t1 = glm::normalize(glm::cross(n, side)), t2 = glm::cross(n, t1);
        const glm::vec3 from = v.pos + n * 0.002f;
        // BURIED? Walking straight up from the point, every part it is inside
        // is left once more than it is entered. (The nudge keeps the ray off
        // shared edges.)
        {
            const glm::vec3 o = from + glm::vec3(1.1e-5f, 0.f, 0.7e-5f);
            std::vector<uint32_t> above;
            const glm::ivec3 c = cellOf(o);
            for (int y = c.y; y < dim.y; ++y)
                above.insert(above.end(), bucket[at({ c.x, y, c.z })].begin(),
                             bucket[at({ c.x, y, c.z })].end());
            std::sort(above.begin(), above.end());
            above.erase(std::unique(above.begin(), above.end()), above.end());
            int inside = 0;
            for (uint32_t t : above) {
                const glm::vec3 a = m.verts[m.indices[t]].pos;
                const glm::vec3 e1 = m.verts[m.indices[t + 1]].pos - a,
                                e2 = m.verts[m.indices[t + 2]].pos - a;
                const float det = e1.z * e2.x - e1.x * e2.z; // also the face normal's y
                if (std::abs(det) < 1e-12f)
                    continue;
                const float px = o.x - a.x, pz = o.z - a.z;
                const float bu = (pz * e2.x - px * e2.z) / det;
                const float bv = (px * e1.z - pz * e1.x) / det;
                if (bu < 0.f || bv < 0.f || bu + bv > 1.f)
                    continue;
                if (a.y + bu * e1.y + bv * e2.y > o.y)
                    inside += det > 0.f ? 1 : -1;
            }
            if (inside > 0) {
                v.ao = 0.f;
                return;
            }
        }
        std::vector<uint32_t> near;
        const glm::ivec3 lo = cellOf(from - kReach), hi = cellOf(from + kReach);
        for (int z = lo.z; z <= hi.z; ++z)
            for (int y = lo.y; y <= hi.y; ++y)
                for (int x = lo.x; x <= hi.x; ++x)
                    near.insert(near.end(), bucket[at({ x, y, z })].begin(),
                                bucket[at({ x, y, z })].end());
        std::sort(near.begin(), near.end());
        near.erase(std::unique(near.begin(), near.end()), near.end());
        float closed = 0.f;
        for (int i = 0; i < kRays; ++i) {
            // cosine-weighted, evenly spread by the golden angle
            const float u = (float(i) + 0.5f) / float(kRays);
            const float r = std::sqrt(u), phi = float(i) * 2.39996323f;
            const glm::vec3 d = t1 * (r * std::cos(phi)) + t2 * (r * std::sin(phi)) +
                                n * std::sqrt(1.f - u);
            float nearest = kReach;
            for (uint32_t t : near) {
                const glm::vec3 a = m.verts[m.indices[t]].pos;
                const glm::vec3 e1 = m.verts[m.indices[t + 1]].pos - a,
                                e2 = m.verts[m.indices[t + 2]].pos - a;
                const glm::vec3 p = glm::cross(d, e2);
                const float det = glm::dot(e1, p);
                if (std::abs(det) < 1e-10f)
                    continue;
                const glm::vec3 s = from - a;
                const float bu = glm::dot(s, p) / det;
                if (bu < 0.f || bu > 1.f)
                    continue;
                const glm::vec3 q = glm::cross(s, e1);
                const float bv = glm::dot(d, q) / det;
                if (bv < 0.f || bu + bv > 1.f)
                    continue;
                const float hit = glm::dot(e2, q) / det;
                if (hit > 0.f && hit < nearest)
                    nearest = hit;
            }
            closed += 1.f - nearest / kReach; // a near surface closes more
        }
        v.ao = glm::clamp(1.f - closed / float(kRays), 0.f, 1.f);
    });
}

} // namespace

bool makeGlbActor(GlbModel model, float scale, GlbActor& out, std::string& err)
{
    out = GlbActor {};
    const Chains chains = model.joints.empty() ? Chains {} : findChains(model);
    turn(model, chains.forward);

    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (const auto& v : model.verts) {
        lo = glm::min(lo, v.pos);
        hi = glm::max(hi, v.pos);
    }
    for (auto& v : model.verts)
        v.pos = (v.pos - lo) * scale;
    for (auto& j : model.joints)
        j.pos = (j.pos - lo) * scale;
    model.lo = glm::vec3(0.f);
    model.hi = (hi - lo) * scale;
    bakeOcclusion(model);
    out.model = std::move(model);
    const GlbModel& m = out.model;
    out.boneOfJoint.assign(m.joints.size(), 0);
    if (chains.root < 0 || chains.legs.empty())
        return true; // nothing to walk with: it stands as modelled

    MicroRig& rig = out.rig;
    std::vector<int> mapped(m.joints.size(), -1);
    auto add = [&](int joint, BoneRole role, int parent, glm::vec3 tip) {
        MicroBone bone;
        bone.id = uint32_t(rig.bones.size() + 1);
        bone.name = m.joints[size_t(joint)].name;
        bone.a = m.joints[size_t(joint)].pos;
        bone.b = tip;
        if (glm::length(bone.b - bone.a) < 1e-3f)
            bone.b = bone.a + glm::vec3(0.f, 0.f, 0.02f);
        bone.radius = 0.05f * scale;
        bone.role = role;
        bone.parent = parent;
        mapped[size_t(joint)] = int(rig.bones.size());
        rig.bones.push_back(bone);
        return int(rig.bones.size()) - 1;
    };
    // the farthest point along `dir` among what a joint and its subtree carry
    auto reach = [&](int joint, glm::vec3 dir) {
        glm::vec3 tip = m.joints[size_t(joint)].pos;
        float far = 0.f;
        for (const auto& v : m.verts) {
            int j = v.weight[0] > 0.f ? int(v.joint[0]) : -1;
            while (j >= 0 && j != joint)
                j = m.joints[size_t(j)].parent;
            if (j < 0)
                continue;
            const float d = glm::dot(v.pos - m.joints[size_t(joint)].pos, dir);
            if (d > far) {
                far = d;
                tip = v.pos;
            }
        }
        return tip;
    };

    // The spine runs from the hind hips to the front hips, at the root's height.
    float back = std::numeric_limits<float>::max(), front = -back;
    glm::vec3 middle(0.f);
    for (const auto& leg : chains.legs) {
        const glm::vec3 hip = m.joints[size_t(leg[0])].pos;
        back = std::min(back, hip.z);
        front = std::max(front, hip.z);
        middle += hip / float(chains.legs.size());
    }
    const glm::vec3 rootPos = m.joints[size_t(chains.root)].pos;
    {
        MicroBone spine;
        spine.id = 1;
        spine.name = m.joints[size_t(chains.root)].name;
        spine.a = glm::vec3(middle.x, rootPos.y, back);
        spine.b = glm::vec3(middle.x, rootPos.y, std::max(front, back + 0.05f));
        spine.radius = 0.15f * scale;
        spine.role = BoneRole::Spine;
        mapped[size_t(chains.root)] = 0;
        rig.bones.push_back(spine);
    }
    auto sole = [&](int joint, glm::vec3 hip) {
        const glm::vec3 low = reach(joint, glm::vec3(0.f, -1.f, 0.f));
        return glm::vec3(hip.x, low.y, hip.z);
    };
    std::vector<std::pair<int, int>> lowers; // (leg joint index, its upper bone)
    for (size_t l = 0; l < chains.legs.size(); ++l) {
        const auto& leg = chains.legs[l];
        const glm::vec3 tip = leg.size() > 1 ? m.joints[size_t(leg[1])].pos
                                             : sole(leg[0], m.joints[size_t(leg[0])].pos);
        const int bone = add(leg[0], BoneRole::Leg, 0, tip);
        rig.bones[size_t(bone)].legIndex = int(l);
        if (leg.size() > 1)
            lowers.push_back({ int(l), bone });
    }
    rig.legCount = int(chains.legs.size());
    int above = 0;
    for (size_t i = 0; i < chains.front.size(); ++i) {
        const int j = chains.front[i];
        const bool head = i + 1 == chains.front.size();
        const glm::vec3 tip = head ? reach(j, glm::vec3(0.f, 0.f, 1.f))
                                   : m.joints[size_t(chains.front[i + 1])].pos;
        above = add(j, head ? BoneRole::Head : BoneRole::Neck, above, tip);
    }
    if (chains.tail >= 0)
        add(chains.tail, BoneRole::Tail, 0, reach(chains.tail, glm::vec3(0.f, 0.f, -1.f)));
    // the lower legs come LAST, like a derived rig's (clip ids keep meaning)
    for (const auto& [l, upper] : lowers) {
        const auto& leg = chains.legs[size_t(l)];
        const int bone = add(leg[1], BoneRole::LowerLeg, upper,
                             sole(leg[1], m.joints[size_t(leg[1])].pos));
        rig.bones[size_t(bone)].legIndex = l;
    }
    if (rig.bones.size() > size_t(kMicroMaxInfluences)) {
        err = "the skeleton needs " + std::to_string(rig.bones.size()) + " bones, the limit is " +
              std::to_string(kMicroMaxInfluences);
        return false;
    }
    // every other joint moves with the nearest bone above it
    for (size_t i = 0; i < m.joints.size(); ++i) {
        int j = int(i);
        while (j >= 0 && mapped[size_t(j)] < 0)
            j = m.joints[size_t(j)].parent;
        out.boneOfJoint[i] = j >= 0 ? mapped[size_t(j)] : 0;
    }
    rig.center = glm::vec3(middle.x, rootPos.y, middle.z);
    rig.length = rig.bones[0].b.z - rig.bones[0].a.z;
    return true;
}

std::vector<GlbGpuVertex> glbGpuVertices(const GlbActor& actor, glm::vec3 offset)
{
    auto unorm = [](float f) { return uint32_t(std::lround(glm::clamp(f, 0.f, 1.f) * 255.f)); };
    auto snorm = [](float f) { return int8_t(std::lround(glm::clamp(f, -1.f, 1.f) * 127.f)); };
    std::vector<GlbGpuVertex> out;
    out.reserve(actor.model.verts.size());
    for (const auto& v : actor.model.verts) {
        GlbGpuVertex g;
        g.pos = v.pos + offset;
        // never fully closed: a seam between two parts must not turn black
        g.normal = { snorm(v.nrm.x), snorm(v.nrm.y), snorm(v.nrm.z),
                     snorm(glm::mix(0.55f, 1.f, v.ao)) };
        g.color = unorm(std::sqrt(std::max(v.color.r, 0.f))) |
                  (unorm(std::sqrt(std::max(v.color.g, 0.f))) << 8) |
                  (unorm(std::sqrt(std::max(v.color.b, 0.f))) << 16) | (unorm(v.rough) << 24);
        if (!actor.rig.bones.empty()) {
            // two joints may fold into one bone: add them up
            float w[kMicroMaxInfluences] = {};
            for (int k = 0; k < 4; ++k)
                if (v.weight[size_t(k)] > 0.f)
                    w[actor.boneOfJoint[v.joint[size_t(k)]]] += v.weight[size_t(k)];
            int slot = 0;
            for (int b = 0; b < kMicroMaxInfluences && slot < 4; ++b)
                if (w[b] > 1.f / 255.f) {
                    g.bone[size_t(slot)] = uint8_t(b);
                    g.weight[size_t(slot)] = uint8_t(unorm(w[b]));
                    ++slot;
                }
        }
        out.push_back(g);
    }
    return out;
}

} // namespace vf::voxel
