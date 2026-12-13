"""Her hands: bound so that the wrist can bend (used by the Blender scripts).

The scanned weights share each hand with the forearm (about 40 %), so a turned
wrist smeared the hand instead of bending it. From the wrist on, the hand now
follows the hand bone alone, blending over the last centimetres of the arm.
"""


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
            if (v.co - (wrist + along * max(s, 0.0))).length > 0.09:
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
    pts -= pts.mean(0)
    flat = np.linalg.eigh(pts.T @ pts)[1][:, 0]  # the thinnest direction
    fingers = (bone.tail_local - bone.head_local).normalized()
    normal = Vector(flat.tolist())
    normal = (normal - fingers * normal.dot(fingers)).normalized()
    # with the arms hanging, the palms face the body
    if normal.y * bone.head_local.y > 0:
        normal.negate()
    return fingers, normal
