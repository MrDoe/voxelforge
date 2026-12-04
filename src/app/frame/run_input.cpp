// Per-frame input: the chat capture latch, the camera update, voxel picking,
// the brush stamp, and the rotate trackball / move axis drags. This is the slice
// that decides what the user is pointing at; what it writes is picked up later
// by the preview tint (run_brush_preview.cpp) and drawn by scene_overlays.cpp,
// which must agree with it about screen geometry.
#include "app/app.hpp"

#include "app/frame/frame.hpp"
#include "app/ui/gizmo_math.hpp"
#include "app/ui/ui_primitives.hpp"
#include "app/world/store_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <imgui.h>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

// Camera first: picking, gizmo hit-testing and rendering must all use the same
// pose, otherwise the visible ring trails a moving camera by one frame.
//
// The text-field gate is a MUST-NOT-MOVE, not a "don't touch the keyboard":
// WASD/QE strafe, the RMB look drag and the whole flight path live inside
// Camera::update, so skipping the call freezes the view while the user types a
// layer name or a mesh path. The mouse delta is drained so the first RMB-drag
// after leaving the field does not yank the view by however far the cursor
// travelled while the camera was frozen. This replaces the chat-only gate,
// which left every other InputText (mesh path, layer filter, sun time) flying
// the camera while the user typed into them.
bool App::updateCamera(float dt)
{
    // One flag, one reading. textFieldOwnsKeyboard() covers the chat box as
    // well as every other field, so there is no second condition to keep in
    // sync (the chat's own m_inputFocused flag also stays stale true if the AI
    // section is left, which would freeze the camera for the rest of the run).
    const bool textCaptures = textFieldOwnsKeyboard();
    // One-shot per transition. "A text field owns the keyboard" is otherwise an
    // invisible state, and a gate that silently stops firing - or never
    // releases - is precisely the failure this line exists to expose. It is a
    // member of the frame, not of the flag, so it prints twice at most per
    // focus/unfocus cycle however long the user types.
    {
        static bool wasFocused = false;
        if (textCaptures != wasFocused) {
            wasFocused = textCaptures;
            spdlog::info("keyboard -> {}",
                         textCaptures ? "text field (input frozen)" : "app");
        }
    }
    // A/D/S are also brush-mode shortcuts while the brush is armed, but they
    // remain camera keys: movement is never taken away. The two uses do not
    // conflict because the mode keys are edge-triggered (one action per press)
    // while flying is level-triggered (continuous while held), so holding A to
    // strafe selects Add once and then just strafes.
    if (textCaptures) {
        // block camera move while typing; consume mouse delta to avoid jump
        double _dx, _dy;
        m_window.getMouseDelta(_dx, _dy);
    } else {
        // The world editor flies FREELY: no collision, no terrain eject, so a
        // closed door can never keep the user out of an interior. Opt in to
        // the sphere sweep (`VF_NO_COLLIDE=0`) for an inspection A/B; when it
        // is on, resolve the DELTA (not the result) so look/roll stays out of
        // it and a blocked diagonal glides along the wall.
        const glm::vec3 before = m_camera.pos;
        m_camera.update(m_window, dt);
        if (m_cameraCollision)
            m_camera.pos =
                resolveCameraMove(before, m_camera.pos - before);
    }
    return textCaptures;
}

// While a text field owns the keyboard, everything below must be inert:
// picking would spend a ray/trace on a frame the user is typing through, the
// click that leaves the field must NOT also carve a voxel, rotate an object or
// drag a trackball ring, and a camera that keeps turning would fight the text
// caret the user is trying to place. Only the button latches are kept current,
// so the frame the user leaves the field gets a clean edge rather than a
// phantom one. The brush preview deliberately survives: it follows
// m_latchedHover, which this path leaves alone, so the tint stays on screen
// while a field is typed into (the same reason resizing the brush from the
// sidebar does not blink it out).
void App::drainInputWhileTextFocused()
{
    GLFWwindow* hw = m_window.handle();
    const bool lmb =
        glfwGetMouseButton(hw, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    m_lmbWasDown = lmb;
    m_ctrlWasDown = glfwGetKey(hw, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
                    glfwGetKey(hw, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
    m_hoverHit.hit = false;
}

// Picking, the brush stamp, and the two gizmo drags. The whole block is one
// scope in the original frame body and the inner scopes interlock (a ring hit
// is tested before ImGui capture, and the sidebar grip yields to both), so it
// is moved as a unit rather than split further.
vf::voxel::PickHit App::pickAtWindowPos(double mx, double my)
{
    // THE pick, in one place, so that what a test measures and what the
    // pointer does are the same code: the screen->ray conversion, the
    // world's store march and the micro objects' march, and the rule that
    // the NEARER of the two hits wins.
    //
    // It used to live inline in processInput, which meant a test could only
    // measure the micro half of it (pickMicroObjects) and the other half -
    // the screen->ray conversion and the competition - went unmeasured.
    ImGuiIO& pickIo = ImGui::GetIO();
    glm::ivec2 fb = m_window.framebufferSize();
    // GLFW cursor coordinates are logical window pixels, while
    // framebufferSize() is physical pixels. Use ImGui's logical space
    // for picking so high-DPI activation clicks hit the same object as
    // the trackball rings.
    const ImVec2 pickDisplay = pickIo.DisplaySize;
    if (pickDisplay.x > 0.f && pickDisplay.y > 0.f)
        fb = glm::ivec2(int(pickDisplay.x), int(pickDisplay.y));
    const float tanHalf = tanHalfFov60();
    const float aspect = float(fb.x) / float(fb.y);
    const glm::vec3 rd =
        vf::voxel::screenRayDir(mx, my, fb.x, fb.y, tanHalf, aspect,
                                 m_camera.forward(), m_camera.right(), m_camera.up());
    vf::voxel::PickHit hit = vf::voxel::rayPickStore(m_layers.store(),
                                                      m_camera.pos, rd);
    // A MICRO object is not in the world's store (it is a separate SVO
    // world on its own fine lattice), so the store's march never sees
    // it and the pointer would pass straight through a micro object.
    // March the micro fields too and keep the nearer hit.
    const MicroObjectPick mp = pickMicroObjects(m_microOccluders, m_camera.pos, rd);
    if (mp.hit && (!hit.hit || mp.dist < hit.dist)) {
        hit.hit = true;
        hit.pos = mp.pos;
        hit.normal = mp.normal;
        hit.dist = mp.dist;
        hit.object = true;
        hit.layer = 0;      // no world owner id
        // The voxel field is a WORLD-lattice coordinate: the brush, the
        // box selection and describeSurfelsAt all index the world with it.
        // A micro object lives on its OWN lattice, so its cell index would
        // send every one of them to the wrong place (and the chunk
        // arithmetic with it, to the wrong chunk). Use the world cell under
        // the hit.
        hit.voxel = vf::voxel::worldToVoxel(mp.pos);
        hit.microFile = mp.file;
    }
    return hit;
}

void App::processInput(bool textCaptures, bool rotateLiveTest)
{
    // A text field owns the keyboard. Drain the buttons, touch nothing else:
    // the latched preview keeps the tint alive, and the click that is about to
    // leave the field is spent on the field, not on the world behind it.
    if (textCaptures) {
        drainInputWhileTextFocused();
        return;
    }
    // Voxel picking: Ctrl+LMB
    {
        ImGuiIO& pickIo = ImGui::GetIO();
        bool ctrl = glfwGetKey(m_window.handle(), GLFW_KEY_LEFT_CONTROL)==GLFW_PRESS ||
                    glfwGetKey(m_window.handle(), GLFW_KEY_RIGHT_CONTROL)==GLFW_PRESS;
        double mx=0,my=0;
        glfwGetCursorPos(m_window.handle(), &mx, &my);
        // A TEST-ONLY pointer override: the headless hooks drive the REAL
        // input path (the gates and the selection) without a mouse. See
        // App::m_testPointer.
        const bool testPointer = m_testPointer.valid;
        if (testPointer) {
            ctrl = m_testPointer.ctrl;
            mx = m_testPointer.x;
            my = m_testPointer.y;
        }
        glm::ivec2 fb = m_window.framebufferSize();
        // GLFW cursor coordinates are logical window pixels, while
        // framebufferSize() is physical pixels. Use ImGui's logical space
        // for picking so high-DPI activation clicks hit the same object as
        // the trackball rings.
        const ImVec2 pickDisplay = pickIo.DisplaySize;
        if (pickDisplay.x > 0.f && pickDisplay.y > 0.f)
            fb = glm::ivec2(int(pickDisplay.x), int(pickDisplay.y));
        const float pickSidebarW = m_sidebarCollapsed
            ? std::min(kRailW, pickDisplay.x)
            : sidebarWidthFor(m_sidebarWidth, pickDisplay.x);
        const bool overSidebarResize =
            !m_sidebarCollapsed && overSidebarResizeGrip(
                pickIo, pickSidebarW, pickDisplay.y);
        const bool sidebarResizeCapturesMouse =
            overSidebarResize || m_sidebarResizing;
        bool wantMouse = pickIo.WantCaptureMouse ||
                        sidebarResizeCapturesMouse;
        bool lmb = glfwGetMouseButton(m_window.handle(), GLFW_MOUSE_BUTTON_LEFT)==GLFW_PRESS;
        if (testPointer)
            lmb = m_testPointer.lmb;
        bool shift = glfwGetKey(m_window.handle(), GLFW_KEY_LEFT_SHIFT)==GLFW_PRESS ||
                     glfwGetKey(m_window.handle(), GLFW_KEY_RIGHT_SHIFT)==GLFW_PRESS;
        // hover while Ctrl held (anchor pick) OR while the edit tool is active
        // (so an LMB click can stamp a carve/add at the pointed surface)
        bool computeHover = (ctrl || m_editActive) && !wantMouse && fb.x>0 && fb.y>0;
        if (computeHover) {
            m_hoverHit = pickAtWindowPos(mx, my);
            // A real pick - hit OR miss - supersedes the latch: it is the
            // pointer's current opinion about the scene. m_latchedHover.hit is
            // the single source of truth for "is there a latched preview";
            // a separate bool would only be a second thing to keep in sync.
            m_latchedHover = m_hoverHit;
        } else {
            m_hoverHit.hit = false;
            // The pointer is over the UI (a sidebar slider, the rail, the
            // resize grip), not off the world: keep the last scene pick so the
            // brush preview stays on screen while the brush is resized. Any
            // other reason for not picking - the pointer left the window, the
            // target collapsed, the tool disarmed - drops the latch, so the
            // preview cannot outlive the interaction that justified it.
            if (!wantMouse)
                m_latchedHover.hit = false;
        }
        // forgiving trigger: fire on whichever edge arrives second, so a
        // few ms between LMB-down and Ctrl-down still picks
        bool lmbEdge = lmb && !m_lmbWasDown;
        bool ctrlEdge = ctrl && !m_ctrlWasDown;
        m_lmbWasDown = lmb;
        m_ctrlWasDown = ctrl;
        bool justPressed =
            ((lmbEdge && ctrl) || (ctrlEdge && lmb)) && !wantMouse;
        if (justPressed && m_hoverHit.hit) {
            m_selectedHit = m_hoverHit;
            m_hasSelection = true;
            const std::string pickedLayer = rotateTargetLayer(m_selectedHit);
            if (!pickedLayer.empty())
                m_selectedLayer = pickedLayer;
            // A MICRO hit's voxel is on the object's OWN fine lattice, so the
            // world position must come from the hit, not from voxelCenter()
            // (which would place a 5 mm cell on the 10 cm world lattice).
            const glm::vec3 w = m_selectedHit.microFile.empty()
                                    ? vf::voxel::voxelCenter(m_selectedHit.voxel)
                                    : m_selectedHit.pos;
            spdlog::info("pick selected {} {} {} world {:.2f} {:.2f} {:.2f} mat {} layer {}",
                m_selectedHit.voxel.x, m_selectedHit.voxel.y, m_selectedHit.voxel.z,
                w.x,w.y,w.z, int(m_selectedHit.mat),
                pickedLayer.empty() ? "<terrain/unowned>" : pickedLayer);
            // Identify the splats at the picked cell. A splat whose disk does
            // not reach any neighbour is the "floating in space" case; the
            // report prints its stable id so it can be named.
            describeSurfelsAt(m_selectedHit.voxel);
        }
        if (testPointer) {
            // The gates that decide whether a pick happens AT ALL, reported
            // for the injected pointer: a selection that does not happen must
            // say which gate refused it.
            spdlog::info("test pointer ({:.0f},{:.0f}) ctrl={} lmb={} "
                         "wantMouse={} textCaptures={} editActive={} "
                         "hoverHit={} picked='{}' selected='{}' "
                         "rotateLayer='{}' gizmo={}",
                         mx, my, int(ctrl), int(lmb), int(wantMouse),
                         int(textCaptures), int(m_editActive),
                         int(m_hoverHit.hit),
                         rotateTargetLayer(m_hoverHit),
                         m_hasSelection ? rotateTargetLayer(m_selectedHit)
                                         : std::string("<none>"),
                         m_rotateLayer, int(m_gizmoValid));
            if (m_editBrush == EditBrush::Move)
                spdlog::info("test move: layer='{}' moving={} axis={} "
                             "delta=({:+.3f},{:+.3f},{:+.3f}) staged={} "
                             "gizmoCentre=({:.1f},{:.1f}) gizmoR={:.1f} "
                             "dragged={}",
                             m_moveLayer, int(m_moving), int(m_moveAxis),
                             double(m_moveDelta.x), double(m_moveDelta.y),
                             double(m_moveDelta.z), int(m_moveStaged),
                             double(m_gizmoCentre.x), double(m_gizmoCentre.y),
                             double(m_gizmoRadius), int(m_dragging));
        }
        // Bounding-box selection: Shift+LMB drag defines the box corner to
        // corner as an inclusive lattice AABB - the pressed cell is the
        // anchor, the cell under the cursor is the opposite corner. It uses
        // the same hover pick the brush does, so the box lands on real cells
        // with no plane maths. The stamp path below is Shift-gated, so one
        // gesture can never both select and edit.
        const bool boxGesture = (m_editActive || ctrl) && !wantMouse &&
                                fb.x > 0 && fb.y > 0;
        if (boxGesture && shift && lmbEdge && m_hoverHit.hit)
            beginBoxSelection(m_hoverHit.voxel);
        if (m_boxDragging) {
            if (m_hoverHit.hit)
                updateBoxSelection(m_hoverHit.voxel);
            if (!lmb)
                endBoxSelection(); // release commits + reports the contents
        }
        // Edit tool: plain LMB stamps at the hover point. With "Live patch"
        // on, holding LMB keeps painting (stamp spacing = a quarter brush
        // diameter) so the result appears while drawing; the stroke is
        // saved asynchronously on release. Shift is the box-selection gesture
        // above and never stamps.
        // The studio has NO world store (it never loads world layers), so a
        // stamp there would index chunks that do not exist; the studio's own
        // panel is the only place an edit can originate. Gate it out here
        // rather than relying on the hover pick never landing on a world cell.
        const bool editLmb = lmb && !ctrl && !shift && !wantMouse && m_editActive &&
                             !m_studio.active &&
                             m_editBrush != EditBrush::Rotate &&
                             m_editBrush != EditBrush::Move;
        bool doStamp = lmbEdge && editLmb;
        if (editLmb && m_hoverHit.hit) {
            // at most one stamp per voxel crossing: a per-voxel brush that
            // re-stamped every 0.08 m would redo the same cell 1.25x
            const float spacing =
                std::max(vf::voxel::VOXEL, m_editDiameter * 0.25f);
            if (!m_hasStamp ||
                glm::distance(vf::voxel::voxelCenter(m_hoverHit.voxel),
                              vf::voxel::voxelCenter(m_lastStampVoxel)) >= spacing) {
                // ...and a click is ONE edit. Suppress (a) the cell the
                // last Add wrote - the stack - and (b) a candidate the
                // pointer has not travelled to since the last stamp, which
                // is jitter. A drag does neither, so it keeps painting.
                const ImVec2 mp = ImGui::GetIO().MousePos;
                const float travel = std::hypot(mp.x - m_lastStampMouse.x,
                                                mp.y - m_lastStampMouse.y);
                const bool stack = m_hoverHit.voxel == m_lastStampWroteCell;
                if (!m_hasStamp || (!stack && travel >= kDragTravelPx))
                    doStamp = true;
            }
        }
        if (doStamp && m_hoverHit.hit) {
            m_lastStampVoxel = m_hoverHit.voxel;
            {
                const ImVec2 mp = ImGui::GetIO().MousePos;
                m_lastStampMouse = glm::vec2(mp.x, mp.y);
            }
            m_hasStamp = true;
            m_dragging = editLmb;
            applyEditLive();
        }
        // Trackball workflow: one plain click on an owned object activates
        // it and shows bounds-sized rings. A later press on the yaw,
        // pitch, or roll ring starts the live drag; release stages it and
        // leaves the same object active for another adjustment or Apply.
        const glm::vec2 inputMouse{float(mx), float(my)};
        const bool overTrackball = !sidebarResizeCapturesMouse &&
            m_gizmoValid &&
            trackballHandleAt(inputMouse, m_gizmoCentre, m_gizmoRadius) !=
                TrackballHandle::None;
        MoveAxis hoveredMoveAxis = MoveAxis::None;
        if (!sidebarResizeCapturesMouse && m_gizmoValid && m_editActive &&
            m_editBrush == EditBrush::Move && !m_moveLayer.empty()) {
            const vf::voxel::WorldAABB moveBox = layerBounds(m_moveLayer);
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            const glm::ivec2 fb(static_cast<int>(display.x),
                                static_cast<int>(display.y));
            const float fov = tanf(glm::radians(60.0f) * 0.5f);
            hoveredMoveAxis = moveAxisHandleAt(
                inputMouse, 0.5f * (moveBox.lo + moveBox.hi), m_camera,
                fov, fb, m_gizmoRadius);
        }
        const bool overMoveHandle = hoveredMoveAxis != MoveAxis::None;
        const bool rotateMode = m_editActive && !ctrl &&
                                (!wantMouse || overTrackball) &&
                                m_editBrush == EditBrush::Rotate &&
                                !m_rotationPreviewPending;
        const bool rotLmb = lmb && rotateMode;
        if (!rotLmb && !m_rotating && !m_rotationPreviewPending &&
            !m_rotationStaged && !m_moveStaged && !m_moving) {
            m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
            clearMicroRotatePreview();
        }
        // m_rotateLayer is activation state, not button state: keep it
        // while Rotate remains selected, including after mouse-up/reload.
        if (m_editBrush != EditBrush::Rotate &&
            !m_rotationPreviewPending) {
            if (m_rotating) {
                m_rotating = false;
                m_rotateHandle = TrackballHandle::None;
                m_rotateLastMouse = {};
                m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
            }
            // A staged pose survives a temporary mode switch so the
            // explicit Apply/Cancel controls remain meaningful. It is
            // cleared only by Apply, Cancel, or target loss.
            if (!m_rotationStaged) {
                if (!m_rotateLayer.empty() || m_previewLightsShifted) {
                    m_rotateLayer.clear();
                    m_rotateHandle = TrackballHandle::None;
                    m_rotateLastMouse = {};
                    m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
                    // The drag-pushed geometry preview is gone with the
                    // target: restore the base light set to splat (no-op
                    // when the overlay was never pushed).
                    refreshPreviewLights();
                }
            }
        }
        if (m_editBrush != EditBrush::Move && !m_moveStaged) {
            if (m_moving)
                cancelMove();
            m_moveLayer.clear();
        }

        // ---- the STUDIO's BONE GIZMO ------------------------------------
        // Dragging a ring rotates the SELECTED bone about that axis and STORES
        // the result as a keyframe at the playhead. It is deliberately the same
        // drag law as the object trackball (120 degrees across a radius), and
        // it edits the clip's Euler key directly - the value
        // `MicroClip::sample` hands to `composeBones` - so the pose on screen
        // is the pose stored, with no separate preview transform to drift.
        if (m_studio.active) {
            BoneGizmo giz;
            const bool haveGizmo = studioBoneGizmo(giz);
            if (lmbEdge && haveGizmo && m_studio.gizmoDragBone < 0 && !wantMouse) {
                // The CENTRE DOT translates the bone; the RINGS rotate it -
                // the same vocabulary the object gizmos use. Centre first, so
                // a joint inside a ring is still grabbable.
                if (studioBoneCentreAt(giz, inputMouse)) {
                    studioBeginBoneTranslate(m_studio.selectedBone, giz,
                                             inputMouse);
                } else {
                    // Point-to-PROJECTED-POLYLINE, so the ring that is grabbed
                    // is the ring that was drawn, at any bone orientation.
                    const int axis = studioBoneRingAt(giz, inputMouse);
                    if (axis >= 0)
                        studioBeginBoneDrag(m_studio.selectedBone, axis, giz,
                                            inputMouse);
                }
            }
            if (m_studio.gizmoDragBone >= 0) {
                // A rotation tracks the pointer's ANGLE in the grabbed ring's
                // plane; a translation slides the joint in the camera plane.
                if (m_studio.gizmoTranslating)
                    studioApplyBoneTranslate(inputMouse);
                else
                    studioApplyBoneDrag(inputMouse);
                if (!lmb) {
                    spdlog::info("studio: bone drag ended (t={:.3f})", m_studio.time);
                    m_studio.gizmoDragBone = -1;
                    m_studio.gizmoDragAxis = -1;
                    m_studio.gizmoTranslating = false;
                    m_studio.gizmoRadiusPx = 0.f;
                }
            }
        }

        // Ring input takes precedence over the object ray pick: clicking
        // a ring must rotate the already activated object, even when the
        // ring lies over another surface in screen space.
        if (rotLmb && lmbEdge && !m_rotating && m_gizmoValid) {
            m_rotateHandle = trackballHandleAt(
                inputMouse, m_gizmoCentre, m_gizmoRadius);
            if (m_rotateHandle != TrackballHandle::None) {
                m_rotating = true;
                m_rotateLastMouse = inputMouse;
                if (!m_rotationStaged)
                    m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
                m_taaFirstFrame = true;
                if (getenv("VF_TRACE"))
                    spdlog::info("trackball input: ring={} centre=({:.1f},{:.1f}) radius={:.1f}",
                                 int(m_rotateHandle), m_gizmoCentre.x,
                                 m_gizmoCentre.y, m_gizmoRadius);
            }
        }

        // A plain click activates exactly the object under the cursor.
        // It does not start rotation, so selecting and manipulating are
        // separate, discoverable actions.
        if (rotLmb && lmbEdge && !m_rotating && m_hoverHit.hit) {
            const std::string picked = rotateTargetLayer(m_hoverHit);
            // A MICRO object has no world owner id (it is a separate SVO
            // world), so the id test would refuse it - and the pointer would
            // then pass straight over the object with nothing selected. The
            // pick already says what was hit, so the gate is "is this a
            // layer the app can select".
            if (!picked.empty() &&
                (m_layers.layerId(picked) != 0 || isMicroLayer(picked))) {
                if (m_rotationStaged && m_rotateLayer != picked) {
                    spdlog::warn("rotate: apply or cancel the staged pose before selecting another object");
                } else {
                    m_rotateLayer = picked;
                    m_selectedLayer = picked;
                    m_selectedHit = m_hoverHit;
                    m_hasSelection = true;
                    m_rotating = false;
                    m_rotateHandle = TrackballHandle::None;
                    if (!m_rotationStaged)
                        m_rotateDy = m_rotateDx = m_rotateDz = 0.f;
                    m_taaFirstFrame = true;
                    spdlog::info("rotate: activated {}", m_rotateLayer);
                }
            }
        }

        if (m_rotating && !rotateLiveTest) {
            const glm::vec2 delta = inputMouse - m_rotateLastMouse;
            m_rotateLastMouse = inputMouse;
            const float degreesPerPixel =
                120.f / (glm::pi<float>() * std::max(m_rotateRadius, 48.f));
            float localAngle = 0.0f;
            vf::voxel::worldfile::PlacementAxis localAxis =
                vf::voxel::worldfile::PlacementAxis::Y;
            switch (m_rotateHandle) {
            case TrackballHandle::Yaw:
                localAxis = vf::voxel::worldfile::PlacementAxis::Y;
                localAngle = delta.x * degreesPerPixel;
                break;
            case TrackballHandle::Pitch:
                localAxis = vf::voxel::worldfile::PlacementAxis::X;
                localAngle = -delta.y * degreesPerPixel;
                break;
            case TrackballHandle::Roll:
                localAxis = vf::voxel::worldfile::PlacementAxis::Z;
                localAngle = delta.x * degreesPerPixel;
                break;
            case TrackballHandle::None:
                m_rotating = false;
                break;
            }

            if (m_rotateHandle != TrackballHandle::None) {
                // Compose the drag on the right of the current absolute
                // pose: this is a rotation about the object's own local
                // axis, not a camera/world-axis Euler increment. Convert
                // back to the manifest's Ry*Rx*Rz angles only at the
                // preview/commit boundary.
                const auto layer = std::find_if(
                    m_worldLayers.begin(), m_worldLayers.end(),
                    [&](const vf::voxel::worldfile::WorldLayer& l) {
                        return l.file == m_rotateLayer;
                    });
                glm::vec3 pivot;
                if (layer != m_worldLayers.end() &&
                    layerPivotWorld(m_rotateLayer, pivot)) {
                    const glm::mat3 oldR =
                        vf::voxel::worldfile::placementRotation(
                            layer->rotDeg, layer->rotX, layer->rotZ);
                    const glm::mat3 currentR =
                        vf::voxel::worldfile::placementRotation(
                            layer->rotDeg + m_rotateDy,
                            layer->rotX + m_rotateDx,
                            layer->rotZ + m_rotateDz);
                    const glm::mat3 nextR =
                        vf::voxel::worldfile::rotatePlacementLocal(
                            currentR, localAxis, localAngle);
                    const glm::vec3 nextEuler =
                        vf::voxel::worldfile::placementEuler(nextR);
                    m_rotateDy = nextEuler.x - layer->rotDeg;
                    m_rotateDx = nextEuler.y - layer->rotX;
                    m_rotateDz = nextEuler.z - layer->rotZ;
                    const glm::mat3 R = nextR * glm::transpose(oldR);
                    m_splatPass.setRotatePreview(
                        pivot, R, true, m_layers.layerId(m_rotateLayer));
                    // A MICRO object has no world owner id (it is a separate
                    // SVO world), and the splat pass keys its rotate preview
                    // by exactly that id - so the preview matches nothing and
                    // the object would not move. Its live rotation goes to
                    // the MICRO pass instead, which rotates the rendered
                    // position out of the baked frame. The matrix is the same
                    // one: the OLD pose to the NEW pose, about the same pivot.
                    if (isMicroLayer(m_rotateLayer)) {
                        const int mi = microWorldIndex(m_rotateLayer);
                        if (mi >= 0) {
                            m_microSvoPass.setWorldRotation(size_t(mi), R,
                                                            pivot, true);
                            // The fur rotates with the body it belongs to,
                            // and the OBJECT keeps the pose, so a coat
                            // rebuilt mid-drag does not drop the drag.
                            if (mi < int(m_furIndexOfMicro.size())) {
                                const int fi = m_furIndexOfMicro[size_t(mi)];
                                if (fi >= 0) {
                                    m_furPass.setWorldRotation(size_t(fi), R,
                                                              pivot, true);
                                    m_furObjects[size_t(fi)].rot = R;
                                    m_furObjects[size_t(fi)].pivot = pivot;
                                    m_furObjects[size_t(fi)].rotActive = true;
                                }
                            }
                        }
                    }
                    refreshPreviewLights(); // carried lamps + derived clusters ride the drag
                }
            }
        }
        // Move mode uses the exact picked owner and one explicit world
        // axis. It stages the delta on release; Apply is the only write.
        const bool moveMode = m_editActive && !ctrl &&
                              (!wantMouse || overMoveHandle) &&
                              m_editBrush == EditBrush::Move &&
                              !m_rotationStaged && !m_rotationPreviewPending;
        const bool moveLmb = lmb && moveMode;
        if (!moveMode && m_moving)
            cancelMove();
        if (moveLmb && lmbEdge && !m_moving &&
            (m_hoverHit.hit || overMoveHandle)) {
            const std::string picked = overMoveHandle
                ? m_moveLayer : rotateTargetLayer(m_hoverHit);
            // A MICRO object has no world owner id (it is a separate SVO
            // world), so the id test would refuse it. The pick already says
            // what was hit, so the gate is "is this a movable layer".
            if (!picked.empty() && (m_layers.layerId(picked) != 0 || isMicroLayer(picked))) {
                if (m_moveStaged && m_moveLayer != picked) {
                    spdlog::warn("move: apply or cancel the staged move before selecting another object");
                } else {
                    if (m_moveLayer != picked) {
                        m_moveLayer = picked;
                        m_moveDelta = glm::vec3(0.f);
                        m_moveStaged = false;
                    }
                    if (overMoveHandle)
                        m_moveAxis = hoveredMoveAxis;
                    m_selectedLayer = picked;
                    if (m_hoverHit.hit)
                        m_selectedHit = m_hoverHit;
                    m_hasSelection = true;
                    m_moving = true;
                    m_moveLastMouse = inputMouse;
                    m_taaFirstFrame = true;
                    spdlog::info("move: grabbed {} on axis {}",
                                 m_moveLayer, moveAxisName(m_moveAxis));
                }
            }
        }
        if (m_moving && moveLmb) {
            const glm::vec2 delta = inputMouse - m_moveLastMouse;
            m_moveLastMouse = inputMouse;
            constexpr float metresPerPixel = 0.05f;
            switch (m_moveAxis) {
            case MoveAxis::X: m_moveDelta.x += delta.x * metresPerPixel; break;
            case MoveAxis::Y: m_moveDelta.y -= delta.y * metresPerPixel; break;
            case MoveAxis::Z: m_moveDelta.z += delta.x * metresPerPixel; break;
            case MoveAxis::None: break;
            }
        }
        if (m_editBrush == EditBrush::Move && !m_moveLayer.empty() &&
            (m_moving || m_moveStaged)) {
            if (isMicroLayer(m_moveLayer)) {
                // A MICRO object is not in the merged world, so it has no
                // pivot, no owner id and no surfels to preview - the preview
                // is the micro pass's own per-world offset.
                updateMicroMovePreview();
            } else {
                glm::vec3 pivot;
                if (m_layers.layerPivot(m_moveLayer, pivot)) {
                    m_splatPass.setRotatePreview(
                        pivot, glm::mat3(1.f), m_moveDelta, true,
                        m_layers.layerId(m_moveLayer));
                    refreshPreviewLights(); // carried lamps + derived clusters ride the drag
                }
            }
        }

        if (!lmb) {
            if (m_rotating && !rotateLiveTest) {
                m_rotating = false;
                m_rotateHandle = TrackballHandle::None;
                m_rotateLastMouse = {};
                if (std::abs(m_rotateDy) >= 1e-4f ||
                    std::abs(m_rotateDx) >= 1e-4f ||
                    std::abs(m_rotateDz) >= 1e-4f) {
                    m_rotationStaged = true;
                    spdlog::info("rotate: staged {} (press Apply to persist)", m_rotateLayer);
                } else if (!m_rotationStaged) {
                    m_splatPass.setRotatePreview({}, glm::mat3(1.f), false, 0);
                }
            }
            if (m_moving) {
                m_moving = false;
                m_moveLastMouse = {};
                if (glm::length(m_moveDelta) >= 1e-4f) {
                    m_moveStaged = true;
                    spdlog::info("move: staged {} (press Apply to persist)", m_moveLayer);
                }
                // The staged delta stays VISIBLE until Apply (or Cancel), so
                // the micro preview keeps it - the object must not snap back
                // when the button is released.
                if (isMicroLayer(m_moveLayer))
                    updateMicroMovePreview();
            }
            if (m_hasStamp && m_liveEditor.attached()) {
                // one undo step per stroke (mouse down..up)
                finishStroke();
                queueOverlaySave();
            }
            m_hasStamp = false;
            m_dragging = false;
        }
    }
}

} // namespace app
} // namespace vf
