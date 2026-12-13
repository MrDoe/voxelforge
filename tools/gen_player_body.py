#!/usr/bin/env python3
"""Generate the first-person player body GLB (assets/models/player_body.glb).

A low-poly box-built survivor (olive jacket, gloves, dark pants, boots)
with a full joint skeleton the engine's GLB rig builder derives legs,
arms, feet and knee helpers from. Head has NO geometry (the FP camera sits
inside it). Vertex colors carry the palette; one material.
Run: python3 tools/gen_player_body.py
"""
import json
import struct
import sys

# name, parent, world rest position (y-up, facing +Z, origin at feet)
JOINTS = [
    ("hips", None, (0.00, 0.98, 0.00)),
    ("spine", "hips", (0.00, 1.12, 0.005)),
    ("chest", "spine", (0.00, 1.32, 0.01)),
    ("neck", "chest", (0.00, 1.47, 0.015)),
    ("head", "neck", (0.00, 1.60, 0.02)),
    ("upperarm_l", "chest", (-0.19, 1.40, 0.01)),
    ("forearm_l", "upperarm_l", (-0.225, 1.12, 0.02)),
    ("hand_l", "forearm_l", (-0.235, 0.88, 0.04)),
    ("upperarm_r", "chest", (0.19, 1.40, 0.01)),
    ("forearm_r", "upperarm_r", (0.225, 1.12, 0.02)),
    ("hand_r", "forearm_r", (0.235, 0.88, 0.04)),
    ("thigh_l", "hips", (-0.10, 0.94, 0.00)),
    ("shin_l", "thigh_l", (-0.11, 0.52, 0.01)),
    ("foot_l", "shin_l", (-0.11, 0.10, 0.03)),
    ("toe_l", "foot_l", (-0.11, 0.07, 0.22)),
    ("thigh_r", "hips", (0.10, 0.94, 0.00)),
    ("shin_r", "thigh_r", (0.11, 0.52, 0.01)),
    ("foot_r", "shin_r", (0.11, 0.10, 0.03)),
    ("toe_r", "foot_r", (0.11, 0.07, 0.22)),
]
JIDX = {n: i + 1 for i, (n, _, _) in enumerate(JOINTS)}  # +1: node 0 = Armature

JACKET = (0.30, 0.35, 0.20)
SKIN = (0.85, 0.62, 0.48)
GLOVE = (0.32, 0.22, 0.13)
PANTS = (0.17, 0.18, 0.12)
BELT = (0.36, 0.26, 0.16)
BOOT = (0.13, 0.10, 0.08)

# center, size, joint, color
# The upper body is deliberately compact (user call 2026-12-12): a slim
# chest and shoulders read better in first person than a bulky one. Each
# leg is a tapered stack - full thigh, knee, calf, ankle - with a shaped
# boot (heel block, sole, toe cap) instead of one slab.
BOXES = [
    ((0.00, 0.93, 0.00), (0.29, 0.20, 0.19), "hips", PANTS),
    ((0.00, 1.13, 0.005), (0.29, 0.24, 0.195), "spine", JACKET),
    ((0.00, 1.33, 0.01), (0.34, 0.30, 0.21), "chest", JACKET),
    ((0.00, 1.04, 0.00), (0.31, 0.08, 0.21), "hips", BELT),
    ((0.00, 1.52, 0.015), (0.10, 0.12, 0.10), "neck", SKIN),
    ((-0.21, 1.26, 0.015), (0.11, 0.32, 0.11), "upperarm_l", JACKET),
    ((-0.235, 1.00, 0.03), (0.09, 0.26, 0.09), "forearm_l", SKIN),
    ((-0.24, 0.80, 0.05), (0.085, 0.17, 0.055), "hand_l", GLOVE),
    ((0.21, 1.26, 0.015), (0.11, 0.32, 0.11), "upperarm_r", JACKET),
    ((0.235, 1.00, 0.03), (0.09, 0.26, 0.09), "forearm_r", SKIN),
    ((0.24, 0.80, 0.05), (0.085, 0.17, 0.055), "hand_r", GLOVE),
    # left leg
    ((-0.105, 0.83, 0.005), (0.17, 0.26, 0.18), "thigh_l", PANTS),
    ((-0.105, 0.62, 0.005), (0.15, 0.20, 0.16), "thigh_l", PANTS),
    ((-0.11, 0.50, 0.015), (0.13, 0.10, 0.145), "shin_l", PANTS),
    ((-0.11, 0.36, 0.02), (0.135, 0.18, 0.15), "shin_l", PANTS),
    ((-0.11, 0.20, 0.01), (0.11, 0.16, 0.12), "shin_l", PANTS),
    ((-0.11, 0.09, 0.02), (0.105, 0.10, 0.14), "foot_l", BOOT),
    ((-0.11, 0.045, 0.10), (0.11, 0.09, 0.16), "foot_l", BOOT),
    ((-0.11, 0.035, 0.21), (0.10, 0.07, 0.14), "toe_l", BOOT),
    # right leg
    ((0.105, 0.83, 0.005), (0.17, 0.26, 0.18), "thigh_r", PANTS),
    ((0.105, 0.62, 0.005), (0.15, 0.20, 0.16), "thigh_r", PANTS),
    ((0.11, 0.50, 0.015), (0.13, 0.10, 0.145), "shin_r", PANTS),
    ((0.11, 0.36, 0.02), (0.135, 0.18, 0.15), "shin_r", PANTS),
    ((0.11, 0.20, 0.01), (0.11, 0.16, 0.12), "shin_r", PANTS),
    ((0.11, 0.09, 0.02), (0.105, 0.10, 0.14), "foot_r", BOOT),
    ((0.11, 0.045, 0.10), (0.11, 0.09, 0.16), "foot_r", BOOT),
    ((0.11, 0.035, 0.21), (0.10, 0.07, 0.14), "toe_r", BOOT),
]

FACES = [
    # normal, 4 corners (ccw outward), axes: x right, y up, z toward viewer(+z front)
    ((0, 0, 1), [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]),    # front +z
    ((0, 0, -1), [(1, -1, -1), (-1, -1, -1), (-1, 1, -1), (1, 1, -1)]),  # back
    ((1, 0, 0), [(1, -1, 1), (1, -1, -1), (1, 1, -1), (1, 1, 1)]),    # right +x
    ((-1, 0, 0), [(-1, -1, -1), (-1, -1, 1), (-1, 1, 1), (-1, 1, -1)]),  # left
    ((0, 1, 0), [(-1, 1, 1), (1, 1, 1), (1, 1, -1), (-1, 1, -1)]),    # top
    ((0, -1, 0), [(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)]),  # bottom
]


def build():
    pos, nrm, col, jnt, wgt, idx = [], [], [], [], [], []
    for (c, s, joint, color) in BOXES:
        base = len(pos)
        ji = JIDX[joint] - 1  # skin joint index (0-based into skins[0].joints)
        for (n, corners) in FACES:
            for (sx, sy, sz) in corners:
                pos.append((c[0] + sx * s[0] / 2, c[1] + sy * s[1] / 2,
                            c[2] + sz * s[2] / 2))
                nrm.append(n)
                col.append(color)
                jnt.append((ji, 0, 0, 0))
                wgt.append((1.0, 0.0, 0.0, 0.0))
            b = base + len(idx) // 6 * 0  # recompute below properly
        # indices per box: 24 verts just appended in face order
        start = base
        for f in range(6):
            a = start + f * 4
            idx.extend([a, a + 1, a + 2, a, a + 2, a + 3])
    return pos, nrm, col, jnt, wgt, idx


def pack_floats(rows):
    import array
    a = array.array("f")
    for r in rows:
        a.extend(r)
    return a.tobytes()


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "assets/models/player_body.glb"
    pos, nrm, col, jnt, wgt, idx = build()
    import array
    jb = array.array("B")
    for j in jnt:
        jb.extend(j)
    ib = array.array("I", idx)
    # inverse bind matrices: translation-only inverse per joint world pos
    ibm = array.array("f")
    wp = {}
    for (name, parent, p) in JOINTS:
        wp[name] = p
    for (name, parent, p) in JOINTS:
        ibm.extend([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -p[0], -p[1], -p[2], 1])
    blobs = [
        pack_floats(pos), pack_floats(nrm), pack_floats(col),
        jb.tobytes(), pack_floats(wgt), ib.tobytes(), ibm.tobytes(),
    ]
    views, off = [], 0
    for b in blobs:
        views.append({"buffer": 0, "byteOffset": off, "byteLength": len(b)})
        off += len(b)
        if off % 4:
            pad = 4 - off % 4
            blobs[-1] = blobs[-1]  # padding handled below by aligning offsets
    # rebuild with 4-byte aligned offsets
    blobs2, views, off = [], [], 0
    for b in blobs:
        if off % 4:
            pad = 4 - off % 4
            blobs2[-1] += b"\0" * pad
            views[-1]["byteLength"] += pad
            off += pad
        views.append({"buffer": 0, "byteOffset": off, "byteLength": len(b)})
        blobs2.append(b)
        off += len(b)
    binblob = b"".join(blobs2)
    binblob += b"\0" * ((4 - len(binblob) % 4) % 4)
    mins = [min(p[i] for p in pos) for i in range(3)]
    maxs = [max(p[i] for p in pos) for i in range(3)]
    n = len(pos)
    accessors = [
        {"bufferView": 0, "componentType": 5126, "count": n, "type": "VEC3",
         "min": mins, "max": maxs},
        {"bufferView": 1, "componentType": 5126, "count": n, "type": "VEC3"},
        {"bufferView": 2, "componentType": 5126, "count": n, "type": "VEC3"},
        {"bufferView": 3, "componentType": 5121, "count": n, "type": "VEC4"},
        {"bufferView": 4, "componentType": 5126, "count": n, "type": "VEC4"},
        {"bufferView": 5, "componentType": 5125, "count": len(idx), "type": "SCALAR"},
        {"bufferView": 6, "componentType": 5126, "count": len(JOINTS), "type": "MAT4"},
    ]
    nodes = [{"name": "Armature", "children": [1, len(JOINTS) + 1]}]
    children = {}
    for (name, parent, p) in JOINTS:
        if parent:
            children.setdefault(parent, []).append(name)
    for (name, parent, p) in JOINTS:
        node = {"name": name}
        if parent:
            pp = wp[parent]
            node["translation"] = [p[0] - pp[0], p[1] - pp[1], p[2] - pp[2]]
        if name in children:
            node["children"] = [JIDX[c] for c in children[name]]
        nodes.append(node)
    nodes.append({"name": "Body", "mesh": 0, "skin": 0})
    gltf = {
        "asset": {"version": "2.0", "generator": "voxelforge gen_player_body"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": nodes,
        "meshes": [{"primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "COLOR_0": 2,
                           "JOINTS_0": 3, "WEIGHTS_0": 4},
            "indices": 5, "material": 0,
        }]}],
        "materials": [{"pbrMetallicRoughness": {
            "baseColorFactor": [1, 1, 1, 1],
            "roughnessFactor": 0.85, "metallicFactor": 0.0}}],
        "skins": [{"joints": list(range(1, len(JOINTS) + 1)),
                   "inverseBindMatrices": 6, "skeleton": 1}],
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(binblob)}],
    }
    js = json.dumps(gltf).encode()
    js += b" " * ((4 - len(js) % 4) % 4)
    total = 12 + 8 + len(js) + 8 + len(binblob)
    out = struct.pack("<III", 0x46546C67, 2, total)
    out += struct.pack("<II", len(js), 0x4E4F534A) + js
    out += struct.pack("<II", len(binblob), 0x004E4942) + binblob
    with open(out_path, "wb") as f:
        f.write(out)
    print(f"wrote {out_path}: {len(pos)} verts, {len(JOINTS)} joints")


if __name__ == "__main__":
    main()
