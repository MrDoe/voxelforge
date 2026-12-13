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


// Each corner's sun, as the surfel bake would see it at that place, into the
// reserved byte of its record. Corners within 4 cm share the answer.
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
                                   faceJoint("eye_l", 0.045f),
                                   faceJoint("eye_r", 0.045f), faceJoint("head", 0.14f) });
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

App::MicroObjectPick
App::pickMicroObjects(const std::vector<vf::voxel::MicroOccluder>& occ, glm::vec3 ro,
                      glm::vec3 rd) const
{
    MicroObjectPick best;
    for (size_t i = 0; i < occ.size(); ++i) {
        const vf::voxel::MicroOccluder& o = occ[i];
        if (!o.field)
            continue;
        // A MOVING object is picked where it IS: the ray has to be
        // transformed into the object's own frame first, or the pick hits
        // where the object was baked (and, once it has walked, nowhere at
        // all).
        glm::vec3 lro = ro, lrd = rd;
        if (i < m_microBehaviours.size() && m_microBehaviours[i].active) {
            lro = m_microBehaviours[i].toLocal(ro);
            lrd = m_microBehaviours[i].dirToLocal(rd);
        }
        // The AABB test first: a ray that misses the box never touches the
        // field, so the cost is bounded by the objects near the pointer.
        // The box is the object's BAKED box, so the test is done on the
        // transformed ray.
        const glm::vec3 inv = glm::vec3(1.0f) / lrd;
        const glm::vec3 t0 = (o.aabbMin - lro) * inv;
        const glm::vec3 t1 = (o.aabbMax - lro) * inv;
        const glm::vec3 tlo = glm::min(t0, t1), thi = glm::max(t0, t1);
        const float tEnter = glm::max(glm::max(tlo.x, tlo.y), tlo.z);
        const float tExit = glm::min(glm::min(thi.x, thi.y), thi.z);
        if (tExit <= glm::max(tEnter, 0.f))
            continue;
        const vf::voxel::MicroPick p =
            vf::voxel::pickMicroField(*o.field, o.worldOffset, lro, lrd);
        if (!p.hit)
            continue;
        if (best.hit && p.dist >= best.dist)
            continue;
        best.hit = true;
        best.dist = p.dist;
        // The hit is in the object's own frame; a moving object is at its
        // ANIMATED place in the world.
        best.pos = (i < m_microBehaviours.size() && m_microBehaviours[i].active)
                       ? m_microBehaviours[i].toWorld(p.pos)
                       : p.pos;
        best.normal = (i < m_microBehaviours.size() && m_microBehaviours[i].active)
                          ? m_microBehaviours[i].rot * p.normal
                          : p.normal;
        best.cell = p.cell;
        best.file = o.layerFile;
    }
    return best;
}

// Is an animal (a micro object that walks, scuttles or flies) on the ray within
// maxDist? Found by the object's own behaviour, not by its name.
bool App::animalOnRay(glm::vec3 ro, glm::vec3 rd, float maxDist) const
{
    using Kind = vf::voxel::MicroBehaviour::Kind;
    for (size_t i = 0; i < m_microOccluders.size() && i < m_microBehaviours.size(); ++i) {
        const vf::voxel::MicroBehaviour& b = m_microBehaviours[i];
        const vf::voxel::MicroOccluder& o = m_microOccluders[i];
        if (!b.active || !o.field || (b.kind != Kind::Grazer && b.kind != Kind::Soar && b.kind != Kind::Swim))
            continue;
        // The first-person body rides at the camera: its field surrounds the
        // ray origin, so every dig/use would read as "aimed at an animal"
        // (same exclusion gameSolid makes).
        if (o.layerFile == "../../assets/models/player_body.glb")
            continue;
        const glm::vec3 lro = b.toLocal(ro), lrd = b.dirToLocal(rd);
        const glm::vec3 inv = glm::vec3(1.0f) / lrd;
        const glm::vec3 t0 = (o.aabbMin - lro) * inv, t1 = (o.aabbMax - lro) * inv;
        const glm::vec3 tlo = glm::min(t0, t1), thi = glm::max(t0, t1);
        const float tEnter = glm::max(glm::max(tlo.x, tlo.y), tlo.z);
        const float tExit = glm::min(glm::min(thi.x, thi.y), thi.z);
        if (tExit <= glm::max(tEnter, 0.f) || tEnter > maxDist)
            continue;
        const vf::voxel::MicroPick p =
            vf::voxel::pickMicroField(*o.field, o.worldOffset, lro, lrd);
        if (p.hit && p.dist <= maxDist)
            return true;
    }
    return false;
}

vf::voxel::WorldAABB App::layerBounds(const std::string& file) const
{
    // A MICRO layer is not in the merged world, so its box comes from its own
    // field: the object's cells on its fine lattice, placed in the world.
    if (isMicroLayer(file)) {
        for (const vf::voxel::MicroOccluder& o : m_microOccluders) {
            if (o.layerFile != file || !o.field)
                continue;
            const glm::vec3 lo = o.field->origin + o.worldOffset;
            const glm::vec3 hi = lo + o.field->extent();
            return vf::voxel::WorldAABB { lo, hi };
        }
        return {};
    }
    return m_layers.layerBox(file);
}

int App::microWorldIndex(const std::string& file) const
{
    for (size_t i = 0; i < m_microOccluders.size(); ++i)
        if (m_microOccluders[i].layerFile == file)
            return int(i);
    return -1;
}

bool App::layerPivotWorld(const std::string& file, glm::vec3& pivot) const
{
    // A MICRO layer has no entry in the merged world, so the world pivot
    // lookup cannot know it. Its pivot is the BOTTOM-CENTRE of its own
    // records - the same convention the manifest's rotation uses (the
    // centre in x/z, the base in y), so "yaw about the base" means the same
    // thing for a micro object as for a world object.
    if (!isMicroLayer(file))
        return m_layers.layerPivot(file, pivot);
    for (const vf::voxel::MicroOccluder& o : m_microOccluders) {
        if (o.layerFile != file || !o.field)
            continue;
        // The field's grid starts kMicroMarginCells BEFORE the object's first
        // cell, so the records' min corner is the grid's origin plus the
        // margin, and the records' extent is the grid's extent minus it.
        const float M = float(vf::voxel::kMicroMarginCells);
        const glm::vec3 minCorner =
            o.field->origin + o.worldOffset + glm::vec3(M) * o.field->voxel;
        const glm::vec3 objDim = glm::vec3(o.field->dim) - 2.0f * M;
        pivot = minCorner + glm::vec3(0.5f * objDim.x * o.field->voxel, 0.0f,
                                      0.5f * objDim.z * o.field->voxel);
        return true;
    }
    return false;
}

// Grow the fur cards for ONE micro field and append them to m_furObjects.
// Returns the new object's fur index, or -1 when it grows no coat.
//
// The cards are a function of the field and the parameters, so this is the
// only place that knows how to make one: the load and the rebuild (the
// sidebar's sliders changed) share it.
int App::growFurCards(const vf::voxel::MicroField& field, glm::vec3 worldOffset,
                      const vf::voxel::MicroRig& rig,
                      std::function<int(glm::vec3)> boneFn)
{
    if (!m_furEnabled)
        return -1;
    const vf::voxel::FurParams fp = furParams();
    vf::voxel::FurObject fo;
    std::string ferr;
    if (!vf::voxel::buildFurCards(field, fp, fo, &ferr, &rig, worldOffset, boneFn))
        return -1;
    fo.worldMin = field.origin + worldOffset;
    m_furObjects.push_back(std::move(fo));
    return int(m_furObjects.size()) - 1;
}

int App::growGlbFur(int index, glm::vec3 offset)
{
    const auto it = m_glbCoats.find(index);
    if (!m_furEnabled || it == m_glbCoats.end())
        return -1;
    vf::voxel::FurObject fo;
    std::string ferr;
    const glm::vec3 frame = m_microFields[size_t(index)].origin + offset;
    if (!vf::voxel::buildMeshFurCards(*it->second.actor, offset, frame, it->second.material,
                                      furParams(), fo, &ferr)) {
        spdlog::warn("fur: {}", ferr);
        return -1;
    }
    fo.worldMin = frame;
    m_furObjects.push_back(std::move(fo));
    return int(m_furObjects.size()) - 1;
}

vf::voxel::FurParams App::furParams() const
{
    vf::voxel::FurParams fp;
    fp.sunDir = glm::vec3(m_sunDir);
    fp.perCell = m_furPerCell;
    fp.length = m_furLength;
    fp.alpha = m_furOpacity;
    fp.width = m_furWidth;
    fp.curlAmp = m_furCurl;
    fp.curlCycles = m_furCycles;
    fp.tiltMax = m_furTilt;
    fp.tiltMin = std::min(12.0f, m_furTilt);
    fp.materials = m_furMaterials;
    return fp;
}

// Re-grow every coat with the current parameters and upload it.
//
// The cards are a CPU product (a few hundred milliseconds for the alpaca),
// so this is called when a slider is RELEASED, not per tick.
void App::rebuildFurCards()
{
    if (!m_microSvoPass.empty() || !m_furObjects.empty() || !m_microFields.empty()) {
        // The preview state lives on the fur objects, so it is carried over
        // rather than lost: a coat rebuilt mid-drag must not drop the drag.
        //
        // It is carried over BY SOURCE, not by the coat's own index: the
        // index SHIFTS when a material starts or stops growing fur (the
        // Textures panel's per-material switch), and a shifted index would
        // hand one object's preview to another.
        const size_t nSrc = m_microFields.size();
        std::vector<glm::vec3> prevOffset(nSrc);
        std::vector<glm::mat3> prevRot(nSrc);
        std::vector<glm::vec3> prevPivot(nSrc);
        std::vector<char> prevOffsetOn(nSrc, 0), prevRotOn(nSrc, 0);
        for (size_t i = 0; i < m_furObjects.size(); ++i) {
            const int src = (i < m_furSourceField.size()) ? m_furSourceField[i] : -1;
            if (src < 0 || src >= int(nSrc))
                continue;
            prevOffset[size_t(src)] = m_furObjects[i].preview;
            prevOffsetOn[size_t(src)] = m_furObjects[i].previewActive ? 1 : 0;
            prevRot[size_t(src)] = m_furObjects[i].rot;
            prevPivot[size_t(src)] = m_furObjects[i].pivot;
            prevRotOn[size_t(src)] = m_furObjects[i].rotActive ? 1 : 0;
        }
        m_furObjects.clear();
        for (size_t i = 0; i < m_furSourceField.size(); ++i) {
            const int fi = m_furSourceField[i];
            if (fi < 0 || fi >= int(m_microFields.size()))
                continue;
            const int idx = m_glbCoats.count(fi)
                ? growGlbFur(fi, m_microOccluders[size_t(fi)].worldOffset)
                : growFurCards(m_microFields[size_t(fi)],
                               m_microOccluders[size_t(fi)].worldOffset,
                               (fi >= 0 && fi < int(m_microBehaviours.size()))
                                   ? m_microBehaviours[size_t(fi)].rig
                                   : vf::voxel::MicroRig{});
            if (idx >= 0) {
                m_furObjects[size_t(idx)].preview = prevOffset[size_t(fi)];
                m_furObjects[size_t(idx)].previewActive = prevOffsetOn[size_t(fi)] != 0;
                m_furObjects[size_t(idx)].rot = prevRot[size_t(fi)];
                m_furObjects[size_t(idx)].pivot = prevPivot[size_t(fi)];
                m_furObjects[size_t(idx)].rotActive = prevRotOn[size_t(fi)] != 0;
            }
        }
        m_furPass.setObjects(m_furObjects);
        m_furPass.setSss(m_furSss);
    }
}

void App::updateMicroMovePreview()
{
    // The preview offset belongs to the SELECTED micro object while it is
    // being dragged. Anything else clears it.
    const int idx = (m_moveLayer.empty() || !isMicroLayer(m_moveLayer))
                         ? -1
                         : microWorldIndex(m_moveLayer);
    if (idx < 0) {
        for (size_t i = 0; i < m_microOccluders.size(); ++i)
            m_microSvoPass.setWorldPreview(i, glm::vec3(0.f), false);
        for (size_t i = 0; i < m_furObjects.size(); ++i)
            m_furPass.setWorldPreview(i, glm::vec3(0.f), false);
        return;
    }
    m_microSvoPass.setWorldPreview(size_t(idx), m_moveDelta, true);
    // The fur follows the body it belongs to - and the OBJECT keeps the
    // offset, so a coat rebuilt mid-drag does not drop the drag.
    if (idx < int(m_furIndexOfMicro.size())) {
        const int fi = m_furIndexOfMicro[size_t(idx)];
        if (fi >= 0) {
            m_furPass.setWorldPreview(size_t(fi), m_moveDelta, true);
            m_furObjects[size_t(fi)].preview = m_moveDelta;
            m_furObjects[size_t(fi)].previewActive = true;
        }
    }
}

void App::clearMicroRotatePreview()
{
    // The live rotation preview lives in the micro pass, because a micro
    // object has no world owner id and the splat pass's rotate preview is
    // keyed by exactly that. Clearing it is a no-op when no micro world is
    // loaded.
    for (size_t i = 0; i < m_microOccluders.size(); ++i)
        m_microSvoPass.setWorldRotation(i, glm::mat3(1.0f), glm::vec3(0.0f),
                                         false);
    for (size_t i = 0; i < m_furObjects.size(); ++i) {
        m_furPass.setWorldRotation(i, glm::mat3(1.0f), glm::vec3(0.0f), false);
        m_furObjects[i].rotActive = false;
    }
}

bool App::setMicroBehaviour(const std::string& file, const std::string& command,
                             float speed)
{
    // Tell a micro object what to do: "run", "walk", "graze", "stop". It is
    // how the AI drives the animal ("let the alpaca run") and how a user
    // would do it from a panel.
    //
    // The file may be a manifest file ("micro/alpaca.vxw") or a layer NAME
    // ("alpaca") - the assistant knows the name, the app knows the file.
    for (size_t i = 0; i < m_microBehaviours.size(); ++i) {
        const std::string& layerFile = m_microOccluders[i].layerFile;
        const std::string stem = layerFile.substr(layerFile.find_last_of('/') + 1);
        const std::string name = stem.substr(0, stem.find_last_of('.'));
        if (layerFile != file && name != file)
            continue;
        vf::voxel::MicroBehaviour& b = m_microBehaviours[i];
        if (command == "run") {
            b.command = vf::voxel::MicroBehaviour::Command::Walk;
            b.speed = std::max(0.05f, speed > 0.f ? speed : b.speed * 2.5f);
        } else if (command == "walk") {
            b.command = vf::voxel::MicroBehaviour::Command::Walk;
            if (speed > 0.f)
                b.speed = speed;
        } else if (command == "graze" || command == "eat" || command == "grass") {
            b.command = vf::voxel::MicroBehaviour::Command::Graze;
        } else if (command == "stop" || command == "stand" || command == "halt") {
            b.command = vf::voxel::MicroBehaviour::Command::Stop;
        } else if (command == "auto" || command.empty()) {
            b.command = vf::voxel::MicroBehaviour::Command::Auto;
        } else {
            return false;
        }
        spdlog::info("micro: '{}' -> {} (speed {:.2f} m/s)", layerFile, command,
                     double(b.speed));
        return true;
    }
    return false;
}

namespace {

struct FreezePose {
    glm::vec3 offset { 0.f };
    float headingDeg = 0.f;
    float gait = 0.f;
    float graze = 0.f;
    // The CLIP's own clock, in seconds. A clip-driven object (the alpaca
    // plays graze/walk clips) ignores gait/graze entirely, so pinning the
    // transform alone still leaves the POSE advancing with the frame clock -
    // i.e. a shader A/B on a clip-driven object had no way to hold still. The
    // 7th field pins it; 0 is the clip's first frame.
    float clipTime = 0.f;
    bool hasClipTime = false;
};

// VF_TEST_BEHAVIOUR_FREEZE="name:dx,dy,dz:headingDeg:gait[:graze[:clipTime]][;...]"
//
// `clipTime` pins the CLIP's clock. A clip-driven object ignores gait/graze
// (the clip poses the bones), so without it the pose keeps advancing with the
// frame clock and even a pinned transform is not a fixed image.
//
// A headless `--shot` of an ANIMATED micro object is NOT deterministic: the
// behaviour advances with the frame clock (the step is clamped to 0.1 s) for
// every frame before the shot, so two runs of the identical binary differ by
// tens of thousands of pixels. That makes a shader A/B on the alpaca pose
// noise. Pinning the transform, the gait phase and the graze blend makes the
// render exact.
const std::map<std::string, FreezePose>& freezePoses()
{
    static std::map<std::string, FreezePose> poses;
    static const bool once = [] {
        const char* spec = std::getenv("VF_TEST_BEHAVIOUR_FREEZE");
        if (!spec || !*spec)
            return true;
        const std::string all(spec);
        size_t pos = 0;
        while (pos < all.size()) {
            size_t end = all.find(';', pos);
            if (end == std::string::npos)
                end = all.size();
            const std::string item = all.substr(pos, end - pos);
            pos = end + 1;
            char name[64] = {};
            float x = 0.f, y = 0.f, z = 0.f, hd = 0.f, gait = 0.f, graze = 0.f;
            float ct = 0.f;
            const int got = std::sscanf(item.c_str(), "%63[^:]:%f,%f,%f:%f:%f:%f:%f",
                                        name, &x, &y, &z, &hd, &gait, &graze, &ct);
            if (got >= 5) {
                FreezePose p;
                p.offset = glm::vec3(x, y, z);
                p.headingDeg = hd;
                p.gait = gait;
                p.graze = got >= 6 ? graze : 0.f;
                p.hasClipTime = got >= 7;
                p.clipTime = ct;
                poses[name] = p;
            }
        }
        return true;
    }();
    (void)once;
    return poses;
}

} // namespace

int App::aimedDoor(glm::vec3 ro, glm::vec3 rd, float reach)
{
    // steps of half a leaf's thickness (2.5 cm): longer ones pass through an
    // open door seen at an angle, and the prompt came and went
    for (float t = 0.1f; t <= reach; t += 0.012f) {
        const glm::vec3 p = ro + rd * t;
        for (size_t i = 0; i < m_microBehaviours.size(); ++i)
            if (m_microBehaviours[i].active &&
                m_microBehaviours[i].kind == vf::voxel::MicroBehaviour::Kind::Hinge &&
                microFieldSolidAt(i, p))
                return int(i);
        if (worldSolidAt(p))
            break;
    }
    return -1;
}

void App::toggleDoor(int door)
{
    if (door < 0 || size_t(door) >= m_microBehaviours.size())
        return;
    const std::string group = m_microBehaviours[size_t(door)].group;
    const bool open = !m_microBehaviours[size_t(door)].open;
    for (vf::voxel::MicroBehaviour& b : m_microBehaviours)
        if (b.active && b.kind == vf::voxel::MicroBehaviour::Kind::Hinge && b.group == group)
            b.open = open;
    spdlog::info("door '{}' {}", group, open ? "opening" : "closing");
}

// Sophia's face: jaw/gaze/blink params fed to the GLB vertex shader, which
// deforms jaw/eye verts in rest space about their joint centres (her file
// weights no verts to those joints - every facial vert rides the head bone,
// so bone augmentation cannot move them). Envelope from the sounding line,
// gaze pursuing the camera with saccades, blink by lid squash in-shader.
// See [[concepts/sophia-arc-plan]].
void App::sophiaFace(vf::voxel::MicroBehaviour& b, float dt)
{
    // Speech: the mixer's current line, or the test hook outside the game
    // (VF_TEST_SOPHIA_SPEAK forces a speaking loop for headless captures).
    std::string line;
    float level = -1.f;
    if (m_game.active) {
        auto mix = m_game.audio.mixer();
        line = mix->speaking();
        level = mix->speakingLevel();
    }
    if (getenv("VF_TEST_SOPHIA_SPEAK"))
        line = "voice:test_sophia";
    if (line != m_sophiaLine) {
        m_sophiaLine = line;
        m_sophiaLineT = 0.f;
    }
    m_sophiaLineT += dt;
    float env = 0.f;
    if (m_sophiaLine.find("sophia") != std::string::npos && level >= 0.f) {
        env = std::sqrt(level); // the recording itself, quiet syllables lifted
    } else if (m_sophiaLine.find("sophia") != std::string::npos) {
        // Syllable-ish envelope with phrase gaps (deterministic; the mixer
        // exposes speaking() but no RMS getter).
        const float t = m_sophiaLineT;
        if (std::fmod(t, 3.4f) < 2.9f)
            env = std::clamp(0.55f + 0.45f * std::sin(t * 12.7f) *
                                          std::sin(t * 5.3f + 1.7f),
                             0.f, 1.f);
    }
    m_jawAngle += (env * 0.30f - m_jawAngle) * std::min(1.f, dt * 16.f);
    // test hook: hold the mouth at a given opening for headless captures
    static const char* const hold = getenv("VF_TEST_SOPHIA_JAW");
    if (hold)
        m_jawAngle = std::clamp(float(std::atof(hold)), 0.f, 0.5f);
    // (jaw angle itself is applied in-shader; see glb_mesh.vert)
    // Gaze: pursue the camera with saccade jitter; blink by squashing the
    // eye bones about their joints in anchored-frame Y.
    m_saccadeT -= dt;
    auto nextRand = [&]() {
        m_saccadeSeed = m_saccadeSeed * 1664525u + 1013904223u;
        return float(m_saccadeSeed >> 8) / 16777216.f;
    };
    if (m_saccadeT <= 0.f) {
        m_saccadeT = 1.6f + nextRand() * 2.2f;
        m_saccadeOff = glm::vec2((nextRand() - 0.5f) * 0.35f,
                                  (nextRand() - 0.5f) * 0.22f);
    }
    m_blinkT -= dt;
    if (m_blinkT <= 0.f) {
        m_blinkT = 2.8f + nextRand() * 2.8f;
        m_blinkPhase = 0.22f;
    }
    float lid = 1.f;
    if (m_blinkPhase > 0.f) {
        m_blinkPhase -= dt;
        const float u = std::clamp(1.f - std::max(m_blinkPhase, 0.f) / 0.22f, 0.f, 1.f);
        lid = 1.f - 0.85f * std::sin(u * 3.14159f);
    }
    // Gaze angles in world terms (the shader applies them in rest space;
    // her behaviour rotation is yaw-only, so the angles carry over), from
    // her head to the camera (+ saccade offset), smoothed pursuit.
    glm::vec3 headA = 0.5f * (m_microOccluders[size_t(m_sophiaMicro)].aabbMin +
                              m_microOccluders[size_t(m_sophiaMicro)].aabbMax);
    for (const auto& bone : b.rig.bones)
        if (bone.name == "head") {
            headA = bone.a;
            break;
        }
    const glm::vec3 headW = b.toWorld(headA);
    // While she speaks, hold eye contact: shrink the saccade wander so the
    // gaze stays on the speaker's face instead of roaming.
    const float gazeAmp =
        (!line.empty() && line.find("sophia") != std::string::npos) ? 0.3f : 1.f;
    const glm::vec3 toCam = m_camera.pos +
                            glm::vec3(m_saccadeOff.x, m_saccadeOff.y, 0.f) * gazeAmp -
                            headW;
    float yawT = 0.f, pitchT = 0.f;
    const float wl = glm::length(toCam);
    if (wl > 1e-4f) {
        const glm::vec3 d = toCam / wl;
        const glm::vec3 fwdW = glm::normalize(b.rot * b.rig.forward);
        const float crossY = fwdW.z * d.x - fwdW.x * d.z;
        const float dotH = fwdW.x * d.x + fwdW.z * d.z;
        yawT = std::clamp(std::atan2(crossY, dotH), -0.32f, 0.32f);
        pitchT = std::clamp(std::asin(std::clamp(d.y, -1.f, 1.f)), -0.2f, 0.2f);
    }
    const float sm = std::min(1.f, dt * 9.f);
    m_gazeYaw += (yawT - m_gazeYaw) * sm;
    m_gazePitch += (pitchT - m_gazePitch) * sm;
    m_microSvoPass.setFaceAnim(size_t(m_sophiaMicro),
                               glm::vec4(m_jawAngle, m_gazeYaw, m_gazePitch, lid));
    // Hair wind: scenery wind direction into rest space (her behaviour
    // rotation is yaw-only), scaled to a tip displacement in the shader.
    if (m_windStrength > 0.f) {
        const float a = glm::radians(m_windHeadingDeg);
        const glm::vec3 windW(std::cos(a), 0.f, std::sin(a));
        const glm::vec3 windRest = glm::transpose(b.rot) * windW;
        m_microSvoPass.setFaceWind(size_t(m_sophiaMicro),
                                   glm::vec4(windRest * (m_windStrength * 0.06f), 1.f));
    }
}

void App::updateMicroBehaviours(float dt)
{
    // VF_TRACE_BEHAVIOUR cost accounting: cumulative milliseconds per frame
    // bucket, printed every 600 frames. The animation's own maths is a
    // fraction of a percent; the collision probing around it is not, so
    // measure it rather than guess.
    static double cScan = 0, cAnim = 0, cUpload = 0, cProbe = 0;
    static long cFrames = 0, cProbeCalls = 0, cScanRuns = 0, cBlocked = 0;
    // Which staleness test asked for the rescan (a rescan can trip several).
    static long cRNever = 0, cRMove = 0, cRSwing = 0, cRArrive = 0, cRAge = 0;
    // getenv() walks environ; measured 1.01 % of CPU when these ran per
    // frame (and two of them ran before the `m_frameIdx == 0` gate that
    // makes them once-per-run diagnostics). Read each once per process.
    static const bool costTrace = getenv("VF_TRACE_BEHAVIOUR") != nullptr;
    static const bool noFurAnim = getenv("VF_FUR_NOANIM") != nullptr;
    static const bool furStat = getenv("VF_TEST_FUR_STAT") != nullptr;
    static const bool traceRig = getenv("VF_TRACE_RIG") != nullptr;
    auto nowMs = []() {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };

    // The autonomous behaviours, once per frame. Each one produces a
    // transform (an offset and a rotation about the pivot) and the micro
    // pass applies it when the field is sampled - so a walk costs no
    // re-bake and the object keeps its exact geometry.
    //
    // A behaviour is SUSPENDED while the user manipulates that object (a
    // staged move or a staged rotation): then the transform is the user's,
    // not the animal's.
    std::string shut; // the door group heard falling shut this frame

    // GAME: is a dialogue playing? The game's own notion is the voice line
    // being said plus the authored messages still on screen. Both advance in
    // updateGame, so this reads last frame's state - one frame is nothing.
    const bool dialoguePlaying =
        m_game.active && (m_game.audio.mixer()->speaking() != "" ||
                          !m_game.messages.empty());

    // THE FLOCKS: what each flock animal sees of the others, from last
    // frame's poses (the order of the loop below must not matter).
    {
        std::vector<vf::voxel::MicroBehaviour::FlockView> views(m_microBehaviours.size());
        for (size_t i = 0; i < m_microBehaviours.size(); ++i) {
            const auto& b = m_microBehaviours[i];
            if (!b.active || b.flock.empty() ||
                b.kind != vf::voxel::MicroBehaviour::Kind::Grazer)
                continue;
            const glm::vec3 me = b.pivot + b.offset;
            glm::vec2 sum(0.f);
            auto& v = views[i];
            for (size_t j = 0; j < m_microBehaviours.size(); ++j) {
                const auto& o = m_microBehaviours[j];
                if (j == i || !o.active || o.flock != b.flock)
                    continue;
                const glm::vec3 d3 = (o.pivot + o.offset) - me;
                const glm::vec2 d(d3.x, d3.z);
                const float dist = glm::length(d);
                if (dist > 25.f)
                    continue; // out of sight: a flock on the far side is another flock
                ++v.mates;
                sum += d;
                if (dist < v.nearest) {
                    v.nearest = dist;
                    v.toNearest = d;
                }
                if (dist < 8.f && o.state == vf::voxel::MicroBehaviour::State::Walk &&
                    o.legMotion > 0.5f && o.fleeLeft <= 0.f)
                    v.mateWalking = true;
                // only a fright that has just begun spreads, so it cannot echo
                // back and forth between two animals
                if (dist < 10.f && o.fleeLeft > 2.4f) {
                    v.mateFleeing = true;
                    v.mateFleeYaw = o.fleeYaw;
                }
            }
            if (v.mates > 0)
                v.toCentre = sum / float(v.mates);
        }
        for (size_t i = 0; i < m_microBehaviours.size(); ++i)
            if (!m_microBehaviours[i].flock.empty())
                m_microBehaviours[i].flockWith(views[i]);
    }

    for (size_t i = 0; i < m_microBehaviours.size(); ++i) {
        vf::voxel::MicroBehaviour& b = m_microBehaviours[i];
        if (!b.active)
            continue;
        // Studio mode: while a CLIP is being edited the animal stays put (the
        // clip drives the bones by its own clock, in place). Without one it
        // does what the studio's action buttons say (studioStep) and moves.
        if (m_studio.active && b.clip && b.clipActive) {
            b.command = vf::voxel::MicroBehaviour::Command::Stop;
            b.frozen = true;
        } else {
            b.frozen = false;
        }
        // Studio mode: while a CLIP is being edited the animal stays put (the
        // clip drives the bones by its own clock, in place). Without one it
        // does what the studio's action buttons say (studioStep) and moves.
        if (m_studio.active && b.clip && b.clipActive) {
            b.command = vf::voxel::MicroBehaviour::Command::Stop;
            b.frozen = true;
        } else {
            b.frozen = false;
        }
        // A pinned pose wins over both the state machine and the user's
        // manipulation: it exists so a render is exactly reproducible. It
        // does NOT skip the ground clamp below - a pinned pose still stands
        // on the terrain, and the clamp is deterministic for a fixed offset.
        bool frozen = false;
        {
            const auto& poses = freezePoses();
            if (!poses.empty() && i < m_microOccluders.size()) {
                std::string stem = m_microOccluders[i].layerFile;
                const size_t slash = stem.find_last_of('/');
                if (slash != std::string::npos)
                    stem = stem.substr(slash + 1);
                if (stem.size() > 4)
                    stem.resize(stem.size() - 4);
                const auto fit = poses.find(stem);
                if (fit != poses.end()) {
                    // The clip's clock is pinned BEFORE pinPose, because
                    // pinPose poses the bones from it.
                    if (fit->second.hasClipTime)
                        b.clipTime = fit->second.clipTime;
                    b.pinPose(fit->second.offset, fit->second.headingDeg,
                              fit->second.gait, fit->second.graze);
                    frozen = true;
                }
            }
        }

        // The fur pass has its OWN table, so the coat's index is the micro
        // world's index mapped through the fur mapping (-1 when that object
        // grows no coat).
        const int fi = (i < m_furIndexOfMicro.size()) ? m_furIndexOfMicro[i] : -1;
        const bool held = !frozen && (m_moveStaged || m_rotationStaged);
        if (held) {
            if (fi >= 0)
                m_furPass.setWorldAnimation(size_t(fi), glm::vec3(0.f),
                                            glm::mat3(1.f), glm::vec3(0.f), false);
            m_microSvoPass.setWorldAnimation(i, glm::vec3(0.f), glm::mat3(1.f),
                                             b.pivot, false);
            continue;
        }

        // A rotor or a flyer meets neither the ground nor obstacles.
        if (b.kind != vf::voxel::MicroBehaviour::Kind::Grazer) {
            const float was = b.swing;
            const glm::mat3 wasRot = b.rot;
            if (!frozen)
                b.update(dt);
            // a door waits rather than closing on the player
            if (b.kind == vf::voxel::MicroBehaviour::Kind::Hinge && b.swing != was &&
                m_game.active &&
                vf::game::boxBlocked(
                    [this, i](const glm::vec3& p) { return microFieldSolidAt(i, p); },
                    m_game.player.pos, m_game.data.player.radius,
                    m_game.data.player.height)) {
                b.swing = was;
                b.rot = wasRot;
            }
            // one thud for all the leaves that close together
            if (b.kind == vf::voxel::MicroBehaviour::Kind::Hinge && m_game.active &&
                was > 0.f && b.swing <= 0.f && b.group != shut) {
                shut = b.group;
                m_game.audio.play("barn_shut");
            }
            b.animateBones();
            m_microSvoPass.setWorldAnimation(
                i, b.renderOffset(), b.rot, b.pivot, true,
                b.kind == vf::voxel::MicroBehaviour::Kind::Hinge);
            if (!b.boneRot.empty())
                m_microSvoPass.setBoneRotations(i, b.boneRot, b.boneXform);
            if (fi >= 0)
                m_furPass.setWorldAnimation(size_t(fi), b.renderOffset(), b.rot, b.pivot, true);
            continue;
        }

        // Snapshot the pose before update(): the state machine advances
        // regardless, but a REFUSED step must not move the animal (and must
        // not advance the gait, or the feet skate in place against a wall).
        const glm::vec3 prevOffset = b.offset;
        const float prevHeading = b.heading;
        const float prevGait = b.gait;
        if (!frozen) {
            if (m_game.active) { // an animal sees the player on its own level
                const glm::vec3 to = m_game.player.pos - (b.pivot + b.offset);
                const glm::vec2 flat(to.x, to.z);
                if (std::abs(to.y) < 2.0f)
                    b.notice(flat, m_game.running);
                // AN ORDER (hers or the player's) owns her feet: see
                // sophia_mind.cpp.
                // (only her own voice holds her up - a note on screen does not)
                // Read first, in a statement of its own: mixer() holds the audio
                // lock until its expression ends, and she plays sounds herself.
                const bool herVoice =
                    int(i) == m_sophiaMicro &&
                    m_game.audio.mixer()->speaking().find("sophia") != std::string::npos;
                const bool minded =
                    int(i) == m_sophiaMicro && sophiaMindSteer(i, b, dt, herVoice);
                // THE CONVERSATION. The character the dialogue belongs to
                // (the manifest layer named "sophia") holds still and faces
                // the speaker while a line sounds or a message is on screen -
                // even while a clip owns her stance (the opening sit).
                if (int(i) == m_sophiaMicro &&
                    !minded && (dialoguePlaying || m_game.chatting) &&
                    glm::length(flat) < 8.0f) {
                    // Sophia turns her whole body only when her neck cannot.
                    bool round = int(i) != m_sophiaMicro;
                    if (!round && !(b.clip && b.clipActive)) {
                        const float off =
                            std::remainder(std::atan2(flat.x, flat.y) - b.heading, 6.28318531f);
                        m_game.mind.turning = vf::game::turnsBody(off, m_game.mind.turning);
                        round = m_game.mind.turning;
                    }
                    if (round)
                        b.converse(flat);
                    // Eye contact: the head pitches toward the speaker's
                    // eyes while she speaks (cleared when the dialogue ends).
                    b.lookEye = m_camera.pos;
                    b.hasLook = true;
                } else if (int(i) == m_sophiaMicro) {
                    b.hasLook = false;
                }
                // FIRE SIT: while the fire burns, Sophia keeps it — she
                // walks over and sits at the pit, beside the player when he
                // sits there (as close as the pit allows), else at her own
                // seat on the approach side, facing the flames; when the
                // fire dies (or he stands) she rises through her stand clip.
                // Steering is App-side (heading target + walker response).
                const bool benchSeat = m_game.data.fire.seatY > 0.f;
                const std::string seatClip = benchSeat ? "bench" : "sit";
                if (int(i) == m_sophiaMicro && m_game.active && !herVoice &&
                    !minded && !m_game.chatting && m_game.data.fire.enabled &&
                    m_game.state.fireBurns() &&
                    (m_game.sitting || m_game.state.has("done:sophia_talk"))) {
                    const glm::vec3 firePos = m_game.data.fire.pos;
                    const glm::vec3 centre0 =
                        0.5f * (m_microOccluders[i].aabbMin + m_microOccluders[i].aabbMax);
                    const glm::vec3 cur = centre0 + b.offset;
                    glm::vec2 spot;
                    if (m_game.sitting) {
                        glm::vec2 toFire(m_game.sitPos.x - firePos.x,
                                         m_game.sitPos.z - firePos.z);
                        const float fl = glm::length(toFire);
                        toFire = fl > 1e-4f ? toFire / fl : glm::vec2(1.f, 0.f);
                        glm::vec2 lat(-toFire.y, toFire.x);
                        if (glm::dot(lat, glm::vec2(cur.x, cur.z) -
                                              glm::vec2(m_game.sitPos.x,
                                                        m_game.sitPos.z)) < 0.f)
                            lat = -lat;
                        spot = glm::vec2(m_game.sitPos.x + lat.x * 0.62f,
                                         m_game.sitPos.z + lat.y * 0.62f);
                    } else if (benchSeat) {
                        spot = glm::vec2(firePos.x, firePos.z) +
                               m_game.data.fire.seatDir * (m_game.data.fire.radius + 0.45f);
                    } else {
                        glm::vec2 fromFire(cur.x - firePos.x, cur.z - firePos.z);
                        if (glm::length(fromFire) < 1e-4f)
                            fromFire = glm::vec2(0.f, 1.f);
                        fromFire = glm::normalize(fromFire);
                        const float r = m_game.data.fire.radius + 0.55f;
                        spot = glm::vec2(firePos.x + fromFire.x * r,
                                         firePos.z + fromFire.y * r);
                    }
                    const float dist =
                        glm::length(glm::vec2(cur.x, cur.z) - spot);
                    const bool seatedHere = m_game.sophiaFireSit && b.clip &&
                                            b.clipActive && b.clip->name == seatClip;
                    auto findClip = [&](const char* nm) {
                        const vf::voxel::MicroClip* found = nullptr;
                        if (i < m_microClips.size())
                            for (const auto& c : m_microClips[i])
                                if (c->name == nm) {
                                    found = c.get();
                                    break;
                                }
                        return found;
                    };
                    if (seatedHere) {
                        b.converse(glm::vec2(firePos.x, firePos.z) -
                                   glm::vec2(cur.x, cur.z));
                        // the last of the way onto the seat, eased
                        const float k = std::min(1.f, dt * 4.f);
                        b.offset.x += (spot.x - cur.x) * k;
                        b.offset.z += (spot.y - cur.z) * k;
                    } else if (dist < 0.85f) {
                        if (const vf::voxel::MicroClip* sit = findClip(seatClip.c_str())) {
                            b.startClip(sit);
                            m_game.sophiaFireSit = true;
                            spdlog::info("game: sophia sits by the fire");
                        }
                    } else if (b.clip && b.clipActive && b.clip->name == "sit") {
                        // Seated somewhere else (the beach): stand first.
                        b.startClip(findClip("stand"));
                        b.clipReleased = true;
                    } else {
                        // round whatever is between, not straight at it
                        m_game.sophiaSteering = true;
                        sophiaWalkTo(i, b, dt, spot, 0.6f);
                    }
                } else if (int(i) == m_sophiaMicro &&
                           (m_game.sophiaFireSit || m_game.sophiaSteering) &&
                           !m_game.chatting && !herVoice && !minded) {
                    if (m_game.sophiaFireSit) {
                        const vf::voxel::MicroClip* stand = nullptr;
                        if (i < m_microClips.size() && !benchSeat) // off a log: just up
                            for (const auto& c : m_microClips[i])
                                if (c->name == "stand") {
                                    stand = c.get();
                                    break;
                                }
                        b.startClip(stand);
                        spdlog::info("game: sophia rises from the fire");
                    }
                    // Steering that never arrived (the player stood first)
                    // must not leak Command::Walk forever.
                    m_game.sophiaFireSit = false;
                    m_game.sophiaSteering = false;
                    b.hasHeadingTarget = false;
                    if (b.command == vf::voxel::MicroBehaviour::Command::Walk)
                        b.command = vf::voxel::MicroBehaviour::Command::Auto;
                }
                // GETTING UP. A `stage:"stand"` effect (gameUse) recorded
                // the intent; once the talking is over she stands. The stand
                // clip is an authored one-shot motion primitive; without one
                // the stance simply hands back to the gait.
                if (int(i) == m_sophiaMicro && !dialoguePlaying &&
                    !m_game.sophiaFireSit &&
                    m_game.state.has("stood:" + m_microOccluders[i].layerFile) &&
                    b.clip && b.clipActive && b.clip->name == "sit") {
                    const vf::voxel::MicroClip* stand = nullptr;
                    if (i < m_microClips.size())
                        for (const auto& c : m_microClips[i])
                            if (c->name == "stand") {
                                stand = c.get();
                                break;
                            }
                    const std::string was = b.clip->name;
                    b.startClip(stand);
                    b.clipReleased = true;
                    spdlog::info("micro: '{}' {} ({})",
                                 m_microOccluders[i].layerFile,
                                 stand ? "stands up" : "released its clip",
                                 was);
                }
            }
            // FIRST-PERSON BODY: pin this behaviour to the player. The feed
            // runs before update() so the gait poses from the speed actually
            // walked (the previous frame's final transform — behaviours
            // update before the game moves the player, and the render lands
            // on the camera either way).
            if (m_game.active &&
                m_microOccluders[i].layerFile ==
                    "../../assets/models/player_body.glb") {
                const vf::voxel::MicroOccluder& oc = m_microOccluders[i];
                const glm::vec3 size = oc.aabbMax - oc.aabbMin;
                const glm::vec3 cRel(0.5f * size.x, 0.f, 0.5f * size.z);
                const glm::vec3 fwd = m_camera.forward();
                b.heading = std::atan2(fwd.x, fwd.z);
                b.hasHeadingTarget = false;
                const float hy = b.heading;
                const glm::mat3 Ry(glm::vec3(std::cos(hy), 0.f, -std::sin(hy)),
                                   glm::vec3(0.f, 1.f, 0.f),
                                   glm::vec3(std::sin(hy), 0.f, std::cos(hy)));
                // seated a little behind the eyes: the chest must never stand
                // in the forward view, and looking down still finds it
                constexpr float kBehindEyes = 0.22f;
                b.offset = m_game.player.pos - oc.aabbMin - Ry * cRel -
                           glm::vec3(std::sin(hy), 0.f, std::cos(hy)) * kBehindEyes;
                static float lastWalked = -1.f;
                const float walked = m_game.player.walked;
                const float speedInst =
                    (lastWalked >= 0.f && dt > 1e-4f && walked >= lastWalked)
                        ? (walked - lastWalked) / dt
                        : 0.f;
                lastWalked = walked;
                if (m_game.sitting) {
                    b.command = vf::voxel::MicroBehaviour::Command::Stop;
                    // hips on the ground, so the folded legs lie below the view
                    // (on a log: hips on its top, which is where he stands)
                    const bool bench = m_game.data.fire.seatY > 0.f &&
                                       glm::distance(glm::vec2(m_game.sitPos.x, m_game.sitPos.z),
                                                     glm::vec2(m_game.data.fire.pos.x,
                                                               m_game.data.fire.pos.z)) < 3.f;
                    b.offset.y -= bench ? 0.84f : 0.62f;
                    {
                        b.poseRot.assign(b.rig.bones.size(), glm::mat3(1.f));
                        auto setPose = [&](const char* nm, glm::vec3 deg) {
                            for (size_t bi = 0; bi < b.rig.bones.size(); ++bi)
                                if (b.rig.bones[bi].name == nm)
                                    b.poseRot[bi] = vf::voxel::boneEulerMatrix(
                                        b.rig.bones[bi].role ==
                                                vf::voxel::BoneRole::Knee
                                            ? deg * 0.5f
                                            : deg);
                        };
                        // Floor sit, legs crossed: thighs forward+out, shins
                        // folded back under, hands resting toward the knees.
                        setPose("thigh_l", bench ? glm::vec3(-104.f, -8.f, 0.f)
                                                 : glm::vec3(-95.f, -38.f, 14.f));
                        setPose("thigh_r", bench ? glm::vec3(-104.f, 8.f, 0.f)
                                                 : glm::vec3(-95.f, 38.f, -14.f));
                        setPose("shin_l", glm::vec3(bench ? 104.f : 128.f, 0.f, 0.f));
                        setPose("shin_r", glm::vec3(bench ? 104.f : 128.f, 0.f, 0.f));
                        setPose("foot_l", glm::vec3(-18.f, 0.f, 0.f));
                        setPose("foot_r", glm::vec3(-18.f, 0.f, 0.f));
                        setPose("spine", glm::vec3(9.f, 0.f, 0.f));
                        setPose("chest", glm::vec3(7.f, 0.f, 0.f));
                        setPose("neck", glm::vec3(2.f, 0.f, 0.f));
                        setPose("head", glm::vec3(-12.f, 0.f, 0.f));
                        setPose("upperarm_l", glm::vec3(-34.f, 0.f, 8.f));
                        setPose("upperarm_r", glm::vec3(-34.f, 0.f, -8.f));
                        setPose("forearm_l", glm::vec3(-42.f, 0.f, 0.f));
                        setPose("forearm_r", glm::vec3(-42.f, 0.f, 0.f));
                        b.poseActive = true;
                    }
                } else {
                    const bool moving =
                        speedInst > 0.15f && m_game.player.onGround;
                    // standing still, hold the body upright: left to itself a
                    // grazer's idle bends it forward, into the eyes
                    b.poseActive = !moving;
                    if (!moving)
                        b.poseRot.assign(b.rig.bones.size(), glm::mat3(1.f));
                    b.command = moving
                                    ? vf::voxel::MicroBehaviour::Command::Walk
                                    : vf::voxel::MicroBehaviour::Command::Stop;
                    if (moving) {
                        b.speed = std::clamp(speedInst, 0.2f, 6.f);
                        b.stride = std::clamp(speedInst * 0.55f, 0.7f, 1.7f);
                    }
                }
                // Swimming/climbing: the camera IS the body then, own limbs
                // would block the view — sink it out of sight.
                static const bool hidden = [] {
                    const char* e = getenv("VF_FP_BODY");
                    return e && e[0] == '0';
                }();
                if (hidden || m_game.player.inWater || m_game.player.onTrunk ||
                    m_game.player.climbing)
                    b.offset.y -= 60.f;
            }
            if (m_game.active && int(i) == m_sophiaMicro)
                sophiaStance(b, dt);
            b.update(dt);
            // How long the cached escape answer has stood unanswered.
            b.scanAge += dt;
        }

        // OBSTACLE RESPONSE. The behaviour itself has no notion of geometry
        // (it is a pure transform), so the collision lives here: a candidate
        // step that overlaps a world object or another micro object is
        // withdrawn, and the heading is turned toward the first free retry.
        // If every retry is blocked the animal stops to graze, which is also
        // the only state that cannot walk into the obstacle next frame.
        const double tObst0 = costTrace ? nowMs() : 0.0;
        double probeMs = 0.0;
        bool blockedNow = false;
        int whyNow = 0; // 1 water, 2 world object cell, 3 another micro object
        if (!frozen && i < m_microFields.size() &&
            m_microOccluders[i].layerFile !=
                "../../assets/models/player_body.glb") {
            // (the first-person body is pinned to the player by the feed
            // above; obstacle withdrawal/escape would fight it every frame)
            // Sophia on an errand follows a way searched for her own width
            // (walk_path); the animals' round footprint would refuse gaps it fits.
            blockedNow = !(int(i) == m_sophiaMicro &&
                           ((m_game.mind.order != "none" && !m_game.mind.path.empty()) ||
                            m_game.sophiaFireSit)) &&
                         microFootprintBlocked(int(i), b.offset, &whyNow);
            if (costTrace) {
                probeMs = nowMs() - tObst0;
                cProbe += probeMs;
                ++cProbeCalls;
            }
        }
        if (blockedNow) {
            if (costTrace)
                ++cBlocked;
            // EMBEDDED RECOVERY. Probe the pose the animal is STANDING in. If
            // that is blocked too, turning cannot help: every candidate step
            // lies inside the same shape. The old response then pinned Graze
            // with stateT = 0 on EVERY blocked frame, so a goat spawned inside
            // a hollow tree trunk treadmilled there forever (measured on
            // LighthouseIsle: goat_1 at (-17.19, 1.1, -12.03) inside the barn
            // tree's interior, 181/181 frames blocked, 0 m travelled). Find
            // the nearest free pose and hand it to the behaviour, which walks
            // there; the refused step is withdrawn. This must come BEFORE the
            // scan: all 16 scan directions start inside the obstacle.
            if (!frozen && i < m_microFields.size() &&
                i < m_microOccluders.size() && !b.escapeValid &&
                microFootprintBlocked(int(i), prevOffset)) {
                glm::vec3 target;
                if (microNearestFreeOffset(int(i), prevOffset, target)) {
                    b.escapeValid = true;
                    b.escapeTarget = target;
                    b.state = vf::voxel::MicroBehaviour::State::Walk;
                    b.scanValid = false;
                    spdlog::info("micro: '{}' embedded at ({:+.2f},{:+.2f},"
                                 "{:+.2f}); walking out to ({:+.2f},{:+.2f})",
                                 m_microOccluders[i].layerFile,
                                 double(b.offset.x), double(b.offset.y),
                                 double(b.offset.z), double(target.x),
                                 double(target.z));
                }
                // Do not accept the step into solid: the recovery starts from
                // the pose the animal actually occupied.
                b.offset = prevOffset;
                b.gait = prevGait;
            }
            if (b.escapeValid) {
                // The recovery owns the pose this frame: update() already
                // stepped toward the free spot. Do not withdraw, scan or
                // graze - the App re-probes the pose next frame, and a free
                // verdict ends the recovery.
            } else {
            // The animal is touching something. It must TURN AWAY, and the
            // turn must be a TARGET, not a jump: a jump is applied on every
            // frame while the obstacle is still there, so the heading
            // advanced +1.2 rad EVERY FRAME and the animal span in place -
            // which is what the flickering and the "moving too fast" turned
            // out to be. With a target the animal swings round at a limited
            // rate and walks off once it faces clear ground.
            //
            // The scan's LATER rungs are the animal's own FOOTPRINT, not the
            // frame's: with a frame step of a fraction of a millimetre in a
            // headless run, rungs that close all give the same verdict and the
            // scan could not tell a clear corridor from a blocked one. The
            // FIRST rung is deliberately the frame's step - see below.
            const float step = std::max(b.speed * std::min(dt, 0.1f), 0.55f);
            // Withdraw the refused step FIRST: everything below starts from
            // where the animal actually is, not from where it wished to be.
            b.offset = prevOffset;
            // Keep the gait moving slowly so the legs don't freeze mid-turn.
            b.gait = prevGait + step * 0.5f;

            // RE-RUN THE CLEARANCE SCAN ONLY WHEN ITS ANSWER CAN BE WRONG.
            // The scan is 64 footprint probes and cost ~0.19 ms - by far the
            // most expensive thing this function does - while it only ever
            // picks a DIRECTION. Its answer is stale when the pose moved
            // (the footprint is a circumscribed cylinder around the offset,
            // so the offset is the only thing that moves it), when the body
            // has swung far enough that the cached absolute angle no longer
            // means "where I point now", when the cached direction was
            // reached (then ask again from here), or when it has timed out
            // (the world can change under a still animal).
            const float moved =
                std::hypot(b.offset.x - b.scanOffset.x,
                           b.offset.z - b.scanOffset.z);
            float swung = b.heading - b.scanHeading;
            while (swung > 3.14159265f) swung -= 6.28318531f;
            while (swung < -3.14159265f) swung += 6.28318531f;
            // "We are AT the direction we picked and still stuck": the cached
            // answer has been used up, so ask again. Measured against the
            // heading rather than against hasHeadingTarget, because the
            // unblocked branch below clears that flag on every free frame -
            // keying the rescan off it collapsed the throttle back into a
            // rescan per blocked frame.
            float arrivedAt = b.scanAngle - b.heading;
            while (arrivedAt > 3.14159265f) arrivedAt -= 6.28318531f;
            while (arrivedAt < -3.14159265f) arrivedAt += 6.28318531f;
            const bool arrived =
                b.scanClear > 0.f && std::abs(arrivedAt) <= 0.20f;
            const bool needNever = !b.scanValid;
            const bool needMove = moved > 0.25f;
            const bool needSwing = std::abs(swung) > 0.6f;
            const bool needArrive = arrived;
            const bool needAge = b.scanAge > 0.4f;
            if (needNever || needMove || needSwing || needArrive || needAge) {
                if (costTrace) {
                    ++cScanRuns;
                    cRNever += needNever ? 1 : 0;
                    cRMove += needMove ? 1 : 0;
                    cRSwing += needSwing ? 1 : 0;
                    cRArrive += needArrive ? 1 : 0;
                    cRAge += needAge ? 1 : 0;
                }
                constexpr int N = 16;
                float clears[N] = {};
                float bestClear = -1.f;
                float bestAngle = prevHeading;
                int bestK = 0;
                // The first rung is the FRAME'S OWN STEP, and that is
                // load-bearing. Measured 2026-10-25 (VF_TRACE_BEHAVIOUR): the
                // animal stood in free space (`hereBlocked=false`), the step
                // 3 mm ahead was inside a world object (`stepWhy=2`), and the
                // scan - whose first rung was at 0.5*step = 0.275 m - still
                // called that direction clear for the whole 1.1 m. So k=0
                // won, the target equalled the current heading, the heading
                // never turned, the refused step was withdrawn every frame,
                // and the animal sat in a limit cycle until the state machine
                // happened to choose Graze. Testing the position the animal
                // will ACTUALLY occupy next frame makes k=0's verdict equal
                // the probe's verdict, so a refused step always loses and the
                // animal turns toward a direction whose near field is free.
                const float fstep = b.speed * std::min(dt, 0.1f);
                for (int k = 0; k < N; ++k) {
                    const float a =
                        prevHeading + (float(k) / float(N)) * 6.28318531f;
                    // How far can we step in this direction before hitting?
                    float clear = 0.f;
                    for (int s = 0; s <= 4; ++s) {
                        const float d = (s == 0) ? fstep
                                                 : step * float(s) * 0.5f;
                        glm::vec3 cand = prevOffset;
                        cand.x += std::sin(a) * d;
                        cand.z += std::cos(a) * d;
                        if (microFootprintBlocked(int(i), cand))
                            break;
                        clear = float(s + 1);
                    }
                    clears[k] = clear;
                    if (clear > bestClear) {
                        bestClear = clear;
                        bestAngle = a;
                        bestK = k;
                    }
                }
                if (costTrace && cScanRuns <= 60) {
                    // Trace only: is the spot we are STANDING on blocked too,
                    // or only the few millimetres we tried to advance? That is
                    // the difference between "already inside the obstacle" and
                    // "a hair's breadth from it" - and if we are standing free
                    // while stepping 3 mm forward is blocked, no amount of
                    // turning can ever clear the step.
                    int whyHere = 0;
                    const bool hereBlocked =
                        microFootprintBlocked(int(i), prevOffset, &whyHere);
                    spdlog::info(
                        "rescan#{:d} k={} clear={} clears={:.0f}{:.0f}{:.0f}"
                        "{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}"
                        "{:.0f}{:.0f}{:.0f}{:.0f}{:.0f} heading={:+.3f} "
                        "stepWhy={} hereBlocked={} hereWhy={} "
                        "at=({:+.3f},{:+.3f},{:+.3f})",
                        int(cScanRuns), bestK, bestClear, clears[0], clears[1],
                        clears[2], clears[3], clears[4], clears[5], clears[6],
                        clears[7], clears[8], clears[9], clears[10],
                        clears[11], clears[12], clears[13], clears[14],
                        clears[15], double(prevHeading), whyNow, hereBlocked,
                        whyHere, double(b.offset.x), double(b.offset.y),
                        double(b.offset.z));
                }
                b.scanValid = true;
                b.scanAngle = bestAngle;
                b.scanClear = bestClear;
                b.scanOffset = prevOffset;
                b.scanHeading = prevHeading;
                b.scanAge = 0.f;
            }

            // APPLY the decision, cached or fresh - the same writes a fresh
            // scan would make, so a throttled animal behaves like a scanned
            // one, only cheaper. Re-asserting it on every blocked frame also
            // keeps stateT pinned in Graze exactly as before, so a cached
            // graze cannot expire halfway round the obstacle.
            if (b.scanClear > 0.f) {
                // Convert to a relative turn, wrapped.
                float d = b.scanAngle - b.heading;
                while (d > 3.14159265f) d -= 6.28318531f;
                while (d < -3.14159265f) d += 6.28318531f;
                b.headingTarget = b.heading + d;
                b.hasHeadingTarget = true;
                // The head leads the turn.
                b.headTurn = glm::clamp(d, -0.8f, 0.8f);
            } else {
                b.hasHeadingTarget = false;
                b.state = vf::voxel::MicroBehaviour::State::Graze;
                b.stateT = 0.0f;
            }
            } // !b.escapeValid
        } else {
            b.hasHeadingTarget = false;
            b.escapeValid = false;
            // The cache is NOT dropped here. It is the whole point of the
            // throttle: a turning animal alternates free/blocked frames (the
            // probe position moves every frame), so invalidating on every
            // free frame collapsed the throttle back to a rescan per blocked
            // frame - measured: 775 rescans over 2400 frames, i.e. no better
            // than the 832 it replaced. The three staleness tests above are
            // what expire it: a still world expires with scanAge (0.4 s), a
            // moving pose with `moved`, a turning body with `swung`.
        }
        const double tObst1 = costTrace ? nowMs() : 0.0;
        if (costTrace)
            cScan += tObst1 - tObst0 - probeMs;

        // Pose-aware ground clamp: animate the bones FIRST so the clamp can
        // account for a swinging leg that dips below the rest bottom (the
        // animal's feet must not sink into the terrain). The bone transforms
        // are in the ANCHORED frame and independent of the locomotion offset,
        // so re-running animateBones after the clamp would be identical.
        // SLOPE FEED. A legged `followGround` walker gets the terrain under
        // its hooves BEFORE the bones are posed: groundAt makes legIK plant
        // each hoof on its own ground, and the slope targets (the terrain
        // gradient across the stance, recomputed every frame) tilt the body
        // onto the local slope — eased inside update(), so this frame's pose
        // uses last frame's tilt and the targets apply from the next. Without
        // it a rigid flat body touches a slope with only its highest hoof.
        // Skipped for a frozen (pinned) pose, whose determinism is the point.
        // (The studio target needs no exemption: with no world loaded every
        // terrainTopAt sample is invalid and both the targets and legIK's
        // groundY fall back to the flat plane; with --anim-world the terrain
        // is real and the feed is correct there too.)
        {
            const bool slopeWanted = b.followGround && !frozen;
            b.groundAt =
                slopeWanted
                    ? std::function<float(float, float)>(
                          [this](float x, float z) { return terrainTopAt(x, z); })
                    : std::function<float(float, float)>();
            b.slopePitchTarget = 0.f;
            b.slopeRollTarget = 0.f;
            if (slopeWanted && !b.rig.bones.empty()) {
                thread_local std::vector<glm::vec3> restTips, posedTips;
                const int nh = b.hoofTips(restTips, posedTips);
                glm::vec3 fwdR = b.rig.forward;
                const float fl = glm::length(fwdR);
                if (nh > 0 && fl > 1e-4f) {
                    fwdR /= fl;
                    glm::vec3 sideR = glm::cross(b.rig.up, fwdR);
                    const float sl = glm::length(sideR);
                    if (sl > 1e-4f) {
                        sideR /= sl;
                        float halfL = 0.f, halfW = 0.f;
                        for (const glm::vec3& t : restTips) {
                            const glm::vec3 d = t - b.rig.center;
                            halfL = std::max(halfL, std::abs(glm::dot(d, fwdR)));
                            halfW = std::max(halfW, std::abs(glm::dot(d, sideR)));
                        }
                        if (halfL > 0.05f && halfW > 0.03f) {
                            const float yaw =
                                b.heading + (b.sideways ? 1.5707963f : 0.f);
                            const glm::vec3 fwdW(std::sin(yaw), 0.f, std::cos(yaw));
                            const glm::vec3 sideW(std::cos(yaw), 0.f, -std::sin(yaw));
                            const float cx = b.pivot.x + b.offset.x;
                            const float cz = b.pivot.z + b.offset.z;
                            const float gF = terrainTopAt(cx + fwdW.x * halfL,
                                                          cz + fwdW.z * halfL);
                            const float gB = terrainTopAt(cx - fwdW.x * halfL,
                                                          cz - fwdW.z * halfL);
                            const float gS = terrainTopAt(cx + sideW.x * halfW,
                                                          cz + sideW.z * halfW);
                            const float gO = terrainTopAt(cx - sideW.x * halfW,
                                                          cz - sideW.z * halfW);
                            if (gF > -1e8f && gB > -1e8f && gS > -1e8f && gO > -1e8f) {
                                b.slopePitchTarget =
                                    std::clamp(-std::atan2(gF - gB, 2.f * halfL),
                                               -0.35f, 0.35f);
                                b.slopeRollTarget =
                                    std::clamp(std::atan2(gS - gO, 2.f * halfW),
                                               -0.35f, 0.35f);
                            }
                        }
                    }
                }
            }
        }
        b.animateBones();
        // GROUND CLAMP. A grazing animal stands on the terrain. For a legged
        // rig the clamp is PER-HOOF (below): each posed hoof bottom against
        // the terrain under itself, tightest constraint wins. `followGround`
        // walkers correct BOTH ways - an animal authored a little above the
        // heightfield must settle onto it, not hover - and do so gently so a
        // step in the terrain eases the body instead of snapping it.
        // `offset.y` is the locomotion channel: it is NOT reset by the gait
        // bob (which lives in `bodyOffset`), so this correction accumulates
        // across frames. A rig with no legs (a rigid scuttler) keeps the
        // older AABB rule: lowest posed AABB corner to the highest corner
        // ground, which is exact for a single rigid box.
        if (i < m_microFields.size() && i < m_microOccluders.size()) {
            const vf::voxel::MicroField& f = m_microFields[i];
            const vf::voxel::MicroOccluder& o = m_microOccluders[i];
            if (f.size3() > 0 && f.solidMax.x >= f.solidMin.x) {
                // solidMin/Max EXCLUDE the grid's air margin; adding origin +
                // worldOffset turns them into metres in the world.
                const glm::vec3 grid = o.worldOffset + f.origin;
                const glm::vec3 lo = grid + glm::vec3(f.solidMin) * f.voxel;
                const glm::vec3 hi =
                    grid + glm::vec3(f.solidMax + 1) * f.voxel;
                // PER-HOOF GROUND CONTACT, the normal path for a legged
                // walker: each hoof's posed bottom (tip minus the skirt below
                // the joint, measured against the rest AABB bottom `lo.y`, so
                // at rest every hoof bottom IS lo.y) against the terrain under
                // itself; offset.y moves by the tightest constraint. A lifted
                // swing hoof never binds. The rule this replaces — lowest
                // posed AABB corner vs highest corner ground — held the isle's
                // sheep and goats 0.2–0.6 m in the air (VF_TRACE_GROUND,
                // measured 2026-12-09): the corners are EMPTY points, and
                // rotating them by their nearest bone (a grazing head chain, a
                // swinging leg) drags the phantom bottom decimetres below any
                // real hoof, while the highest AABB corner sits beyond the
                // stance on ground no hoof ever stands on.
                bool hoofClamped = false;
                {
                    thread_local std::vector<glm::vec3> restTips, posedTips;
                    const int nh = b.hoofTips(restTips, posedTips);
                    float deficit = -1e9f, clearMin = 1e9f, clearMax = -1e9f;
                    for (int k = 0; k < nh; ++k) {
                        const float skirt = restTips[size_t(k)].y - lo.y;
                        const glm::vec3 w =
                            b.rot * (posedTips[size_t(k)] - b.pivot) + b.pivot;
                        const float g =
                            terrainTopAt(w.x + b.offset.x, w.z + b.offset.z);
                        if (g <= -1e8f)
                            continue;
                        const float clear =
                            (w.y - skirt + b.renderOffset().y) - g;
                        clearMin = std::min(clearMin, clear);
                        clearMax = std::max(clearMax, clear);
                        deficit = std::max(deficit, 0.002f - clear);
                    }
                    if (deficit > -1e8f) {
                        hoofClamped = true;
                        float applied = 0.f;
                        if (b.followGround)
                            applied = std::clamp(deficit, -0.02f, 0.03f);
                        else if (deficit > 0.f)
                            applied = std::min(deficit, 0.03f);
                        b.offset.y += applied;
                        static const bool traceHoof =
                            getenv("VF_TRACE_GROUND") != nullptr;
                        if (traceHoof && b.followGround) {
                            static int seen[512] = {};
                            if (i < 512 && (++seen[i] % 60) == 0)
                                spdlog::info(
                                    "ground[{}] '{}' hoof deficit={:+.3f} applied={:+.3f} "
                                    "hoofClear[min={:+.3f} max={:+.3f} n={}] gaitBob={:+.3f} "
                                    "slope=({:+.3f},{:+.3f}) state={} off.y={:+.3f}",
                                    i, o.layerFile, double(deficit), double(applied),
                                    double(clearMin + applied), double(clearMax + applied),
                                    nh, double(b.gaitBob), double(b.slopePitch),
                                    double(b.slopeRoll), int(b.state), double(b.offset.y));
                        }
                    }
                }
                if (!hoofClamped) {
                float ground =
                    terrainTopAt(0.5f * (lo.x + hi.x) + b.offset.x,
                                    0.5f * (lo.z + hi.z) + b.offset.z);
                const float xs[2] = { lo.x + b.offset.x, hi.x + b.offset.x };
                const float zs[2] = { lo.z + b.offset.z, hi.z + b.offset.z };
                for (float x : xs)
                    for (float z : zs)
                        ground = std::max(ground, terrainTopAt(x, z));
                if (ground > -1e8f) {
                    // Pose-aware bottom: transform the 8 corners of the rest
                    // solid AABB by their nearest bone + the behaviour
                    // rotation, so a swinging leg that dips below the rest
                    // bottom is caught (feet must not sink or slide).
                    float posedLowest = lo.y;
                    if (!b.rig.bones.empty()) {
                        float minY = 1e9f;
                        for (int cx = 0; cx < 2; ++cx)
                            for (int cy = 0; cy < 2; ++cy)
                                for (int cz = 0; cz < 2; ++cz) {
                                    glm::vec3 c(
                                        lo.x + (cx ? (hi.x - lo.x) : 0.f),
                                        lo.y + (cy ? (hi.y - lo.y) : 0.f),
                                        lo.z + (cz ? (hi.z - lo.z) : 0.f));
                                    // The rig's joints and the bone transforms
                                    // are in the ANCHORED frame (the loader
                                    // shifted the derived rig by worldOffset).
                                    // `lo`/`hi` are already world metres, so
                                    // keep them there: converting c back to
                                    // the field's local frame made the
                                    // nearest-bone test pick an arbitrary bone
                                    // and posedLowest read ~0 instead of the
                                    // animal's real base height - the clamp
                                    // then "lifted" a walker that was already
                                    // standing on the terrain.
                                    int bn = 0;
                                    float bd = 1e9f;
                                    for (int k = 0; k < (int)b.rig.bones.size(); ++k) {
                                        const glm::vec3 ab =
                                            b.rig.bones[size_t(k)].b -
                                            b.rig.bones[size_t(k)].a;
                                        const float t = glm::clamp(
                                            glm::dot(c - b.rig.bones[size_t(k)].a, ab) /
                                                glm::max(glm::dot(ab, ab), 1e-12f),
                                            0.0f, 1.0f);
                                        const float d = glm::length(
                                            c - (b.rig.bones[size_t(k)].a + ab * t));
                                        if (d < bd) {
                                            bd = d;
                                            bn = k;
                                        }
                                    }
                                    glm::vec3 posed =
                                        b.boneRot[size_t(bn)] * c +
                                        b.boneXform[size_t(bn)];
                                    glm::vec3 world =
                                        b.rot * (posed - b.pivot) + b.pivot;
                                    minY = std::min(minY, world.y);
                                }
                        if (minY < 1e8f)
                            posedLowest = minY;
                    }
                    const float bottom = b.renderOffset().y + posedLowest;
                    if (b.followGround) {
                        // both ways, gently: a walker on a slope neither
                        // sinks in nor floats off it
                        const float need = ground + 0.002f - bottom;
                        b.offset.y += std::clamp(need, -0.02f, 0.03f);
                    } else if (ground > bottom) {
                        // Rate-limit the lift so a sudden step in the terrain
                        // (a slope under the footprint) eases the body up
                        // instead of snapping it - snapping reads as a jump.
                        // Lift-only: a dip is never a fall, and an authored
                        // platform height survives.
                        const float need = ground - bottom + 0.002f;
                        const float cap = 0.03f; // m per frame
                        b.offset.y += std::min(need, cap);
                    }
                    // VF_TRACE_GROUND: what the clamp SERVED vs what the hooves
                    // actually got. `ground` is the max over the rest AABB's
                    // corners and `posedLowest` the lowest posed AABB corner -
                    // neither is a hoof. Compare both against the posed leg
                    // tips and the terrain under each, and the hover (or sink)
                    // decomposes into corner-max vs phantom-corner terms.
                    static const bool traceGround = getenv("VF_TRACE_GROUND") != nullptr;
                    if (traceGround && b.followGround) {
                        static int seen[512] = {};
                        if (i < 512 && (++seen[i] % 60) == 0) {
                            float hoofMin = 1e9f, hoofMax = -1e9f;
                            int hooves = 0;
                            for (size_t k = 0; k < b.rig.bones.size(); ++k) {
                                const auto& rb = b.rig.bones[k];
                                const bool lower = rb.role == vf::voxel::BoneRole::LowerLeg;
                                bool isParent = false;
                                if (rb.role == vf::voxel::BoneRole::Leg)
                                    for (const auto& ob : b.rig.bones)
                                        if (ob.role == vf::voxel::BoneRole::LowerLeg &&
                                            ob.parent == int(k))
                                            isParent = true;
                                if (!lower && !(rb.role == vf::voxel::BoneRole::Leg && !isParent))
                                    continue;
                                if (k >= b.boneRot.size() || k >= b.boneXform.size())
                                    continue;
                                const glm::vec3 posed = b.boneRot[k] * rb.b + b.boneXform[k];
                                const glm::vec3 w = b.rot * (posed - b.pivot) + b.pivot;
                                const float g = terrainTopAt(w.x + b.offset.x, w.z + b.offset.z);
                                if (g <= -1e8f)
                                    continue;
                                const float clear =
                                    w.y + b.renderOffset().y - g;
                                hoofMin = std::min(hoofMin, clear);
                                hoofMax = std::max(hoofMax, clear);
                                ++hooves;
                            }
                            spdlog::info(
                                "ground[{}] '{}' groundMax={:+.3f} lo.y={:+.3f} "
                                "posedLowest={:+.3f} phantom={:+.3f} bottomGround={:+.3f} "
                                "hoofClear[min={:+.3f} max={:+.3f} n={}] gaitBob={:+.3f} "
                                "state={} off.y={:+.3f}",
                                i, o.layerFile, double(ground), double(lo.y),
                                double(posedLowest), double(lo.y - posedLowest),
                                double(b.renderOffset().y + posedLowest - ground),
                                hooves ? hoofMin : 0.0, hooves ? hoofMax : 0.0, hooves,
                                double(b.gaitBob), int(b.state), double(b.offset.y));
                        }
                    }
                }
                } // !hoofClamped (the AABB fallback above)
            }
        }
        if (costTrace)
            cAnim += nowMs() - tObst1;
        if (costTrace)
            spdlog::info("behaviour {} frame {} offset=({:+.4f},{:+.4f},{:+.4f}) "
                         "heading={:+.2f} gait={:+.2f} state {}",
                         i, m_frameIdx, double(b.offset.x), double(b.offset.y),
                         double(b.offset.z), double(b.heading), double(b.gait),
                         int(b.state));
        const double tUp0 = costTrace ? nowMs() : 0.0;
        // The RENDERED offset, not `offset`: legIK plants hooves in the
        // renderOffset frame (toWorld/toLocal fold the gait bob in), so
        // uploading bare `offset` here rendered every walking hoof
        // |gaitBob| above its planted spot — the sink the legs were posed
        // for never reached the screen.
        m_microSvoPass.setWorldAnimation(i, b.renderOffset(), b.rot, b.pivot, true);
        // The SKELETON's bones: the gait drives them, and the pass rewrites
        // their rotations (the segments and the joints stay as they were
        // uploaded). Sophia's face augments hers in place first (jaw/gaze).
        if (int(i) == m_sophiaMicro)
            sophiaFace(b, dt);
        m_microSvoPass.setBoneRotations(i, b.boneRot, b.boneXform);
        // The COAT follows the walk: the behaviour moves the animal, and a
        // coat left in the rest pose would hang in the air where the animal
        // used to be.
        if (fi >= 0 && !noFurAnim) {
            m_furPass.setWorldAnimation(size_t(fi), b.renderOffset(), b.rot, b.pivot, true);
            // Per-bone: the bones' transforms are in the WORLD frame (the rig
            // was shifted by the layer's offset); the fur cards live in the
            // object's LOCAL frame. The translation must be converted with
            // the rotation applied: t_local = R*frame + t_world - frame.
            //
            // NOTE the two indices: `fi` is the FUR row (only objects that
            // grow a coat get one) and `i` is the MICRO world. They differ as
            // soon as a furless object precedes the furry one - the vase and
            // urn are micro worlds 0/1, the alpaca is 2 but fur row 0 - so
            // indexing the field with `fi` reads ANOTHER OBJECT's frame and
            // throws the whole coat metres away from the body.
            const glm::vec3 frame =
                m_microFields[size_t(i)].origin +
                m_microOccluders[size_t(i)].worldOffset;
            std::vector<glm::vec3> xformLocal = b.boneXform;
            for (size_t k = 0; k < xformLocal.size() && k < b.boneRot.size(); ++k)
                xformLocal[k] = b.boneRot[k] * frame + b.boneXform[k] - frame;
            m_furPass.setBoneRotations(size_t(fi), b.boneRot, xformLocal);
        }
        // DIAGNOSTIC (VF_TEST_FUR_STAT=1, frame 0 only): measures the rule
        // the SHADER uses on the POSED surface, and how far that rule moves
        // the fur's texture coordinate when the animal MOVES.
        //
        // The texture is sampled at the point UN-BONED into the rest pose
        // (microBoneAt -> microUnbone), so the fur stays glued to the skin
        // only if the bone rule is stable. The shader's rule un-bones the
        // POSED point with EACH bone's own transform and measures the result
        // against THAT bone's rest segment, then takes the nearest.
        //
        // This probe poses each exposed rest cell by its REST-POSE owner (the
        // bone whose segment is nearest the cell at rest - the truth), then
        // reports three comparisons:
        //   shader    - the shader rule's bone flips and texture drift against
        //               the rest assignment;
        //   old rule  - the same for the retired "nearest REST segment to the
        //               POSED point" rule (it reclassifies what the pose moved);
        //   walk A->B - the shader rule's bone flips and texture drift between
        //               the pinned pose and the same pose a quarter stride
        //               later - FUR SLIDE WHILE THE ANIMAL MOVES, as a number.
        // Feeding the REST position straight to a non-rest pose (the old
        // probe) measures a configuration the renderer never visits.
        if (furStat && m_frameIdx == 0 &&
            i < m_microFields.size() && i < m_microOccluders.size()) {
            const vf::voxel::MicroField& f = m_microFields[i];
            const glm::vec3 frame = m_microOccluders[i].worldOffset + f.origin;
            const int nb = int(b.rig.bones.size());
            if (nb > 0 && f.size3() > 0) {
                auto segDist = [](const glm::vec3& p, const glm::vec3& a,
                                  const glm::vec3& c) {
                    const glm::vec3 ab = c - a;
                    const float t = glm::clamp(
                        glm::dot(p - a, ab) / glm::max(glm::dot(ab, ab), 1e-12f),
                        0.0f, 1.0f);
                    return glm::length(p - (a + ab * t));
                };
                // A second pose a quarter stride later. animateBones() reads
                // only gait/graze/state, so a copy is enough.
                vf::voxel::MicroBehaviour poseB = b;
                poseB.gait = b.gait + 1.5707963f;
                poseB.animateBones();
                auto shaderRule = [&](const glm::vec3& p,
                                      const std::vector<glm::mat3>& rot,
                                      const std::vector<glm::vec3>& xf,
                                      int& boneOut, glm::vec3& restOut) {
                    boneOut = -1;
                    float bestD = 1e30f;
                    for (int k = 0; k < nb; ++k) {
                        const glm::vec3 q =
                            glm::transpose(rot[size_t(k)]) * (p - xf[size_t(k)]);
                        const float d = segDist(q, b.rig.bones[size_t(k)].a,
                                                b.rig.bones[size_t(k)].b);
                        if (d < bestD) {
                            bestD = d;
                            boneOut = k;
                            restOut = q;
                        }
                    }
                };
                auto oldRule = [&](const glm::vec3& p, int& boneOut,
                                   glm::vec3& restOut) {
                    boneOut = -1;
                    float bestD = 1e30f;
                    for (int k = 0; k < nb; ++k) {
                        const float d = segDist(p, b.rig.bones[size_t(k)].a,
                                                b.rig.bones[size_t(k)].b);
                        if (d < bestD) {
                            bestD = d;
                            boneOut = k;
                            restOut = glm::transpose(b.boneRot[size_t(k)]) *
                                      (p - b.boneXform[size_t(k)]);
                        }
                    }
                };
                size_t surf = 0, newFlip = 0, oldFlip = 0, driftFlip = 0;
                size_t neckSurf = 0, neckNewFlip = 0, neckDriftFlip = 0;
                double newSum = 0.0, newMax = 0.0;
                double oldSum = 0.0, oldMax = 0.0;
                double driftSum = 0.0, driftMax = 0.0;
                // Where the drift lives, by the owner's role.
                size_t roleSurf[5] = { 0, 0, 0, 0, 0 };
                size_t roleFlip[5] = { 0, 0, 0, 0, 0 };
                double roleDrift[5] = { 0, 0, 0, 0, 0 };
                size_t pairFlip[5][5] = {};
                glm::vec3 maxDriftRest(0.0f);
                for (int z = 1; z + 1 < f.dim.z; ++z)
                    for (int y = 1; y + 1 < f.dim.y; ++y)
                        for (int x = 1; x + 1 < f.dim.x; ++x) {
                            const size_t ci = f.idx(x, y, z);
                            if (!f.solid[ci])
                                continue;
                            const bool exposed =
                                !f.solid[f.idx(x + 1, y, z)] ||
                                !f.solid[f.idx(x - 1, y, z)] ||
                                !f.solid[f.idx(x, y + 1, z)] ||
                                !f.solid[f.idx(x, y - 1, z)] ||
                                !f.solid[f.idx(x, y, z + 1)] ||
                                !f.solid[f.idx(x, y, z - 1)];
                            if (!exposed)
                                continue;
                            const glm::vec3 rest =
                                frame + (glm::vec3(x, y, z) + 0.5f) * f.voxel;
                            // The truth: the bone nearest the cell AT REST.
                            int owner = 0;
                            float ownerD = 1e30f;
                            for (int k = 0; k < nb; ++k) {
                                const float d =
                                    segDist(rest, b.rig.bones[size_t(k)].a,
                                            b.rig.bones[size_t(k)].b);
                                if (d < ownerD) {
                                    ownerD = d;
                                    owner = k;
                                }
                            }
                            const glm::vec3 pA =
                                b.boneRot[size_t(owner)] * rest +
                                b.boneXform[size_t(owner)];
                            const glm::vec3 pB =
                                poseB.boneRot[size_t(owner)] * rest +
                                poseB.boneXform[size_t(owner)];
                            int newA = -1, newB = -1, oldA = -1;
                            glm::vec3 qA(0.0f), qB(0.0f), qOld(0.0f);
                            shaderRule(pA, b.boneRot, b.boneXform, newA, qA);
                            shaderRule(pB, poseB.boneRot, poseB.boneXform, newB, qB);
                            oldRule(pA, oldA, qOld);
                            const double eNew = glm::length(qA - rest);
                            const double eOld = glm::length(qOld - rest);
                            const double eDrift = glm::length(qA - qB);
                            ++surf;
                            newSum += eNew;
                            newMax = std::max(newMax, eNew);
                            oldSum += eOld;
                            oldMax = std::max(oldMax, eOld);
                            driftSum += eDrift;
                            driftMax = std::max(driftMax, eDrift);
                            if (newA != owner) ++newFlip;
                            if (oldA != owner) ++oldFlip;
                            if (newA != newB) ++driftFlip;
                            const auto role = b.rig.bones[size_t(owner)].role;
                            const int roleIdx = int(role);
                            if (roleIdx >= 0 && roleIdx < 5) {
                                ++roleSurf[roleIdx];
                                if (newA != newB) {
                                    ++roleFlip[roleIdx];
                                    roleDrift[roleIdx] += eDrift;
                                    const int ra = int(b.rig.bones[size_t(newA)].role);
                                    const int rb = int(b.rig.bones[size_t(newB)].role);
                                    if (ra >= 0 && ra < 5 && rb >= 0 && rb < 5)
                                        ++pairFlip[ra][rb];
                                }
                            }
                            if (eDrift > double(driftMax) - 1e-9)
                                maxDriftRest = rest - frame;
                            const bool neck =
                                role == vf::voxel::BoneRole::Neck ||
                                role == vf::voxel::BoneRole::Head;
                            if (neck) {
                                ++neckSurf;
                                if (newA != owner) ++neckNewFlip;
                                if (newA != newB) ++neckDriftFlip;
                            }
                        }
                const double inv = 1.0 / double(std::max<size_t>(surf, 1));
                {
                    static const char* rn[5] = { "spine", "leg", "head",
                                                "tail", "neck" };
                    std::string pairs;
                    for (int ra = 0; ra < 5; ++ra)
                        for (int rb = 0; rb < 5; ++rb)
                            if (pairFlip[ra][rb]) {
                                pairs += rn[ra];
                                pairs += "->";
                                pairs += rn[rb];
                                pairs += ":";
                                pairs += std::to_string(pairFlip[ra][rb]);
                                pairs += " ";
                            }
                    spdlog::info("furstat walk pairs: {}", pairs);
                }
                spdlog::info(
                    "furstat walk by owner: spine {}/{} ({:.1f}%) {:.1f} mm | "
                    "leg {}/{} ({:.1f}%) {:.1f} mm | head {}/{} tail {}/{} "
                    "at rest ({:+.3f},{:+.3f},{:+.3f})",
                    roleFlip[0], roleSurf[0],
                    100.0 * double(roleFlip[0]) /
                        double(std::max<size_t>(roleSurf[0], 1)),
                    roleDrift[0] * 1000.0 /
                        double(std::max<size_t>(roleFlip[0], 1)),
                    roleFlip[1], roleSurf[1],
                    100.0 * double(roleFlip[1]) /
                        double(std::max<size_t>(roleSurf[1], 1)),
                    roleDrift[1] * 1000.0 /
                        double(std::max<size_t>(roleFlip[1], 1)),
                    roleFlip[2], roleSurf[2], roleFlip[3], roleSurf[3],
                    double(maxDriftRest.x), double(maxDriftRest.y),
                    double(maxDriftRest.z));
                spdlog::info(
                    "furstat origin=({:+.3f},{:+.3f},{:+.3f}) surface {} | "
                    "shader flips {} ({:.1f}%) drift {:.1f}/{:.1f} mm | "
                    "old-rule flips {} ({:.1f}%) drift {:.1f}/{:.1f} mm | "
                    "walk A->B flips {} ({:.1f}%) drift {:.1f}/{:.1f} mm | "
                    "neck/head surface {} shader flips {} A->B flips {}",
                    double(frame.x), double(frame.y), double(frame.z), surf,
                    newFlip, 100.0 * double(newFlip) * inv,
                    newSum * inv * 1000.0, newMax * 1000.0,
                    oldFlip, 100.0 * double(oldFlip) * inv,
                    oldSum * inv * 1000.0, oldMax * 1000.0,
                    driftFlip, 100.0 * double(driftFlip) * inv,
                    driftSum * inv * 1000.0, driftMax * 1000.0,
                    neckSurf, neckNewFlip, neckDriftFlip);
            }
        }
        if (costTrace) {
            cUpload += nowMs() - tUp0;
            if (++cFrames % 600 == 0)
                spdlog::info(
                    "behaviour cost over {} frames: probe {:.4f} ms/f "
                    "({} calls), escape-scan {:.4f} ms/f ({} runs of {} "
                    "blocked frames), animate+clamp {:.4f} ms/f, "
                    "upload {:.4f} ms/f, TOTAL {:.4f} ms/f "
                    "[rescan reasons: never {} move {} swing {} arrive {} "
                    "age {}]",
                    cFrames, cProbe / double(cFrames), cProbeCalls,
                    cScan / double(cFrames), cScanRuns, cBlocked,
                    cAnim / double(cFrames), cUpload / double(cFrames),
                    (cProbe + cScan + cAnim + cUpload) / double(cFrames),
                    cRNever, cRMove, cRSwing, cRArrive, cRAge);
        }
        if (traceRig && m_frameIdx == 0) {
            spdlog::info("rig{} fwd=({:+.2f},{:+.2f},{:+.2f}) up=({:+.2f},{:+.2f},{:+.2f}) "
                         "center=({:+.2f},{:+.2f},{:+.2f})",
                         i, double(b.rig.forward.x), double(b.rig.forward.y),
                         double(b.rig.forward.z), double(b.rig.up.x),
                         double(b.rig.up.y), double(b.rig.up.z),
                         double(b.rig.center.x), double(b.rig.center.y),
                         double(b.rig.center.z));
            for (size_t k = 0; k < b.rig.bones.size(); ++k) {
                const auto& mb = b.rig.bones[k];
                const glm::vec3 tip = b.boneRot[k] * mb.b + b.boneXform[k];
                spdlog::info("  bone {} role {} parent {} a=({:+.3f},{:+.3f},{:+.3f}) "
                             "b=({:+.3f},{:+.3f},{:+.3f}) posedTip=({:+.3f},{:+.3f},{:+.3f})",
                             k, int(mb.role), mb.parent,
                             double(mb.a.x), double(mb.a.y), double(mb.a.z),
                             double(mb.b.x), double(mb.b.y), double(mb.b.z),
                             double(tip.x), double(tip.y), double(tip.z));
            }
        }
    }
}

// The studio's accessors. Every studio site goes through these, so the
// target can never drift back to "index 0" - which is the vase in the
// shipped manifest, not the animal the user named.
float App::studioStep(float dt)
{
    float stepped = dt * m_studio.rate;
    if (m_studio.frozen) {
        stepped = m_studio.stepFrames > 0 ? 1.f / 60.f : 0.f;
        m_studio.stepFrames = std::max(0, m_studio.stepFrames - 1);
    }
    vf::voxel::MicroBehaviour* b = studioBehaviour();
    if (b && !(b->clip && b->clipActive)) {
        using Command = vf::voxel::MicroBehaviour::Command;
        switch (m_studio.drive) {
        case StudioState::Drive::Auto: b->command = Command::Auto; break;
        case StudioState::Drive::Stand: b->command = Command::Stop; break;
        case StudioState::Drive::Walk: b->command = Command::Walk; break;
        case StudioState::Drive::Graze: b->command = Command::Graze; break;
        case StudioState::Drive::Run:
            // running is what a fright does: keep it frightened
            b->command = Command::Auto;
            b->fleeLeft = 3.f;
            break;
        }
    }
    // VF_TEST_STUDIO_FOLLOW: a recording's camera stays beside the animal as it
    // walks (its direction is fixed at the start, so the floor never turns)
    static const bool follow = getenv("VF_TEST_STUDIO_FOLLOW") != nullptr;
    if (follow && b) {
        const vf::voxel::MicroOccluder* oc = studioOccluder();
        static glm::vec3 offset(0.f);
        static float yaw = 0.f, pitch = 0.f;
        static bool framed = false;
        if (oc) {
            const glm::vec3 centre = 0.5f * (oc->aabbMin + oc->aabbMax) + b->offset;
            if (!framed) {
                studioLookFrom(glm::vec3(1.f, 0.16f, 0.12f));
                offset = 0.6f * (m_camera.pos - centre); // close: the hooves are the point
                yaw = m_camera.yaw;
                pitch = m_camera.pitch;
                framed = true;
            }
            // (a shot list aims the camera anew for every picture)
            m_camera.pos = centre + offset;
            m_camera.yaw = yaw;
            m_camera.pitch = pitch;
        }
    }
    return stepped;
}

void App::studioRecordFootfalls(float dt)
{
    const vf::voxel::MicroBehaviour* b = studioBehaviour();
    if (!b || dt <= 0.f || b->feet.size() != b->rig.bones.size())
        return;
    const glm::vec3 left = glm::cross(b->rig.up, b->rig.forward);
    uint8_t down = 0;
    bool legs = false;
    for (size_t i = 0; i < b->rig.bones.size(); ++i) {
        if (b->rig.bones[i].role != vf::voxel::BoneRole::Leg)
            continue;
        const glm::vec3 d = b->rig.bones[i].a - b->rig.center;
        const int row = (glm::dot(d, left) > 0.f ? 0 : 2) + (glm::dot(d, b->rig.forward) > 0.f ? 1 : 0);
        if (b->feet[i].stance)
            down |= uint8_t(1u << row);
        legs = true;
    }
    if (!legs)
        return;
    m_studio.footClock += dt;
    // (read by tools/walk_gif.py)
    static const bool logFeet = getenv("VF_TEST_STUDIO_FOLLOW") != nullptr;
    if (logFeet)
        spdlog::info("studio: footfall {:.4f} {}", m_studio.footClock, int(down));
    m_studio.footfalls.push_back({ m_studio.footClock, down });
    while (!m_studio.footfalls.empty() && m_studio.footfalls.front().t < m_studio.footClock - 8.f)
        m_studio.footfalls.pop_front();
}

float App::studioFloorY()
{
    const vf::voxel::MicroOccluder* oc = studioOccluder();
    const vf::voxel::MicroBehaviour* b = studioBehaviour();
    if (!oc)
        return 0.f;
    float y = std::numeric_limits<float>::max();
    if (b)
        for (const vf::voxel::MicroBone& bone : b->rig.bones)
            if (bone.role == vf::voxel::BoneRole::LowerLeg)
                y = std::min(y, bone.b.y);
    if (y == std::numeric_limits<float>::max())
        y = oc->aabbMin.y;
    // (offset.y is the ground clamp; the walk's own bob must not move the floor)
    return y + (b ? b->offset.y : 0.f) - 0.004f;
}

void App::studioLookFrom(glm::vec3 dir)
{
    const vf::voxel::MicroOccluder* oc = studioOccluder();
    const vf::voxel::MicroBehaviour* b = studioBehaviour();
    if (!oc || !b)
        return;
    const glm::vec3 centre = 0.5f * (oc->aabbMin + oc->aabbMax) + b->renderOffset();
    const glm::vec3 ext = oc->aabbMax - oc->aabbMin;
    const float away = std::max(0.9f, 1.25f * glm::length(ext));
    // the animal's own frame, turned with it
    const glm::vec3 world = glm::normalize(b->renderRot() * dir);
    m_camera.pos = centre + world * away;
    const glm::vec3 d = glm::normalize(centre - m_camera.pos);
    m_camera.yaw = std::atan2(d.z, d.x);
    m_camera.pitch = std::asin(d.y);
    m_studio.camOffsetSet = false;
}

void App::studioSetTarget(const std::string& layerFile)
{
    m_studio.layerFile = layerFile;
    m_studio.clipFile.clear();
    m_studio.selectedBone = 0;
    m_studio.selectedClip = 0;
    m_studio.footfalls.clear();
    m_studio.time = 0.f;
    loadMicroObjects();
    studioLookFrom(glm::vec3(1.f, 0.25f, 0.35f));
}

vf::voxel::MicroBehaviour* App::studioBehaviour()
{
    const int t = m_studio.targetIndex;
    if (t < 0 || size_t(t) >= m_microBehaviours.size())
        return nullptr;
    return &m_microBehaviours[size_t(t)];
}

std::vector<std::unique_ptr<vf::voxel::MicroClip>>* App::studioClips()
{
    const int t = m_studio.targetIndex;
    if (t < 0 || size_t(t) >= m_microClips.size())
        return nullptr;
    return &m_microClips[size_t(t)];
}

vf::voxel::MicroOccluder* App::studioOccluder()
{
    const int t = m_studio.targetIndex;
    if (t < 0 || size_t(t) >= m_microOccluders.size())
        return nullptr;
    return &m_microOccluders[size_t(t)];
}

} // namespace app
} // namespace vf