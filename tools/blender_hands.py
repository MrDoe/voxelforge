"""Her hands: bound so that the wrist can bend (used by the Blender scripts).

The scanned weights share each hand with the forearm (about 40 %), so a turned
wrist smeared the hand instead of bending it. From the wrist on, the hand now
follows the hand bone alone, blending over the last centimetres of the arm.
"""

import math

import bpy


def ramp(a, b, x):
    t = min(max((x - a) / (b - a), 0.0), 1.0)
    return t * t * (3 - 2 * t)


def bind_hands(body, arm):
    changed = 0
    for side in ("l", "r"):
        hand, fore = body.vertex_groups[f"hand_{side}"], body.vertex_groups[f"forearm_{side}"]
        bone = arm.data.bones[f"hand_{side}"]
        wrist = bone.head_local
        along = (bone.tail_local - wrist).normalized()
        for v in body.data.vertices:
            own = {g.group: g.weight for g in v.groups}
            total = sum(own.values()) or 1.0
            limb = (own.get(hand.index, 0.0) + own.get(fore.index, 0.0)) / total
            if limb < 0.5:
                continue
            s = (v.co - wrist).dot(along)
            # (the spread fingers of her A-pose reach 13 cm off the hand's axis)
            if (v.co - (wrist + along * max(s, 0.0))).length > 0.14:
                continue
            to_hand = ramp(-0.025, 0.02, s)
            if to_hand <= 0.0:
                continue
            for index in list(own):
                body.vertex_groups[index].remove([v.index])
            hand.add([v.index], to_hand, "REPLACE")
            if to_hand < 1.0:
                fore.add([v.index], 1.0 - to_hand, "REPLACE")
            changed += 1
    print("rig: bound", changed, "hand vertices to the hand bones")


def hand_axes(body, arm, side):
    """The rest hand's finger direction and palm normal (armature space)."""
    import numpy as np
    from mathutils import Vector

    bone = arm.data.bones[f"hand_{side}"]
    index = body.vertex_groups[f"hand_{side}"].index
    pts = np.array([v.co for v in body.data.vertices
                    if any(g.group == index and g.weight > 0.9 for g in v.groups)])
    # where the hand really goes from the wrist: the scan's hand BONE points
    # some 30 degrees elsewhere than the fingers do
    fingers = (Vector(pts.mean(0).tolist()) - bone.head_local).normalized()
    pts -= pts.mean(0)
    flat = np.linalg.eigh(pts.T @ pts)[1][:, 0]  # the thinnest direction
    normal = Vector(flat.tolist())
    normal = (normal - fingers * normal.dot(fingers)).normalized()
    # with the arms hanging, the palms face the body
    if normal.y * bone.head_local.y > 0:
        normal.negate()
    return fingers, normal


def curl_fingers(body, arm):
    """Half-close the fingers (the scan has no finger bones): relaxed when the
    arm hangs, and round a haft when it holds one. After bind_hands."""
    from mathutils import Matrix, Vector

    # (distance from the wrist, bend) - outermost joint first, so that each
    # nearer one carries what lies beyond it along
    joints = ((0.146, math.radians(40)), (0.122, math.radians(55)), (0.090, math.radians(45)))
    for side in ("l", "r"):
        fingers, palm = hand_axes(body, arm, side)
        wrist = arm.data.bones[f"hand_{side}"].head_local
        index = body.vertex_groups[f"hand_{side}"].index
        thumbward = Vector((1, 0, 0))
        thumbward = (thumbward - fingers * thumbward.dot(fingers)).normalized()
        axis = fingers.cross(palm).normalized()  # turning about it closes the hand
        own = []
        for v in body.data.vertices:
            if not any(g.group == index and g.weight > 0.5 for g in v.groups):
                continue
            rel = v.co - wrist
            s = rel.dot(fingers)
            if not (rel.dot(thumbward) > 0.030 and s < 0.125):  # not the thumb
                own.append((v, s))
        for at, bend in joints:
            pivot = wrist + fingers * at + palm * -0.004
            for v, s in own:
                share = ramp(at - 0.010, at + 0.010, s)
                if share > 0.0:
                    v.co = pivot + Matrix.Rotation(bend * share, 3, axis) @ (v.co - pivot)


FOREARM_EXTRA = 0.085  # m, in the game (she is laid out at 1.15)


SHOULDERS_IN = 0.012  # model units each side: her width as the pictures have it


def narrow_shoulders(meshes, arm):
    """Move her arms, their joints and the sides of her shoulders inwards. What
    hangs on the arm bones moves as a whole; the trunk next to it in part."""
    bones = arm.data.bones
    whole = {b.name for side in ("l", "r") if "upperarm_" + side in bones
             for b in [bones["upperarm_" + side], *bones["upperarm_" + side].children_recursive]}
    half = {n for n in ("clavicle_l", "clavicle_r") if n in bones}

    def ramp(a, b, x):
        t = min(max((x - a) / (b - a), 0.0), 1.0)
        return t * t * (3 - 2 * t)

    moved = 0
    for o in meshes:
        names = [g.name for g in o.vertex_groups]
        for v in o.data.vertices:
            total = sum(g.weight for g in v.groups) or 1.0
            on_arm = sum(g.weight for g in v.groups if names[g.group] in whole) / total
            on_arm += 0.5 * sum(g.weight for g in v.groups if names[g.group] in half) / total
            beside = ramp(0.075, 0.150, abs(v.co.y)) * ramp(0.26, 0.40, v.co.z) * ramp(0.66, 0.58, v.co.z)
            share = min(on_arm + (1.0 - min(on_arm, 1.0)) * beside, 1.0)
            if share > 0 and abs(v.co.y) > 0.02:
                v.co.y -= math.copysign(SHOULDERS_IN * share, v.co.y)
                moved += 1
    bpy.context.view_layer.objects.active = arm
    bpy.ops.object.mode_set(mode="EDIT")
    edit = arm.data.edit_bones
    for b in edit:
        share = 1.0 if b.name in whole else 0.0
        for end in ("head", "tail"):
            p = getattr(b, end)
            s = share if share else (1.0 if b.name in half and end == "tail" else 0.0)
            if s and abs(p.y) > 0.02:
                p.y -= math.copysign(SHOULDERS_IN * s, p.y)
    bpy.ops.object.mode_set(mode="OBJECT")
    print("shoulders: drawn in by", SHOULDERS_IN, "-", moved, "vertices")


def stretch_forearms(body, arm):
    """Draw her forearms out, hands and all: the scan's arms are about 8 cm
    short, so that her palms never reached the wood beside her. Applied by
    every script that uses her rig, after bind_hands; the .blend keeps the
    scan's own proportions."""
    import bpy

    extra = FOREARM_EXTRA / 1.15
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
                v.co = v.co + along * (extra * share)
        bpy.context.view_layer.objects.active = arm
        bpy.ops.object.mode_set(mode="EDIT")
        bones, step = arm.data.edit_bones, along * extra
        bones[f"hand_{side}"].use_connect = False
        bones[f"forearm_{side}"].tail += step
        bones[f"hand_{side}"].head += step
        bones[f"hand_{side}"].tail += step
        bpy.ops.object.mode_set(mode="OBJECT")

