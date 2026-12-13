# World file format: `.vxw` and `world.json`

A world is stored as a set of `.vxw` voxel files plus one manifest,
`world.json`, that lists them. This page specifies both formats byte by byte
and key by key, and explains how layers are merged. The code that implements
them is `src/voxel/worldfile.{hpp,cpp}`.

In short:

- a `.vxw` file is a 64-byte header followed by a list of 16-byte voxel
  records (version 1), or by tagged sections (version 2);
- `world.json` lists the layers in priority order (earlier wins a cell), with
  each layer's placement and enabled state;
- record files hold surface shells. When the world loads, enclosed insides
  are filled in.

## `.vxw` binary layout (little-endian)

```
┌──────────────┬──────────────────────────────────────────────────────────┐
│ Header       │ 64 bytes                                                 │
│ SVO buffers  │ optional legacy section (record-only layers leave it     │
│              │ empty — a valid state the loader accepts)                │
│ Voxel records│ N × 16 bytes                                             │
└──────────────┴──────────────────────────────────────────────────────────┘
```

### Header (64 B)

| offset | size | field |
|---|---|---|
| 0 | 4 | magic `"VXWF"` |
| 4 | 4 | version = 1 (u32) |
| 8 | 4 | `worldSize` (f32) — expected `102.4` |
| 12 | 4 | `voxelSize` (f32) — expected `0.1` |
| 16 | 4 | `waterLevel` (f32) — `-0.9` |
| 20 | 4 | `gridN` (u32) — expected `16` |
| 24 | 4 | `brickN` (u32) — `8` |
| 28 | 4 | CRC32 (poly `0xEDB88320`) of everything after the header |
| 32–63 | 32 | zero / reserved |

`worldfile::read()` rejects wrong magic/version and CRC mismatches
(unit-tested in `tests/test_worldfile.cpp`).

### Payload

Five length-prefixed u32 arrays (legacy SVO section), then the record list:

```
u64 count + i32[count]  chunkGrid   (GRID_N³ root handles; -1 = empty)
u64 count + u32[count]  childBase   (per node)
u64 count + u32[count]  payload     (validMask bits0-7 | solidMask bits8-15)
u64 count + u32[count]  handles     (flat child pool)
u64 count + u32[count]  bricks      (BRICK_WORDS = 1024 u32 per brick)
u64 count               voxel record count
VoxelRecord × count     16 B each
```

Record-only layers (everything the runtime consumes today) write zero counts
for all five SVO arrays. The merged-SVO "packed" role is legacy — loaders skip
such entries.

### VXW v2 (tagged sections)

Version 2 keeps the same 64 B header (with `version = 2`) and a section table
instead of the implicit payload, so extra streams can travel with a layer:

```
u32 sectionCount
per section:
  u32 type
  u64 byteLength
  u8  bytes[byteLength]
```

Known section types (`worldfile::kSection*`):

| type | name | contents |
|---|---|---|
| 0 | `RECORDS` | `u64 count` + `VoxelRecord[count]` (same 16 B records as v1) |
| 1 | `LEGACY_SVO` | the v1 five-array block |
| 2 | `STORE_CHUNKS` | opaque ChunkStore overlay (see below) |

Unknown section types are preserved verbatim in `WorldFileData::sections`, so
a read-modify-write round trip never drops data. v1 files stay readable;
`write()` emits v2 only when `WorldFileData::sections` is non-empty (record
layers keep the compact v1 layout).

The `STORE_CHUNKS` overlay is owned by `ChunkStore` and carries a schema
version (`u32 schema = 2`): `u32 chunkCount` followed by per-chunk
`{ u32 index, u8 state, u8 pad[3], i32 editAABB[6] (global lattice lo/hi),
u32 boxCount, u32 brickCount, boxes[boxCount] { i16 x,y,z,side; u8 mat;
u8 terrain }, bricks[brickCount] { u32 blockKey; u32 words[1024] } }`. The
edit AABB lets a reload re-refresh exactly the region the session touched
(GPU-seeded surfels + that region) instead of re-shading whole chunks. The app writes the live-edit overlay to
`scenery/<name>/runtime_edits.vxw` (atomic temp+rename, asynchronously) and loads it
explicitly at startup / after every world reload; it is intentionally **not**
listed in `world.json`, so the layer poll does not reload it.

### VoxelRecord (16 B)

| offset | type | field |
|---|---|---|
| 0 | u16 | x lattice index |
| 2 | u16 | y lattice index |
| 4 | u16 | z lattice index |
| 6 | u8 | r |
| 7 | u8 | g |
| 8 | u8 | b |
| 9 | u8 | a |
| 10 | u8 | reflectivity (0–255 → 0–1) |
| 11 | u8 | roughness (0–255 → 0–1) |
| 12 | u8 | materialId (palette index into `kPalette`, `0 .. kPaletteN-1`; see `list_materials`) |
| 13 | u8 | `reserved`: per-cell texture-slot override (`tex`; 0 = use the material's own texture) |
| 14 | u16 | zero padding |

Lattice → world mapping (see `VoxelRecord::position()`):

```
p = -worldSize/2 + (idx + 0.5) * voxelSize        // cell centers
lattice = 1024³ cells covering [-51.2, +51.2] m per axis
```

## Manifest `scenery/<name>/world.json`

```jsonc
{
  "version": 1,
  "layers": [
    // order = dedupe priority: earlier layers win a cell ("first wins")
    { "file": "ai_edits.vxw", "role": "object",    "name": "ai_edits",
      "pos": [0, 0, 0], "rot": 0.0, "enabled": true },
    { "file": "hamlet_cabin.vxw", "role": "object", "name": "hamlet_cabin",
      "pos": [0, 0, 0], "rot": 0.0, "enabled": true },
    { "file": "landscape.vxw","role": "landscape", "name": "landscape",
      "pos": [0, 0, 0], "rot": 0.0, "enabled": true }
  ]
}
```

Besides `layers`, a manifest can hold other top-level blocks. Each has its
own reader, and writers keep blocks they don't own:

| key | meaning |
|---|---|
| `textures` | material → texture bindings (`set_texture`, the Textures section) |
| `foliageCards` | ground-cover card settings |
| `ui` | saved sidebar settings and camera (see [AI editing](ai-editing.md#saved-ui-settings-ui-in-worldjson)) |
| `sun` | the authored sun direction (`set_sun`) |
| `lights` | legacy point lights; the renderer ignores them |

Layer entry fields:

| key | meaning |
|---|---|
| `file` | relative to the manifest's directory; **required** |
| `role` | `"landscape"` \| `"object"` \| `"scatter"` \| `"packed"` \| `"micro"`. Only one landscape layer should exist; `packed` entries are skipped by all loaders (legacy merged cache). `micro` entries are the only ones `App::loadMicroObjects` reads, and they need none of the merge keys below except `pos` and the three angles. |
| `name` | human id used by GUI/MCP (`enable_layer` matches name *or* file) |
| `pos`, `rot`, `rotX`, `rotZ` | **Applied at runtime** to `object`/`scatter` files. `transformRecords()` rotates the authored records about their exact bottom-center using `Ry(rot)·Rx(rotX)·Rz(rotZ)`, then applies `pos`; the placement hash dirties both old and new occupied chunks. All-zero is the authored lattice pose. JSON `rot` maps to C++ `rotDeg`; angles are degrees and are not restricted to `[0,360]`. |
| `scale` | runtime placement scale for `object`/`scatter`, about the bottom-center pivot, applied together with the resample into the world lattice (1.0 = authored size) |
| `enabled` | disabled files stay on disk but are excluded from merges |
| `listed` | runtime bookkeeping: `false` marks folder-discovered entries not yet persisted |

Scenery-wide keys beside `layers` (all optional):

| key | meaning |
|---|---|
| `lamps` | `{ "reach", "body", "day", "open" }`: scales the radius of lights derived from emitters, stops a light's coarse shadow ray `body` metres short of the lamp's own glass, leaves only the share `day` (0..1) of a lamp's light in the open under a high sun, and lists in `open` the materials that never shadow a lamp (a lantern's own ironwork). Absent = no change |
| `wind` | `{ "strength", "heading" }`: ground grass sways in gusts over a steady breeze. `strength` 0..2, `heading` in degrees (0 = east, 90 = north). Absent = still air |

Micro-actor keys (`role: "micro"` only). A micro layer is a **separate SVO
world**, so it never enters the record merge, `VoxelField` or `ChunkStore`:
At most 160 micro objects can be visible at once, a game's props included.
Only emissive cells with air next to them glow and cast light.

| key | meaning |
|---|---|
| `file` | the layer's `.vxw` on its own fine lattice; the `.skin` side-car is its sibling (`micro/alpaca.vxw` → `micro/alpaca.skin`) |
| `behaviour` | `""` (static), or an autonomous per-frame transform: `grazer [speed radius stride] [flock NAME] [curious]` (walks, stops to graze; animals with the same flock name keep together and run together, a curious one comes over to a player who walks up quietly), `scuttle speed radius` (a small rigid walker), `spin ax ay az degreesPerSecond`, `soar radius speed [startDegrees]` (circles in the air; the model faces `+Z`), `hinge group x z openDegrees [seconds]` (a door: turns about the upright axis at world x, z; starts shut; the game's use key, or O in the editor, moves every leaf of the group) |
| `scale` | grows the object about its base centre (1.0 = authored size) |
| `command` | `""`/`"auto"` \| `"walk"` \| `"run"` \| `"graze"` \| `"stop"`, applied at load; the AI's `set_behaviour` writes the same field at runtime |
| `pose` | flat `(bone, rx, ry, rz)` degrees triplets applied to the rig at load; empty = rest pose |
| `clips` | `.anim` paths (relative to the manifest); the first is the default. Empty = the procedural gait |
| `weathered` | `0`..`1` shipwreck grime on a glTF layer (wet darkening + gloss everywhere, matte dirt low on upward faces); `0`/absent = as authored |
| `meshSource` | the STL/OBJ the layer was derived from; when set the layer is **raster-drawn from the mesh**, with its `.vxw` demoted to the shading/rig source. Relative to the manifest |
| `meshUp` | the axis `meshSource` was authored in: `""`/`"y"` (engine frame, default) or `"z"` (a DCC export, rotated `(x,y,z) → (x,z,−y)` on load). Never substitute `mesh_import`'s mirroring `swapYz` |

`pos` for a micro layer is the world position of the object's **min corner**
(not a lattice offset), and `rot`/`rotX`/`rotZ` turn it about its bottom-center
pivot. All of these keys are parsed *and* emitted by `writeManifest`; a parsed
key the writer omits survives exactly one app run.

Parser notes:

- The minimal JSON reader tolerates `//` comments and skips unknown keys
  robustly (values may be any JSON value).
- `writeManifest` emits the canonical compact shape above.
- A fresh bake creates the terrain shell while preserving enabled
  `ai_edits.vxw` and foreign manifest entries whose `.vxw` files still exist;
  authored `hamlet_*` object layers are data, not baker-owned geometry.

The interactive trackball composes each ring drag on the right of the current
absolute pose (`Rnext = Rcurrent * Rlocal(axis, angle)`), so the object rotates
around its own local X/Y/Z axis. `placementEuler()` converts that local-axis
pose back to the manifest's `Ry(yaw)·Rx(pitch)·Rz(roll)` representation only
for persistence; the preview uses the resulting exact relative matrix. Ring
release only stages the pose: the explicit **Apply rotation** button writes the
manifest, while **Cancel** discards it. Move mode uses the same staged flow for
a constrained world X/Y/Z `pos` delta; the scene exposes all three colored
axis handles, and **Apply move** persists the selected delta.

## Runtime owner IDs and provenance

Owner IDs are derived at load time and are **not manifest fields**. For every
enabled `object`/`scatter` file, `LayeredWorld` chooses a stable ID in 1–254
(FNV-style filename preference, deterministic collision probing, and previous
IDs retained across toggles/reloads). The winning file ID travels with the
merged cell through `VoxelField::Sample::layer`, `PickHit::layer`, the sparse
`ChunkStore`, and full/live surfelization, including micro children. ID 0 means
terrain or live-added geometry with no base-file owner and is intentionally not
eligible for layer rotation.

This chain makes editor interaction exact: a plain LMB click in Rotate mode
reads and activates the picked cell owner, while `layerBox(file)` supplies only
the projected centre and bounds radius of its trackball. The shared 80-byte
surfel contract packs the owner into
`mat_ao.w` as `AO + 8 + 16*ownerId`; see [Rendering](rendering.md#selected-layer-rotation-preview).

## Layer merge semantics

`worldfile::readLayered(manifestPath, expectedMeta, out)` (used by tools/tests)
and `LayeredWorld::load()` share the record-level rules:

1. skip `role == "packed"` and `!enabled` entries;
2. read each `.vxw` and validate meta against `{WORLD, VOXEL, GRID_N}`;
3. apply `pos` and **all three** angles to `object`/`scatter` records;
4. dedupe by packed lattice key `(x<<20)|(y<<10)|z`, first claimant wins.

`LayeredWorld` then adds terrain-column classification, sparse object
provenance, AABBs/pivots/owner IDs, SVO synthesis, and dirty-chunk tracking.
Its first claimant also supplies the owner ID propagated to picking and
surfels; plain `readLayered()` intentionally returns records only.

## `worldfile` API reference

```cpp
namespace vf::voxel::worldfile {
struct WorldFileMeta { float worldSize, voxelSize, waterLevel; uint32_t gridN, brickN; };
struct VoxelRecord { /* table above */ glm::vec3 position(const WorldFileMeta&) const; };
struct WorldFileData { WorldFileMeta meta;
                       std::vector<int32_t> chunkGrid;
                       std::vector<uint32_t> childBase, payload, handles, bricks;
                       std::vector<VoxelRecord> voxels; };

bool write(const std::string& path, const WorldFileData&);
bool read(const std::string& path, WorldFileData&);   // validates magic+version+CRC

struct WorldLayer { std::string file, role, name;
                    float pos[3]; float rotDeg, rotX, rotZ; float scale;
                    bool enabled, listed;
                    // micro layers only
                    std::string behaviour, command;
                    std::vector<float> pose;          // (bone, rx, ry, rz) *
                    std::vector<std::string> clips;   // .anim paths
                    std::string meshSource, meshUp;   // raster actor + its axis
                    float weathered;                  // 0..1 shipwreck grime (glTF)
                  };

bool loadManifest(const std::string& path, std::vector<WorldLayer>& out);
bool writeManifest(const std::string& path, const std::vector<WorldLayer>&);
bool readLayered(const std::string& manifestPath, const WorldFileMeta& expected,
                 std::vector<VoxelRecord>& out);      // placed priority merge

enum class PlacementAxis : uint8_t { X, Y, Z };
glm::mat3 placementRotation(float yawDeg, float pitchDeg, float rollDeg);
glm::vec3 placementEuler(const glm::mat3& rotation);
glm::mat3 rotatePlacementLocal(const glm::mat3& current,
                               PlacementAxis axis, float degrees);
glm::mat3 relativePlacementRotation(float oldYawDeg, float oldPitchDeg,
                                    float oldRollDeg,
                                    float newYawDeg, float newPitchDeg,
                                    float newRollDeg);
bool recordBottomCenter(const std::vector<VoxelRecord>& src,
                        const WorldFileMeta& meta, glm::vec3& out);
void transformRecords(const std::vector<VoxelRecord>& src,
                      const WorldFileMeta& meta, const glm::vec3& offset,
                      float rotDeg, float rotX, float rotZ,
                      std::vector<VoxelRecord>& out);
}
```

## Related formats

- Brick word packing and GPU buffer layouts: [Rendering](rendering.md).
- Heightmap PNG: 2048×2048 16-bit grayscale, `h = -8 + u/65535 · 32` m
  (5 cm/texel), hand-rolled stored-deflate writer with
  `rowBytes = 1 + w*2` (`tools/heightmap_gen.cpp`).

## glTF layers (`.glb`)

A micro layer whose `file` ends in `.glb` is drawn as that mesh, with no
voxels. `pos` is the world position of the model's min corner, `scale` sizes
it, and `fur` names the model's material that grows fur cards (omit for none).

```json
{ "file": "micro/isle_sheep_1.glb", "role": "micro", "name": "isle_sheep_1",
  "pos": [4.62, 2.4, -10.7], "behaviour": "grazer 0.18 2.5 0.5 flock sheep",
  "scale": 0.7, "fur": "Wolle", "enabled": true }
```

Read from the file: triangles, normals, vertex colours, each material's base
colour and roughness, the skin weights and the joints. **Not** read: textures,
morph targets, and the file's animations; `rot` is not applied.

The joints become the animal's skeleton by where they are (legs reach the
ground, the longest other chain is neck and head and says which way is
forward, the one behind is the tail), at most 16 bones. A model without joints
stands as modelled. Each layer needs its own `file`; identical copies cost git
nothing.
