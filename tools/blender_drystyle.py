"""Her dry hair (the second model, micro/sophia_dry.glb): the wet locks of the
scan are taken off and fine strands are grown in their place, parted in the
middle, swept back behind her ears and shoulders, loosely waved and a lighter
brown towards the ends.

    hair = DryHair(body)     # before the weld: measures her head, removes locks
    hair.paint(pix, ...)     # hair colours in a free patch; her bare neck
    obj = hair.build(body)   # the new hair, weighted, ready to be joined
"""
import math
import os
import random
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Vector
from mathutils.bvhtree import BVHTree
from mathutils.geometry import barycentric_transform
from mathutils.kdtree import KDTree

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "sophia_face"))
import project  # noqa: E402  (her face from the reference pictures)

FACE = "sophia_dry_face.png"                # her projected face, beside the .blend
WET_FACE = "sophia_wet_face.png"            # the same with her skin still wet
EAR = 256                                   # px of one ear's picture in it

HAIR_BROWN = np.array([56.0, 40.0, 30.0])   # as the dry reference picture has it
CENTRE = Vector((0.004, 0.0, 0.728))       # of her skull
RADII = (0.120, 0.094, 0.118)               # (her brow reaches further: FRONT)
FRONT = 0.148               # x (front/back), y, z
PLAIN = 0.74                                # of the block: brown; the rest caramel tips
# What the strands' colours are multiplied by, in linear light: the engine's
# tone curve (AgX) reddens and darkens colours this dark more than the camera
# of the reference pictures did. Measured: rendered from the pictures' own
# cameras under micro/sophia.lights, the hair (its strands and the cards over
# them) then has their colour (median where both show hair).
HAIR_GAIN = np.array([0.82, 1.55, 2.37])
PATCHES = ((4, 8), (2, 6), (2, 4), (1, 4), (1, 2))  # cells of the atlas, wide x tall
STRANDS = 8200
POINTS = 22
BACK_SHORTEN = 0.070        # raise the rear termination height by ~7 cm
SHOULDER_LOCK_P = 0.0       # off: sparse per-strand chest locks read as scribbles on the skin
SHOULDER_LOCK_Z = 0.500     # where shoulder locks would end when re-enabled as coherent bundles
SIDE_LIMIT = 0.118          # narrower lower hair beside the jaw (was 0.130)
EAR_BEHIND_X = -0.038       # tuck strands behind the scan ear's relief
EAR_TUCK = 0.95             # strength of the final ear keep-out
AXIS_X = -0.048                             # of her neck and chest
HEAD_X = -0.010                             # the axis of her new head
HEAD_Z = (0.588, 0.600, 0.615, 0.630, 0.660, 0.700, 0.740, 0.780, 0.810, 0.830, 0.843)
HEAD_HALF = (0.022, 0.036, 0.050, 0.059, 0.069, 0.077, 0.079, 0.074, 0.059, 0.040, 0.004)  # width at the face
HEAD_NAPE = (0.050, 0.052, 0.054, 0.058, 0.066, 0.077, 0.079, 0.074, 0.059, 0.040, 0.004)  # width behind
HEAD_FRONT = (0.085, 0.100, 0.108, 0.112, 0.122, 0.120, 0.124, 0.120, 0.092, 0.058, 0.004)
HEAD_BACK = (0.080, 0.082, 0.086, 0.090, 0.084, 0.082, 0.083, 0.076, 0.064, 0.046, 0.004)
RINGS, ROUND = 104, 128                     # faces of the head, down and round
TILE = 8                                    # faces to a side of one texture tile
MAP = (768, 1024)                           # rows, columns of its colour map
TORSO = (640, 1024)                         # rows, columns (as MAP) of the neck, chest and tank top in it
TORSO_SKIN_ONLY = 384                       # (the first layout: skin rows only; sophia_wet_face.png keeps it)
YMAP = (256, 1024)                          # rows, columns of the skin of neck behind and shoulders
SPAN = 1.85                                 # radians each side of straight ahead
NAPE = 2.65                                 # and round to the back of her neck
WIDE = 0.124                                # half its width over the shoulders
TOP, LOW = 0.545, 0.262                     # of the new front of her torso
COLS, SKIN_ROWS, CLOTH_ROWS = 128, 28, 44   # of its grid; two more rows make the hem
NECK_ROWS = 40                              # above them, from the jaw down
YOKE_FROM = 1.05                            # radians from straight ahead: behind this, the yoke
YOKE_SINK = -0.006                          # how far inside her shoulder the yoke ends
YOKE_SMOOTH = 14                            # passes smoothing the yoke's outer edge
YOKE_COLS, YOKE_ROWS = 176, 30              # columns round her back; rows from neck to shoulder
# where the yoke ends, by angle: ahead/behind, out to the side, height
YOKE_EDGE = ((1.05, 0.050, 0.112, 0.460), (1.40, 0.022, 0.146, 0.476), (1.70, -0.004, 0.183, 0.492),
             (2.10, -0.058, 0.210, 0.492), (2.55, -0.122, 0.173, 0.440), (math.pi, -0.150, 0.000, 0.345))
SKINNED = NECK_ROWS + SKIN_ROWS             # the last row of skin



def smooth(a, b, x):
    t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)


def _locks(body, pix):
    """The vertex lists of the loose, dark pieces about her head."""
    H, W = pix.shape[:2]
    bm = bmesh.new()
    bm.from_mesh(body.data)
    bm.verts.ensure_lookup_table()
    at = {}
    for v in bm.verts:
        at.setdefault((round(v.co.x, 5), round(v.co.y, 5), round(v.co.z, 5)), []).append(v.index)
    twins = {i: g for g in at.values() for i in g}
    layer = bm.loops.layers.uv.active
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
    out = []
    for isle in islands:
        if isle is trunk or max(bm.verts[i].co.z for i in isle) <= 0.40:
            continue
        mid = sum((bm.verts[i].co for i in isle), Vector()) / len(isle)
        if len(isle) < 40 and mid.x > 0.05 and abs(mid.y) < 0.065 and 0.69 < mid.z < 0.74:
            continue  # lashes
        if max(bm.verts[i].co.z for i in isle) <= 0.55:  # lock ends on her chest
            colours = []
            for i in isle[:: max(1, len(isle) // 40)]:
                for loop in bm.verts[i].link_loops[:1]:
                    u, v = loop[layer].uv
                    colours.append(pix[int((v % 1.0) * (H - 1)), int((u % 1.0) * (W - 1)), :3])
            tone = np.mean(colours, 0) if colours else np.ones(3)
            if abs(mid.y) > 0.115 or tone[0] < tone[1] * 1.17 or float(tone @ [0.30, 0.59, 0.11]) >= 0.36:
                continue  # straps and shirt
        out.append(isle)
    bm.free()
    return out


def _set_aside(body, indices):
    """A copy of the body holding only the vertices `indices`, welded and
    shaded smoothly by themselves (her wet locks, joined back later)."""
    obj = body.copy()
    obj.data = body.data.copy()
    obj.name = "wet_locks"
    bpy.context.scene.collection.objects.link(obj)
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    bm.verts.ensure_lookup_table()
    bmesh.ops.delete(bm, geom=[v for v in bm.verts if v.index not in indices], context="VERTS")
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=7e-4)
    for f in bm.faces:
        f.smooth = True
    for e in bm.edges:
        e.smooth = True
    bm.to_mesh(obj.data)
    bm.free()
    if obj.data.has_custom_normals:
        bpy.context.view_layer.objects.active = obj
        bpy.ops.mesh.customdata_custom_splitnormals_clear()
    return obj


def _ellipsoid(d):
    radii = (FRONT if d[0] > 0 else RADII[0], RADII[1], RADII[2])
    return 1.0 / math.sqrt(sum((d[i] / radii[i]) ** 2 for i in range(3)))


class DryHair:
    TH, PH = 32, 64  # envelope table: polar angle 0..150 degrees, azimuth

    def __init__(self, body, pix, keep_hair=False):
        """With `keep_hair` only her head is made anew (the face the pictures show)
        and the scan's wet locks stay, bent along with it; the rest is left."""
        self.keep_hair = keep_hair
        self._envelope(body, 0.95)
        self.W0 = pix.shape[1]
        self._made(body, pix)

    def _envelope(self, body, least):
        """How far her head reaches from CENTRE, direction by direction (radius):
        the outermost surface, kept within `least`..1.03 of the ellipsoid."""
        tree = BVHTree.FromObject(body, bpy.context.evaluated_depsgraph_get())
        table = np.zeros((self.TH, self.PH))
        for i in range(self.TH):
            th = math.radians(150.0 * i / (self.TH - 1))
            for j in range(self.PH):
                ph = 2 * math.pi * j / self.PH
                d = Vector((math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph), math.cos(th)))
                far, start = 0.0, CENTRE.copy()
                for _ in range(8):
                    hit = tree.ray_cast(start, d, 0.17)
                    if hit[0] is None or (hit[0] - CENTRE).length > 0.17:
                        break
                    far = (hit[0] - CENTRE).length
                    start = hit[0] + d * 1e-4
                e = _ellipsoid(d)
                table[i, j] = min(max(far, e * least), e * 1.03)
        for _ in range(3):  # even out ears and single locks
            table = (table * 2 + np.roll(table, 1, 1) + np.roll(table, -1, 1)
                     + np.vstack([table[:1], table[:-1]]) + np.vstack([table[1:], table[-1:]])) / 6
        self.table = table

    def _made(self, body, pix):
        """Measure her, take off what goes and make her head anew."""
        keep_hair = self.keep_hair
        names = [g.name for g in body.vertex_groups]
        self.worn = [(v.co.copy(), [(names[g.group], g.weight) for g in v.groups if g.weight > 0])
                     for v in body.data.vertices]  # for weighting what is made anew
        self._measure_torso(body, pix)
        if not keep_hair:
            self._unstrap(body, pix)
        locks = _locks(body, pix)
        drop = {i for isle in locks for i in isle}
        # her wet locks are set aside, so the head is made as on the dry model:
        # left in, the weld after it pulled her face toward the strands
        self.locks = _set_aside(body, drop) if keep_hair else None
        bm = bmesh.new()
        bm.from_mesh(body.data)
        bm.verts.ensure_lookup_table()
        bmesh.ops.delete(bm, geom=[bm.verts[i] for i in drop], context="VERTS")
        layer = bm.loops.layers.uv.active
        H, W = pix.shape[:2]

        def dark_hair(f):
            c = f.calc_center_median()
            brow = c.x > 0.045 and abs(c.y) < 0.058 and 0.69 < c.z < 0.765
            if abs(c.x) < 0.038 and abs(c.y) > 0.062 and 0.655 < c.z < 0.748:
                return False  # her ears
            if brow or not (c.z > 0.752 or (abs(c.y) > 0.045 and c.z > 0.56)):
                return False
            u, v = sum((loop[layer].uv for loop in f.loops), Vector((0.0, 0.0))) / len(f.loops)
            rgb = pix[int((v % 1.0) * (H - 1)), int((u % 1.0) * (W - 1)), :3]
            if c.z <= 0.70 and rgb[0] < rgb[1] * 1.17:
                return False  # olive: her straps
            return float(rgb @ np.array([0.30, 0.59, 0.11], np.float32)) < 0.34

        cap = [f for f in bm.faces if dark_hair(f)]
        bmesh.ops.delete(bm, geom=cap, context="FACES")
        print("dry: took off", len(cap), "faces of the scan's cap")
        # what hung on by those alone is loose now: off with it too
        bm.verts.ensure_lookup_table()
        at = {}
        for v in bm.verts:
            at.setdefault((round(v.co.x, 5), round(v.co.y, 5), round(v.co.z, 5)), []).append(v)
        twins = {v: g for g in at.values() for v in g}
        seen, islands = set(), []
        for v in bm.verts:
            if v in seen:
                continue
            stack, isle = [v], []
            seen.add(v)
            while stack:
                a = stack.pop()
                isle.append(a)
                for o in [e.other_vert(a) for e in a.link_edges] + twins[a]:
                    if o not in seen:
                        seen.add(o)
                        stack.append(o)
            islands.append(isle)
        scraps = []
        for isle in islands:
            mid = sum((v.co for v in isle), Vector()) / len(isle)
            eye = len(isle) < 60 and mid.x > 0.045 and 0.012 < abs(mid.y) < 0.056 and 0.695 < mid.z < 0.724
            if len(isle) < 2500 and 0.53 < mid.z < 0.86 and abs(mid.y) < 0.115 and not eye:
                scraps.extend(isle)
        bmesh.ops.delete(bm, geom=scraps, context="VERTS")
        print("dry: took off", len(scraps), "vertices of scraps")
        bm.to_mesh(body.data)
        bm.free()
        print("dry: took off", len(locks), "wet locks,", len(drop), "vertices")
        if not keep_hair:
            self._clear_torso(body, pix)
        self._build_head(body, pix)
        if keep_hair:  # her locks follow the face they lie round
            verts = self.locks.data.vertices
            for v, co in zip(verts, self.warp(np.array([v.co for v in verts]))):
                v.co = Vector(co)
            print("head: kept", len(locks), "wet locks,", len(verts), "vertices bent with it")
        self.yoke = self._yoke_grid(body)  # (the face colour is measured on it too)
        if not keep_hair:
            self._clear_yoke(body, pix)
            self._lie_on(body)
        # how far back her back reaches, height by height
        self.zs = np.arange(0.30, 0.67, 0.02)
        back = []
        for z in self.zs:
            xs = [v.co.x for v in body.data.vertices if abs(v.co.z - z) < 0.015 and abs(v.co.y) < 0.12]
            back.append(min(xs) if xs else -0.10)
        self.back = np.array(back)

    @staticmethod
    def _first_hits(body, tree, axis_x, angles, heights, reach):
        """From inside her outward: how far the first surface is, and its texel."""
        me = body.data
        uvl = me.uv_layers.active.data
        radius = np.full((len(heights), len(angles)), np.nan)
        where = np.full((len(heights), len(angles), 2), np.nan)
        for i, z in enumerate(heights):
            for j, a in enumerate(angles):
                hit = tree.ray_cast(Vector((axis_x, 0.0, z)), Vector((math.cos(a), math.sin(a), 0.0)), reach)
                if hit[0] is None:
                    continue
                radius[i, j] = hit[3]
                poly = me.polygons[hit[2]]
                tri = [me.vertices[v].co for v in poly.vertices[:3]]
                uv = [uvl[l].uv.to_3d() for l in poly.loop_indices[:3]]
                t = barycentric_transform(hit[0], *tri, *uv)
                where[i, j] = (t.x % 1.0, t.y % 1.0)
        return radius, where

    @staticmethod
    def _filled(grid, rounds=200):
        """Holes closed from their neighbours, then the whole evened out."""
        out = grid.copy()
        todo = np.isnan(out)
        out[todo] = np.broadcast_to(np.nanmedian(grid.reshape(-1, *grid.shape[2:]), 0), out.shape)[todo]
        spread = ((1, 1), (1, 1)) + ((0, 0),) * (out.ndim - 2)
        for _ in range(rounds):
            pad = np.pad(out, spread, mode="edge")
            out[todo] = ((pad[:-2, 1:-1] + pad[2:, 1:-1] + pad[1:-1, :-2] + pad[1:-1, 2:]) / 4)[todo]
        for _ in range(4):
            pad = np.pad(out, spread, mode="edge")
            out = (out * 4 + pad[:-2, 1:-1] + pad[2:, 1:-1] + pad[1:-1, :-2] + pad[1:-1, 2:]) / 8
        return out

    @staticmethod
    def _without_rags(radius, k, share):
        """Rags stand outside her: of its neighbours a spot takes a low one."""
        out = radius.copy()
        for i in range(radius.shape[0]):
            for j in range(radius.shape[1]):
                near = radius[max(i - k, 0): i + k + 1, max(j - k, 0): j + k + 1]
                if np.isfinite(near).sum() >= 4:
                    out[i, j] = np.nanpercentile(near, share)
        return out

    # --- her torso -----------------------------------------------------------------
    def _measure_torso(self, body, pix):
        """The front of her neck, chest and shirt as the first surface met from
        her axis outward, rags taken out, with the colours of skin and cloth."""
        tree = BVHTree.FromObject(body, bpy.context.evaluated_depsgraph_get())
        H, W = pix.shape[:2]
        angle = np.linspace(-NAPE, NAPE, 128)
        height = np.linspace(TOP, LOW, 100)
        radius, where = self._first_hits(body, tree, AXIS_X, angle, height, 0.19)
        colour = np.full((len(height), len(angle), 3), np.nan)
        cloth = []
        for i, j in zip(*np.nonzero(np.isfinite(radius))):
            u, v = where[i, j]
            rgb = pix[int(v * (H - 1)), int(u * (W - 1)), :3]
            lum = float(rgb @ np.array([0.30, 0.59, 0.11]))
            if rgb[0] > rgb[1] * 1.15 and 0.36 < lum < 0.80 and height[i] > 0.39:
                colour[i, j] = rgb
            if height[i] < 0.38 and abs(angle[j]) < 0.6 and rgb[1] > rgb[0] * 0.88 and 0.08 < lum < 0.45:
                cloth.append(rgb)
        self.cloth = np.median(np.array(cloth), 0) if len(cloth) > 30 else np.array([0.30, 0.27, 0.18])
        self.torso_r = np.minimum(self._filled(self._without_rags(radius, 3, 30)), 0.175)
        self.torso_rgb = np.clip(self._filled(colour), 0, 1)
        self.torso_at = (angle, height)
        nape = np.ix_(height >= 0.583, np.abs(angle) > 1.25)
        self.torso_r[nape] = np.minimum(self.torso_r[nape], 0.054)
        # how far round each height goes: to the nape above, to WIDE below
        reach = []
        for z in height:
            a, most = 0.0, SPAN
            while a < most and math.sin(a) * max(self._torso_radius(a, z), self._torso_radius(-a, z)) < WIDE:
                a += 0.02
            reach.append(min(a, most))
        pad = np.pad(np.array(reach), 4, mode="edge")
        self.torso_wide = np.convolve(pad, np.ones(9) / 9, mode="valid")
        print("dry: shirt colour", (self.cloth * 255).round())

    def _torso_point(self, a, z, raised):
        r = self._torso_radius(a, z) + raised
        x, y = AXIS_X + math.cos(a) * r, math.sin(a) * r
        neck = smooth(0.490, 0.542, z)  # the neck as thick as the pictures have it
        if neck > 0:
            nx, ny = self._neck(a, z)
            x, y = x + (nx - x) * neck, y + (ny - y) * neck
        return self.warp(np.array([(x, y, z)]))[0]

    @staticmethod
    def _neck(a, z, scale=1.0):
        """Her neck's cross-section: an ellipse, drawn in where it enters the head."""
        scale *= 1.0 - 0.22 * smooth(0.584, 0.625, z)
        deep = float(np.interp(z, (0.50, 0.56, 0.60), (0.048, 0.064, 0.072))) if math.cos(a) > 0 else 0.078
        flare = 1.0 + 0.10 * smooth(0.560, 0.520, z)  # wider into her shoulders
        return (-0.030 + math.cos(a) * deep * scale * flare, math.sin(a) * 0.057 * scale * flare)

    def _reach(self, z):
        return float(np.interp(-z, -self.torso_at[1], self.torso_wide))

    def _unstrap(self, body, pix):
        """Her backpack straps are part of the scan: raised bands over her top,
        down her front and crossed on her back. Whatever stands more than a few
        millimetres off her measured body (and is not her arm) is laid back onto
        it; its colour is taken from what lies round it later (paint)."""
        me = body.data
        names = [g.name for g in body.vertex_groups]
        arm = {"upperarm_l", "upperarm_r", "forearm_l", "forearm_r", "hand_l", "hand_r"}
        angle, height = self.torso_at
        H, W = pix.shape[:2]
        uvl = me.uv_layers.active.data
        raised = np.zeros(len(me.vertices), bool)
        lift = np.zeros(len(me.vertices))
        shade = np.zeros((len(me.vertices), 3))  # each vertex's colour in the scan
        for poly in me.polygons:
            for li in poly.loop_indices:
                u, v = uvl[li].uv
                shade[me.loops[li].vertex_index] = pix[int((v % 1.0) * (H - 1)), int((u % 1.0) * (W - 1)), :3]
        for v in me.vertices:
            p = v.co
            if not (0.255 < p.z < 0.540 and abs(p.y) < 0.175):
                continue
            a = math.atan2(p.y, p.x - AXIS_X)
            if abs(a) > angle[-1] - 0.05:
                continue
            total = sum(g.weight for g in v.groups) or 1.0
            if sum(g.weight for g in v.groups if names[g.group] in arm) / total > 0.25:
                continue
            off = math.hypot(p.x - AXIS_X, p.y) - self._torso_radius(a, p.z)
            r, g, b = shade[v.index]
            # on her back they lie nearly flat: there their colour tells them
            strapish = p.x < -0.055 and r > g * 1.12 and r * 0.30 + g * 0.59 + b * 0.11 < 0.25
            if off > 0.0028 or (strapish and off > 0.0006):
                raised[v.index], lift[v.index] = True, max(off, 0.0)
        # a band, not a fold of her top: keep what has enough raised neighbours
        bm = bmesh.new()
        bm.from_mesh(me)
        bm.verts.ensure_lookup_table()
        for _ in range(2):
            keep = raised.copy()
            for v in bm.verts:
                if raised[v.index]:
                    near = [e.other_vert(v).index for e in v.link_edges]
                    keep[v.index] = sum(raised[i] for i in near) >= max(2, len(near) // 2)
            raised = keep
        # the faces they make, by their texture triangles (they survive the weld)
        self.strap_uv, self.strap_at, ring = [], [], set()
        for f in bm.faces:
            if all(raised[v.index] for v in f.verts):
                self.strap_uv.append([tuple(l[bm.loops.layers.uv.active].uv) for l in f.loops])
                self.strap_at.append(tuple(f.calc_center_median()))
                ring.update(e.other_vert(v).index for v in f.verts for e in v.link_edges)
        # what lies round them gives the colour
        self.strap_round = []
        for f in bm.faces:
            if not any(raised[v.index] for v in f.verts) and any(v.index in ring for v in f.verts):
                uv = sum((l[bm.loops.layers.uv.active].uv for l in f.loops), Vector((0.0, 0.0))) / len(f.loops)
                self.strap_round.append((tuple(f.calc_center_median()), (uv.x % 1.0, uv.y % 1.0)))
        # laid back onto her, softly at the edges
        moved = 0
        for v in bm.verts:
            if raised[v.index]:
                p = v.co
                a = math.atan2(p.y, p.x - AXIS_X)
                d = Vector((math.cos(a), math.sin(a), 0.0))
                p -= d * (lift[v.index] - 0.0008)
                moved += 1
        for _ in range(4):  # the steps where the band met her, smoothed
            for v in bm.verts:
                if raised[v.index] or v.index in ring:
                    near = [e.other_vert(v).co for e in v.link_edges]
                    if near:
                        v.co = v.co.lerp(sum(near, Vector()) / len(near), 0.35)
        bm.to_mesh(me)
        bm.free()
        print("dry: laid", moved, "vertices of her backpack straps back onto her;", len(self.strap_uv), "faces to repaint")

    def _paint_unstrapped(self, pix):
        """The straps' texels filled from the texture round them, coarse to fine
        (at a quarter of the atlas), with a little grain."""
        if not self.strap_uv:
            return
        H, W = pix.shape[:2]
        S = 4
        h, w = H // S, W // S
        hole = np.zeros((h, w), bool)
        full = np.zeros((H, W), bool)
        for tri in self.strap_uv:
            T = np.array(tri) % 1.0 * (W, H)
            for k in range(1, len(T) - 1):
                a, b, c = T[0], T[k], T[k + 1]
                lo = np.maximum(np.floor(np.minimum(np.minimum(a, b), c)).astype(int) - 2, 0)
                hi = np.minimum(np.ceil(np.maximum(np.maximum(a, b), c)).astype(int) + 3, (W, H))
                if (hi - lo).max() > 400:
                    continue
                gx, gy = np.meshgrid(np.arange(lo[0], hi[0]) + 0.5, np.arange(lo[1], hi[1]) + 0.5)
                d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
                if abs(d) < 1e-9:
                    continue
                l0 = ((b[1] - c[1]) * (gx - c[0]) + (c[0] - b[0]) * (gy - c[1])) / d
                l1 = ((c[1] - a[1]) * (gx - c[0]) + (a[0] - c[0]) * (gy - c[1])) / d
                full[lo[1]:hi[1], lo[0]:hi[0]] |= (l0 >= -0.25) & (l1 >= -0.25) & (l0 + l1 <= 1.25)
        hole = full.reshape(h, S, w, S).any((1, 3))
        small = pix[:, :, :3].reshape(h, S, w, S, 3).mean((1, 3))
        lum = small @ np.array([0.30, 0.59, 0.11], np.float32)
        known = ~hole & (lum > 0.04)  # not the empty atlas between her pieces
        tone = np.median(small[known], 0)
        filled = project.fill(small, known, tone)
        up = filled.repeat(S, 0).repeat(S, 1)
        rng = np.random.default_rng(13)
        grain = rng.uniform(0.95, 1.05, (H // 2, W // 2, 1)).astype(np.float32).repeat(2, 0).repeat(2, 1)
        rgb = pix[:, :, :3]
        rgb[full] = (up * grain)[full]
        print("dry: repainted", int(full.sum()), "texels of her straps from what lies round them")

    def _paint_cloth(self, pix):
        """The scan's tank top left at her sides and back: its dark, torn texture
        (backpack webbing, dirt) becomes the same clean cloth as the new front."""
        tris = getattr(self, "cloth_uv", None)
        if not tris:
            return
        H, W = pix.shape[:2]
        full = np.zeros((H, W), bool)
        for tri in tris:
            T = np.array(tri) % 1.0 * (W, H)
            for k in range(1, len(T) - 1):
                a, b, c = T[0], T[k], T[k + 1]
                lo = np.maximum(np.floor(np.minimum(np.minimum(a, b), c)).astype(int) - 1, 0)
                hi = np.minimum(np.ceil(np.maximum(np.maximum(a, b), c)).astype(int) + 2, (W, H))
                if (hi - lo).max() > 300:
                    continue
                gx, gy = np.meshgrid(np.arange(lo[0], hi[0]) + 0.5, np.arange(lo[1], hi[1]) + 0.5)
                d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
                if abs(d) < 1e-9:
                    continue
                l0 = ((b[1] - c[1]) * (gx - c[0]) + (c[0] - b[0]) * (gy - c[1])) / d
                l1 = ((c[1] - a[1]) * (gx - c[0]) + (a[0] - c[0]) * (gy - c[1])) / d
                full[lo[1]:hi[1], lo[0]:hi[0]] |= (l0 >= 0) & (l1 >= 0) & (l0 + l1 <= 1)
        rgb = pix[:, :, :3]
        skin = (rgb[..., 0] > 0.42) & (rgb[..., 0] - rgb[..., 2] > 0.12)
        sel = full & ~skin
        rng = np.random.default_rng(21)
        weave = rng.uniform(0.95, 1.05, (H // 2 + 1, W // 2 + 1, 1)).repeat(2, 0).repeat(2, 1)[:H, :W]
        fold = 1.0 + 0.10 * np.sin(np.arange(W)[None, :] / 37.0 + np.arange(H)[:, None] / 53.0)[..., None]
        rgb[sel] = np.clip(np.asarray(self.cloth) * weave * fold, 0, 1)[sel]
        if os.environ.get("VF_DIAG_PIECES"):  # DIAG: her top's sides and back yellow
            rgb[sel] = (1.0, 1.0, 0.0)
        print("dry: repainted", int(sel.sum()), "texels of the scan's tank top at sides and back")

    def _torso_radius(self, a, z):
        angle, height = self.torso_at
        j = np.interp(a, angle, np.arange(len(angle)))
        i = np.interp(-z, -height, np.arange(len(height)))
        i0, j0 = int(min(i, len(height) - 2)), int(min(j, len(angle) - 2))
        di, dj = i - i0, j - j0
        t = self.torso_r
        return float((t[i0, j0] * (1 - dj) + t[i0, j0 + 1] * dj) * (1 - di)
                     + (t[i0 + 1, j0] * (1 - dj) + t[i0 + 1, j0 + 1] * dj) * di)

    def _torso_grid(self):
        """Where every vertex of the new front lies, row by row from the jaw down:
        under the chin and down her neck, skin to the neckline, the hem, cloth."""
        rows = SKINNED + 1 + 2 + CLOTH_ROWS - 1
        P = np.zeros((rows, COLS, 3))
        # the jaw's edge, by the direction it lies in from the neck's axis
        ring = self.jaw_ring
        turn = np.arctan2(ring[:, 1], ring[:, 0] - AXIS_X)
        order = np.argsort(turn)
        turn, ring = turn[order], ring[order]
        for j in range(COLS):
            t = 2.0 * j / (COLS - 1) - 1.0
            a = t * self._reach(TOP)
            jaw = np.array([np.interp(a, turn, ring[:, k], period=2 * math.pi) for k in range(3)])
            for k in range(NECK_ROWS):
                q = k / NECK_ROWS
                z = jaw[2] - (jaw[2] - TOP) * q ** 1.5  # level under the chin first
                nx, ny = self._neck(a, z)
                neck = self.warp(np.array([(nx, ny, z)]))[0]
                draw = smooth(0.0, 0.55, q)
                tuck = 0.07 * (1.0 - smooth(0.0, 0.12, q))
                draw = draw + tuck * (1.0 - draw)
                P[k, j] = (jaw[0] + (neck[0] - jaw[0]) * draw, jaw[1] + (neck[1] - jaw[1]) * draw,
                           z + 0.005 * (1.0 - smooth(0.0, 0.12, q)))
            edge = self.neckline(0.0)
            for _ in range(6):  # where this column crosses the neckline
                a_ = t * self._reach(edge)
                edge = 0.5 * edge + 0.5 * self.neckline(math.sin(a_) * self._torso_radius(a_, edge))
            strap = edge >= TOP - 0.02  # out here the front of her shirt is a strap: cloth right up to the top
            edge = TOP - 0.0005 if strap else edge
            column = [(TOP + (edge - TOP) * k / SKIN_ROWS, 0.0) for k in range(SKIN_ROWS + 1)]
            bump = 0.0024 if strap else 0.0036
            column += [(edge - 0.0012, bump), (edge - 0.0095, bump)]  # the hem
            below = edge - 0.0108
            column += [(below + (LOW - below) * k / (CLOTH_ROWS - 2), 0.0024) for k in range(CLOTH_ROWS - 1)]
            for i, (z, raised) in enumerate(column):
                P[NECK_ROWS + i, j] = self._torso_point(t * self._reach(z), z, raised)
        return P

    def _clear_torso(self, body, pix):
        bm = bmesh.new()
        bm.from_mesh(body.data)
        gone = []
        for f in bm.faces:
            c = f.calc_center_median()
            # up to the jaw by her neck, only to the collar line out on the shoulders
            if not (LOW + 0.010 < c.z < (0.600 if abs(c.y) < 0.066 else 0.546) and abs(c.y) < 0.100):
                continue
            a = math.atan2(c.y, c.x - AXIS_X)
            off = math.hypot(c.x - AXIS_X, c.y) - self._torso_radius(a, c.z)
            if abs(a) < self._reach(c.z) - 0.05 and off > -0.030:
                gone.append(f)
        # rags of the scan's locks standing up behind the sides of her neck
        layer = bm.loops.layers.uv.active
        H, W = pix.shape[:2]
        for f in bm.faces:
            c = f.calc_center_median()
            behind = c.x < -0.030  # behind the neck the hair covers: nothing need stay there
            if not (0.058 < abs(c.y) < 0.160 and c.x < 0.012 and (0.522 if behind else 0.532) < c.z < 0.645) or f in gone:
                continue
            u, v = sum((loop[layer].uv for loop in f.loops), Vector((0.0, 0.0))) / len(f.loops)
            r, g, b = pix[int((v % 1.0) * (H - 1)), int((u % 1.0) * (W - 1)), :3]
            if c.z > 0.566 or (behind and r > g * 1.12):  # in front, low down, are her shoulders
                gone.append(f)
        bmesh.ops.delete(bm, geom=gone, context="FACES")
        bm.to_mesh(body.data)
        bm.free()
        print("dry: new torso front in place of", len(gone), "faces")

    @staticmethod
    def neckline(y):
        """The scoop of her shirt, from the reference picture."""
        return 0.4155 + 0.142 * (min(abs(y), 0.10) / 0.10) ** 5  # (read off the studio picture: a wide, round U)

    def _object(self, body, name, verts, faces, uvs):
        me = bpy.data.meshes.new(name)
        me.from_pydata(verts, [], faces)
        me.update()
        layer = me.uv_layers.new(name=body.data.uv_layers.active.name)
        for poly in me.polygons:
            for li in poly.loop_indices:
                layer.data[li].uv = uvs[me.loops[li].vertex_index]
            poly.use_smooth = True
        if body.data.materials:
            me.materials.append(body.data.materials[0])
        obj = bpy.data.objects.new(name, me)
        bpy.context.scene.collection.objects.link(obj)
        near = KDTree(len(self.worn))
        for i, (co, _) in enumerate(self.worn):
            near.insert(co, i)
        near.balance()
        groups = {}
        for i, p in enumerate(verts):
            weights = self.worn[near.find(p)[1]][1]
            total = sum(w for _, w in weights) or 1.0
            for g, w in weights:
                group = groups.get(g) or groups.setdefault(g, obj.vertex_groups.new(name=g))
                group.add([i], w / total, "ADD")
        return obj

    def eyes(self, arm, cam_dist, cam_drop, cam_f, width, height):
        """Lid outlines and irises for blender_eyes.add_eyes, in the pixels of
        its straight camera, from the front picture."""
        bones = [arm.data.bones[n].head_local for n in ("eye_l", "eye_r")]
        mid = (bones[0] + bones[1]) * 0.5
        eye = Vector((mid.x + cam_dist, mid.y, mid.z - cam_drop))
        pos, right, up, ahead, f = project.fit.camera(project.FIT["cameras"]["front"])

        def straight(p):
            d = eye.x - p[0]
            return (width / 2 + cam_f * (p[1] - eye.y) / d, height / 2 - cam_f * (p[2] - eye.z) / d)

        def onto(u, v, x):  # the picture's ray through (u, v), met at depth x
            d = ahead + right * ((u - project.fit.W / 2) / f) - up * ((v - project.fit.H / 2) / f)
            return pos + d * ((x - pos[0]) / d[0])

        lids, irises = {}, {}
        for key, poly, iris in zip("ab", project.VIEWS["front"]["eyes"], ("iris_r", "iris_l")):
            depth = project.FIT["points"][iris][0]
            lids[key] = [straight(onto(u, v, depth - 0.001)) for u, v in poly]
            irises[key] = straight(project.FIT["points"][iris])
        return lids, irises

    def _block(self, u, v):
        u0, v0, du, dv = self.skin_uv
        return (u0 + du * u, v0 + dv * v)

    def _lie_on(self, body):
        """The hair's lower surface: her new head, and its thickness on it."""
        tree = BVHTree.FromObject(body, bpy.context.evaluated_depsgraph_get())
        table = np.zeros((self.TH, self.PH))
        for i in range(self.TH):
            th = math.radians(150.0 * i / (self.TH - 1))
            for j in range(self.PH):
                ph = 2 * math.pi * j / self.PH
                d = Vector((math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph), math.cos(th)))
                hit = tree.ray_cast(CENTRE, d, 0.20)
                head = hit[3] if hit[0] is not None and hit[3] < 0.165 else float(self.table[i, j]) - 0.006
                thick = 0.008 + 0.012 * max(d.z, 0.0) + 0.010 * max(-d.x, 0.0) + 0.009 * abs(d.y)
                flat = smooth(0.25, 0.60, d.x)  # close to her brow
                thick = thick * (1.0 - flat) + (0.003 + 0.010 * smooth(0.80, 0.97, d.z)) * flat
                table[i, j] = head + thick
        for _ in range(2):
            table = (table * 4 + np.roll(table, 1, 1) + np.roll(table, -1, 1)
                     + np.vstack([table[:1], table[:-1]]) + np.vstack([table[1:], table[-1:]])) / 8
        self.table = table

    @staticmethod
    def _jaw(z, a):
        """The height of the head's ring z at angle a: its lower edge rises from
        the chin to under the ears, as a jaw does."""
        low = np.interp(np.abs(a), (0.0, 0.45, 1.0, 1.55, 2.2, np.pi), (0.588, 0.590, 0.608, 0.632, 0.620, 0.610))
        return np.where(z < 0.668, 0.668 - (0.668 - z) * (0.668 - low) / (0.668 - 0.588), z)

    # --- her neck behind and the tops of her shoulders -----------------------------
    def _yoke_grid(self, body):
        """One surface from the jaw down the sides and back of her neck and out
        over her shoulders, where the scan has nothing but rags under its hair."""
        tree = BVHTree.FromObject(body, bpy.context.evaluated_depsgraph_get())
        ring = self.jaw_ring
        turn = np.arctan2(ring[:, 1], ring[:, 0] - AXIS_X)
        order = np.argsort(turn)
        turn, ring = turn[order], ring[order]
        angle = np.linspace(YOKE_FROM, 2 * math.pi - YOKE_FROM, YOKE_COLS)
        P = np.zeros((NECK_ROWS + YOKE_ROWS + 1, YOKE_COLS, 3))
        edge = np.array(YOKE_EDGE)
        # where it ends, column by column; the scan's rags below made this
        # edge a saw, so it is smoothed along the columns before it is used
        ends = np.zeros((YOKE_COLS, 3))
        for j, round_ in enumerate(angle):
            a = round_ if round_ <= math.pi else round_ - 2 * math.pi
            x, y, z = (float(np.interp(abs(a), edge[:, 0], edge[:, k])) for k in (1, 2, 3))
            y = math.copysign(y, a)
            hit = tree.ray_cast(Vector((x, y, z + 0.05)), Vector((0.0, 0.0, -1.0)), 0.07)
            if hit[0] is not None and abs(hit[0].z - z) < 0.050 and abs(a) < 2.6:
                z = hit[0].z - YOKE_SINK  # end inside her own shoulder, out of sight
            ends[j] = (x, y, z)
        for _ in range(YOKE_SMOOTH):
            pad = np.pad(ends, ((1, 1), (0, 0)), mode="edge")
            ends = 0.25 * pad[:-2] + 0.5 * ends + 0.25 * pad[2:]
        for j, round_ in enumerate(angle):
            a = round_ if round_ <= math.pi else round_ - 2 * math.pi
            jaw = np.array([np.interp(a, turn, ring[:, k], period=2 * math.pi) for k in range(3)])
            for k in range(NECK_ROWS):  # as the front of the neck is made
                q = k / NECK_ROWS
                z = jaw[2] - (jaw[2] - TOP) * q ** 1.5
                nx, ny = self._neck(a, z)
                neck = self.warp(np.array([(nx, ny, z)]))[0]
                draw = smooth(0.0, 0.55, q)
                draw += 0.07 * (1.0 - smooth(0.0, 0.12, q)) * (1.0 - draw)
                P[k, j] = (jaw[0] + (neck[0] - jaw[0]) * draw, jaw[1] + (neck[1] - jaw[1]) * draw,
                           z + 0.005 * (1.0 - smooth(0.0, 0.12, q)))
            nx, ny = self._neck(a, TOP)
            root = self.warp(np.array([(nx, ny, TOP)]))[0]
            end = ends[j]
            bend = 0.5 * (root + end)
            bend[2] = root[2] - 0.006 - 0.028 * smooth(2.4, math.pi, abs(a))  # the slope of a trapezius
            for k in range(YOKE_ROWS + 1):
                t = k / YOKE_ROWS
                P[NECK_ROWS + k, j] = (1 - t) ** 2 * root + 2 * t * (1 - t) * bend + t ** 2 * end
            inside = 0.0009 * smooth(2.0, 1.75, abs(a))
            if inside > 0:
                away = P[:, j, :2] - np.array((AXIS_X, 0.0))
                P[:, j, :2] -= away / np.maximum(np.linalg.norm(away, axis=1), 1e-6)[:, None] * inside
        return self._shoulder_line(P)

    @staticmethod
    def _shoulder_line(P, turns=30):
        """Raise or lower the yoke until, seen from the short-hair picture's
        camera, its top edge is that picture's shoulder line (views.json
        short.top: pixel column, row). Each spot moves as far as it is part of
        that edge; the upper neck under her jaw and the yoke's end inside her
        shoulder stay."""
        view, cam = project.VIEWS.get("short", {}), project.FIT["cameras"].get("short")
        if not view.get("top") or cam is None:
            return P
        top = np.array(view["top"], float)
        gap = np.diff(top[:, 0]) > 20  # her neck and chin between the two sides
        pos, right, up, ahead, f = project.fit.camera(cam)
        rows, cols = P.shape[:2]
        k = np.arange(rows)[:, None] * np.ones((1, cols))
        t = np.clip((k - NECK_ROWS) / YOKE_ROWS, 0.0, 1.0)

        def judged(u):  # columns the shoulder line is known for
            ok = (u >= top[0, 0]) & (u <= top[-1, 0])
            for i in np.nonzero(gap)[0]:
                ok &= ~((u > top[i, 0]) & (u < top[i + 1, 0]))
            return ok

        for turn in range(turns):
            at = project.fit.project(cam, P.reshape(-1, 3)).reshape(rows, cols, 2)
            u, v = at[..., 0], at[..., 1]
            want = np.interp(u, top[:, 0], top[:, 1])
            b = np.floor(u / 3.0).astype(int)
            b0 = b.min()
            edge = np.full(b.max() - b0 + 1, np.inf)
            np.minimum.at(edge, (b - b0).ravel(), v.ravel())
            now = edge[b - b0]
            need = np.where(judged(u), now - want, 0.0)  # px: > 0, she is too low here
            near = np.clip(1.0 - (v - now) / 28.0, 0.0, 1.0)
            free = np.where(k < NECK_ROWS, np.clip((0.588 - P[..., 2]) / 0.020, 0.0, 1.0),
                            1.0 - np.clip((t - 0.80) / 0.20, 0.0, 1.0))
            depth = (P - pos) @ ahead
            dz = need * depth / f * near * free
            for _ in range(4):
                pad = np.pad(dz, 1, mode="edge")
                dz = (dz * 2 + pad[:-2, 1:-1] + pad[2:, 1:-1] + pad[1:-1, :-2] + pad[1:-1, 2:]) / 6
            P[..., 2] += np.clip(dz * 0.9, -0.005, 0.005) * free
            if turn in (0, turns - 1):
                bins = (np.arange(len(edge)) + b0) * 3.0 + 1.5
                ok = np.isfinite(edge) & judged(bins)
                miss = np.abs(edge[ok] - np.interp(bins[ok], top[:, 0], top[:, 1]))
                print("dry: shoulder line turn %d: off by mean %.1f px, worst %.0f" % (turn, miss.mean(), miss.max()))
        return P

    def _clear_yoke(self, body, pix):
        """What of the scan lies outside the new yoke goes: it is rags there."""
        P = self.yoke
        rows, cols = P.shape[:2]
        quads = [(i * cols + j, (i + 1) * cols + j, (i + 1) * cols + j + 1, i * cols + j + 1)
                 for i in range(rows - 1) for j in range(cols - 1)]
        tree = project.tree_of(P.reshape(-1, 3), quads)
        centre = Vector((-0.045, 0.0, 0.33))  # inside her chest
        bm = bmesh.new()
        bm.from_mesh(body.data)
        layer = bm.loops.layers.uv.active
        H, W = pix.shape[:2]
        gone = []
        for f in bm.faces:
            c = f.calc_center_median()
            if not (0.30 < c.z < 0.598 and abs(c.y) < 0.190 and c.x < 0.040):
                continue
            way = c - centre
            hit = tree.ray_cast(centre, way.normalized(), way.length + 0.004)
            if hit[0] is None:
                continue
            if 0.082 < abs(c.y) < 0.135:  # her straps lie over it: only skin goes there
                u, v = sum((loop[layer].uv for loop in f.loops), Vector((0.0, 0.0))) / len(f.loops)
                r, g, b = pix[int((v % 1.0) * (H - 1)), int((u % 1.0) * (W - 1)), :3]
                if not (r > 0.42 and r - b > 0.12):
                    continue
            gone.append(f)
        bmesh.ops.delete(bm, geom=gone, context="FACES")
        # loose shards left hanging behind her shoulders
        at = {}
        bm.verts.ensure_lookup_table()
        for v in bm.verts:
            at.setdefault((round(v.co.x, 5), round(v.co.y, 5), round(v.co.z, 5)), []).append(v)
        twins = {v: g for g in at.values() for v in g}
        seen, shards = set(), []
        for v in bm.verts:
            if v in seen:
                continue
            stack, isle = [v], []
            seen.add(v)
            while stack:
                a = stack.pop()
                isle.append(a)
                for o in [e.other_vert(a) for e in a.link_edges] + twins[a]:
                    if o not in seen:
                        seen.add(o)
                        stack.append(o)
            mid = sum((q.co for q in isle), Vector()) / len(isle)
            if len(isle) < 700 and mid.x < -0.075 and 0.33 < mid.z < 0.62 and abs(mid.y) < 0.19:
                shards.extend(isle)
        bmesh.ops.delete(bm, geom=shards, context="VERTS")
        # what is left of the scan's tank top at her sides and back: its UV triangles
        layer = bm.loops.layers.uv.active
        self.cloth_uv = []
        names = [g.name for g in body.vertex_groups]
        limbs = {"upperarm_l", "upperarm_r", "forearm_l", "forearm_r", "hand_l", "hand_r"}
        deform = bm.verts.layers.deform.active

        def limb(v):  # how much of this vertex is her arm
            if deform is None:
                return 0.0
            w = v[deform]
            total = sum(w.values()) or 1.0
            return sum(x for g, x in w.items() if names[g] in limbs) / total

        for f in bm.faces:
            c = f.calc_center_median()
            # her top's sides run out under the arms: its texture there is as torn as at the back
            if 0.10 < c.z < 0.60 and abs(c.y) < 0.300 and c.x < 0.090:
                if sum(limb(v) for v in f.verts) / len(f.verts) > 0.25:
                    continue
                self.cloth_uv.append([tuple(loop[layer].uv) for loop in f.loops])
        bm.to_mesh(body.data)
        bm.free()
        print("dry: yoke in place of", len(gone), "faces; took off", len(shards), "vertices of shards")

    @staticmethod
    def _yoke_cloth(p):
        """Is this spot of the yoke under her tank top? Its straps run over her
        shoulders close to the neck; behind, a low round neckline and armholes
        cut in towards the straps (as the back and top pictures show)."""
        x, y, z = p[..., 0], np.abs(p[..., 1]), p[..., 2]
        band = (y > 0.090) & (y < 0.121)
        back = x < -0.055
        scoop = back & (y <= 0.090) & (z < 0.430 + 10.0 * y ** 2)
        side = back & (y > 0.090) & (z < 0.432 - 2.0 * (y - 0.090))
        return band | scoop | side

    def _yoke_object(self, body):
        P = self.yoke
        rows, cols = P.shape[:2]
        u0, v0, du, dv = self.yoke_uv
        verts = [Vector(p) for p in P.reshape(-1, 3)]
        uvs = [(u0 + du * (0.01 + 0.98 * j / (cols - 1)), v0 + dv * (0.01 + 0.98 * i / (rows - 1)))
               for i in range(rows) for j in range(cols)]
        faces = [(i * cols + j, (i + 1) * cols + j, (i + 1) * cols + j + 1, i * cols + j + 1)
                 for i in range(rows - 1) for j in range(cols - 1)]
        out = 0.0  # wound so that it faces away from her
        for a, b, c, _ in faces[::53]:
            mid = (verts[a] + verts[b] + verts[c]) / 3
            away = mid - Vector((AXIS_X, 0.0, min(mid.z, 0.60) - 0.10))
            out += 1.0 if (verts[b] - verts[a]).cross(verts[c] - verts[a]).dot(away) > 0 else -1.0
        if out < 0:
            faces = [f[::-1] for f in faces]
        skin = [0.0 if cloth else 1.0 for cloth in self._yoke_cloth(P.reshape(-1, 3))]
        return self._object(body, "dry_yoke", verts, faces, uvs), skin

    def _paint_yoke(self, pix, normal_pix, used, cell):
        H, W = pix.shape[:2]
        size = next(((n, gx, gy) for n in (6, 4, 3, 2) for gy in range(1, used.shape[0] - n - 1)
                     for gx in range(1, used.shape[1] - n - 1) if not used[gy: gy + n, gx: gx + n].any()), None)
        if size is None:
            raise SystemExit("dry: no free room in the atlas for the yoke")
        n, gx, gy = size
        used[gy: gy + n, gx: gx + n] = True
        x0, y0, side = gx * cell, gy * cell, n * cell
        P = self.yoke
        rows, cols = P.shape[:2]
        row = np.clip((np.arange(side) / side - 0.01) / 0.98, 0.0, 1.0) * (rows - 1)
        col = np.clip((np.arange(side) / side - 0.01) / 0.98, 0.0, 1.0) * (cols - 1)
        r0 = np.minimum(row.astype(int), rows - 2)
        c0 = np.minimum(col.astype(int), cols - 2)
        dr, dc = (row - r0)[:, None, None], (col - c0)[None, :, None]
        at = ((P[r0][:, c0] * (1 - dc) + P[r0][:, c0 + 1] * dc) * (1 - dr)
              + (P[r0 + 1][:, c0] * (1 - dc) + P[r0 + 1][:, c0 + 1] * dc) * dr)
        angle = YOKE_FROM + col / (cols - 1) * (2 * math.pi - 2 * YOKE_FROM)
        a = np.where(angle <= math.pi, angle, angle - 2 * math.pi)
        rng = np.random.default_rng(9)
        yr = np.rint(row / (rows - 1) * (YMAP[0] - 1)).astype(int)
        yc = np.rint(col / (cols - 1) * (YMAP[1] - 1)).astype(int)
        skin = self.yoke_skin[yr][:, yc] * rng.uniform(0.985, 1.015, (side, side, 1))
        knit = rng.uniform(0.80, 1.18, (side // 2 + 1, side // 2 + 1, 1)).repeat(2, 0).repeat(2, 1)[:side, :side]
        cloth = self.cloth * knit
        under = self._yoke_cloth(at)
        hem = under & ~(self._yoke_cloth(at + np.array((0.0, 0.0, 0.005)))
                        & self._yoke_cloth(at + np.array((0.0, 0.004, 0.0)))
                        & self._yoke_cloth(at - np.array((0.0, 0.004, 0.0))))
        if len(self.torso_skin) == TORSO_SKIN_ONLY:
            out = np.where(under[..., None], cloth, skin)
            out = np.where(hem[..., None], self.cloth * 0.72, out)
        else:  # the pictures already show her straps and the edges of her shirt
            out = skin
        pix[y0: y0 + side, x0: x0 + side, :3] = np.clip(out, 0, 1)
        if normal_pix is not None:
            k_ = normal_pix.shape[0] / H
            normal_pix[int(y0 * k_): int((y0 + side) * k_), int(x0 * k_): int((x0 + side) * k_), :3] = (0.5, 0.5, 1.0)
        self.yoke_uv = (x0 / W, y0 / H, side / W, side / H)
        print("dry: yoke colours at cell", (gx, gy), "cells", n)

    # --- her head ------------------------------------------------------------------
    @staticmethod
    def _round(t):
        """The angle of column t in 0..1: back, over one side, the face (0.5),
        the other side; columns closer together across the face."""
        q = 2.0 * t - 1.0
        return math.pi * q * (0.55 + 0.45 * q * q)

    @staticmethod
    def _loft(a, z):
        """Radius of the bare head at this height and angle, from its profiles."""
        side = smooth(1.05, 2.1, abs(a))
        half = float(np.interp(z, HEAD_Z, HEAD_HALF)) * (1 - side) + float(np.interp(z, HEAD_Z, HEAD_NAPE)) * side
        deep = float(np.interp(z, HEAD_Z, HEAD_FRONT if math.cos(a) > 0 else HEAD_BACK))
        return ((abs(math.cos(a)) / deep) ** 2.2 + (abs(math.sin(a)) / half) ** 2.2) ** (-1 / 2.2)

    def _build_head(self, body, pix):
        """A clean head in place of the scan's torn one: one surface from the
        chin to the crown. The face is the scan's own, met from inside; the rest
        comes from her profiles. Ears are made anew."""
        me = body.data
        tree = BVHTree.FromObject(body, bpy.context.evaluated_depsgraph_get())
        uvl = me.uv_layers.active.data
        # cells of the atlas that no triangle of the model touches
        self.cells = self.W0 // 64
        used = np.zeros((self.cells, self.cells), bool)
        # (her wet locks, set aside, keep their places in it too)
        for part in [me] + ([self.locks.data] if self.locks else []):
            all_uv = np.empty(len(part.loops) * 2, np.float32)
            part.uv_layers.active.data.foreach_get("uv", all_uv)
            all_uv = all_uv.reshape(-1, 2)
            for poly in part.polygons:
                q = all_uv[poly.loop_start: poly.loop_start + poly.loop_total] % 1.0
                lo = np.floor(q.min(0) * self.cells).astype(int)
                hi = np.floor(q.max(0) * self.cells).astype(int)
                used[max(lo[1], 0): hi[1] + 1, max(lo[0], 0): hi[0] + 1] = True

        # the colour map's rows run down from the crown, its columns round her
        rows, cols = MAP
        z_top, z_low = HEAD_Z[-1], HEAD_Z[0]
        where = np.full((rows, cols, 2), np.nan, np.float32)  # source texel
        reach = np.full((rows, cols), np.nan, np.float32)     # how far the face is
        angles = [self._round(j / cols) for j in range(cols)]
        for i in range(rows):
            z = z_top + (z_low - z_top) * i / (rows - 1)
            if z > 0.806:
                continue
            for j, a in enumerate(angles):
                if abs(a) > 1.22:
                    continue
                hit = tree.ray_cast(Vector((HEAD_X, 0.0, z)), Vector((math.cos(a), math.sin(a), 0.0)), 0.18)
                if hit[0] is None:
                    continue
                poly = me.polygons[hit[2]]
                tri = [me.vertices[v].co for v in poly.vertices[:3]]
                uv = [uvl[l].uv.to_3d() for l in poly.loop_indices[:3]]
                t = barycentric_transform(hit[0], *tri, *uv)
                where[i, j] = (t.x % 1.0, t.y % 1.0)
                reach[i, j] = hit[3]
        self.head_where, self.head_reach = where, reach

        # the surface: face where the scan has one, the profiles elsewhere
        radius = np.zeros((RINGS + 1, ROUND))
        for i in range(RINGS + 1):
            z = z_top + (z_low - z_top) * i / RINGS
            mi = int(round(i / RINGS * (rows - 1)))
            for j in range(ROUND):
                a = self._round(j / ROUND)
                r = self._loft(a, float(self._jaw(z, a)))
                face = smooth(0.90, 0.55, abs(a)) * smooth(0.806, 0.790, z) * smooth(0.600, 0.625, z)
                if face > 0:
                    mj = int(round(j / ROUND * cols)) % cols
                    near = reach[max(mi - 3, 0): mi + 4, max(mj - 3, 0): mj + 4]
                    if np.isfinite(near).sum() > 12:
                        hit = float(np.nanmedian(near))
                        if abs(hit - r) < 0.030:
                            r = r + (hit - r) * face
                radius[i, j] = r
        for n in range(2):  # even out what is left of the scan's steps
            pad = np.pad(radius, ((1, 1), (0, 0)), mode="edge")
            mean = (pad[:-2] + pad[2:] + np.roll(radius, 1, 1) + np.roll(radius, -1, 1)) / 4
            keep = np.array([1.0 - 0.7 * smooth(1.2, 0.8, abs(self._round(j / ROUND))) for j in range(ROUND)])
            radius += (mean - radius) * keep[None, :]
        # the scan's nose ends in a point; the pictures show a rounder tip
        zs_ = z_top + (z_low - z_top) * np.arange(RINGS + 1) / RINGS
        as_ = np.array([self._round(j / ROUND) for j in range(ROUND)])
        def ramp(a, b, x):  # smooth() for arrays
            t = np.clip((x - a) / (b - a), 0.0, 1.0)
            return t * t * (3 - 2 * t)
        tip = (ramp(0.30, 0.10, np.abs(as_))[None, :]
               * (ramp(0.636, 0.652, zs_) * ramp(0.694, 0.678, zs_))[:, None])
        for _ in range(8):
            pad = np.pad(radius, ((1, 1), (0, 0)), mode="edge")
            radius += (0.5 * (pad[:-2] + pad[2:]) - radius) * 0.55 * tip

        # scan faces above the chin go (the little lashes stay)
        bm = bmesh.new()
        bm.from_mesh(me)
        gone = []
        for f in bm.faces:
            c = f.calc_center_median()
            lash = c.x > 0.05 and 0.012 < abs(c.y) < 0.056 and 0.698 < c.z < 0.718 and f.calc_area() < 2e-6
            if (c.z > 0.598 or (c.z > 0.580 and c.x > -0.02 and abs(c.y) < 0.07)) and not lash:
                if self.keep_hair:
                    # her old neck stays: only what the new head covers goes
                    jaw = float(self._jaw(HEAD_Z[0], math.atan2(c.y, c.x - HEAD_X)))
                    if c.z < jaw + 0.004:
                        continue
                gone.append(f)
        bmesh.ops.delete(bm, geom=gone, context="FACES")

        # tiles of the colour map, each on a free block of the atlas
        down, over = (RINGS + 1) // TILE + 1, ROUND // TILE
        spots = []
        for size in (2, 1):
            for gy in range(0, self.cells - size, size):
                for gx in range(0, self.cells - size, size):
                    if len(spots) < down * over and not used[gy: gy + size, gx: gx + size].any():
                        used[gy: gy + size, gx: gx + size] = True
                        spots.append((gx, gy, size))
        if len(spots) < down * over:
            raise SystemExit("dry: no free room in the atlas for her head")
        self.head_tiles = [(i, j, spots[i * over + j]) for i in range(down) for j in range(over)]
        edge = 4.0

        def tile_uv(i, j, row, col):
            gx, gy, size = spots[(row // TILE) * over + col // TILE]
            span = size * 64 - 2 * edge
            return ((gx * 64 + edge + span * (j - (col // TILE) * TILE) / TILE) / self.W0,
                    (gy * 64 + edge + span * (i - (row // TILE) * TILE) / TILE) / self.W0)

        self.warp = project.Warp()
        around = np.array([self._round(j / 512) for j in range(512)])
        sides = []
        for i in range(RINGS * 3 + 1):  # the head's surface, finely, before bending
            z = z_top + (z_low - z_top) * i / (RINGS * 3)
            r = np.interp(np.arange(512) / 512 * ROUND, np.arange(ROUND + 1),
                          np.append(radius[int(round(i / 3))], radius[int(round(i / 3)), 0]))
            sides.append(np.stack([HEAD_X + np.cos(around) * r, np.sin(around) * r, self._jaw(z, around)], 1))
        sides = np.concatenate(sides)
        if os.environ.get("VF_DUMP_HEAD"):  # to try the fitting outside Blender
            np.save(os.environ["VF_DUMP_HEAD"], sides)
        self.warp.fit_outline(sides[sides[:, 0] > HEAD_X])
        dl = bm.verts.layers.deform.verify()
        head, neck = body.vertex_groups["head"].index, body.vertex_groups["neck"].index
        layer = bm.loops.layers.uv.active

        def vert(p):
            v = bm.verts.new(p)
            w = 1.0 if p.x > HEAD_X else smooth(0.605, 0.660, p.z)
            v[dl][head] = w
            if w < 1.0:
                v[dl][neck] = 1.0 - w
            return v

        def at(z, a, r):
            return Vector(self.warp(np.array([(HEAD_X + math.cos(a) * r, math.sin(a) * r, float(self._jaw(z, a)))]))[0])

        grid = [[vert(at(z_top + (z_low - z_top) * i / RINGS, self._round(j / ROUND), radius[i, j]))
                 for j in range(ROUND)] for i in range(RINGS + 1)]
        self.jaw_ring = np.array([v.co for v in grid[RINGS]])  # the neck starts here
        for i in range(RINGS):
            for j in range(ROUND):
                f = bm.faces.new((grid[i][j], grid[i + 1][j], grid[i + 1][(j + 1) % ROUND], grid[i][(j + 1) % ROUND]))
                f.smooth = True
                for loop, (di, dj) in zip(f.loops, ((0, 0), (1, 0), (1, 1), (0, 1))):
                    loop[layer].uv = tile_uv(i + di, j + dj, i, j)

        crown = vert(sum((v.co for v in grid[0]), Vector()) / ROUND + Vector((0.0, 0.0, 0.0015)))
        for j in range(ROUND):
            f = bm.faces.new((crown, grid[0][j], grid[0][(j + 1) % ROUND]))
            f.smooth = True
            for loop, (di, dj) in zip(f.loops, ((0, 0.5), (0, 0), (0, 1))):
                loop[layer].uv = tile_uv(di, j + dj, 0, j)

        # ears: a shell with a rolled rim and a hollow, where the pictures have them
        spots = []
        for _ in range(2):
            spot = next((gx, gy) for gy in range(1, self.cells - 3) for gx in range(1, self.cells - 3)
                        if not used[gy: gy + 2, gx: gx + 2].any())
            used[spot[1]: spot[1] + 2, spot[0]: spot[0] + 2] = True
            spots.append(spot)
        self.ear_cells = spots
        NR, NA = 10, 36
        for side, spot, tag in ((1.0, spots[0], "l"), (-1.0, spots[1], "r")):
            def ear_uv(rho, ang, back, spot=spot):
                if back:  # the corner of the cell: plain skin
                    return ((spot[0] * 64 + 4 + 6 * rho) / self.W0, (spot[1] * 64 + 4 + 3 * ang) / self.W0)
                x = 0.5 + 0.47 * rho * math.cos(ang)
                y = 0.5 + 0.47 * rho * math.sin(ang)
                return ((spot[0] + 2 * x) * 64 / self.W0, (spot[1] + 2 * y) * 64 / self.W0)

            for back in (False, True):
                ring = [[(vert(Vector(self._ear(tag, k / NR, 2 * math.pi * n / NA, back))),
                          ear_uv(k / NR, 2 * math.pi * n / NA, back)) for n in range(NA)] for k in range(1, NR + 1)]
                middle = (vert(Vector(self._ear(tag, 0.0, 0.0, back))), ear_uv(0.0, 0.0, back))
                faces = [(middle, ring[0][n], ring[0][(n + 1) % NA]) for n in range(NA)]
                faces += [(ring[k][n], ring[k + 1][n], ring[k + 1][(n + 1) % NA], ring[k][(n + 1) % NA])
                          for k in range(NR - 1) for n in range(NA)]
                out = self._ear_out(tag) * (-1.0 if back else 1.0)
                for corners in faces:
                    a_, b_, c_ = (v.co for v, _ in corners[:3])
                    if (b_ - a_).cross(c_ - a_).dot(out) < 0:
                        corners = corners[::-1]
                    f = bm.faces.new([v for v, _ in corners])
                    f.smooth = True
                    for loop, (_, uv) in zip(f.loops, corners):
                        loop[layer].uv = uv
        self.head_radius = radius
        bm.to_mesh(me)
        bm.free()
        print("dry: a new head in place of", len(gone), "faces")

    def _ear_out(self, tag):
        P = {k: Vector(project.FIT["points"][k + "_" + tag]) for k in ("eartop", "lobe", "tragus", "earback")}
        out = (P["eartop"] - P["lobe"]).cross(P["tragus"] - P["earback"]).normalized()
        return out if out.y * (1.0 if tag == "l" else -1.0) >= 0 else -out

    def _ear(self, tag, rho, ang, back):
        """A point of the ear `tag` ("l"/"r"): rho 0..1 out from its middle."""
        side = 1.0 if tag == "l" else -1.0
        P = {k: Vector(project.FIT["points"][k + "_" + tag]) for k in ("eartop", "lobe", "tragus", "earback")}
        middle = (P["eartop"] + P["lobe"] + P["tragus"] + P["earback"]) / 4
        up = (P["eartop"] - P["lobe"]) * 0.47
        ahead = (P["tragus"] - P["earback"]) * 0.50
        out = up.cross(ahead).normalized()
        if out.y * side < 0:
            out = -out
        h, v = math.cos(ang) * rho, math.sin(ang) * rho
        wide = 1.0 - 0.26 * max(0.0, -math.sin(ang))  # the lobe is narrower
        rim = math.exp(-((rho - 0.86) / 0.11) ** 2)
        bowl = math.exp(-((v + 0.12) / 0.36) ** 2 - ((h - 0.22) / 0.40) ** 2)
        relief = 0.0042 * rim - 0.0045 * bowl + 0.001
        if back:
            relief = -0.0040 * (1.0 - rho * rho) + 0.0012 * rim
        return tuple(middle + up * v + ahead * h * wide + out * (relief + 0.0035))

    def _face_path(self):
        # VF_FACE_FILE: keep a trial's colours away from the model's own
        name = WET_FACE if self.keep_hair else FACE
        return os.environ.get("VF_FACE_FILE") or os.path.join(os.path.dirname(bpy.data.filepath), name)

    def _face_map(self):
        """Her skin from the three pictures, over the head's (row, column) map and
        over the two ears; where no picture sees it, carried on from what does."""
        rows, cols = MAP
        z_top, z_low = HEAD_Z[-1], HEAD_Z[0]
        radius = self.head_radius
        mi = np.arange(rows) / (rows - 1) * RINGS
        mj = np.arange(cols) / cols * ROUND
        i0, j0 = np.minimum(mi.astype(int), RINGS - 1), mj.astype(int)
        di, dj = (mi - i0)[:, None], (mj - j0)[None, :]
        j1 = (j0 + 1) % ROUND
        r = ((radius[i0][:, j0] * (1 - dj) + radius[i0][:, j1] * dj) * (1 - di)
             + (radius[i0 + 1][:, j0] * (1 - dj) + radius[i0 + 1][:, j1] * dj) * di)
        z = np.linspace(z_top, z_low, rows)[:, None] * np.ones((1, cols))
        a = np.array([self._round(j / cols) for j in range(cols)])[None, :] * np.ones((rows, 1))
        flat = np.stack([HEAD_X + np.cos(a) * r, np.sin(a) * r, self._jaw(z, a)], 2).reshape(-1, 3)
        pos = self.warp(flat).reshape(rows, cols, 3)
        along = np.roll(pos, -1, 1) - np.roll(pos, 1, 1)
        down = np.gradient(pos, axis=0)
        nrm = np.cross(down, along)
        nrm /= np.maximum(np.linalg.norm(nrm, axis=2), 1e-12)[..., None]
        outward = pos - np.array([HEAD_X, 0.0, 0.70])
        nrm *= np.sign((nrm * outward).sum(2) + 1e-12)[..., None]

        def load(path):
            im = bpy.data.images.load(os.path.abspath(path))
            w, h = im.size
            px = np.empty(w * h * 4, np.float32)
            im.pixels.foreach_get(px)
            bpy.data.images.remove(im)
            return px.reshape(h, w, 4)[::-1, :, :3].astype(float)

        pictures = project.Pictures(os.environ["VF_FACE_PHOTOS"], load)
        grid = pos[::8, ::8]
        gh, gw = grid.shape[:2]
        quads = [(i * gw + j, (i + 1) * gw + j, (i + 1) * gw + (j + 1) % gw, i * gw + (j + 1) % gw)
                 for i in range(gh - 1) for j in range(gw)]
        tree = project.tree_of(grid.reshape(-1, 3), quads)
        rgb, weight, gains = pictures.colour(pos.reshape(-1, 3), nrm.reshape(-1, 3), tree)
        rgb, weight = rgb.reshape(rows, cols, 3), weight.reshape(rows, cols)
        if pictures.studio:  # the studio pictures' light differs: blended in two bands
            rgb = np.where(weight[..., None] > 1e-6, pictures.blend((rows, cols), radius=30), rgb)
        have = weight > 0.004
        have &= np.abs(a) < 1.95
        tone = np.median(rgb[weight > 0.2], 0)
        # where her hair grows (decided before the colours: the forehead's hairline
        # sits higher than the first pictures showed it, so they show hair on
        # skin there; that is not taken, the skin below grows over it)
        flat_pos = pos.reshape(-1, 3)
        scalp_b = np.array([self._scalp(Vector(q), 0.004) for q in flat_pos[:, :]]).reshape(rows, cols)
        lum_ = rgb @ np.array([0.30, 0.59, 0.11])
        hairy = (lum_ < 0.62 * float(tone @ np.array([0.30, 0.59, 0.11]))) & (pos[..., 2] > 0.750) & (pos[..., 0] > -0.02)
        have &= ~(hairy & ~scalp_b)
        head = project.fill(rgb, have, tone)
        # what no picture saw well fades to her plain skin
        sure = np.clip(weight / 0.06, 0.0, 1.0)
        for axis in (0, 1):
            for _ in range(2):
                sure = sum(np.roll(sure, k, axis) for k in range(-6, 7)) / 13
        rng = np.random.default_rng(5)
        grain = rng.uniform(0.97, 1.03, (rows // 2, cols // 2, 1)).repeat(2, 0).repeat(2, 1)
        head = head * sure[..., None] + (0.5 * head + 0.5 * tone * grain) * (1 - sure[..., None])
        # where her hair grows the scalp is dark between the strands
        scalp = scalp_b
        for axis in (0, 1):  # a soft edge
            scalp = sum(np.roll(scalp.astype(float), k, axis) for k in range(-3, 4)) / 7
        dark = HAIR_BROWN / 255.0 * 0.55 * grain
        head = head * (1 - scalp[..., None]) + dark * scalp[..., None]

        ears = []
        for tag in ("l", "r"):
            c = (np.arange(EAR) + 0.5) / EAR - 0.5
            gx, gy = np.meshgrid(c, c)  # rows run upwards, as in the atlas
            rho = np.minimum(np.hypot(gx, gy) / 0.47, 1.0)
            ang = np.arctan2(gy, gx)
            pts = np.array([self._ear(tag, rh, an, False) for rh, an in zip(rho.ravel(), ang.ravel())])
            sheet = pts.reshape(EAR, EAR, 3)
            en = np.cross(np.gradient(sheet, axis=0), np.gradient(sheet, axis=1))
            en /= np.maximum(np.linalg.norm(en, axis=2), 1e-12)[..., None]
            en *= np.sign(en[..., 1] * (1.0 if tag == "l" else -1.0) + 1e-12)[..., None]
            c2, w2, _ = pictures.colour(pts, en.reshape(-1, 3), tree, gains)
            c2, w2 = c2.reshape(EAR, EAR, 3), w2.reshape(EAR, EAR)
            ears.append(project.fill(c2, w2 > 0.06, tone))

        P = self._torso_grid()
        tr, tc = len(P), COLS
        fr = np.linspace(0, tr - 1, TORSO[0])
        fc = np.linspace(0, tc - 1, TORSO[1])
        r0 = np.minimum(fr.astype(int), tr - 2)
        c0 = np.minimum(fc.astype(int), tc - 2)
        dr, dc = (fr - r0)[:, None, None], (fc - c0)[None, :, None]
        sheet = ((P[r0][:, c0] * (1 - dc) + P[r0][:, c0 + 1] * dc) * (1 - dr)
                 + (P[r0 + 1][:, c0] * (1 - dc) + P[r0 + 1][:, c0 + 1] * dc) * dr)
        pts = sheet.reshape(-1, 3)
        tn = np.cross(np.gradient(sheet, axis=0), np.gradient(sheet, axis=1))
        tn /= np.maximum(np.linalg.norm(tn, axis=2), 1e-12)[..., None]
        if tn[TORSO[0] * 3 // 4, TORSO[1] // 2, 0] < 0:  # outwards: ahead, at her throat
            tn = -tn
        c3, w3, _ = pictures.colour(pts, tn.reshape(-1, 3), tree, gains)
        c3, w3 = c3.reshape(TORSO[0], TORSO[1], 3), w3.reshape(TORSO[0], TORSO[1])
        torso = project.fill(c3, w3 > 0.004, tone)
        sure = np.clip(w3 / 0.12, 0.0, 1.0)
        for axis in (0, 1):
            for _ in range(2):
                sure = sum(np.roll(sure, k, axis) for k in range(-8, 9)) / 17
        # where no picture saw her: skin tone down to the neckline, the cloth's colour below
        cloth_row = (fr > SKINNED + 2.5)[:, None, None]
        flat = np.where(cloth_row, np.asarray(self.cloth, float), tone)
        torso = torso * sure[..., None] + flat * (1 - sure[..., None])

        Y = self.yoke
        yr, yc = Y.shape[:2]
        fr, fc = np.linspace(0, yr - 1, YMAP[0]), np.linspace(0, yc - 1, YMAP[1])
        r0, c0 = np.minimum(fr.astype(int), yr - 2), np.minimum(fc.astype(int), yc - 2)
        dr, dc = (fr - r0)[:, None, None], (fc - c0)[None, :, None]
        sheet = ((Y[r0][:, c0] * (1 - dc) + Y[r0][:, c0 + 1] * dc) * (1 - dr)
                 + (Y[r0 + 1][:, c0] * (1 - dc) + Y[r0 + 1][:, c0 + 1] * dc) * dr)
        yn = np.cross(np.gradient(sheet, axis=0), np.gradient(sheet, axis=1))
        yn /= np.maximum(np.linalg.norm(yn, axis=2), 1e-12)[..., None]
        away = sheet - np.array([AXIS_X, 0.0, 0.0])
        away[..., 2] = 0.06
        yn *= np.sign((yn * away).sum(2) + 1e-12)[..., None]
        c4, w4, _ = pictures.colour(sheet.reshape(-1, 3), yn.reshape(-1, 3), tree, gains)
        c4, w4 = c4.reshape(YMAP[0], YMAP[1], 3), w4.reshape(YMAP[0], YMAP[1])
        # the strap is where the yoke is her top: a picture that shows the other
        # kind of cloth there (the profile cameras meet the strap a few pixels
        # off) is not believed; skin keeps skin and the strap keeps its cloth
        under_ = self._yoke_cloth(sheet).reshape(YMAP[0], YMAP[1])
        skinlike = (c4[..., 0] - c4[..., 2] > 0.10) & (c4[..., 0] > 0.30)
        seen = w4 > 0.004
        take = seen & np.where(under_, ~skinlike, skinlike)
        yoke = project.fill(c4, take, tone)
        yoke = np.where(under_[..., None] & ~take[..., None], np.asarray(self.cloth, float), yoke)
        sure = np.clip(np.where(take, w4 / 0.12, np.where(seen, 1.0, 0.0)), 0.0, 1.0)
        for axis in (0, 1):
            for _ in range(2):
                sure = sum(np.roll(sure, k, axis) for k in range(-8, 9)) / 17
        under = self._yoke_cloth(sheet).reshape(YMAP[0], YMAP[1], 1)  # where no picture saw her: her shirt or her skin
        flat = np.where(under, np.asarray(self.cloth, float), tone)
        yoke = yoke * sure[..., None] + flat * (1 - sure[..., None])

        out = np.zeros((rows + EAR + TORSO[0] + YMAP[0], cols, 3))
        out[rows + EAR: rows + EAR + TORSO[0]] = torso
        out[rows + EAR + TORSO[0]:] = yoke
        out[:rows] = head
        out[rows: rows + EAR, :EAR], out[rows: rows + EAR, EAR: 2 * EAR] = ears
        out[rows: rows + EAR, 2 * EAR:] = tone
        out = np.clip(out, 0, 1)
        keep = os.environ.get("VF_KEEP_HEAD")  # a face png whose head and ears stay as they are
        if keep:
            old = bpy.data.images.load(keep)
            buf = np.empty(old.size[0] * old.size[1] * 4, np.float32)
            old.pixels.foreach_get(buf)
            buf = buf.reshape(old.size[1], old.size[0], 4)[::-1, :, :3]
            bpy.data.images.remove(old)
            assert buf.shape[1] == cols
            out[: rows + EAR] = buf[: rows + EAR]
            print("dry: head and ears kept from", keep)
        img = bpy.data.images.new("face", cols, len(out), alpha=True)
        img.pixels.foreach_set(np.dstack([out[::-1], np.ones(out.shape[:2])]).astype(np.float32).ravel())
        img.filepath_raw, img.file_format = self._face_path(), "PNG"
        img.save()
        bpy.data.images.remove(img)
        print("dry: face taken from the pictures, gains", {k: [round(float(v), 2) for v in g] for k, g in gains.items()})

    def _paint_head(self, pix, normal_pix, cell):
        H, W = pix.shape[:2]
        rows, cols = MAP
        path = self._face_path()
        if os.environ.get("VF_FACE_PHOTOS"):
            self._face_map()
        img = bpy.data.images.load(path)
        tall = img.size[1]
        tor = tall - rows - EAR - YMAP[0]  # rows of its torso map (see TORSO_SKIN_ONLY)
        assert img.size[0] == cols and tor in (TORSO[0], TORSO_SKIN_ONLY), FACE + " has another size"
        px = np.empty(cols * tall * 4, np.float32)
        img.pixels.foreach_get(px)
        bpy.data.images.remove(img)
        px = px.reshape(tall, cols, 4)[::-1, :, :3]
        self.torso_skin = px[rows + EAR: rows + EAR + tor]
        self.yoke_skin = px[rows + EAR + tor:]
        full = px[:rows]
        self.tone = np.median(px[rows: rows + EAR, 2 * EAR:].reshape(-1, 3), 0)

        def flat(x0, y0, n):
            if normal_pix is not None:
                k = normal_pix.shape[0] / H
                normal_pix[int(y0 * k): int((y0 + n) * k), int(x0 * k): int((x0 + n) * k), :3] = (0.5, 0.5, 1.0)

        for i, j, (gx, gy, size) in self.head_tiles:
            n = size * 64
            span = n - 8.0
            t = (np.arange(n) + 0.5 - 4.0) / span * TILE
            mi = np.clip((i * TILE + t) / RINGS * (rows - 1), 0, rows - 1)
            mj = ((j * TILE + t) / ROUND * cols) % cols
            i0, j0 = np.floor(mi).astype(int), np.floor(mj).astype(int)
            i1, j1 = np.minimum(i0 + 1, rows - 1), (j0 + 1) % cols
            di, dj = (mi - i0)[:, None, None], (mj - j0)[None, :, None]
            x0, y0 = gx * 64, gy * 64
            pix[y0: y0 + n, x0: x0 + n, :3] = ((full[i0][:, j0] * (1 - dj) + full[i0][:, j1] * dj) * (1 - di)
                                               + (full[i1][:, j0] * (1 - dj) + full[i1][:, j1] * dj) * di)
            flat(x0, y0, n)

        for k, (gx, gy) in enumerate(self.ear_cells):
            x0, y0 = gx * 64, gy * 64
            ear = px[rows: rows + EAR, k * EAR: (k + 1) * EAR]
            small = 0.25 * (ear[0::2, 0::2] + ear[1::2, 0::2] + ear[0::2, 1::2] + ear[1::2, 1::2])
            pix[y0: y0 + 128, x0: x0 + 128, :3] = small
            pix[y0: y0 + 14, x0: x0 + 14, :3] = self.tone  # for its back
            flat(x0, y0, 128)

    def torso(self, body):
        """The new torso front, with how much of every vertex is skin."""
        out = []
        P = self._torso_grid()
        rows = len(P)
        verts, uvs, skin = [], [], []
        for i in range(rows):
            for j in range(COLS):
                verts.append(Vector(P[i, j]))
                uvs.append(self._block(0.01 + 0.98 * j / (COLS - 1), 0.01 + 0.98 * i / (rows - 1)))
                skin.append(1.0 if i <= SKINNED else 0.0)
        faces = [(i * COLS + j, (i + 1) * COLS + j, (i + 1) * COLS + j + 1, i * COLS + j + 1)
                 for i in range(rows - 1) for j in range(COLS - 1)]
        out.append((self._object(body, "dry_torso", verts, faces, uvs), skin))
        out.append(self._yoke_object(body))

        return out

    def radius(self, d):
        th = math.degrees(math.acos(max(-1.0, min(1.0, d.z)))) / 150.0 * (self.TH - 1)
        ph = (math.atan2(d.y, d.x) / (2 * math.pi)) % 1.0 * self.PH
        th = min(th, self.TH - 1.001)
        i, j = int(th), int(ph)
        a, b = th - i, ph - j
        t = self.table
        return float((t[i, j % self.PH] * (1 - b) + t[i, (j + 1) % self.PH] * b) * (1 - a)
                     + (t[i + 1, j % self.PH] * (1 - b) + t[i + 1, (j + 1) % self.PH] * b) * a)

    # --- colours -----------------------------------------------------------------
    def paint(self, pix, normal_pix, used, cell):
        """Strand colours into a free block of the atlas, and her neck clean."""
        H, W = pix.shape[:2]
        def free(sizes):  # the largest block no triangle of the atlas touches
            for pw, ph in sizes:
                for gy in range(1, used.shape[0] - ph - 1):
                    for gx in range(1, used.shape[1] - pw - 1):
                        if not used[gy: gy + ph, gx: gx + pw].any():
                            used[gy: gy + ph, gx: gx + pw] = True
                            return gx, gy, pw, ph
            raise SystemExit("dry: no free room in the atlas")

        def flat(x, y, w, h):
            if normal_pix is not None:
                k = normal_pix.shape[0] / H
                normal_pix[int(y * k): int((y + h) * k), int(x * k): int((x + w) * k), :3] = (0.5, 0.5, 1.0)

        if self.keep_hair:
            self._paint_head(pix, normal_pix, cell)
            return
        self._paint_unstrapped(pix)
        self._paint_head(pix, normal_pix, cell)  # first: the torso takes its tone
        self._paint_cloth(pix)

        # her torso front: rows of skin, the hem and cloth, webbing beside them
        gx, gy, pw, ph = free(((8, 8), (6, 6), (4, 4), (3, 3), (2, 2)))
        x0, y0, w, h = gx * cell, gy * cell, pw * cell, ph * cell
        rng = np.random.default_rng(3)
        rows = SKINNED + 1 + 2 + CLOTH_ROWS - 1
        row = np.clip((np.arange(h) / h - 0.01) / 0.98, 0.0, 1.0) * (rows - 1)
        col = np.clip((np.arange(w) / w - 0.01) / 0.98, 0.0, 1.0) * (COLS - 1)
        tor = len(self.torso_skin)
        if tor == TORSO_SKIN_ONLY:
            sr = np.clip(row / SKINNED, 0.0, 1.0) * (tor - 1)
        else:  # the map runs on through the hem and the cloth
            sr = row / (rows - 1) * (tor - 1)
        sc = col / (COLS - 1) * (TORSO[1] - 1)
        block = np.array(self.torso_skin[np.rint(sr).astype(int)][:, np.rint(sc).astype(int)], float)
        for n, r in enumerate(row):
            if r <= SKINNED:
                continue
            if r < SKINNED + 3 and tor == TORSO_SKIN_ONLY:  # the hem: a darker, stitched binding
                stitch = 1.0 + 0.35 * ((np.arange(w) // 3) % 2) * (abs(r - SKINNED - 1.5) < 0.25)
                block[n] = self.cloth * 0.72 * stitch[:, None]
            elif tor == TORSO_SKIN_ONLY:
                block[n] = self.cloth
        skinned = row <= SKINNED
        mottle = rng.uniform(0.955, 1.045, (h // 4 + 1, w // 4 + 1, 1)).repeat(4, 0).repeat(4, 1)[:h, :w]
        knit = rng.uniform(0.80, 1.18, (h // 2 + 1, w // 2 + 1, 1)).repeat(2, 0).repeat(2, 1)[:h, :w]
        if tor != TORSO_SKIN_ONLY:  # the cloth comes from the pictures: only a faint weave on it
            knit = rng.uniform(0.96, 1.04, (h // 2 + 1, w // 2 + 1, 1)).repeat(2, 0).repeat(2, 1)[:h, :w]
        block *= np.where(skinned[:, None, None], mottle * rng.uniform(0.975, 1.025, (h, w, 1)), knit)
        pix[y0: y0 + h, x0: x0 + w, :3] = np.clip(block, 0, 1)
        flat(x0, y0, w, h)
        self.skin_uv = (x0 / W, y0 / H, w / W, h / H)
        print("dry: torso colours at cell", (gx, gy), "cells", (pw, ph))

        self._paint_yoke(pix, normal_pix, used, cell)
        if os.environ.get("VF_DIAG_PIECES"):  # DIAG: torso magenta, yoke cyan
            pix[y0: y0 + h, x0: x0 + w, :3] = (1.0, 0.0, 1.0)
            yx, yy, yw, yh = self.yoke_uv
            pix[int(yy * H): int((yy + yh) * H), int(yx * W): int((yx + yw) * W), :3] = (0.0, 1.0, 1.0)

        gx, gy, pw, ph = free(PATCHES)
        x0, y0, w, h = gx * cell, gy * cell, pw * cell, ph * cell
        rng = np.random.default_rng(7)
        along = np.linspace(0.0, 1.0, h)[:, None, None]
        plain = int(w * PLAIN)
        ramp = np.concatenate([np.linspace(0.70, 1.40, plain), np.linspace(0.90, 1.25, w - plain)])
        tone = HAIR_BROWN / 255.0 * (0.80 + 0.40 * along) * np.ones((h, w, 3))
        caramel = np.array([122.0, 82.0, 46.0]) / 255.0
        mix = np.clip((along - 0.30) / 0.55, 0.0, 1.0)
        tone[:, plain:] = tone[:, plain:] * (1 - mix) + caramel * mix
        # each column (a strand) a little lighter or darker, changing slowly along
        # it: steps every 8 texels showed as rungs across the strands
        knots = rng.uniform(0.93, 1.07, (h // 64 + 2, w))
        rows = np.arange(h) / 64.0
        grain = np.stack([np.interp(rows, np.arange(knots.shape[0]), knots[:, k]) for k in range(w)], 1)[..., None]
        block = np.clip(tone * ramp[None, :, None] * grain, 0, 1)
        # (as the cards read it: voxel/fur_cards.cpp decodes with a power of 2.2)
        block = (block ** 2.2 * HAIR_GAIN) ** (1 / 2.2)
        pix[y0: y0 + h, x0: x0 + w, :3] = np.clip(block, 0, 1)
        flat(x0, y0, w, h)
        self.uv = (x0 / W, y0 / H, w / W, h / H)
        print("dry: hair colours at cell", (gx, gy), "cells", (pw, ph))

    # --- the strands ---------------------------------------------------------------
    def _scalp(self, p, down=0.0):
        """Is this spot on her head one where hair grows?"""
        p = p + Vector((0.0, 0.0, down))
        if p.x < -0.050:
            return p.z > 0.645
        if p.z < 0.690:
            return False
        if p.z > 0.815:
            return True
        # the studio pictures show the forehead's hairline a centimetre higher
        # than the first front picture did: ask the picture about a lower spot
        return not project.shows_skin((p.x, p.y, p.z - 0.011 * smooth(0.04, 0.07, p.x)))

    def _on_head(self, p, lift):
        d = (p - CENTRE).normalized()
        return CENTRE + d * (self.radius(d) + lift)

    def _path(self, root, lift, front, rng):
        parted = smooth(0.050, 0.014, abs(root.y)) * smooth(0.74, 0.79, root.z) * smooth(-0.06, 0.0, root.x)
        side = 1.0 if root.y >= 0 else -1.0
        step = 0.016
        beside_at = rng.uniform(-0.050, -0.012) if root.x > -0.035 and not front else None
        over = root.x > -0.045 and abs(root.y) > 0.030 and rng.random() < SHOULDER_LOCK_P  # over her shoulder onto the chest
        end = rng.uniform(-0.045, 0.035)  # how much short of, or past, the V
        p = self._on_head(root, lift * 0.3)
        d = Vector((-0.3, side * 0.6, -0.7) if front else (-0.7, side * 0.5, -0.3)).normalized()
        pts = [p.copy()]
        for n in range(1, 48):
            back_end = BACK_SHORTEN * smooth(-0.02, -0.09, p.x)
            if p.z < 0.330 + back_end + 0.085 * min(abs(p.y) / 0.11, 1.0) ** 2 + end:
                break
            if over and p.z < SHOULDER_LOCK_Z + end * 0.4:  # down onto the front of her shoulder
                break
            if p.z > 0.755:
                if front:
                    want = Vector((-0.20, side * 0.65, -0.80))
                elif p.x > 0.035:
                    want = Vector((-1.0, side * 0.45, -0.05))
                else:
                    want = Vector((-0.45, side * 0.55, -0.80))
            elif p.z > 0.66:
                back = -0.55 if abs(p.y) < 0.065 else -0.16
                want = Vector((-0.16, side * 0.15, -1.0)) if front else Vector((back, side * 0.06, -1.0))
            else:
                want = Vector((-0.20 if abs(p.y) < 0.065 else -0.03, -side * 0.10, -1.0))
            d = (d * 0.45 + want.normalized() * 0.55).normalized()
            d += Vector((rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1))) * 0.020
            p = p + d.normalized() * step
            here = lift * smooth(0.0, 0.10, n * step)
            # the back of her crown stands fuller from the root on
            here += 0.012 * smooth(-0.02, -0.09, p.x) * smooth(0.70, 0.80, p.z) * smooth(0.0, 0.03, n * step)
            here += 0.008 * smooth(0.74, 0.82, p.z)  # the pictures: a rounder crown than a flat cap
            # by the parting the strands rise off the scalp and fall away to the side
            # in a round arc (not flat in a V): a softer, broader lift than before
            here += 0.004 * parted * math.sin(math.pi * min(n * step / 0.10, 1.0))
            if p.z > 0.668:  # hug the skull, never sink into it
                q = self._on_head(p, here)
                if p.z > 0.745 or (p - CENTRE).length < (q - CENTRE).length:
                    p = q
            # not across her face, seen from before or from the side
            if p.z < 0.778:
                limit = float(np.interp(p.z, (0.62, 0.70, 0.745, 0.778), (-0.012, 0.018, 0.055, 0.092)))
                if front:
                    limit += 0.030
                if p.x > limit:
                    p.x = limit + (p.x - limit) * 0.12
                if front and abs(p.y) < 0.080:
                    p.y = side * (0.080 - (0.080 - abs(p.y)) * 0.4)
            if p.z < 0.775 and abs(p.y) > 0.060:  # behind the scan ear (the framing strands too)
                behind_ear = float(np.interp(p.z, (0.58, 0.66, 0.70, 0.745, 0.775, 0.800),
                                             (-0.030, -0.040, -0.045, -0.049, -0.030, 0.070)))
                if p.x > behind_ear:
                    p.x = behind_ear + (p.x - behind_ear) * 0.03
            if over and p.z < 0.600:  # forward and down, lying on collarbone and strap
                reach = smooth(0.600, 0.520, p.z)
                p.x += (float(np.interp(p.z, (0.40, 0.47, 0.54, 0.60), (0.040, 0.032, -0.010, -0.050))) - p.x) * 0.55 * reach
                p.y = side * min(max(abs(p.y), 0.076), 0.118)
                if p.z < 0.540:  # lying on her chest, never in it
                    a_ = math.atan2(p.y, p.x - AXIS_X)
                    out = self._torso_radius(a_, p.z) + 0.007
                    r_ = math.hypot(p.x - AXIS_X, p.y)
                    if r_ < out:
                        p.x = AXIS_X + (p.x - AXIS_X) * out / max(r_, 1e-6)
                        p.y = p.y * out / max(r_, 1e-6)
            if beside_at is not None and 0.560 < p.z < 0.700 and abs(p.y) > 0.050:
                p.x += (beside_at - p.x) * 0.45
                p.y = side * max(abs(p.y), 0.070)
            if p.z < 0.668 and not (over and p.z < 0.600):  # behind her neck and shoulders
                behind = float(np.interp(p.z, self.zs, self.back)) - 0.006 - lift
                beside = smooth(0.045, 0.065, abs(p.y)) * smooth(0.545, 0.600, p.z)
                limit = behind + (0.055 if front else 0.035) * (abs(p.y) / 0.10) ** 2
                limit = limit * (1.0 - beside) + (-0.028) * beside  # right behind the ear
                w = smooth(0.668, 0.585, p.z)
                if p.x > limit:
                    p.x -= (p.x - limit) * w
                if abs(p.y) > SIDE_LIMIT:
                    p.y = side * (SIDE_LIMIT + (abs(p.y) - SIDE_LIMIT) * 0.38)
                if abs(p.y) < 0.060 and p.x > behind:
                    p.y = side * 0.060
            pts.append(p.copy())
        # the same number of points on every strand, evenly along it
        run = np.concatenate([[0.0], np.cumsum([(b - a).length for a, b in zip(pts, pts[1:])])])
        at = np.linspace(0.0, run[-1], POINTS)
        xyz = [np.interp(at, run, [q[k] for q in pts]) for k in range(3)]
        return [Vector((xyz[0][i], xyz[1][i], xyz[2][i])) for i in range(POINTS)]

    def build(self, body):
        # the strands lie on her new head, not on the scan's wet cap the
        # envelope was first measured round (that stood 6 mm proud on top)
        self._envelope(body, 0.70)
        rng = random.Random(11)
        u0, v0, du, dv = self.uv
        verts, faces, uvs, normals, opened = [], [], [], [], []

        def normal_at(p):
            axis = Vector((CENTRE.x, 0.0, min(max(p.z, 0.45), CENTRE.z)))
            return (p - axis).normalized()

        def quad(a, b, c, d, uv):
            faces.append((a, b, c, d))
            uvs.append(uv)

        ends = {}

        def hairline(ph, margin):
            """How far down from the crown her hair grows, in this direction."""
            key = (round(ph, 3), margin)
            if key not in ends:
                th = 0.3
                while th < 2.4:
                    d = Vector((math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph), math.cos(th)))
                    p = CENTRE + d * self.radius(d)
                    if not self._scalp(p, margin if abs(p.y) > 0.018 else 0.0):
                        break
                    th += 0.01
                ends[key] = th
            return ends[key]

        # roots: all over the scalp, more along the parting and the hairline
        roots = []
        while len(roots) < STRANDS:
            kind = rng.random()
            if kind < 0.13:    # the parting: broader and softer, not a dark centre crease
                th, ph = rng.uniform(0, 1.15), 0.0 if rng.random() < 0.55 else math.pi
                d = Vector((math.sin(th) * math.cos(ph), rng.uniform(-0.075, 0.075), math.cos(th))).normalized()
            elif kind < 0.42:  # the hairline, brow and temples
                ph = rng.uniform(-2.0, 2.0)
                th = hairline(ph, 0.0) - 0.02 - rng.random() ** 2 * 0.22
                d = Vector((math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph), math.cos(th)))
            else:
                d = Vector((rng.gauss(0, 1), rng.gauss(0, 1), rng.gauss(0, 1))).normalized()
            p = CENTRE + d * self.radius(d)
            if self._scalp(p):
                roots.append(p)
        waves, locks = {}, {}
        for root in roots:
            key = (round(root.x / 0.040), round(root.y / 0.034), round(root.z / 0.040))
            # neighbouring locks wave together (the 8779 video: broad S-waves through
            # whole sections), the phase drifting slowly round her head
            ph = waves.setdefault(key, (rng.uniform(-0.35, 0.35) + root.y * 12.0 + root.x * 9.0,
                                        rng.uniform(56, 62), rng.uniform(0.85, 1.15)))
            # A few flyaways at the crown only: stray lengths at the nape and
            # shoulder made a wiry, scraggly back silhouette in the profiles.
            stray = root.z > 0.76 and rng.random() < 0.012
            front = root.x > 0.025 and abs(root.y) < 0.05 and rng.random() < 0.35  # framing her face, over the temples
            depth = rng.random()
            # flat on top, fuller behind and at the sides (the pictures: 1 cm
            # more volume behind, the hair widening toward her shoulders)
            reach = 0.0085 + 0.016 * smooth(-0.01, -0.08, root.x) + 0.010 * smooth(0.035, 0.075, abs(root.y))
            lift = (depth ** 1.2 * reach + 0.0015) * (1.0 - 0.6 * smooth(0.02, 0.09, root.x))
            pts = self._path(root, lift, front, rng)
            # strands growing together run together: each lock has a leader.
            # Smaller groups + looser draw keep the locks separate instead of
            # collapsing the lengths into one sheet.
            small = (round(root.x / 0.017), round(root.y / 0.015), round(root.z / 0.018), front)
            if small not in locks:
                locks[small] = (pts, rng.gauss(0.0, 0.40), rng.random() < 0.22)
            leader, tone, caramel = locks[small]
            if not stray:
                for n in range(1, len(pts)):
                    draw = 0.70 * smooth(0.10, 0.85, n / (POINTS - 1))
                    pts[n] = pts[n].lerp(leader[n] + (pts[n] - leader[n]) * 0.24, draw)
            # Each small lock gets its own phase offset: neighbours still flow
            # together, but adjacent locks no longer merge into one rigid sheet.
            lock_phase = (ph[0] + 0.35 * math.sin(small[0] * 12.9898 + small[1] * 7.233
                                                   + small[2] * 5.117), ph[1], ph[2])
            frizz = Vector((rng.gauss(0, 1), rng.gauss(0, 1), rng.gauss(0, 0.5))) * (0.010 if stray else 0.0007)
            for n, p in enumerate(pts):  # a loose wave below the ears, lock by lock
                # falling, it spreads toward her shoulders (seen from before)
                # (only what lies behind: what falls by her ear stays close to her neck)
                p.y += (math.copysign(0.016, p.y) * smooth(0.70, 0.58, p.z) * smooth(0.03, 0.07, abs(p.y))
                        * smooth(-0.025, -0.055, p.x))
                # the pictures: on her left it lies flatter, a centimetre closer
                if p.y > 0.04:
                    p.y -= 0.010 * smooth(0.74, 0.64, p.z) * smooth(0.04, 0.07, p.y)
                # measured against the three studio pictures (u4): on her left the
                # lower hair reaches 3-4 cm too far back, on her right it is 2-3 cm
                # too narrow seen from before
                if p.x < -0.060:
                    p.x += (-0.060 - p.x) * (0.49 if p.y > 0.0 else 0.13) * smooth(0.700, 0.620, p.z)
                if p.y < -0.040:
                    p.y -= 0.016 * smooth(0.700, 0.620, p.z) * smooth(0.040, 0.075, -p.y)
                # Waves start at ear height (not only below the shoulder): the
                # old 0.66..0.52 gate straightened everything visible beside
                # the head and on the upper lengths.
                w = smooth(0.720, 0.610, p.z)
                p.y += 0.0240 * lock_phase[2] * math.sin(p.z * lock_phase[1] + lock_phase[0]) * w
                behind_ = smooth(-0.03, -0.07, p.x)  # behind her the waves show in depth (profile)
                p.x += (0.0085 + 0.0070 * behind_) * lock_phase[2] * math.sin(
                    p.z * lock_phase[1] * 0.8 + 2 * lock_phase[0]) * w
                p += frizz * (n / (POINTS - 1)) ** 2
                # Keep the new scan ear visible: in its height band and y range
                # every strand sits behind its relief, not over the helix.
                ay = abs(p.y)
                ear_zone = (smooth(0.052, 0.064, ay) * (1.0 - smooth(0.084, 0.098, ay))
                            * smooth(0.655, 0.672, p.z) * (1.0 - smooth(0.738, 0.760, p.z)))
                if ear_zone > 0.0:
                    target = min(p.x, EAR_BEHIND_X)
                    p.x = p.x + (target - p.x) * (EAR_TUCK * ear_zone)
            wide = rng.uniform(0.0007, 0.0009) if stray else rng.uniform(0.0015, 0.0025)  # (wider: drawn solid, they must close up)
            if not stray and root.z > 0.76:  # on top of her head finer, as the pictures' parting shows
                wide *= 0.65
            # how light: the lock's own tone, darker the deeper it lies
            level = min(max(0.52 + tone + 0.70 * (depth - 0.5) + rng.gauss(0, 0.15), 0.02), 0.97)
            col = u0 + du * (PLAIN + (1 - PLAIN) * level * 0.96 if caramel else PLAIN * level * 0.97)
            open_ = 0.45 + 0.55 * depth
            base = len(verts)
            for n, p in enumerate(pts):
                t = n / (POINTS - 1)
                tangent = (pts[min(n + 1, POINTS - 1)] - pts[max(n - 1, 0)]).normalized()
                out = normal_at(p)
                across = tangent.cross(out)
                across = across.normalized() if across.length > 1e-6 else Vector((0, 1, 0))
                half = across * 0.5 * wide * (1.0 - 0.80 * smooth(0.60, 1.0, t))
                verts.extend((p - half, p + half))
                soft = (out * 0.8 + across * 0.25).normalized()
                normals.extend((soft, (out * 0.8 - across * 0.25).normalized()))
                opened.extend([open_ * (0.65 + 0.35 * smooth(0.0, 0.18, t))] * 2)
            for n in range(POINTS - 1):
                a = base + 2 * n
                va, vb = v0 + dv * (0.02 + 0.95 * n / (POINTS - 1)), v0 + dv * (0.02 + 0.95 * (n + 1) / (POINTS - 1))
                quad(a, a + 1, a + 3, a + 2,
                     ((col, va), (col + du * 0.008, va), (col + du * 0.008, vb), (col, vb)))

        # fine short hairs along the edge, so it does not end like a cap
        for _ in range(2400):
            ph = rng.uniform(-2.3, 2.3)
            th = hairline(ph, 0.0) - rng.uniform(-0.015, 0.05)
            d = Vector((math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph), math.cos(th)))
            root = CENTRE + d * (self.radius(d) - 0.004)
            side = 1.0 if root.y >= 0 else -1.0
            way = Vector((-0.75, side * 0.45, -0.25 + 0.6 * smooth(0.04, 0.09, root.x))).normalized()
            way += Vector((rng.gauss(0, 0.25), rng.gauss(0, 0.25), rng.gauss(0, 0.25)))
            step = rng.uniform(0.005, 0.011)
            col = u0 + du * PLAIN * rng.uniform(0.25, 0.60)
            pts, p = [root.copy()], root.copy()
            for n in range(1, 5):
                # (on the skin, not under it: below it they never showed)
                p = self._on_head(p + way.normalized() * step, 0.0004 + 0.0016 * n / 4)
                pts.append(p)
            base = len(verts)
            for n, p in enumerate(pts):
                out_ = normal_at(p)
                tangent = (pts[min(n + 1, 4)] - pts[max(n - 1, 0)]).normalized()
                across = tangent.cross(out_)
                across = across.normalized() if across.length > 1e-6 else Vector((0, 1, 0))
                half = across * 0.00045 * (1.0 - 0.8 * n / 4)
                verts.extend((p - half, p + half))
                normals.extend((out_, out_))
                opened.extend((0.6, 0.6))
            for n in range(4):
                a_ = base + 2 * n
                va, vb = v0 + dv * (0.02 + 0.3 * n / 4), v0 + dv * (0.02 + 0.3 * (n + 1) / 4)
                quad(a_, a_ + 1, a_ + 3, a_ + 2, ((col, va), (col + du * 0.008, va), (col + du * 0.008, vb), (col, vb)))

        # the dark under them: over the skull, and behind her neck
        def sheet(rows, cols, point, keep):
            base = len(verts)
            pts = [[point(r / (rows - 1), c / (cols - 1)) for c in range(cols)] for r in range(rows)]
            for row in pts:
                for p in row:
                    verts.append(p)
                    normals.append(normal_at(p))
                    opened.append(0.04)
            for r in range(rows - 1):
                for c in range(cols - 1):
                    if not all(keep(pts[i][j]) for i in (r, r + 1) for j in (c, c + 1)):
                        continue
                    a = base + r * cols + c
                    uv = tuple((u0 + du * PLAIN * (0.04 + 0.30 * (j / (cols - 1) * 6 % 1.0)),
                                v0 + dv * (0.02 + 0.30 * i / (rows - 1)))
                               for i, j in ((r, c), (r, c + 1), (r + 1, c + 1), (r + 1, c)))
                    quad(a, a + 1, a + cols + 1, a + cols, uv)

        around = np.array([hairline(2 * math.pi * k / 143, 0.005 if math.cos(2 * math.pi * k / 143) < 0.3 else -0.002)
                           for k in range(143)])
        for _ in range(3):
            around = (around * 2 + np.roll(around, 1) + np.roll(around, -1)) / 4

        def skull(r, c):
            ph = c * 2 * math.pi
            th = 0.001 + r * float(np.interp(c * 143, np.arange(144), np.append(around, around[0])))
            return self._on_head(CENTRE + Vector((math.sin(th) * math.cos(ph), math.sin(th) * math.sin(ph),
                                                  math.cos(th))), -0.0055)

        # (no dark shell over the skull: the scalp itself is painted dark)

        def curtain(r, c):
            z = 0.690 - r * 0.170
            y = (c - 0.5) * 2 * (0.052 + 0.035 * r)
            behind = float(np.interp(z, self.zs, self.back))
            x = min(behind, -0.085) - 0.002 + 0.035 * (abs(y) / 0.10) ** 2
            return Vector((x, y, z))

        # (no backing sheet behind her neck: seen through the strands its edge showed)

        me = bpy.data.meshes.new("dry_hair")
        me.from_pydata(verts, [], faces)
        me.update()
        layer = me.uv_layers.new(name=body.data.uv_layers.active.name)
        for poly in me.polygons:
            for k, li in enumerate(poly.loop_indices):
                layer.data[li].uv = uvs[poly.index][k]
            poly.use_smooth = True
        me.normals_split_custom_set_from_vertices(normals)
        if body.data.materials:
            me.materials.append(body.data.materials[0])
        # _HAIR: marks a strand for the engine and says how open it lies
        me.attributes.new("_HAIR", "FLOAT", "POINT").data.foreach_set("value", opened)
        obj = bpy.data.objects.new("dry_hair", me)
        bpy.context.scene.collection.objects.link(obj)

        # moved as what it lies on: the head above, her back and shoulders below
        near = KDTree(len(body.data.vertices))
        for v in body.data.vertices:
            near.insert(v.co, v.index)
        near.balance()
        names = [g.name for g in body.vertex_groups]
        groups = {}

        def put(name, i, w):
            g = groups.get(name) or groups.setdefault(name, obj.vertex_groups.new(name=name))
            g.add([i], w, "ADD")

        for i, p in enumerate(verts):
            head = smooth(0.565, 0.690, p.z)
            if head > 0:
                put("head", i, head)
            if head < 1:
                v = body.data.vertices[near.find(p)[1]]
                total = sum(g.weight for g in v.groups) or 1.0
                for g in v.groups:
                    if g.weight > 0:
                        put(names[g.group], i, g.weight / total * (1 - head))
        print("dry: grew", STRANDS, "strands,", len(verts), "vertices")
        return obj
