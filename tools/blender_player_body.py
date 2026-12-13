"""The first-person body, built in Blender from the scanned survivor.

    env PATH=/usr/bin:/bin blender -b scenery/LighthouseIsle/micro/sophia.blend \
        --python tools/blender_player_body.py -- assets/models/player_body.glb

The .blend is only read. Head, hair and neck are cut away (the camera sits
there), arms and waist are made heavier and the chest flat, shirt and trousers
get their own colours, and the skeleton keeps the joint names the game's
first-person poses use. Faces glTF +Z, feet at the origin.
"""
import math
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from blender_hands import bind_hands, curl_fingers  # noqa: E402

out_path = sys.argv[sys.argv.index("--") + 1]
arm = next(o for o in bpy.data.objects if o.type == "ARMATURE")
body = max((o for o in bpy.data.objects if o.type == "MESH"), key=lambda o: len(o.data.vertices))
CUT = 0.585          # model height of the cut (feet are at -0.85)
bind_hands(body, arm)  # the scan carries the hands on the forearms; give them their own bone
curl_fingers(body, arm)
# the scan's forearms are far too short (19 cm): draw them out, hands and all,
# so that the arms reach in front of the eyes at work
STRETCH = 0.065
for side in ("l", "r"):
    fore, hand = arm.data.bones[f"forearm_{side}"], arm.data.bones[f"hand_{side}"]
    a, along = fore.head_local.copy(), (hand.head_local - fore.head_local)
    length, along = along.length, along.normalized()
    gf, gh = (body.vertex_groups[f"{n}_{side}"].index for n in ("forearm", "hand"))
    for v in body.data.vertices:
        w = {g.group: g.weight for g in v.groups}
        total = sum(w.values()) or 1.0
        out = min(max((v.co - a).dot(along) / length, 0.0), 1.0)
        share = (w.get(gh, 0.0) + w.get(gf, 0.0) * out) / total
        if share > 0.0:
            v.co = v.co + along * (STRETCH * share)
    bpy.context.view_layer.objects.active = arm
    bpy.ops.object.mode_set(mode="EDIT")
    eb = arm.data.edit_bones
    step = along * STRETCH
    eb[f"hand_{side}"].use_connect = False
    eb[f"forearm_{side}"].tail += step
    eb[f"hand_{side}"].head += step
    eb[f"hand_{side}"].tail += step
    bpy.ops.object.mode_set(mode="OBJECT")
names = [g.name for g in body.vertex_groups]
bones = {b.name: (b.head_local.copy(), b.tail_local.copy()) for b in arm.data.bones}

# --- cut head and hair
bm = bmesh.new()
bm.from_mesh(body.data)
bm.verts.ensure_lookup_table()
# weld the UV-seam duplicates (UVs live on corners, so nothing is lost), then
# find the islands: hair locks are separate pieces hanging from the head
bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
bm.verts.ensure_lookup_table()
seen, islands = set(), []
for v in bm.verts:
    if v in seen:
        continue
    stack, isle = [v], []
    seen.add(v)
    while stack:
        a = stack.pop()
        isle.append(a)
        for o in [e.other_vert(a) for e in a.link_edges]:
            if o not in seen:
                seen.add(o)
                stack.append(o)
    islands.append(isle)
islands.sort(key=len, reverse=True)
doomed = [v for isle in islands[1:] if max(v.co.z for v in isle) > 0.40 for v in isle]
bmesh.ops.delete(bm, geom=doomed, context="VERTS")
geom = bm.verts[:] + bm.edges[:] + bm.faces[:]
bmesh.ops.bisect_plane(bm, geom=geom, plane_co=(0, 0, CUT), plane_no=(0, 0, 1), clear_outer=True)
print("cut: removed", len(doomed), "hair verts")


def hull(points):
    """2-D convex hull (monotone chain), counter-clockwise seen from above."""
    pts = sorted(set(points))

    def half(seq):
        out = []
        for q in seq:
            while len(out) > 1 and ((out[-1][0] - out[-2][0]) * (q[1] - out[-2][1])
                                    - (out[-1][1] - out[-2][1]) * (q[0] - out[-2][0])) <= 0:
                out.pop()
            out.append(q)
        return out

    return half(pts)[:-1] + half(pts[::-1])[:-1]


# a lid over the cut neck, so looking down never shows the inside
layer = bm.verts.layers.deform.active
uvl = bm.loops.layers.uv.active
rim = [v for v in bm.verts if abs(v.co.z - CUT) < 2e-3]
for lo, hi, sample_z in ((-0.19, 0.19, CUT), (0.19, 9.0, CUT), (-9.0, -0.19, CUT)):
    part = [v for v in rim if lo <= v.co.y < hi]
    if len(part) < 3:
        continue
    ring = hull([(v.co.x, v.co.y) for v in part])
    cx, cy = sum(q[0] for q in ring) / len(ring), sum(q[1] for q in ring) / len(ring)
    # one texel of shirt (torso) or skin (arms) colours the whole lid
    donor = min((v for v in bm.verts if v.link_loops and v.co.x > 0 and lo <= v.co.y < hi),
                key=lambda v: abs(v.co.z - sample_z) + abs(v.co.y - cy))
    texel = donor.link_loops[0][uvl].uv.copy()
    group = max(donor[layer].items(), key=lambda kv: kv[1])[0]
    lid = [bm.verts.new((x, y, CUT - 0.004)) for x, y in ring]
    mid = bm.verts.new((cx, cy, CUT + 0.012))
    for v in lid + [mid]:
        v[layer][group] = 1.0
    for i in range(len(lid)):
        face = bm.faces.new((lid[i], lid[(i + 1) % len(lid)], mid))
        for loop in face.loops:
            loop[uvl].uv = texel
    print("lid", len(ring), "points at y", round(cy, 2))

# --- a man's shape
deform = bm.verts.layers.deform.active


def weights(v):
    return {names[i]: w for i, w in v[deform].items()}


def smooth(a, b, x):
    t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)


GIRTH = {"upperarm": 1.30, "forearm": 1.26, "hand": 1.16}
BROAD = 0.032         # each shoulder and arm moves this far out
moved = {}
for v in bm.verts:
    w = weights(v)
    total = sum(w.values()) or 1.0
    new = v.co.copy()
    for side in ("l", "r"):
        for part, scale in GIRTH.items():
            share = w.get(f"{part}_{side}", 0.0) / total
            if share <= 0.0:
                continue
            a, b = bones[f"{part}_{side}"]
            axis = (b - a).normalized()
            foot = a + axis * (v.co - a).dot(axis)
            new += (v.co - foot) * (scale - 1.0) * share
    arm_share = sum(x for n, x in w.items() if n.split("_")[0] in GIRTH) / total
    torso = 1.0 - min(arm_share, 1.0)
    y, z = v.co.y, v.co.z
    # flat chest: press what sticks out in front back to a plane
    band = smooth(0.18, 0.28, z) * (1.0 - smooth(0.46, 0.55, z)) * (1.0 - smooth(0.13, 0.19, abs(y)))
    limit = 0.062
    if v.co.x > limit:
        new.x -= (v.co.x - limit) * 0.92 * band * torso
    # heavier waist, narrower hips
    waist = smooth(-0.02, 0.10, z) * (1.0 - smooth(0.22, 0.34, z))
    hips = smooth(-0.22, -0.10, z) * (1.0 - smooth(-0.02, 0.08, z))
    new.y += y * (0.26 * waist - 0.09 * hips) * torso
    side_ = 1.0 if y > 0 else -1.0
    broad = smooth(0.10, 0.36, z) * smooth(0.03, 0.15, abs(y))
    new.y += side_ * BROAD * (broad * torso + min(arm_share, 1.0))
    new.x += v.co.x * 0.14 * waist * torso
    moved[v] = new
for v, co in moved.items():
    v.co = co
bm.to_mesh(body.data)
bm.free()
body.data.update()
# the arm bones move out with the shoulders
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode="EDIT")
for eb in arm.data.edit_bones:
    part = eb.name.split("_")[0]
    if part in GIRTH or part == "clavicle":
        step = Vector((0, BROAD if eb.head.y > 0 or eb.tail.y > 0 else -BROAD, 0))
        eb.use_connect = False
        if part != "clavicle":
            eb.head += step
        eb.tail += step
bpy.ops.object.mode_set(mode="OBJECT")
bones = {b.name: (b.head_local.copy(), b.tail_local.copy()) for b in arm.data.bones}

# --- shirt and trousers in his own colours
images = [i for i in bpy.data.images if i.size[0] >= 1024]
albedo = next(i for i in images if "Color" in i.name)
normal = next((i for i in images if "Normal" in i.name), None)
for img in images:
    img.scale(2048, 2048)
W, H = albedo.size
pix = np.empty(W * H * 4, dtype=np.float32)
albedo.pixels.foreach_get(pix)
pix = pix.reshape(H, W, 4)
me = body.data
uv = np.empty(len(me.loops) * 2, dtype=np.float32)
me.uv_layers.active.data.foreach_get("uv", uv)
uv = uv.reshape(-1, 2)
cloth = np.zeros((H, W), dtype=np.uint8)  # 1 shirt, 2 trousers


def paint_mask(tri, value):
    p = (tri % 1.0) * (W, H)
    x0, y0 = np.floor(p.min(0) - 1).astype(int)
    x1, y1 = np.ceil(p.max(0) + 1).astype(int)
    if x1 - x0 > 600 or y1 - y0 > 600:
        return
    x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, W - 1), min(y1, H - 1)
    if x1 <= x0 or y1 <= y0:
        return
    X, Y = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
    (ax, ay), (bx, by), (cx, cy) = p
    den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
    if abs(den) < 1e-9:
        return
    l0 = ((by - cy) * (X - cx) + (cx - bx) * (Y - cy)) / den
    l1 = ((cy - ay) * (X - cx) + (ax - cx) * (Y - cy)) / den
    inside = (l0 >= -0.08) & (l1 >= -0.08) & (l0 + l1 <= 1.08)
    cloth[y0:y1 + 1, x0:x1 + 1][inside] = value


arm_groups = {i for i, n in enumerate(names) if n.split("_")[0] in ("upperarm", "forearm", "hand")}
for poly in me.polygons:
    z = sum(me.vertices[i].co.z for i in poly.vertices) / len(poly.vertices)
    on_arm = 0.0
    for i in poly.vertices:
        on_arm += sum(g.weight for g in me.vertices[i].groups if g.group in arm_groups)
    if on_arm / len(poly.vertices) > 0.35 or z < -0.66:
        continue  # skin and boots stay
    value = 1 if z > 0.07 else 2
    loops = list(range(poly.loop_start, poly.loop_start + poly.loop_total))
    for k in range(1, len(loops) - 1):
        paint_mask(uv[[loops[0], loops[k], loops[k + 1]]].astype(float), value)

rgb = pix[..., :3]
lum = rgb @ np.array([0.30, 0.59, 0.11], dtype=np.float32)
# olive cloth only: green at least as strong as red (skin and leather are redder)
olive = (rgb[..., 1] > rgb[..., 0] * 0.90) & (rgb[..., 1] > rgb[..., 2])
for value, tint in ((1, (0.78, 0.98, 1.24)), (2, (1.22, 0.98, 0.72))):
    where = (cloth == value) & olive
    rgb[where] = np.clip(lum[where, None] * np.array(tint, dtype=np.float32), 0, 1)
    print("recoloured", value, int(where.sum()), "texels")
pix[..., :3] = rgb
albedo.pixels.foreach_set(pix.ravel())
albedo.pack()
if normal:
    normal.pack()

# --- the game's conventions: facing glTF +Z (Blender -Y); "_l" ends up on -X,
# as tools/gen_player_body.py had it and the sitting pose expects
turn = Matrix.Rotation(-math.pi / 2, 4, "Z")
for o in (arm, body):
    o.data.transform(turn)
lift = Matrix.Translation((0, 0, 0.85))
for o in (arm, body):
    o.data.transform(lift)
for o in bpy.context.scene.objects:
    o.select_set(False)
body.select_set(True)
arm.select_set(True)
bpy.context.view_layer.objects.active = arm
bpy.ops.export_scene.gltf(
    filepath=out_path, export_format="GLB", use_selection=True, export_skins=True,
    export_tangents=True, export_animations=False, export_yup=True, export_apply=False,
    export_image_format="JPEG", export_jpeg_quality=92)
print("wrote", out_path, len(body.data.vertices), "verts")
