// The sidebar's animation section: the animal on its stage, what it is doing,
// the views, then clips and bones for authoring.
//
// The BEHAVIOUR owns the clip clock. This panel only:
//   * chooses which clip the object plays (the studio's override of the
//     game's policy),
//   * writes play/pause/speed/scrub onto the behaviour,
//   * reads the resulting time back for the slider and the timeline.
// It must never advance a clock of its own: the duplicate `time += dt`
// here ran on top of the behaviour's advance, so the studio played at double
// speed while a distance-clocked clip played at the authored speed.
#include "app/app.hpp"

#include "voxel/micro_clip.hpp"

#include "app/ui/ui_primitives.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include <imgui.h>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

namespace {

// A row of equal buttons, one of them lit. Returns the clicked one, or -1.
int segmented(const char* id, const char* const* labels, int count, int active)
{
    int clicked = -1;
    ImGui::PushID(id);
    const float gap = 3.f;
    const float width = (ImGui::GetContentRegionAvail().x - gap * float(count - 1)) / float(count);
    for (int i = 0; i < count; ++i) {
        if (i)
            ImGui::SameLine(0.f, gap);
        if (actionButton(labels[i], i == active, ImVec2(width, 30.f)))
            clicked = i;
    }
    ImGui::PopID();
    return clicked;
}

// "micro/isle_sheep_1.glb" -> "isle sheep 1"
std::string animalName(const std::string& file)
{
    const size_t slash = file.find_last_of('/');
    std::string name = slash == std::string::npos ? file : file.substr(slash + 1);
    name = name.substr(0, name.find_last_of('.'));
    std::replace(name.begin(), name.end(), '_', ' ');
    return name;
}

} // namespace

void App::drawPanelAnimate()
{
    // (the sidebar draws the section's band)
    if (!m_studio.active) {
        hintLine("Start with --anim --anim-layer micro/<animal> to open the studio.");
        return;
    }

    // ---- which animal ---------------------------------------------------
    ImGui::SetNextItemWidth(-1.f);
    if (ImGui::BeginCombo("##animal", animalName(m_studio.layerFile).c_str())) {
        std::string pick;
        for (const auto& l : m_worldLayers) {
            if (l.role != "micro" || !l.enabled || l.behaviour.rfind("grazer", 0) != 0)
                continue;
            if (ImGui::Selectable(animalName(l.file).c_str(), l.file == m_studio.layerFile))
                pick = l.file;
        }
        ImGui::EndCombo();
        if (!pick.empty() && pick != m_studio.layerFile) {
            studioSetTarget(pick);
            return; // the behaviours were rebuilt: draw them next frame
        }
    }

    auto* target = studioBehaviour();
    auto* targetClips = studioClips();
    if (!target || !targetClips) {
        ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "No micro object loaded for '%s'.",
                           m_studio.layerFile.c_str());
        return;
    }
    auto& b = *target;
    const bool clipDrives = b.clip != nullptr && b.clipActive;

    // ---- what it is doing -----------------------------------------------
    if (groupHeader("anim.act", "Action", true, clipDrives ? "clip" : "gait")) {
        ImGui::BeginDisabled(clipDrives);
        static const char* kDrive[] = { "Stand", "Walk", "Graze", "Run" };
        const int now = int(m_studio.drive) - 1; // Auto is -1
        if (const int hit = segmented("drive", kDrive, 4, now); hit >= 0)
            m_studio.drive = StudioState::Drive(hit + 1);
        if (actionButton("Let it decide", m_studio.drive == StudioState::Drive::Auto,
                         ImVec2(-1.f, 0.f)))
            m_studio.drive = StudioState::Drive::Auto;
        ImGui::EndDisabled();

        ImGui::Spacing();
        static const char* kTransport[] = { "Play", "Pause", "Step" };
        if (const int hit = segmented("time", kTransport, 3, m_studio.frozen ? 1 : 0); hit >= 0) {
            m_studio.frozen = hit != 0;
            if (hit == 2)
                m_studio.stepFrames = 4;
        }
        controlRow("Time scale", [&] {
            ImGui::SetNextItemWidth(-1.f);
            ImGui::SliderFloat("##rate", &m_studio.rate, 0.1f, 2.f, "%.2f x");
        });

        int down = 0;
        if (!m_studio.footfalls.empty())
            for (int k = 0; k < 4; ++k)
                down += (m_studio.footfalls.back().down >> k) & 1;
        keyValue("Speed", "%.2f m/s", b.speed * (b.fleeLeft > 0.f ? 5.f : 1.f));
        keyValue("Stride", "%.2f m", b.stride);
        keyValue("Hooves down", "%d of %d", down, b.rig.legCount);
        groupEnd();
    }

    // ---- the view ---------------------------------------------------------
    if (groupHeader("anim.view", "View")) {
        static const char* kViews[] = { "Left", "Front", "Back", "Top", "3/4" };
        static const glm::vec3 kFrom[] = { { 1.f, 0.12f, 0.f },   { 0.f, 0.15f, 1.f },
                                           { 0.f, 0.15f, -1.f },  { 0.02f, 1.f, 0.02f },
                                           { 1.f, 0.35f, 0.8f } };
        if (const int hit = segmented("view", kViews, 5, -1); hit >= 0)
            studioLookFrom(kFrom[hit]);
        ImGui::Checkbox("Floor", &m_studio.showFloor);
        ImGui::SameLine();
        ImGui::Checkbox("Skeleton", &m_studio.showSkeleton);
        hintLine("The floor's squares are 25 cm. A hoof that is down must stay on its square.");
        groupEnd();
    }

    // ---- clips -------------------------------------------------------------
    if (groupHeader("anim.clips", "Clips", false)) {
    // ---- clip selection -------------------------------------------------
    if (!targetClips->empty()) {
        auto& clips = *targetClips;
        for (size_t ci = 0; ci < clips.size(); ++ci) {
            const bool playing = (target->clip == clips[ci].get());
            bool sel = (m_studio.selectedClip == (int)ci);
            if (ImGui::Selectable(clips[ci]->name.c_str(), sel)) {
                m_studio.selectedClip = (int)ci;
                m_studio.time = 0.f;
                m_studio.playing = true;
                // startClip resets the phase and picks the stance from the
                // clip's clock (distance = travels, time = in place).
                target->startClip(clips[ci].get());
            }
            if (playing) {
                ImGui::SameLine();
                statusPill("active", kAccent);
            }
            if (ImGui::IsItemHovered() && !clips[ci]->description.empty())
                ImGui::SetTooltip("%s", clips[ci]->description.c_str());
        }
    } else {
        hintLine("No clips yet. The gait above drives the animal.");
    }

    // ---- transport ------------------------------------------------------
    ImGui::Spacing();
    const bool hasClip = (b.clip != nullptr && b.clipActive);
    if (!hasClip) ImGui::BeginDisabled();

    if (ImGui::Button(m_studio.playing ? "Pause" : "Play")) {
        m_studio.playing = !m_studio.playing;
        b.clipPlaying = m_studio.playing;
    }
    ImGui::SameLine();
    if (ImGui::Button("Stop")) {
        m_studio.playing = false;
        m_studio.time = 0.f;
        b.clipTime = 0.f;
        b.clipPlaying = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("<<")) {
        m_studio.playing = false;
        m_studio.time = std::max(0.f, m_studio.time - 1.f / 30.f);
        b.clipTime = m_studio.time;
        b.clipPlaying = false;
    }
    ImGui::SameLine();
    if (ImGui::Button(">>")) {
        m_studio.playing = false;
        if (b.clip)
            m_studio.time = std::min(b.clip->length, m_studio.time + 1.f / 30.f);
        b.clipTime = m_studio.time;
        b.clipPlaying = false;
    }

    if (hasClip) {
        const auto& clip = *b.clip;
        // Read the clock back from the behaviour (it is the one advancing).
        if (!m_studio.pinned)
            m_studio.time = b.clipTime;
        ImGui::SliderFloat("Time", &m_studio.time, 0.f, clip.length, "%.3f s");
        if (ImGui::IsItemEdited()) {
            m_studio.playing = false;
            b.clipTime = m_studio.time;
            b.clipPlaying = false;
        }
        ImGui::SliderFloat("Speed", &m_studio.speed, 0.1f, 3.f, "%.2f x");
        if (ImGui::IsItemEdited())
            b.clipSpeed = m_studio.speed;

        ImGui::Text("Clock: %s  Stride: %.2f m  Blend: %.2f s",
                    clip.clock == vf::voxel::ClipClock::Distance ? "distance" : "time",
                    clip.stride, clip.blendIn);
        if (m_studio.pinned)
            ImGui::TextDisabled("Pinned at %.3f s (--anim-time)", m_studio.time);
        if (!clip.description.empty())
            ImGui::TextWrapped("%s", clip.description.c_str());
    } else {
        hintLine("No clip selected: the gait drives the animal.");
    }
    if (!hasClip) ImGui::EndDisabled();

    // ---- authoring ------------------------------------------------------
    ImGui::Spacing();
    vf::voxel::MicroClip* editClip = const_cast<vf::voxel::MicroClip*>(target->clip);
    static char newName[128] = "new_clip";
    ImGui::InputText("Name", newName, sizeof(newName));
    if (ImGui::Button("New clip")) {
        auto clip = std::make_unique<vf::voxel::MicroClip>();
        clip->name = newName;
        clip->description = "authored in studio";
        clip->length = 1.f;
        clip->fps = 30.f;
        clip->loop = true;
        clip->clock = vf::voxel::ClipClock::Time;
        clip->speed = 0.20f;
        clip->stride = 0.90f;
        clip->blendIn = 0.20f;
        targetClips->push_back(std::move(clip));
        m_studio.selectedClip = (int)targetClips->size() - 1;
        m_studio.time = 0.f;
        m_studio.playing = true;
        target->startClip(targetClips->back().get());
    }
    ImGui::SameLine();
    if (ImGui::Button("Add body key")) {
        if (editClip) {
            vf::voxel::BodyKey bk;
            bk.t = m_studio.time;
            bk.offset = target->bodyOffset;
            bk.headingDeg = 0.f;
            bk.ease = vf::voxel::ClipEase::Smooth;
            editClip->body.push_back(bk);
            auto& body = editClip->body;
            std::sort(body.begin(), body.end(),
                      [](const vf::voxel::BodyKey& a, const vf::voxel::BodyKey& b) {
                          return a.t < b.t; });
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Add bone key")) {
        if (editClip && m_studio.selectedBone >= 0 &&
            (size_t)m_studio.selectedBone < target->rig.bones.size()) {
            vf::voxel::BoneTrack* track = nullptr;
            uint32_t bid = target->rig.bones[m_studio.selectedBone].id;
            for (auto& tr : editClip->tracks)
                if (tr.boneId == bid) { track = &tr; break; }
            if (!track) {
                editClip->tracks.push_back({});
                track = &editClip->tracks.back();
                track->boneId = bid;
                track->name = target->rig.bones[m_studio.selectedBone].name;
            }
            vf::voxel::BoneKey kk;
            kk.t = m_studio.time;
            kk.rotDeg = glm::vec3(0.f);
            kk.ease = vf::voxel::ClipEase::Smooth;
            track->keys.push_back(kk);
            std::sort(track->keys.begin(), track->keys.end(),
                      [](const vf::voxel::BoneKey& a, const vf::voxel::BoneKey& b) {
                          return a.t < b.t; });
        }
    }
    if (b.clip && b.clipActive) {
        ImGui::SameLine();
        if (ImGui::Button("Stop clip"))
            b.startClip(nullptr);
    }
    if (ImGui::Button("Save clip")) {
        if (editClip) {
            const std::string def = vf::voxel::scenery::root() + "/micro/studio_clip.anim";
            const char* path = m_studio.clipFile.empty()
                ? def.c_str() : m_studio.clipFile.c_str();
            if (vf::voxel::writeMicroClip(path, *editClip))
                spdlog::info("studio: saved clip to {}", path);
            else
                spdlog::warn("studio: failed to save clip to {}", path);
        }
    }

        groupEnd();
    }

    // ---- bones -------------------------------------------------------------
    char badge[24];
    std::snprintf(badge, sizeof(badge), "%d bones", int(b.rig.bones.size()));
    if (groupHeader("anim.bones", "Skeleton", false, badge)) {
    // ---- skeleton -------------------------------------------------------
    {
        auto& rig = b.rig;
        // Listed as the TREE it is: each bone under its parent, indented, so
        // a lower leg (appended last in the rig) shows under its own leg.
        std::vector<std::pair<int, int>> order; // (bone, depth)
        std::vector<char> listed(rig.bones.size(), 0);
        const auto visit = [&](auto&& self, int bone, int depth) -> void {
            if (listed[size_t(bone)])
                return;
            listed[size_t(bone)] = 1;
            order.emplace_back(bone, depth);
            for (size_t c = 0; c < rig.bones.size(); ++c)
                if (rig.bones[c].parent == bone)
                    self(self, int(c), depth + 1);
        };
        for (size_t i = 0; i < rig.bones.size(); ++i)
            if (rig.bones[i].parent < 0 || size_t(rig.bones[i].parent) >= rig.bones.size())
                visit(visit, int(i), 0);
        for (size_t i = 0; i < rig.bones.size(); ++i)
            visit(visit, int(i), 0); // anything a broken parent chain left out
        for (const auto& [i, depth] : order) {
            bool sel = (m_studio.selectedBone == i);
            char label[160];
            std::snprintf(label, sizeof(label), "%*s%s (id %u, %s)", depth * 2, "",
                          rig.bones[size_t(i)].name.c_str(), rig.bones[size_t(i)].id,
                          vf::voxel::boneRoleName(rig.bones[size_t(i)].role));
            if (ImGui::Selectable(label, sel))
                m_studio.selectedBone = i;
        }

        // Validation.
        auto issues = vf::voxel::validateRig(rig);
        if (!issues.empty()) {
            ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Rig issues: %d", (int)issues.size());
            for (const auto& iss : issues)
                ImGui::BulletText("%s", iss.c_str());
        } else {
            ImGui::TextColored(ImVec4(0.4f, 1, 0.4f, 1), "Rig OK (%d bones)", (int)rig.bones.size());
        }

        // ---- the pose at the playhead, INTERPOLATED ----------------------
        // The playhead is almost never exactly ON a key, so this shows the
        // BLEND and lets it be edited; editing writes a key at the playhead
        // (auto-key), the same rule a ring drag follows. It used to print "no
        // key at t=..." between keys, so the interpolation the rig was
        // actually using was invisible - and the only way to see it was to
        // guess. The value comes from `sampleTrackEuler`, the SAME function
        // `MicroClip::sample` poses the rig with, so the readout cannot hold a
        // second opinion about the curve.
        //
        // Read-only until a clip exists - the panel must NOT create one just
        // because it was opened, or looking at the studio would switch the
        // animal off its gait.
        if (m_studio.selectedBone >= 0 &&
            (size_t)m_studio.selectedBone < rig.bones.size()) {
            const uint32_t selId = rig.bones[size_t(m_studio.selectedBone)].id;
            auto* clip = target->clip
                             ? const_cast<vf::voxel::MicroClip*>(target->clip)
                             : nullptr;
            ImGui::Separator();
            if (!clip) {
                ImGui::TextDisabled("No clip: drag a ring to author the first key.");
            } else {
                const float step = (clip->fps > 1e-3f) ? 1.f / clip->fps : 1.f / 30.f;
                const float tq = std::round(m_studio.time / step) * step;
                vf::voxel::BoneTrack* track = nullptr;
                vf::voxel::BoneKey* key = nullptr;
                for (auto& tr : clip->tracks) {
                    if (tr.boneId != selId)
                        continue;
                    track = &tr;
                    for (auto& k : tr.keys)
                        if (std::abs(k.t - tq) < 0.5f * step) { key = &k; break; }
                    break;
                }
                glm::vec3 shown(0.f);
                const bool haveCurve = studioBoneEulerAt(selId, tq, shown);
                if (key) {
                    ImGui::Text("Key at t=%.3f", key->t);
                } else if (haveCurve) {
                    ImGui::Text("Interpolated at t=%.3f (no key here)", tq);
                } else {
                    ImGui::TextDisabled("No keys on this bone yet.");
                }

                glm::vec3 r = shown;
                bool edited = false;
                edited |= ImGui::DragFloat("Rot X (deg)", &r.x, 0.4f, -360.f, 360.f,
                                           "%.1f");
                edited |= ImGui::DragFloat("Rot Y (deg)", &r.y, 0.4f, -360.f, 360.f,
                                           "%.1f");
                edited |= ImGui::DragFloat("Rot Z (deg)", &r.z, 0.4f, -360.f, 360.f,
                                           "%.1f");
                if (edited) {
                    // AUTO-KEY, seeded from the blend just displayed, so the
                    // curve keeps its shape up to this instant instead of
                    // jumping to a fresh value.
                    key = studioKeyAt(*clip, selId, m_studio.time);
                    if (key) {
                        key->rotDeg = r;
                        if (auto* bb = studioBehaviour()) {
                            bb->clipTime = m_studio.time;
                            bb->animateBones();
                        }
                        m_taaFirstFrame = true;
                    }
                }

                // The easing ON this key shapes the blend from here to the
                // NEXT key, so it is the one control that changes the curve
                // between keys rather than a pose.
                if (key) {
                    int ease = int(key->ease);
                    const char* kEaseNames[] = { "Step", "Linear", "Smooth" };
                    if (ImGui::Combo("Ease out", &ease, kEaseNames, 3)) {
                        key->ease = vf::voxel::ClipEase(ease);
                        if (auto* bb = studioBehaviour()) {
                            bb->clipTime = m_studio.time;
                            bb->animateBones();
                        }
                        m_taaFirstFrame = true;
                    }
                    ImGui::TextDisabled("Shapes the blend from this key to the next.");
                }
                if (track) {
                    // The neighbouring keys, so a curve can be read without
                    // hunting for it in the timeline.
                    std::string times;
                    for (const auto& k : track->keys)
                        times += (times.empty() ? "" : " ") +
                                 (std::to_string(k.t).substr(0, 4));
                    ImGui::TextDisabled("%d key(s): %s", int(track->keys.size()),
                                        times.c_str());
                }
            }
        }

        // ---- cylindrical influence radius (adjustable) -----------------
        ImGui::Separator();
        ImGui::Text("Influence radius (cylindrical):");
        if (m_studio.selectedBone >= 0 &&
            (size_t)m_studio.selectedBone < rig.bones.size()) {
            auto& selBone = rig.bones[m_studio.selectedBone];

            // ---- the bone's LENGTH --------------------------------------
            // A rig DERIVED from voxels can put a limb short or long, and the
            // segment is what the weight kernel measures against (distance to
            // a->b) as well as what the skeleton draws. The JOINT stays put:
            // moving it would move the pivot the clip poses about, which is a
            // bigger change than "the bone is too short".
            {
                const glm::vec3 d = selBone.b - selBone.a;
                float len = glm::length(d);
                if (ImGui::DragFloat("length (m)", &len, 0.002f, 0.005f, 1.50f,
                                     "%.3f")) {
                    // One path with the headless hook: set the segment,
                    // re-pose, re-upload. Skipping the upload would move the
                    // drawn skeleton while the body kept the old capsule.
                    studioSetBoneLength(m_studio.selectedBone, len);
                }
                ImGui::TextDisabled("Tip moves along the bone; the joint stays.");
            }

            ImGui::Text("Bone: %s  (id %u)", selBone.name.c_str(), selBone.id);

            // ---- the JOINT (position) ------------------------------------
            // Moving the joint moves the bone's START only; the tip stays, so
            // the LENGTH changes implicitly - the same rule the viewport's
            // centre-dot drag follows, so the two controls cannot disagree. A
            // parent whose tip ended on this joint stretches with it.
            {
                glm::vec3 j = selBone.a;
                bool moved = false;
                moved |= ImGui::DragFloat("joint X (m)", &j.x, 0.002f, -5.f, 5.f,
                                          "%.3f");
                moved |= ImGui::DragFloat("joint Y (m)", &j.y, 0.002f, -5.f, 5.f,
                                          "%.3f");
                moved |= ImGui::DragFloat("joint Z (m)", &j.z, 0.002f, -5.f, 5.f,
                                          "%.3f");
                if (moved)
                    studioMoveBone(m_studio.selectedBone, j - selBone.a);
            }
            float r = selBone.radius;
            if (ImGui::SliderFloat("radius (m)", &r, 0.0f, 0.15f, "%.4f")) {
                selBone.radius = r;
                // The radius is half of the weight kernel's reach, so it has
                // to reach the SHADER too, not just the slider's own copy.
                studioUploadRig();
                m_taaFirstFrame = true;
                spdlog::info("studio: bone %s radius -> %.4f", selBone.name, r);
            }
            ImGui::TextDisabled("Radius is the cylindrical influence radius used "
                                "for bone ownership (capsule test).");

            // ---- persist the (possibly edited) rig -------------------------
            ImGui::Separator();
            // a glTF model brings its skeleton in the file
            const bool fromFile = m_studio.layerFile.ends_with(".glb");
            if (fromFile)
                hintLine("This skeleton comes from the model file; edit it there.");
            ImGui::BeginDisabled(fromFile);
            const bool saveRig = ImGui::Button("Save rig (override)");
            ImGui::EndDisabled();
            if (saveRig) {
                // Rig override path: assets/micro/alpaca.rig.json
                const std::string stem = m_studio.layerFile;
                const size_t slash = stem.find_last_of('/');
                const std::string name = (slash == std::string::npos)
                    ? stem : stem.substr(slash + 1);
                const size_t dot = name.find_last_of('.');
                const std::string base = (dot == std::string::npos)
                    ? name : name.substr(0, dot);
                const std::string dir = std::filesystem::path(m_manifestPath).parent_path().string();
                const size_t lastSlash = m_studio.layerFile.find_last_of('/');
                const std::string layerDir = (lastSlash == std::string::npos)
                    ? dir : (dir + "/" + m_studio.layerFile.substr(0, lastSlash));
                const std::string overridePath = layerDir + "/" + base + ".rig.json";
                const std::string layerPath = layerDir + "/" + base + ".vxw";
                std::error_code ec;
                const uint64_t lsize = std::filesystem::file_size(layerPath, ec);
                uint64_t lmtime = 0;
                {
                    auto t = std::filesystem::last_write_time(layerPath, ec);
                    if (!ec) lmtime = uint64_t(t.time_since_epoch().count());
                }
                if (vf::voxel::writeMicroRigOverride(overridePath, b.rig, lsize, lmtime))
                    spdlog::info("studio: saved rig override to {}", overridePath);
                else
                    spdlog::warn("studio: failed to save rig override to {}", overridePath);
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload rig")) {
                loadMicroObjects();
                spdlog::info("studio: reloaded micro objects");
            }
        }
    }
        groupEnd();
    }
}

} // namespace app
} // namespace vf
