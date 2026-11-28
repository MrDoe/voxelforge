#!/usr/bin/env python3
"""Author the LighthouseIsle scenery layers (tropical v2) via vf_mcp.

Run after tools/isle_gen.cpp has baked heightmap.png + landscape.vxw +
world.json, with VF_SCENERY=LighthouseIsle and cwd = repo root:

    VF_SCENERY=LighthouseIsle python3 tools/isle_nature.py [--only LAYER]

Layers (explicit 0.1 m lattice records):

  isle_forest    DENSE tropical jungle (~60 trees): broadleaf giants,
                 pines on the cone flanks, palms ride in their own layer.
                 Solid canopies only (surfel thin rule must never fire).
  isle_palms     ~24 coconut palms on the beach flat + cottage grove.
  (an ellipsoidal cave-mesa dome stood NE in v2.0 — the user rejected it
   2026-11-19: "what is this ugly dome? remove it". The walk-in-cave
   contract that build followed is preserved in the wiki page.)
  isle_rocks     cenote rim collar + tidal-pool rim + headland boulders +
                 offshore reef rocks + scattered beach pebbles.
  isle_lighthouse  banded tower on a ROCK PLINTH standing on the natural
                 knoll (v3: no baked pad — every object brings its own
                 footing), warm-glass lantern room; the real beacon is an
                 authored manifest light.
  isle_jetty     ramped plank deck on bark piles, shore railing, end lamp.
  isle_driftwood bleached logs on the upper beach.

NO voxel small plants (2026-11-19 user directive): ground cover is the
shading-level flora (terrain mats 0/1) and the photo-card pass in
development; trees (large) and logs (wood props) stay geometry.
"""
import argparse
import json
import math
import os
import subprocess
import sys

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENERY = os.path.join(ROOT, "scenery", "LighthouseIsle")

VOXEL = 0.1
WORLD = 102.4
HALF = 0.5 * WORLD
WATER = -0.9
SEED = 4041

# palette ids (src/voxel/common.hpp). MATS 9-15 ARE EMISSIVE — the lookup keys
# on the cell material, so a non-emissive surface must NEVER use one as its
# MATERIAL (a tex override pointing at slot 15 is fine and unbound-safe).
G_DARK, G_LIGHT, SOIL, SAND, ROCK, LROCK, WOOD, ROOF, FOLIAGE = 0, 1, 2, 3, 4, 5, 6, 7, 8
EMBER, LAMP, SNOW, BARK, MOSS, THATCH, PLASTER = 10, 10, 16, 17, 18, 19, 20
WHITEHOT = 10   # every intended emitter rides mat 10 (ember, slot unbound ->
                # the record's own warm RGB shows; mat 15 would sample the
                # gravel photo bound to slot 15 AND burn a light slot)
GRAVEL = 5      # light rock RESPONSE + T_GRAVEL override samples the photo
T_BARK, T_MOSS = 17, 18
T_GRAVEL = 15

# ---- layout constants mirroring tools/isle_gen.cpp (keep in sync) ----------
RX, RZ = 36.0, 28.0
HEADLAND = (27.0, -5.0)
LIGHTHOUSE_PAD = (HEADLAND, 3.6, 5.60)
HOUSE_PAD = ((-12.0, -6.0), 4.2, 2.20)
CENOTE = (14.0, 5.0)
TIDAL = (9.0, -17.0)
JETTY_X = -2.0
JETTY_END = (JETTY_X, -24.5)
PATH = [(-11.0, -7.5), (-2.0, -14.0), (1.0, -19.0)]


def _load_hm():
    p = os.path.join(SCENERY, "heightmap.png")
    a = np.asarray(Image.open(p), dtype=np.float64)
    return -8.0 + (a / 65535.0) * 32.0


_HM = _load_hm()


def terrain(x, z):
    u = min(max(x / WORLD + 0.5, 0.0), 1.0)
    v = min(max(z / WORLD + 0.5, 0.0), 1.0)
    H, W = _HM.shape
    fx, fz = u * (W - 1), v * (H - 1)
    x0, z0 = int(np.floor(fx)), int(np.floor(fz))
    x1, z1 = min(x0 + 1, W - 1), min(z0 + 1, H - 1)
    a, b = fx - x0, fz - z0
    return float((_HM[z0, x0] * (1 - a) + _HM[z0, x1] * a) * (1 - b)
                 + (_HM[z1, x0] * (1 - a) + _HM[z1, x1] * a) * b)


def slope(x, z, e=0.6):
    gx = (terrain(x + e, z) - terrain(x - e, z)) / (2 * e)
    gz = (terrain(x, z + e) - terrain(x, z - e)) / (2 * e)
    return math.hypot(gx, gz)


def seg_dist(p, a, b):
    ax, ay = a
    bx, by = b
    px, py = p
    dx, dy = bx - ax, by - ay
    t = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy + 1e-9)))
    return math.hypot(px - (ax + dx * t), py - (ay + dy * t))


def path_dist(x, z):
    p = (x, z)
    return min(seg_dist(p, PATH[0], PATH[1]), seg_dist(p, PATH[1], PATH[2]))


def cell(xm, ym, zm):
    return (int(round((xm + HALF) / VOXEL)),
            int(round((ym + HALF) / VOXEL)),
            int(round((zm + HALF) / VOXEL)))


def h3(x, y, z, s=0):
    def _i(v):
        return int(v * 1009) if isinstance(v, float) else int(v)
    n = (_i(x) * 73856093) ^ (_i(y) * 19349663) ^ (_i(z) * 83492791) ^ (_i(s) * 2654435761)
    n &= 0xFFFFFFFF
    n = (n ^ (n >> 13)) * 1274126177 & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFF) / 65536.0


class Layer:
    def __init__(self, name):
        self.name = name
        self.cells = {}

    def put(self, x, y, z, mat, rgb, refl=60, rough=200, tex=0, amp=10, s=0):
        if not (0 <= x < 1024 and 0 <= y < 1024 and 0 <= z < 1024):
            return
        d = int((h3(x, y, z, s) - 0.5) * 2 * amp)
        self.cells[(x, y, z)] = {
            "x": x, "y": y, "z": z, "mat": mat,
            "r": max(0, min(255, rgb[0] + d)),
            "g": max(0, min(255, rgb[1] + d)),
            "b": max(0, min(255, rgb[2] + d)),
            "refl": refl, "rough": rough,
            **({"tex": tex} if tex else {}),
        }

    def blob(self, cx, cy, cz, r, mat, rgb, tex=0, squash=1.0, amp=12, s=0):
        ri = int(r) + 1
        for dx in range(-ri, ri + 1):
            for dy in range(-ri, ri + 1):
                for dz in range(-ri, ri + 1):
                    if (dx * dx + dz * dz + (dy / max(squash, 0.05)) ** 2) <= r * r:
                        self.put(cx + dx, cy + dy, cz + dz, mat, rgb,
                                 tex=tex, amp=amp, s=s)

    def column(self, cx, cy, cz, h, mat, rgb, tex=0, amp=10, s=0):
        for i in range(h):
            self.put(cx, cy + i, cz, mat, rgb, tex=tex, amp=amp, s=s + i * 7)

    def write(self):
        out = list(self.cells.values())
        if not out:
            print(f"{self.name}: EMPTY — skipped")
            return
        xs = [r["x"] for r in out]; ys = [r["y"] for r in out]; zs = [r["z"] for r in out]
        print(f"{self.name}: {len(out)} voxels, bounds x[{min(xs)}..{max(xs)}] "
              f"y[{min(ys)}..{max(ys)}] z[{min(zs)}..{max(zs)}]")
        payload = {"name": self.name, "voxels": out}
        req = ('{"jsonrpc":"2.0","id":1,"method":"tools/call",'
               '"params":{"name":"write_object","arguments":'
               + json.dumps(payload, separators=(",", ":")) + "}}\n")
        env = dict(os.environ, VF_SCENERY="LighthouseIsle")
        p = subprocess.run([os.path.join(ROOT, "build", "vf_mcp")], input=req,
                           capture_output=True, text=True, timeout=1800, cwd=ROOT, env=env)
        for line in p.stdout.splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                d = json.loads(line)
                txt = d.get("result", {}).get("content", [{}])[0].get("text", "")
                print("mcp:", txt[:240])
            except Exception:
                print("raw:", line[:200])


# ------------------------------------------------------------------ forest --
KINDS = {
    "oak":     dict(th=30, tr=2, bark=(108, 76, 42), canopy=[(56, 118, 44), (72, 140, 52), (44, 100, 38)], blobs=9, spread=(2, 7), rad=(4.5, 2.0), by=(2, 8), squash=0.85),
    "birch":   dict(th=38, tr=1, bark=(226, 222, 210), canopy=[(96, 152, 60), (118, 168, 70), (80, 132, 52)], blobs=7, spread=(2, 6), rad=(3.5, 1.5), by=(2, 8), squash=0.80),
    "beech":   dict(th=40, tr=2, bark=(126, 118, 104), canopy=[(58, 112, 44), (76, 132, 52), (46, 96, 38)], blobs=10, spread=(2, 9), rad=(5.0, 2.5), by=(1, 9), squash=0.90),
    "poplar":  dict(th=46, tr=2, bark=(152, 150, 140), canopy=[(84, 128, 52), (100, 142, 60), (70, 112, 44)], blobs=9, spread=(0, 3), rad=(3.2, 1.2), by=(0, 14), squash=0.90),
    "alder":   dict(th=26, tr=2, bark=(100, 88, 70), canopy=[(70, 120, 48), (86, 136, 58), (56, 104, 40)], blobs=8, spread=(2, 6), rad=(4.0, 1.8), by=(1, 7), squash=0.85),
    "banyan":  dict(th=32, tr=3, bark=(88, 74, 56), canopy=[(46, 104, 40), (62, 126, 48), (38, 90, 36)], blobs=14, spread=(2, 12), rad=(6.0, 2.5), by=(0, 10), squash=0.95),
    "pine":    dict(th=52, tr=2, bark=(108, 72, 46), canopy=[(44, 92, 46), (56, 106, 54), (36, 80, 40)], blobs=0, spread=(0, 0), rad=(0, 0), by=(0, 0), squash=0.45),
    "dead":    dict(th=34, tr=2, bark=(118, 110, 98), canopy=[], blobs=0),
}


def tree_at(L, xm, zm, kind, seed):
    gy = terrain(xm, zm) - 0.02
    cx, cy0, cz = cell(xm, gy, zm)
    K = KINDS[kind]
    trunk_h, tr, bark = K["th"], K["tr"], K["bark"]
    canopy, blobs = K["canopy"], K["blobs"]
    th = int(trunk_h * (0.75 + 0.5 * h3(seed, 1, 1, SEED)))
    for dx in range(-4, 5):
        for dz in range(-4, 5):
            if dx * dx + dz * dz <= 16:
                for dy in range(-4, 1):
                    L.put(cx + dx, cy0 + dy, cz + dz, SOIL, (86, 60, 34),
                          refl=55, rough=225, amp=12, s=1)
    for i in range(th + 1):
        t = i / float(th)
        wx = cx + int(round(2.5 * t * math.sin(seed)))
        wz = cz + int(round(2.5 * t * math.cos(seed)))
        r = tr if i < th - 8 else max(1, tr - 1)
        for dx in range(-r, r + 1):
            for dz in range(-r, r + 1):
                if dx * dx + dz * dz <= r * r + 1:
                    L.put(wx + dx, cy0 + i, wz + dz, WOOD, bark, tex=T_BARK,
                          amp=14, s=2)
    top_y = cy0 + th
    for b in range(4 if kind != "dead" else 5):
        ang = seed + b * 2.4
        elev = 0.5 + 0.25 * h3(b, 0, 0, seed)
        bx, by, bz = cx, top_y - 6 + b * 2, cz
        ln = 8 + int(6 * h3(b, 1, 0, seed))
        for i in range(ln):
            bx += int(round(math.cos(ang) * 1.1))
            bz += int(round(math.sin(ang) * 1.1))
            by += int(round(elev * 1.0)) if i % 2 == 0 else 0
            r = 1 if i > ln // 2 else 2
            for dx in range(-r, r + 1):
                for dz in range(-r, r + 1):
                    L.put(bx + dx, by, bz + dz, WOOD, bark, tex=T_BARK,
                          amp=14, s=3)
    if kind == "dead":
        return
    if kind == "pine":
        for layer in range(6):
            ly = top_y - 4 + layer * 3
            r = max(2.0, 7.0 - layer * 0.9)
            L.blob(cx, ly, cz, r, FOLIAGE, canopy[layer % 3],
                   squash=0.45, amp=15, s=5 + layer)
        L.blob(cx, top_y + 12, cz, 2.2, FOLIAGE, canopy[0], squash=0.8,
               amp=15, s=9)
        return
    sp0, sp1 = K["spread"]
    r0, r1 = K["rad"]
    by0, by1 = K["by"]
    for b in range(blobs):
        ang = seed * 3 + b * (6.283 / blobs)
        rr = sp0 + sp1 * h3(b, 2, 0, seed)
        bx = cx + int(round(math.cos(ang) * rr))
        bz = cz + int(round(math.sin(ang) * rr))
        by = top_y + by0 + int(round((by1 - by0) * h3(b, 3, 0, seed)))
        r = r0 + r1 * h3(b, 4, 0, seed)
        tex = T_MOSS if h3(b, 5, 0, seed) < 0.18 else 0
        L.blob(bx, by, bz, r, FOLIAGE, canopy[b % len(canopy)],
               tex=tex, squash=K["squash"], amp=16, s=5)
    L.blob(cx, top_y + 6, cz, 4.0, FOLIAGE, canopy[1], squash=0.8, amp=16, s=6)


def palm(L, xm, zm, seed, hgt=None):
    gy = terrain(xm, zm) - 0.02
    cx, cy0, cz = cell(xm, gy, zm)
    hgt = hgt or (44 + int(h3(seed, 1, 0, SEED) * 22))       # 4.4 - 6.6 m
    lean = (h3(seed, 2, 0, SEED) - 0.5) * 0.5                 # lateral drift
    t = 0.5 + h3(seed, 7, 0, SEED) * 0.5
    wx, wz = cx, cz
    # ringed trunk with a slight S-curve, 1-cell core, root flare at the base
    for dx in range(-2, 3):
        for dz in range(-2, 3):
            if abs(dx) + abs(dz) <= 3:
                L.put(cx + dx, cy0, cz + dz, SOIL, (96, 78, 58), s=1)
    for i in range(hgt):
        u = i / float(hgt)
        wx = cx + int(round(lean * hgt * (u * u) * 0.6))
        wz = cz + int(round(math.sin(u * 3.1 + seed) * 3))
        r = 1
        for dx in range(-r, r + 1):
            for dz in range(-r, r + 1):
                if dx * dx + dz * dz <= r * r + 1:
                    col = (122, 96, 66) if i < hgt - 6 else (110, 88, 60)
                    L.put(wx + dx, cy0 + i, wz + dz, BARK, col, tex=T_BARK,
                          amp=10, s=13 + (i % 8))   # ringed segment bands
    top = cy0 + hgt
    # the crown shaft: carries the trunk up to where the fronds start
    for j in range(3):
        for dx in range(-1, 2):
            for dz in range(-1, 2):
                if abs(dx) + abs(dz) <= 1:
                    L.put(wx + dx, top + j, wz + dz, BARK, (110, 88, 60),
                          tex=T_BARK, amp=10, s=13 + j)
    # crown: 7-9 arching fronds (rachis poly-line keeps width, tip wisps)
    nfr = 7 + int(h3(seed, 3, 0, SEED) * 3)
    for f in range(nfr):
        ang = seed + f * (6.283 / nfr)
        fx_, fz_ = wx, wz
        ln = 16 + int(h3(f, 1, 0, seed) * 8)
        droop = 0
        col = (44, 98, 40) if h3(f, 2, 0, seed) < 0.5 else (60, 122, 46)
        for i in range(ln):
            u = i / float(ln)
            fx_ += int(round(math.cos(ang) * 1.05))
            fz_ += int(round(math.sin(ang) * 1.05))
            last, droop = droop, -int(9 * u * u)   # arches over under its weight
            # a step of two cells would cut the blade loose from the crown
            for dy in range(droop, max(droop + 1, last)):
                L.put(fx_, top + 2 + dy, fz_, FOLIAGE, col, amp=12, s=f * 7 + i)
            # leaflets widen the blade mid-frond, taper to a wisp at the tip
            if 0.25 < u < 0.85:
                half = int(1 + 2 * math.sin((u - 0.25) * 4.2))
                for k in range(1, half + 1):
                    ox = int(round(math.sin(ang) * k))
                    oz = int(round(-math.cos(ang) * k))
                    for sgn in (-1, 1):
                        L.put(fx_ + sgn * ox, top + 2 + droop, fz_ + sgn * oz,
                              FOLIAGE, col, amp=12, s=f * 7 - i)
        for dy in range(-9, droop):
            L.put(fx_, top + 2 + dy, fz_, FOLIAGE, (36, 84, 34), s=f)
    # coconuts at the crown base
    for k in range(1 + int(h3(seed, 5, 0, SEED) * 3)):
        a = k * 2.1 + seed
        L.put(wx + int(round(math.cos(a) * 2)), top - 1,
              wz + int(round(math.sin(a) * 2)), WOOD, (108, 84, 52), s=77 + k)


def fallen_log(L, xm, zm, ang, ln, seed, rgb=(110, 78, 44), mossy=True):
    gy = terrain(xm, zm) - 0.04
    cx, cy0, cz = cell(xm, gy, zm)
    for i in range(ln):
        lx = cx + int(round(math.cos(ang) * i))
        lz = cz + int(round(math.sin(ang) * i))
        r = 2 if i < ln - 4 else 1
        for dx in range(-r, r + 1):
            for dy in range(0, 2 * r + 1):
                L.put(lx + dx, cy0 + 1 + dy, lz, WOOD, rgb, tex=T_BARK,
                      amp=13, s=13)
        if mossy and h3(i, 0, 0, seed) < 0.4:
            L.put(lx, cy0 + 2 + 2 * r, lz, FOLIAGE, (66, 108, 44),
                  tex=T_MOSS, refl=35, rough=235, s=14)


def d(x2, z2):
    return math.sqrt((x2 * x2) / (RX * RX) + (z2 * z2) / (RZ * RZ))


def clear_of_all(x, z, path_keep=2.2, cenote_keep=5.2, house_keep=6.5,
                 light_keep=8.0, jetty_keep=4.0,
                 pool_keep=4.6):
    H = terrain(x, z)
    if H < WATER + 0.9:
        return False
    if slope(x, z) > 0.85:
        return False
    if math.hypot(x - HEADLAND[0], z - HEADLAND[1]) < light_keep:
        return False
    if math.hypot(x - HOUSE_PAD[0][0], z - HOUSE_PAD[0][1]) < house_keep:
        return False
    if math.hypot(x - CENOTE[0], z - CENOTE[1]) < cenote_keep:
        return False
    if math.hypot(x - TIDAL[0], z - TIDAL[1]) < pool_keep:
        return False
    if path_dist(x, z) < path_keep:
        return False
    if H < 0.35 and -z > 14:      # keep the open beach bare
        return False
    if abs(x - JETTY_X) < jetty_keep and z < -15:
        return False
    return True


# ---------------------------------------------------------------- builders --
def lay_forest():
    """Dense jungle, split across TWO layers (isle_forest + isle_jungle)
    because vf_mcp write_object caps one call at 200k voxels (a 350k run
    came back truncated to exactly 200000 — the round number is the
    signature). ~44 trees total."""
    L = Layer("isle_forest")
    J = Layer("isle_jungle")
    kinds_cycle = ["banyan", "beech", "oak", "alder", "beech", "oak",
                   "banyan", "birch"]
    placed = []
    tries = 0

    def route():
        # greedy bin-packing: the next tree goes to the SMALLER layer, so
        # neither side can cross the 200k cap (a fixed alternation landed
        # 205k on forest because banyans are much bigger than birches)
        return L if len(L.cells) <= len(J.cells) else J

    while len(placed) < 44 and tries < 9000:
        tries += 1
        x = (h3(tries, 7, SEED, 2) - 0.5) * 80
        z = (h3(tries, 9, SEED, 4) - 0.5) * 64
        dens = max(0.0, 1.0 - d(x, z)) + (0.4 if z > 0 else 0.0)
        if h3(tries, 11, SEED, 5) > min(1.0, 0.30 + dens * 0.62):
            continue
        if not clear_of_all(x, z):
            continue
        H = terrain(x, z)
        if H > 10.0:              # above the treeline: bare cone rock
            continue
        if any(math.hypot(x - px, z - pz) < 4.2 for px, pz in placed):
            continue
        near_cone = math.hypot(x - (-6), z - 16) < 14 and H > 5.5
        kind = "pine" if near_cone and h3(tries, 3, SEED, 6) < 0.7 \
            else kinds_cycle[len(placed) % len(kinds_cycle)]
        tree_at(route(), x, z, kind, h3(tries, 5, SEED, 1) * 6.28)
        placed.append((x, z))
    # a dead snag stands by the cenote rim (gull perch, scale reference)
    tree_at(L, 9.6, 4.2, "dead", 2.77)
    return L, J


def lay_palms():
    L = Layer("isle_palms")
    spots = []
    # beach ring: an open grove belt behind the swash, left+right of the jetty
    for i in range(16):
        ang = -math.pi / 2 + (h3(i, 21, SEED, 8) - 0.5) * 2.5
        if math.sin(ang) > -0.22:
            continue
        rr = RX * (0.74 + h3(i, 23, SEED, 9) * 0.14)
        x = math.cos(ang) * rr
        z = math.sin(ang) * RZ * (0.74 + h3(i, 23, SEED, 9) * 0.14)
        if z > -10:
            continue
        spots.append((x, z))
    # cottage grove (behind the house, facing the bay)
    spots += [(-15.5, -9.5), (-16.8, -7.2), (-14.0, -3.0), (-16.0, -12.5),
              (-9.5, -12.0), (-11.5, -13.8)]
    # cenote / tidal pool accents
    spots += [(11.0, 8.2), (17.5, 8.0), (12.0, -13.8)]
    for i, (x, z) in enumerate(spots):
        H = terrain(x, z)
        if H < WATER + 1.0 or slope(x, z) > 0.7:
            continue
        if abs(x - JETTY_X) < 3.0 and z < -15:
            continue
        if math.hypot(x - HOUSE_PAD[0][0], z - HOUSE_PAD[0][1]) < 5.0:
            continue
        palm(L, x, z, i * 17.77)
    return L


def lay_rocks():
    L = Layer("isle_rocks")
    rock, rock2 = (84, 82, 78), (128, 126, 118)
    # headland boulders + moss caps
    for i in range(16):
        t = h3(i, 81, SEED, 27) * 6.283
        rr = 5.5 + h3(i, 83, SEED, 28) * 4.0
        x = HEADLAND[0] + math.cos(t) * rr
        z = HEADLAND[1] + math.sin(t) * rr
        H = terrain(x, z)
        if H < WATER + 0.15:
            continue
        if math.hypot(x - WM_AT[0], z - WM_AT[1]) < 2.8:
            continue      # keep the wind pump's gearbox reachable
        cxp, cyp, czp = cell(x, H - 0.05, z)
        r = 3 + h3(i, 85, SEED, 29) * 4.5
        L.blob(cxp, cyp + int(r * 0.7), czp, r, ROCK if i % 2 else LROCK,
               rock if i % 2 else rock2, squash=0.8, amp=14, s=700 + i)
        if h3(i, 87, SEED, 30) < 0.6:
            L.blob(cxp + 1, cyp + int(r * 1.15), czp - 1, r * 0.55, FOLIAGE,
                   (60, 96, 40), tex=T_MOSS, squash=0.4, amp=12, s=740 + i)
    # beach pebble bands (swash line)
    for i in range(110):
        ang = -math.pi / 2 + (h3(i, 91, SEED, 31) - 0.5) * 2.4
        if math.sin(ang) > -0.2:
            continue
        rr = 0.93 + h3(i, 93, SEED, 32) * 0.06
        x = math.cos(ang) * RX * rr
        z = math.sin(ang) * RZ * rr
        H = terrain(x, z)
        if H < WATER + 0.12 or H > WATER + 0.85:
            continue
        cxp, cyp, czp = cell(x, H, z)
        r = 1 + h3(i, 95, SEED, 33)
        L.blob(cxp, cyp, czp, r, GRAVEL, (138, 132, 124), tex=T_GRAVEL,
               squash=0.55, amp=16, s=800 + i)
    # offshore reef rocks (break the sea silhouette)
    for (x, z, base_h, r) in [(33.5, -15.0, -1.8, 4.6), (-30.0, 11.5, -1.4, 3.8),
                              (20.5, -26.0, -2.2, 3.4)]:
        cxp, cyp, czp = cell(x, base_h, z)
        h0 = int((WATER - base_h) / VOXEL) + 5
        L.blob(cxp, cyp + h0, czp, r, ROCK, (72, 74, 70), squash=0.62,
               amp=15, s=900)
        # a reef rock stands on the seabed, it does not hover over it
        bed = cell(x, terrain(x, z), z)[1]
        for yy in range(bed - 1, cyp + h0):
            L.blob(cxp, yy, czp, r * 0.7, ROCK, (72, 74, 70), squash=0.62,
                   amp=15, s=901)
    return L


# The tower is built to be walked: sizes are in cells (0.1 m) unless noted.
# The walking body is a 0.5 x 0.5 m box, 1.7 m tall, that climbs 0.45 m steps.
LH_HEIGHT = 120        # floor to lantern floor
LH_R0, LH_R1 = 24, 16  # outer radius at the bottom and at the lantern floor
LH_WALL = 3.5
LH_POST = 2            # radius of the stair's centre post
LH_PER_TURN = 14       # treads per revolution: 2.8 m of headroom
LH_RISE = 2            # one tread climbs 0.2 m
LH_START = math.radians(-30.0)   # first tread, a little round from the door
LH_ROOM = 19           # lantern room outer radius
LH_LAMP_AT = (9, 18)   # lamp glass rows above the lantern floor
LH_GEN_ANGLE = math.radians(126.0)
LH_WINDOWS = (5, 19, 33, 47)      # beside these treads
LH_WALL_LAMPS = (9, 27, 45)


def lighthouse_frame():
    """Centre cell and floor cell of the tower, from the ground it stands on."""
    px, pz = HEADLAND
    reach = LH_R0 * VOXEL
    ground = max(terrain(px + math.cos(a) * r, pz + math.sin(a) * r)
                 for a in [k * math.tau / 16 for k in range(16)]
                 for r in (0.0, reach * 0.5, reach))
    cx, floor, cz = cell(px, ground, pz)
    return cx, floor + 1, cz


def lighthouse_radius(i):
    r = LH_R0 + (LH_R1 - LH_R0) * (i / float(LH_HEIGHT))
    return int(round(r)) + int(1.6 * math.exp(-i / 30.0))


def lighthouse_tread(k):
    """(start angle, angular width, rows above the floor of the tread top)"""
    step = math.tau / LH_PER_TURN
    return LH_START + k * step, step, LH_RISE * (k + 1)


def lay_lighthouse():
    """Banded tower on a stone drum on the headland: an open door and entrance
    steps, a spiral stair round a centre post, and at the top a lantern room
    with open windows, the lamp in the middle and its generator beside it."""
    L = Layer("isle_lighthouse")
    cx, F, cz = lighthouse_frame()
    H = LH_HEIGHT
    treads = H // LH_RISE - 1
    BAND = 30

    def disc(radius):
        n = int(math.ceil(radius))
        for dx in range(-n, n + 1):
            for dz in range(-n, n + 1):
                dd = math.hypot(dx, dz)
                if dd <= radius:
                    yield dx, dz, dd

    def swept(dx, dz, start, width):
        return (math.atan2(dz, dx) - start) % math.tau < width

    def ground_row(dx, dz):
        return cell(0.0, terrain((cx + dx) * VOXEL - HALF, (cz + dz) * VOXEL - HALF), 0.0)[1]

    # stone drum from below the lowest ground up to the floor
    for dx, dz, dd in disc(LH_R0 + 3):
        for y in range(min(ground_row(dx, dz) - 4, F - 2), F - 1):
            L.put(cx + dx, y, cz + dz, ROCK if (y // 3) % 2 else LROCK,
                  (92, 88, 82) if (y // 3) % 2 else (124, 120, 112), amp=13, s=1)
    for dx, dz, dd in disc(lighthouse_radius(0)):
        for y in (F - 1, F):
            L.put(cx + dx, y, cz + dz, LROCK, (128, 126, 118), amp=9, s=2)

    # walls, with the open doorway on the south face and small windows
    windows = []
    for k in LH_WINDOWS:
        a, step, top = lighthouse_tread(k)
        windows.append((a + 0.5 * step, top + 9, top + 15))
    for i in range(1, H - 1):
        r = lighthouse_radius(i)
        band = (i // BAND) % 2
        col = PLASTER if band == 0 else ROOF
        rgb = (244, 240, 232) if band == 0 else (96, 44, 40)
        for dx, dz, dd in disc(r):
            if dd <= r - LH_WALL:
                continue
            if i <= 22 and abs(dx) <= 5 and dz < 0:
                continue
            if any(lo <= i <= hi and abs(math.remainder(math.atan2(dz, dx) - a, math.tau)) * r <= 2.2
                   for a, lo, hi in windows):
                continue
            L.put(cx + dx, F + i, cz + dz, col, rgb, amp=6 if band == 0 else 9, s=10 + i)
    # door frame and lintel, following the wall's taper
    for i in range(1, 25):
        r = lighthouse_radius(i)
        for dx in (-6, 6):
            for dz in (-r - 1, -r):
                L.put(cx + dx, F + i, cz + dz, WOOD, (78, 56, 38), tex=T_BARK, s=60 + i)
    for dx in range(-6, 7):
        r = lighthouse_radius(24)
        for dz in (-r - 1, -r):
            L.put(cx + dx, F + 24, cz + dz, WOOD, (78, 56, 38), s=61)
    # entrance steps down to the ground
    edge = lighthouse_radius(0)
    for step in range(24):
        top = F - LH_RISE * step
        near = -edge - 3 * step
        if step and top <= ground_row(0, near - 1):
            break
        for dx in range(-7, 8):
            for dz in range(near - 3, near + (1 if step == 0 else 0)):
                for y in range(min(ground_row(dx, dz) - 2, top - 1), top + 1):
                    L.put(cx + dx, y, cz + dz, LROCK, (136, 132, 122), amp=10, s=70 + step)

    # centre post and the stair
    for dx, dz, dd in disc(LH_POST):
        for y in range(1, H + 1):
            L.put(cx + dx, F + y, cz + dz, WOOD, (74, 54, 36), tex=T_BARK, amp=8, s=130)
    for k in range(treads):
        a, step, top = lighthouse_tread(k)
        for dx, dz, dd in disc(lighthouse_radius(top) - LH_WALL):
            if dd <= LH_POST or not swept(dx, dz, a, step + 0.03):
                continue
            shade = 8 if k % 2 else -8
            for y in (top - 1, top):
                L.put(cx + dx, F + y, cz + dz, WOOD, (112 + shade, 84 + shade, 56 + shade),
                      amp=7, s=140 + k)

    # lantern floor, open above the last treads so there is headroom
    # the body reaches a tread or two behind its feet, so open a little early
    first_open = (H - 1 - 17) // LH_RISE - 3
    a0 = lighthouse_tread(first_open)[0]
    a1 = lighthouse_tread(treads - 1)[0] + lighthouse_tread(0)[1]
    inner = lighthouse_radius(H) - LH_WALL
    for dx, dz, dd in disc(LH_ROOM):
        if LH_POST < dd <= inner + 0.5 and swept(dx, dz, a0, (a1 - a0) % math.tau):
            continue
        for y in (H - 1, H):
            L.put(cx + dx, F + y, cz + dz, WOOD, (92, 68, 44), tex=T_BARK, amp=8, s=77)
    # the gallery ledge and its railing, outside the lantern room
    for dx, dz, dd in disc(LH_ROOM + 5):
        if dd > LH_ROOM:
            L.put(cx + dx, F + H - 1, cz + dz, ROOF, (58, 52, 48), amp=7, s=78)
    for kk in range(24):
        a = kk / 24.0 * math.tau
        rx_ = int(round(math.cos(a) * (LH_ROOM + 4)))
        rz_ = int(round(math.sin(a) * (LH_ROOM + 4)))
        L.column(cx + rx_, F + H, cz + rz_, 8, WOOD, (66, 48, 34), s=90 + kk)
    for dx, dz, dd in disc(LH_ROOM + 4.5):
        if dd > LH_ROOM + 3.3:
            L.put(cx + dx, F + H + 8, cz + dz, WOOD, (60, 44, 32), amp=7, s=120)
    # lantern room: parapet, eight mullions, open windows, lintel and roof
    for dx, dz, dd in disc(LH_ROOM):
        if dd <= LH_ROOM - 1.5:
            continue
        post = any(abs(math.remainder(math.atan2(dz, dx) - n * math.tau / 8 - math.pi / 8,
                                      math.tau)) * LH_ROOM <= 1.2 for n in range(8))
        for y in range(1, 25):
            if y <= 8 or y >= 23 or post:
                L.put(cx + dx, F + H + y, cz + dz, ROOF, (52, 48, 46), amp=7, s=200 + y)
    for i in range(14):
        r = (LH_ROOM + 2) * (1.0 - i / 14.0)
        for dx, dz, dd in disc(r):
            if i == 0 or dd > r - 3.0:
                L.put(cx + dx, F + H + 25 + i, cz + dz, ROOF, (150, 52, 40), amp=8, s=300 + i)
    L.column(cx, F + H + 38, cz, 6, WOOD, (60, 50, 40), s=40)
    # the lamp: pedestal, glass (dark until the game lights it), cap
    for dx, dz, dd in disc(3.6):
        for y in range(1, LH_LAMP_AT[0]):
            L.put(cx + dx, F + H + y, cz + dz, ROCK, (70, 66, 60), amp=6, s=210)
        for y in range(LH_LAMP_AT[0], LH_LAMP_AT[1] + 1):
            L.put(cx + dx, F + H + y, cz + dz, EMBER, (255, 214, 150), refl=40,
                  rough=140, amp=2, s=211)
        if dd <= 2.5:
            for y in range(LH_LAMP_AT[1] + 1, LH_LAMP_AT[1] + 3):
                L.put(cx + dx, F + H + y, cz + dz, ROOF, (40, 36, 34), amp=5, s=212)
    # the generator that feeds it, on the free part of the floor
    gx = int(round(math.cos(LH_GEN_ANGLE) * 14.5))
    gz = int(round(math.sin(LH_GEN_ANGLE) * 14.5))
    for dx in range(-2, 3):
        for dz in range(-2, 3):
            for y in range(1, 6):
                L.put(cx + gx + dx, F + H + y, cz + gz + dz, ROCK, (58, 92, 70), amp=6, s=220)
    L.column(cx + gx, F + H + 6, cz + gz, 3, ROCK, (40, 40, 42), s=221)
    # lanterns on the stairwell wall
    for k in LH_WALL_LAMPS:
        a, step, top = lighthouse_tread(k)
        r = lighthouse_radius(top + 15) - LH_WALL - 0.5
        lx = int(round(math.cos(a + 0.5 * step) * r))
        lz = int(round(math.sin(a + 0.5 * step) * r))
        for dx in (-1, 0, 1):
            for dz in (-1, 0, 1):
                for y in (top + 14, top + 15, top + 16):
                    if math.hypot(lx + dx, lz + dz) <= r + 0.8:
                        L.put(cx + lx + dx, F + y, cz + lz + dz, EMBER, (255, 214, 150),
                              refl=40, rough=140, amp=2, s=230 + k)
    return L


def lighthouse_info():
    """World positions game.json and the scripted walk need."""
    cx, F, cz = lighthouse_frame()
    H = LH_HEIGHT

    def w(c):
        return round((c + 0.5) * VOXEL - HALF, 2)

    def at(angle, r_cells):
        return [round(w(cx) + math.cos(angle) * r_cells * VOXEL, 2),
                round(w(cz) + math.sin(angle) * r_cells * VOXEL, 2)]

    treads = H // LH_RISE - 1
    walk = []
    for k in range(treads):
        a, step, top = lighthouse_tread(k)
        walk.append({"k": k, "xz": at(a + 0.5 * step, 7.5), "top": round(w(F + top) + 0.05, 2)})

    def box(y0, y1, centre_xz, half):
        return {"min": [round(centre_xz[0] - half, 2), round(w(F + y0) - 0.05, 2), round(centre_xz[1] - half, 2)],
                "max": [round(centre_xz[0] + half, 2), round(w(F + y1) + 0.05, 2), round(centre_xz[1] + half, 2)]}

    lamps = []
    for k in LH_WALL_LAMPS:
        a, step, top = lighthouse_tread(k)
        r = lighthouse_radius(top + 15) - LH_WALL - 0.5
        p = at(a + 0.5 * step, r)
        lamps.append(box(top + 14, top + 16, p, 0.2))
    return {
        "centre": [w(cx), w(cz)], "floor": round(w(F) + 0.05, 2),
        "lantern_floor": round(w(F + H) + 0.05, 2),
        "door": [w(cx), w(cz - lighthouse_radius(0))],
        "treads": walk,
        "landing": at(lighthouse_tread(treads)[0] + 0.5 * lighthouse_tread(0)[1], 7.5),
        "lamp": box(H + LH_LAMP_AT[0], H + LH_LAMP_AT[1], [w(cx), w(cz)], 0.42),
        "generator": [at(LH_GEN_ANGLE, 14.5)[0], round(w(F + H + 4), 2), at(LH_GEN_ANGLE, 14.5)[1]],
        "wall_lamps": lamps,
    }


# The wind pump east of the centre: a braced timber tower with a gear housing
# and tail vane on top. Its wheel is a micro object (tools/isle_micro.py) so it
# can turn; WM_HUB is where its axle sits.
WM_AT = (18.0, -2.0)
WM_HEIGHT = 56          # cells to the platform
WM_BASE, WM_TOP = 9, 3  # half width of the leg square at the ground and top
WM_HUB_UP = 62          # axle height above the ground, cells
WM_HUB_FRONT = 7.5      # the wheel's plane, cells south of the centre


def windmill_frame():
    px, pz = WM_AT
    cx, gy, cz = cell(px, terrain(px, pz), pz)
    return cx, gy, cz


def windmill_hub():
    """World position of the wheel's centre."""
    cx, gy, cz = windmill_frame()
    return [round((cx + 0.5) * VOXEL - HALF, 3), round((gy + WM_HUB_UP + 0.5) * VOXEL - HALF, 3),
            round((cz + 0.5 - WM_HUB_FRONT) * VOXEL - HALF, 3)]


def lay_windmill():
    L = Layer("isle_windmill")
    cx, gy, cz = windmill_frame()
    TIMBER, BRACE = (124, 90, 58), (146, 110, 74)

    def ground(dx, dz):
        return cell(0.0, terrain((cx + dx) * VOXEL - HALF, (cz + dz) * VOXEL - HALF), 0.0)[1]

    def line(a, b, rgb, thick, s):
        n = int(max(abs(b[i] - a[i]) for i in range(3))) + 1
        for t in range(n + 1):
            p = [a[i] + (b[i] - a[i]) * t / n for i in range(3)]
            for ex in range(thick):
                for ey in range(thick):
                    for ez in range(thick):
                        L.put(cx + int(round(p[0])) + ex, int(round(p[1])) + ey,
                              cz + int(round(p[2])) + ez, WOOD, rgb, tex=T_BARK, amp=10, s=s)

    def half(y):
        return WM_BASE + (WM_TOP - WM_BASE) * (y - gy) / float(WM_HEIGHT)

    top = gy + WM_HEIGHT
    corners = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
    for sx_, sz_ in corners:
        foot = ground(sx_ * WM_BASE, sz_ * WM_BASE)
        # stone footing, then the leg from it to the platform
        for dx in range(-2, 3):
            for dz in range(-2, 3):
                for y in range(foot - 4, foot + 3):
                    L.put(cx + sx_ * WM_BASE + dx, y, cz + sz_ * WM_BASE + dz, LROCK,
                          (128, 126, 118), amp=12, s=1)
        line((sx_ * WM_BASE, min(foot, gy), sz_ * WM_BASE), (sx_ * WM_TOP, top, sz_ * WM_TOP),
             TIMBER, 2, 2)
    levels = [gy + h for h in (15, 29, 43, WM_HEIGHT)]
    for y in levels:
        h = half(y)
        for n in range(4):
            a, b = corners[n], corners[(n + 1) % 4]
            line((a[0] * h, y, a[1] * h), (b[0] * h, y, b[1] * h), BRACE, 2, 3)
    for y0, y1 in zip(levels, levels[1:]):
        h0, h1 = half(y0), half(y1)
        for n in range(4):
            a, b = corners[n], corners[(n + 1) % 4]
            line((a[0] * h0, y0, a[1] * h0), (b[0] * h1, y1, b[1] * h1), BRACE, 1, 4)
            line((b[0] * h0, y0, b[1] * h0), (a[0] * h1, y1, a[1] * h1), BRACE, 1, 5)
    # platform, gear housing, axle and tail vane
    for dx in range(-5, 7):
        for dz in range(-5, 7):
            L.put(cx + dx, top + 1, cz + dz, WOOD, (96, 70, 46), tex=T_BARK, amp=8, s=6)
    hub = gy + WM_HUB_UP
    for dx in range(-3, 4):
        for dz in range(-4, 5):
            for y in range(top + 2, hub + 4):
                L.put(cx + dx, y, cz + dz, WOOD, (112, 80, 52), tex=T_BARK, amp=10, s=7)
        for dz in range(-5, 6):
            L.put(cx + dx, hub + 4, cz + dz, ROOF, (150, 52, 40), amp=8, s=8)
    for dz in range(-6, -4):
        for dx in (-1, 0, 1):
            for y in (hub - 1, hub, hub + 1):
                L.put(cx + dx, y, cz + dz, ROCK, (52, 50, 50), amp=5, s=9)
    line((0, hub, 5), (0, hub, 21), TIMBER, 2, 10)
    for dz in range(15, 25):
        reach = 3 + (dz - 15) // 2
        for y in range(hub - reach, hub + reach + 1):
            for dx in (0, 1):
                L.put(cx + dx, y, cz + dz, ROOF, (168, 58, 44), amp=9, s=11)
    # drive shaft down to the gearbox the player repairs
    for y in range(gy + 6, top + 2):
        for dx in (0, 1):
            for dz in (0, 1):
                L.put(cx + dx, y, cz + dz, ROCK, (60, 58, 58), amp=5, s=12)
    for dx in range(-3, 4):
        for dz in range(-3, 4):
            for y in range(ground(dx, dz) - 2, gy + 7):
                slot = dz == -3 and abs(dx) <= 1 and gy + 2 <= y <= gy + 4
                L.put(cx + dx, y, cz + dz, ROCK if slot else LROCK,
                      (30, 28, 28) if slot else (112, 116, 120), amp=7, s=13)
    return L


def lay_jetty():
    L = Layer("isle_jetty")
    x = JETTY_X
    z_start, z_end = -19.5, -24.5

    def deckY(zm):
        return max(WATER + 0.42, terrain(x, zm) + 0.10)

    for zz in range(int((z_start + HALF) / VOXEL), int((z_end + HALF) / VOXEL) - 1, -1):
        zm = -HALF + zz * VOXEL
        bed = min(terrain(x, zm), WATER - 0.5)
        yy = int((deckY(zm) + HALF) / VOXEL)
        if (int((z_start + HALF) / VOXEL) - zz) % 15 == 0:
            for off in (-6, 6):
                cxp = int(round((x + off * VOXEL + HALF) / VOXEL))
                y0 = int((bed - 0.3 + HALF) / VOXEL)
                L.column(cxp, y0, zz, max(1, yy - 3 - y0), WOOD, (66, 52, 40),
                         tex=T_BARK, amp=12, s=zz)
        for off in range(-7, 8):
            cxp = int(round((x + off * VOXEL + HALF) / VOXEL))
            L.put(cxp, yy, zz, ROOF, (74, 60, 50) if off % 3 else (66, 54, 44),
                  amp=10, s=zz + off)
            if abs(off) == 7:
                L.put(cxp, yy + 1, zz, WOOD, (58, 46, 36), s=zz)
    for zz in range(int((z_start + HALF) / VOXEL), int((-22.0 + HALF) / VOXEL), -1):
        zm = -HALF + zz * VOXEL
        yy = int((deckY(zm) + HALF) / VOXEL)
        for off in (-7, 7):
            cxp = int(round((x + off * VOXEL + HALF) / VOXEL))
            L.column(cxp, yy + 1, zz, 7, WOOD, (62, 48, 38), s=zz + off)
        for off in range(-6, 7):
            cxp = int(round((x + off * VOXEL + HALF) / VOXEL))
            L.put(cxp, yy + 8, zz, WOOD, (62, 48, 38), s=zz)
    yy = int((deckY(z_end) + HALF) / VOXEL)
    cxp = int(round((x + 4 * VOXEL + HALF) / VOXEL))
    zze = int((z_end + 0.5 + HALF) / VOXEL)
    L.column(cxp, yy + 1, zze, 24, WOOD, (60, 46, 36), tex=T_BARK, s=700)
    # the lantern sits on the post (a lone cell one row higher hung in the air)
    for dx, dz in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1)):
        for dy in range(25, 28):
            L.put(cxp + dx, yy + dy, zze + dz, WHITEHOT, (255, 214, 150), refl=40, rough=140, s=701)
    for dx in (-1, 0, 1):
        for dz in (-1, 0, 1):
            L.put(cxp + dx, yy + 28, zze + dz, WOOD, (40, 34, 30), s=702)
    for bx in (-3, 3):
        L.column(int(round((x + bx * VOXEL + HALF) / VOXEL)), yy + 1, zze + 4,
                 5, WOOD, (78, 58, 42), s=705)
    return L


def lay_driftwood():
    L = Layer("isle_driftwood")
    for i in range(8):
        ang = -math.pi / 2 + (h3(i, 101, SEED, 34) - 0.5) * 2.3
        if math.sin(ang) > -0.3:
            continue
        rr = 0.90 + h3(i, 103, SEED, 35) * 0.07
        x = math.cos(ang) * RX * rr
        z = math.sin(ang) * RZ * rr
        H = terrain(x, z)
        if H < WATER + 0.25:
            continue
        if abs(x - JETTY_X) < 2.6 and z < -15:
            continue
        fallen_log(L, x, z, h3(i, 105, SEED, 36) * 3.14,
                   8 + int(h3(i, 107, SEED, 37) * 12), i * 17.0,
                   rgb=(150, 140, 125), mossy=False)
    # weathered stakes flanking the beach access
    for k in range(6):
        t = k / 5.0
        x = PATH[2][0] + (PATH[1][0] - PATH[2][0]) * t + 1.3
        z = PATH[2][1] + (PATH[1][1] - PATH[2][1]) * t - 0.9
        H = terrain(x, z)
        cxp, cyp, czp = cell(x, H - 0.02, z)
        L.column(cxp, cyp, czp, 5 + (k % 2), WOOD, (140, 132, 120),
                 amp=13, s=900 + k)
    return L


# NO voxel small plants (user directive 2026-11-19): ground cover is the
# shading-level flora (terrain mats 0/1 -> applyFlora) + the incoming photo-
# card pass. Trees are large geometry, logs are wood props — both stay.
LAYERS = {
    "isle_forest": lay_forest,
    "isle_palms": lay_palms,
    "isle_rocks": lay_rocks,
    "isle_lighthouse": lay_lighthouse,
    "isle_windmill": lay_windmill,
    "isle_jetty": lay_jetty,
    "isle_driftwood": lay_driftwood,
    # mesh hero props are imported by isle_meshes.sh, not authored here
}

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default=None, choices=sorted(LAYERS))
    args = ap.parse_args()
    for name in (args.only,) if args.only else LAYERS:
        res = LAYERS[name]()
        for layer in (res if isinstance(res, tuple) else (res,)):
            layer.write()
