"""Her eyes: lids cut open, two eyeballs behind them that can turn (used by
tools/blender_sophia_mouth.py).

The outlines of the lids and the irises were read off the reference picture and
laid on her face through the camera the picture is matched with (see CAM
below), so an eye sits where it does in the picture. The eyeballs carry the
attribute _EYE: the engine turns them about the eye_l / eye_r joints, which
are put at their centres.
"""
import math

import bmesh
import bpy
import numpy as np
from mathutils import Vector

# the matched camera: it looks along -X from `dist` ahead of the eye bones,
# `drop` below them; focal length in pixels of an 864 x 1152 picture
CAM_DIST, CAM_DROP, CAM_F, CAM_W, CAM_H = 1.138, 0.092, 2176.0, 864, 1152
LIDS = {  # the opening of each eye in that picture
    "a": [(340.9, 532.4), (349.1, 524.8), (358.6, 521.9), (370.5, 525.3), (381.5, 534.8),
          (389.9, 542.0), (378.5, 543.2), (362.4, 543.8), (350.4, 539.0)],
    "b": [(467.5, 543.9), (481.6, 533.0), (496.4, 524.5), (512.6, 524.8), (528.0, 530.3),
          (536.5, 537.0), (519.0, 542.5), (497.6, 547.3), (479.9, 546.2)],
}
IRIS = {"a": (362.0, 533.5), "b": (497.7, 534.0)}
RADIUS, IRIS_R = 0.0125, 0.0062  # eyeball and iris, model units
LID_DROP = 1.8  # px the upper lids sit lower than drawn: relaxed, not startled
PATCH = 384  # px of atlas for one eyeball's picture (both share it)


def inside(poly, p):
    x, y = p
    hit = False
    for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]):
        if (y0 > y) != (y1 > y) and x < x0 + (y - y0) * (x1 - x0) / (y1 - y0):
            hit = not hit
    return hit


def nearest(poly, p):
    best, at = 1e18, p
    p = np.array(p)
    for a, b in zip(poly, poly[1:] + poly[:1]):
        a, b = np.array(a), np.array(b)
        t = min(max(float((p - a) @ (b - a)) / max(float((b - a) @ (b - a)), 1e-9), 0.0), 1.0)
        q = a + (b - a) * t
        d = float((q - p) @ (q - p))
        if d < best:
            best, at = d, q
    return (float(at[0]), float(at[1]))


def eye_picture(pix):
    """A brown eyeball seen from the front, painted into a free corner of the
    atlas; returns the patch's middle and half size in UV."""
    H, W = pix.shape[:2]
    rng = np.random.default_rng(3)
    y, x = np.mgrid[0:PATCH, 0:PATCH].astype(np.float32)
    x = (x + 0.5) / PATCH * 2.0 - 1.0  # -1..1 = the eyeball's width
    y = (y + 0.5) / PATCH * 2.0 - 1.0  # up (the atlas's rows run upwards)
    r = np.hypot(x, y) * RADIUS
    a = np.arctan2(y, x)
    sclera = np.array([196.0, 178.0, 170.0]) - np.clip((r - IRIS_R) / RADIUS, 0, 1)[..., None] * [28, 46, 46]
    fibres = np.interp(a, np.linspace(-math.pi, math.pi, 181), rng.normal(0, 1, 181))
    t = np.clip(r / IRIS_R, 0, 1)[..., None]
    iris = (np.array([30.0, 17.0, 10.0]) * (1 - t) + np.array([66.0, 39.0, 22.0]) * t)
    iris = iris * (1.0 + 0.16 * fibres[..., None] * t)
    limbus = np.clip((r - 0.82 * IRIS_R) / (0.18 * IRIS_R), 0, 1)[..., None]
    iris = iris * (1 - limbus) + np.array([30.0, 18.0, 14.0]) * limbus
    edge = np.clip((r - 0.94 * IRIS_R) / (0.12 * IRIS_R), 0, 1)[..., None]
    img = iris * (1 - edge) + sclera * edge
    pupil = np.clip((0.40 * IRIS_R - r) / (0.05 * IRIS_R), 0, 1)[..., None]
    img = img * (1 - pupil) + np.array([8.0, 5.0, 4.0]) * pupil
    # the upper lid's shade lies across the top of the ball
    img *= (1.0 - 0.38 * np.clip((y - 0.12) / 0.45, 0, 1))[..., None]
    # a small catch light
    spot = np.clip(1.0 - np.hypot(x * RADIUS - 0.0022, y * RADIUS - 0.0026) / 0.0011, 0, 1)[..., None]
    img = img * (1 - spot) + np.array([235.0, 235.0, 240.0]) * spot
    x0, y0 = W - PATCH - 8, H - PATCH - 8
    pix[y0:y0 + PATCH, x0:x0 + PATCH, :3] = np.clip(img, 0, 255) / 255.0
    return ((x0 + PATCH / 2) / W, (y0 + PATCH / 2) / H), (PATCH / 2) / W


def add_eyes(body, arm, centre_uv, half_uv, dark_uv, drawn_lids=None, drawn_iris=None):
    """Cuts the lids open and returns the two eyeball objects. `drawn_lids` and
    `drawn_iris` (pixels of the camera below) replace those of the first
    picture, taken as drawn."""
    bones = [arm.data.bones[n] for n in ("eye_l", "eye_r")]
    mid = 0.5 * (bones[0].head_local + bones[1].head_local)
    cam = Vector((mid.x + CAM_DIST, mid.y, mid.z - CAM_DROP))

    def project(p):
        d = cam.x - p.x
        return (CAM_W / 2 + CAM_F * (p.y - cam.y) / d, CAM_H / 2 - CAM_F * (p.z - cam.z) / d)

    def back(u, v, x):
        d = cam.x - x
        return Vector((x, cam.y + (u - CAM_W / 2) * d / CAM_F, cam.z - (v - CAM_H / 2) * d / CAM_F))

    balls, centres, sockets = [], {}, []
    for key, drawn in (drawn_lids or LIDS).items():
        middle = sum(p[1] for p in drawn) / len(drawn)
        lids = [(u, w + LID_DROP if w < middle and not drawn_lids else w) for u, w in drawn]
        cx = sum(p[0] for p in lids) / len(lids)
        cy = sum(p[1] for p in lids) / len(lids)
        bm = bmesh.new()
        bm.from_mesh(body.data)
        bm.faces.ensure_lookup_table()

        def near(f, grow):
            c = f.calc_center_median()
            u, v = project(c)
            xs, ys = [p[0] for p in lids], [p[1] for p in lids]
            return (c.x > mid.x - 0.03 and min(xs) - grow < u < max(xs) + grow
                    and min(ys) - grow < v < max(ys) + grow)

        region = [f for f in bm.faces if near(f, 9.0)]
        edges = list({e for f in region for e in f.edges})
        bmesh.ops.subdivide_edges(bm, edges=edges, cuts=3, use_grid_fill=True)
        doomed = [f for f in bm.faces if near(f, 2.0) and inside(lids, project(f.calc_center_median()))]
        front = [f.calc_center_median().x for f in doomed]
        top = max(front) if front else mid.x
        doomed = [f for f in doomed if f.calc_center_median().x > top - 0.022]
        bmesh.ops.delete(bm, geom=doomed, context="FACES")
        # draw the torn rim onto the outline
        rim = {v for e in bm.edges if len(e.link_faces) == 1 for v in e.verts
               if v.co.x > top - 0.022}
        depth = []
        for v in rim:
            u, w = project(v.co)
            nu, nw = nearest(lids, (u, w))
            if math.hypot(nu - u, nw - w) < 5.0:
                v.co = back(nu, nw, v.co.x)
                depth.append(v.co.x)
        depth.sort()
        lid_x = depth[int(len(depth) * 0.65)] if depth else top
        # the lids have a thickness: turn the rim inwards
        border = [e for e in bm.edges if len(e.link_faces) == 1
                  and all(v.co.x > top - 0.022 and math.hypot(*np.subtract(project(v.co), nearest(lids, project(v.co)))) < 0.8
                          for v in e.verts)]
        new = bmesh.ops.extrude_edge_only(bm, edges=border)
        inner = back(cx, cy, lid_x - 0.01)
        for v in [g for g in new["geom"] if isinstance(g, bmesh.types.BMVert)]:
            v.co = v.co.lerp(inner, 0.10) + Vector((-0.0035, 0.0, 0.0))
        # the cuts leave many-cornered faces, which get no tangents on export
        bmesh.ops.triangulate(bm, faces=[f for f in bm.faces if len(f.verts) > 4])
        bm.to_mesh(body.data)
        bm.free()
        iu, iv = (drawn_iris or IRIS)[key]
        iris = back(iu, iv, lid_x - 0.0008)
        centre = Vector((lid_x - 0.0008 - RADIUS, iris.y, iris.z))
        centres[key] = centre
        print("eyes: %s cut %d faces, centre %.4f %.4f %.4f" % (key, len(doomed), *centre))

        b2 = bmesh.new()
        layer = b2.loops.layers.uv.new(body.data.uv_layers.active.name)
        rings, segs = 40, 56
        grid = []
        for i in range(rings + 1):
            th = math.pi * i / rings  # 0 = straight ahead
            row = []
            for j in range(segs):
                ph = 2 * math.pi * j / segs
                d = Vector((math.cos(th), math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph)))
                bulge = max(0.0, 1.0 - (RADIUS * math.sin(th) / IRIS_R) ** 2) if th < math.pi / 2 else 0.0
                row.append(b2.verts.new(centre + d * (RADIUS + 0.0006 * bulge)))
            grid.append(row)
        for i in range(rings):
            for j in range(segs):
                quad = [grid[i][j], grid[i + 1][j], grid[i + 1][(j + 1) % segs], grid[i][(j + 1) % segs]]
                try:
                    f = b2.faces.new(quad)
                except ValueError:
                    continue
                for loop in f.loops:
                    q = loop.vert.co - centre
                    loop[layer].uv = (centre_uv[0] + half_uv * max(-1.0, min(1.0, q.y / RADIUS)),
                                      centre_uv[1] + half_uv * max(-1.0, min(1.0, q.z / RADIUS)))
                f.smooth = True
        bmesh.ops.remove_doubles(b2, verts=b2.verts, dist=1e-6)
        b2.normal_update()
        if sum((f.calc_center_median() - centre).dot(f.normal) for f in b2.faces) < 0:
            bmesh.ops.reverse_faces(b2, faces=b2.faces[:])
        me = bpy.data.meshes.new("eye_" + key)
        b2.to_mesh(me)
        b2.free()
        if body.data.materials:
            me.materials.append(body.data.materials[0])
        ball = bpy.data.objects.new("eye_" + key, me)
        bpy.context.scene.collection.objects.link(ball)
        ball.parent = body.parent
        ball.matrix_world = body.matrix_world.copy()
        ball.vertex_groups.new(name="head").add(range(len(me.vertices)), 1.0, "REPLACE")
        balls.append(ball)

        # behind the ball a dark socket, open to the front: what would be seen
        # past the ball at the corners of the lids is its inside, not the sky
        b3 = bmesh.new()
        layer = b3.loops.layers.uv.new(body.data.uv_layers.active.name)
        rows = []
        for i in range(9, 17):  # from the ball's side round to the back
            th = math.pi * i / 16
            rows.append([b3.verts.new(centre + Vector((-0.0025, 0.0, 0.0))
                                      + Vector((math.cos(th), math.sin(th) * math.cos(2 * math.pi * j / 32),
                                                math.sin(th) * math.sin(2 * math.pi * j / 32))) * (RADIUS * 1.28))
                         for j in range(32)])
        for upper, lower in zip(rows, rows[1:]):
            for j in range(32):
                try:
                    f = b3.faces.new((upper[j], upper[(j + 1) % 32], lower[(j + 1) % 32], lower[j]))
                except ValueError:
                    continue
                for loop in f.loops:
                    loop[layer].uv = dark_uv
        bmesh.ops.remove_doubles(b3, verts=b3.verts, dist=1e-6)
        me = bpy.data.meshes.new("socket_" + key)
        b3.to_mesh(me)
        b3.free()
        if body.data.materials:
            me.materials.append(body.data.materials[0])
        socket = bpy.data.objects.new("socket_" + key, me)
        bpy.context.scene.collection.objects.link(socket)
        socket.parent = body.parent
        socket.matrix_world = body.matrix_world.copy()
        socket.vertex_groups.new(name="head").add(range(len(me.vertices)), 1.0, "REPLACE")
        sockets.append(socket)

    # the joints the engine turns the eyes about
    bpy.context.view_layer.objects.active = arm
    bpy.ops.object.mode_set(mode="EDIT")
    for c in centres.values():
        eb = min((arm.data.edit_bones[n] for n in ("eye_l", "eye_r")), key=lambda b: abs(b.head.y - c.y))
        way = eb.tail - eb.head
        eb.use_connect = False
        eb.head = c
        eb.tail = c + way
    bpy.ops.object.mode_set(mode="OBJECT")
    bpy.context.view_layer.objects.active = body
    return balls, sockets
