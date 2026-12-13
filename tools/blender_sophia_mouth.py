"""Sophia's mouth, the Blender half (rig and model edits).

    env PATH=/usr/bin:/bin blender -b scenery/LighthouseIsle/micro/sophia.blend \
        --python tools/blender_sophia_mouth.py -- OUT.glb

Moves the jaw bone to a hinge below the ear, models upper and lower teeth and a
tongue behind the lips, and exports with tangents. The .blend is only read.
tools/mouth_cut.py then slits the lips (run it on OUT.glb, last).

Vertex attributes written for the engine and the cut:
  _JAW   share of the jaw swing (teeth and tongue here, skin by mouth_cut.py)
  _PART  1 for teeth and tongue, so the cut leaves them alone
Blender is Z-up with the face looking along +X.
"""
import math
import os
import sys

import bpy
from mathutils import Vector

HINGE = Vector((-0.005, 0.0, 0.700))  # jaw pivot
LIP_Z = 0.6346                        # where the lips meet
MID_Y = -0.003                        # the mouth's own centre line

out_path = sys.argv[sys.argv.index("--") + 1]
arm = next(o for o in bpy.data.objects if o.type == "ARMATURE")
body = max((o for o in bpy.data.objects if o.type == "MESH"), key=lambda o: len(o.data.vertices))

# --- rig: the hinge a jaw turns on sits back under the ear, not at the nose
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode="EDIT")
jaw = arm.data.edit_bones["jaw"]
tip = Vector((0.075, 0.0, 0.610))     # chin
jaw.use_connect = False
jaw.head, jaw.tail = HINGE, tip
bpy.ops.object.mode_set(mode="OBJECT")

# --- rig: wrists that bend
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from blender_hands import bind_hands

bind_hands(body, arm)

# --- rig: the head moves with the head. The scanned weights hang her face 70 %
# on the chest, so a turned or bowed head left the face (and the teeth) behind.
# From the jaw line up everything follows the head bone, blending into the neck;
# the shoulders stay where they are.
head_group = body.vertex_groups["head"]
neck_group = body.vertex_groups["neck"]


def ramp(a, b, x):
    t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)



# Hair locks are separate pieces hanging from the scalp: they blend by height at
# any distance from the middle, or a turned head would part them at one line.
import bmesh

bm = bmesh.new()
bm.from_mesh(body.data)
bm.verts.ensure_lookup_table()
at = {}
for v in bm.verts:
    at.setdefault((round(v.co.x, 5), round(v.co.y, 5), round(v.co.z, 5)), []).append(v.index)
twins = {i: group for group in at.values() for i in group}  # across UV seams
seen, islands = set(), []
for v in bm.verts:
    if v.index in seen:
        continue
    stack, isle = [v.index], []
    seen.add(v.index)
    while stack:
        a = stack.pop()
        isle.append(a)
        for o in [e.other_vert(bm.verts[a]).index for e in bm.verts[a].link_edges] + twins[a]:
            if o not in seen:
                seen.add(o)
                stack.append(o)
    islands.append(isle)
trunk = max(islands, key=len)
hair = {i for isle in islands if isle is not trunk
        and max(bm.verts[i].co.z for i in isle) > 0.66 for i in isle}
bm.free()
print("rig: hair pieces cover", len(hair), "vertices")

changed = 0
for v in body.data.vertices:
    z = v.co.z
    if z <= 0.515:
        continue
    # skin keeps the shoulders: the further out, the less it follows the head
    reach = 1.0 if v.index in hair or z >= 0.62 else 1.0 - ramp(0.09, 0.14, abs(v.co.y))
    if reach <= 0.0:
        continue
    to_head = ramp(0.565, 0.605, z) * reach
    to_neck = ramp(0.515, 0.565, z) * (1.0 - to_head) * reach
    keep = 1.0 - to_head - to_neck
    old = [(g.group, g.weight) for g in v.groups]
    total = sum(w for _, w in old) or 1.0
    new = {i: w / total * keep for i, w in old}
    new[head_group.index] = new.get(head_group.index, 0.0) + to_head
    new[neck_group.index] = new.get(neck_group.index, 0.0) + to_neck
    for i, _ in old:
        body.vertex_groups[i].remove([v.index])
    for i, w in new.items():
        if w > 0.001:
            body.vertex_groups[i].add([v.index], w, "REPLACE")
    changed += 1
print("rig: re-weighted", changed, "head and neck vertices")

# --- texels of the albedo for enamel, gum and tongue
image = max((i for i in bpy.data.images if i.size[0] >= 1024 and "Color" in i.name),
            key=lambda i: i.size[0])
W, H = image.size
import numpy as np

pix = np.empty(W * H * 4, dtype=np.float32)
image.pixels.foreach_get(pix)
pix = pix.reshape(H, W, 4)
# Flat patches painted where no triangle of the atlas lives, so teeth, gum,
# tongue and the dark of the mouth have their own colours.
CELL = 64
grid_w, grid_h = W // CELL, H // CELL
used = np.zeros((grid_h, grid_w), dtype=bool)
me = body.data
uv_all = np.empty(len(me.loops) * 2, dtype=np.float32)
me.uv_layers.active.data.foreach_get("uv", uv_all)
uv_all = uv_all.reshape(-1, 2)
for poly in me.polygons:
    q = uv_all[poly.loop_start: poly.loop_start + poly.loop_total] % 1.0
    lo = np.floor(q.min(0) * (grid_w, grid_h)).astype(int)
    hi = np.floor(q.max(0) * (grid_w, grid_h)).astype(int)
    used[max(lo[1], 0): hi[1] + 1, max(lo[0], 0): hi[0] + 1] = True
colours = {"tooth": (186, 170, 150), "gum": (150, 78, 76), "tongue": (166, 86, 86), "dark": (40, 14, 14)}
free = []
for gy in range(1, grid_h - 3):
    for gx in range(1, grid_w - 3):
        if not used[gy - 1: gy + 3, gx - 1: gx + 3].any():
            free.append((gx, gy))
            used[gy - 1: gy + 3, gx - 1: gx + 3] = True
        if len(free) == len(colours):
            break
    if len(free) == len(colours):
        break
assert len(free) == len(colours), "no free room in the atlas"
uvs_of = {}
for (name, rgb), (gx, gy) in zip(colours.items(), free):
    pix[gy * CELL: (gy + 2) * CELL, gx * CELL: (gx + 2) * CELL, :3] = np.array(rgb) / 255.0
    uvs_of[name] = ((gx + 1) * CELL / W, (gy + 1) * CELL / H)
    print("patch", name, "at cell", gx, gy)
image.pixels.foreach_set(pix.ravel())
image.pack()
uv_tooth, uv_gum, uv_tongue = uvs_of["tooth"], uvs_of["gum"], uvs_of["tongue"]


def skin_front(y):
    """x of the outermost skin at the lip line, seen from the front."""
    hits = []
    for dz in (-0.004, 0.0, 0.004):
        ok, loc, _, _ = body.ray_cast(Vector((0.4, y, LIP_Z + dz)), Vector((-1, 0, 0)))
        if ok:
            hits.append(loc.x)
    return min(hits) if hits else 0.105


verts, faces, uvs, jaws = [], [], [], []


def grid(rows, cols, point, uv, weight, flip=False):
    base = len(verts)
    for r in range(rows):
        for c in range(cols):
            verts.append(point(r / (rows - 1), c / (cols - 1)))
            jaws.append(weight)
    for r in range(rows - 1):
        for c in range(cols - 1):
            a = base + r * cols + c
            quad = [a, a + 1, a + cols + 1, a + cols]
            faces.append(quad[::-1] if flip else quad)
            uvs.append(uv)


HALF = 0.021
front = {k: skin_front(MID_Y + k * HALF) for k in (-1.0, -0.5, 0.0, 0.5, 1.0)}
mid_x = front[0.0]


def arch(s, depth):
    """A point of the dental arch, s in -1..1, `depth` behind the lips."""
    y = MID_Y + s * HALF
    return mid_x - depth - 0.011 * s * s, y


for upper in (True, False):
    z0 = LIP_Z + 0.0016 if upper else LIP_Z - 0.0085
    z1 = LIP_Z - 0.0042 if upper else LIP_Z - 0.0028
    depth = 0.0075 if upper else 0.0118
    weight = 0.0 if upper else 0.29
    teeth = 10
    span = 1.0 if upper else 0.82  # the lower arch is narrower
    for t in range(teeth):
        s0 = -1.0 + 2.0 * t / teeth + 0.003
        s1 = -1.0 + 2.0 * (t + 1) / teeth - 0.003

        def point(u, v, s0=s0, s1=s1, z0=z0, z1=z1, depth=depth, upper=upper, span=span):
            s = (s0 + (s1 - s0) * v) * span
            bulge = 0.0009 * math.sin(math.pi * v)
            x, y = arch(s, depth - bulge)
            z = z0 + (z1 - z0) * u
            edge = (u if upper else 1.0 - u)
            z += (0.0006 if upper else -0.0006) * edge * (abs(v - 0.5) * 2.0) ** 2
            return Vector((x, y, z))

        grid(3, 4, point, uv_tooth, weight, flip=upper)
    # gum behind and above (below) the row
    grid(2, 9, lambda u, v, z0=z0, depth=depth, upper=upper, span=span: Vector(
        (*arch((-1.0 + 2.0 * v) * span, depth + 0.0006 + 0.002 * u), z0 + (0.0022 if upper else -0.0022) * u)),
         uv_gum, weight, flip=not upper)


def tongue(u, v):
    s = (v - 0.5) * 2.0
    x = mid_x - 0.0115 - 0.018 * u
    y = MID_Y + s * 0.0135 * (0.55 + 0.45 * math.sin(math.pi * min(1.0, u + 0.35) * 0.5))
    z = LIP_Z - 0.0062 + 0.0030 * (1.0 - s * s) * math.sin(math.pi * min(1.0, u + 0.25))
    return Vector((x, y, z))


grid(6, 7, tongue, uv_tongue, 0.27)

mesh = bpy.data.meshes.new("mouth_parts")
mesh.from_pydata(verts, [], faces)
mesh.update()
layer = mesh.uv_layers.new(name=body.data.uv_layers.active.name)
for poly in mesh.polygons:
    for li in poly.loop_indices:
        layer.data[li].uv = uvs[poly.index]
    poly.use_smooth = True
if body.data.materials:
    mesh.materials.append(body.data.materials[0])
parts = bpy.data.objects.new("mouth_parts", mesh)
bpy.context.scene.collection.objects.link(parts)
parts.vertex_groups.new(name="head").add(range(len(verts)), 1.0, "REPLACE")

body_count = len(body.data.vertices)
for o, jw, part in ((body, None, 0.0), (parts, jaws, 1.0)):
    for name in ("_JAW", "_PART"):
        if name in o.data.attributes:
            o.data.attributes.remove(o.data.attributes[name])
        a = o.data.attributes.new(name, "FLOAT", "POINT")
        values = [part] * len(o.data.vertices) if name == "_PART" else (jw or [0.0] * len(o.data.vertices))
        a.data.foreach_set("value", values)

bpy.ops.object.select_all(action="DESELECT")
parts.select_set(True)
body.select_set(True)
bpy.context.view_layer.objects.active = body
bpy.ops.object.join()
print("joined: body", body_count, "+ mouth parts", len(verts), "=", len(body.data.vertices))

bpy.ops.object.select_all(action="DESELECT")
body.select_set(True)
arm.select_set(True)
bpy.context.view_layer.objects.active = arm
bpy.ops.export_scene.gltf(
    filepath=out_path, export_format="GLB", use_selection=True, export_skins=True,
    export_tangents=True, export_attributes=True, export_animations=False,
    export_yup=True, export_apply=False)
print("wrote", out_path)
