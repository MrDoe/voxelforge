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
from blender_hands import bind_hands, narrow_shoulders, stretch_forearms
from blender_head import weight_head
import blender_eyes
from blender_eyes import add_eyes, eye_picture
import blender_drystyle

bind_hands(body, arm)

# --- rig: the head moves with the head (blender_head.py)
weight_head(body)
stretch_forearms(body, arm)

# --- VF_DRY=1: the second model, her hair dry and combed back (blender_drystyle.py)
DRY = os.environ.get("VF_DRY") == "1"
# HEAD: the head the reference pictures show. The dry model has it, and with
# VF_HEAD=1 the wet one too, which keeps its own hair and body.
HEAD = DRY or os.environ.get("VF_HEAD") == "1"
if HEAD:
    import numpy as np

    colour = max((i for i in bpy.data.images if i.size[0] >= 1024 and "Color" in i.name),
                 key=lambda i: i.size[0])
    dry_pix = np.empty(colour.size[0] * colour.size[1] * 4, dtype=np.float32)
    colour.pixels.foreach_get(dry_pix)
    dry_pix = dry_pix.reshape(colour.size[1], colour.size[0], 4)
    dry_hair = blender_drystyle.DryHair(body, dry_pix, keep_hair=not DRY)
    del dry_pix

# --- surface: the scan is a loose soup of triangles with faceted normals of its
# own, which showed as flat patches on her skin and pin-prick cracks between
# them. Weld what lies together (UVs live on the corners and stay) and shade
# smoothly.
import bmesh

bm = bmesh.new()
bm.from_mesh(body.data)
before = len(bm.verts)
bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=7e-4)
for f in bm.faces:
    f.smooth = True
for e in bm.edges:
    e.smooth = True
bm.to_mesh(body.data)
print("surface: welded", before, "->", len(bm.verts), "vertices")
bm.free()
bpy.context.view_layer.objects.active = body
if body.data.has_custom_normals:
    bpy.ops.mesh.customdata_custom_splitnormals_clear()

# --- texels of the albedo for enamel, gum and tongue
image = max((i for i in bpy.data.images if i.size[0] >= 1024 and "Color" in i.name),
            key=lambda i: i.size[0])
W, H = image.size
import numpy as np

pix = np.empty(W * H * 4, dtype=np.float32)
# her face from the reference picture, where one has been made (same atlas)
skin = os.path.join(os.path.dirname(bpy.data.filepath), "sophia_skin.jpg")
if os.path.exists(skin):
    photo = bpy.data.images.load(skin)
    assert tuple(photo.size) == (W, H), "sophia_skin.jpg does not match the atlas"
    photo.pixels.foreach_get(pix)
    bpy.data.images.remove(photo)
    print("skin: taken from", os.path.basename(skin))
else:
    image.pixels.foreach_get(pix)
pix = pix.reshape(H, W, 4)
# Flat patches painted where no triangle of the atlas lives, so teeth, gum,
# tongue and the dark of the mouth have their own colours.
CELL = 64
grid_w, grid_h = W // CELL, H // CELL
used = np.zeros((grid_h, grid_w), dtype=bool)
# (her wet locks, set aside while the head is made, keep their places too)
for me in [body.data] + ([dry_hair.locks.data] if HEAD and not DRY else []):
    uv_all = np.empty(len(me.loops) * 2, dtype=np.float32)
    me.uv_layers.active.data.foreach_get("uv", uv_all)
    uv_all = uv_all.reshape(-1, 2)
    for poly in me.polygons:
        q = uv_all[poly.loop_start: poly.loop_start + poly.loop_total] % 1.0
        lo = np.floor(q.min(0) * (grid_w, grid_h)).astype(int)
        hi = np.floor(q.max(0) * (grid_w, grid_h)).astype(int)
        used[max(lo[1], 0): hi[1] + 1, max(lo[0], 0): hi[0] + 1] = True
me = body.data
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

# --- her teeth as the smiling picture shows them: a strip of the atlas, the
# upper row above, the lower below (kept as micro/sophia_teeth.png, so a build
# without the picture keeps them)
TEETH_W, TEETH_H = 768, 256
# where each upper tooth lies in that picture (1152 x 864), from her right
TOOTH_X = [380, 395, 430, 465, 507, 574, 640, 682, 717, 745, 772]
TOOTH_EDGE = [432, 440, 447, 451, 461, 461, 449, 447, 440, 435]
TOOTH_GUM = [388, 386, 384, 389, 386, 386, 389, 384, 386, 388]
# and each lower one: its sides, its biting edge and where the lip hides it
LOW_X = [423, 445, 473, 503, 537, 575, 613, 647, 677, 705, 727]
LOW_TOP = [432, 445, 458, 468, 472, 471, 472, 468, 456, 442]
LOW_BOTTOM = [446, 464, 478, 488, 494, 495, 493, 486, 474, 458]


def teeth_strip():
    path = os.path.join(os.path.dirname(bpy.data.filepath), "sophia_teeth.png")
    photo = os.environ.get("VF_SMILE_PHOTO")
    if photo:
        img = bpy.data.images.load(os.path.abspath(photo))
        w, h = img.size
        px = np.empty(w * h * 4, np.float32)
        img.pixels.foreach_get(px)
        bpy.data.images.remove(img)
        px = px.reshape(h, w, 4)[::-1, :, :3]  # rows from the top

        def at(x, y):
            x = np.clip(x, 0, w - 1.001)
            y = np.clip(y, 0, h - 1.001)
            i, j = y.astype(int), x.astype(int)
            di, dj = (y - i)[..., None], (x - j)[..., None]
            return ((px[i, j] * (1 - dj) + px[i, j + 1] * dj) * (1 - di)
                    + (px[i + 1, j] * (1 - dj) + px[i + 1, j + 1] * dj) * di)

        strip = np.zeros((TEETH_H, TEETH_W, 3), np.float32)  # rows from the top
        half = TEETH_H // 2
        col = (np.arange(TEETH_W) + 0.5) / TEETH_W * 10.0  # which tooth, and where in it
        t = np.minimum(col.astype(int), 9)
        f = col - t
        x = np.array(TOOTH_X, float)[t] * (1 - f) + np.array(TOOTH_X, float)[t + 1] * f
        gum, edge = np.array(TOOTH_GUM, float)[t], np.array(TOOTH_EDGE, float)[t]
        down = (np.arange(half) + 0.5) / half
        y = gum[None, :] + down[:, None] * (edge - gum)[None, :] * 1.04
        strip[:half] = at(x[None, :] * np.ones((half, 1)), y)
        xl = np.array(LOW_X, float)[t] * (1 - f) + np.array(LOW_X, float)[t + 1] * f
        top, foot = np.array(LOW_TOP, float)[t], np.array(LOW_BOTTOM, float)[t]
        # the lower row's first line is its gum: below the lip in the picture
        yl = foot[None, :] + down[:, None] * (top - foot)[None, :]
        strip[half:] = at(xl[None, :] * np.ones((half, 1)), yl)
        # the joints between the lower teeth: too fine to survive otherwise
        strip[half:] *= (1.0 - 0.45 * np.clip(1.0 - np.minimum(f, 1.0 - f) / 0.10, 0.0, 1.0))[None, :, None]
        out = bpy.data.images.new("teeth", TEETH_W, TEETH_H, alpha=True)
        out.pixels.foreach_set(np.dstack([strip[::-1], np.ones((TEETH_H, TEETH_W))]).astype(np.float32).ravel())
        out.filepath_raw, out.file_format = path, "PNG"
        out.save()
        bpy.data.images.remove(out)
        print("teeth: painted from", os.path.basename(photo))
        return strip
    if os.path.exists(path):
        img = bpy.data.images.load(path)
        px = np.empty(TEETH_W * TEETH_H * 4, np.float32)
        img.pixels.foreach_get(px)
        bpy.data.images.remove(img)
        return px.reshape(TEETH_H, TEETH_W, 4)[::-1, :, :3]
    return None


teeth_img = teeth_strip()
teeth_uv = None
if teeth_img is not None:
    # the biggest copy of the strip that finds a free place in the atlas
    for scale in (1, 2, 3, 4):
        tw, th = TEETH_W // scale, TEETH_H // scale
        cw, ch = -(-tw // CELL), -(-th // CELL)
        spot = next(((gx, gy) for gy in range(grid_h - ch + 1) for gx in range(grid_w - cw + 1)
                     if not used[gy: gy + ch, gx: gx + cw].any()), None)
        if spot:
            break
    assert spot, "no free room in the atlas for her teeth"
    gx, gy = spot
    used[gy: gy + ch, gx: gx + cw] = True
    small = teeth_img.reshape(th, scale, tw, scale, 3).mean(axis=(1, 3))
    # the atlas's rows run upwards: the strip's top row goes highest
    pix[gy * CELL: gy * CELL + th, gx * CELL: gx * CELL + tw, :3] = small[::-1]
    pad = 0.5  # texels kept off the strip's border
    teeth_uv = ((gx * CELL + pad) / W, (gy * CELL + pad) / H, (tw - 2 * pad) / W, (th - 2 * pad) / H)
    print("teeth: strip at cell", gx, gy, "at 1 /", scale)
if HEAD:
    nmap = max((i for i in bpy.data.images if i.size[0] >= 1024 and "Normal" in i.name),
               key=lambda i: i.size[0], default=None)
    npix = None
    if nmap:
        npix = np.empty(nmap.size[0] * nmap.size[1] * 4, dtype=np.float32)
        nmap.pixels.foreach_get(npix)
        npix = npix.reshape(nmap.size[1], nmap.size[0], 4)
    dry_hair.paint(pix, npix, used, CELL)
    if nmap:
        nmap.pixels.foreach_set(npix.ravel())
        nmap.pack()
        del npix
if HEAD:  # her irises as the pictures have them: larger, very dark
    blender_eyes.IRIS_R = 0.0070
eye_uv, eye_half = eye_picture(pix)
if HEAD:  # her whites as the pictures have them: in the lids' shade
    x0, y0 = int((eye_uv[0] - eye_half) * W) - 4, int((eye_uv[1] - eye_half) * H) - 4
    n = int(2 * eye_half * W) + 8
    patch = pix[y0: y0 + n, x0: x0 + n, :3]
    pix[y0: y0 + n, x0: x0 + n, :3] = np.where(patch.mean(2, keepdims=True) > 0.45, patch * 0.62, patch * 0.60)
image.pixels.foreach_set(pix.ravel())
image.pack()

# --- finer skin: the scan's triangles show as facets on arms, shoulders and
# face. Each skin triangle is cut in four and the surface relaxed (Taubin: it
# does not shrink), less on the face's features.
def refine(body):
    me = body.data
    bm = bmesh.new()
    bm.from_mesh(me)
    uv = bm.loops.layers.uv.active

    def skin(f):
        u, v = sum((loop[uv].uv for loop in f.loops), Vector((0.0, 0.0))) / len(f.loops)
        r, g, b = pix[int((v % 1.0) * (H - 1)), int((u % 1.0) * (W - 1)), :3] * 255.0
        return r > 90 and r - b > 20 and 10 < r - g < 95

    chosen = [f for f in bm.faces if skin(f)]
    bmesh.ops.subdivide_edges(bm, edges=list({e for f in chosen for e in f.edges}), cuts=1, use_grid_fill=True)
    bmesh.ops.triangulate(bm, faces=[f for f in bm.faces if len(f.verts) > 3])
    skinned = {f for f in bm.faces if skin(f)}  # the new ones too
    inner = [v for v in bm.verts
             if v.link_faces and all(f in skinned for f in v.link_faces) and not any(e.is_boundary for e in v.link_edges)]
    keep = {v: min(max((abs(v.co.y) - 0.045) / 0.020, 0.0), 1.0) if HEAD and v.co.z > 0.585 else
            0.3 if v.co.x > 0.055 and 0.60 < v.co.z < 0.745 and abs(v.co.y) < 0.065 else 1.0 for v in inner}
    for step in (0.52, -0.54) * 6:
        moved = {v: sum((e.other_vert(v).co for e in v.link_edges), Vector()) / len(v.link_edges) - v.co for v in inner}
        for v, d in moved.items():
            v.co += d * step * keep[v]
    bm.to_mesh(me)
    if me.validate(verbose=True):
        print("surface: the refined mesh was not clean - repaired")
    print("surface: refined", len(chosen), "skin triangles, relaxed", len(inner), "vertices")
    bm.free()


from mathutils import Vector

refine(body)

# --- lips a touch narrower than the scan's, as full as in the picture
eyes = [arm.data.bones[n].head_local for n in ("eye_l", "eye_r")]
lip_z = 0.5 * (eyes[0].z + eyes[1].z) - 0.1474
front = max(v.co.x for v in body.data.vertices
            if abs(v.co.z - lip_z) < 0.012 and abs(v.co.y) < 0.012)
moved = 0
for v in ([] if HEAD else body.data.vertices):
    dz, dy = v.co.z - lip_z, v.co.y
    if abs(dz) >= 0.019 or abs(dy) >= 0.036 or v.co.x < front - 0.035:
        continue
    k = (1.0 - (dz / 0.019) ** 2) * (1.0 - (dy / 0.036) ** 2)
    v.co.z -= dz * 0.10 * k
    v.co.x -= 0.0005 * k
    moved += 1
print("lips: narrowed", moved, "vertices around z %.3f" % lip_z)

# --- smooth skin: the scan's loose and doubled triangles leave hard creases in
# the shading even when welded. Each skin vertex takes the mean direction of
# the surface within a few millimetres of it.
from mathutils import kdtree

me_ = body.data
uvs_ = np.empty(len(me_.loops) * 2, np.float32)
me_.uv_layers.active.data.foreach_get("uv", uvs_)
uvs_ = uvs_.reshape(-1, 2) % 1.0
lv_ = np.empty(len(me_.loops), np.int32)
me_.loops.foreach_get("vertex_index", lv_)
rgb_ = pix[np.clip((uvs_[:, 1] * H).astype(int), 0, H - 1),
           np.clip((uvs_[:, 0] * W).astype(int), 0, W - 1), :3] * 255.0
ok_ = ((rgb_[:, 0] > 90) & (rgb_[:, 0] - rgb_[:, 2] > 20) & (rgb_[:, 0] - rgb_[:, 1] > 10)
       & (rgb_[:, 0] - rgb_[:, 1] < 95))
votes, n_ = np.zeros(len(me_.vertices)), np.zeros(len(me_.vertices))
np.add.at(votes, lv_, ok_.astype(float))
np.add.at(n_, lv_, 1.0)
soft = np.nonzero(votes / np.maximum(n_, 1.0) > 0.5)[0]
me_.update()
normals = [v.normal.copy() for v in me_.vertices]
centres = [p.center for p in me_.polygons]
weighted = [p.normal * p.area for p in me_.polygons]
tree = kdtree.KDTree(len(centres))
for i, c in enumerate(centres):
    tree.insert(c, i)
tree.balance()
RADIUS = 0.0065
for i in soft:
    co, own = me_.vertices[int(i)].co, normals[int(i)]
    total = own * 1e-6
    for c, j, d in tree.find_range(co, RADIUS):
        if weighted[j].dot(own) > 0.0:
            total += weighted[j] * (1.0 - (d / RADIUS) ** 2)
    normals[int(i)] = total.normalized()
me_.normals_split_custom_set_from_vertices(normals)
print("skin: smoothed the shading of", len(soft), "vertices")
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
    """`uv`: one point for every corner, or a function of (row, column) 0..1."""
    base = len(verts)
    for r in range(rows):
        for c in range(cols):
            verts.append(point(r / (rows - 1), c / (cols - 1)))
            jaws.append(weight)
    for r in range(rows - 1):
        for c in range(cols - 1):
            a = base + r * cols + c
            corners = [(r, c), (r, c + 1), (r + 1, c + 1), (r + 1, c)]
            quad = [a, a + 1, a + cols + 1, a + cols]
            if flip:
                quad, corners = quad[::-1], corners[::-1]
            faces.append(quad)
            uvs.append([uv(i / (rows - 1), j / (cols - 1)) for i, j in corners] if callable(uv) else [uv] * 4)


# Two shapes of her mouth's inside, made alike so one turns into the other: at
# rest and talking (small, mostly hidden behind the lips), and smiling, sized
# from the smiling picture's pixels as seen from the front. Teeth run from her
# right premolar to her left.
EVEN = [1.0] * 10
TALK = dict(half=0.021, curve=0.011, upper_w=EVEN, lower_w=EVEN, upper_h=[0.0058] * 10,
            upper_gum=0.0016, lower_gum=-0.0085, lower_edge=-0.0028, lower_span=0.82, tongue=-0.0062)
SMILING = dict(half=0.028, curve=0.015,
               upper_w=[22, 31, 35, 42, 66, 66, 42, 35, 31, 22],
               lower_w=[22, 28, 30, 34, 38, 38, 34, 30, 28, 22],
               upper_h=[0.0071, 0.0082, 0.0095, 0.0098, 0.0110, 0.0110, 0.0098, 0.0095, 0.0082, 0.0071],
               upper_gum=0.0050, lower_gum=-0.0132, lower_edge=-0.0047, lower_span=0.77, tongue=-0.0105)
mid_x = skin_front(MID_Y)


def mouth_inside(shape):
    """Fill verts/faces/uvs/jaws with her teeth, gums and tongue in `shape`."""
    for part in (verts, faces, uvs, jaws):
        part.clear()

    def arch(s, depth):
        """A point of the dental arch, s in -1..1, `depth` behind the lips."""
        return mid_x - depth - shape["curve"] * s * s, MID_Y + s * shape["half"]

    for upper in (True, False):
        z0 = LIP_Z + shape["upper_gum" if upper else "lower_gum"]  # at the gum
        depth = 0.0075 if upper else 0.0118
        weight = 0.0 if upper else 0.29
        widths = shape["upper_w" if upper else "lower_w"]
        span = 1.0 if upper else shape["lower_span"]  # the lower arch is narrower
        edges = np.concatenate([[0.0], np.cumsum(widths)]) / sum(widths) * 2.0 - 1.0
        for t in range(10):
            s0, s1 = edges[t] - 0.004, edges[t + 1] + 0.004  # overlapped: the file's
            # offsets are coarse enough to open slits between teeth that only touch
            z1 = z0 - shape["upper_h"][t] if upper else LIP_Z + shape["lower_edge"]  # the biting edge

            def point(u, v, s0=s0, s1=s1, z0=z0, z1=z1, depth=depth, upper=upper, span=span):
                s = (s0 + (s1 - s0) * v) * span
                bulge = 0.0010 * math.sin(math.pi * v) * (0.4 + 0.6 * u)
                x, y = arch(s, depth - bulge)
                z = z0 + (z1 - z0) * u
                # rounded where the edge meets the sides
                side = abs(v - 0.5) * 2.0
                z -= (z1 - z0) * 0.10 * u ** 3 * side ** 3
                return Vector((x, y, z))

            def tooth_uv(u, v, t=t, upper=upper):
                if teeth_uv is None:
                    return uv_tooth
                u0, v0, du, dv = teeth_uv
                across = (t + 0.04 + 0.92 * v) / 10.0
                down = u * 0.96
                row = (1.0 - 0.5 * down) if upper else (0.5 - 0.5 * down)
                return (u0 + du * across, v0 + dv * row)

            grid(5, 4, point, tooth_uv, weight, flip=upper)
        # gum behind and above (below) the row; it starts behind the teeth, so no
        # slit shows from above or below
        grid(2, 13, lambda u, v, z0=z0, depth=depth, upper=upper, span=span: Vector(
            (*arch((-1.0 + 2.0 * v) * span, depth + 0.0006 + 0.002 * u),
             z0 + (-0.0018 + 0.0048 * u if upper else 0.0018 - 0.0048 * u))),
             uv_gum, weight, flip=not upper)

    def tongue(u, v):
        s = (v - 0.5) * 2.0
        x = mid_x - 0.0115 - 0.018 * u
        y = MID_Y + s * 0.0135 * (0.55 + 0.45 * math.sin(math.pi * min(1.0, u + 0.35) * 0.5))
        z = LIP_Z + shape["tongue"] + 0.0030 * (1.0 - s * s) * math.sin(math.pi * min(1.0, u + 0.25))
        return Vector((x, y, z))

    grid(6, 7, tongue, uv_tongue, 0.27)


mouth_inside(SMILING)
smiling = [v.copy() for v in verts]
mouth_inside(TALK)

mesh = bpy.data.meshes.new("mouth_parts")
mesh.from_pydata(verts, [], faces)
mesh.update()
# her smile takes the inside of the mouth to its smiling shape (glb_mesh.vert)
for k, name in enumerate(("_SMX", "_SMY", "_SMZ")):
    attr = mesh.attributes.new(name, "FLOAT", "POINT")
    attr.data.foreach_set("value", [big[k] - small[k] for big, small in zip(smiling, verts)])
layer = mesh.uv_layers.new(name=body.data.uv_layers.active.name)
for poly in mesh.polygons:
    for li in poly.loop_indices:
        layer.data[li].uv = uvs[poly.index][poly.loop_indices.index(li)]
    poly.use_smooth = True
if body.data.materials:
    mesh.materials.append(body.data.materials[0])
parts = bpy.data.objects.new("mouth_parts", mesh)
bpy.context.scene.collection.objects.link(parts)
parts.vertex_groups.new(name="head").add(range(len(verts)), 1.0, "REPLACE")

# the eyes (blender_eyes.py): lids opened, eyeballs behind them
from blender_eyes import CAM_DIST, CAM_DROP, CAM_F, CAM_H, CAM_W

drawn = dry_hair.eyes(arm, CAM_DIST, CAM_DROP, CAM_F, CAM_W, CAM_H) if HEAD else (None, None)
eyeballs, sockets = add_eyes(body, arm, eye_uv, eye_half, uvs_of["dark"], *drawn)
if HEAD and not DRY:  # her wet locks come back, set aside while the head was made
    bpy.ops.object.select_all(action="DESELECT")
    dry_hair.locks.select_set(True)
    body.select_set(True)
    bpy.context.view_layer.objects.active = body
    bpy.ops.object.join()
# how much of each vertex is skin (by its colour): the engine shades skin apart
# from cloth and hair
sum_, hits = np.zeros(len(body.data.vertices)), np.zeros(len(body.data.vertices))
uvs_now = np.empty(len(body.data.loops) * 2, np.float32)
body.data.uv_layers.active.data.foreach_get("uv", uvs_now)
uvs_now = uvs_now.reshape(-1, 2) % 1.0
rgb = pix[np.clip((uvs_now[:, 1] * H).astype(int), 0, H - 1),
          np.clip((uvs_now[:, 0] * W).astype(int), 0, W - 1), :3] * 255.0
is_skin = ((rgb[:, 0] > 95) & (rgb[:, 0] - rgb[:, 2] > 22) & (rgb[:, 0] - rgb[:, 1] > 12)
           & (rgb[:, 0] - rgb[:, 1] < 75) & (rgb[:, 1] > 60))
loop_vert = np.empty(len(body.data.loops), np.int32)
body.data.loops.foreach_get("vertex_index", loop_vert)
np.add.at(sum_, loop_vert, is_skin.astype(float))
np.add.at(hits, loop_vert, 1.0)
skin = list(sum_ / np.maximum(hits, 1.0))
print("skin:", int(sum(v > 0.5 for v in skin)), "vertices of", len(skin))

# --- her SMILE (glb_mesh.vert): where each vertex goes at a full smile, and in
# _SMW how much it is lip (mouth_cut.py gives it the side: up or down)
SMILE_W = 0.028  # half the mouth's width
eye_z = 0.5 * (arm.data.bones["eye_l"].head_local.z + arm.data.bones["eye_r"].head_local.z)


def smile_of(p):
    dy, dz = p.y - MID_Y, p.z - LIP_Z
    ady, sgn = abs(dy), (1.0 if dy >= 0 else -1.0)
    ahead = min(max((p.x - (mid_x - 0.045)) / 0.025, 0.0), 1.0)
    if ahead <= 0.0:
        return (0.0, 0.0, 0.0), 0.0
    d = Vector()
    # the corners: up, out and back
    wc = math.exp(-((ady - SMILE_W) / 0.012) ** 2 - (dz / 0.011) ** 2)
    d += Vector((-0.0030, sgn * 0.0042, 0.0030)) * wc
    # the mouth widens and the lips draw back onto the teeth
    near = math.exp(-(dz / 0.012) ** 2)
    d.y += dy * 0.08 * near * max(0.0, 1.0 - ady / (SMILE_W + 0.016))
    d.x -= 0.0010 * near * math.exp(-(dy / 0.030) ** 2)
    # the upper lip's outer edge goes up further than its inner one
    d.z += 0.0015 * math.exp(-((dz - 0.0075) / 0.0040) ** 2 - (dy / 0.018) ** 2)
    # the cheeks rise and come forward
    for cy in (0.036,):
        wk = math.exp(-((ady - cy) / 0.016) ** 2 - ((dz - 0.030) / 0.016) ** 2)
        d += Vector((0.0024, sgn * 0.0010, 0.0030)) * wk
    # the lower lids rise a little: the eyes narrow
    wl = math.exp(-((ady - 0.035) / 0.012) ** 2 - ((p.z - (eye_z - 0.011)) / 0.006) ** 2)
    d.z += 0.0016 * wl
    # each lip moves as one piece: full weight over its own height, then fading
    # into the skin beyond it
    core, fade = (0.005, 0.007) if dz > 0.0 else (0.009, 0.009)
    lip = (math.exp(-(max(0.0, abs(dz) - core) / fade) ** 2)
           * max(0.0, 1.0 - (ady / (SMILE_W * 1.05)) ** 2))
    return tuple(d * ahead), lip * ahead


smiles = [smile_of(v.co) for v in body.data.vertices]
for k, name in enumerate(("_SMX", "_SMY", "_SMZ")):
    a = body.data.attributes.new(name, "FLOAT", "POINT")
    a.data.foreach_set("value", [sm[0][k] for sm in smiles])
a = body.data.attributes.new("_SMW", "FLOAT", "POINT")
a.data.foreach_set("value", [sm[1] for sm in smiles])
print("smile: moves", sum(1 for sm in smiles if any(abs(c) > 1e-4 for c in sm[0])), "vertices")

body_count = len(body.data.vertices)
extra = []
if DRY:  # grown last, so it is in none of the measures above
    grown = []
    if os.environ.get("VF_BARE") != "1":  # without her hair: to match her face
        hair = dry_hair.build(body)
        grown = [(hair, [0.0] * len(hair.data.vertices), 1.0)]
    for o, skinny, part in grown + [(o, k, 0.0) for o, k in dry_hair.torso(body)]:
        n = len(o.data.vertices)
        for name, value in (("_SKIN", skinny), ("_EYE", [0.0] * n), ("_JAW", [0.0] * n), ("_PART", [part] * n)):
            a = o.data.attributes.new(name, "FLOAT", "POINT")
            a.data.foreach_set("value", value)
        extra.append(o)
for o, jw, part in ((body, None, 0.0), (parts, jaws, 1.0)):
    name = "_SKIN"
    a = o.data.attributes.new(name, "FLOAT", "POINT")
    a.data.foreach_set("value", skin if o is body else [0.0] * len(o.data.vertices))
    a = o.data.attributes.new("_EYE", "FLOAT", "POINT")
    a.data.foreach_set("value", [0.0] * len(o.data.vertices))
    for name in ("_JAW", "_PART"):
        if name in o.data.attributes:
            o.data.attributes.remove(o.data.attributes[name])
        a = o.data.attributes.new(name, "FLOAT", "POINT")
        values = [part] * len(o.data.vertices) if name == "_PART" else (jw or [0.0] * len(o.data.vertices))
        a.data.foreach_set("value", values)

for ball in eyeballs + sockets:
    n = len(ball.data.vertices)
    for name, value in (("_SKIN", 0.0), ("_EYE", 1.0 if ball in eyeballs else 0.0), ("_JAW", 0.0),
                        ("_PART", 1.0)):
        a = ball.data.attributes.new(name, "FLOAT", "POINT")
        a.data.foreach_set("value", [value] * n)
bpy.ops.object.select_all(action="DESELECT")
for ball in eyeballs + sockets + extra:
    ball.select_set(True)
parts.select_set(True)
body.select_set(True)
bpy.context.view_layer.objects.active = body
bpy.ops.object.join()
if body.data.validate(verbose=True):
    print("joined: the mesh was not clean - repaired")
print("joined: body", body_count, "+ mouth parts", len(verts), "=", len(body.data.vertices))

narrow_shoulders([body], arm)  # last: everything on her is in place by now
bpy.ops.object.select_all(action="DESELECT")
body.select_set(True)
arm.select_set(True)
bpy.context.view_layer.objects.active = arm
bpy.ops.export_scene.gltf(
    filepath=out_path, export_format="GLB", use_selection=True, export_skins=True,
    export_tangents=True, export_attributes=True, export_animations=False,
    export_yup=True, export_apply=False)
print("wrote", out_path)
