// micro_objects.cpp - load "role":"micro" layers into SEPARATE micro SVO worlds.
//
// A micro layer is a high-detail object authored on its OWN fine lattice (a 30
// cm vase at 5 mm voxels). It is deliberately NOT merged into the world record
// set: the world lattice is fixed at 0.1 m and merging would quantise the object
// away. Instead each micro layer becomes its own SVO world (micro_svo.hpp) that
// MicroSvoPass owns and renders as a GPU overlay.
//
// What is loaded, and where it lives:
//   manifest "role":"micro" -> MicroField -> MicroWorld -> MicroSvoPass
// The world path never sees any of it: no VoxelField, no ChunkStore, no SVO
// pool, no live-edit overlay. A carve through the base world cannot disturb it,
// and it cannot be resampled onto the world lattice by accident (guarded in
// layered_world.cpp).
#include "game/player.hpp"
#include "app/app.hpp"
#include "game/walk_path.hpp"

#include "voxel/parallel_for.hpp"
#include "voxel/fur_cards.hpp"
#include "voxel/glb_mesh.hpp"
#include "voxel/micro_mesh.hpp"
#include "voxel/surfelize.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <spdlog/spdlog.h>

namespace vf {
namespace app {

namespace {

// The rig's cache path: the layer's file with its extension replaced
// ("micro/alpaca.vxw" -> "micro/alpaca.rig").
std::string rigCachePath(const std::string& dir, const std::string& file)
{
    std::string stem = file;
    const size_t slash = stem.find_last_of('/');
    const std::string name = slash == std::string::npos ? stem : stem.substr(slash + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos)
        stem = stem.substr(0, stem.size() - (name.size() - dot));
    return dir + "/" + stem + ".rig";
}

// A file's modification time as a number, so the rig cache can tell whether
// the layer it was derived from has changed.
uint64_t fileStamp(const std::string& path)
{
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(path, ec);
    if (ec)
        return 0;
    return uint64_t(t.time_since_epoch().count());
}

} // namespace
void App::bakeMeshSun(std::vector<glm::vec4>& verts) const
{
    const glm::vec3 sun = glm::vec3(m_sunDir);
    // Unique 4 cm corners first, marches in parallel over that list, then
    // scatter. Same representative point per key and the same pure visibility
    // function, so the baked bytes are unchanged - only the scheduling
    // differs: per-item serial baking was the micro-load tail (one item's
    // 7-ray marches running alone while the other cores idled).
    std::map<std::array<int, 3>, uint32_t> keyOf;
    std::vector<glm::vec3> corners;
    std::vector<uint32_t> vertCorner(verts.size());
    for (size_t vi = 0; vi < verts.size(); ++vi) {
        const glm::ivec3 q =
            glm::ivec3(glm::round(glm::vec3(verts[vi]) * 25.0f));
        const std::array<int, 3> key { q.x, q.y, q.z };
        const auto it = keyOf.find(key);
        if (it == keyOf.end()) {
            const uint32_t id = uint32_t(corners.size());
            keyOf.emplace(key, id);
            corners.push_back(glm::vec3(verts[vi]));
            vertCorner[vi] = id;
        } else {
            vertCorner[vi] = it->second;
        }
    }
    std::vector<float> vis(corners.size());
    const auto& field = m_layers.field();
    vf::voxel::parallelFor(corners.size(), [&](size_t i) {
        vis[i] = vf::voxel::bakedSunVisibility(field, corners[i], sun);
    });
    for (size_t vi = 0; vi < verts.size(); ++vi) {
        glm::vec4& v = verts[vi];
        v.w = glm::uintBitsToFloat(vf::voxel::meshVertexSun(
            glm::floatBitsToUint(v.w), vis[vertCorner[vi]]));
    }
}

// Load every enabled micro layer and hand the resulting worlds to the GPU pass.
// Called at startup and on every world reload (a manifest edit can add, remove
// or reposition one). Cheap: a micro layer is a few thousand cells, so this is
// milliseconds, not the world bake's seconds.

void App::loadMicroObjects()
{
    std::vector<vf::voxel::worldfile::WorldLayer> layers;
    if (!vf::voxel::worldfile::loadManifest(m_manifestPath, layers)) {
        spdlog::warn("micro: cannot read manifest {} - no micro objects",
                     m_manifestPath);
        m_microSvoPass.setMicroWorlds({});
        m_microFields.clear();
        m_microOccluders.clear();
        m_furObjects.clear();
        m_furIndexOfMicro.clear();
        m_furSourceField.clear();
        m_furPass.setObjects({});
        return;
    }
    const std::string dir = std::filesystem::path(m_manifestPath).parent_path().string();
    // the scenery may name which materials grow a coat
    if (auto coats = vf::voxel::worldfile::loadFurMaterials(m_manifestPath); !coats.empty())
        m_furMaterials = std::move(coats);
    // run-only layers (game props) ride along after the manifest's own
    layers.insert(layers.end(), m_extraMicroLayers.begin(), m_extraMicroLayers.end());
    // a broken machine in the game: another file, standing still
    for (auto& l : layers) {
        const auto o = m_microOverrides.find(l.name);
        if (o != m_microOverrides.end()) {
            l.file = o->second.file;
            l.behaviour = o->second.behaviour;
        }
    }

    std::vector<glm::vec3> occluderOffsets;
    std::vector<glm::mat4> sourceFromRest;
    std::vector<std::string> occluderFiles;
    std::vector<std::string> behaviourFiles;
    std::vector<std::string> commandFiles;
    std::vector<vf::voxel::MicroRig> microRigs;
    std::vector<vf::voxel::MicroWorld> worlds;
    // A layer whose manifest names a `meshSource` is drawn from its MESH, not
    // from the traced field. The vertices cannot go up until every world has
    // been compacted into the pass (a world with an empty chunk grid is
    // skipped, so the GPU index is not the manifest index), so they are
    // collected here and uploaded after setMicroWorlds.
    std::vector<std::pair<size_t, std::vector<glm::vec4>>> pendingMeshes;
    // One entry per layer, parallel to `worlds`, carrying the MESH the layer
    // was loaded from (for picking and diagnostics). Empty for a traced layer.
    std::vector<MicroMeshData> meshes;
    struct FurStat { std::string file; size_t cards; double ms; int bones; };
    std::vector<FurStat> furStats;
    // VF_FUR=0 turns the fur off. It is the escape hatch: with the cards
    // gone the pass never dispatches and the frame is byte-identical to the
    // frame without the feature.
    const bool furEnabled = getenv("VF_FUR") == nullptr || atoi(getenv("VF_FUR")) != 0;
    int microWorldCount = 0;
    m_microFields.clear();
    m_microHidden.clear(); // every world starts shown
    m_microOccluders.clear();
    m_furObjects.clear();
    m_furIndexOfMicro.clear();
    m_furSourceField.clear();
    m_glbCoats.clear();
    // RESERVE before anything points into this vector. A push_back that
    // reallocates moves the fields, and every MicroOccluder::field pointer
    // would dangle - measured: the surfel bake's micro march read a garbage
    // `voxel` of 0 and the step became 0, so the march never advanced and a
    // --shot spun at 810 % CPU for minutes.
    m_microFields.reserve(layers.size());
    // What a layer needs from its own files alone (records, field, tree, mesh) is made
    // on all cores; everything the layers share is then filled in layer order below.
    struct Prepared {
        const vf::voxel::worldfile::WorldLayer* layer = nullptr;
        bool ok = false;
        glm::vec3 offset { 0.0f };
        float scale = 1.0f;
        size_t voxelCount = 0;
        vf::voxel::MicroField field;
        vf::voxel::MicroWorld world;
        MicroMeshData mesh;
        std::vector<glm::vec4> verts;
        std::shared_ptr<vf::voxel::GlbActor> glb; // a glTF model, not voxels
        std::shared_ptr<vf::voxel::GlbActor> dry; // and its second look, if any
        // The load transform inverted: REST world position -> the source
        // file's own frame (Z up, metres), where reference cameras and
        // silhouettes are authored (tools/sophia_face/fit.json). Identity for
        // a traced voxel layer.
        glm::mat4 sourceFromRest { 1.f };
    };
    std::vector<vf::MicroSvoPass::GlbUpload> pendingGlb;
    std::vector<Prepared> prepared;
    for (const auto& l : layers) {
        // the studio's stage is empty but for its target (--anim-world keeps all)
        if (m_studio.active && !m_studio.overWorld && !m_studio.layerFile.empty() &&
            l.file != m_studio.layerFile)
            continue;
        if (l.role == "micro" && l.enabled) {
            prepared.emplace_back();
            prepared.back().layer = &l;
        }
    }
    vf::voxel::parallelFor(prepared.size(), [&](size_t index) {
        Prepared& p = prepared[index];
        const auto& l = *p.layer;
        const std::string path = dir + "/" + l.file;
        // A GLB layer is its MESH: no records, no field to shade from, no
        // tree. The file brings surface, colours, weights and joints.
        if (l.file.ends_with(".glb")) {
            auto actor = std::make_shared<vf::voxel::GlbActor>();
            vf::voxel::GlbModel model;
            std::string gerr;
            const float grow = l.scale > 0.0f ? l.scale : 1.0f;
            if (!vf::voxel::loadGlb(path, model, gerr) ||
                !vf::voxel::makeGlbActor(std::move(model), grow, *actor, gerr)) {
                spdlog::error("micro: layer '{}': {}", l.file, gerr);
                return;
            }
            for (const std::string& w : actor->model.warnings)
                spdlog::warn("micro: '{}': {}", l.file, w);
            if (!l.dryFile.empty()) {
                auto second = std::make_shared<vf::voxel::GlbActor>();
                vf::voxel::GlbModel m2;
                if (!vf::voxel::loadGlb(dir + "/" + l.dryFile, m2, gerr) ||
                    !vf::voxel::makeGlbActor(std::move(m2), grow, *second, gerr, &actor->origin))
                    spdlog::error("micro: layer '{}': {}", l.file, gerr);
                else if (second->boneOfJoint != actor->boneOfJoint)
                    spdlog::error("micro: '{}' has other joints than '{}' - not used",
                                  l.dryFile, l.file);
                else
                    p.dry = std::move(second);
            }
            if (l.rotDeg != 0.0f || l.rotX != 0.0f || l.rotZ != 0.0f)
                spdlog::warn("micro: '{}': the manifest rotation is not applied to a glTF "
                             "model", l.file);
            const glm::vec3 size = actor->model.hi;
            glm::vec3 offset { l.pos[0], l.pos[1], l.pos[2] };
            if (offset == glm::vec3(0.0f))
                offset.y = vf::voxel::sharedHeightmap().sample(0.5f * size.x, 0.5f * size.z);
            // What the GAME needs to know of its volume - to walk into it, to
            // pick it, to stand it on the ground and turn it about its middle:
            // a coarse box. It is never drawn.
            constexpr float kCell = 0.05f;
            vf::voxel::WorldFileData box;
            box.meta.voxelSize = kCell;
            const glm::ivec3 n = glm::max(glm::ivec3(1), glm::ivec3(glm::round(
                glm::vec3(size.x, 0.8f * size.y, size.z) / kCell)));
            for (int z = 0; z < n.z; ++z)
                for (int y = 0; y < n.y; ++y)
                    for (int x = 0; x < n.x; ++x) {
                        vf::voxel::VoxelRecord r;
                        r.x = uint16_t(x);
                        r.y = uint16_t(y);
                        r.z = uint16_t(z);
                        box.voxels.push_back(r);
                    }
            if (!vf::voxel::buildMicroField(box.voxels, box.meta, p.field, &gerr)) {
                spdlog::error("micro: layer '{}': {}", l.file, gerr);
                return;
            }
            p.world.meshOnly = true;
            p.world.voxel = 0.015f; // the ground contact's slack, nothing else
            p.world.worldMin = offset;
            p.world.worldMax = offset + size;
            // INVERSE LOAD TRANSFORM: rest = offset + (fileTurn * raw - origin)
            // * grow, and the source frame is the raw glTF turned back to Z up
            // (source = (raw.x, -raw.z, raw.y)). So
            //   source = Gt * fileTurn^T * ((rest - offset)/grow + origin).
            {
                const glm::mat3 Gt(glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f, 0.f, 1.f),
                                   glm::vec3(0.f, -1.f, 0.f));
                const glm::mat3 R = Gt * glm::transpose(actor->fileTurn);
                glm::mat4 M(1.f);
                for (int c = 0; c < 3; ++c)
                    M[c] = glm::vec4(R[c] * (1.f / grow), 0.f);
                M[3] = glm::vec4(R * (actor->origin - offset / grow), 1.f);
                p.sourceFromRest = M;
            }
            p.glb = std::move(actor);
            p.offset = offset;
            p.scale = grow;
            p.ok = true;
            return;
        }
        vf::voxel::WorldFileData data;
        if (!vf::voxel::worldfile::read(path, data)) {
            spdlog::error("micro: cannot read layer '{}'", l.file);
            return;
        }
        // A micro layer MUST be finer than the world lattice. If it is not, it
        // is almost certainly a world object mis-tagged, and baking it here
        // would silently render it as a separate duplicate of world geometry.
        if (data.meta.voxelSize >= vf::voxel::VOXEL) {
            spdlog::error("micro: layer '{}' has voxelSize {} >= world voxel {} - "
                          "refusing (a micro layer must be finer than the world "
                          "lattice; did you mean role \"object\"?)",
                          l.file, data.meta.voxelSize, vf::voxel::VOXEL);
            return;
        }
        // PLACEMENT. A micro layer's `pos` is the world position of the
        // object's MIN CORNER (unlike a world layer, where it is an offset of
        // the layer's centred lattice), and the rotation is about the
        // object's bottom-centre pivot - the same pivot the world uses, so
        // "yaw about the base" means the same thing in both.
        //
        // The rotation is applied to the RECORDS on the fine lattice, with a
        // destination-driven map so the rotated shape keeps its solidity.
        //
        // The pivot must stay put in world space while the shape spins about
        // it, and the rotation moves the shape's min corner - so the world
        // offset is corrected by exactly that shift. With no rotation the
        // shift is zero and the offset is `pos`, unchanged.
        std::vector<vf::voxel::VoxelRecord> placed = data.voxels;
        glm::ivec3 minShift(0);
        if (l.rotDeg != 0.0f || l.rotX != 0.0f || l.rotZ != 0.0f) {
            if (!vf::voxel::rotateMicroRecords(data.voxels, data.meta, l.rotDeg,
                                                l.rotX, l.rotZ, placed, minShift))
                placed = data.voxels; // nothing to rotate (empty layer)
        }
        // SIZE. A micro layer's "scale" grows the object about its base
        // centre: the cells keep their lattice and simply become larger, so a
        // lamp twice the size stays standing on the same spot. Everything built
        // from the field below (shading, rig, collision, shadows) follows.
        const float unit = data.meta.voxelSize;
        const float scale = l.scale > 0.0f ? l.scale : 1.0f;
        glm::vec3 grownBy { 0.0f };
        if (scale != 1.0f && !placed.empty()) {
            glm::ivec2 lo(INT32_MAX), hi(INT32_MIN);
            for (const auto& r : placed) {
                lo = glm::min(lo, glm::ivec2(r.x, r.z));
                hi = glm::max(hi, glm::ivec2(r.x, r.z));
            }
            const glm::vec2 foot = glm::vec2(hi - lo + 1) * unit;
            grownBy = glm::vec3(foot.x, 0.0f, foot.y) * (0.5f * (scale - 1.0f));
            data.meta.voxelSize = unit * scale;
            if (data.meta.voxelSize >= vf::voxel::VOXEL) {
                spdlog::error("micro: layer '{}' scaled by {} reaches the world "
                              "voxel size - refusing", l.file, scale);
                return;
            }
        }
        vf::voxel::MicroField& field = p.field;
        std::string err;
        if (!vf::voxel::buildMicroField(placed, data.meta, field, &err)) {
            spdlog::error("micro: layer '{}': {}", l.file, err);
            return;
        }
        // Placement. A micro layer's records live in its OWN coordinate system,
        // so `pos` is the world position of the object's local min corner
        // (unlike an object layer, where it offsets already-placed lattice
        // records). Default placement sits the base on the terrain so a dropped
        // -in vase is not floating.
        glm::vec3 offset { l.pos[0], l.pos[1], l.pos[2] };
        // Keep the pivot fixed: the rotation moved the shape's min corner by
        // minShift cells, so the world offset moves with it.
        offset += glm::vec3(minShift) * unit;
        offset -= grownBy;
        if (l.pos[0] == 0.0f && l.pos[1] == 0.0f && l.pos[2] == 0.0f) {
            const float h =
                vf::voxel::sharedHeightmap().sample(offset.x + 0.5f * field.extent().x,
                                                     offset.z + 0.5f * field.extent().z);
            offset.y = h;
        }
        vf::voxel::MicroWorld& world = p.world;
        vf::voxel::synthesizeMicroSvo(field, offset, world);
        // THE MESH SIDE-CAR. A layer that names a `meshSource` is drawn from
        // its MESH, posed on the GPU by the rig, with the field demoted to the
        // SHADING source (material, texture, normal, AO, self-shadow). That is
        // what removes the traced path's hole / notch / ghost failure class:
        // the surface is the mesh's, so an inverse bone map can no longer
        // invent geometry that is not there.
        {
            MicroMeshData md;
            if (!l.meshSource.empty()) {
                if (l.rotDeg != 0.0f || l.rotX != 0.0f || l.rotZ != 0.0f) {
                    // The manifest rotation is applied to the RECORDS before
                    // the field is built, so the field's frame is the rotated
                    // one while the mesh is authored unrotated. Pose a mesh in
                    // the wrong frame and every material lookup misses, so
                    // until the rotation is applied to the mesh as well this
                    // layer stays traced.
                    spdlog::warn("micro: '{}' declares a mesh AND a manifest "
                                 "rotation; the mesh is authored in the unrotated "
                                 "frame - leaving the layer traced",
                                 l.file);
                } else if (!world.chunkGrid.empty()) {
                    // The skin is the layer's sibling: micro/alpaca.vxw ->
                    // micro/alpaca.skin. The mesh path is relative to the
                    // manifest, like every other asset path in it.
                    std::string skinPath = path;
                    const size_t sdot = skinPath.find_last_of('.');
                    const size_t sslash = skinPath.find_last_of('/');
                    if (sdot != std::string::npos &&
                        (sslash == std::string::npos || sdot > sslash))
                        skinPath = skinPath.substr(0, sdot);
                    skinPath += ".skin";
                    std::string meshPath = l.meshSource;
                    // Mesh SOURCES are library references (assets/models/…),
                    // even though the manifest now lives in a scenery: try the
                    // manifest dir first (a scenery may carry its own mesh),
                    // then the shared library - same contract as the texture
                    // table. Pre-scenery builds resolved against the manifest
                    // dir only, which was assets/ then.
                    if (!meshPath.empty() && meshPath[0] != '/')
                        meshPath = vf::voxel::scenery::resolveShared(dir + "/",
                                                                     meshPath);
                    vf::voxel::MicroMesh mesh;
                    std::string merr;
                    // The axis the FILE was authored in. Y-up is the engine's
                    // object frame; "z" is a DCC export and is rotated into it
                    // before the skin is measured (see UpAxis).
                    vf::voxel::UpAxis up = vf::voxel::UpAxis::Y;
                    if (l.meshUp == "z" || l.meshUp == "Z")
                        up = vf::voxel::UpAxis::Z;
                    else if (!l.meshUp.empty() && l.meshUp != "y" &&
                             l.meshUp != "Y")
                        spdlog::warn("micro: '{}' declares meshUp \"{}\" - "
                                     "expected \"y\" or \"z\"; assuming y",
                                     l.file, l.meshUp);
                    if (!vf::voxel::loadMicroMesh(meshPath, skinPath, mesh, &merr,
                                                  up)) {
                        spdlog::error("micro: '{}': {}", l.file, merr);
                    } else {
                        // the mesh grows with its field, from the same corner
                        if (scale != 1.0f) {
                            for (glm::vec3& v : mesh.rest)
                                v *= scale;
                            for (vf::voxel::MeshTri& t : mesh.tris)
                                for (glm::vec3& v : t.v)
                                    v *= scale;
                        }
                        // PER-VERTEX APPEARANCE. The field's surface and the
                        // mesh's surface disagree by up to a cell, so a
                        // fragment-time lookup MISSES near every edge - and a
                        // miss has no correct fallback (`microSurface` refuses
                        // a mesh world), which renders flat grey. Resolve the
                        // material and AO once per vertex at load, where the
                        // search can be widened and a miss counted.
                        // A DOOR takes the sun as the wall beside it does:
                        // baked from the exact world, per vertex. The coarse
                        // volume the shader can march (0.4 m) only painted
                        // blobs on it. The drawn copy is cut finer for that.
                        // Furniture marked "baked" takes the same path.
                        const bool bakeSun = (l.behaviour.rfind("hinge", 0) == 0 ||
                                              l.behaviour.rfind("baked", 0) == 0) &&
                                             m_layers.loaded();
                        vf::voxel::MicroMesh drawn = mesh;
                        if (bakeSun)
                            vf::voxel::subdivideMicroMesh(drawn, 0.09f);
                        vf::voxel::MeshAppearanceStats ast;
                        vf::voxel::assignMicroMeshAppearance(field, drawn, &ast);
                        if (ast.missed > 0)
                            spdlog::warn("micro: '{}' {} of {} mesh vertices had "
                                         "no rest solid within 2 cells - they keep "
                                         "the field lookup",
                                         l.file, ast.missed, ast.vertices);
                        else
                            spdlog::info("micro: '{}' per-vertex appearance on "
                                         "{} vertices ({} fell back)",
                                         l.file, ast.assigned, ast.missed);
                        // ANCHORED frame: the field's local frame plus the
                        // layer's placement - the very frame the rig's joints
                        // were shifted into above, so `microRebone` (R*p + t)
                        // poses a vertex against the same joints the shading
                        // lookups use.
                        std::vector<glm::vec4> verts(drawn.rest.size());
                        for (size_t vi = 0; vi < drawn.rest.size(); ++vi)
                            verts[vi] = vf::voxel::meshVertexRecord(drawn, vi, offset);
                        if (bakeSun)
                            bakeMeshSun(verts);
                        p.verts = std::move(verts);
                        md.deformedVerts = mesh.rest;
                        md.restVerts = mesh.rest;
                        md.skinBone = mesh.bone;
                        md.tris = mesh.tris;
                        md.meshPath = meshPath;
                        md.skinPath = skinPath;
                        md.active = true;
                        spdlog::info("micro: '{}' raster-owned from {} ({} verts, "
                                     "{} tris)",
                                     l.file, meshPath, mesh.rest.size(),
                                     mesh.tris.size());
                        // The COAT's bone comes from `MicroRig::boneAt`, the
                        // same capsule rule the `.skin` side-car is derived
                        // from (`vf_micro_skin`), so body and fur share ONE
                        // ownership. There used to be a second, coarse grid
                        // here (a 0.1 m cell holding the lowest-index vertex'
                        // bone, expanded by one cell): a cell straddling a
                        // bone seam handed every card in it the wrong bone, so
                        // the clumps followed a transform up to 10 cm off and
                        // peeled off the body during a graze. The rule is
                        // exact and per-point; there is nothing to index.
                    }
                }
            }
            p.mesh = std::move(md);
        }
        p.offset = offset;
        p.scale = scale;
        p.voxelCount = data.voxels.size();
        p.ok = true;
    });
    for (Prepared& p : prepared) {
        if (!p.ok)
            continue;
        const auto& l = *p.layer;
        const std::string path = dir + "/" + l.file;
        const glm::vec3 offset = p.offset;
        const float scale = p.scale;
        vf::voxel::MicroField& field = p.field;
        vf::voxel::MicroWorld& world = p.world;
        meshes.push_back(std::move(p.mesh));
        if (!p.verts.empty())
            pendingMeshes.emplace_back(size_t(microWorldCount), std::move(p.verts));
        // The SKELETON. It is DERIVED from the object's own voxels, so a
        // newly imported model animates too - nothing here knows what an
        // alpaca is. Deriving it is a pass over the voxels, so the result is
        // CACHED next to the layer and read back on every later load; the
        // cache carries the layer's signature, so an edited or re-imported
        // layer invalidates it.
        if (p.glb) {
            // the file's own joints, placed like a derived rig
            vf::voxel::MicroRig rig = p.glb->rig;
            vf::voxel::placeMicroRig(rig, offset);
            world.rig = rig;
            microRigs.push_back(rig);
            // Face anchors in the verts' anchored frame (glbGpuVertices adds
            // `offset`): rest joint + offset, by joint name when present.
            auto faceJoint = [&](const char* n, float radius) {
                for (const auto& j : p.glb->model.joints)
                    if (j.name == n)
                        return glm::vec4(j.pos + offset, radius);
                return glm::vec4(0.f);
            };
            pendingGlb.push_back({ size_t(microWorldCount),
                                   vf::voxel::glbGpuVertices(*p.glb, offset, l.weathered),
                                   p.glb->model.indices,
                                   vf::voxel::glbAlbedoTexture(p.glb->model),
                                   vf::voxel::glbNormalTexture(p.glb->model),
                                   faceJoint("jaw", p.glb->model.jawPainted ? -0.11f : 0.11f),
                                   faceJoint("eye_l", p.glb->model.hasEyeballs ? -0.045f : 0.045f),
                                   faceJoint("eye_r", p.glb->model.hasEyeballs ? -0.045f : 0.045f), faceJoint("head", 0.14f) });
            if (p.dry) {
                auto& u = pendingGlb.back();
                // dry: hardly any of the wet shine and grime
                u.altVerts = vf::voxel::glbGpuVertices(*p.dry, offset, l.weathered * 0.2f);
                u.altIndices = p.dry->model.indices;
                u.altAlbedo = vf::voxel::glbAlbedoTexture(p.dry->model);
                u.altNormal = vf::voxel::glbNormalTexture(p.dry->model);
            }
        } else {
            vf::voxel::MicroRig rig;
            vf::voxel::MicroBehaviour kindOf;
            const bool airborne = kindOf.configure(l.behaviour) &&
                                  kindOf.kind != vf::voxel::MicroBehaviour::Kind::Grazer;
            const std::string rigPath = rigCachePath(dir, l.file);
            std::error_code ec;
            const uint64_t lsize = std::filesystem::file_size(path, ec);
            // a rig derived at one size does not fit the object at another
            uint64_t lmtime = fileStamp(path);
            if (scale != 1.0f) {
                uint32_t bits = 0;
                std::memcpy(&bits, &scale, sizeof(bits));
                lmtime ^= uint64_t(bits) * 0x9E3779B97F4A7C15ull;
            }
            // The authored override (micro/<name>.rig.json) wins over the
            // binary cache when its signature matches: it carries the
            // adjustable bone radius and any hand edits. The cache is only a
            // convenience.
            std::string overridePath = rigPath + ".json";
            if (kindOf.rigid) {
                // moves as one piece: no skeleton at all
            } else if (airborne) {
                // a flyer's wings are measured, not derived; a spinner is rigid
                if (kindOf.kind == vf::voxel::MicroBehaviour::Kind::Soar)
                    rig = vf::voxel::makeFlyerRig(field);
            } else if (!vf::voxel::readMicroRigOverride(overridePath, rig, lsize, lmtime)) {
                if (!vf::voxel::readMicroRigCache(rigPath, rig, lsize, lmtime)) {
                    if (vf::voxel::deriveMicroRig(field, rig)) {
                        vf::voxel::writeMicroRigCache(rigPath, rig, lsize, lmtime);
                        spdlog::info("micro: derived a rig for '{}' ({} bones, "
                                     "{} legs) and cached it at {}",
                                     l.file, rig.bones.size(), rig.legCount,
                                     rigPath);
                    }
                } else {
                    spdlog::info("micro: rig cache hit for '{}'", l.file);
                }
            } else {
                spdlog::info("micro: rig override hit for '{}' (radius editable)", l.file);
            }
            // The rig's points come from the FIELD's frame (the cells the
            // object is made of), but the shader looks the bones up in the
            // object's ANCHORED frame - the field's frame plus the
            // placement. Shifting them here keeps the two in step; the cache
            // keeps the field-frame rig, so the shift is applied after it is
            // read either way.
            vf::voxel::placeMicroRig(rig, offset);
            world.rig = rig;
            microRigs.push_back(rig);
        }
        // Keep the field so the world's BAKED surfel shadow can cast onto the
        // world from it (see MicroOccluder). The AABB is the field's own
        // extent, which already includes the air margin - a ray that misses it
        // cannot touch the object.
        m_microFields.push_back(field);
        occluderOffsets.push_back(offset);
        sourceFromRest.push_back(p.sourceFromRest);
        occluderFiles.push_back(l.file);
        behaviourFiles.push_back(l.behaviour);
        commandFiles.push_back(l.command);
        // The FUR CARDS. A micro object whose material grows fur (21,
        // `fleece`) gets a coat of hair cards; the vase and the urn do not,
        // and the fur pass stays empty for them.
        //
        // The cards are generated in the field's LOCAL frame, so the layer's
        // world placement and the live rotation preview are applied by the
        // shader exactly as the micro overlay applies them to the field -
        // the fur and the body can never drift apart.
        int furIndex = -1;
        size_t nCards = 0;
        double furMs = 0.0;
        int nBones = 0;
        // Her dry hair: its strands as cards (the second look's ribbons then
        // stay out of the opaque draw; without fur they are drawn as they are).
        if (p.dry && furEnabled && p.layer->fur.empty()) {
            const int self = int(m_microFields.size()) - 1;
            m_glbCoats[self] = { p.dry, "__hair__" };
            furIndex = growGlbFur(self, offset);
            if (furIndex >= 0) {
                nCards = m_furObjects[size_t(furIndex)].cards.size();
                nBones = m_furObjects[size_t(furIndex)].boneCount;
                for (auto& g : pendingGlb)
                    if (g.world == size_t(microWorldCount) && !g.altIndices.empty()) {
                        std::vector<uint32_t> kept;
                        kept.reserve(g.altIndices.size());
                        for (size_t t = 0; t + 2 < g.altIndices.size(); t += 3)
                            if (!vf::voxel::hairStrandTriangle(*p.dry, t))
                                kept.insert(kept.end(), g.altIndices.begin() + long(t),
                                            g.altIndices.begin() + long(t) + 3);
                        spdlog::info("fur: '{}' hair -> {} cards; {} of {} triangles stay opaque",
                                     l.file, nCards, kept.size() / 3, g.altIndices.size() / 3);
                        g.altIndices = std::move(kept);
                    }
            }
        }
        if (p.glb && furEnabled && !p.layer->fur.empty()) {
            const int self = int(m_microFields.size()) - 1;
            m_glbCoats[self] = { p.glb, p.layer->fur };
            furIndex = growGlbFur(self, offset);
            if (furIndex >= 0) {
                nCards = m_furObjects[size_t(furIndex)].cards.size();
                nBones = m_furObjects[size_t(furIndex)].boneCount;
                spdlog::info("fur: '{}' -> {} cards, {} bones", l.file, nCards, nBones);
            }
        }
        if (furEnabled && !world.chunkGrid.empty()) {
            const auto t0 = std::chrono::steady_clock::now();
            furIndex = growFurCards(field, offset, microRigs.back(), nullptr);
            furMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
            if (furIndex >= 0) {
                nCards = m_furObjects[size_t(furIndex)].cards.size();
                nBones = m_furObjects[size_t(furIndex)].boneCount;
                spdlog::info("fur: '{}' -> {} cards, {} bones ({:.1f} ms)", l.file, nCards, nBones, furMs);
            }
        }
        furStats.push_back({l.file, nCards, furMs, nBones});
        spdlog::info("micro: '{}' -> {} voxels on a {:.3f} m lattice ({}x{}x{} cells), "
                     "gridN {}, {} bricks, {:.1f} KB",
                     l.file, p.voxelCount, field.voxel, field.dim.x, field.dim.y,
                     field.dim.z, world.gridN, world.brickCount(),
                     double(world.bytes()) / 1024.0);
        // The micro pass indexes the worlds it accepted (a world with an
        // empty chunk grid is skipped), so the fur index mapping has to use
        // the SAME count or the preview would land on the wrong object.
        if (!world.chunkGrid.empty() || world.meshOnly) {
            m_furIndexOfMicro.push_back(furIndex);
            m_furSourceField.push_back(furIndex >= 0 ? int(m_microFields.size()) - 1 : -1);
            ++microWorldCount;
        }
        worlds.push_back(std::move(world));
    }
    // THE STUDIO'S TARGET. The editor animates ONE micro layer, named by
    // --anim-layer, and it used to bind to index 0 - which in the shipped
    // manifest is the VASE. So "--anim-layer micro/alpaca.vxw" framed the
    // vases, drove the vase's behaviour and showed the vase's (empty) clip
    // set, while the panel header said "Object: micro/alpaca.vxw". Resolve
    // the name against the loaded layers ONCE, here, and let every studio
    // site use the resolved index.
    m_studio.targetIndex = -1;
    if (m_studio.active) {
        auto baseName = [](const std::string& p) {
            const size_t s = p.find_last_of('/');
            return s == std::string::npos ? p : p.substr(s + 1);
        };
        const std::string want = m_studio.layerFile;
        int hit = -1;
        bool ambiguous = false;
        for (size_t i = 0; i < occluderFiles.size(); ++i) {
            if (occluderFiles[i] == want ||
                baseName(occluderFiles[i]) == baseName(want)) {
                if (hit >= 0) { ambiguous = true; break; }
                hit = int(i);
            }
        }
        if (hit >= 0 && !ambiguous) {
            m_studio.targetIndex = hit;
            spdlog::info("studio: target '{}' -> micro layer {} ('{}')",
                         m_studio.layerFile, hit, occluderFiles[size_t(hit)]);
        } else {
            spdlog::warn("studio: no micro layer matches '{}' (loaded: {})",
                         m_studio.layerFile, [&] {
                             std::string s;
                             for (const auto& f : occluderFiles) s += f + " ";
                             return s;
                         }());
        }
    }

    // A reload (a prop picked up, a machine repaired) must not send the
    // animals back to where they started: keep their motion, matched by the
    // object they belong to.
    std::map<std::string, vf::voxel::MicroBehaviour> carried;
    for (size_t i = 0; i < m_microBehaviours.size() && i < m_microBehaviourKeys.size(); ++i)
        if (m_microBehaviours[i].active)
            carried.emplace(m_microBehaviourKeys[i], m_microBehaviours[i]);
    m_microBehaviourKeys.clear();

    // Second pass: NOW that no more fields can move, point the occluders at
    // them. See the reserve above.
    m_microBehaviours.clear();
    // Sophia's resolved index for the face augmentation (sophiaFace): the
    // manifest layer NAMED "sophia", matched by file like every other
    // micro-role lookup. -1 when the scenery has none.
    m_sophiaMicro = -1;
    m_sophiaFile.clear();
    for (const auto& l : layers)
        if (l.name == "sophia") {
            m_sophiaFile = l.file;
            break;
        }
    // The clip sets are rebuilt from scratch too: they used to be only ever
    // APPENDED to, so a world reload left the old sets in front of the new
    // ones and every index past the first reload pointed at the wrong clip.
    m_microClips.clear();
    for (size_t i = 0; i < m_microFields.size(); ++i) {
        vf::voxel::MicroOccluder oc;
        oc.field = &m_microFields[i];
        oc.worldOffset = occluderOffsets[i];
        oc.layerFile = occluderFiles[i];
        oc.decor = i < behaviourFiles.size() && behaviourFiles[i] == "decor";
        if (oc.decor)
            oc.castsBaked = false;
        oc.aabbMin = m_microFields[i].origin + occluderOffsets[i];
        oc.aabbMax = oc.aabbMin + m_microFields[i].extent();
        m_microOccluders.push_back(oc);
        if (oc.layerFile == m_sophiaFile)
            m_sophiaMicro = int(i);
        // a glTF model's box is for the game, not a shape that casts a shadow
        if (oc.layerFile.ends_with(".glb"))
            m_microOccluders.back().castsBaked = false;
        // sunlight in the sea is scattered: what lies wholly under it casts no shadow
        // (the reef's walls turned the sand between them black at a low sun)
        if (oc.aabbMax.y < -0.9f) // kWaterLevel in the shaders
            m_microOccluders.back().castsBaked = false;
        // A layer can ask for an AUTONOMOUS BEHAVIOUR: it walks on its own
        // and stops to graze. The behaviour is a transform, not a re-bake, so
        // the object keeps its exact geometry while it moves.
        vf::voxel::MicroBehaviour b;
        const bool wants = b.configure(behaviourFiles[i]);
        b.active = wants;
        if (wants) {
            b.reset(oc.aabbMin, float(i) * 7.31f + 1.7f);
            if (b.kind == vf::voxel::MicroBehaviour::Kind::Grazer) {
                b.pivot = layerPivotWorld(oc.layerFile, b.pivot) ? b.pivot
                                                                 : oc.aabbMin;
            } else if (b.kind == vf::voxel::MicroBehaviour::Kind::Hinge) {
                b.pivot = glm::vec3(b.hinge.x, oc.aabbMin.y, b.hinge.y);
            } else {
                // rotors and flyers turn about the middle of their cells
                const vf::voxel::MicroField& f = m_microFields[i];
                b.pivot = oc.worldOffset + f.origin +
                          glm::vec3(f.solidMin + f.solidMax + 1) * (0.5f * f.voxel);
            }
            // The rig the gait drives: the world that was just built carries
            // it (derived from the object's own voxels).
            if (i < microRigs.size())
                b.rig = microRigs[i];
            // a moving thing must not leave its shadow baked where it started
            m_microOccluders[i].castsBaked = false;
        }
        const std::string key = oc.layerFile + "@" + std::to_string(oc.worldOffset.x) + "," +
                                std::to_string(oc.worldOffset.z);
        m_microBehaviourKeys.push_back(key);
        if (const auto prev = carried.find(key);
            wants && prev != carried.end() && prev->second.kind == b.kind) {
            const vf::voxel::MicroBehaviour& was = prev->second;
            b.state = was.state;
            b.stateT = was.stateT;
            b.gait = was.gait;
            b.heading = was.heading;
            b.wander = was.wander;
            b.offset = was.offset;
            b.homeOffset = was.homeOffset;
            b.rot = was.rot;
            b.angle = was.angle;
            b.airTime = was.airTime;
            b.open = was.open; // a door stays as it was left
            b.swing = was.swing;
            b.clipReleased = was.clipReleased; // a stood-up actor stays up
        }
        // A manifest-issued POSE (rigged movement) overrides the gait: the
        // bones hold the authored rotations.
        auto axisRot = [](glm::vec3 axis, float angle) {
            axis = glm::normalize(axis);
            const float c = std::cos(angle), s = std::sin(angle), t = 1.f - c;
            const glm::vec3 k = axis;
            return glm::mat3(
                t * k.x * k.x + c, t * k.x * k.y + s * k.z, t * k.x * k.z - s * k.y,
                t * k.x * k.y - s * k.z, t * k.y * k.y + c, t * k.y * k.z + s * k.x,
                t * k.x * k.z + s * k.y, t * k.y * k.z - s * k.x, t * k.z * k.z + c);
        };
        if (i < layers.size() && !layers[i].pose.empty()) {
            const auto& p = layers[i].pose;
            if (i < microRigs.size())
                b.rig = microRigs[i];
            b.poseRot.assign(b.rig.bones.size(), glm::mat3(1.f));
            for (size_t k = 0; k + 3 < p.size(); k += 4) {
                const int bi = int(p[k]);
                if (bi < 0 || bi >= (int)b.poseRot.size())
                    continue;
                const float rx = glm::radians(p[k + 1]);
                const float ry = glm::radians(p[k + 2]);
                const float rz = glm::radians(p[k + 3]);
                b.poseRot[size_t(bi)] =
                    axisRot(glm::vec3(1, 0, 0), rx) *
                    axisRot(glm::vec3(0, 1, 0), ry) *
                    axisRot(glm::vec3(0, 0, 1), rz);
            }
            b.poseActive = true;
            b.active = true;
            b.command = vf::voxel::MicroBehaviour::Command::Stop; // hold the pose
            if (!wants) {
                b.reset(oc.aabbMin, float(i) * 7.31f + 1.7f);
                b.pivot = oc.aabbMin;
                if (i < microRigs.size())
                    b.rig = microRigs[i];
            }
        }

        // CLIP SET: load available motion primitives.
        m_microClips.push_back({});
        // Studio --anim-clip override. It belongs to the TARGET layer only:
        // it used to be attached to EVERY micro layer, so the vases "played"
        // the alpaca's clip - and the studio's UI drove whichever layer
        // happened to be index 0, which is the vase.
        if (m_studio.active && !m_studio.clipFile.empty() &&
            int(i) == m_studio.targetIndex) {
            auto clip = std::make_unique<vf::voxel::MicroClip>();
            if (vf::voxel::readMicroClip(m_studio.clipFile, *clip)) {
                m_microClips.back().push_back(std::move(clip));
            } else {
                spdlog::warn("studio: failed to read clip '{}'", m_studio.clipFile);
            }
        }
        // Find the layer for this micro field.
        const vf::voxel::worldfile::WorldLayer* _clp = nullptr;
        for (const auto& _ll : layers) if (_ll.file == occluderFiles[i]) { _clp = &_ll; break; }
        if (_clp) {
            std::vector<std::string> clipPaths = _clp->clips;
            std::error_code ec;
            const std::string layerDir = (_clp->file.find('/') != std::string::npos)
                ? (dir + "/" + _clp->file.substr(0, _clp->file.find_last_of('/')))
                : dir;
            for (auto& entry : std::filesystem::directory_iterator(layerDir, ec)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".anim")
                    continue;
                std::string rel = entry.path().lexically_relative(dir).generic_string();
                if (std::find(clipPaths.begin(), clipPaths.end(), rel) == clipPaths.end())
                    clipPaths.push_back(rel);
            }
            for (const auto& cf : clipPaths) {
                const std::string cpath = dir + "/" + cf;
                auto clip = std::make_unique<vf::voxel::MicroClip>();
                if (vf::voxel::readMicroClip(cpath, *clip)) {
                    if (!clip->layer.empty() && clip->layer != _clp->file)
                        continue;
                    if (i < microRigs.size()) {
                        auto issues = clip->validate(microRigs[i]);
                        for (const auto& iss : issues)
                            spdlog::warn("micro clip '{}': {}", cf, iss);
                    }
                    m_microClips.back().push_back(std::move(clip));
                } else {
                    spdlog::warn("micro: cannot read clip '{}'", cpath);
                }
            }
        }
        // If a clip set exists, the first clip is the default - unless the
        // policy already ENDED it (a seated actor stood up). `clipReleased`
        // is carried across reloads in this process; `stood:<file>` is the
        // game's persistent intent (a `stage:"stand"` effect wrote it), so a
        // saved game loads her on her feet instead of sitting back down.
        if (!m_microClips.back().empty()) {
            b.active = true;
            if (!wants) {
                b.reset(oc.aabbMin, float(i) * 7.31f + 1.7f);
                b.pivot = oc.aabbMin;
                if (i < microRigs.size())
                    b.rig = microRigs[i];
            }
            if (m_game.active && m_game.state.has("stood:" + oc.layerFile))
                b.clipReleased = true;
            if (!b.clipReleased)
                b.startClip(m_microClips.back().front().get());
        }

        // A manifest-issued command (from MCP/chat) overrides the default.
        const std::string& cmd = (i < commandFiles.size()) ? commandFiles[i] : std::string();
        if (!cmd.empty()) {
            if (cmd == "walk") b.command = vf::voxel::MicroBehaviour::Command::Walk;
            else if (cmd == "run") b.command = vf::voxel::MicroBehaviour::Command::Walk;
            else if (cmd == "graze") b.command = vf::voxel::MicroBehaviour::Command::Graze;
            else if (cmd == "stop") b.command = vf::voxel::MicroBehaviour::Command::Stop;
            else if (cmd == "auto") b.command = vf::voxel::MicroBehaviour::Command::Auto;
            b.active = true;
            if (b.rig.bones.empty() && i < microRigs.size())
                b.rig = microRigs[i];
            if (b.rig.bones.empty() && wants == false) {
                // ensure reset happened for a command on a non-grazer object
                b.reset(oc.aabbMin, float(i) * 7.31f + 1.7f);
                b.pivot = oc.aabbMin;
            }
        }
        m_microBehaviours.push_back(b);
        // A traced object that never moves needs no skeleton on the GPU: every
        // field sample would pay for bones that are all at rest.
        if (!b.active && !m_studio.active && i < worlds.size() &&
            (i >= meshes.size() || !meshes[i].active))
            worlds[i].rig = {};
    }
    m_microSourceFromRest = std::move(sourceFromRest);
    m_microSvoPass.setMicroWorlds(worlds);
    m_microSvoPass.setGlbMeshes(pendingGlb);
    // Static objects lit from what is baked per vertex; nothing writes their
    // row again, so once is enough. ("baked" or "baked indoors" in world.json.)
    m_microFurniture.clear();
    m_furnitureCells.reset();
    m_occluderCache.clear(); // the objects were loaded anew
    m_relightOccludersStale = true;
    for (size_t i = 0; i < m_microBehaviours.size() && i < behaviourFiles.size(); ++i)
        if (behaviourFiles[i] == "baked indoors")
            m_microFurniture.push_back(i);
    for (size_t i = 0; i < m_microBehaviours.size() && i < behaviourFiles.size(); ++i)
        if (behaviourFiles[i].rfind("baked", 0) == 0)
            m_microSvoPass.setWorldAnimation(
                i, glm::vec3(0.f), glm::mat3(1.f), m_microBehaviours[i].pivot, false,
                behaviourFiles[i] == "baked indoors" ? 2.0f : 1.0f);
    // Upload the mesh side-cars NOW that the worlds are compacted: a world
    // with an empty chunk grid was skipped, so the GPU index is the
    // microWorldCount value recorded at mesh-load time, NOT the manifest
    // index. setMesh flips the world to raster-owned (tracer skips it, field
    // sampler stops un-boning it).
    // VF_MESH=0 is the diagnostic escape hatch: the object is drawn from its
    // TRACED FIELD instead of rastered from its MESH — same object, same
    // camera, same pose, two geometry paths. It exists because the alternative
    // is editing `meshSource` out of assets/world.json, which the app rewrites
    // on every run and which a concurrent test reads, and a manifest edit can
    // silently disable the layer that is under test. This is the arm that
    // separates "the raster mesh pass flickers" from "the micro pass flickers".
    // A run with it set is NOT the shipping configuration — label it.
    const char* meshEnv = std::getenv("VF_MESH");
    // A pass without its mesh pipelines (creation failed) cannot draw a
    // raster-owned world, so it stays on the traced field.
    const bool meshOn = !(meshEnv && meshEnv[0] == '0') && m_microSvoPass.meshAvailable();
    if (meshOn) {
        m_microSvoPass.setMeshes(pendingMeshes);
    } else if (!pendingMeshes.empty()) {
        spdlog::warn("micro: {} — {} mesh layer(s) fall back to the traced field "
                     "(not the shipping path)",
                     m_microSvoPass.meshAvailable() ? "VF_MESH=0" : "no mesh pipeline",
                     pendingMeshes.size());
    }
    m_microMeshes = std::move(meshes);
    // The fur cards go up last: the pass needs the objects, and the preview
    // mirroring needs the index mapping that was just built.
    m_furPass.setObjects(m_furObjects);
    m_furPass.setSss(m_furSss);

    // Persist a small runtime stats file the MCP (and humans) can read on
    // demand: per-object card counts + build time, plus the total. Runtime
    // state, not tracked content, so it lives under .opencode/.
    {
        const std::string statsPath = ".opencode/fur_stats.json";
        std::ofstream f(statsPath);
        if (f) {
            size_t total = 0;
            f << "{\n  \"objects\": [\n";
            for (size_t i = 0; i < furStats.size(); ++i) {
                const auto& s = furStats[i];
                total += s.cards;
                f << "    {\"file\": \"" << s.file << "\", \"cards\": " << s.cards
                  << ", \"bones\": " << s.bones
                  << ", \"build_ms\": " << s.ms << "}";
                if (i + 1 < furStats.size())
                    f << ",";
                f << "\n";
            }
            f << "  ],\n  \"total_cards\": " << total << ",\n  \"object_count\": "
              << furStats.size() << "\n}\n";
        }
    }
}


} // namespace app
} // namespace vf
