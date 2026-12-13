"""Sophia's working and greeting motions, posed on her rig in Blender.

    env PATH=/usr/bin:/bin blender -b scenery/LighthouseIsle/micro/sophia.blend \
        --python tools/blender_sophia_anims.py -- scenery/LighthouseIsle/micro [PREVIEW_DIR [CLIP]]

Writes sophia_chop.anim, sophia_gather.anim, sophia_bench.anim and sophia_wave.anim (the engine's
vf-anim/1), and with PREVIEW_DIR a picture of each key pose. The .blend is only
read.

Angles are in the engine's frame, degrees about its axes: X = her left, Y = up,
Z = ahead. A negative X angle swings a hanging limb forward, a positive one
bends the trunk forward and a knee back; a negative Z angle moves her right arm
away from the body, a positive one her left.
"""
import json
import math
import os
import sys

import bpy
from mathutils import Matrix, Vector

args = sys.argv[sys.argv.index("--") + 1:]
out_dir, preview = args[0], (args[1] if len(args) > 1 else None)

# engine bone -> (track id in the engine's rig, the Blender bone). Her rig's
# "_l" bones are on her RIGHT (she faces +X in Blender and they sit at -Y).
BONES = {
    "hips": (1, "hips"),
    "r_thigh": (2, "thigh_l"), "l_thigh": (3, "thigh_r"), "spine": (4, "spine"),
    "chest": (5, "chest"), "neck": (6, "neck"), "head": (7, "head"),
    "r_shin": (8, "shin_l"), "l_shin": (9, "shin_r"),
    "r_arm": (10, "upperarm_l"), "r_fore": (11, "forearm_l"),
    "l_arm": (12, "upperarm_r"), "l_fore": (13, "forearm_r"),
    "r_foot": (14, "foot_l"), "l_foot": (15, "foot_r"),
    "r_hand": (18, "hand_l"), "l_hand": (19, "hand_r"),
}
KNEES = {"r_shin": (16, "shin_l"), "l_shin": (17, "shin_r")}  # half the bend


def both(part, x, y=0.0, z=0.0):
    """The same on both sides, mirrored."""
    return {"r_" + part: (x, y, z), "l_" + part: (x, -y, -z)}


def pose(*dicts):
    out = {}
    for d in dicts:
        out.update(d)
    return out


# arms hang straight from the model's A-pose with z = +-14
def chop(spine, chest, arm, fore, thigh, shin, grip=9.0):
    return pose({"spine": (spine, 0, 0), "chest": (chest, 0, 0), "head": (-spine * 0.4, 0, 0)},
                {"r_arm": (arm, 0, 14 + grip), "l_arm": (arm, 0, -14 - grip)},
                both("fore", fore), both("thigh", thigh), both("shin", shin),
                both("foot", -(thigh + shin)))


CLIPS = {
    "chop": {
        "length": 1.5, "speed": 1.0,
        "about": "two-handed axe stroke at the chopping block",
        "keys": [
            (0.00, chop(14, 6, -38, -30, -14, 24), (0, -0.04, 0), "smooth"),
            (0.55, chop(-9, -6, -122, -52, -6, 10), (0, -0.01, -0.02), "smooth"),
            (0.78, chop(31, 12, -52, -8, -24, 40), (0, -0.09, 0.04), "linear"),
            (1.00, chop(33, 13, -46, -12, -24, 40), (0, -0.09, 0.04), "smooth"),
            (1.50, chop(14, 6, -38, -30, -14, 24), (0, -0.04, 0), "smooth"),
        ],
    },
    "gather": {
        "length": 2.4, "speed": 1.0,
        "about": "squatting to work at something on the ground",
        "keys": [(t, pose({"spine": (26 + lean, 0, 0), "chest": (10, 0, 0), "head": (-6, 0, 0),
                           "neck": (-4, 0, 0),
                           "r_arm": (-58 + r, 0, 10), "l_arm": (-58 + l, 0, -10),
                           "r_fore": (-28 - r, 0, 0), "l_fore": (-28 - l, 0, 0)},
                          {"r_thigh": (-98, 0, -7), "l_thigh": (-86, 0, 7)},
                          {"r_shin": (132, 0, 0), "l_shin": (124, 0, 0)},
                          {"r_foot": (-30, 0, 0), "l_foot": (-34, 0, 0)}),
                  (0, -0.47, -0.05), "smooth")
                 for t, lean, r, l in ((0.0, 0, 0, 0), (0.6, 4, -12, 8), (1.2, 0, 8, -12),
                                       (1.8, 5, -8, -8), (2.4, 0, 0, 0))],
    },
    "bench": {
        "length": 4.0, "speed": 1.0,
        "about": "sitting on the log at the fire, leaning forward, hands on the wood beside her",
        # at ease: leaning FORWARD with a round back, hands beside her on the
        # log - never a hollow back
        "keys": [(t, pose({"hips": (4, 0, 0), "spine": (12 + b_, 0, 0),
                           # the neck comes back up: the head sits over the shoulders
                           "chest": (14 + b_, 0, 0), "neck": (-28, 0, 0), "head": (-2, h, 0),
                           # (arms: solved below, palms on the log)
                           "r_arm": (0, 0, 0), "l_arm": (0, 0, 0),
                           "r_fore": (0, 0, 0), "l_fore": (0, 0, 0)},
                          # legs let out in front, not quite alike
                          {"r_thigh": (-112, 0, -9), "l_thigh": (-105, 0, 8)},
                          {"r_shin": (74, 0, 0), "l_shin": (56, 0, 0)},
                          {"r_foot": (20, 0, 0), "l_foot": (30, 0, 0)}),
                  (0, -0.749, 0), "smooth")
                 for t, b_, h in ((0.0, 0, 0), (1.3, 1.6, 4), (2.7, 0, -4), (4.0, 0, 0))],
    },
    "wave": {
        "length": 1.6, "speed": 1.0,
        "about": "calling him over with a raised hand",
        "keys": [(t, pose({"head": (-3, 0, 0), "chest": (-2, 0, 0),
                           "r_arm": (-16, 0, z), "r_fore": (-12, 0, fz),
                           "l_arm": (0, 0, -12)}),
                  (0, 0, 0), "smooth")
                 for t, z, fz in ((0.0, -138, -20), (0.4, -146, 18), (0.8, -138, -26),
                                  (1.2, -146, 18), (1.6, -138, -20))],
    },
}

# --- her rig in Blender, to solve and to preview
arm = next(o for o in bpy.data.objects if o.type == "ARMATURE")
body = max((o for o in bpy.data.objects if o.type == "MESH"), key=lambda o: len(o.data.vertices))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from blender_hands import bind_hands, hand_axes
from blender_head import weight_head

bind_hands(body, arm)  # as the exported model has them
weight_head(body)  # or the preview shows a face hanging on the chest
# engine (X left, Y up, Z ahead) -> her Blender axes (+X ahead, +Y left, +Z up)
M = Matrix(((0, 0, 1), (1, 0, 0), (0, 1, 0)))


def rot(deg):
    x, y, z = (math.radians(v) for v in deg)
    return (Matrix.Rotation(x, 3, "X") @ Matrix.Rotation(y, 3, "Y") @ Matrix.Rotation(z, 3, "Z"))


def apply(p, off):
    for pb in arm.pose.bones:
        pb.matrix_basis = Matrix.Identity(4)
    for bone, deg in p.items():
        pb = arm.pose.bones[BONES[bone][1]]
        rest = pb.bone.matrix_local.to_3x3()
        delta = M @ rot(deg) @ M.inverted()
        pb.matrix_basis = (rest.inverted() @ delta @ rest).to_4x4()
    arm.location = M @ (Vector(off) / 1.15)
    bpy.context.view_layer.update()


def rest_palms(clip, log_top, apart):
    """Arm angles that put both palms on the log, `apart` m from her middle,
    by a search on her own rig (mirrored for the left arm)."""
    _, first, off, _ = clip["keys"][0]
    hips = arm.pose.bones["hips"].bone.head_local
    axis_x, axis_z = hips.x, 0.13 / 1.15 - 0.85  # the log's axis, sideways

    def clearance(names):
        """How far (m) the lowest of these bones' flesh is over the round log."""
        evaluated = body.evaluated_get(bpy.context.evaluated_depsgraph_get())
        mesh = evaluated.to_mesh()
        groups = {body.vertex_groups[n].index for n in names}
        gap = min(
            math.hypot(w.x - axis_x, w.z - axis_z) * 1.15 - 0.17
            for w in (evaluated.matrix_world @ mesh.vertices[v.index].co
                      for v in body.data.vertices
                      if any(g.group in groups and g.weight > 0.9 for g in v.groups))
            if w.z > axis_z)
        evaluated.to_mesh_clear()
        return gap

    # her height comes from the hip joint: measured on the mesh, the flesh of
    # her seat ends 9 cm under it, and gives 1.5 cm on the wood
    apply(first, off)
    seat_top = axis_z + 0.17 / 1.15
    hip_at = (arm.matrix_world @ arm.pose.bones["hips"].head).z
    # cap at the authored seat height: raising to the formula seat put the
    # palm targets out of arm reach on the seated-arm rig (2026-12-13).
    off = (off[0], min(off[1], round(off[1] + (seat_top + (0.091 - 0.015) / 1.15 - hip_at) * 1.15, 3)), off[2])
    print("bench body at %.3f" % off[1])
    # the engine lays the model out at 1.15, feet at 0, then lowers the body
    # right beside her seat, on the curve of the round log (its axis is 13 cm
    # up and 17 cm under its top), the wrist a finger's width over the wood
    ahead = 0.02
    under = math.sqrt(0.17 ** 2 - ahead ** 2)
    z = (log_top - 0.17 + under + 0.025 - off[1]) / 1.15 - 0.85
    target = Vector((hips.x + ahead, -apart / 1.15, z))

    # each arm for itself: the two are not quite alike in the rig
    solved = {}
    for part, fore, bone, way in (("r_arm", "r_fore", "hand_l", 1.0),
                                  ("l_arm", "l_fore", "hand_r", -1.0)):
        aim = Vector((target.x, target.y * way, target.z))

        def arms(v):
            return {part: (v[0], 0, v[1] * way), fore: (v[2], 0, v[3] * way)}

        def cost(v):
            apply({**first, **arms(v)}, off)
            palm = arm.pose.bones[bone].head  # the wrist: the hand lies flat from there
            # a slightly bent elbow and an untwisted forearm read as at ease
            return (palm - aim).length + 0.0006 * abs(v[2] + 14) + 0.0004 * abs(v[3])

        lo, hi = (-10, -40, -45, -15), (50, 20, -2, 15)
        best = [10.0, -5.0, -14.0, 0.0]
        score, step = cost(best), 12.0
        while step > 0.4:
            moved = False
            for k in range(4):
                for sign in (1, -1):
                    trial = list(best)
                    trial[k] = min(hi[k], max(lo[k], trial[k] + sign * step))
                    c = cost(trial)
                    if c < score:
                        best, score, moved = trial, c, True
            if not moved:
                step *= 0.5
        apply({**first, **arms(best)}, off)
        print("bench", part, [round(a, 1) for a in best], "wrist off by %.3f m"
              % (arm.pose.bones[bone].head - aim).length)
        solved.update(arms([round(a, 2) for a in best]))
    apply({**first, **solved}, off)
    for key, side, out in (("r_hand", "l", -1.0), ("l_hand", "r", 1.0)):
        # palm down, fingers out along the log and a little back
        fingers, normal = hand_axes(body, arm, side)
        want_f = Vector((-0.3, out, -0.16)).normalized()
        want_n = Vector((0.0, 0.0, -1.0))

        def basis(f, n):
            return Matrix((f, n, f.cross(n))).transposed()

        world = basis(want_f, want_n) @ basis(fingers, normal).inverted()
        pb = arm.pose.bones[f"hand_{side}"]
        parent = (pb.parent.matrix.to_3x3()
                  @ pb.parent.bone.matrix_local.to_3x3().inverted())
        local = M.inverted() @ (parent.inverted() @ world) @ M
        solved[key] = tuple(round(math.degrees(a), 2) for a in local.to_euler("ZYX"))
        print("bench", key, solved[key])
    apply({**first, **solved}, off)
    print("bench palms over the log: %.3f %.3f m" % (clearance(("hand_l",)), clearance(("hand_r",))))
    clip["keys"] = [(t, {**p, **solved}, off, e) for t, p, _, e in clip["keys"]]


rest_palms(CLIPS["bench"], 0.30, 0.28)

# --- the .anim files
for name, clip in CLIPS.items():
    bones = sorted({b for _, p, _, _ in clip["keys"] for b in p}, key=lambda b: BONES[b][0])
    tracks = []
    for bone in bones:
        keys = [{"t": t, "rot": [round(v, 2) for v in p.get(bone, (0, 0, 0))], "ease": e}
                for t, p, _, e in clip["keys"]]
        tracks.append({"bone": BONES[bone][0], "name": BONES[bone][1], "keys": keys})
        if bone in KNEES:
            tracks.append({"bone": KNEES[bone][0], "name": KNEES[bone][1] + "_knee",
                           "keys": [{"t": k["t"], "rot": [round(v * 0.5, 2) for v in k["rot"]],
                                     "ease": k["ease"]} for k in keys]})
    data = {
        "format": "vf-anim/1", "name": name, "description": clip["about"],
        "layer": "micro/sophia.glb", "length": clip["length"], "fps": 30, "loop": True,
        "clock": "time", "speed": clip["speed"], "stride": 0.9, "blendIn": 0.25,
        "body": [{"t": t, "offset": list(o), "heading": 0, "ease": e}
                 for t, _, o, e in clip["keys"]],
        "tracks": tracks,
    }
    path = os.path.join(out_dir, f"sophia_{name}.anim")
    with open(path + ".tmp", "w") as f:
        json.dump(data, f, indent=1)
    os.replace(path + ".tmp", path)
    print("wrote", path)

if not preview:
    sys.exit(0)

# --- the same poses on her Blender rig
for o in bpy.data.objects:
    if o.type == "MESH" and o.name != max((m for m in bpy.data.objects if m.type == "MESH"),
                                          key=lambda m: len(m.data.vertices)).name:
        o.hide_render = True



scene = bpy.context.scene
scene.render.engine = "CYCLES"
scene.cycles.samples, scene.cycles.device, scene.cycles.use_denoising = 8, "CPU", False
scene.render.resolution_x, scene.render.resolution_y = 300, 420
world = bpy.data.worlds.new("w")
scene.world = world
world.use_nodes = True
world.node_tree.nodes["Background"].inputs[0].default_value = (0.6, 0.65, 0.75, 1)
sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
scene.collection.objects.link(sun)
sun.data.energy, sun.rotation_euler = 3, (math.radians(45), math.radians(30), 0)
cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
scene.collection.objects.link(cam)
scene.camera = cam
cam.data.lens = 55
cam.location = Vector((2.9, -2.6, 0.5))
cam.rotation_euler = (Vector((0, 0, -0.1)) - cam.location).to_track_quat("-Z", "Y").to_euler()
bpy.ops.mesh.primitive_cylinder_add(radius=0.17 / 1.15, depth=1.6, rotation=(math.radians(90), 0, 0))
log = bpy.context.object
# its axis 13 cm over the ground, so the top is at 30 cm
log.location = (arm.pose.bones["hips"].bone.head_local.x, 0, 0.13 / 1.15 - 0.85)
for name, clip in CLIPS.items():
    if len(args) > 2 and name != args[2]:
        continue
    log.hide_render = name != "bench"
    for k, (t, p, off, _) in enumerate(clip["keys"][:4]):
        # the bench from the side and from the front, the rest at three quarters
        if name == "bench":
            cam.location = Vector((0.1, -3.6, 0.0) if k % 2 == 0 else (3.6, -0.7, 0.4))
        else:
            cam.location = Vector((2.9, -2.6, 0.5))
        cam.rotation_euler = (Vector((0, 0, -0.35 if name == "bench" else -0.1))
                              - cam.location).to_track_quat("-Z", "Y").to_euler()
        apply(p, off)
        scene.render.filepath = os.path.join(preview, f"{name}{k}.png")
        bpy.ops.render.render(write_still=True)
