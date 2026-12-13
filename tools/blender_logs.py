"""The cut wood's shapes (run by tools/isle_logs.py).

Built with Blender's Z up and Y pointing to the engine's -Z. A sawn end takes
its outline from the photographed log end, so bark rim and rings meet the edge
of the model exactly; the bark side is pressed in and out after the bark
photo's own furrows.
"""
import json
import math
import random
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector
from mathutils import noise as mnoise

name, base, out = sys.argv[sys.argv.index("--") + 1:]
info = json.load(open(base + ".json"))
ENDS = info["ends"]
colour = bpy.data.images.load(base + "_color.jpg")
normal = bpy.data.images.load(base + "_normal.png")
normal.colorspace_settings.name = "Non-Color"

# atlas tiles as (left, bottom) in Blender's UV square
BARK, END_A, END_B, SPLIT = (0.0, 0.5), (0.5, 0.5), (0.0, 0.0), (0.5, 0.0)
PAD = 0.004

mesh_verts, mesh_faces, mesh_uvs = [], [], []


def in_tile(tile, u, v):
    return (tile[0] + PAD + u * (0.5 - 2 * PAD), tile[1] + PAD + v * (0.5 - 2 * PAD))


def add(points, uvs, faces):
    n = len(mesh_verts)
    mesh_verts.extend(points)
    for f in faces:
        mesh_faces.append([n + i for i in f])
        mesh_uvs.append([uvs[i] for i in f])


def outline(end, a):
    """The photographed log's radius (1 = mean) at angle a."""
    radii = ENDS[end]["radii"]
    t = (a / (2 * math.pi)) % 1.0 * len(radii)
    i = int(t)
    return radii[i % len(radii)] + (t - i) * (radii[(i + 1) % len(radii)] - radii[i % len(radii)])


def log(place, radius, length, end_lo=0, end_hi=0, spin=0.0, half=False, seed=0, sides=56):
    """A log along local Z from 0 to `length`, moved by `place`. `half` keeps
    the x >= 0 side and shows the split wood."""
    rng = random.Random(seed)
    shift = Vector((rng.uniform(0, 40), rng.uniform(0, 40), rng.uniform(0, 40)))
    a0, a1 = (-math.pi / 2, math.pi / 2) if half else (0.0, 2 * math.pi)
    n = sides // 2 if half else sides
    angles = [a0 + (a1 - a0) * k / n for k in range(n + 1)]
    rings = max(6, int(length / 0.016))

    def shape(a, z):
        """Radius of the bark at this place."""
        along = z / length
        r = radius * (outline(end_lo, a + spin) * (1 - along) + outline(end_hi, a + spin) * along)
        p = Vector((math.cos(a) * radius, math.sin(a) * radius, z)) + shift
        ridge = mnoise.noise(Vector((p.x * 55, p.y * 55, p.z * 14)))
        plate = mnoise.noise(p * 24)
        return r * (1.0 + 0.045 * ridge + 0.03 * plate)

    # the bark, in bands as long as one turn of the photo so it is not stretched
    around = 2 * math.pi * radius
    band = max(1, math.ceil(length / around))
    lift = rng.random() * 0.3
    for b in range(band):
        z0, z1 = length * b / band, length * (b + 1) / band
        steps = max(2, int(rings / band))
        pts, uvs, faces = [], [], []
        for j in range(steps + 1):
            z = z0 + (z1 - z0) * j / steps
            bevel = 0.985 if z < 1e-6 or z > length - 1e-6 else 1.0
            for a in angles:
                r = shape(a, z) * bevel
                pts.append(place @ Vector((r * math.cos(a), r * math.sin(a), z)))
                v = (z - z0) / around
                uvs.append(in_tile(BARK, (a - a0) / (2 * math.pi), (v + lift) if v + lift <= 1 else v))
        for j in range(steps):
            for k in range(n):
                i = j * (n + 1) + k
                faces.append([i, i + 1, i + n + 2, i + n + 1])
        add(pts, uvs, faces)

    # the sawn ends
    for z, end, up in ((0.0, end_lo, False), (length, end_hi, True)):
        tile = END_A if end == 0 else END_B
        grow = ENDS[end]["tile"]
        fracs = (0.0, 0.3, 0.6, 0.85, 1.0)
        pts, uvs, faces = [], [], []
        for f in fracs:
            for a in angles:
                r = shape(a, z) * 0.985 * f
                # a saw leaves the face not quite flat
                dz = 0.0025 * mnoise.noise(Vector((r * math.cos(a) * 40, r * math.sin(a) * 40, seed + z)))
                pts.append(place @ Vector((r * math.cos(a), r * math.sin(a), z + (dz if f < 1 else 0))))
                flip = 1.0 if up else -1.0  # seen from outside, not mirrored
                q = outline(end, a + spin) * f * grow
                uvs.append(in_tile(tile, 0.5 + q * math.cos((a + spin) * flip),
                                   0.5 + q * math.sin((a + spin) * flip)))
        for j in range(len(fracs) - 1):
            for k in range(n):
                i = j * (n + 1) + k
                quad = [i, i + n + 1, i + n + 2, i + 1]
                if j == 0:
                    quad = [i, i + n + 1, i + n + 2]
                faces.append(quad if up else quad[::-1])
        add(pts, uvs, faces)

    # the split face, torn along the fibres
    if half:
        cols, rows = 12, rings
        pts, uvs, faces = [], [], []
        for j in range(rows + 1):
            z = length * j / rows
            top, bot = shape(a1, z) * 0.99, shape(a0, z) * 0.99
            for k in range(cols + 1):
                y = -bot + (top + bot) * k / cols
                inner = 0 < k < cols and 0 < j < rows
                x = 0.009 * mnoise.noise(Vector((0.3 + seed, y * 60, z * 9))) if inner else 0.0
                pts.append(place @ Vector((x, y, z)))
                uvs.append(in_tile(SPLIT, k / cols, j / rows * min(1.0, length / (2 * radius))))
        for j in range(rows):
            for k in range(cols):
                i = j * (cols + 1) + k
                faces.append([i, i + cols + 1, i + cols + 2, i + 1])
        add(pts, uvs, faces)


def standing(x, y, z=0.0, turn=0.0):
    return Matrix.Translation((x, y, z)) @ Matrix.Rotation(turn, 4, "Z")


def lying(x, y, z, length, heading=0.0, roll=0.0):
    """Lying on its side, the middle at (x, y, z), its axis towards `heading`."""
    return (Matrix.Translation((x, y, z)) @ Matrix.Rotation(heading, 4, "Z")
            @ Matrix.Rotation(math.pi / 2, 4, "X") @ Matrix.Rotation(roll, 4, "Z")
            @ Matrix.Translation((0, 0, -length / 2)))


if name == "isle_round":
    log(standing(0, 0), 0.11, 0.30, 1, 0, seed=3)
elif name == "isle_round_half":
    log(standing(0, 0), 0.11, 0.30, 1, 0, half=True, seed=3)
elif name == "isle_woodpile":
    rng = random.Random(11)
    r, lift = 0.11, 0.12
    step, rise = 2 * r + 0.006, 1.76 * r
    k = 0
    for row, count in enumerate((7, 6, 5, 3)):
        start = -3 * step + row * step / 2
        for i in range(count):
            long_ = 0.32 + rng.uniform(-0.015, 0.02)
            log(lying(start + i * step, rng.uniform(-0.02, 0.02), lift + r + row * rise, long_,
                      roll=rng.uniform(0, 6.3)),
                r * rng.uniform(0.92, 1.04), long_, k % 2, (k + (k % 3 == 0)) % 2,
                spin=rng.uniform(0, 6.3), seed=20 + k, sides=40)
            k += 1
    for y in (-0.1, 0.1):  # the bearers that keep it out of the wet grass
        log(lying(0, y, lift / 2, 7 * step, heading=math.pi / 2), lift / 2, 7 * step,
            seed=80, sides=20)
    for x in (-3.5 * step - 0.035, 3.5 * step + 0.035):
        for y in (-0.1, 0.1):  # stakes driven into the ground
            log(standing(x, y), 0.03, lift + 0.56, seed=int(x * 9 + y * 70), sides=16)
elif name == "isle_chopblock":
    log(standing(0, 0), 0.27, 0.50, 1, 0, spin=1.1, seed=5, sides=96)
    for i, (x, y, heading, roll) in enumerate(((0.46, 0.12, 1.3, math.pi), (0.52, -0.2, 2.0, 2.4))):
        first = len(mesh_verts)
        log(lying(x, y, 0.0, 0.30, heading=heading, roll=roll), 0.11, 0.30, 0, 0,
            half=True, seed=40 + i, sides=40)
        # each piece rests on the ground, or the loader would lift the stump
        low_ = min(v.z for v in mesh_verts[first:])
        for v in mesh_verts[first:]:
            v.z -= low_

if name == "isle_benchlog":
    # the trunk by the fire, lying level (engine axis 0.819, 0, 0.574): one
    # height to sit on wherever along it. Its middle at the origin.
    d = Vector((0.819, -0.574, 0.0)).normalized()
    place = (Vector((0, 0, 1)).rotation_difference(d).to_matrix().to_4x4()
             @ Matrix.Translation((0, 0, -2.35 / 2)))
    log(place, 0.2, 2.35, 1, 0, spin=0.6, seed=9, sides=64)

me = bpy.data.meshes.new(name)
me.from_pydata([tuple(v) for v in mesh_verts], [], mesh_faces)
uv = me.uv_layers.new(name="UVMap")
for poly, corners in zip(me.polygons, mesh_uvs):
    poly.use_smooth = True
    for loop, t in zip(poly.loop_indices, corners):
        uv.data[loop].uv = t
me.update()
# stand it on the ground
low = min(v.co.z for v in me.vertices)
print("logs: %s lowest %.3f" % (name, low))
for v in me.vertices:
    v.co.z -= low

mat = bpy.data.materials.new("wood")
mat.use_nodes = True
nodes, links = mat.node_tree.nodes, mat.node_tree.links
bsdf = nodes["Principled BSDF"]
bsdf.inputs["Roughness"].default_value = 0.85
bsdf.inputs["Metallic"].default_value = 0.0
ct = nodes.new("ShaderNodeTexImage")
ct.image = colour
links.new(ct.outputs["Color"], bsdf.inputs["Base Color"])
nt = nodes.new("ShaderNodeTexImage")
nt.image = normal
nm = nodes.new("ShaderNodeNormalMap")
links.new(nt.outputs["Color"], nm.inputs["Color"])
links.new(nm.outputs["Normal"], bsdf.inputs["Normal"])
me.materials.append(mat)

for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
obj = bpy.data.objects.new(name, me)
bpy.context.scene.collection.objects.link(obj)
obj.select_set(True)
bpy.context.view_layer.objects.active = obj
bpy.ops.export_scene.gltf(filepath=out, export_format="GLB", use_selection=True,
                          export_tangents=True, export_animations=False, export_yup=True,
                          export_image_format="JPEG", export_jpeg_quality=92)
xs, ys, zs = ([v.co[i] for v in me.vertices] for i in range(3))
print("logs: %s size x %.3f up %.3f z %.3f, min %.3f %.3f, %d verts" %
      (name, max(xs) - min(xs), max(zs), max(ys) - min(ys), min(xs), -max(ys), len(me.vertices)))
