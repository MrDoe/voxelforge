#pragma once
// Free-standing frame-sync + studio-gizmo types shared across the app
// translation units (split out of app.hpp so touching the App class does
// not rebuild every includer for these).
#include <glm/glm.hpp>

#include <imgui.h>

#include <array>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include <cstdint>

#include "rhi/resources.hpp"
#include "voxel/chunk_store.hpp"
#include "voxel/glb_mesh.hpp"
#include "voxel/live_editor.hpp"
#include "voxel/mesh_voxel.hpp"

#include "render/set_ring.hpp"
#include "rhi/context.hpp"

namespace vf {
namespace app {

constexpr uint32_t kMaxFramesInFlight = 3;
// per-frame descriptor sets (render/set_ring.hpp) must outlast that
static_assert(kMaxFramesInFlight <= vf::SetRing::kSize);

struct FrameSync {
    VkSemaphore imageAvailable = VK_NULL_HANDLE;
    VkFence inFlight = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
};

// GPU timestamp profiling: kProfMarks timestamps per frame slot; the
// consecutive deltas give per-pass GPU ms (geo = splat raster | SVO march,
// post, fx = photorealism chain, taa, tail = blit+UI+transitions). Slot
// results are read right after that slot's fence wait (its submission from
// kMaxFramesInFlight frames ago is then complete) and reset inside the next
// recording of the same slot.
constexpr uint32_t kProfMarks = 6;

// The studio's bone gizmo, in WORLD space. The three rings are the PROJECTED
// CIRCLES of the bone's own axes, not fixed screen ellipses: a screen ellipse
// claims a plane the bone does not have, so which ring "was" X depended on the
// camera rather than on the bone - the first version's rings were misleading
// for exactly that reason.
struct BoneGizmo {
    glm::vec3 centre { 0.f };   // the bone's joint, world (m)
    glm::vec3 axis[3] { glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f, 1.f, 0.f),
                        glm::vec3(0.f, 0.f, 1.f) }; // world dirs of LOCAL X/Y/Z
    float radius = 0.f;         // ring radius, world (m)
    glm::vec2 centrePx { 0.f }; // the joint in viewport (logical) pixels
    float radiusPx = 0.f;       // the ring's screen size, for slop
};


// --- App-nested types, extracted so the App class header stays lean ---

// Pick a MICRO object under a ray. The micro objects are separate SVO
// worlds, so the world's store march cannot see them; without this a
// micro object is invisible to the pointer and cannot be selected.
// Returns the file of the object hit, or an empty string.
struct MicroObjectPick {
    bool hit = false;
    float dist = 0.f;
    glm::vec3 pos { 0.f };
    glm::vec3 normal { 0.f, 1.f, 0.f };
    glm::ivec3 cell { 0 };
    std::string file;
};

// A TEST-ONLY pointer override. The interactive input path (the gates
// that decide whether a pick happens at all, and the selection itself)
// used to be reachable ONLY with a real mouse, which meant it could not
// be tested without taking the user's pointer. This override injects a
// window position and a button state into processInput, so a headless
// run can drive the REAL path.
struct TestPointer {
    bool valid = false;
    double x = 0.0, y = 0.0;
    bool ctrl = false;
    bool lmb = false;
};

// MESH-AS-GROUND-TRUTH: when a micro layer has a meshSource, the field is
// derived from the mesh (deformed via LBS) instead of being pre-baked.
// Stored per micro world (parallel to m_microFields).
struct MicroMeshData {
    std::vector<glm::vec3> restVerts;   // rest-pose vertices (metres, object frame)
    std::vector<glm::vec3> deformedVerts; // scratch buffer
    std::vector<int> skinBone;            // per-vertex bone index (-1 = unskinned)
    std::vector<vf::voxel::MeshTri> tris;           // rest-pose triangles (for voxelization)
    std::string meshPath;
    std::string skinPath;
    bool active = false;                  // true if meshSource is set and loaded
};

// Animation studio state.
// One of the studio's LAMPS (app/world/studio_lamps.cpp): a light from one
// direction. Azimuth 0 is straight ahead of the figure as loaded (+z), positive
// toward its left (+x).
struct StudioLamp {
    bool on = false;
    float azim = 30.f, elev = 30.f; // degrees
    float strength = 1.f;
    glm::vec3 color { 1.f };
};

// The studio's REFERENCE picture (app/world/studio_reference.cpp): a
// photograph to compare the target model against and to project onto its
// mesh. Cameras come from a fit JSON in the form tools/sophia_face/fit.py
// writes:
//   {"cameras": {"front": [az, el, roll, dist, tx, ty, tz, f], ...}}
// az/el/roll in radians, distance in metres, target (tx, ty, tz) in metres and
// focal f in pixels, all in the model's SOURCE frame (x ahead, y left, z up;
// the glTF file stores (x, z, -y)) and for a 864 x 1152 frame.
struct StudioRef {
    std::string image;     // the picture (png / jpg)
    std::string camsFile;  // the camera fit JSON
    std::vector<std::string> camNames; // presets found in camsFile
    std::vector<std::array<float, 8>> cams; // [az, el, roll, dist, tx, ty, tz, f]
    int camIndex = -1;     // the selected preset (-1 = none)
    // How the picture is compared over the render: 0 off, 1 overlay,
    // 2 difference (|render - photo| * diffGain), 3 wipe, 4 match (copy the
    // photo over the G-buffer subject mask after tonemap).
    int mode = 0;
    float alpha = 0.5f;    // overlay opacity
    float wipe = 0.5f;     // wipe split, fraction of the view width
    float diffGain = 1.6f;
    // The picture projected onto the mesh (albedo mix: 0 off, 1 the photo)
    float mix = 0.f;
    // A close-up cut out of the 864 x 1152 frame: frame pixel =
    // picture pixel * cropScale + cropOffset (the photos/dry offsets).
    float cropScale = 1.f;
    glm::vec2 cropOffset { 0.f };
    // Compare only inside this part of the picture (picture pixels
    // x0,y0,x1,y1): a target picture pasted into a wider frame (the studio
    // targets sit in the 864x1152 frame at 96,101) shows the overlay only over
    // its own crop. All zero = the whole picture.
    glm::vec4 region { 0.f };
    // The view camera is the reference camera (locked, with its own lens)
    bool view = false;
    // The PNG the Save button writes (also --anim-ref-out)
    std::string outPath;
    bool saveRequested = false; // interactive save pending (consumed safely)
    bool loadRequested = false; // the picture changed: (re)read it
    int width = 0, height = 0;  // loaded picture size (0 = none)
    // ---- control points (the model-fit pipeline's deform handles) --------
    // Shown in the reference view and dragged with the mouse. Written back to
    // tools/sophia_face/fit.json "points" and views.json "<view>.outline" ONLY
    // by the Save button; project.Warp bends the head onto them at the next
    // Blender build (the files belong to the fitting pipeline).
    bool showPoints = false;
    std::vector<std::string> pointNames; // fit.json "points" keys
    std::vector<glm::vec3> points;       // fit.json "points" (targets, source frame)
    std::vector<glm::vec3> outline;      // views.json outline of the view: (x, y, side)
    int dragKind = 0;                    // 0 none, 1 fit point, 2 outline point
    int dragIndex = -1;
    glm::vec2 dragStartMouse { 0.f };    // offscreen pixels
    glm::vec3 dragStartValue { 0.f };    // the point at drag start
};

struct StudioState {
    bool active = false;
    bool overWorld = false;
    std::string layerFile;
    // THE STUDIO'S TARGET: the index into the micro layers (the same
    // index m_microOccluders / m_microBehaviours / m_microClips use) of
    // the layer the editor animates. Resolved from layerFile in
    // loadMicroObjects().
    //
    // It used to be "index 0" everywhere, and index 0 in the shipped
    // manifest is the VASE - so "--anim-layer micro/alpaca.vxw" framed,
    // drove and displayed the vases while the panel header said
    // "Object: micro/alpaca.vxw". -1 = no target (a typo'd name).
    int targetIndex = -1;
    std::string clipFile;
    bool playing = true;
    float time = 0.f;
    float speed = 1.f;
    // --anim-time: the clip clock is pinned to `time` and does not
    // advance. A shot of the studio is reproducible only when this is
    // on; without it the editor plays live (the behaviour owns the clock).
    bool pinned = false;
    int selectedBone = 0;
    int selectedClip = 0;
    bool showGrid = true;
    bool showSkeleton = false;
    // ---- the STAGE ---------------------------------------------------
    bool showFloor = true;   // a chequered floor under the hooves
    // what the gait is told to do while no clip plays
    enum class Drive { Auto, Stand, Walk, Graze, Run };
    Drive drive = Drive::Walk;
    bool frozen = false;     // time stands still
    int stepFrames = 0;      // ... except for this many frames
    float rate = 1.f;        // slow motion / fast forward
    // THE FOOTFALL RECORD: which hooves are down, over the last seconds.
    // Bit 0 hind left, 1 front left, 2 hind right, 3 front right - a
    // horse's walking order, so a walk draws as a staircase.
    struct Footfall { float t; uint8_t down; };
    std::deque<Footfall> footfalls;
    float footClock = 0.f;
    glm::vec3 camOffset { 0.f };
    glm::vec3 lastCenter { 0.f };
    bool camOffsetSet = false;
    // ---- the BONE GIZMO ---------------------------------------------
    // The selected bone gets three rings at its joint, and dragging one
    // rotates that bone and STORES the result as a keyframe at the
    // playhead. The state lives here because the frame loop owns the
    // pointer while the panel owns the selection.
    int gizmoDragBone = -1;            // the bone being dragged, -1 = idle
    // The dragged bone's STABLE id. The rig can be reloaded mid-drag
    // (Reload rig, a layer edit), and an index alone would then rotate
    // whichever bone landed in that slot.
    uint32_t gizmoDragBoneId = 0;
    // Which of the bone's OWN axes (0 = X, 1 = Y, 2 = Z) the drag grabbed.
    int gizmoDragAxis = -1;
    // The grabbed ring's plane, frozen at the drag's start: the angle is
    // measured in it, so the drag cannot jump when the bone turns under
    // the pointer.
    glm::vec3 gizmoCentre { 0.f };     // the joint, world
    glm::vec3 gizmoPlaneN { 0.f, 1.f, 0.f };
    glm::vec3 gizmoPlaneU { 1.f, 0.f, 0.f };
    glm::vec3 gizmoPlaneV { 0.f, 0.f, 1.f };
    float gizmoLastAngle = 0.f;        // radians, in that plane
    float gizmoRadiusPx = 0.f;         // the ring's screen size (log)
    // TRANSLATION: the joint itself is the drag handle (the centre dot),
    // and the bone slides in the camera plane.
    bool gizmoTranslating = false;
    glm::vec2 gizmoLastMouse { 0.f };
    // ---- the LAMPS --------------------------------------------------
    std::array<StudioLamp, 3> lamps { { { false, 35.f, 25.f, 1.f, { 1.f, 0.96f, 0.92f } },
                                        { false, -45.f, 10.f, 0.4f, { 0.85f, 0.90f, 1.f } },
                                        { false, 150.f, 40.f, 0.6f, { 1.f, 0.90f, 0.80f } } } };
    float ambient = 0.f; // the even light from everywhere
    glm::vec3 ambientColor { 1.f };
    bool lampsChanged = false; // upload them again
    std::string lampsFile;     // read at the start, written by "Save lights"
    bool lampsSun = false;     // that file places the sun too
    float sunElev = 0.f, sunAzim = 0.f;
    // ---- the REFERENCE picture --------------------------------------
    StudioRef ref;
};

// The glTF actors that wear a coat, by micro field index: their cards grow
// from the MESH, not from the field (which is only their game volume).
struct GlbCoat {
    std::shared_ptr<const vf::voxel::GlbActor> actor;
    std::string material;
};

// primary visibility renderer; SVO kept as the pixel reference;
// Dgs = opt-in 3DGS-style weighted-blended OIT transmittance composite.
//   Hybrid = as Dgs, with one-voxel sticks baked as solid voxel faces.
enum class RenderMode { Splats, Svo, Dgs, Hybrid };

// How one-voxel sticks are baked: voxel-face squares (surfels, hybrid),
// long splats along the stick (3DGS), or the old disks (VF_THIN_FACES=0;
// =1 forces the squares).
enum class StickStyle { Disks, Faces, Splats };

// Texture picker gallery thumbnails: one small Vulkan image + ImGui
// descriptor per file in m_texFiles. Rebuilt when the file list changes.
struct TexThumb {
    std::string file;
    vf::Image3D img {};
    ImTextureID id = 0;
};

struct CardThumb { std::string file; vf::Image3D img {}; ImTextureID id = 0; };

// One modal picker serves BOTH gallery pickers (material photo textures
// and foliage cards). Per-material rows now show a single "Choose…"
// button instead of an inline wall of thumbnails.
enum class TexturePickerKind : uint8_t { Texture, Card };

struct AiShot { std::string path; vf::Image3D img {}; ImTextureID id = 0; int w = 0, h = 0; };

// per stroke: the inverse edits, the height-texture rise they need, and
// the refresh margin the stroke itself used. The margin must be replayed
// or the undo re-derives far more geometry than the stroke touched.
struct UndoStep {
    std::vector<vf::voxel::StoreEdit> edits;
    int rise = 2;
    int margin = vf::voxel::LiveEditor::kStampMargin;
};

// layer name -> replacement file and behaviour (broken machines in game mode)
struct MicroOverride {
    std::string file, behaviour;
};

} // namespace app
} // namespace vf
