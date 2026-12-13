#pragma once
// Voxelforge world file (VXW v1) - canonical binary voxel world asset.
//
// Layout (little-endian):
//   Header      64 B  : magic "VXWF", version, meta, counts, CRC32 of payload
//   SVO buffers       : chunkGrid(i32) childBase(u32) payload(u32)
//                       handles(u32) bricks(2 x u32 per voxel:
//                       word0 = r|g<<8|b<<16|sdf<<24,
//                       word1 = a|refl<<8|rough<<16|mat<<24)
//   Voxel records     : 16 B each - explicit surface voxels
//                       pos u16 x3 (grid index on the VOXEL lattice),
//                       rgba u8 x4, reflectivity u8, roughness u8,
//                       materialId u8, reserved u8
//
// Layer files are written by tools/heightmap_gen (the offline bake, run
// explicitly via `ninja -C build world`) or by EditableWorld (ai_edits.vxw).
// Nothing is regenerated automatically; a missing bake makes app/tests exit
// with "run 'ninja -C build world'".
#include <cstdint>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace vf::voxel {


struct WorldFileMeta {
    float worldSize = 0.f;
    float voxelSize = 0.f;
    float waterLevel = 0.f;
    uint32_t gridN = 0;
    uint32_t brickN = 8;
};

struct VoxelRecord {
    uint16_t x = 0, y = 0, z = 0; // grid indices, p = -worldSize/2 + idx*voxelSize
    uint8_t r = 0, g = 0, b = 0, a = 255;
    uint8_t reflectivity = 0; // 0..255 -> 0..1
    uint8_t roughness = 0;    // 0..255 -> 0..1
    uint8_t materialId = 0;
    uint8_t reserved = 0;

    glm::vec3 position(const WorldFileMeta& m) const
    {
        return { -0.5f * m.worldSize + (float(x) + 0.5f) * m.voxelSize,
                 -0.5f * m.worldSize + (float(y) + 0.5f) * m.voxelSize,
                 -0.5f * m.worldSize + (float(z) + 0.5f) * m.voxelSize };
    }
};

// VXW v2 adds a tagged-section payload for extra streams (currently the
// ChunkStore live-edit overlay). v1 files stay readable and record-only v1
// writes keep the old layout; `write` emits v2 only when `sections` is set.
struct Section {
    uint32_t type = 0;
    std::vector<uint8_t> data;
};

struct WorldFileData {
    WorldFileMeta meta;
    std::vector<int32_t> chunkGrid;
    std::vector<uint32_t> childBase, payload, handles, bricks; // GPU layout
    std::vector<VoxelRecord> voxels;                           // surface records
    std::vector<Section> sections; // v2 extras; unknown sections are preserved
};

namespace worldfile {
inline constexpr char kMagic[4] = { 'V', 'X', 'W', 'F' };
inline constexpr uint32_t kVersion = 1;  // legacy (implicit payload layout)
inline constexpr uint32_t kVersion2 = 2; // tagged-section payload
// Section types (v2). Unknown types are kept verbatim in WorldFileData.
inline constexpr uint32_t kSectionRecords = 0;     // u64 count + VoxelRecord[n]
inline constexpr uint32_t kSectionLegacySvo = 1;   // the v1 five-array block
inline constexpr uint32_t kSectionStoreChunks = 2; // ChunkStore overlay (opaque)

// Writes to a unique sibling temp file and renames it over `path`, so a
// reader never sees a torn file and an interrupted write leaves the old one.
bool write(const std::string& path, const WorldFileData& data);
bool read(const std::string& path, WorldFileData& out); // v1 + v2, validates CRC

// A sibling temp path unique to this process AND call (`path.<pid>.<n>.tmp`).
// Every temp+rename writer uses it: a fixed `path + ".tmp"` lets two processes
// (app + vf_mcp, or two sessions) rename each other's half-written file.
std::string tempPathFor(const std::string& path);

// --- layered worlds ---------------------------------------------------------
// The static world is described by a set of record-only .vxw layer files plus
// a JSON manifest (assets/world.json). Each layer holds voxels already in
// WORLD-lattice coordinates; the optional pos/rot fields document where the
// layer was placed by the packer (tools/heightmap_gen) and are applied there,
// not at runtime. Runtime re-placement happens by translating records on
// import (EditableWorld::importLayer -> ai_edits.vxw). A layer with role
// "packed" (combined.vxw) carries the merged SVO used for ray-marching; it is
// regenerated whenever any layer changes.
struct WorldLayer {
    std::string file;   // relative to the manifest directory
    std::string role;   // "landscape" | "object" | "scatter" | "packed"
    std::string name;   // human-readable id (e.g. "alpaca")
    // Runtime placement for object/scatter layers (see transformRecords):
    // pos is a world-space translation offset in metres; rot/rotX/rotZ are
    // Euler angles in degrees applied as Ry(rot) * Rx(rotX) * Rz(rotZ) about
    // the layer's bottom-center (the floor contact stays anchored when only
    // rot changes). [0,0,0]/all-zero = the layer's authored lattice
    // coordinates (identity), so a manifest written without placement
    // renders byte-identically.
    float pos[3] = { 0.f, 0.f, 0.f };
    float rotDeg = 0.f;  // yaw about +Y
    float rotX = 0.f;    // pitch about +X (after yaw)
    float rotZ = 0.f;    // roll about +Z (after pitch)
    bool enabled = true;              // false = kept on disk, excluded from merges
    bool listed = true;               // runtime-only: false = discovered folder entry
    // Runtime placement scale for object/scatter layers: applied about the
    // layer's bottom-center pivot together with the resample into the world
    // lattice. 1.0 = authored size.
    float scale = 1.0f;
    // An AUTONOMOUS BEHAVIOUR for a MICRO layer (a separate SVO world that
    // can move on its own): "" = static, "grazer" = it walks around and
    // stops to graze. The behaviour drives a per-frame transform, so the
    // object is not a static prop in the scene any more.
    std::string behaviour;
    // A one-shot COMMAND issued to a micro object's behaviour (mirrors the
    // chat tool's set_behaviour): "" = auto, "walk"/"run"/"graze"/"stop".
    // Applied at load time; the app can still override it at runtime.
    std::string command;
    // A static POSE: flat list of (boneIndex, rx, ry, rz) in degrees, applied
    // to the skeleton at load time. Lets an AI pose a rigged animal without
    // re-running the gait. Empty = rest pose (gait drives the bones).
    std::vector<float> pose;
    // CLIP SET: available motion primitives for a MICRO layer. Each entry is
    // a path to a .anim file (relative to the manifest dir). The clips
    // carry their own names; the first is the default. Empty = procedural
    // gait (the built-in behaviour).
    std::vector<std::string> clips;
    // SOURCE MESH for a mesh-derived layer: relative path to the STL/OBJ that
    // produced this layer's voxels (e.g. "models/alpaca_mesh.stl").
    // Empty = the layer was authored directly (voxel records, no mesh). When
    // set, the layer can be re-voxelized from this mesh on demand, and the
    // mesh is the ground truth for deformation (voxelize the deformed mesh
    // each frame instead of animating rigid voxel cells). See
    // .opencode/wiki/concepts/micro-deformation-surface.md.
    std::string meshSource;
    // UP AXIS of `meshSource`: "" / "y" = Y-up (the engine's object frame,
    // default), "z" = Z-up (a DCC export). The mesh loader converts a Z-up
    // file with a -90 deg X rotation before anything measures it, so the skin
    // and the rig's Y-up bone segments agree. A key `parseWorldLayer` reads
    // MUST also be emitted by `writeManifest`, or one app run erases it.
    std::string meshUp;
    // A glTF layer's coat: the NAME of the model's material that grows fur
    // cards, in that surface's own colour. Empty = no fur.
    std::string fur;
    // WEATHERING for a glTF layer (shipwreck grime): 0 = as authored, 1 =
    // soaked and sand-caked. Darkens the albedo and drops the roughness
    // everywhere (wet), plus a matte dirt band low on upward faces (sand
    // contact). Applied at upload, so the file on disk stays clean.
    float weathered = 0.f;
    // A SECOND glTF model of the same figure (relative to the manifest dir,
    // same joints), shown instead while the game says so: Sophia once her
    // hair has dried. Empty = none.
    std::string dryFile;
};

bool loadManifest(const std::string& path, std::vector<WorldLayer>& out);

// Rewrites the manifest in place, preserving every top-level key the writer
// does not own (e.g. the "textures" table). `layers` replaces "layers"; other
// objects are copied verbatim from the file on disk, so a tool (vf_mcp) that
// only knows about layers cannot silently drop the texture manifest.
bool writeManifest(const std::string& path, const std::vector<WorldLayer>& layers);

// Optional PNG texture overrides, declared as a top-level "textures" array in
// the same world.json: { "file": "wood.png", "mat": 6, "scale": 0.5 }. `scale`
// is metres per texture tile (triplanar world projection). A material without
// an entry keeps its palette albedo. Missing files/parses fall back to the
// palette for that material and never abort the world.
struct TextureBinding {
    std::string file;                 // PNG, relative to the manifest directory
    int mat = -1;                     // material id to override (0..16)
    float scale = 0.5f;               // metres per tile
    bool emissive = false;            // derived-light emitter (atlas emissiveScale/meanColor)
    float emissiveScale = 1.0f;       // emission gain; <= 0 reads as 1.0 downstream
    std::string card;                 // foliage card that grows over THIS texture (binding's
                                      // atlas slot), by name in cards.json. Empty = no card.
};
bool loadTextureManifest(const std::string& path, std::vector<TextureBinding>& out);

// Photoreal foliage-card bindings. A scenery authors these in world.json as a
// top-level "foliageCards" array of { "mat": <ground material>, "card": "<name>" }
// - e.g. grass ground grows the "grass" card. Nothing about a particular
// material or card is hardcoded in code: the name -> atlas-layer / PNG-file
// mapping lives in the SHARED card library's cards.json (resolved by the
// caller), so adding a card or rebinding a ground material is a data edit.
struct FoliageCardBinding {
    int mat = -1;                  // ground material id that grows the card
    std::string card;              // card name in the shared library
};
struct ResolvedFoliageCard {
    int mat = -1;                  // ground material id
    int layer = -1;                // shared atlas layer for the card
    std::string file;              // card PNG, relative to the shared asset dir
};
// Reads world.json "foliageCards" (mat -> name) and the shared cards.json
// (name -> layer + file). Returns one resolved entry per valid binding.
bool loadFoliageCardManifest(const std::string& manifestPath,
                             const std::string& cardsJsonPath,
                             std::vector<ResolvedFoliageCard>& out);
// Raw binding loader for the editor: reads world.json "foliageCards" into
// FoliageCardBinding entries (mat -> card name) without joining cards.json.
bool loadFoliageCardBindings(const std::string& manifestPath,
                            std::vector<FoliageCardBinding>& out);
// Writes only the "foliageCards" key, preserving every other top-level key.
bool writeFoliageCardManifest(const std::string& path,
                              const std::vector<FoliageCardBinding>& bindings);
// Shared card library loader: cards.json -> list of (name, png file).
bool loadCardLibrary(const std::string& cardsJsonPath,
                     std::vector<std::pair<std::string, std::string>>& out);
// Extended loader: cards.json -> list of (name, png file, atlas layer).
struct CardLibEntry { std::string name; std::string file; int layer = -1; };
bool loadCardLibraryFull(const std::string& cardsJsonPath,
                        std::vector<CardLibEntry>& out);

// Point light sources from the same world.json manifest. A light is a
// position, colour, radius (soft falloff to zero at radius) and intensity.
// Example:
//   "lights": [
//     { "pos": [12.0, 3.0, 8.0], "color": [1.0, 0.55, 0.18],
//       "radius": 8.0, "intensity": 1.5 }
//   ]
// A light may FOLLOW an object layer: "follow": "hamlet_hall.vxw" makes
// `pos` a pivot-relative LOCAL offset (metres from the layer's bottom-center
// pivot, pre-rotation) instead of a world position, resolved as
// placedPivot + placementR * pos. Move/Rotate of that layer then carries the
// light (live in the splat preview, exact after the commit reload); without
// follow the light is fixed world geometry.
struct LightSource {
    glm::vec3 pos { 0.f };
    glm::vec3 color { 1.f };
    float radius = 1.0f;
    float intensity = 1.0f;
    std::string follow; // layer file to ride, or empty = fixed world pos
};
inline constexpr int kMaxLights = 256;
inline constexpr int kLightKMax = 8; // per-pixel nearest-K ceiling
inline constexpr int kLightBudgetDefault = 192; // global emitter budget default:
// room for the measured ~170 store clusters (lava lakes outrank hearths in
// count-desc order, so the knee sits at the tail) + authored headroom; the
// UBO holds 256 and per-frame cost follows the live count, not the cap.
inline constexpr int kLightKDefault = 4; // per-pixel nearest-K default
struct alignas(16) LightUBO {
    glm::vec4 posRadius[kMaxLights];    // pos.xyz, radius
    glm::vec4 colorIntensity[kMaxLights]; // color.rgb, intensity
    int32_t count = 0;
    int32_t perPixelK = kLightKDefault; // nearest-K selector, 1..kLightKMax
    int32_t bodyCm = 0; // a light's shadow ray stops this far short of it
    int32_t dayDimPct = 0; // share of every light that open daylight removes
};
bool loadLightManifest(const std::string& path, std::vector<LightSource>& out);

// Lamp tuning for a whole scenery:
// "lamps": { "reach": 2.0, "body": 0.4, "day": 0.1, "open": [45] }.
// `reach` scales the falloff radius derived from an emitter; `body` (metres)
// is how far short of a light its shadow ray stops, so a lamp's own glass and
// post do not black out everything beneath it; `day` (0..1) is the share of a
// light left in the open under a high sun (night and enclosed space always get
// all of it). `open` lists materials that never shadow a lamp (the iron of
// the lanterns themselves). Absent = no change.
struct LampTuning {
    float reach = 1.0f;
    float body = 0.0f;
    float day = 1.0f;
    std::vector<int> open;
};
LampTuning loadLampTuning(const std::string& path);

// Wind over the ground grass: "wind": { "strength": 1.0, "heading": 20 }.
// `strength` (0..2) scales how far the blades bend and `heading` is where the
// wind blows to, in degrees (0 = east, 90 = north). Absent = still air.
struct WindTuning {
    float strength = 0.0f;
    float headingDeg = 0.0f;
};
WindTuning loadWindTuning(const std::string& path);

// Leaf cards of a scenery's trees: "treeCards": { "file": "tree_cards.bin",
// "cards": ["leaves_broad", "palm_frond"] }. The file holds one 64-byte card
// per leaf spray (voxel::GrassCard, written by a scenery's tree tool); `cards`
// names the library pictures it uses, so that they are loaded. Absent = none.
struct TreeCardTable {
    std::string file;
    std::vector<std::string> cards;
};
TreeCardTable loadTreeCardTable(const std::string& path);

// The materials that grow a fur coat on micro objects: "furMaterials": [21, 31].
// Ids outside the palette are dropped. Empty = the engine's own list.
std::vector<uint8_t> loadFurMaterials(const std::string& path);

// Scene sun from the same manifest: "sun": { "elev": <deg>, "azim": <deg> }.
// Direction TOWARD the sun, same convention as --sun. Absent = false; the
// caller keeps its CLI/default value. An elevation below the horizon is a
// valid scene (night) - the shader derives the moon from it.
bool loadSunManifest(const std::string& path, float& elev, float& azim);

// Rewrite only the top-level "sun" object, preserving every other key with
// the atomic temp+rename + self-check discipline of writeLightManifest.
bool writeSunManifest(const std::string& path, float elev, float azim);

// UI settings from a top-level "ui" object in the same manifest: the
// MCP/sidebar-free control surface. Each field is OPTIONAL (kUiAbsent float /
// empty string = absent in the file, do not apply), so a patch touches only
// what it names and a manifest without the block renders byte-identically.
// The app diffs the parsed block against its last-seen snapshot on manifest
// changes, applying only fields that actually changed there - a GUI drag is
// never snapped back by an unrelated edit. The app's own manifest rewrite
// preserves "ui" as an unknown top-level key; writeUiManifest OWNS the block.
struct UiSettings {
    static constexpr float kUiAbsent = -1e30f;
    float renderFlags = kUiAbsent;   // int bitmask
    std::string backend;             // "splats" | "svo"
    float motionBlur = kUiAbsent;
    float dof = kUiAbsent, linearFx = kUiAbsent, autoExposure = kUiAbsent;
    float exposure = kUiAbsent, tonemapLook = kUiAbsent;
    float skyHdrGain = kUiAbsent; // background-hit HDR multiplier (post pass)
    float ssaoStrength = kUiAbsent, ssaoRadius = kUiAbsent;
    float ssaoBlur = kUiAbsent, ssaoDebug = kUiAbsent;
    float splatRadius = kUiAbsent, edgeBlend = kUiAbsent;
    float edgeShrink = kUiAbsent, edgeFill = kUiAbsent;
    float edgeBridgeSize = kUiAbsent, cornerFill = kUiAbsent;
    float lightBudget = kUiAbsent, lightK = kUiAbsent;
    float camSpeed = kUiAbsent;
    float camX = kUiAbsent, camY = kUiAbsent, camZ = kUiAbsent;
    float camYaw = kUiAbsent, camPitch = kUiAbsent;
    // Optional look-at target (metres). When all three are present WITH a
    // complete camX/Y/Z, the app derives yaw/pitch from pos -> target with
    // the same rule as --cam, so an MCP client can aim by a point instead of
    // knowing the app's yaw convention (yaw 0 = +X, degrees). A complete
    // target wins over camYaw/camPitch; the raw angles stay valid fallbacks.
    float camTargetX = kUiAbsent, camTargetY = kUiAbsent, camTargetZ = kUiAbsent;
    float furEnabled = kUiAbsent, furPerCell = kUiAbsent;
    float furLength = kUiAbsent, furWidth = kUiAbsent, furCurl = kUiAbsent;
    float furCycles = kUiAbsent, furTilt = kUiAbsent, furSss = kUiAbsent;
    std::string brushMode;           // carve|add|delete|paint|smooth|rotate|move
    float brushWidth = kUiAbsent, brushDepth = kUiAbsent;
    float brushMaterial = kUiAbsent, smoothStrength = kUiAbsent;
    std::string falloffCurve;
    float smoothPreserveVolume = kUiAbsent;
    float uiFontScale = kUiAbsent;   // ImGui font/style scale, 0.8..2.0
    std::string scenery;             // switch the live app to this scenery
};
bool loadUiManifest(const std::string& path, UiSettings& out);
bool writeUiManifest(const std::string& path, const UiSettings& ui);
bool mergeUiManifest(const std::string& path, const UiSettings& patch);
std::string uiSettingsToJson(const UiSettings& ui);

// Rewrite only the top-level "textures" array, preserving every other key
// (layers, version, unknown keys) verbatim from the file on disk. Used by the
// in-app texture picker so swapping a material's texture never touches the
// layer set.
bool writeTextureManifest(const std::string& path,
                          const std::vector<TextureBinding>& textures);

// Rewrite only the top-level "lights" array, preserving every other key
// (layers, version, textures, sun, unknown keys) verbatim from the file on
// disk - same key-preservation contract as writeTextureManifest, but written
// temp+rename instead of in place, because an in-place writer truncates the
// manifest before the replacement exists and an interrupt there loses it with
// no error reported. At most kMaxLights entries are emitted; the rest are
// dropped, matching what loadLightManifest/the UBO would render anyway.
bool writeLightManifest(const std::string& path,
                        const std::vector<LightSource>& lights);

// Read every layer listed in the manifest (skipping "packed" entries) into one
// record set. Earlier layers win on cell collisions (manifest order =
// priority). Returns false if the manifest is missing or any layer fails to
// load / validate against the expected meta.
bool readLayered(const std::string& manifestPath, const WorldFileMeta& expected,
                 std::vector<VoxelRecord>& out);

// Shared placement math. `placementRotation` is the manifest's absolute
// Ry(yaw) * Rx(pitch) * Rz(roll); `relativePlacementRotation` maps already
// placed points from the old absolute pose to the new pose around the same
// canonical pivot. The app uses the latter for an exact live trackball preview.
enum class PlacementAxis : uint8_t { X, Y, Z };
glm::mat3 placementRotation(float yawDeg, float pitchDeg, float rollDeg);
glm::vec3 placementEuler(const glm::mat3& rotation);
glm::mat3 rotatePlacementLocal(const glm::mat3& current,
                               PlacementAxis axis, float degrees);
glm::mat3 relativePlacementRotation(float oldYawDeg, float oldPitchDeg,
                                    float oldRollDeg,
                                    float newYawDeg, float newPitchDeg,
                                    float newRollDeg);
// Cell-centre bottom-center pivot used by transformRecords. Returns false for
// an empty layer.
bool recordBottomCenter(const std::vector<VoxelRecord>& src,
                        const WorldFileMeta& meta, glm::vec3& out);

// Apply a runtime placement to a layer's records: translate by `offset` world
// metres, then rotate `rotDeg` degrees about the vertical (Y) axis through the
// records' bottom-center (footprint centre + lowest cell), the same anchor
// convention as EditableWorld::importLayer. Identity (zero offset and
// rotation) is an exact passthrough and a pure translation an exact cell
// offset, so a layer without placement merges byte-identically to before.
// Rotation is destination-driven: every lattice cell in the rotated AABB
// inverse-maps to its nearest pre-image, so a rotated shell stays watertight
// (holes can only come from the source itself) and 90-degree steps stay
// cell-exact. Records keep their pre-image appearance; only the cell moves.
// Cells that land outside the grid are dropped.
void transformRecords(const std::vector<VoxelRecord>& src,
                      const WorldFileMeta& meta,
                      const glm::vec3& offset,
                      float rotDeg, float rotX, float rotZ,
                      std::vector<VoxelRecord>& out);

// Convert a layer authored on a DIFFERENT lattice (e.g. a fine 1 cm grid)
// onto the world's lattice, optionally scaling its physical size by `scale`
// about the source records' bottom-center pivot. Each source cell is mapped
// to world space, scaled, and splatted onto the destination cells it
// overlaps; every destination cell keeps the source cell with the largest
// overlap volume (dominant-material voting). This gives better silhouettes
// and material coverage than authoring coarse directly - but still no
// sub-world-voxel geometry. scale=1 with matching meta is an exact
// supersampled resample; out is deterministic (key-sorted).
void resampleRecords(const std::vector<VoxelRecord>& src,
                     const WorldFileMeta& srcMeta,
                     const WorldFileMeta& dstMeta,
                     float scale,
                     std::vector<VoxelRecord>& out);
} // namespace worldfile

using worldfile::LightSource;
using worldfile::LightUBO;
using worldfile::loadLightManifest;
using worldfile::kMaxLights;

} // namespace vf::voxel
