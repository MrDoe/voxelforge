# which texels of her albedo the camera sees, and where each lands in the model's picture
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); sys.dont_write_bytecode = True
from cam import *
from mathutils.bvhtree import BVHTree
from bpy_extras.object_utils import world_to_camera_view
out = sys.argv[sys.argv.index("--") + 1]
arm, body, cam, eyes, mid = setup()
place(cam, mid, 1.138, -0.092)
tex = next(n for n in body.data.materials[0].node_tree.nodes
           if n.type == "TEX_IMAGE" and "Color" in n.image.name).image
with open(os.path.join(out, "albedo_orig.jpg"), "wb") as f:
    f.write(tex.packed_file.data)
W_T = H_T = tex.size[0]
me = body.data
me.calc_loop_triangles()
M = body.matrix_world
V = np.array([M @ v.co for v in me.vertices])
N = np.array([(M.to_3x3() @ v.normal).normalized() for v in me.vertices])
uv = me.uv_layers.active.data
bvh = BVHTree.FromPolygons([tuple(p) for p in V], [tuple(t.vertices) for t in me.loop_triangles])
# the camera as a 3x4 matrix, so that texels project without a call each
scene = bpy.context.scene
def proj(P):
    c = cam.matrix_world.inverted()
    R = np.array(c.to_3x3()); t = np.array(c.translation)
    q = P @ R.T + t
    f = cam.data.lens / cam.data.sensor_height * H
    return np.stack([W / 2 + f * q[:, 0] / -q[:, 2], H / 2 - f * q[:, 1] / -q[:, 2]], 1)
eye_z = mid.z - 0.070
origin = np.array(cam.location)
X, Y, U, Vv, FAC = [], [], [], [], []
for t in me.loop_triangles:
    ids = list(t.vertices)
    P = V[ids]
    c = P.mean(0)
    if not (eye_z - 0.19 < c[2] < eye_z + 0.13 and c[0] > 0.0):
        continue
    T = np.array([uv[l].uv for l in t.loops]) * [W_T, H_T]
    lo, hi = np.floor(T.min(0)).astype(int) - 1, np.ceil(T.max(0)).astype(int) + 1
    if (hi - lo).max() > 600:
        continue
    gx, gy = np.meshgrid(np.arange(lo[0], hi[0]) + 0.5, np.arange(lo[1], hi[1]) + 0.5)
    d = (T[1, 1] - T[2, 1]) * (T[0, 0] - T[2, 0]) + (T[2, 0] - T[1, 0]) * (T[0, 1] - T[2, 1])
    if abs(d) < 1e-9:
        continue
    a = ((T[1, 1] - T[2, 1]) * (gx - T[2, 0]) + (T[2, 0] - T[1, 0]) * (gy - T[2, 1])) / d
    b = ((T[2, 1] - T[0, 1]) * (gx - T[2, 0]) + (T[0, 0] - T[2, 0]) * (gy - T[2, 1])) / d
    c_ = 1 - a - b
    m = (a >= -0.02) & (b >= -0.02) & (c_ >= -0.02)
    if not m.any():
        continue
    bary = np.stack([a[m], b[m], c_[m]], 1)
    pts = bary @ P
    nrm = bary @ N[ids]
    nrm /= np.linalg.norm(nrm, axis=1, keepdims=True)
    view = origin - pts
    dist = np.linalg.norm(view, axis=1)
    facing = (nrm * view).sum(1) / dist
    X.append(gx[m].astype(np.int32)); Y.append((H_T - 1 - gy[m].astype(np.int32)))
    q = proj(pts)
    U.append(q[:, 0]); Vv.append(q[:, 1])
    # hidden behind something else of hers?
    seen = np.ones(len(pts))
    for i in range(0, len(pts)):
        ray = pts[i] - origin
        hit = bvh.ray_cast(Vector(origin), Vector(ray / dist[i]), dist[i] - 0.004)
        if hit[0] is not None:
            seen[i] = 0.0
    FAC.append(np.clip(facing, 0, 1) * seen)
np.savez(os.path.join(out, "texels.npz"), x=np.concatenate(X), y=np.concatenate(Y),
         u=np.concatenate(U), v=np.concatenate(Vv), facing=np.concatenate(FAC), size=W_T)
print("TEXELS", len(np.concatenate(X)), "of", W_T)
