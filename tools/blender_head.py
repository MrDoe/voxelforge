"""Her head weighted to her head bone (used by the Blender scripts).

The scanned weights hang her face 70 % on the chest, so a turned or bowed head
left the face (and the teeth) behind. From the jaw line up everything follows
the head bone, blending into the neck; the shoulders stay where they are.
"""
import bmesh

from blender_hands import ramp


def weight_head(body):
    head_group = body.vertex_groups["head"]
    neck_group = body.vertex_groups["neck"]

    # Hair locks are separate pieces hanging from the scalp: they blend by height at
    # any distance from the middle, or a turned head would part them at one line.
    bm = bmesh.new()
    bm.from_mesh(body.data)
    bm.verts.ensure_lookup_table()
    at = {}
    for v in bm.verts:
        at.setdefault((round(v.co.x, 5), round(v.co.y, 5), round(v.co.z, 5)), []).append(v.index)
    twins = {i: group for group in at.values() for i in group}  # across UV seams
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
    hair = {i for isle in islands if isle is not trunk
            and max(bm.verts[i].co.z for i in isle) > 0.66 for i in isle}
    bm.free()
    print("rig: hair pieces cover", len(hair), "vertices")

    changed = 0
    for v in body.data.vertices:
        z = v.co.z
        if z <= 0.515:
            continue
        # skin keeps the shoulders: the further out, the less it follows the head
        reach = 1.0 if v.index in hair or z >= 0.62 else 1.0 - ramp(0.09, 0.14, abs(v.co.y))
        if reach <= 0.0:
            continue
        to_head = ramp(0.565, 0.605, z) * reach
        to_neck = ramp(0.515, 0.565, z) * (1.0 - to_head) * reach
        keep = 1.0 - to_head - to_neck
        old = [(g.group, g.weight) for g in v.groups]
        total = sum(w for _, w in old) or 1.0
        new = {i: w / total * keep for i, w in old}
        new[head_group.index] = new.get(head_group.index, 0.0) + to_head
        new[neck_group.index] = new.get(neck_group.index, 0.0) + to_neck
        for i, _ in old:
            body.vertex_groups[i].remove([v.index])
        for i, w in new.items():
            if w > 0.001:
                body.vertex_groups[i].add([v.index], w, "REPLACE")
        changed += 1
    print("rig: re-weighted", changed, "head and neck vertices")
