---
title: GLB material textures and the biped rig derivation
tags: [glb, gltf, texture, micro, biped, rig, behaviour]
sourceRefs: [src/voxel/glb_mesh.hpp, src/voxel/glb_mesh.cpp, shaders/glb_mesh.vert, shaders/glb_mesh.frag, src/render/micro_svo_pass.cpp, src/voxel/micro_behaviour.cpp, scenery/LighthouseIsle/micro/sophia.glb, scenery/LighthouseIsle/micro/sophia_stand.anim, scenery/LighthouseIsle/game.json]
lastReviewed: 2026-12-12
---

## Textures in the GLB mesh pass

`loadGlb` reads `TEXCOORD_0`, the material's base-colour texture and its
normal texture (decoded to RGBA8 via stb; embedded bufferView or an external
URI resolved against the model file). `GlbGpuVertex` grew a `uv` (28 → 36 B).
The shaded GLB pipeline alone binds a second descriptor set (set 1): one
albedo (sRGB) + one normal (linear) sampler per world, uploaded with a blit
mip chain; untextured models (the sheep) bind a 1×1 white / flat-normal dummy
so their multiplies stay identity. The depth prepass keeps the plain set-0
layout — it has no fragment stage. Normal detail is applied through the
file's own vertex tangents (`TANGENT` attribute, xyz + handedness sign,
re-boned with the skin like the normals), the sampled normal renormalised;
models without tangents keep the vertex normal. Two derivative-frame
attempts came before (height-gradient form, then cotangent frame): both
built the frame per-pixel from screen derivatives and turned close-up skin
into camouflage blotches — measured unchanged across shadow/AO flag A/Bs,
which pinned the frame, not the lighting. Per-vertex frames are stable at
every distance; that is the rule here. Vertex colour still multiplies
(material factor × `COLOR_0`), which is the fallback for untextured models.

## The biped rig derivation (`findChains`, rewritten)

The old derivation ("legs are single-child chains to the ground; front is
the longest non-leg chain off the root") was written for quadrupeds. On a
humanoid game rig (Renderpeople: foot + parallel twist bones) it found four
"legs" (foot and twist per side), no leg bones at all, and a forward guessed
from a near-vertical spine. The derivation now works on subtree ranges:

- **Body path**: descend from the root to the largest child subtree that
  carries the upper body (its verts reach above `lo + 0.75·height`), stopping
  where children are leaves only. A pelvis qualifies through the torso it
  carries even though its subtree reaches the ground through the legs.
- **Legs**: ground-reaching child subtrees of body-path joints (the next
  body joint excluded), descended by lowest-carrying child — the foot chain,
  not the twist bone beside it.
- **Forward**: the toes. The lowest vert band sits a foot's length ahead of
  the leg's second link; dominant axis of that offset, with the old
  hips→head direction as fallback.
- **Spine height**: a biped's root joint sits at the ground (rig origin);
  the spine segment takes the hips' height then, or the bank/bow pivot lands
  at the feet.

Behaviour side, keyed on `rig.legCount == 2`: no front/hind beat split
(both hips over the centre put the beats ¼ cycle apart otherwise — measured
11 % of the cycle with both feet airborne), swing lift factor 0.07 instead
of 0.16 of leg length, and the graze bow scaled ×0.12 (a biped's "graze"
beat is standing and looking about; `command: walk`/`curious` watching
still apply through the shared state machine). Quadruped behaviour is
unchanged; the sheep GLB test is the regression pin.

## Sophia (the shipped biped)

Renderpeople free animated FBX (`rp_sophia_animated_003_idling.fbx`, the
user's Downloads extract), posed from its own idle take (frame 150, arms at
her sides), the pose baked into both the verts and the rest bones, world
transform (FBX cm scale + rotation) baked before export, diffuse+normal
as real glTF textures with a wet 0.55 roughness — not vertex colours. The
diffuse is 4096, BOX (area) filtered from the 8192 scan, PNG, essentially
untinted: an earlier 2048 Lanczos+JPEG version with a 65% luminance
desaturation read as muddy grey-brown skin next to the reference (measured:
red channel −27% at face texels), and Lanczos ringing smears the hairline
into the forehead. The normal map is BOX-filtered and renormalised per
texel. (An earlier rigged-FBX prototype, Carla,
proved the same pipeline and was replaced by Sophia at the user's request.)
In `LighthouseIsle` as a micro layer `grazer … curious`, scale 1.15
(~1.95 m), home on the south beach by the spawn: a fellow castaway washed
up in the same storm. She is talked to and kissed through layer-following
interactables (`InteractDef.layer`, resolved name → file at game load;
`repeat` keeps a kiss usable), with CosyVoice lines cloned from the "Clio"
reference — deliberately not "Mara", which is the keeper's cassette voice.

Her opening stance is data, not code: the manifest's first clip
(`sophia_sit.anim`, looping) seats her on the beach, and a `stage: "stand"`
effect on `sophia_talk` records the persistent `stood:<file>` flag. While a
dialogue plays she holds still and facets the player
(`MicroBehaviour::converse`, even seated); once voices and messages are
quiet the one-shot `sophia_stand.anim` (the sit keys reversed over 1.1 s)
plays, ends, and hands her to the biped grazer gait. See [[animal-gait]].

Pinned by `tests/test_micro.cpp` "glb mesh: a biped walks on two legs,
textured, toes forward" (legCount 2, 2048² textures present, planted-foot
slip 3.7 mm mean over 30 s, hoof lift 8.3 cm, travels).

## The kiss staging (first-person)

A `stage: kiss` effect on a layer-bound interactable scripts the game
camera: 3.4 s — ease to 0.55 m in front of her face on the side the player
approached from, hold with a breath of sway, ease back to the exact trigger
view. Input (move/stick/mouse look, use, dig) is still while it runs; she
is `notice()`d toward the player every frame so she turns and holds still
for the shot. The pose math is pure (`kissShotPose` in `src/game/player.hpp`,
unit-tested: centre distance 0.55 m, looking-at-face dot > 0.99, exact
return; 0.38 m put the camera inside Sophia's hair volume — a dark fill
with no face in it); the binding recomputes her face per frame from the occluder box —
undoing the box's 0.8-height + margin construction, or the camera aims at
her chin (measured: near-black chest fill vs the corrected face framing in
the scripted `kiss.script` screenshots). Normal play is untouched: the
staging only overrides the camera after the player's own step, and the
trigger view is restored by construction at u = 1.
