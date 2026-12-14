#!/usr/bin/env python3
"""Slit the lips of a glTF head so the mouth can open. Run LAST, after any
Blender export (Blender drops the _JAW weights this writes):

    python3 tools/mouth_cut.py IN.glb OUT.glb

The lip line is found on the albedo (darkest line in a front view), the mesh is
refined there and split, the two edges get their own vertices, and a dark pouch
closes the mouth behind them. _JAW (share of the jaw swing) is written per
vertex; glb_mesh.vert uses it instead of guessing from the joint. Vertices
marked _PART=1 (teeth, tongue, from tools/blender_sophia_mouth.py) are left as
they are. Assumes a Y-up head facing +X with a `jaw` joint.
"""
import io
import json
import struct
import sys

import numpy as np
from PIL import Image

Image.MAX_IMAGE_PIXELS = None
SRC, DST = sys.argv[1], sys.argv[2]
d = open(SRC, "rb").read()
n = struct.unpack_from("<I", d, 12)[0]
g = json.loads(d[20:20 + n])
BIN = d[20 + n + 8:]
if g["asset"].get("extras", {}).get("mouthCut"):
    sys.exit(f"{SRC}: the mouth is already cut")


def acc(i):
    a = g["accessors"][i]
    v = g["bufferViews"][a["bufferView"]]
    T = {5126: "f4", 5123: "u2", 5125: "u4", 5121: "u1"}[a["componentType"]]
    k = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
    off = v.get("byteOffset", 0) + a.get("byteOffset", 0)
    st = v.get("byteStride", 0)
    sz = np.dtype(T).itemsize * k
    if st and st != sz:
        return np.array([np.frombuffer(BIN, T, k, off + j * st) for j in range(a["count"])])
    return np.frombuffer(BIN, T, a["count"] * k, off).reshape(a["count"], k)


def image_bytes(img):
    bv = g["bufferViews"][img["bufferView"]]
    return BIN[bv.get("byteOffset", 0): bv.get("byteOffset", 0) + bv["byteLength"]]


p = g["meshes"][0]["primitives"][0]
P = acc(p["attributes"]["POSITION"]).astype(float)
UV = acc(p["attributes"]["TEXCOORD_0"]).astype(float)
I = acc(p["indices"]).reshape(-1, 3).astype(int)
mat = g["materials"][p.get("material", 0)]
albedo = g["images"][g["textures"][mat["pbrMetallicRoughness"]["baseColorTexture"]["index"]]["source"]]
tex = np.array(Image.open(io.BytesIO(image_bytes(albedo))).convert("RGB"))
PART = acc(p["attributes"]["_PART"]).ravel() if "_PART" in p["attributes"] else np.zeros(len(P))


def front_view(y0, y1, z0, z1, W):
    """Orthographic look along -x at the skin: the albedo, image u = -z, v = -y."""
    H = int(W * (y1 - y0) / (z1 - z0))
    k = W / (z1 - z0)
    img = np.zeros((H, W, 3), np.uint8)
    zb = np.full((H, W), -9.0)
    th, tw = tex.shape[:2]
    cen = P[I].mean(1)
    keep = ((cen[:, 1] > y0 - .02) & (cen[:, 1] < y1 + .02) & (cen[:, 0] > 0.03)
            & (np.abs(cen[:, 2]) < 0.09) & (PART[I].max(1) < 0.5))
    for t in I[keep]:
        v = P[t]
        sx = (z1 - v[:, 2]) * k
        sy = (y1 - v[:, 1]) * k
        xa, xb = max(int(sx.min()), 0), min(int(sx.max()) + 2, W)
        ya, yb = max(int(sy.min()), 0), min(int(sy.max()) + 2, H)
        if xa >= xb or ya >= yb:
            continue
        X, Y = np.meshgrid(np.arange(xa, xb) + .5, np.arange(ya, yb) + .5)
        den = (sy[1] - sy[2]) * (sx[0] - sx[2]) + (sx[2] - sx[1]) * (sy[0] - sy[2])
        if abs(den) < 1e-12:
            continue
        l0 = ((sy[1] - sy[2]) * (X - sx[2]) + (sx[2] - sx[1]) * (Y - sy[2])) / den
        l1 = ((sy[2] - sy[0]) * (X - sx[2]) + (sx[0] - sx[2]) * (Y - sy[2])) / den
        l2 = 1 - l0 - l1
        m = (l0 >= -1e-4) & (l1 >= -1e-4) & (l2 >= -1e-4)
        z = l0 * v[0, 0] + l1 * v[1, 0] + l2 * v[2, 0]
        m &= z > zb[ya:yb, xa:xb]
        if not m.any():
            continue
        uv = l0[..., None] * UV[t[0]] + l1[..., None] * UV[t[1]] + l2[..., None] * UV[t[2]]
        tx = (uv[..., 0] % 1 * (tw - 1)).astype(int)
        ty = (uv[..., 1] % 1 * (th - 1)).astype(int)
        zb[ya:yb, xa:xb][m] = z[m]
        img[ya:yb, xa:xb][m] = tex[ty[m], tx[m]]
    return img


JAW = np.array([-0.005, 0.700, 0.0])

att={k:acc(v).copy() for k,v in p['attributes'].items()}
V={k:list(a.astype(float) if a.dtype.kind=='f' else a) for k,a in att.items()}
tris=[list(t) for t in I]
def pos(i): return V['POSITION'][i]
def key(i): return tuple(np.round(pos(i)/1e-5).astype(int))
def unit(v):
    n=np.linalg.norm(v); return v/n if n>0 else v
def lerp_vert(a,b,t):
    j=len(V['POSITION'])
    for k in V:
        if k=='JOINTS_0' or k=='WEIGHTS_0': V[k].append(V[k][a if t<0.5 else b]); continue
        v=(1-t)*V[k][a]+t*V[k][b]
        if k=='NORMAL': v=unit(v)
        if k=='TANGENT': v=np.r_[unit(v[:3]),V[k][a][3]]
        V[k].append(v)
    return j

# lip line: darkest texel per column in the front render (z 0.04..-0.04, y 0.670..0.595)
img=np.asarray(Image.fromarray(front_view(0.595,0.670,-0.040,0.040,960)).convert('L'),float); k=960/0.08
zs,ys=[],[]
for u in range(110,770,6):
    r=380+np.argmin(img[380:470,u]); zs.append(0.04-(u+.5)/k); ys.append(0.670-(r+.5)/k)
lip=np.polynomial.Polynomial.fit(zs,ys,4)
ZA,ZB=0.04-770/k,0.04-110/k; ZC,HW=(ZA+ZB)/2,(ZB-ZA)/2
rms=1000*np.std(lip(np.array(zs))-ys)
print('lip line rms mm %.2f'%rms,'corners z',round(ZA,4),round(ZB,4))
if rms>0.5: sys.exit('no clean lip line found - check the face texture')

def part(i): return V['_PART'][i][0]>0.5 if '_PART' in V else False
def inbox(q): return q[0]>0.085 and abs(q[2]-ZC)<0.042 and 0.600<q[1]<0.662
def split(edge,t_of):
    """split every triangle that uses this welded edge (keeps the surface closed)"""
    ka,kb=edge; made={}
    for ti in list(emap.get(edge,())):
        t=tris[ti]; ks=[key(i) for i in t]
        for r in range(3):
            a,b,c=t[r],t[(r+1)%3],t[(r+2)%3]
            if {ks[r],ks[(r+1)%3]}=={ka,kb}:
                swap=key(a)!=ka; lo,hi=(b,a) if swap else (a,b)
                m=made.get((lo,hi))
                if m is None: m=made[(lo,hi)]=lerp_vert(lo,hi,t_of)
                unreg(ti); tris[ti]=[a,m,c]; reg(ti); tris.append([m,b,c]); reg(len(tris)-1); break
def edges(ti):
    ks=[key(i) for i in tris[ti]]
    return [tuple(sorted((ks[r],ks[(r+1)%3]))) for r in range(3)]
emap={}
def reg(ti):
    if any(inbox(pos(i)) for i in tris[ti]) and not any(part(i) for i in tris[ti]):
        for e in edges(ti): emap.setdefault(e,set()).add(ti)
def unreg(ti):
    for e in edges(ti): emap.get(e,set()).discard(ti)
for ti in range(len(tris)): reg(ti)
def length(e): return np.linalg.norm((np.array(e[0])-np.array(e[1]))*1e-5)

# 1. refine the mouth and chin to ~2.5 mm, longest edge first
import heapq
while True:
    long=sorted((e for e,s in emap.items() if s and length(e)>0.0025 and inbox((np.array(e[0])+np.array(e[1]))*5e-6)),key=length,reverse=True)
    if not long: break
    for e in long[:40]:
        if emap.get(e): split(e,0.5)
# 2. put vertices on the lip line
F=lambda q:q[1]-lip(q[2])
inmouth=lambda q: q[0]>0.085 and ZA-0.006<q[2]<ZB+0.006 and abs(F(q))<0.012
emap={}
for ti in range(len(tris)): reg(ti)
for e in [e for e,s in emap.items() if s]:
    qa,qb=np.array(e[0])*1e-5,np.array(e[1])*1e-5
    if not (inmouth(qa) and inmouth(qb)): continue
    fa,fb=F(qa),F(qb)
    if fa*fb<0 and abs(fa)>2e-5 and abs(fb)>2e-5: split(e,fa/(fa-fb))

# 3. separate the lips: triangles below the line get their own copies
onl=lambda q: q[0]>0.085 and ZA<q[2]<ZB and abs(F(q))<6e-5
lower={}; upper=set()
for t in tris:
    qs=[pos(i) for i in t]
    if any(part(i) for i in t) or not any(onl(q) for q in qs): continue
    below=np.mean([F(q) for q in qs])<0
    for r,i in enumerate(t):
        if onl(pos(i)):
            if below:
                if i not in lower: lower[i]=lerp_vert(i,i,0.0)
                t[r]=lower[i]
            else: upper.add(i)
lowset=set(lower.values())
# her smile parts the lips: _SMW (tools/blender_sophia_mouth.py) is how much a
# vertex is lip; its side of the cut says which way it goes. The two edges lie on
# the same line, so only here can they be told apart.
RISE,DROP=0.52,-1.0
if '_SMW' in V:
    for i in range(len(V['_SMW'])):
        if i in lowset: side=DROP
        elif i in upper: side=RISE
        else:
            h=F(pos(i))
            if ZA<pos(i)[2]<ZB: side=RISE if h>0 else DROP
            else: side=min(max(h/0.0012,DROP),RISE)
        V['_SMW'][i]=V['_SMW'][i]*side
# 4. jaw weight per vertex (0 above the line, fades toward the corners, cheeks and neck)
def ss(a,b,x):
    t=min(max((x-a)/(b-a),0.0),1.0); return t*t*(3-2*t)
def jaww(i):
    q=pos(i)
    if part(i): return float(V['_JAW'][i][0])
    if i in upper or q[0]<0.05 or q[1]>0.66 or q[1]<0.56: return 0.0
    d=lip(min(max(q[2],ZA),ZB))-q[1]
    if i in lowset: d=1e-9
    if d<=0 : return 0.0
    hw=HW+min(d,0.03)*1.2
    lat=max(0.0,1-((q[2]-ZC)/hw)**2)
    return 0.30*lat**0.5*ss(0.562,0.592,q[1])*ss(0.05,0.085,q[0])
JW=[jaww(i) for i in range(len(V['POSITION']))]
V.pop('_JAW_in',None)

# 5. mouth interior: a dark pouch hung between the two lip edges
small=tex[::16,::16].astype(float); want=np.array([26,8,8.])
flat=np.full(small.shape[:2],1e9)
for y in range(1,small.shape[0]-1):
    for x in range(1,small.shape[1]-1):
        n=small[y-1:y+2,x-1:x+2].reshape(-1,3)
        flat[y,x]=np.abs(n.mean(0)-want).sum()+n.std(0).sum()*2
ty,tx=np.unravel_index(np.argmin(flat),flat.shape); dark=np.array([(tx*16+8)/tex.shape[1],(ty*16+8)/tex.shape[0]])
print('pouch texel colour',tex[ty*16+8,tx*16+8])
U=sorted({key(i):i for i in upper}.values(),key=lambda i:pos(i)[2])
L=sorted({key(i):i for i in lowset}.values(),key=lambda i:pos(i)[2])
def corner(end,sign):
    """the shared vertex where the slit closes: next point on the line past `end`"""
    near=[j for t in tris if any(key(v)==key(end) for v in t) for j in t
          if abs(F(pos(j)))<6e-5 and sign*(pos(j)[2]-pos(end)[2])>1e-5 and not ZA<pos(j)[2]<ZB]
    return min(near,key=lambda j:sign*pos(j)[2]) if near else None
for sign,at in ((-1,0),(1,len(U))):
    c=corner(U[0] if sign<0 else U[-1],sign)
    print('corner',sign,'found' if c is not None else 'MISSING')
    if c is not None:
        if sign<0: U.insert(0,c); L.insert(0,c)
        else: U.append(c); L.append(c)
def pouch(src,dx,dy,w):
    out=[]
    for i in src:
        j=lerp_vert(i,i,0.0); q=pos(i).copy(); f=max(0.15,1-((q[2]-ZC)/HW)**2)**0.5
        V['POSITION'][j]=q+np.array([dx,dy*f,0]); V['TEXCOORD_0'][j]=dark
        if '_PART' in V: V['_PART'][j]=np.array([0.0])
        V['NORMAL'][j]=np.array([1.,0,0]); V.get('TANGENT',{j:0}).__setitem__(j,np.array([0,0,-1.,1])); JW.append(w if w is not None else JW[i]); out.append(j)
    return out
# the roof and floor rise steeply, clear of the gums behind the lips
rows=[pouch(U,-0.0015,0,0.0), pouch(U,-0.022,0.017,0.0), pouch(L,-0.022,-0.016,0.25), pouch(L,-0.0015,0,None)]
first_pouch=len(tris)
def zipper(a,b):
    i=j=0
    while i<len(a)-1 or j<len(b)-1:
        adva = j==len(b)-1 or (i<len(a)-1 and pos(a[i+1])[2]<=pos(b[j+1])[2])
        t=[a[i],b[j],a[i+1] if adva else b[j+1]]
        i+=adva; j+=not adva
        q=[pos(v) for v in t]; nrm=np.cross(q[1]-q[0],q[2]-q[0])
        mid=np.mean(q,0); inward=np.array([0.11,lip(ZC),mid[2]])-mid; inward[0]=abs(inward[0])
        if np.dot(nrm,inward)<0: t=[t[0],t[2],t[1]]
        tris.append(t)
for a,c in zip(rows,rows[1:]): zipper(a,c)
for end in (0,-1):   # close the two sides of the pouch
    q0,q1,q2,q3=(r[end] for r in rows); tris+= [[q0,q1,q2],[q0,q2,q3]]
flat=sum(all(onl(pos(i)) for i in t) for t in tris); print('triangles lying flat on the line:',flat,'unpaired points:',len({key(i) for i in upper}^{key(i) for i in lowset}))
tris+=[[t[0],t[2],t[1]] for t in tris[first_pouch:]]   # seen from any angle
print('verts',len(att['POSITION']),'->',len(V['POSITION']),'tris',len(I),'->',len(tris),'lip edge points up/low',len(U),len(L))

# write a new GLB (the input is not touched)
blob=bytearray(BIN[:g['buffers'][0]['byteLength']])
def add(arr,ctype,typ,target,minmax=False):
    while len(blob)%4: blob.append(0)
    g['bufferViews'].append({'buffer':0,'byteOffset':len(blob),'byteLength':arr.nbytes,'target':target}); blob.extend(arr.tobytes())
    a={'bufferView':len(g['bufferViews'])-1,'componentType':ctype,'count':len(arr) if arr.ndim>1 else arr.size,'type':typ}
    if minmax: a['min']=arr.min(0).tolist(); a['max']=arr.max(0).tolist()
    g['accessors'].append(a); return len(g['accessors'])-1
for k,a0 in att.items():
    if k in ('_PART','_JAW'): p['attributes'].pop(k,None); continue
    old=g['accessors'][p['attributes'][k]]
    arr=np.ascontiguousarray(np.array(V[k]).astype(a0.dtype))
    p['attributes'][k]=add(arr,old['componentType'],old['type'],34962,k=='POSITION')
    if old.get('normalized'): g['accessors'][-1]['normalized']=True
p['attributes']['_JAW']=add(np.array(JW,dtype='f4'),5126,'SCALAR',34962)
p['indices']=add(np.array(tris,dtype='u4').ravel(),5125,'SCALAR',34963)
# keep only the data something still points to
acc_refs=[(pr['attributes'],k) for m in g['meshes'] for pr in m['primitives'] for k in pr['attributes']]
acc_refs+=[(pr,'indices') for m in g['meshes'] for pr in m['primitives']]
acc_refs+=[(sk,'inverseBindMatrices') for sk in g.get('skins',[]) if 'inverseBindMatrices' in sk]
acc_refs+=[(sm,k) for an in g.get('animations',[]) for sm in an['samplers'] for k in ('input','output')]
used=sorted({o[k] for o,k in acc_refs}); amap={a:i for i,a in enumerate(used)}
for o,k in acc_refs: o[k]=amap[o[k]]
g['accessors']=[g['accessors'][a] for a in used]
if albedo.get('mimeType')=='image/png' and len(image_bytes(albedo))>12_000_000:
    jpg=io.BytesIO(); Image.fromarray(tex).save(jpg,'JPEG',quality=93); jpg=jpg.getvalue()
    while len(blob)%4: blob.append(0)
    g['bufferViews'].append({'buffer':0,'byteOffset':len(blob),'byteLength':len(jpg)}); blob.extend(jpg)
    albedo['bufferView']=len(g['bufferViews'])-1; albedo['mimeType']='image/jpeg'
views=sorted({a['bufferView'] for a in g['accessors']}|{i['bufferView'] for i in g.get('images',[])})
vmap={v:i for i,v in enumerate(views)}; packed=bytearray()
newviews=[]
for v in views:
    bv=dict(g['bufferViews'][v]); o=bv.get('byteOffset',0)
    while len(packed)%4: packed.append(0)
    bv['byteOffset']=len(packed); packed.extend(blob[o:o+bv['byteLength']]); newviews.append(bv)
for a in g['accessors']: a['bufferView']=vmap[a['bufferView']]
for i in g.get('images',[]): i['bufferView']=vmap[i['bufferView']]
g['bufferViews']=newviews; blob=packed
while len(blob)%4: blob.append(0)
g['buffers'][0]['byteLength']=len(blob)
g['asset'].setdefault('extras',{})['mouthCut']=True
js=json.dumps(g,separators=(',',':')).encode(); js+=b' '*(-len(js)%4)
open(DST,'wb').write(struct.pack('<III',0x46546C67,2,28+len(js)+len(blob))+struct.pack('<II',len(js),0x4E4F534A)+js+struct.pack('<II',len(blob),0x004E4942)+bytes(blob))
