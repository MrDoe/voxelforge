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
    const bool built = it->second.material == "__hair__"
        ? vf::voxel::buildHairCards(*it->second.actor, offset, frame, glm::vec3(m_sunDir), fo, &ferr)
        : vf::voxel::buildMeshFurCards(*it->second.actor, offset, frame, it->second.material,
                                       furParams(), fo, &ferr);
    if (!built) {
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


} // namespace app
} // namespace vf
