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

MicroObjectPick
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

} // namespace app
} // namespace vf
