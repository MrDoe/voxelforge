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

float App::studioStep(float dt)
{
    if (m_studio.lampsChanged) {
        m_studio.lampsChanged = false;
        if (studioLampsOn())
            uploadStudioLamps();
        else
            uploadLightSources(); // back to the scene's own
    }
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
