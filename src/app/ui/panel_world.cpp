// The sidebar's world section: the layer list, its enable switches, and the per-layer placement fields.
#include "app/app.hpp"

#include "app/ui/gizmo_math.hpp"
#include "app/ui/ui_primitives.hpp"
#include "voxel/micro_clip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui.h>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

void App::drawPanelWorld()
{
    sectionHeader("Picking resolves cell provenance, not AABBs");

    // The scenery selector (docs/sceneries.md): a folder under scenery/ with
    // a world.json is switchable live; the last choice persists in
    // scenery/last.json and is what the NEXT start opens. Studio mode never
    // owns the world manifest, so it cannot switch.
    if (groupHeader("world.scenery", "SCENERY")) {
        const std::string current = vf::voxel::scenery::current();
        const std::vector<std::string> sceneries = vf::voxel::scenery::list();
        int curIdx = -1;
        for (size_t i = 0; i < sceneries.size(); ++i)
            if (sceneries[i] == current)
                curIdx = int(i);
        static int s_pick = -1;
        if (s_pick < 0 && curIdx >= 0)
            s_pick = curIdx; // (re)sync after a switch or a first open
        if (!sceneries.empty()) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##sceneryPick",
                                  curIdx >= 0 ? sceneries[size_t(curIdx)].c_str()
                                              : current.c_str())) {
                for (size_t i = 0; i < sceneries.size(); ++i) {
                    const bool isCur = int(i) == curIdx;
                    if (ImGui::Selectable(sceneries[i].c_str(), isCur))
                        s_pick = int(i);
                    if (isCur)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            const bool changed = s_pick >= 0 && s_pick != curIdx;
            const bool switching = !m_pendingScenerySwitch.empty();
            ImGui::BeginDisabled(!changed || switching || m_studio.active ||
                                 m_hasStamp);
            if (ImGui::Button("Switch##scenerySwitch", ImVec2(-1.0f, kUiRowH)))
                m_pendingScenerySwitch = sceneries[size_t(s_pick)];
            ImGui::EndDisabled();
            if (switching)
                hintLine("Switch armed: the reload starts at the next frame "
                         "boundary and blocks input until the new world is up.");
            else if (m_studio.active)
                hintLine("The studio cannot switch sceneries.");
            else if (changed)
                hintLine("Switch reloads the whole world (measured ~10 s, up "
                         "to ~40 s on big scenes) and saves your live edits "
                         "to the scenery you leave; the window will not "
                         "paint during it - that is normal, do not kill it.");
            else
                hintLine("One reload per switch; live edits stay per-scenery.");
        } else {
            hintLine("No scenery folders found under scenery/ (each needs a "
                     "world.json).");
        }
        groupEnd();
    }

    if (groupHeader("world.layers", "LAYERS")) {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##layerFilter", "Filter .vxw files", m_layerFilter,
                                 sizeof(m_layerFilter));
        const std::string filter = foldCase(m_layerFilter);
        size_t enabledCount = 0;
        for (const auto& l : m_worldLayers)
            enabledCount += l.enabled ? 1 : 0;
        // The counts are DATA, so they get a stat row: the number above, the
        // label below, in three even columns. As one run-on line they were
        // clipped by the pane's right edge ("...records liv").
        if (ImGui::BeginTable("LayerStats", 3, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();
            for (int c = 0; c < 3; ++c) {
                ImGui::TableSetColumnIndex(c);
                ImGui::PushStyleColor(ImGuiCol_Text, kTextPrimary);
                if (c == 0)
                    ImGui::Text("%zu", m_worldLayers.size());
                else if (c == 1)
                    ImGui::Text("%zu", enabledCount);
                else
                    ImGui::Text("%.1fM", double(m_layers.stats().records) / 1e6);
                ImGui::PopStyleColor();
            }
            ImGui::TableNextRow();
            for (int c = 0; c < 3; ++c) {
                ImGui::TableSetColumnIndex(c);
                ImGui::TextDisabled("%s", c == 0 ? "files" : c == 1 ? "enabled"
                                                            : "records");
            }
            ImGui::EndTable();
        }

        // Bounded list height: the inspector below must stay reachable without a
        // long scroll even in a short window.
        const float listH = std::max(110.0f, ImGui::GetContentRegionAvail().y * 0.30f);
        if (ImGui::BeginTable("LayerInventory", 2,
                              ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_SizingFixedFit |
                              ImGuiTableFlags_ScrollY,
                              ImVec2(0.0f, listH))) {
            ImGui::TableSetupColumn("Layer", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 46.0f);
            ImGui::TableHeadersRow();
            for (auto& l : m_worldLayers) {
                if (!filter.empty() && foldCase(l.file).find(filter) == std::string::npos)
                    continue;
                ImGui::PushID(l.file.c_str());
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                // One row = the enable checkbox plus the selection highlight, so
                // the inventory stays two columns wide in a 300 px pane.
                bool enabled = l.enabled;
                if (l.role == "landscape")
                    ImGui::BeginDisabled(true);
                if (ImGui::Checkbox("##enabled", &enabled)) {
                    l.enabled = enabled;
                    l.listed = true;
                    persistWorldLayers();
                    m_pendingWorldReload = true;
                }
                if (l.role == "landscape")
                    ImGui::EndDisabled();
                ImGui::SameLine();
                const bool selected = m_selectedLayer == l.file;
                if (selected)
                    ImGui::PushStyleColor(ImGuiCol_Button, kAccentSoft);
                // The label doubles as the row select target: a leading bullet
                // marks the enabled layers without spending a column on it.
                const std::string label = l.enabled ? "* " + l.file : "  " + l.file;
                if (ImGui::Selectable(label.c_str(), selected,
                                      ImGuiSelectableFlags_SpanAllColumns)) {
                    m_selectedLayer = l.file;
                }
                if (selected)
                    ImGui::PopStyleColor();
                ImGui::TableSetColumnIndex(1);
                if (l.enabled)
                    ImGui::TextColored(kAccent, "LIVE");
                else
                    ImGui::TextDisabled("OFF");
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        hintLine("* = merged into the world");
        groupEnd();
    }

    auto selected = std::find_if(
        m_worldLayers.begin(), m_worldLayers.end(),
        [&](const vf::voxel::worldfile::WorldLayer& l) {
            return l.file == m_selectedLayer;
        });
    if (selected == m_worldLayers.end()) {
        if (!m_selectedLayer.empty())
            m_selectedLayer.clear();
        if (groupHeader("world.inspector", "INSPECTOR")) {
            // The empty state says what to do and what the section is FOR -
            // a blank half-panel reads as a broken panel.
            ImGui::TextColored(kTextSecondary, "No layer selected");
            hintLine("Pick a row above to inspect it, place it, import a copy "
                     "at the cursor, or activate its trackball.");
            groupEnd();
        }
    } else {
        if (groupHeader("world.inspector", "INSPECTOR")) {
            ImGui::TextColored(kAccent, "%s", selected->file.c_str());
            const uint8_t ownerId = m_layers.layerId(selected->file);
            ImGui::TextDisabled("role: %s  |  owner id: %u", selected->role.c_str(),
                                unsigned(ownerId));
            glm::vec3 pivot;
            if (m_layers.layerPivot(selected->file, pivot))
                ImGui::TextDisabled("pivot: %.2f, %.2f, %.2f", pivot.x, pivot.y, pivot.z);

            const bool canImport = m_hasSelection && selected->role != "landscape";
            ImGui::BeginDisabled(!canImport);
            if (ImGui::Button("Import copy at anchor##import", ImVec2(-1.0f, kUiRowH))) {
                const std::string path = vf::voxel::scenery::root() + "/" +
                                         selected->file;
                if (m_editable.importLayer(path, m_selectedHit.voxel) > 0)
                    requestWorldReload();
            }
            ImGui::EndDisabled();
            if (!m_hasSelection)
                ImGui::TextDisabled("Import needs a Ctrl+LMB anchor.");

            const bool rotatable = ownerId != 0 && selected->enabled &&
                                   selected->file != vf::voxel::EditableWorld::kFileName;
            const bool canActivate = !m_rotationStaged ||
                                      m_rotateLayer == selected->file;
            ImGui::BeginDisabled(!rotatable || !canActivate || m_rotationPreviewPending);
            if (ImGui::Button("Activate trackball##rotate", ImVec2(-1.0f, kUiRowH))) {
                m_editActive = true;
                m_editBrush = EditBrush::Rotate;
                m_panel = Panel::Edit;
                m_rotateLayer = selected->file;
                m_rotating = false;
                m_rotateHandle = TrackballHandle::None;
                if (!m_rotationStaged)
                    m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
                setRenderMode(RenderMode::Splats); // live preview backend
            }
            ImGui::EndDisabled();
            if (selected->file == vf::voxel::EditableWorld::kFileName)
                hintLine("AI edits are world-space, not one rotatable object.");

            // Placement: 3 columns, one row per axis group. The old 2-column
            // label/field table needed ~250 px of content width; three compact
            // drag fields per row fit the pane and are read at a glance.
            glm::vec3 posDraft(selected->pos[0], selected->pos[1], selected->pos[2]);
            float angleDraft[3] = { selected->rotDeg, selected->rotX, selected->rotZ };
            bool transformChanged = false;
            static const char* kPosIds[3] = { "##posX", "##posY", "##posZ" };
            static const char* kAngIds[3] = { "##yaw", "##pitch", "##roll" };
            ImGui::TextDisabled("Position (m)");
            if (ImGui::BeginTable("TransformPos", 3, ImGuiTableFlags_SizingStretchSame)) {
                for (int c = 0; c < 3; ++c) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(c);
                    ImGui::TextDisabled("%c", "XYZ"[c]);
                    ImGui::SetNextItemWidth(-1.0f);
                    transformChanged |= ImGui::DragFloat(kPosIds[c], &posDraft[c], 0.1f,
                                                        -100.0f, 100.0f, "%.1f");
                }
                ImGui::EndTable();
            }
            ImGui::TextDisabled("Rotation (deg)");
            if (ImGui::BeginTable("TransformRot", 3, ImGuiTableFlags_SizingStretchSame)) {
                for (int c = 0; c < 3; ++c) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(c);
                    ImGui::TextDisabled("%s", c == 0 ? "Yaw" : c == 1 ? "Pitch" : "Roll");
                    ImGui::SetNextItemWidth(-1.0f);
                    transformChanged |= ImGui::DragFloat(kAngIds[c], &angleDraft[c], 1.0f,
                                                        -360.0f, 360.0f, "%.0f");
                }
                ImGui::EndTable();
            }
            if (transformChanged)
                ImGui::TextColored(kWarn, "Unsaved transform");
            // A MICRO layer is its own world: moving one re-bakes only that
            // object (milliseconds), so it must NOT trigger the world reload
            // (seconds - the whole world's bake for one small object). The world
            // path stays as it was.
            const bool selectedIsMicro = selected->role == "micro";
            if (ImGui::Button("Apply transform##apply", ImVec2(-1.0f, kUiRowH))) {
                selected->pos[0] = posDraft.x;
                selected->pos[1] = posDraft.y;
                selected->pos[2] = posDraft.z;
                selected->rotDeg = angleDraft[0];
                selected->rotX = angleDraft[1];
                selected->rotZ = angleDraft[2];
                selected->listed = true;
                persistWorldLayers();
                if (selectedIsMicro)
                    loadMicroObjects();
                else
                    m_pendingWorldReload = true;
            }
            ImGui::BeginDisabled(!transformChanged);
            if (ImGui::Button("Reset transform##resetTransform", ImVec2(-1.0f, kUiRowH))) {
                selected->pos[0] = selected->pos[1] = selected->pos[2] = 0.0f;
                selected->rotDeg = selected->rotX = selected->rotZ = 0.0f;
                selected->listed = true;
                persistWorldLayers();
                if (selectedIsMicro)
                    loadMicroObjects();
                else
                    m_pendingWorldReload = true;
            }
            ImGui::EndDisabled();
            hintLine("Written to world.json on Apply.");
            groupEnd();
        }
        // A micro layer's RIG, posed by hand: per-bone euler angles with a
        // live preview (the behaviour holds them, no rebuild), persisted to
        // the manifest "pose" array by Apply. "Save as animation" turns the
        // same pose into a one-key .anim clip the layer autoplays (the first
        // clip is the default), which is how a tuned sit survives as data.
        if (selected->role == "micro" && groupHeader("world.pose", "POSE")) {
            const int bmi = microWorldIndex(selected->file);
            const vf::voxel::MicroRig* rig =
                (bmi >= 0 && size_t(bmi) < m_microBehaviours.size())
                    ? &m_microBehaviours[size_t(bmi)].rig
                    : nullptr;
            if (!rig || rig->bones.empty()) {
                hintLine("This layer has no skeleton to pose.");
            } else {
                if (m_poseDraftLayer != selected->file) {
                    m_poseDraft = selected->pose;
                    m_poseDraftLayer = selected->file;
                    m_poseDraftBone = 0;
                }
                if (m_poseDraftBone < 0 ||
                    size_t(m_poseDraftBone) >= rig->bones.size())
                    m_poseDraftBone = 0;
                ImGui::SetNextItemWidth(-1.f);
                if (ImGui::BeginCombo("##poseBone",
                                      rig->bones[size_t(m_poseDraftBone)].name.c_str())) {
                    for (size_t bi = 0; bi < rig->bones.size(); ++bi) {
                        char label[160];
                        std::snprintf(label, sizeof(label), "%s (%s)",
                                      rig->bones[bi].name.c_str(),
                                      vf::voxel::boneRoleName(rig->bones[bi].role));
                        bool sel = int(bi) == m_poseDraftBone;
                        if (ImGui::Selectable(label, sel))
                            m_poseDraftBone = int(bi);
                        if (sel)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                int qi = -1;
                for (size_t k = 0; k + 3 < m_poseDraft.size(); k += 4)
                    if (int(m_poseDraft[k]) == m_poseDraftBone) {
                        qi = int(k);
                        break;
                    }
                float ex = 0.f, ey = 0.f, ez = 0.f;
                if (qi >= 0) {
                    ex = m_poseDraft[size_t(qi) + 1];
                    ey = m_poseDraft[size_t(qi) + 2];
                    ez = m_poseDraft[size_t(qi) + 3];
                }
                bool poseEdited = false;
                ImGui::SetNextItemWidth(-1.f);
                poseEdited |= ImGui::DragFloat("RX##poseRx", &ex, 1.f, -180.f, 180.f,
                                              "RX %.0f");
                ImGui::SetNextItemWidth(-1.f);
                poseEdited |= ImGui::DragFloat("RY##poseRy", &ey, 1.f, -180.f, 180.f,
                                              "RY %.0f");
                ImGui::SetNextItemWidth(-1.f);
                poseEdited |= ImGui::DragFloat("RZ##poseRz", &ez, 1.f, -180.f, 180.f,
                                              "RZ %.0f");
                if (poseEdited) {
                    if (qi < 0) {
                        m_poseDraft.insert(m_poseDraft.end(),
                                           { float(m_poseDraftBone), ex, ey, ez });
                    } else {
                        m_poseDraft[size_t(qi) + 1] = ex;
                        m_poseDraft[size_t(qi) + 2] = ey;
                        m_poseDraft[size_t(qi) + 3] = ez;
                    }
                    // Live preview: the behaviour holds the draft, no
                    // rebuild. Apply persists it; Clear drops it.
                    auto& b = m_microBehaviours[size_t(bmi)];
                    b.poseRot = vf::voxel::poseRotFromQuads(
                        b.rig.bones.size(), m_poseDraft);
                    b.poseActive = !m_poseDraft.empty();
                    if (!m_poseDraft.empty())
                        b.command = vf::voxel::MicroBehaviour::Command::Stop;
                }
                const bool poseDirty = m_poseDraft != selected->pose;
                if (poseDirty)
                    ImGui::TextColored(kWarn, "Unsaved pose");
                if (!selected->clips.empty()) {
                    ImGui::TextDisabled("animations: %s%s", selected->clips.front().c_str(),
                                        selected->clips.size() > 1 ? " (+more)" : "");
                    hintLine("The first clip plays automatically.");
                }
                if (ImGui::Button("Apply pose##applyPose", ImVec2(-1.f, kUiRowH))) {
                    selected->pose = m_poseDraft;
                    selected->listed = true;
                    persistWorldLayers();
                    loadMicroObjects();
                }
                ImGui::BeginDisabled(m_poseDraft.empty() && selected->pose.empty());
                if (ImGui::Button("Clear pose##clearPose", ImVec2(-1.f, kUiRowH))) {
                    selected->pose.clear();
                    m_poseDraft.clear();
                    selected->listed = true;
                    persistWorldLayers();
                    loadMicroObjects();
                }
                ImGui::EndDisabled();
                ImGui::BeginDisabled(m_poseDraft.empty());
                static char animName[64] = "pose";
                ImGui::SetNextItemWidth(-1.f);
                ImGui::InputText("Clip name##poseAnim", animName, sizeof(animName));
                if (ImGui::Button("Save pose as animation##savePoseAnim",
                                  ImVec2(-1.f, kUiRowH))) {
                    if (savePoseAsAnimation(selected->file, animName))
                        m_poseDraftLayer.clear(); // manifest changed underneath
                }
                ImGui::EndDisabled();
                hintLine("Apply writes the pose array; the animation holds it as a clip.");
            }
            groupEnd();
        }
    }

    ImGui::Separator();
    if (ImGui::Button("Rescan assets##rescan", ImVec2(-1.0f, kUiRowH - 2.0f)))
        rescanWorldLayers();
}

} // namespace app
} // namespace vf
