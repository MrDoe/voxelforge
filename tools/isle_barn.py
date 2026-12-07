#!/usr/bin/env python3
"""Build LighthouseIsle's barn after its reference picture.

    python3 tools/isle_barn.py [--scenery DIR]

Runs after isle_buildings.py. It replaces the barn shell with a timber barn
whose open front, stair, gallery and back door are laid out in the proportions
of the reference picture, and moves the cottage 4.5 m west so that the front
stands free. The reference's viewpoint is, in the world:
--cam -9.543 3.802 -10.626 -5.486 6.010 -1.757

Barn axes, metres: X to the right seen from the front (world -x), Y above the
hall floor, Z into the barn (world +z). The front face of the wall is Z = 0 and
the inner edge of the left door jamb is X = 0.

  isle_barn.vxw        walls, floors, stair, roof: 10 cm world voxels
  micro/isle_barn_*    railings, eaves, stones, fences (meshes
                       with their voxel fields) and the cabinet (voxels)
  isle_barn_tree.vxw   the tree over the front that dapples it

Run with the game closed. A second run rebuilds the same barn.
"""
import argparse
import json
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isle_buildings as old  # noqa: E402  the first barn's materials, kept upstairs
from isle_buildings import (ROOT, frame_of, index, read_layer, to_cells,  # noqa: E402
                            world, write_layer)

# the floor stands clear of the highest ground under the barn (2.5 m)
ORIGIN_X, ORIGIN_Z, FLOOR_Y = -6.5, -5.8, 2.6
YARD = -0.2                             # the gravel before the door
FOOT = -0.7                             # walls reach down to the lowest ground
RUG_BOX = (0.9, 2.7, 0.8, 3.8)          # X0, X1, Z0, Z1
COTTAGE_SHIFT = -4.5                    # metres east

MATS = {"plank": 46, "log": 47, "beam": 48, "post": 49, "warm_v": 50, "warm_h": 51,
        "floor": 52, "rubble": 53, "shingle": 54, "rug": 55, "glow": 56}
TEXTURE_SCALE = {"plank": 1.8, "log": 1.8, "beam": 1.6, "post": 1.2, "warm_v": 1.8,
                 "warm_h": 1.8, "floor": 1.5, "rubble": 1.6, "shingle": 1.5, "rug": 3.2,
                 "glow": 1.0}
# a material's light is its texture's mean colour times three times this
GLOW_STRENGTH = 1.1
PLANK, LOG, BEAM, POST, WARM_V, WARM_H, FLOOR, RUBBLE, SHINGLE, RUG, FLAME = (
    MATS[n] for n in ("plank", "log", "beam", "post", "warm_v", "warm_h", "floor",
                      "rubble", "shingle", "rug", "glow"))
LINEN, CLOTH, IRON, PAINT, LEAF, GRAVEL = 16, 44, 45, 24, 8, 4
DARK = IRON                             # joints and checks: the near-black iron
TONE = {PLANK: (132, 108, 84), LOG: (112, 92, 74), BEAM: (128, 106, 85), POST: (134, 111, 89),
        WARM_V: (128, 86, 52), WARM_H: (122, 81, 48), FLOOR: (136, 96, 62),
        RUBBLE: (150, 138, 118), SHINGLE: (150, 84, 58), RUG: (96, 74, 66),
        FLAME: (255, 188, 96), LINEN: (226, 222, 210), CLOTH: (130, 44, 40),
        IRON: (44, 40, 36), GRAVEL: (132, 124, 110)}

# the roof: underside at the front gable, and its ridge
ROOF_X0, ROOF_Y0, ROOF_SLOPE, RIDGE_X = -3.9, 3.82, 0.84, 0.95
ROOF_LEFT = -4.2
ROOF_RIGHT = 2 * RIDGE_X - ROOF_LEFT
LEFT, RIGHT, BACK = -3.3, 5.2, 5.7      # outer faces of the walls

# the stair: first riser, tread, rise, number of steps and its two sides
STAIR_Z, TREAD, RISE, STEPS, STAIR_X0, STAIR_X1 = 1.2, 0.3, 0.2, 14, -0.9, 0.8
GALLERY = STEPS * RISE

# the first barn's upper room, back on top: a house of its own over the gallery
# with the old windows and thatch (X centred on the ridge)
ROOM_HALF, ROOM_Z, ROOM_FLOOR = 2.3, 3.25, GALLERY + 4.5
ROOM_EAVES, ROOM_PEAK = ROOM_FLOOR + 2.3, ROOM_FLOOR + 3.75
# its windows: wall, centre along it from the room's middle, half width, sill, head.
# "left" looks east at the lighthouse (the desk stands under it), "right" west at
# the open sea and the sunset, "back" north at the volcano. The eaves sit high
# enough that the thatch does not cut the lighthouse off for someone standing.
ROOM_WINDOWS = (("front", -0.95, 0.42, 0.76, 2.0), ("front", 0.95, 0.42, 0.76, 2.0),
                ("back", 0.0, 0.95, 0.72, 2.12), ("back", 0.0, 0.3, 2.48, 2.98),
                ("right", -0.9, 0.45, 0.76, 2.1), ("right", 1.2, 0.65, 0.66, 2.1),
                ("left", 0.0, 1.25, 0.76, 2.1))
# the flight up to it from the gallery: it starts at UP_Z and climbs forward
UP_X0, UP_X1, UP_Z, UP_RISE, UP_TREAD, UP_STEPS = 1.9, 2.8, 5.0, 0.25, 0.2, 18
UP_TOP = UP_Z - UP_STEPS * UP_TREAD              # the last riser's front
UP_OPEN = UP_Z - 6 * UP_TREAD                    # the floor is open from here forward

# where the game finds things (printed for game.json)
HALL_LAMP = (1.75, 2.25, 3.6)
ATTIC_LAMP = (4.0, 4.2, 5.4)


def roof_under(X):
    """Height of the roof's underside above the floor at X."""
    return ROOF_Y0 + ((RIDGE_X - abs(X - RIDGE_X)) - ROOF_X0) * ROOF_SLOPE


def to_world(X, Y, Z):
    return (ORIGIN_X - X, FLOOR_Y + Y, ORIGIN_Z + Z)


def jitter(k):
    return ((k[0] * 7 + k[1] * 13 + k[2] * 5) % 9) - 4


def cell(mat, k, rgb=None):
    tone = rgb or TONE[mat]
    j = jitter(k)
    return [mat] + [max(0, min(255, t + j)) for t in tone] + [0, 240, 0]


# ---------------------------------------------------------------- world voxels --
class Voxels:
    def __init__(self):
        self.cells = {}

    @staticmethod
    def keys(X0, X1, Y0, Y1, Z0, Z1):
        """Lattice cells of a box in barn axes."""
        for i in range(index(ORIGIN_X - X1), index(ORIGIN_X - X0)):
            for j in range(index(FLOOR_Y + Y0), index(FLOOR_Y + Y1)):
                for k in range(index(ORIGIN_Z + Z0), index(ORIGIN_Z + Z1)):
                    yield (i, j, k)

    def box(self, X0, X1, Y0, Y1, Z0, Z1, mat, rgb=None):
        for k in self.keys(X0, X1, Y0, Y1, Z0, Z1):
            self.cells[k] = cell(mat, k, rgb)

    def clear(self, X0, X1, Y0, Y1, Z0, Z1):
        for k in self.keys(X0, X1, Y0, Y1, Z0, Z1):
            self.cells.pop(k, None)

    def columns(self, X0, X1, Z0, Z1, low, high, mat):
        """A box whose bottom and top follow functions of X."""
        for i in range(index(ORIGIN_X - X1), index(ORIGIN_X - X0)):
            X = ORIGIN_X - (world(i) + 0.05)
            for j in range(index(FLOOR_Y + low(X)), index(FLOOR_Y + high(X))):
                for k in range(index(ORIGIN_Z + Z0), index(ORIGIN_Z + Z1)):
                    self.cells[(i, j, k)] = cell(mat, (i, j, k))


def front(v):
    v.box(-3.2, -0.5, FOOT, 0.2, -0.1, 0.2, RUBBLE)               # stone foot
    v.box(-3.2, -0.5, 0.2, 0.4, -0.1, 0.2, BEAM)                  # sill beam
    v.box(-3.3, -2.8, 0.4, 4.1, -0.1, 0.2, POST)                  # corner post
    v.box(-3.3, -3.2, FOOT, 0.4, -0.1, 0.2, RUBBLE)
    v.box(-2.8, -0.5, 0.4, 4.1, 0.0, 0.2, RUBBLE)           # field stone, as the reference
    v.box(-0.5, 0.0, FOOT, 3.6, -0.1, 0.3, POST)                  # left jamb
    v.box(2.8, 3.2, FOOT, 3.6, -0.1, 0.3, POST)                   # right jamb
    v.box(3.7, RIGHT, FOOT, 4.1, 0.0, 0.2, RUBBLE)                # stone wall
    v.box(-0.5, 3.2, 3.6, 4.1, -0.1, 0.3, BEAM)                   # lintel
    v.box(-2.6, RIGHT, 4.1, 4.6, -0.2, 0.2, BEAM)                 # wall plate
    v.box(-3.3, -2.6, 4.0, 5.1, -0.3, 0.2, POST)                  # its bracket
    # gable boards up to the roof
    v.columns(LEFT, RIGHT, 0.0, 0.2, lambda X: 4.6, lambda X: max(4.6, roof_under(X) + 0.3),
              RUBBLE)
    v.box(LEFT, -2.8, 4.0, 4.6, 0.0, 0.2, RUBBLE)
    v.box(3.2, 3.7, FOOT, 4.1, -0.3, 0.1, POST)                   # outer right post
    v.columns(3.2, 3.7, -0.3, 0.0, lambda X: 4.0, lambda X: roof_under(X), POST)


def shell(v):
    top = lambda X: roof_under(X) + 0.3
    v.columns(LEFT, LEFT + 0.2, 0.2, BACK, lambda X: FOOT, top, PLANK)
    v.columns(RIGHT - 0.2, RIGHT, 0.2, BACK, lambda X: FOOT, top, LOG)
    v.columns(LEFT, RIGHT, BACK - 0.2, BACK - 0.1, lambda X: FOOT, top, WARM_H)
    v.columns(LEFT, RIGHT, BACK - 0.1, BACK, lambda X: FOOT, top, PLANK)
    # the back door, its frame, and the leaf standing open
    v.clear(1.4, 2.4, 0.0, 2.0, BACK - 0.2, BACK)
    for a in (1.3, 2.4):
        v.box(a, a + 0.1, 0.0, 2.1, BACK - 0.3, BACK, POST)
    v.box(1.3, 2.5, 2.0, 2.2, BACK - 0.3, BACK - 0.1, BEAM)
    # the roof: boards under shingles, a ridge beam and two rafters seen inside
    v.columns(ROOF_LEFT, ROOF_RIGHT, -0.2, BACK + 0.4,
              lambda X: roof_under(X) + 0.2, lambda X: roof_under(X) + 0.35, WARM_H)
    v.columns(ROOF_LEFT, ROOF_RIGHT, -0.2, BACK + 0.4,
              lambda X: roof_under(X) + 0.35, lambda X: roof_under(X) + 0.5, SHINGLE)


def ground_floor(v):
    v.box(LEFT, RIGHT, FOOT, -0.1, 0.2, BACK, RUBBLE)
    v.box(LEFT + 0.2, RIGHT - 0.2, -0.1, 0.0, 0.1, BACK - 0.2, FLOOR)
    x0, x1, z0, z1 = RUG_BOX
    v.box(x0, x1, -0.1, 0.0, z0, z1, RUG)
    v.box(-0.5, 3.2, -0.1, 0.0, -0.1, 0.1, BEAM)                  # threshold
    v.box(-0.5, 3.2, FOOT, -0.1, -0.1, 0.2, RUBBLE)
    v.box(1.4, 2.4, -0.1, 0.0, BACK - 0.2, BACK, FLOOR)           # back step
    # the store left of the stair
    v.box(STAIR_X0 - 0.2, STAIR_X0, 0.0, GALLERY + 0.2, 0.3, BACK - 0.2, WARM_V)
    v.box(LEFT + 0.2, STAIR_X0, 0.0, 2.8, 0.3, 0.5, WARM_V)
    # the wall under the stair, with its door
    v.box(STAIR_X0, 0.9, 0.0, 1.4, 3.9, 4.0, WARM_V)
    v.box(-0.2, 0.6, 0.0, 1.3, 3.8, 3.9, WARM_H)


def stair(v):
    """Only the posts: the flight itself is a micro mesh (stair_flight). Treads
    of one world voxel with open undersides splatted into a pale, lumpy mass."""
    v.box(0.6, 0.8, 0.0, 2.3, STAIR_Z, STAIR_Z + 0.2, POST)       # newel
    v.box(0.5, 0.9, 2.3, 2.4, STAIR_Z - 0.1, STAIR_Z + 0.3, POST)
    v.box(0.7, 0.9, 0.0, 2.0, 2.4, 2.6, POST)                     # post under the stair
    v.box(0.7, 1.3, 1.8, 2.0, 2.4, 2.6, BEAM)


def upper(v):
    deck = STAIR_Z + (STEPS - 1) * TREAD                          # the last step
    v.box(STAIR_X0, 1.3, GALLERY - 0.1, GALLERY, deck, BACK - 0.2, FLOOR)
    v.box(1.0, RIGHT - 0.2, GALLERY - 0.1, GALLERY, 2.6, BACK - 0.2, FLOOR)
    v.box(0.9, RIGHT - 0.2, GALLERY - 0.4, GALLERY - 0.1, 2.4, 2.6, BEAM)
    v.box(0.9, RIGHT - 0.2, GALLERY - 0.1, GALLERY, 2.4, 2.6, BEAM)
    for x in (2.0, 3.5):                                          # joists under it
        v.box(x, x + 0.2, GALLERY - 0.3, GALLERY - 0.1, 2.6, BACK - 0.2, BEAM)
    v.box(1.2, 1.4, 0.0, 4.1, 2.4, 2.6, POST)                     # the tall post
    # the front hall's ceiling and its two beams
    v.box(STAIR_X0, RIGHT - 0.2, 3.9, 4.0, 0.3, 2.4, WARM_H)
    for x in (1.0, 1.9):
        v.box(x, x + 0.2, 3.6, 3.9, 0.3, 2.4, BEAM)
    v.box(STAIR_X0, RIGHT - 0.2, 3.6, 3.9, 2.4, 2.6, BEAM)
    # the loft over the store
    v.box(LEFT + 0.2, STAIR_X0, 2.8, 3.0, 0.3, 2.4, WARM_H)
    # lamps: the cells the game lights and darkens (game.json "regions")
    for X, Y, Z in (ATTIC_LAMP,):
        v.box(X - 0.1, X + 0.1, Y - 0.1, Y + 0.1, Z - 0.1, Z, FLAME)
        v.box(X - 0.1, X + 0.1, Y + 0.1, Y + 0.2, Z - 0.1, Z + 0.1, IRON)
    X, Y, Z = HALL_LAMP                              # two cells: one rounded away
    v.box(X - 0.05, X + 0.05, Y - 0.05, Y + 0.05, Z - 0.1, Z + 0.1, FLAME)


def upper_room(v):
    """The upper room as the first barn had it: board walls in a timber frame,
    windows with glazing bars and sills, a thatched gable with barge boards."""
    half, floor, eaves, peak = ROOM_HALF, ROOM_FLOOR, ROOM_EAVES, ROOM_PEAK
    xc, zc = RIDGE_X, ROOM_Z
    inner = half - 0.2

    def put(k, mat):
        v.cells[k] = cell(mat, k, old.TONE[mat])

    def barn_box(X0, X1, Y0, Y1, Z0, Z1, mat):
        # a hair off the lattice: an end exactly between two voxels would round
        # to even, and a 10 cm sill or table leg came out empty
        e = 1e-4
        v.box(X0 + e, X1 + e, Y0 + e, Y1 + e, Z0 + e, Z1 + e, mat, old.TONE[mat])

    def centres(X0, X1, Y0, Y1, Z0, Z1):
        for k in Voxels.keys(X0, X1, Y0, Y1, Z0, Z1):
            yield (k, ORIGIN_X - (world(k[0]) + 0.05), world(k[1]) + 0.05 - FLOOR_Y,
                   world(k[2]) + 0.05 - ORIGIN_Z)

    def roof_top(X):
        return roof_under(X) + 0.5

    # the barn's roof and rafters give way inside the room, and over the stair
    v.clear(xc - half, xc + half, floor - 0.2, peak + 0.6, zc - half, zc + half)
    for i in range(1, UP_STEPS + 1):
        z = UP_Z - i * UP_TREAD
        top = GALLERY + i * UP_RISE
        # the player's height above each step (the roof slopes down across the
        # flight), up to the floor boards; the body reaches back a step or two
        v.clear(UP_X0, UP_X1, top, min(top + 2.0, floor - 0.2), z, z + UP_TREAD + 0.5)
    # floor boards, the stairwell open
    barn_box(xc - inner, xc + inner, floor - 0.2, floor, zc - inner, zc + inner, old.FLOOR)
    v.clear(UP_X0, UP_X1, floor - 0.2, floor, UP_TOP, UP_OPEN)

    # the walls, voxel by voxel: boards, frame, windows
    def wall_cell(k, side, along, Y, gable):
        rel = Y - floor
        hole = trim = False
        for wall, c, hw, sill, head in ROOM_WINDOWS:
            if wall != side:
                continue
            d = abs(along - c)
            if d <= hw and sill <= rel <= head:
                hole = True
            elif d <= hw + 0.14 and sill - 0.14 <= rel <= head + 0.14:
                trim = True
        if hole:
            return
        frame = (half - abs(along) < 0.2 or abs(rel + 0.05) < 0.11 or
                 abs(rel - (eaves - floor)) < 0.11 or
                 (gable and rel > eaves - floor and abs(along) < 0.1))
        put(k, old.BEAM if trim or frame else old.BOARDS)

    low = floor - 1.2
    for side, z0, z1 in (("front", zc - half, zc - inner), ("back", zc + inner, zc + half)):
        for k, X, Y, Z in centres(xc - half, xc + half, low, peak, z0, z1):
            along = X - xc
            top = eaves + (peak - eaves) * max(0.0, 1.0 - abs(along) / half)
            if min(roof_top(X), floor) - 0.35 <= Y <= top + 0.05:
                wall_cell(k, side, along, Y, True)
    for side, x0, x1 in (("left", xc - half, xc - inner), ("right", xc + inner, xc + half)):
        for k, X, Y, Z in centres(x0, x1, low, eaves + 0.2, zc - half, zc + half):
            if min(roof_top(X), floor) - 0.35 <= Y:
                wall_cell(k, side, Z - zc, Y, False)
    # sills proud of the wall
    for wall, c, hw, sill, _ in ROOM_WINDOWS:
        y0, y1 = floor + sill - 0.2, floor + sill - 0.1
        a0, a1 = c - hw - 0.15, c + hw + 0.15
        if wall in ("front", "back"):
            z = zc - half - 0.1 if wall == "front" else zc + half
            barn_box(xc + a0, xc + a1, y0, y1, z, z + 0.1, old.BEAM)
        else:
            x = xc - half - 0.1 if wall == "left" else xc + half
            barn_box(x, x + 0.1, y0, y1, zc + a0, zc + a1, old.BEAM)
    # thatch with barge boards, a ridge beam, two tie beams
    over = 0.4
    for k, X, Y, Z in centres(xc - half - over, xc + half + over, eaves - 0.5, peak + 0.4,
                              zc - half - over, zc + half + over):
        under = eaves + (peak - eaves) * (1.0 - abs(X - xc) / half)
        if under <= Y < under + 0.3:
            edge = half + over - abs(Z - zc) < 0.1
            put(k, old.BEAM if edge and Y < under + 0.2 else old.THATCH)
    barn_box(xc - 0.1, xc + 0.1, peak + 0.2, peak + 0.4, zc - half - over - 0.1,
             zc + half + over + 0.1, old.BEAM)
    for off in (-1.0, 0.9):
        barn_box(xc - inner, xc + inner, eaves - 0.1, eaves + 0.1, zc + off - 0.05,
                 zc + off + 0.05, old.BEAM)

    # the rug in the middle of the floor; the furniture is fine objects (room_*)
    for u0, u1, mat in ((-0.95, 0.55, old.CLOTH), (-0.8, 0.4, old.TRIM), (-0.65, 0.25, old.CLOTH)):
        wide = (u1 - u0 - 1.5) / 2
        barn_box(xc + u0, xc + u1, floor - 0.1, floor, zc - 0.8 - wide, zc + 0.6 + wide, mat)


# ------------------------------------------------------ the room, finely made --
def rb(u0, u1, y0, y1, w0, w1, mat, rgb=None):
    """A box in the upper room: u across from the ridge (negative is the
    lighthouse side), y above its floor, w along from its middle."""
    return box(RIDGE_X + u0, RIDGE_X + u1, ROOM_FLOOR + y0, ROOM_FLOOR + y1,
               ROOM_Z + w0, ROOM_Z + w1, mat, rgb)


def on_wall(wall, along0, along1, y0, y1, d0, d1, mat, rgb=None):
    """A box against a wall: `along` runs along it, d from its inner face into
    the room (negative reaches out through the wall)."""
    inner = ROOM_HALF - 0.2
    if wall == "left":
        return rb(-inner + d0, -inner + d1, y0, y1, along0, along1, mat, rgb)
    if wall == "right":
        return rb(inner - d1, inner - d0, y0, y1, along0, along1, mat, rgb)
    if wall == "front":
        return rb(along0, along1, y0, y1, -inner + d0, -inner + d1, mat, rgb)
    return rb(along0, along1, y0, y1, inner - d1, inner - d0, mat, rgb)


# A drawn mesh takes its colour from the material, so these are textured ids of
# the island whose own colour fits (a painted rgb would come out blue-grey).
BRASS, RED_CLOTH, SHEET, PAPER, BLACK = 26, 44, 16, 37, 45
BLUE_CLOTH, GREEN_CLOTH, TAN = 24, 18, 43
BOOKS = (44, 6, 18, 36, 43, 28, 24)


ROOM_OBJECTS = ("isle_barn_desk", "isle_barn_desktop", "isle_barn_bed", "isle_barn_shelves",
                "isle_barn_scope", "isle_barn_roomtrim", "isle_barn_roomrail")


def room_windows(side):
    """The joinery of one wall's windows: frame, slim glazing bars, a deep
    inner sill, shutters outside the small ones, curtains inside the big ones."""
    s = []
    for wall, c, hw, sill, head in ROOM_WINDOWS:
        if wall != side:
            continue
        a0, a1 = c - hw, c + hw
        def q(x0, x1, y0, y1, d0, d1, mat=BEAM, rgb=None):
            s.append(on_wall(side, x0, x1, y0, y1, d0, d1, mat, rgb))
        d0, d1 = -0.13, -0.07                            # set back in the reveal
        q(a0, a0 + 0.055, sill, head, d0, d1)
        q(a1 - 0.055, a1, sill, head, d0, d1)
        q(a0, a1, sill, sill + 0.055, d0, d1)
        q(a0, a1, head - 0.055, head, d0, d1)
        panes = max(2, int(round(2 * hw / 0.5)))
        for i in range(1, panes):
            x = a0 + (a1 - a0) * i / panes
            q(x - 0.016, x + 0.016, sill, head, d0 + 0.015, d1 - 0.015)
        if head - sill > 0.8:                            # transom light on top
            t = head - 0.34
            q(a0, a1, t - 0.022, t + 0.022, d0, d1)
        q(a0 - 0.07, a1 + 0.07, sill - 0.045, sill, -0.12, 0.09, FLOOR)      # inner sill
        q(a0 - 0.07, a1 + 0.07, head, head + 0.075, -0.02, 0.035)            # lintel
        for x in (a0 - 0.065, a1 + 0.015):                                   # jambs
            q(x, x + 0.05, sill, head, -0.02, 0.025)
        small = hw < 0.5 and sill < 1.0
        if small:                                        # open shutters outside
            for x0 in (a0 - 0.40, a1 + 0.02):
                for k in range(3):
                    q(x0 + k * 0.128, x0 + k * 0.128 + 0.118, sill, head, -0.255, -0.215, PLANK)
                for y in (sill + 0.12, head - 0.17):
                    q(x0, x0 + 0.374, y, y + 0.06, -0.285, -0.255)
        if hw >= 0.6 and sill < 1.0:                     # rod and tied curtains
            y = head + 0.1
            q(a0 - 0.28, a1 + 0.28, y, y + 0.025, 0.07, 0.095, IRON)
            for x in (a0 - 0.3, a1 + 0.28):
                q(x, x + 0.035, y - 0.005, y + 0.035, 0.065, 0.1, BRASS)
            for edge, step in ((a0 - 0.24, 1), (a1 + 0.24, -1)):
                for k in range(5):
                    x = edge + step * (0.05 * k + 0.025)
                    deep = 0.05 + 0.022 * (k % 2)
                    tie = sill + 0.42
                    # full below the rod, gathered at the tie, loose to the sill
                    q(x - 0.026, x + 0.026, tie + 0.1, y, 0.03, deep, RED_CLOTH)
                    xt = edge + step * (0.026 * k + 0.02)
                    q(xt - 0.02, xt + 0.02, tie - 0.06, tie + 0.1, 0.03, deep, RED_CLOTH)
                    q(x - 0.024, x + 0.024, sill - 0.16, tie - 0.06, 0.03, deep - 0.01, RED_CLOTH)
                x = edge + step * 0.075
                q(x - 0.075, x + 0.075, sill + 0.42, sill + 0.47, 0.025, 0.1, BRASS)
    return s


def room_desk():
    """The keeper's desk under the lighthouse window, and the chair."""
    s = [rb(-2.09, -1.44, 0.69, 0.735, -0.8, 0.8, FLOOR)]
    for u in (-2.07, -1.52):
        for w in (-0.76, 0.7):
            s.append(rb(u, u + 0.06, 0.0, 0.69, w, w + 0.06, BEAM))
    s.append(rb(-2.05, -2.02, 0.45, 0.69, -0.7, 0.7, PLANK))                  # back board
    s.append(rb(-2.03, -1.48, 0.12, 0.69, 0.34, 0.7, PLANK))                  # drawers
    for y in (0.15, 0.33, 0.51):
        s.append(rb(-1.48, -1.465, y, y + 0.15, 0.36, 0.68, BEAM))
        s.append(rb(-1.465, -1.45, y + 0.06, y + 0.09, 0.49, 0.55, BRASS))
    for u in (-1.29, -0.95):                                                  # chair
        for w in (-0.2, 0.15):
            s.append(rb(u, u + 0.045, 0.0, 0.44, w, w + 0.045, BEAM))
    s.append(rb(-1.31, -0.89, 0.44, 0.48, -0.22, 0.22, FLOOR))
    s.append(rb(-1.27, -0.95, 0.48, 0.505, -0.17, 0.17, RED_CLOTH))           # cushion
    for w in (-0.2, 0.15):
        s.append(rb(-0.94, -0.89, 0.48, 1.02, w, w + 0.05, BEAM))
    for y in (0.7, 0.9):
        s.append(rb(-0.935, -0.905, y, y + 0.1, -0.15, 0.15, PLANK))
    return s


def room_desktop():
    """What lies on the desk: an open book, ink and quill, candle, spyglass."""
    top = 0.735
    s = []
    def q(u0, u1, y0, y1, w0, w1, mat):
        s.append(rb(u0, u1, top + y0, top + y1, w0, w1, mat))
    q(-1.78, -1.52, 0.0, 0.012, -0.22, 0.2, 6)                     # open book
    for w0, w1 in ((-0.205, -0.015), (-0.005, 0.185)):
        q(-1.765, -1.535, 0.012, 0.032, w0, w1, PAPER)
        for k in range(6):
            u = -1.745 + 0.034 * k
            q(u, u + 0.01, 0.032, 0.037, w0 + 0.025, w1 - 0.025, BLACK)
    q(-1.9, -1.83, 0.0, 0.07, 0.2, 0.27, BLACK)                        # inkwell
    q(-1.885, -1.845, 0.07, 0.085, 0.215, 0.255, BRASS)
    for k in range(14):                                                       # quill
        t = k / 13.0
        u, w = -1.865 + 0.05 * t, 0.235 + 0.09 * t
        q(u - 0.008, u + 0.008, 0.08 + 0.15 * t, 0.095 + 0.15 * t, w - 0.008, w + 0.008, SHEET)
    q(-1.96, -1.84, 0.0, 0.012, 0.52, 0.64, BRASS)                            # candlestick
    q(-1.92, -1.88, 0.012, 0.06, 0.56, 0.6, BRASS)
    q(-1.915, -1.885, 0.06, 0.2, 0.565, 0.595, PAPER)
    q(-1.906, -1.894, 0.2, 0.228, 0.574, 0.586, BLACK)
    for k, tone in enumerate((BOOKS[1], BOOKS[0], BOOKS[3])):                 # books
        q(-1.99 + 0.01 * k, -1.74, 0.045 * k, 0.045 * k + 0.04, -0.74, -0.5 - 0.02 * k, tone)
    q(-1.72, -1.66, 0.0, 0.06, 0.28, 0.54, BRASS)                             # spyglass
    q(-1.73, -1.65, 0.0, 0.072, 0.5, 0.56, BLACK)
    q(-1.71, -1.67, 0.01, 0.05, 0.22, 0.28, BLACK)
    q(-2.05, -1.97, 0.0, 0.055, -0.2, 0.3, PAPER)                         # rolled chart
    q(-2.053, -1.967, -0.001, 0.058, 0.02, 0.07, RED_CLOTH)
    return s


def room_bed():
    """The bed along the front wall, its head in the lighthouse corner."""
    s = []
    for u, high in ((-2.08, 0.98), (-0.09, 0.66)):
        for w in (-2.08, -1.15):
            s.append(rb(u, u + 0.09, 0.0, high, w, w + 0.09, POST))
            s.append(rb(u - 0.012, u + 0.102, high, high + 0.04, w - 0.012, w + 0.102, BEAM))
    s.append(rb(-2.05, -2.01, 0.34, 0.85, -2.0, -1.14, PLANK))
    s.append(rb(-0.06, -0.02, 0.2, 0.55, -2.0, -1.14, PLANK))
    for w in (-2.08, -1.12):
        s.append(rb(-1.99, -0.09, 0.18, 0.34, w, w + 0.05, BEAM))
    s.append(rb(-1.99, -0.09, 0.28, 0.42, -2.03, -1.12, SHEET))
    s.append(rb(-1.97, -1.6, 0.42, 0.53, -1.92, -1.22, SHEET))                  # pillow
    s.append(rb(-1.92, -1.65, 0.53, 0.555, -1.86, -1.28, SHEET))
    quilt = (RED_CLOTH, TAN, RED_CLOTH, BLUE_CLOTH)
    for k in range(10):
        u = -1.52 + 0.142 * k
        s.append(rb(u, u + 0.142, 0.42, 0.47 + 0.008 * (k % 3), -2.045, -1.095, quilt[k % 4]))
        s.append(rb(u, u + 0.142, 0.24, 0.45, -1.095, -1.07, quilt[k % 4]))
    return s


def room_shelves():
    """Back wall: a sea chest under the volcano window and a bookshelf."""
    s = [rb(-0.95, -0.15, 0.02, 0.36, 1.68, 2.07, PLANK)]
    s.append(rb(-0.97, -0.13, 0.36, 0.43, 1.66, 2.09, FLOOR))
    for u in (-0.88, -0.58, -0.27):
        s.append(rb(u, u + 0.05, 0.0, 0.435, 1.65, 2.08, IRON))
    s.append(rb(-0.59, -0.51, 0.26, 0.37, 1.64, 1.665, BRASS))
    for u in (1.12, 2.02):
        s.append(rb(u, u + 0.05, 0.0, 1.72, 1.82, 2.09, BEAM))
    rng = random.Random(11)
    for y in (0.08, 0.5, 0.92, 1.34, 1.7):
        s.append(rb(1.12, 2.07, y, y + 0.04, 1.82, 2.09, FLOOR))
        if y > 1.6:
            continue
        u = 1.19
        while u < 1.96:
            wide, high = rng.uniform(0.035, 0.065), rng.uniform(0.22, 0.34)
            if rng.random() < 0.14:                       # a gap, a jar in it
                s.append(rb(u + 0.02, u + 0.12, y + 0.04, y + 0.18, 1.9, 2.0, 20))
                s.append(rb(u + 0.04, u + 0.1, y + 0.18, y + 0.21, 1.92, 1.98, TAN))
                u += 0.15
                continue
            s.append(rb(u, min(u + wide, 2.0), y + 0.04, y + 0.04 + high, 1.88, 2.06, rng.choice(BOOKS)))
            s.append(rb(u, min(u + wide, 2.0), y + 0.09, y + 0.11, 1.872, 1.88, BRASS))
            u += wide + 0.006
    return s


def room_scope():
    """A brass telescope on three legs at the sunset window."""
    s = []
    cu, cw = 1.42, 1.2
    for du, dw in ((-0.3, -0.22), (-0.3, 0.22), (0.28, 0.0)):
        for k in range(24):
            t = k / 23.0
            u, w = cu + du * (1 - t), cw + dw * (1 - t)
            s.append(rb(u - 0.022, u + 0.022, 1.18 * t, 1.18 * t + 0.06, w - 0.022, w + 0.022, BEAM))
    s.append(rb(cu - 0.05, cu + 0.05, 1.18, 1.27, cw - 0.05, cw + 0.05, IRON))
    for k in range(30):                                    # the tube, tipped up a little
        t = k / 29.0
        u, y = cu - 0.34 + 0.8 * t, 1.29 + 0.1 * t
        r = 0.035 + 0.022 * t
        ring = k in (0, 1, 13, 27, 28, 29)
        s.append(rb(u - 0.016, u + 0.016, y - r, y + r, cw - r, cw + r,
                    BLACK if ring else BRASS))
    return s


def room_trim():
    """A framed sea chart between the front windows and the rafters overhead."""
    s = [on_wall("front", -0.42, 0.42, 1.08, 1.68, 0.0, 0.025, BEAM),
         on_wall("front", -0.37, 0.37, 1.13, 1.63, 0.025, 0.035, PAPER)]
    rng = random.Random(7)
    x, y = -0.16, 1.4
    for _ in range(60):                                    # a coastline on the chart
        x += rng.uniform(-0.035, 0.04)
        y += rng.uniform(-0.03, 0.03)
        x, y = max(-0.3, min(0.3, x)), max(1.2, min(1.56, y))
        s.append(on_wall("front", x, x + 0.022, y, y + 0.018, 0.035, 0.043, BLACK))
    s.append(on_wall("front", 0.17, 0.2, 1.3, 1.33, 0.035, 0.046, RED_CLOTH))
    inner = ROOM_HALF - 0.2
    eaves, peak = ROOM_EAVES - 0.02, ROOM_PEAK - 0.02
    slope = (ROOM_PEAK - ROOM_EAVES) / ROOM_HALF
    for w in (-1.6, -0.55, 0.45, 1.55):
        for side in (-1, 1):
            a = (RIDGE_X + side * inner, eaves + slope * 0.2 - 0.09)
            b = (RIDGE_X, peak - 0.09)
            a, b = (a, b) if side < 0 else (b, a)
            s.append(slab(a, b, 0.09, ROOM_Z + w - 0.045, ROOM_Z + w + 0.045, BEAM))
    return s


def upper_stair():
    """The flight from the gallery to the upper room: drawn boards, and the
    hidden filling the player stands on (as stair_flight)."""
    solids, fill = [], []
    for i in range(1, UP_STEPS + 1):
        z1 = UP_Z - (i - 1) * UP_TREAD
        z0 = z1 - UP_TREAD
        top = GALLERY + i * UP_RISE
        solids.append(box(UP_X0 + 0.04, UP_X1 - 0.04, top - UP_RISE, top - 0.065,
                          z1 - 0.045, z1 - 0.012, WARM_H))          # riser
        solids.append(box(UP_X0, UP_X1, top - 0.065, top, z0, z1 + 0.035, FLOOR))
        fill.append(box(UP_X0 + 0.05, UP_X1 - 0.05, max(GALLERY, top - 0.25), top - 0.015,
                        z0, z1 - 0.05, WARM_H))
    slope = UP_RISE / UP_TREAD
    za, zb = UP_TOP + 0.05, UP_Z - 0.15
    mid = lambda z: GALLERY + (UP_Z - z) * slope - 0.1
    for x in (UP_X0, UP_X1):
        solids.append(bar((x, mid(zb), zb), (x, mid(za), za), 0.08, 0.26, BEAM))
    return solids, fill


def room_rails():
    """The rail round the stairwell upstairs, open where the stair arrives."""
    g = ROOM_FLOOR
    s = []
    x, z0, z1 = UP_X0 - 0.06, UP_TOP + 0.6, UP_OPEN
    s.append(box(x - 0.05, x + 0.05, g + 0.9, g + 0.98, z0, z1 + 0.05, BEAM))
    z = z0 + 0.05
    while z < z1:
        s.append(box(x - 0.035, x + 0.035, g, g + 0.9, z - 0.035, z + 0.035, POST))
        z += 0.27
    s.append(box(UP_X0 - 0.1, UP_X1 + 0.05, g + 0.9, g + 0.98, z1 + 0.02, z1 + 0.12, BEAM))
    x = UP_X0 + 0.15
    while x < UP_X1:
        s.append(box(x - 0.035, x + 0.035, g, g + 0.9, z1 + 0.035, z1 + 0.105, POST))
        x += 0.27
    return s


def rafters():
    """The rafters seen from the gallery: boards, up to the upper room's floor.
    (The front right one would cross the second stair.)"""
    x = RIDGE_X - (RIDGE_X - ((ROOM_FLOOR - 0.4 - ROOF_Y0) / ROOF_SLOPE + ROOF_X0))
    left, right = LEFT + 0.2, RIGHT - 0.2
    a = (left, roof_under(left))
    b = (x, roof_under(x))
    c = (2 * RIDGE_X - x, roof_under(x))
    d = (right, roof_under(right))
    return [slab(a, b, 0.18, 2.4, 2.56, BEAM), slab(a, b, 0.18, 4.4, 4.56, BEAM),
            slab(c, d, 0.18, 4.4, 4.56, BEAM)]


def forecourt(scenery):
    """The gravel before the door: a skin on the ground, so that no tufts hide
    the threshold and the stone foot. Wider and ragged towards the front."""
    rng = random.Random(31)
    spots = []
    for i in range(index(ORIGIN_X - 4.4), index(ORIGIN_X + 3.4)):
        X = ORIGIN_X - (world(i) + 0.05)
        reach = 0.45 if X < -0.6 else 1.9 + 0.35 * math.sin(X * 2.3)
        for k in range(index(ORIGIN_Z - reach - 0.4), index(ORIGIN_Z - 0.1)):
            Z = world(k) + 0.05 - ORIGIN_Z
            if -Z < reach + rng.uniform(-0.25, 0.25):
                spots.append((i, k))
    xs, zs = [world(i) for i, _ in spots], [world(k) for _, k in spots]
    ground = ground_heights(scenery, min(xs), max(xs), min(zs), max(zs), 0.4)
    cells = {}
    top = index(FLOOR_Y + YARD)
    for i, k in spots:
        j = index(ground(world(i) + 0.05, world(k) + 0.05)) - 1
        for jj in range(min(j, top - 1), max(j + 1, top)):
            cells[(i, jj, k)] = cell(GRAVEL, (i, jj, k))
    return cells


def build_barn():
    v = Voxels()
    shell(v)
    ground_floor(v)
    front(v)
    stair(v)
    upper(v)
    upper_room(v)
    return v.cells


# ----------------------------------------------------------------- micro solids --
def box(X0, X1, Y0, Y1, Z0, Z1, mat, rgb=None):
    """A box in barn axes: eight corners, bit 0 = x, bit 1 = y, bit 2 = z."""
    pts = [(X1 if n & 1 else X0, Y1 if n & 2 else Y0, Z1 if n & 4 else Z0) for n in range(8)]
    return (pts, mat, rgb)


def slab(a, b, thick, Z0, Z1, mat, lift=0.0):
    """A board running in the front plane from a=(X, Y) to b, `thick` across."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    n = math.hypot(dx, dy)
    nx, ny = -dy / n, dx / n                      # towards the upper side
    pts = []
    for k in range(8):
        p = b if k & 1 else a
        off = lift + (thick if k & 2 else 0.0)
        pts.append((p[0] + nx * off, p[1] + ny * off, Z1 if k & 4 else Z0))
    return (pts, mat, None)


def bar(a, b, w, h, mat):
    """A square rail from a to b, running up in Y and in Z at one X."""
    pts = []
    for k in range(8):
        p = b if k & 4 else a
        pts.append((p[0] + (w / 2 if k & 1 else -w / 2), p[1] + (h / 2 if k & 2 else -h / 2), p[2]))
    return (pts, mat, None)


def stone(X0, X1, Y0, Y1, Z0, Z1, rng, rough=0.035, mat=RUBBLE):
    pts, m, _ = box(X0, X1, Y0, Y1, Z0, Z1, mat)
    return ([tuple(c + rng.uniform(-rough, rough) for c in p) for p in pts], m, None)


FACES = ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5))


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def planes(pts):
    """Outward planes (normal, offset) of a convex eight-corner solid."""
    mid = tuple(sum(p[i] for p in pts) / 8 for i in range(3))
    out = []
    for f in FACES:
        a, b, c, d = (pts[i] for i in f)
        n = cross(sub(c, a), sub(d, b))
        length = math.sqrt(dot(n, n))
        if length < 1e-12:
            continue
        n = tuple(v / length for v in n)
        centre = tuple((a[i] + b[i] + c[i] + d[i]) / 4 for i in range(3))
        if dot(n, sub(centre, mid)) < 0:
            n = tuple(-v for v in n)
        out.append((n, dot(n, centre)))
    return out


def mesh_triangles(pts, shrink=0.0015):
    """Outward triangles of a solid, drawn in a hair so that every corner lies
    inside its own voxels and takes its own material."""
    mid = tuple(sum(p[i] for p in pts) / 8 for i in range(3))
    inner = []
    for p in pts:
        d = sub(mid, p)
        inner.append(tuple(p[i] + (shrink * (1 if d[i] > 0 else -1)) for i in range(3)))
    tris = []
    for f in FACES:
        a, b, c, d = (inner[i] for i in f)
        n = cross(sub(c, a), sub(d, b))
        centre = tuple((a[i] + b[i] + c[i] + d[i]) / 4 for i in range(3))
        if dot(n, sub(centre, mid)) < 0:
            b, d = d, b
        tris.append((a, b, c))
        tris.append((a, c, d))
    return tris


def voxelise(solids, origin, voxel):
    """Cells of the solids on the object's own lattice; a thin part still gets
    the cells it passes through."""
    cells = {}
    for pts, mat, rgb in solids:
        faces = planes(pts)
        lo = [int(math.floor((min(p[a] for p in pts) - origin[a]) / voxel)) for a in range(3)]
        hi = [int(math.ceil((max(p[a] for p in pts) - origin[a]) / voxel)) for a in range(3)]
        for i in range(max(0, lo[0]), hi[0]):
            for j in range(max(0, lo[1]), hi[1]):
                for k in range(max(0, lo[2]), hi[2]):
                    p = (origin[0] + (i + 0.5) * voxel, origin[1] + (j + 0.5) * voxel,
                         origin[2] + (k + 0.5) * voxel)
                    if all(dot(n, p) - off <= voxel * 0.35 for n, off in faces):
                        cells[(i, j, k)] = (mat, rgb or TONE.get(mat, (128, 128, 128)))
    return cells


def in_world(solids):
    return [([to_world(*p) for p in pts], mat, rgb) for pts, mat, rgb in solids]


def write_micro(scenery, name, solids, voxel, mesh=True, fill=()):
    """micro/NAME.vxw (and NAME.stl): returns its world.json entry. `fill` is
    solid for collision and shading but is not drawn."""
    solids = in_world(solids)
    fill = in_world(fill)
    origin = tuple(min(p[a] for pts, _, _ in solids for p in pts) + (0.0015 if mesh else 0.0)
                   for a in range(3))
    cells = voxelise(fill + solids, origin, voxel)
    cells.setdefault((0, 0, 0), (solids[0][1], TONE.get(solids[0][1], (128, 128, 128))))
    with tempfile.NamedTemporaryFile("w", suffix=".cells", delete=False) as fh:
        for (i, j, k), (mat, rgb) in sorted(cells.items()):
            j_ = jitter((i, j, k))
            fh.write("%d %d %d %d %d %d %d\n" % (i, j, k, mat, *(max(0, min(255, c + j_)) for c in rgb)))
        path = fh.name
    p = subprocess.run([os.path.join(ROOT, "build", "vf_microvox"), "--cells", path,
                        "--voxel", str(voxel), "--out", name], capture_output=True, text=True,
                       cwd=ROOT, env=dict(os.environ, VF_SCENERY=scenery))
    os.unlink(path)
    if p.returncode:
        raise SystemExit("micro %s failed:\n%s" % (name, (p.stdout + p.stderr)[-1500:]))
    entry = {"file": "micro/%s.vxw" % name, "role": "micro", "name": name,
             "pos": [round(v, 4) for v in origin], "rot": 0.0, "rotX": 0.0, "rotZ": 0.0,
             "enabled": True}
    count = 0
    if mesh:
        tris = [t for pts, _, _ in solids for t in mesh_triangles(pts)]
        count = len(tris)
        with open(os.path.join(scenery, "micro", name + ".stl"), "wb") as fh:
            fh.write(b"\0" * 80 + struct.pack("<I", len(tris)))
            for a, b, c in tris:
                fh.write(struct.pack("<12fH", 0, 0, 0, *a, *b, *c, 0))
        entry["meshSource"] = "micro/%s.stl" % name
        entry["meshUp"] = "y"
    size = [max(k[a] for k in cells) + 1 for a in range(3)]
    print("micro %-18s %7d cells  %s  %5d triangles" % (name, len(cells), size, count))
    return entry


def stair_flight():
    """Treads, risers and the string of the stair, and the hidden filling that
    the player stands on (collision is sampled every 10 cm, thinner boards
    would let a foot through). The last step is the landing itself."""
    solids, fill = [], []
    for i in range(1, STEPS + 1):
        z0 = STAIR_Z + (i - 1) * TREAD
        top = i * RISE
        x1 = STAIR_X1 + (0.2 if i <= 2 else 0.0)      # the two broad bottom steps
        # riser, with a shadow gap under the nosing above it
        solids.append(box(STAIR_X0, x1 - 0.03, top - RISE, top - 0.07, z0 + 0.012, z0 + 0.045, WARM_H))
        if i == STEPS:
            break
        solids.append(box(STAIR_X0, x1, top - 0.065, top, z0 - 0.035, z0 + TREAD, FLOOR))
        fill.append(box(STAIR_X0 + 0.01, x1 - 0.05, max(0.0, top - 0.2), top - 0.015,
                        z0 + 0.05, z0 + TREAD, WARM_H))
        if i <= 3:                                    # closed down to the floor
            solids.append(box(x1 - 0.07, x1 - 0.03, 0.0, top - 0.065, z0 + 0.045, z0 + TREAD, WARM_H))
            fill.append(box(STAIR_X0 + 0.01, x1 - 0.08, 0.0, top - 0.02, z0 + 0.05, z0 + TREAD, WARM_H))
    # the string along the open side, above the closed foot
    slope = RISE / TREAD
    za, zb = STAIR_Z + 3 * TREAD - 0.05, STAIR_Z + (STEPS - 1) * TREAD
    mid = lambda z: (z - STAIR_Z) * slope - 0.08
    solids.append(bar((STAIR_X1 + 0.02, mid(za), za), (STAIR_X1 + 0.02, mid(zb), zb), 0.08, 0.26, BEAM))
    return solids, fill


def balusters():
    """The stair's hand rails and balusters."""
    s = []
    slope = RISE / TREAD
    z0, z1 = STAIR_Z + 0.3, 3.45
    rail = lambda z: 2.18 + (z - z0) * slope
    s.append(bar((0.75, rail(z0), z0), (0.75, rail(z1), z1), 0.1, 0.11, BEAM))
    s.append(bar((0.75, rail(z0) - 0.78, z0), (0.75, rail(z1) - 0.78, z1), 0.07, 0.09, POST))
    z = z0 + 0.1
    while z < z1 - 0.05:
        s.append(box(0.72, 0.78, rail(z) - 0.8, rail(z) - 0.04, z - 0.03, z + 0.03, POST))
        z += 0.22
    # upper run of the rail, on to the back landing
    z2 = STAIR_Z + (STEPS - 3) * TREAD   # the landing stays open to the gallery
    s.append(bar((0.75, rail(z1), z1), (0.75, rail(z2), z2), 0.1, 0.11, BEAM))
    z = z1 + 0.1
    while z < z2:
        base = math.floor((z - STAIR_Z) / TREAD + 1) * RISE
        s.append(box(0.72, 0.78, base, rail(z) - 0.04, z - 0.03, z + 0.03, POST))
        z += 0.3
    # newel and tall post caps
    for x0, x1, y, zc in ((0.58, 0.82, 2.18, STAIR_Z + 0.1), (1.18, 1.42, 4.0, 2.5)):
        s.append(box(x0, x1, y, y + 0.04, zc - 0.12, zc + 0.12, BEAM))
    return s


def gallery_rails():
    """Rails along the gallery and the back landing."""
    s = []
    g = GALLERY
    s.append(box(1.4, RIGHT - 0.2, g + 0.9, g + 1.0, 2.42, 2.54, BEAM))
    s.append(box(1.4, RIGHT - 0.2, g + 0.1, g + 0.16, 2.45, 2.51, POST))
    x = 1.58
    while x < RIGHT - 0.25:
        s.append(box(x - 0.035, x + 0.035, g, g + 0.9, 2.445, 2.515, POST))
        x += 0.27
    # the landing's back rail, seen past the stair
    s.append(box(-0.9, 0.9, g + 0.9, g + 0.98, BACK - 0.28, BACK - 0.22, BEAM))
    x = -0.72
    while x < 0.9:
        s.append(box(x - 0.03, x + 0.03, g, g + 0.9, BACK - 0.27, BACK - 0.23, POST))
        x += 0.25
    return s


def loft_rail():
    """The rail of the loft over the store and the sloping boards below it."""
    s = [box(-0.96, -0.86, 3.84, 3.94, 0.35, 2.4, BEAM),
         box(-0.94, -0.88, 3.0, 3.06, 0.35, 2.4, BEAM)]
    z = 0.5
    while z < 2.35:
        s.append(box(-0.945, -0.875, 3.0, 3.86, z - 0.035, z + 0.035, POST))
        z += 0.23
    # sloping boards on the wall, falling towards the back
    for n in range(4):
        up = 2.92 - n * 0.24
        pts = []
        for k in range(8):
            z_, y_ = (2.4, up - 1.05) if k & 4 else (0.35, up)
            pts.append((-0.86 if k & 1 else -0.9, y_ + (0.21 if k & 2 else 0.0), z_))
        s.append((pts, WARM_H if n else BEAM, None))
    return s


def eaves():
    """Bargeboards, shingle edge, boards under the overhang and purlin ends."""
    s = []
    for side in (1, -1):
        x_end = ROOF_LEFT if side > 0 else ROOF_RIGHT
        a = (x_end, roof_under(x_end))
        b = (RIDGE_X, roof_under(RIDGE_X))
        if side < 0:
            a, b = b, a
        s.append(slab(a, b, 0.2, -0.56, -0.44, BEAM))
        s.append(slab(a, b, 0.07, -0.6, -0.5, POST, lift=0.215))
        s.append(slab(a, b, 0.015, -0.565, -0.43, DARK, lift=0.2))
        # the inner trim board against the wall
        s.append(slab(a, b, 0.11, -0.06, 0.0, BEAM, lift=-0.02))
        length = math.dist(a, b)
        ux, uy = (b[0] - a[0]) / length, (b[1] - a[1]) / length
        rng = random.Random(17 + side)
        at = 0.0
        while at < length - 0.05:                   # boards under the overhang
            w = min(0.2, length - at)
            p0 = (a[0] + ux * at, a[1] + uy * at)
            p1 = (a[0] + ux * (at + w - 0.018), a[1] + uy * (at + w - 0.018))
            s.append(slab(p0, p1, 0.05, -0.46, 0.0, WARM_H, lift=0.07 + rng.uniform(0, 0.012)))
            s.append(slab(p1, (a[0] + ux * (at + w), a[1] + uy * (at + w)), 0.03, -0.45, 0.0,
                          DARK, lift=0.12))
            at += w
        at = 0.0
        while at < length:                          # shingle ends along the verge
            p0 = (a[0] + ux * at, a[1] + uy * at)
            p1 = (a[0] + ux * (at + 0.24), a[1] + uy * (at + 0.24))
            tip = rng.uniform(-0.015, 0.015)
            lo = (p0[0], p0[1] + (0.0 if side > 0 else 0.05) + tip)
            hi = (p1[0], p1[1] + (0.05 if side > 0 else 0.0) + tip)
            s.append(slab(lo, hi, 0.05, -0.63 + rng.uniform(-0.02, 0.02), -0.2, SHINGLE, lift=0.29))
            at += 0.19
    # purlin ends carrying the overhang, and the peg at the eave's tip
    for x in (-3.35,):
        y = roof_under(x) - 0.42
        s.append(box(x - 0.13, x + 0.13, y - 0.14, y + 0.1, -0.46, 0.0, POST))
    s.append(box(-4.42, -4.18, ROOF_Y0 - 0.2, ROOF_Y0 - 0.08, -0.56, -0.46, DARK))
    return s


def stones():
    """The rubble foot, the stones before the door and pebbles on the path."""
    rng = random.Random(11)
    s = []
    for y0, y1, z0 in ((-0.22, -0.02, -0.2), (0.0, 0.19, -0.16)):
        x = -3.24
        while x < -0.55:
            w = min(rng.uniform(0.24, 0.55), -0.5 - x)
            s.append(stone(x, x + w - 0.03, y0, y1 - 0.01, z0 + rng.uniform(-0.03, 0.02), -0.06, rng))
            x += w
    s.append(box(-3.22, -0.52, 0.21, 0.39, -0.15, -0.09, BEAM))   # the sill's face
    s.append(box(-0.52, 3.22, -0.09, -0.005, -0.19, -0.1, BEAM))  # the threshold's edge
    for _ in range(190):
        x, z = rng.uniform(-1.2, 3.9), -0.2 - abs(rng.gauss(0.0, 0.55))
        r = rng.uniform(0.02, 0.07)
        s.append(stone(x - r, x + r, -0.2, -0.17 + r * 0.5, z - r, z + r * 0.8, rng, r * 0.45))
    return s


def fence(x0, x1, z, ground, posts):
    s = []
    for n in range(posts):
        x = x0 + (x1 - x0) * n / (posts - 1)
        s.append(box(x - 0.06, x + 0.06, ground - 0.2, ground + 1.0, z - 0.06, z + 0.06, POST))
    for y in (0.42, 0.78):
        s.append(box(x0, x1, ground + y, ground + y + 0.09, z - 0.025, z + 0.025, BEAM))
    return s


def cabinet():
    """The chest of drawers with its vase of flowers and a small pot."""
    wood, dark, brass = (118, 72, 38), (62, 36, 18), (150, 112, 54)
    s = [box(0.34, 1.08, 0.1, 0.72, 3.5, 3.86, PAINT, wood),
         box(0.3, 1.12, 0.72, 0.78, 3.46, 3.9, PAINT, (136, 86, 46))]
    for x in (0.34, 1.0):
        for z in (3.5, 3.78):
            s.append(box(x, x + 0.08, 0.0, 0.1, z, z + 0.08, PAINT, dark))
    for y0, y1 in ((0.54, 0.69),):
        for x0, x1 in ((0.38, 0.69), (0.73, 1.04)):
            s.append(box(x0, x1, y0, y1, 3.485, 3.5, PAINT, (130, 82, 44)))
            s.append(box((x0 + x1) / 2 - 0.03, (x0 + x1) / 2 + 0.03, 0.6, 0.63, 3.47, 3.49, PAINT, brass))
    for x0, x1 in ((0.38, 0.7), (0.72, 1.04)):
        s.append(box(x0, x1, 0.15, 0.5, 3.49, 3.5, PAINT, (104, 62, 32)))
        s.append(box(x1 - 0.06 if x0 < 0.5 else x0 + 0.03, x1 - 0.03 if x0 < 0.5 else x0 + 0.06,
                     0.31, 0.37, 3.47, 3.49, PAINT, brass))
    for y, r in ((0.78, 0.07), (0.82, 0.11), (0.88, 0.12), (0.94, 0.09)):     # vase
        s.append(box(0.78 - r, 0.78 + r, y, y + 0.06, 3.66 - r, 3.66 + r, PAINT, (84, 88, 92)))
    rng = random.Random(3)
    for _ in range(46):                                                  # leaves
        x, y, z = rng.gauss(0.78, 0.1), rng.gauss(1.04, 0.05), rng.gauss(3.66, 0.07)
        s.append(box(x - 0.035, x + 0.035, y - 0.02, y + 0.02, z - 0.03, z + 0.03, PAINT, (66, 96, 42)))
    for _ in range(30):                                                  # blooms
        x, y, z = rng.gauss(0.78, 0.1), rng.gauss(1.11, 0.05), rng.gauss(3.62, 0.06)
        tone = rng.choice(((206, 128, 138), (224, 164, 170), (176, 92, 112), (236, 204, 196)))
        s.append(box(x - 0.028, x + 0.028, y - 0.025, y + 0.025, z - 0.028, z + 0.028, PAINT, tone))
    s.append(box(0.42, 0.52, 0.78, 0.88, 3.58, 3.68, PAINT, (140, 108, 76)))
    for _ in range(16):
        x, y, z = rng.gauss(0.47, 0.035), rng.gauss(0.94, 0.03), rng.gauss(3.63, 0.03)
        s.append(box(x - 0.018, x + 0.018, y - 0.015, y + 0.015, z - 0.018, z + 0.018, PAINT,
                     rng.choice(((84, 112, 50), (214, 150, 150)))))
    return s


def chain():
    X, Y, Z = HALL_LAMP
    return [box(X - 0.012, X + 0.012, Y + 0.18, GALLERY - 0.1, Z - 0.012, Z + 0.012, PAINT, (36, 32, 28))]


def lantern(lit, bracket):
    """The reference's lantern: a glazed iron cage under a pitched cap, hung
    from a wall bracket (plate at +Z) or from its ring. Origin: the middle of
    the cage's floor, on the wall bracket's side 0.34 m in front of the wall."""
    iron, edge = (34, 30, 27), (58, 50, 42)
    s = []

    def part(x0, x1, y0, y1, z0, z1, mat=PAINT, rgb=iron):
        s.append(box(x0, x1, y0, y1, z0, z1, mat, rgb))

    part(-0.13, 0.13, 0.0, 0.03, -0.13, 0.13)                      # floor
    part(-0.05, 0.05, -0.05, 0.0, -0.05, 0.05, rgb=edge)            # drop
    for x in (-0.125, 0.1):
        for z in (-0.125, 0.1):
            part(x, x + 0.025, 0.03, 0.34, z, z + 0.025)            # corner bars
    for x in (-0.008, 0.113, -0.125):
        part(x, x + 0.012, 0.03, 0.34, -0.125, -0.113)              # glazing bar
    part(-0.135, 0.135, 0.33, 0.36, -0.135, 0.135, rgb=edge)        # eaves
    for i in range(6):                                              # cap
        h = 0.19 - 0.026 * i
        part(-h, h, 0.36 + 0.022 * i, 0.384 + 0.022 * i, -h, h, rgb=iron if i % 2 else edge)
    part(-0.035, 0.035, 0.49, 0.54, -0.035, 0.035)                  # finial
    part(-0.012, 0.012, 0.54, 0.62, -0.012, 0.012, rgb=edge)        # ring
    part(-0.025, 0.025, 0.03, 0.11, -0.025, 0.025, PAINT, (222, 204, 168))   # candle
    if lit:
        part(-0.035, 0.035, 0.11, 0.2, -0.035, 0.035, FLAME, TONE[FLAME])
        part(-0.018, 0.018, 0.2, 0.25, -0.018, 0.018, FLAME, TONE[FLAME])
    if bracket:
        part(-0.05, 0.05, 0.2, 0.78, 0.315, 0.345)                  # wall plate
        part(-0.015, 0.015, 0.66, 0.7, -0.03, 0.33)                 # arm
        part(-0.012, 0.012, 0.62, 0.66, -0.012, 0.012)
        for i in range(10):                                         # brace
            t = i / 9.0
            part(-0.01, 0.01, 0.38 + 0.27 * t, 0.42 + 0.27 * t, 0.31 - 0.25 * t, 0.34 - 0.25 * t,
                 rgb=edge)
    return s


def write_lantern(scenery, name, mid, bracket, size):
    """A lantern at (X, floor of the cage, Z) in barn axes, `size` times the
    one drawn in lantern(), lit and dark. Against a wall Z is the wall."""
    X, Y, Z = mid
    if bracket:
        Z -= 0.345 * size
    entries = []
    for suffix, lit in (("", True), ("_off", False)):
        solids = [([(X + p[0] * size, Y + p[1] * size, Z + p[2] * size) for p in pts], m, rgb)
                  for pts, m, rgb in lantern(lit, bracket)]
        entries.append(write_micro(scenery, name + suffix, solids, 0.009 * max(size, 0.7), mesh=False))
    entry = dict(entries[0], name=name.replace("isle_barn_lantern", "isle_lamp"))
    return entry


def door_leaf(X0, X1, Y1, Z, out, hinge_left):
    """A plank door from X0 to X1 and up to Y1 with braces and iron straps on
    its outer side. `Z` is the outer face, `out` the direction it faces. At
    least 12 cm thick: the player's collision is sampled every 10 cm."""
    z = lambda a, b: tuple(sorted((Z - out * a, Z - out * b)))
    s = []

    def part(x0, x1, y0, y1, a, b, mat):
        s.append(box(x0, x1, y0, y1, *z(a, b), mat))

    boards = max(3, int(round((X1 - X0) / 0.27)))
    w = (X1 - X0) / boards
    for n in range(boards):
        part(X0 + n * w, X0 + (n + 1) * w - 0.012, 0.02, Y1, 0.02, 0.12, PLANK)
        part(X0 + (n + 1) * w - 0.012, X0 + (n + 1) * w, 0.02, Y1, 0.05, 0.09, DARK)
    for y in (0.25, Y1 / 2, Y1 - 0.4):
        part(X0 + 0.03, X1 - 0.03, y, y + 0.17, 0.0, 0.02, BEAM)
        a, b = (X0, X0 + 0.5) if hinge_left else (X1 - 0.5, X1)
        part(a, b, y + 0.06, y + 0.11, -0.012, 0.0, IRON)
    hx = X1 - 0.16 if hinge_left else X0 + 0.1
    part(hx, hx + 0.06, 1.05, 1.3, -0.05, 0.0, IRON)
    return s


def doors(scenery):
    """The two front leaves and the back door, shut at the start; the game (or
    O in the editor) swings them outwards about their hinges."""
    out = []
    for name, group, X0, X1, Y1, Z, face, left, degrees in (
            ("isle_barn_door_left", "barn_front", 0.01, 1.39, 3.56, -0.12, -1, True, -100),
            ("isle_barn_door_right", "barn_front", 1.41, 2.79, 3.56, -0.12, -1, False, 100),
            ("isle_barn_door_back", "barn_back", 1.41, 2.39, 1.98, BACK, 1, True, 100)):
        entry = write_micro(scenery, name, door_leaf(X0, X1, Y1, Z, face, left), 0.025)
        x, _, z = to_world(X0 if left else X1, 0.0, Z)
        entry["behaviour"] = "hinge %s %.3f %.3f %d 1.4" % (group, x, z, degrees)
        out.append(entry)
    return out


# -------------------------------------------------------------------- the tree --
def bushes():
    """Green behind the back door and left of the barn: leaf clumps on stems."""
    rng = random.Random(41)
    cells = {}

    def clump(X, Y, Z, rx, ry):
        base = rng.choice(((74, 122, 44), (96, 142, 54), (120, 160, 62), (62, 104, 40)))
        c = to_world(X, Y, Z)
        for dx in range(-8, 9):
            for dy in range(-7, 8):
                for dz in range(-8, 9):
                    q = (dx * 0.1 / rx) ** 2 + (dy * 0.1 / ry) ** 2 + (dz * 0.1 / rx) ** 2
                    if q <= 1 and rng.random() < 0.6:
                        k = tuple(index(c[a] + (dx, dy, dz)[a] * 0.1) for a in range(3))
                        cells[k] = cell(LEAF, k, base)

    for _ in range(46):                      # behind the back door, past the fence
        clump(rng.uniform(-1.0, 6.0), rng.uniform(0.2, 2.6), rng.uniform(9.2, 11.5),
              rng.uniform(0.35, 0.7), rng.uniform(0.3, 0.55))
    for _ in range(60):                      # the crown left of the barn
        d = [rng.uniform(-1, 1) for _ in range(3)]
        clump(-6.2 + d[0] * 1.9, 3.3 + d[1] * 2.4, 3.2 + d[2] * 1.6,
              rng.uniform(0.25, 0.45), rng.uniform(0.2, 0.35))
    for X, Z, top in ((-6.2, 3.2, 3.0), (2.0, 10.4, 1.6)):
        for j in range(int((top + 0.7) / 0.1)):
            for a in (0.0, 0.1):
                for b in (0.0, 0.1):
                    p = to_world(X + a, j * 0.1 - 0.6, Z + b)
                    k = tuple(index(v) for v in p)
                    c = cell(6, k, (96, 70, 46))
                    c[6] = 17
                    cells[k] = c
    return cells


def tree(clumps_out=None):
    """A broad crown above and south-west of the front, high enough to stay out
    of the picture: the low sun from there breaks into flecks on the wall.
    tools/isle_trees.py dresses it in leaf cards; it asks for the leaf clumps
    as (centre, radius)."""
    rng = random.Random(23)
    cells = {}

    def put(p, mat, rgb, tex=0):
        k = tuple(index(v) for v in p)
        c = cell(mat, k, rgb)
        c[6] = tex
        cells[k] = c

    def limb(a, b, r0, r1):
        n = int(math.dist(a, b) / 0.07) + 1
        for s in range(n + 1):
            t = s / n
            c = [a[i] + (b[i] - a[i]) * t for i in range(3)]
            r = r0 + (r1 - r0) * t
            m = int(r / 0.1) + 1
            for dx in range(-m, m + 1):
                for dy in range(-m, m + 1):
                    for dz in range(-m, m + 1):
                        if math.hypot(dx, dy, dz) * 0.1 <= r:
                            put((c[0] + dx * 0.1, c[1] + dy * 0.1, c[2] + dz * 0.1), 6, (96, 70, 46), 17)

    crown, radii = (-12.4, 10.2, -9.6), (3.3, 1.5, 2.7)
    foot, fork = (-13.0, 1.9, -10.5), (-12.9, 7.2, -10.2)
    limb(foot, fork, 0.24, 0.17)
    clumps = []
    while len(clumps) < 70:
        d = [rng.uniform(-1, 1) for _ in range(3)]
        if sum(v * v for v in d) <= 1:
            clumps.append(tuple(crown[i] + d[i] * radii[i] for i in range(3)))
    for end in clumps[:14]:
        limb(fork, end, 0.09, 0.04)
    for c in clumps:
        rx, ry = rng.uniform(0.2, 0.34), rng.uniform(0.12, 0.2)
        base = rng.choice(((66, 112, 44), (84, 132, 52), (104, 148, 58), (56, 96, 38)))
        if clumps_out is not None:
            clumps_out.append((c, rx))
        for dx in range(-4, 5):
            for dy in range(-3, 4):
                for dz in range(-4, 5):
                    q = (dx * 0.1 / rx) ** 2 + (dy * 0.1 / ry) ** 2 + (dz * 0.1 / rx) ** 2
                    if q <= 1 and rng.random() < 0.5:
                        put((c[0] + dx * 0.1, c[1] + dy * 0.1, c[2] + dz * 0.1), LEAF, base)
    return cells


# ------------------------------------------------------------------ the cottage --
def ground_heights(scenery, x0, x1, z0, z1, step=0.5):
    """Terrain height on a grid, asked from the scenery's own terrain."""
    spots = [(x0 + i * step, z0 + k * step)
             for i in range(int((x1 - x0) / step) + 2) for k in range(int((z1 - z0) / step) + 2)]
    requests = "".join(json.dumps({"jsonrpc": "2.0", "id": n, "method": "tools/call", "params": {
        "name": "ground", "arguments": {"x": x, "z": z}}}) + "\n" for n, (x, z) in enumerate(spots))
    p = subprocess.run([os.path.join(ROOT, "build", "vf_mcp")], input=requests, cwd=ROOT,
                       capture_output=True, text=True, timeout=600,
                       env=dict(os.environ, VF_SCENERY=scenery))
    found = {}
    for line in p.stdout.splitlines():
        if not line.startswith("{"):
            continue
        reply = json.loads(line)
        text = reply.get("result", {}).get("content", [{}])[0].get("text", "")
        match = re.match(r"terrain (-?[0-9.]+) m", text)
        if match:
            found[spots[reply["id"]]] = float(match.group(1))
    if len(found) < len(spots):
        raise SystemExit("could not read the terrain height: " + p.stdout[:400])
    return lambda x, z: found[min(found, key=lambda s: (s[0] - x) ** 2 + (s[1] - z) ** 2)]


def move_cottage(scenery):
    """Cottage, furniture and stone terrace 4.5 m west; the terrace reaches down
    to the lower ground there. Returns False when it already stands there."""
    house = to_cells(read_layer(os.path.join(scenery, "isle_house.vxw")))
    if world(min(k[0] for k in house)) < -17.0:
        return False
    inner = to_cells(read_layer(os.path.join(scenery, "isle_interiors.vxw")))
    floor_y = world(min(k[1] for k in house))
    f = frame_of(house, floor_y)
    shift = int(round(COTTAGE_SHIFT / 0.1))

    def around(k, margin):
        u, v = f.local(world(k[0]), world(k[2]))
        return abs(u) < f.half_u + margin and abs(v) < f.half_v + margin

    # indoors only what is inside the house's walls; below its floor the whole
    # terrace. The rest of the layer was the old barn's.
    keep = {k: c for k, c in inner.items()
            if around(k, 0.35 if world(k[1]) > floor_y + 0.15 else 1.25)}
    for k, c in keep.items():                  # boards only indoors
        if c[0] == 42 and not around(k, -0.15):
            keep[k] = [39, 118, 110, 86, 0, 240, 0]
    moved = {(k[0] + shift, k[1], k[2]): c for k, c in keep.items()}
    new_house = {(k[0] + shift, k[1], k[2]): c for k, c in house.items()}
    # the terrace down to the ground
    low = {}
    for k in moved:
        if world(k[1]) <= floor_y + 0.15:
            col = (k[0], k[2])
            if col not in low or k[1] < low[col][0]:
                low[col] = (k[1], moved[k])
    xs, zs = [world(k[0]) for k in low], [world(k[1]) for k in low]
    ground = ground_heights(scenery, min(xs), max(xs), min(zs), max(zs))
    for (i, kz), (j, c) in low.items():
        edge = any((i + a, kz + b) not in low for a, b in ((1, 0), (-1, 0), (0, 1), (0, -1)))
        bottom = index(ground(world(i), world(kz)) - 0.2)
        if edge:                                   # only the faces are seen
            for jj in range(bottom, j):
                moved[(i, jj, kz)] = [39, 118, 110, 86, 0, 240, 0]
    write_layer(scenery, "isle_house", new_house)
    write_layer(scenery, "isle_interiors", moved)
    return True


def clear_trees(scenery):
    """The beech that would stand in the moved cottage goes whole; twigs of
    other trees that reach into the barn or the cottage are cut back."""
    for name in ("isle_forest", "isle_jungle", "isle_palms"):
        cells = to_cells(read_layer(os.path.join(scenery, name + ".vxw")))
        gone = set()
        for k in cells:
            x, y, z = world(k[0]), world(k[1]), world(k[2])
            in_barn = (ORIGIN_X - RIGHT - 0.3 <= x <= ORIGIN_X - LEFT + 0.3 and
                       ORIGIN_Z - 0.7 <= z <= ORIGIN_Z + BACK + 0.4 and FLOOR_Y - 0.1 <= y <= 11.0)
            in_cottage = -19.8 <= x <= -13.4 and -10.2 <= z <= -1.8 and 2.0 <= y <= 8.0
            if in_barn or in_cottage:
                gone.add(k)
        if name == "isle_forest":                   # the beech at -19.35, -6.95
            stack = [k for k in cells
                     if abs(world(k[0]) + 19.35) < 0.4 and abs(world(k[2]) + 6.95) < 0.4]
            seen = set(stack)
            while stack:
                a = stack.pop()
                for dx in (-1, 0, 1):
                    for dy in (-1, 0, 1):
                        for dz in (-1, 0, 1):
                            b = (a[0] + dx, a[1] + dy, a[2] + dz)
                            if b in cells and b not in seen:
                                seen.add(b)
                                stack.append(b)
            gone |= seen
        if gone:
            for k in gone:
                del cells[k]
            print("%s: %d voxels cleared" % (name, len(gone)))
            write_layer(scenery, name, cells)


def cottage_base(scenery):
    """The moved cottage stands on lower ground: its terrace becomes a solid
    stone foundation that reaches into the ground everywhere, with steps up to
    the door and gravel before them."""
    house = to_cells(read_layer(os.path.join(scenery, "isle_house.vxw")))
    inner = to_cells(read_layer(os.path.join(scenery, "isle_interiors.vxw")))
    floor_y = world(min(k[1] for k in house))
    f = frame_of(house, floor_y)
    if any(c[:4] == [4, 132, 124, 110] for c in inner.values()):
        return                    # the gravel is laid: the foundation is built
    low = {}                      # column -> lowest and highest terrace cell
    for k in inner:
        if world(k[1]) <= floor_y + 0.15:
            col = (k[0], k[2])
            lo, hi = low.get(col, (k[1], k[1]))
            low[col] = (min(lo, k[1]), max(hi, k[1]))
    xs, zs = [world(i) for i, _ in low], [world(k) for _, k in low]
    ground = ground_heights(scenery, min(xs) - 3.5, max(xs) + 1.0, min(zs) - 3.5, max(zs) + 1.0)
    stone = lambda: [39, 118, 110, 86, 0, 240, 0]
    for (i, k), (lo, hi) in low.items():
        for j in range(index(ground(world(i), world(k)) - 0.4), hi):
            inner.setdefault((i, j, k), stone())

    # the door: the widest gap at chest height in one of the two gable walls
    def gap(side):
        free = []
        for n in range(int(-f.half_u * 20), int(f.half_u * 20)):
            u = n * 0.05
            if not any((index(x), index(floor_y + 1.2), index(z)) in house
                       for x, z in (f.place(u, side * (f.half_v - d * 0.05)) for d in range(14))):
                free.append(u)
        runs = []
        for u in free:
            if runs and u - runs[-1][-1] < 0.06:
                runs[-1].append(u)
            else:
                runs.append([u])
        inside = [r for r in runs if abs(r[0]) < f.half_u - 0.4 and abs(r[-1]) < f.half_u - 0.4]
        best = max(inside, key=len, default=[])
        return len(best), (best[0] + best[-1]) / 2 if best else 0.0

    (_, u0), side = max((gap(s), s) for s in (-1, 1))

    def spot(u, v):
        x, z = f.place(u, side * v)
        return x, z

    # where the terrace ends in front of the door
    v = f.half_v
    while True:
        x, z = spot(u0, v)
        if (index(x), index(z)) not in low or v > f.half_v + 3:
            break
        v += 0.05
    top, step = floor_y + 0.1, 0
    while step < 14:
        x, z = spot(u0, v + 0.3 * step + 0.15)
        g = ground(x, z)
        if top - 0.2 <= g + 0.05:
            break
        top -= 0.2
        for a in range(-15, 16):
            for b in range(0, 7):
                x, z = spot(u0 + a * 0.05, v + 0.3 * step + b * 0.05)
                for j in range(index(ground(x, z) - 0.3), index(top)):
                    inner[(index(x), j, index(z))] = stone()
        step += 1
    for a in range(-14, 15):                       # gravel before the steps
        for b in range(0, 36):
            x, z = spot(u0 + a * 0.05, v + 0.3 * step + b * 0.05)
            j = index(ground(x, z)) - 1
            inner[(index(x), j, index(z))] = [4, 132, 124, 110, 0, 240, 0]
    write_layer(scenery, "isle_interiors", inner)
    foot = spot(u0, v + 0.3 * step + 0.8)
    door = spot(u0, f.half_v - 1.2)
    print("cottage: %d steps; foot %.2f %.2f  indoors %.2f %.2f" % ((step,) + foot + door))


# --------------------------------------------------------------------- manifest --
# layers an earlier version of this generator made: the dark strips on the walls
RETIRED = ("isle_barn_joints",)


def manifest(scenery, micro):
    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        man = json.load(fh)
    keep = [e for e in man.get("textures", []) if e.get("mat") not in MATS.values()]
    for name, mat in MATS.items():
        entry = {"file": "textures/isle_barn_%s.png" % name, "mat": mat,
                 "scale": TEXTURE_SCALE[name]}
        if name == "glow":
            entry.update(emissive=True, emissiveScale=GLOW_STRENGTH)
        keep.append(entry)
    man["textures"] = keep
    names = {e["name"] for e in micro} | set(RETIRED)
    layers = []
    for layer in man["layers"]:
        if layer["name"] in names:
            continue
        if layer["name"] == "isle_vase_house" and layer["pos"][0] > -14.0:
            layer["pos"][0] = round(layer["pos"][0] + COTTAGE_SHIFT, 3)
        layers.append(layer)
    man["layers"] = layers + micro
    with open(path, "w", encoding="utf-8") as fh:
        json.dump(man, fh, indent=1)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    args = ap.parse_args()
    scenery = os.path.abspath(args.scenery)
    if move_cottage(scenery):
        print("cottage moved %.1f m west" % -COTTAGE_SHIFT)
    cottage_base(scenery)
    clear_trees(scenery)
    write_layer(scenery, "isle_barn", build_barn())
    write_layer(scenery, "isle_barn_tree", tree())
    write_layer(scenery, "isle_barn_yard", forecourt(scenery))
    write_layer(scenery, "isle_barn_bushes", bushes())

    micro = [
        write_micro(scenery, "isle_barn_stair", stair_flight()[0], 0.025, fill=stair_flight()[1]),
        write_micro(scenery, "isle_barn_rails", balusters(), 0.025),
        write_micro(scenery, "isle_barn_gallery", gallery_rails(), 0.025),
        write_micro(scenery, "isle_barn_upstair", upper_stair()[0], 0.025, fill=upper_stair()[1]),
        write_micro(scenery, "isle_barn_roomrail", room_rails(), 0.025),
        write_micro(scenery, "isle_barn_win_front", room_windows("front"), 0.015),
        write_micro(scenery, "isle_barn_win_back", room_windows("back"), 0.015),
        write_micro(scenery, "isle_barn_win_east", room_windows("left"), 0.015),
        write_micro(scenery, "isle_barn_win_west", room_windows("right"), 0.015),
        write_micro(scenery, "isle_barn_desk", room_desk(), 0.015),
        write_micro(scenery, "isle_barn_desktop", room_desktop(), 0.008),
        write_micro(scenery, "isle_barn_bed", room_bed(), 0.025),
        write_micro(scenery, "isle_barn_shelves", room_shelves(), 0.015),
        write_micro(scenery, "isle_barn_scope", room_scope(), 0.012),
        write_micro(scenery, "isle_barn_roomtrim", room_trim(), 0.025),
        write_micro(scenery, "isle_barn_rafters", rafters(), 0.04),
        write_micro(scenery, "isle_barn_loft", loft_rail(), 0.025),
        write_micro(scenery, "isle_barn_eaves", eaves(), 0.04),
        write_micro(scenery, "isle_barn_stones", stones(), 0.03),
        write_micro(scenery, "isle_barn_fence_left", fence(-7.2, -3.5, 1.6, -0.35, 4), 0.03),
        write_micro(scenery, "isle_barn_fence_back", fence(0.2, 3.9, 8.2, -0.35, 4), 0.03),
        write_micro(scenery, "isle_barn_cabinet", cabinet(), 0.012, mesh=False),
        write_micro(scenery, "isle_barn_chain", chain(), 0.012, mesh=False),
        dict(write_lantern(scenery, "isle_barn_lantern_front", (-1.27, 2.3, 0.0), True, 1.1),
             name="isle_lamp_barn"),
        dict(write_lantern(scenery, "isle_barn_lantern_back", (0.8, 1.55, BACK - 0.2), True, 0.8),
             name="isle_lamp_back"),
        dict(write_lantern(scenery, "isle_barn_lantern_room",      # by the desk's corner
                           (RIDGE_X - 1.55, ROOM_FLOOR + 1.3, ROOM_Z + ROOM_HALF - 0.2), True, 0.7),
             name="isle_lamp_room"),
        dict(write_lantern(scenery, "isle_barn_lantern_hall",
                           (HALL_LAMP[0], HALL_LAMP[1] - 0.12, HALL_LAMP[2]), False, 0.75),
             name="isle_lamp_hall"),
    ]
    micro += doors(scenery)
    # The room's objects take their light from what the load bakes per vertex
    # (as the doors do) instead of marching for every pixel; the furniture is
    # also lit as indoors. So do the fixed parts outside: marching them cost
    # 8 ms a frame in view of the barn.
    outside = ("isle_barn_eaves", "isle_barn_stones", "isle_barn_fence_left",
               "isle_barn_fence_back")
    for entry in micro:
        name = entry["name"]
        if name.startswith("isle_barn_win_") or name in outside:
            entry["behaviour"] = "baked"
        elif name in ROOM_OBJECTS:
            entry["behaviour"] = "baked indoors"
    manifest(scenery, micro)
    for name in RETIRED:
        for ext in (".vxw", ".stl", ".rig"):
            old = os.path.join(scenery, "micro", name + ext)
            if os.path.exists(old):
                os.remove(old)
    for name, p in (("torch", (1.35, 0.05, 3.2)),
                    ("genkey", (RIDGE_X - 0.38, ROOM_FLOOR + 0.45, ROOM_Z + 1.82)),   # on the chest
                    ("note", (RIDGE_X - 1.68, ROOM_FLOOR + 0.75, ROOM_Z - 0.42)),     # on the desk
                    ("hall lamp cell", HALL_LAMP), ("attic lamp cell", ATTIC_LAMP)):
        print("%-16s world %s" % (name, [round(v, 2) for v in to_world(*p)]))


if __name__ == "__main__":
    main()
