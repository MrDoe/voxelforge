// Object placement. The rotate/move PREVIEW is recorded in
// frame/run_input.cpp; these are the only writers of world.json's
// pos/rot/rotX/rotZ, reached from the sidebar's Apply buttons.
#include "app/app.hpp"

#include "voxel/micro_clip.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <spdlog/spdlog.h>

namespace vf {
namespace app {

std::string App::rotateTargetLayer(const vf::voxel::PickHit& hit) const
{
    if (!hit.hit || !hit.object)
        return {};
    // A MICRO object has no world owner id (it is a separate SVO world), so it
    // is named by its manifest file instead.
    if (!hit.microFile.empty())
        return hit.microFile;
    if (!m_layers.loaded() || hit.layer == 0)
        return {};
    return m_layers.layerFile(hit.layer);
}

void App::commitRotation()
{
    if (m_rotateLayer.empty())
        return;
    m_rotationStaged = false;
    if (std::abs(m_rotateDy) < 1e-4f && std::abs(m_rotateDx) < 1e-4f &&
        std::abs(m_rotateDz) < 1e-4f) {
        m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
        clearMicroRotatePreview();
        m_rotating = false;
        m_rotateHandle = TrackballHandle::None;
        m_rotateLastMouse = {};
        m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
        return;
    }
    const auto it = std::find_if(
        m_worldLayers.begin(), m_worldLayers.end(),
        [&](const vf::voxel::worldfile::WorldLayer& l) { return l.file == m_rotateLayer; });
    if (it == m_worldLayers.end()) {
        spdlog::warn("rotate: layer '{}' no longer in the manifest", m_rotateLayer);
        m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
        m_rotateLayer.clear();
        m_rotating = false;
        m_rotateHandle = TrackballHandle::None;
        m_rotateLastMouse = {};
        m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
        return;
    }
    // add to whatever placement the layer already had (drag is a delta)
    it->rotDeg += m_rotateDy;
    it->rotX   += m_rotateDx;
    it->rotZ   += m_rotateDz;
    it->listed = true;
    persistWorldLayers();
    spdlog::info("rotate: {} -> yaw {:+.1f} pitch {:+.1f} roll {:+.1f}",
                 m_rotateLayer, it->rotDeg, it->rotX, it->rotZ);
    if (isMicroLayer(m_rotateLayer)) {
        // A MICRO object is its own world: re-bake the micro objects
        // (milliseconds) instead of the whole world (seconds). The rotation
        // is applied to the RECORDS at load time, so the re-bake turns it -
        // the same destination-driven map the panel's inspector uses, so the
        // shape keeps its solidity.
        // DEFERRED to pollWorldAndTextures (between frames): this runs from
        // the sidebar's Apply button, mid-recording, and reload destroys the
        // buffers the in-flight frame references (2026-12-11 submit failure
        // on a GLB rotation apply). The manifest is already persisted above;
        // the reload turns the object when it lands, preview held until then.
        m_pendingMicroReload = true;
        m_rotationPreviewPending = true;
        m_rotating = false;
        m_rotateHandle = TrackballHandle::None;
        m_rotateLastMouse = {};
        m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
        return;
    }
    // Keep the final GPU preview active until the rebuilt world is swapped in;
    // disabling it here would flash the old pose during the async rebuild.
    m_pendingWorldReload = false;
    m_layers.requestReload(m_camera.pos, false);
    // Push the final overlay BEFORE zeroing the staged angles (the reload
    // window shows the kept preview, so the lights stay shifted with it;
    // the hold blocks an early restore, the reload upload clears it).
    refreshPreviewLights();
    m_previewLightsHold = true;
    m_rotationPreviewPending = true;
    m_rotating = false;
    m_rotateHandle = TrackballHandle::None;
    m_rotateLastMouse = {};
    m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
}

void App::cancelRotation()
{
    m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
    clearMicroRotatePreview();
    m_rotating = false;
    m_rotationStaged = false;
    m_rotateHandle = TrackballHandle::None;
    m_rotateLastMouse = {};
    m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
    refreshPreviewLights(); // restores the base set to splat when one was shifted
}

void App::commitMove()
{
    if (m_moveLayer.empty())
        return;
    if (glm::length(m_moveDelta) < 1e-4f) {
        m_moveStaged = false;
        return;
    }
    const auto it = std::find_if(
        m_worldLayers.begin(), m_worldLayers.end(),
        [&](const vf::voxel::worldfile::WorldLayer& l) {
            return l.file == m_moveLayer;
        });
    if (it == m_worldLayers.end()) {
        spdlog::warn("move: layer '{}' no longer in the manifest", m_moveLayer);
        cancelMove();
        m_moveLayer.clear();
        return;
    }
    it->pos[0] += m_moveDelta.x;
    it->pos[1] += m_moveDelta.y;
    it->pos[2] += m_moveDelta.z;
    it->listed = true;
    persistWorldLayers();
    spdlog::info("move: {} -> pos ({:+.2f}, {:+.2f}, {:+.2f})",
                 m_moveLayer, it->pos[0], it->pos[1], it->pos[2]);
    if (isMicroLayer(m_moveLayer)) {
        // A MICRO object is its own world: re-bake ONLY it (milliseconds)
        // instead of the whole world (seconds), and clear the preview - the
        // object is now where the manifest says it is.
        // DEFERRED like commitRotation: the reload lands in
        // pollWorldAndTextures between frames, never mid-recording. The drag
        // preview is already live in the passes, so nothing jumps meanwhile;
        // the reload puts the object at the persisted pos when it lands (and
        // resets the preview with the rebuilt world table).
        m_pendingMicroReload = true;
        m_rotationPreviewPending = true;
        m_moveStaged = false;
        m_moving = false;
        m_moveDelta = glm::vec3(0.f);
        m_moveLastMouse = {};
        return;
    }
    m_pendingWorldReload = false;
    m_layers.requestReload(m_camera.pos, false);
    // Same reload-window cover as commitRotation: final overlay first (the
    // staged delta is still live here), then the hold until the upload lands.
    refreshPreviewLights();
    m_previewLightsHold = true;
    m_rotationPreviewPending = true; // keep the final translation visible
    m_moveStaged = false;
    m_moving = false;
    m_moveDelta = glm::vec3(0.f);
    m_moveLastMouse = {};
}

void App::cancelMove()
{
    m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
    m_moving = false;
    m_moveStaged = false;
    m_moveDelta = glm::vec3(0.f);
    m_moveLastMouse = {};
    // A micro object's preview lives in the micro pass's own table, and it
    // must be cleared AFTER the delta is zeroed - the preview IS the delta.
    if (!m_moveLayer.empty() && isMicroLayer(m_moveLayer))
        updateMicroMovePreview();
    refreshPreviewLights(); // restores the base set to splat when one was shifted
}

// Bake-seeded splice base shared by the trigger and the preview overlay:
// exactly the store-enumerated set the bake upload derives. Idempotent (a
// populated base is kept verbatim, so repeated strokes/previews never reseed
// mid-session).
void App::ensureDerivedBase()
{
    if (!m_derivedClusters.empty() || !m_layers.loaded())
        return;
    const std::vector<glm::vec3> emission =
        buildEmissionTable(m_texBindings, m_texAtlas);
    std::vector<vf::voxel::VoxelField::EmissiveCluster> baked;
    m_layers.store().collectEmissive(emission, baked,
                                     std::numeric_limits<int>::max());
    const int budget = std::clamp(m_lightBudget, 1, vf::voxel::kMaxLights);
    for (const auto& c : baked) {
        if (int(m_derivedClusters.size()) >= budget)
            break;
        m_derivedClusters.push_back(c);
    }
}

void App::refreshPreviewLights()
{
    // Active preview layer + rigid delta, mirroring the geometry preview in
    // run_input.cpp (rotate = relativePlacementRotation about the pivot,
    // move = pure translation). The commit hold keeps the shifted set while
    // the reload lands (the final GPU preview stays visible through the
    // swap, so the lights must stay shifted with it).
    std::string layer;
    glm::vec3 pivot(0.f), dT(0.f);
    glm::mat3 dR(1.f);
    bool haveDelta = false;
    const float rotMag = std::abs(m_rotateDy) + std::abs(m_rotateDx) +
                         std::abs(m_rotateDz);
    if (!m_rotateLayer.empty() && (m_rotating || m_rotationStaged) &&
        rotMag >= 1e-4f && layerPivotWorld(m_rotateLayer, pivot)) {
        const auto it = std::find_if(
            m_worldLayers.begin(), m_worldLayers.end(),
            [&](const vf::voxel::worldfile::WorldLayer& w) {
                return w.file == m_rotateLayer;
            });
        if (it != m_worldLayers.end()) {
            dR = vf::voxel::worldfile::relativePlacementRotation(
                it->rotDeg, it->rotX, it->rotZ,
                it->rotDeg + m_rotateDy, it->rotX + m_rotateDx,
                it->rotZ + m_rotateDz);
            layer = m_rotateLayer;
            haveDelta = true;
        }
    } else if (!m_moveLayer.empty() && (m_moving || m_moveStaged) &&
               glm::length(m_moveDelta) >= 1e-4f &&
               layerPivotWorld(m_moveLayer, pivot)) {
        dT = m_moveDelta;
        layer = m_moveLayer;
        haveDelta = true;
    }
    if (!haveDelta && m_previewLightsHold)
        return; // commit window: reload upload clears the hold on landing
    if (!haveDelta) {
        if (!m_previewLightsShifted)
            return;
        // Preview ended: splat rejoins the base set the SVO pass never left.
        ensureDerivedBase();
        vf::voxel::LightUBO ubo{};
        fillSceneLights(m_derivedClusters, ubo, false);
        m_splatPass.setLights(ubo);
        m_microSvoPass.setLights(ubo);
        m_furPass.setLights(ubo);
        m_previewLightsShifted = false;
        return;
    }

    ensureDerivedBase();
    // Derived clusters inside the layer's PRE-preview record box ride the
    // same delta (rigid shift: count/order preserved, so no slot flicker).
    // The box is grown 0.6 m: lifted centroids hover just outside the raw
    // records. Commit-reload re-enumerates exactly, so a shifted centroid
    // that lands inside geometry is preview-only transient.
    auto shifted = m_derivedClusters;
    const vf::voxel::WorldAABB box = layerBounds(layer);
    int shiftedDerived = 0;
    if (box.valid()) {
        for (auto& c : shifted) {
            if (c.pos.x >= box.lo.x - 0.6f && c.pos.x <= box.hi.x + 0.6f &&
                c.pos.y >= box.lo.y - 0.6f && c.pos.y <= box.hi.y + 0.6f &&
                c.pos.z >= box.lo.z - 0.6f && c.pos.z <= box.hi.z + 0.6f) {
                c.pos = pivot + dR * (c.pos - pivot) + dT;
                ++shiftedDerived;
            }
        }
    }
    vf::voxel::LightUBO ubo{};
    fillSceneLights(shifted, ubo, false);
    // The world SVO backend ignores the world geometry preview, so it keeps
    // the base set. Splat, micro and fur all can show the preview and receive
    // the shifted set. Shadows follow for free: the direct term marches
    // visibility per frame from this UBO. The indirect volume is not rebaked
    // per drag (bake cost); commit/upload refreshes it.
    m_splatPass.setLights(ubo);
    m_microSvoPass.setLights(ubo);
    m_furPass.setLights(ubo);
    m_previewLightsShifted = true;
    if (getenv("VF_TRACE"))
        spdlog::info("preview lights: layer {} shifted {} derived clusters",
                     layer, shiftedDerived);
}

bool App::savePoseAsAnimation(const std::string& layerFile, const std::string& clipName)
{
    // The world editor's pose lives in the manifest "pose" array (static
    // quads). This persists it as a one-key animation clip and hands
    // playback to the first-clip default, so the saved pose holds in normal
    // runs exactly where the pose array held it (same entry point as the
    // World panel's button and the VF_TEST_SAVE_ANIM hook).
    auto it = std::find_if(
        m_worldLayers.begin(), m_worldLayers.end(),
        [&](const vf::voxel::worldfile::WorldLayer& l) { return l.file == layerFile; });
    if (it == m_worldLayers.end()) {
        spdlog::warn("save-pose: layer '{}' not in the manifest", layerFile);
        return false;
    }
    if (!isMicroLayer(layerFile)) {
        spdlog::warn("save-pose: layer '{}' is not a micro layer", layerFile);
        return false;
    }
    if (it->pose.empty()) {
        spdlog::warn("save-pose: layer '{}' has no pose to save", layerFile);
        return false;
    }
    for (char c : clipName) {
        if (!(std::isalnum((unsigned char)c) || c == '_')) {
            spdlog::warn("save-pose: clip name '{}' must be [a-z0-9_]", clipName);
            return false;
        }
    }
    const int mi = microWorldIndex(layerFile);
    if (mi < 0 || size_t(mi) >= m_microBehaviours.size() ||
        m_microBehaviours[size_t(mi)].rig.bones.empty()) {
        spdlog::warn("save-pose: layer '{}' has no rig to pose", layerFile);
        return false;
    }
    const vf::voxel::MicroRig& rig = m_microBehaviours[size_t(mi)].rig;
    vf::voxel::MicroClip clip = vf::voxel::microClipFromPose(
        rig, it->pose, clipName, layerFile, "saved from the world editor pose");
    const std::vector<std::string> issues = clip.validate(rig);
    if (!issues.empty()) {
        for (const auto& iss : issues)
            spdlog::warn("save-pose: '{}': {}", layerFile, iss);
        return false;
    }
    const size_t slash = layerFile.find_last_of('/');
    const std::string dir = slash == std::string::npos ? std::string("micro")
                                                       : layerFile.substr(0, slash);
    const std::string base = layerFile.substr(
        slash == std::string::npos ? 0 : slash + 1);
    const std::string stem = base.substr(0, base.find_last_of('.'));
    const std::string rel = dir + "/" + stem + "_" + clipName + ".anim";
    if (!vf::voxel::writeMicroClip(vf::voxel::scenery::root() + "/" + rel, clip)) {
        spdlog::warn("save-pose: cannot write '{}'", rel);
        return false;
    }
    if (std::find(it->clips.begin(), it->clips.end(), rel) == it->clips.end())
        it->clips.push_back(rel);
    it->pose.clear(); // single source of truth: the clip wins over the array
    it->listed = true;
    persistWorldLayers();
    loadMicroObjects(); // the first-clip default starts the saved pose
    spdlog::info("save-pose: layer '{}' pose -> '{}' ({} tracks)", layerFile, rel,
                 clip.tracks.size());
    return true;
}

} // namespace app
} // namespace vf
