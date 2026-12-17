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

// "0:01.3" — the timeline's judgement format: minutes:seconds.tenths.
std::string timecode(float t)
{
    if (!(t > 0.f))
        t = 0.f;
    const int tenths = int(std::lround(t * 10.f));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d.%d", tenths / 600, (tenths / 10) % 60,
                  tenths % 10);
    return buf;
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
        if (const int hit = segmented("view", kViews, 5, -1); hit >= 0) {
            // a free view leaves the reference view and its compare mode
            m_studio.ref.view = false;
            m_studio.ref.mode = 0;
            studioLookFrom(kFrom[hit]);
        }
        ImGui::Checkbox("Floor", &m_studio.showFloor);
        ImGui::SameLine();
        ImGui::Checkbox("Skeleton", &m_studio.showSkeleton);
        hintLine("The floor's squares are 25 cm. A hoof that is down must stay on its square.");
        groupEnd();
    }

    // ---- the reference picture ---------------------------------------------
    {
        StudioRef& ref = m_studio.ref;
        const char* badge = ref.width > 0
                                ? (ref.mode == 1 ? "overlay" : ref.mode == 2 ? "diff"
                                   : ref.mode == 3 ? "wipe" : ref.mode == 4 ? "match"
                                                                              : "loaded")
                                : nullptr;
        if (groupHeader("anim.ref", "Reference", ref.width > 0 || !ref.image.empty(),
                        badge)) {
            static char imgBuf[512] = "";
            static char camsBuf[512] = "";
            static char outBuf[512] = "";
            if (imgBuf[0] == '\0' && !ref.image.empty())
                std::snprintf(imgBuf, sizeof(imgBuf), "%s", ref.image.c_str());
            if (camsBuf[0] == '\0' && !ref.camsFile.empty())
                std::snprintf(camsBuf, sizeof(camsBuf), "%s", ref.camsFile.c_str());
            if (outBuf[0] == '\0' && !ref.outPath.empty())
                std::snprintf(outBuf, sizeof(outBuf), "%s", ref.outPath.c_str());

            controlRow("Picture", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::InputText("##refImg", imgBuf, sizeof(imgBuf));
            });
            if (actionButton("Load picture", false, ImVec2(-1.f, 0.f))) {
                ref.image = imgBuf;
                ref.loadRequested = true; // read + upload between frames
            }
            if (ref.width > 0)
                keyValue("Loaded", "%dx%d", ref.width, ref.height);

            controlRow("Cameras JSON", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::InputText("##refCams", camsBuf, sizeof(camsBuf));
            });
            if (actionButton("Read cameras", false, ImVec2(-1.f, 0.f)))
                studioRefLoadCams(camsBuf);
            if (!ref.camNames.empty()) {
                const int now = (ref.camIndex >= 0 && size_t(ref.camIndex) < ref.camNames.size())
                                    ? ref.camIndex
                                    : -1;
                controlRow("Camera", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    if (ImGui::BeginCombo("##refCam",
                                          now >= 0 ? ref.camNames[size_t(now)].c_str()
                                                   : "(none)")) {
                        for (size_t i = 0; i < ref.camNames.size(); ++i)
                            if (ImGui::Selectable(ref.camNames[i].c_str(),
                                                  int(i) == now))
                                studioRefApplyCamera(int(i));
                        ImGui::EndCombo();
                    }
                });
            }

            static const char* kRefModes[] = { "Off", "Overlay", "Diff", "Wipe", "Match" };
            if (const int hit = segmented("refMode", kRefModes, 5, ref.mode); hit >= 0) {
                ref.mode = hit;
                if (hit != 0 && ref.camIndex >= 0 &&
                    size_t(ref.camIndex) < ref.cams.size())
                    studioRefApplyCamera(ref.camIndex); // also sets the view
            }
            if (ref.mode == 1)
                controlRow("Opacity", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    ImGui::SliderFloat("##refAlpha", &ref.alpha, 0.f, 1.f, "%.2f");
                });
            else if (ref.mode == 2)
                controlRow("Diff gain", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    ImGui::SliderFloat("##refGain", &ref.diffGain, 0.2f, 4.f, "%.2f");
                });
            else if (ref.mode == 3)
                controlRow("Wipe", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    ImGui::SliderFloat("##refWipe", &ref.wipe, 0.f, 1.f, "%.2f");
                });

            controlRow("Photo on mesh", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::SliderFloat("##refMix", &ref.mix, 0.f, 1.f, "%.2f");
            });
            hintLine("Projects the picture onto the rest surface of the mesh "
                     "(albedo mix); Match copies the finished reference photo "
                     "over the subject after tonemap; compare modes lock the "
                     "view to the fitted camera.");
            controlRow("Crop scale", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::DragFloat("##refScale", &ref.cropScale, 0.001f, 0.05f, 8.f,
                                 "%.4f");
            });
            controlRow("Crop offset", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::DragFloat2("##refOff", &ref.cropOffset.x, 0.5f, -4096.f, 4096.f,
                                  "%.2f");
            });
            hintLine("A close-up cut out of the 864x1152 frame: frame pixel = "
                     "picture pixel * scale + offset.");
            controlRow("Region", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::DragFloat4("##refRegion", &ref.region.x, 1.f, 0.f, 4096.f, "%.0f");
            });
            hintLine("Compare only inside this part of the picture (x0 y0 x1 y1, "
                     "picture pixels; all zero = the whole picture).");

            controlRow("Save to", [&] {
                ImGui::SetNextItemWidth(-1.f);
                ImGui::InputText("##refOut", outBuf, sizeof(outBuf));
            });
            if (actionButton("Save PNG", false, ImVec2(-1.f, 0.f))) {
                ref.outPath = outBuf;
                ref.saveRequested = true; // readback between frames
            }
            hintLine("Headless: --anim-ref BILD --anim-ref-cam front "
                     "--anim-ref-mode diff --anim-ref-out out.png");

            ImGui::Separator();
            ImGui::Checkbox("Control points", &ref.showPoints);
            if (ref.showPoints) {
                const size_t total = ref.points.size() + ref.outline.size();
                keyValue("Handles", "%zu fit, %zu outline", ref.points.size(),
                         ref.outline.size());
                if (total == 0)
                    hintLine("No control points loaded: pick a fit.json and a camera.");
                else
                    hintLine("Drag a handle in the viewport. Save writes fit.json "
                             "\"points\" and views.json outline; the Blender build "
                             "(project.Warp) bends the head onto them.");
                if (actionButton("Save points", false, ImVec2(-1.f, 0.f)))
                    studioRefSavePoints();
                if (actionButton("Reload points", false, ImVec2(-1.f, 0.f))) {
                    studioRefLoadCams(ref.camsFile);
                    if (ref.camIndex >= 0)
                        studioRefLoadOutline();
                }
            }
            groupEnd();
        }
    }

    // ---- the lamps ----------------------------------------------------------
    if (groupHeader("anim.lights", "Lights", false, studioLampsOn() ? "on" : nullptr)) {
        static const char* kName[] = { "Key light", "Fill light", "Back light" };
        bool changed = false;
        for (size_t i = 0; i < m_studio.lamps.size(); ++i) {
            StudioLamp& l = m_studio.lamps[i];
            ImGui::PushID(int(i));
            changed |= ImGui::Checkbox(kName[i], &l.on);
            if (l.on) {
                controlRow("Azimuth", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    changed |= ImGui::SliderFloat("##az", &l.azim, -180.f, 180.f, "%.0f deg");
                });
                controlRow("Elevation", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    changed |= ImGui::SliderFloat("##el", &l.elev, -80.f, 85.f, "%.0f deg");
                });
                controlRow("Strength", [&] {
                    ImGui::SetNextItemWidth(-1.f);
                    changed |= ImGui::SliderFloat("##st", &l.strength, 0.f, 4.f, "%.2f");
                });
                controlRow("Colour", [&] {
                    changed |= ImGui::ColorEdit3("##col", &l.color.x, ImGuiColorEditFlags_NoInputs);
                });
            }
            ImGui::PopID();
        }
        controlRow("Ambient", [&] {
            ImGui::SetNextItemWidth(-1.f);
            changed |= ImGui::SliderFloat("##amb", &m_studio.ambient, 0.f, 3.f, "%.2f");
        });
        controlRow("Ambient colour", [&] {
            changed |= ImGui::ColorEdit3("##ambcol", &m_studio.ambientColor.x,
                                         ImGuiColorEditFlags_NoInputs);
        });
        if (actionButton("Save lights", false, ImVec2(-1.f, 0.f)))
            saveStudioLamps(m_studio.lampsFile);
        hintLine("0 deg is in front of the figure, + toward its left. For these lights "
                 "alone, put the sun below the horizon under Render.");
        if (changed)
            m_studio.lampsChanged = true;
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
        // ---- timeline (Blender-style) -----------------------------------
        // Ruler in min:sec, a curve lane for the selected bone (the actual
        // interpolation `sampleTrackEuler` poses with), one row per bone
        // that has keys (+ body), keyframe diamonds you can click to seek,
        // drag to retime (frame-snapped), right-click for ease/delete, and
        // double-click a row to add a key there. Wheel over the strip zooms.
        {
            const float fps = clip.fps > 1e-3f ? clip.fps : 30.f;
            const float frameStep = 1.f / fps;
            auto* editClipTl = const_cast<vf::voxel::MicroClip*>(&clip);
            auto seekTo = [&](float t) {
                t = std::clamp(std::round(t / frameStep) * frameStep, 0.f, clip.length);
                m_studio.time = t;
                m_studio.playing = false;
                b.clipTime = t;
                b.clipPlaying = false;
            };
            auto refreshPose = [&]() {
                if (auto* bb = studioBehaviour()) {
                    bb->clipTime = m_studio.time;
                    bb->animateBones();
                }
            };
            static float tlT0 = -1.f, tlT1 = -1.f;
            static const void* tlClip = nullptr;
            static int dragBoneId = -1; // -1 none, 0 = body row, >0 bone id
            static int dragKey = -1;
            static float dragOff = 0.f;
            static int popBoneId = -1, popKey = -1;
            if (tlClip != &clip) {
                tlClip = &clip;
                tlT0 = 0.f;
                tlT1 = std::max(clip.length, frameStep);
                dragKey = -1;
            }
            tlT0 = std::min(tlT0, clip.length);
            tlT1 = std::max(tlT1, tlT0 + frameStep * 4.f);
            if (tlT1 - tlT0 > clip.length * 4.f + frameStep * 8.f)
                tlT1 = tlT0 + clip.length * 4.f + frameStep * 8.f;

            struct TlRow {
                int boneIdx; // rig index, -1 = body row
                uint32_t boneId;
                const char* name;
                const vf::voxel::BoneTrack* track;
            };
            std::vector<TlRow> rows;
            if (!clip.body.empty())
                rows.push_back({ -1, 0u, "body", nullptr });
            for (size_t bi = 0; bi < b.rig.bones.size(); ++bi) {
                const uint32_t bid = b.rig.bones[bi].id;
                for (const auto& tr : clip.tracks)
                    if (tr.boneId == bid && !tr.keys.empty()) {
                        rows.push_back({ int(bi), bid, b.rig.bones[bi].name.c_str(), &tr });
                        break;
                    }
            }
            const int selBone = m_studio.selectedBone;
            const uint32_t selId = (selBone >= 0 &&
                                    (size_t)selBone < b.rig.bones.size())
                                       ? b.rig.bones[size_t(selBone)].id
                                       : 0u;
            const vf::voxel::BoneTrack* selTrack = nullptr;
            for (const auto& tr : clip.tracks)
                if (tr.boneId == selId && !tr.keys.empty())
                    selTrack = &tr;

            ImGui::Text("%s · frame %d / %d", timecode(m_studio.time).c_str(),
                        int(std::lround(m_studio.time * fps)),
                        int(std::lround(clip.length * fps)));
            ImGui::SameLine();
            if (ImGui::SmallButton("Fit")) {
                tlT0 = 0.f;
                tlT1 = std::max(clip.length, frameStep);
            }

            const float availW = ImGui::GetContentRegionAvail().x;
            const float labelW = 86.f;
            const float rulerH = 18.f, curveH = 42.f, rowH = 15.f;
            const float canvasW = std::max(60.f, availW - labelW);
            const float canvasH = rulerH + curveH + float(rows.size()) * rowH + 6.f;
            const ImVec2 r0 = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##timeline", ImVec2(availW, canvasH));
            const bool tlHovered = ImGui::IsItemHovered();
            const bool tlActive = ImGui::IsItemActive();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            auto timeToX = [&](float t) {
                return r0.x + labelW + canvasW * (t - tlT0) / (tlT1 - tlT0);
            };
            auto xToTime = [&](float x) {
                return tlT0 + (x - (r0.x + labelW)) / canvasW * (tlT1 - tlT0);
            };
            const ImU32 colBg = IM_COL32(23, 25, 30, 255);
            const ImU32 colLane = IM_COL32(31, 34, 41, 255);
            const ImU32 colLine = IM_COL32(74, 82, 98, 255);
            const ImU32 colText = IM_COL32(186, 194, 210, 255);
            const ImU32 colDim = IM_COL32(116, 124, 140, 255);
            const ImU32 colKey = IM_COL32(232, 184, 64, 255);
            const ImU32 colAccent = ImGui::ColorConvertFloat4ToU32(kAccent);
            dl->AddRectFilled(r0, ImVec2(r0.x + availW, r0.y + canvasH), colBg, 4.f);
            // ruler: labelled major steps, minor ticks between
            {
                static const float kSteps[] = { 0.1f, 0.25f, 0.5f, 1.f, 2.f, 5.f,
                                                10.f, 30.f, 60.f };
                float step = kSteps[8];
                for (float s : kSteps) {
                    step = s;
                    if (canvasW * s / (tlT1 - tlT0) >= 72.f)
                        break;
                }
                const float t0 = std::floor(tlT0 / step) * step;
                for (float t = t0; t <= tlT1 + step; t += step) {
                    if (t < tlT0 - step || t > tlT1 + step)
                        continue;
                    const float x = timeToX(t);
                    if (x < r0.x + labelW || x > r0.x + availW)
                        continue;
                    dl->AddLine(ImVec2(x, r0.y + 4.f), ImVec2(x, r0.y + rulerH), colLine, 1.f);
                    if (t >= -1e-6f)
                        dl->AddText(ImVec2(x + 3.f, r0.y + 3.f), colText,
                                    timecode(t).c_str());
                    for (int m = 1; m < 5; ++m) {
                        const float mx = timeToX(t + step * float(m) / 5.f);
                        if (mx <= r0.x + availW)
                            dl->AddLine(ImVec2(mx, r0.y + rulerH - 5.f),
                                        ImVec2(mx, r0.y + rulerH), colDim, 1.f);
                    }
                }
                dl->AddLine(ImVec2(r0.x + labelW, r0.y + rulerH),
                            ImVec2(r0.x + availW, r0.y + rulerH), colLine, 1.f);
            }
            // curve lane: the selected bone's interpolated euler over time
            const float curveY0 = r0.y + rulerH;
            dl->AddRectFilled(ImVec2(r0.x + labelW, curveY0),
                              ImVec2(r0.x + availW, curveY0 + curveH), colLane);
            if (selTrack && selBone >= 0) {
                struct Pt { float x, y; };
                std::vector<glm::vec3> vals;
                float mn = 1e30f, mx = -1e30f;
                for (float x = 0.f; x < canvasW; x += 2.f) {
                    glm::vec3 e(0.f);
                    studioBoneEulerAt(selId, xToTime(r0.x + labelW + x), e);
                    vals.push_back(e);
                    mn = std::min(mn, std::min(e.x, std::min(e.y, e.z)));
                    mx = std::max(mx, std::max(e.x, std::max(e.y, e.z)));
                }
                if (mx <= mn) { mx = mn + 1.f; }
                const float pad = (mx - mn) * 0.12f + 1.f;
                mn -= pad;
                mx += pad;
                auto cy = [&](float v) {
                    return curveY0 + curveH *
                                         (1.f - (v - mn) / (mx - mn));
                };
                const float zeroY = (0.f >= mn && 0.f <= mx) ? cy(0.f) : -1.f;
                if (zeroY > 0.f)
                    dl->AddLine(ImVec2(r0.x + labelW, zeroY),
                                ImVec2(r0.x + availW, zeroY), colDim, 1.f);
                const ImU32 colCh[3] = { colAccent, IM_COL32(110, 220, 150, 255),
                                         IM_COL32(110, 160, 255, 255) };
                for (int ch = 0; ch < 3; ++ch) {
                    for (size_t vi = 1; vi < vals.size(); ++vi) {
                        const float x0 = r0.x + labelW + float(vi - 1) * 2.f;
                        const float x1 = r0.x + labelW + float(vi) * 2.f;
                        const float v0 = ch == 0 ? vals[vi - 1].x
                                                 : ch == 1 ? vals[vi - 1].y
                                                           : vals[vi - 1].z;
                        const float v1 = ch == 0 ? vals[vi].x
                                                 : ch == 1 ? vals[vi].y
                                                           : vals[vi].z;
                        dl->AddLine(ImVec2(x0, cy(v0)), ImVec2(x1, cy(v1)), colCh[ch],
                                    1.4f);
                    }
                }
                dl->AddText(ImVec2(r0.x + 4.f, curveY0 + 4.f), colText,
                            b.rig.bones[size_t(selBone)].name.c_str());
            } else {
                dl->AddText(ImVec2(r0.x + 4.f, curveY0 + 6.f), colDim,
                            "curve: select a bone");
            }
            // key rows + diamonds
            const float rowsY0 = curveY0 + curveH;
            for (size_t ri = 0; ri < rows.size(); ++ri) {
                const TlRow& row = rows[ri];
                const float ry = rowsY0 + float(ri) * rowH;
                const bool isSel = row.boneIdx == selBone;
                if (isSel)
                    dl->AddRectFilled(ImVec2(r0.x, ry),
                                      ImVec2(r0.x + availW, ry + rowH),
                                      IM_COL32(52, 58, 74, 255));
                std::string nm = row.name;
                if (nm.size() > 11)
                    nm.resize(11);
                dl->AddText(ImVec2(r0.x + 4.f, ry + 2.f),
                            isSel ? colAccent : colText, nm.c_str());
                dl->AddLine(ImVec2(r0.x + labelW, ry + rowH),
                            ImVec2(r0.x + availW, ry + rowH), IM_COL32(44, 48, 58, 255),
                            1.f);
                auto diamond = [&](float cx, float cy2, ImU32 col, float rad) {
                    dl->AddQuadFilled(ImVec2(cx, cy2 - rad), ImVec2(cx + rad, cy2),
                                      ImVec2(cx, cy2 + rad), ImVec2(cx - rad, cy2), col);
                };
                if (row.boneIdx < 0) {
                    for (const auto& bk : clip.body) {
                        const float cx = timeToX(bk.t);
                        if (cx < r0.x + labelW || cx > r0.x + availW)
                            continue;
                        diamond(cx, ry + rowH * 0.5f, IM_COL32(150, 190, 255, 255), 4.5f);
                    }
                } else if (row.track) {
                    for (const auto& k : row.track->keys) {
                        const float cx = timeToX(k.t);
                        if (cx < r0.x + labelW || cx > r0.x + availW)
                            continue;
                        diamond(cx, ry + rowH * 0.5f, colKey, 4.5f);
                    }
                }
            }
            // playhead
            {
                const float px = timeToX(m_studio.time);
                if (px >= r0.x + labelW - 2.f && px <= r0.x + availW + 2.f) {
                    dl->AddLine(ImVec2(px, r0.y + rulerH),
                                ImVec2(px, r0.y + canvasH), colAccent, 1.6f);
                    dl->AddTriangleFilled(ImVec2(px - 5.f, r0.y),
                                          ImVec2(px + 5.f, r0.y), ImVec2(px, r0.y + 8.f),
                                          colAccent);
                }
            }
            // ---- interaction -------------------------------------------
            const ImVec2 mp = ImGui::GetIO().MousePos;
            auto keyCount = [&](const TlRow& row) {
                return row.boneIdx < 0 ? int(clip.body.size())
                                       : int(row.track ? row.track->keys.size() : 0);
            };
            auto keyTimeAt = [&](const TlRow& row, int ki) {
                return row.boneIdx < 0 ? clip.body[size_t(ki)].t
                                      : row.track->keys[size_t(ki)].t;
            };
            auto hitDiamond = [&](int& outBoneId, int& outKeyIdx) {
                outBoneId = -1;
                outKeyIdx = -1;
                for (size_t ri = 0; ri < rows.size(); ++ri) {
                    const TlRow& row = rows[ri];
                    const float cy2 = rowsY0 + float(ri) * rowH + rowH * 0.5f;
                    if (std::abs(mp.y - cy2) > rowH * 0.6f)
                        continue;
                    const int nk = keyCount(row);
                    for (int ki = 0; ki < nk; ++ki) {
                        const float cx = timeToX(keyTimeAt(row, ki));
                        if (std::abs(mp.x - cx) <= 8.f) {
                            outBoneId = int(row.boneId); // 0 = body row
                            outKeyIdx = ki;
                            return true;
                        }
                    }
                }
                return false;
            };
            auto findTrack = [&](uint32_t bid) {
                for (auto& tr : editClipTl->tracks)
                    if (tr.boneId == bid)
                        return &tr;
                return (vf::voxel::BoneTrack*)nullptr;
            };
            if (tlHovered) {
                const float wheel = ImGui::GetIO().MouseWheel;
                if (wheel != 0.f) {
                    const float anchor = std::clamp(xToTime(mp.x), tlT0, tlT1);
                    const float span = tlT1 - tlT0;
                    float ns = span * (wheel > 0.f ? 0.75f : 1.33f);
                    ns = std::clamp(ns, frameStep * 8.f,
                                    std::max(clip.length * 4.f, frameStep * 8.f));
                    const float frac = span > 0.f ? (anchor - tlT0) / span : 0.5f;
                    tlT0 = anchor - frac * ns;
                    tlT1 = tlT0 + ns;
                }
                int hitBone = -1, hitKey = -1;
                if (ImGui::IsMouseClicked(0)) {
                    if (hitDiamond(hitBone, hitKey)) {
                        if (hitBone > 0) {
                            for (size_t bi = 0; bi < b.rig.bones.size(); ++bi)
                                if (int(b.rig.bones[bi].id) == hitBone) {
                                    m_studio.selectedBone = int(bi);
                                    break;
                                }
                        }
                        dragBoneId = hitBone;
                        dragKey = hitKey;
                        const float kt = hitBone == 0
                                             ? editClipTl->body[size_t(hitKey)].t
                                             : findTrack(uint32_t(hitBone))
                                                   ->keys[size_t(hitKey)]
                                                   .t;
                        dragOff = kt - xToTime(mp.x);
                        seekTo(kt);
                    } else {
                        seekTo(xToTime(mp.x));
                        if (mp.y >= rowsY0) {
                            const int ri = int((mp.y - rowsY0) / rowH);
                            if (ri >= 0 && ri < int(rows.size()) &&
                                rows[size_t(ri)].boneIdx >= 0)
                                m_studio.selectedBone = rows[size_t(ri)].boneIdx;
                        }
                    }
                }
                if (ImGui::IsMouseDoubleClicked(0) && mp.y >= rowsY0) {
                    const int ri = int((mp.y - rowsY0) / rowH);
                    if (ri >= 0 && ri < int(rows.size()) &&
                        rows[size_t(ri)].boneIdx >= 0) {
                        const float t = std::clamp(
                            std::round(xToTime(mp.x) / frameStep) * frameStep, 0.f,
                            clip.length);
                        m_studio.selectedBone = rows[size_t(ri)].boneIdx;
                        seekTo(t);
                        studioKeyAt(*editClipTl, rows[size_t(ri)].boneId, t);
                        refreshPose();
                    }
                }
                if (ImGui::IsMouseClicked(1) && hitDiamond(hitBone, hitKey)) {
                    popBoneId = hitBone;
                    popKey = hitKey;
                    ImGui::OpenPopup("##keyctx");
                }
            }
            if (dragKey >= 0 && tlActive && ImGui::IsMouseDragging(0)) {
                float nt = xToTime(mp.x) + dragOff;
                nt = std::clamp(std::round(nt / frameStep) * frameStep, 0.f,
                                clip.length);
                // Clamp BETWEEN the neighbours for the whole drag: the key
                // order (and therefore dragKey) stays valid, instead of
                // sorting mid-drag and retiming whichever key lands in the
                // slot. The release below sorts once as a belt-and-braces.
                float lo = 0.f, hi = clip.length;
                if (dragBoneId == 0) {
                    if (dragKey > 0)
                        lo = editClipTl->body[size_t(dragKey - 1)].t;
                    if (dragKey + 1 < int(editClipTl->body.size()))
                        hi = editClipTl->body[size_t(dragKey + 1)].t;
                    auto& bk = editClipTl->body[size_t(dragKey)];
                    bk.t = std::clamp(nt, lo, hi);
                } else if (auto* tr = findTrack(uint32_t(dragBoneId))) {
                    if (dragKey > 0)
                        lo = tr->keys[size_t(dragKey - 1)].t;
                    if (dragKey + 1 < int(tr->keys.size()))
                        hi = tr->keys[size_t(dragKey + 1)].t;
                    tr->keys[size_t(dragKey)].t = std::clamp(nt, lo, hi);
                }
                seekTo(nt);
            }
            if (dragKey >= 0 && ImGui::IsMouseReleased(0)) {
                if (dragBoneId == 0) {
                    std::sort(editClipTl->body.begin(), editClipTl->body.end(),
                              [](const vf::voxel::BodyKey& a,
                                 const vf::voxel::BodyKey& b2) { return a.t < b2.t; });
                } else if (auto* tr = findTrack(uint32_t(dragBoneId))) {
                    std::sort(tr->keys.begin(), tr->keys.end(),
                              [](const vf::voxel::BoneKey& a,
                                 const vf::voxel::BoneKey& b2) { return a.t < b2.t; });
                }
                dragKey = -1;
                refreshPose();
            }
            if (ImGui::BeginPopup("##keyctx")) {
                vf::voxel::BoneKey* pk = nullptr;
                vf::voxel::BodyKey* pb = nullptr;
                if (popBoneId == 0) {
                    if (popKey >= 0 && popKey < int(editClipTl->body.size()))
                        pb = &editClipTl->body[size_t(popKey)];
                } else if (auto* tr = findTrack(uint32_t(popBoneId))) {
                    if (popKey >= 0 && popKey < int(tr->keys.size()))
                        pk = &tr->keys[size_t(popKey)];
                }
                if (pk) {
                    int ease = int(pk->ease);
                    const char* kEase[] = { "Step", "Linear", "Smooth" };
                    if (ImGui::Combo("Ease out", &ease, kEase, 3)) {
                        pk->ease = vf::voxel::ClipEase(ease);
                        refreshPose();
                    }
                    if (ImGui::Button("Delete key")) {
                        auto* tr = findTrack(uint32_t(popBoneId));
                        tr->keys.erase(tr->keys.begin() + popKey);
                        refreshPose();
                        ImGui::CloseCurrentPopup();
                    }
                } else if (pb) {
                    if (ImGui::Button("Delete body key")) {
                        editClipTl->body.erase(editClipTl->body.begin() + popKey);
                        refreshPose();
                        ImGui::CloseCurrentPopup();
                    }
                } else {
                    ImGui::TextDisabled("Key gone");
                }
                ImGui::EndPopup();
            }
        }
        ImGui::SliderFloat("Speed", &m_studio.speed, 0.1f, 3.f, "%.2f x");
        if (ImGui::IsItemEdited())
            b.clipSpeed = m_studio.speed;

        ImGui::Text("Clock: %s  Stride: %.2f m  Blend: %.2f s",
                    clip.clock == vf::voxel::ClipClock::Distance ? "distance" : "time",
                    clip.stride, clip.blendIn);
        if (m_studio.pinned)
            ImGui::TextDisabled("Pinned at %s (--anim-time)",
                                timecode(m_studio.time).c_str());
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
            int keyCount = 0;
            if (target->clip)
                for (const auto& tr : target->clip->tracks)
                    if (tr.boneId == rig.bones[size_t(i)].id)
                        keyCount = int(tr.keys.size());
            if (keyCount > 0)
                std::snprintf(label, sizeof(label), "%*s%s (id %u, %s, %d keys)",
                              depth * 2, "", rig.bones[size_t(i)].name.c_str(),
                              rig.bones[size_t(i)].id,
                              vf::voxel::boneRoleName(rig.bones[size_t(i)].role),
                              keyCount);
            else
                std::snprintf(label, sizeof(label), "%*s%s (id %u, %s)", depth * 2, "",
                              rig.bones[size_t(i)].name.c_str(),
                              rig.bones[size_t(i)].id,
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
                    ImGui::Text("Key at %s (frame %d)",
                                timecode(key->t).c_str(),
                                int(std::lround(key->t / step)));
                } else if (haveCurve) {
                    ImGui::Text("Interpolated at %s (no key here)",
                                timecode(tq).c_str());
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
                    }
                    ImGui::TextDisabled("Shapes the blend from this key to the next.");
                }
                if (track) {
                    // The neighbouring keys, so a curve can be read without
                    // hunting for it in the timeline.
                    std::string times;
                    for (const auto& k : track->keys)
                        times += (times.empty() ? "" : " ") + timecode(k.t);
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
