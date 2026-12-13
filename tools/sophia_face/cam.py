# Her face from a reference picture, onto her texture (LighthouseIsle):
#   W=$(mktemp -d)
#   blender -b scenery/LighthouseIsle/micro/sophia.blend --python tools/sophia_face/texels.py -- $W
#   python3 tools/sophia_face/compose.py $W PHOTO.jpg
#   cp $W/albedo_photo.jpg scenery/LighthouseIsle/micro/sophia_skin.jpg
#   sh tools/build_sophia_mouth.sh
# The landmark pairs in compose.py were read off this photo (864 x 1152); another
# picture needs its own.
# This file: the camera the photo is matched with.
import math, os, sys
import numpy as np
import bpy
from mathutils import Vector
W, H = 864, 1152
def bare(body):
    """Take the loose hair pieces off this copy, so the face under them shows."""
    import bmesh
    bm = bmesh.new(); bm.from_mesh(body.data); bm.verts.ensure_lookup_table()
    at = {}
    for v in bm.verts:
        at.setdefault((round(v.co.x, 5), round(v.co.y, 5), round(v.co.z, 5)), []).append(v.index)
    twins = {i: g for g in at.values() for i in g}
    seen, islands = set(), []
    for v in bm.verts:
        if v.index in seen:
            continue
        stack, isle = [v.index], []
        seen.add(v.index)
        while stack:
            a = stack.pop(); isle.append(a)
            for o in [e.other_vert(bm.verts[a]).index for e in bm.verts[a].link_edges] + twins[a]:
                if o not in seen:
                    seen.add(o); stack.append(o)
        islands.append(isle)
    trunk = max(islands, key=len)
    # hair is what is loose AND dark: skin pieces (lids, ears) must stay
    img = next(n for n in body.data.materials[0].node_tree.nodes
               if n.type == "TEX_IMAGE" and "Color" in n.image.name).image.copy()
    img.scale(1024, 1024)
    pix = np.empty(1024 * 1024 * 4, np.float32); img.pixels.foreach_get(pix); pix = pix.reshape(1024, 1024, 4)
    layer = bm.loops.layers.uv.active
    def bright(isle):
        c = []
        for i in isle[::max(1, len(isle) // 40)]:
            for loop in bm.verts[i].link_loops[:1]:
                u, v = loop[layer].uv
                c.append(pix[int(v * 1023) % 1024, int(u * 1023) % 1024, :3])
        c = np.array(c)
        return float((c @ [0.299, 0.587, 0.114]).mean()) if len(c) else 1.0
    doomed = [bm.verts[i] for isle in islands if isle is not trunk
              and max(bm.verts[j].co.z for j in isle) > 0.55 and bright(isle) < 0.33 for i in isle]
    bmesh.ops.delete(bm, geom=doomed, context="VERTS")
    bm.to_mesh(body.data); bm.free()

def setup():
    arm = next(o for o in bpy.data.objects if o.type == "ARMATURE")
    body = max((o for o in bpy.data.objects if o.type == "MESH"), key=lambda o: len(o.data.vertices))
    for o in bpy.data.objects:
        if o.type == "MESH" and o != body:
            o.hide_render = True
    eyes = [arm.matrix_world @ arm.data.bones[n].head_local for n in ("eye_l", "eye_r")]
    mid = (eyes[0] + eyes[1]) / 2
    cam = bpy.data.objects.new("face_cam", bpy.data.cameras.new("face_cam"))
    bpy.context.scene.collection.objects.link(cam)
    cam.data.sensor_fit, cam.data.sensor_height = "VERTICAL", 36.0
    cam.data.lens = 68.0
    bare(body)
    bpy.context.scene.camera = cam
    bpy.context.scene.render.resolution_x, bpy.context.scene.render.resolution_y = W, H
    return arm, body, cam, eyes, mid
def place(cam, mid, dist, dz=0.0, dy=0.0):
    cam.location = Vector((mid.x + dist, mid.y + dy, mid.z + dz))
    cam.rotation_euler = Vector((-1.0, 0.0, 0.0)).to_track_quat("-Z", "Y").to_euler()
    bpy.context.view_layer.update()
