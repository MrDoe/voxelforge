float sdBox(vec3 p, vec3 bmin, vec3 bmax)
{
    vec3 q = max(bmin - p, p - bmax);
    return length(max(q, vec3(0.0))) + min(max(q.x, max(q.y, q.z)), 0.0);
}

// Chunk-local handle bases (uChunkInfo[ci]): x = nodeBase (payload and
// childBase), y = childBase (handles), z = brickBase (bricks in BRICK_WORDS
// units). Every handle stored in the pools is relative to its owning chunk,
// so a chunk can be relocated/patched without rewriting other chunks.
struct Bases {
    uint node;
    uint child;
    uint brick;
};

Bases chunkBases(int ci)
{
    uvec4 v = uChunkInfo[ci];
    return Bases(v.x, v.y, v.z);
}

float brickVoxelSdf(uint bi, uint brickBase, ivec3 c)
{
    c = clamp(c, ivec3(0), ivec3(BRICK_N - 1));
    uint v = uBricks[(brickBase + bi) * BRICK_WORDS +
                     (uint(c.z) * BRICK_N * BRICK_N + uint(c.y) * BRICK_N +
                      uint(c.x)) *
                         2];
    int raw = int((v >> 24) & 255u); // int8 sdf, encoded as sdf / VOXEL
    if (raw >= 128)
        raw -= 256;
    return float(raw) * pc.b.y; // decode: meters = (sdf / VOXEL) * VOXEL
}

float brickSample(uint bi, uint brickBase, vec3 p, vec3 mn, vec3 sz)
{
    float cellSz = sz.x / float(BRICK_N);
    vec3 g = clamp((p - mn) / cellSz - 0.5, vec3(0.0), vec3(float(BRICK_N) - 1.001));
    ivec3 i0 = ivec3(g);
    vec3 f = g - vec3(i0);
    float s000 = brickVoxelSdf(bi, brickBase, i0 + ivec3(0, 0, 0));
    float s100 = brickVoxelSdf(bi, brickBase, i0 + ivec3(1, 0, 0));
    float s010 = brickVoxelSdf(bi, brickBase, i0 + ivec3(0, 1, 0));
    float s110 = brickVoxelSdf(bi, brickBase, i0 + ivec3(1, 1, 0));
    float s001 = brickVoxelSdf(bi, brickBase, i0 + ivec3(0, 0, 1));
    float s101 = brickVoxelSdf(bi, brickBase, i0 + ivec3(1, 0, 1));
    float s011 = brickVoxelSdf(bi, brickBase, i0 + ivec3(0, 1, 1));
    float s111 = brickVoxelSdf(bi, brickBase, i0 + ivec3(1, 1, 1));
    float c00 = mix(s000, s100, f.x), c10 = mix(s010, s110, f.x);
    float c01 = mix(s001, s101, f.x), c11 = mix(s011, s111, f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z) - 0.025;
}

float map(vec3 p)
{
    vec3 wmin = vec3(-pc.b.x * 0.5);
    vec3 rp = p - wmin;
    float span = pc.b.x;
    if (any(lessThan(rp, vec3(0.0))) || any(greaterThanEqual(rp, vec3(span))))
        return 6.0;
    float chunkM = span / pc.b.z;
    ivec3 cc = ivec3(floor(rp / chunkM));
    int ci = (cc.z * int(pc.b.z) + cc.y) * int(pc.b.z) + cc.x;
    int root = uGrid[ci];
    if (root < 0) {
        vec3 cmin = wmin + vec3(cc) * chunkM;
        float d = sdBox(p, cmin, cmin + vec3(chunkM));
        return max(-d, pc.b.y * 0.5);
    }
    Bases bs = chunkBases(ci);
    vec3 mn = wmin + vec3(cc) * chunkM;
    vec3 sz = vec3(chunkM);
    uint h = uint(root);
    for (int guard = 0; guard < 16; ++guard) {
        uint ty = h & 3u;
        if (ty == 1u) {               // brick -> sampled SDF
            return brickSample(h >> 2u, bs.brick, p, mn, sz);
        }
        if (ty == 2u)                 // 0xFFFFFFFE solid terminal
            return -pc.b.y;
        if (ty == 3u) {               // 0xFFFFFFFF empty terminal - conservative sdBox, not 6.0 (voxel-only fix for thin-log tunneling)
            float d = sdBox(p, mn, mn + sz);
            return max(-d, pc.b.y * 0.5);
        }
        // node
        uint ni = h >> 2u;
        uint pl = uPayload[bs.node + ni];
        vec3 halfS = sz * 0.5;
        vec3 r2 = p - mn;
        int oct = (r2.x >= halfS.x ? 1 : 0) | (r2.y >= halfS.y ? 2 : 0) |
                  (r2.z >= halfS.z ? 4 : 0);
        if (((pl >> (8u + uint(oct))) & 1u) != 0u)
            return -pc.b.y;           // fully-solid child octant
        uint ch = uHandles[bs.child + uChildBase[bs.node + ni] + uint(oct)];
        if (ch == 0xFFFFFFFFu) {
            vec3 cmin = mn + vec3(oct & 1, (oct >> 1) & 1, (oct >> 2) & 1) * halfS;
            float d = sdBox(p, cmin, cmin + halfS);
            return max(-d, pc.b.y * 0.5);
        }
        if (ch == 0xFFFFFFFEu)
            return -pc.b.y;
        h = ch;
        mn += vec3(oct & 1, (oct >> 1) & 1, (oct >> 2) & 1) * halfS;
        sz = halfS;
    }
    return 6.0;
}


// full material byte of the brick cell at p (bit 7 = object surface).
// Returns 0xFF when p does not resolve to a brick (air/solid terminal).
uint brickMatByte(vec3 p)
{
    vec3 wmin = vec3(-pc.b.x * 0.5);
    vec3 rel = p - wmin;
    float chunkM = pc.b.x / pc.b.z;
    ivec3 cc = ivec3(floor(rel / chunkM));
    cc = clamp(cc, ivec3(0), ivec3(int(pc.b.z) - 1));
    int ci = (cc.z * int(pc.b.z) + cc.y) * int(pc.b.z) + cc.x;
    int root = uGrid[ci];
    if (root == -1)
        return 0xFFu;
    Bases bs = chunkBases(ci);
    uint h = uint(root);
    vec3 mn = wmin + vec3(cc) * chunkM;
    vec3 sz = vec3(chunkM);
    for (int guard = 0; guard < 12; ++guard) {
        if ((h & 3u) == 1u) {
            uint bi = h >> 2;
            float cellSz = sz.x / float(BRICK_N);
            vec3 g = clamp((p - mn) / cellSz - 0.5, vec3(0.0), vec3(BRICK_N - 1.001));
            ivec3 i0 = ivec3(g);
            uint vi = (bs.brick + bi) * BRICK_WORDS +
                      (uint(i0.z) * BRICK_N * BRICK_N + uint(i0.y) * BRICK_N +
                       uint(i0.x)) *
                          2 + 1;
            return (uBricks[vi] >> 24) & 255u;
        }
        if ((h & 3u) != 0u)
            break; // solid/empty terminal
        uint ni = h >> 2;
        vec3 halfS = sz * 0.5;
        vec3 r2 = p - mn;
        int oct = (r2.x >= halfS.x ? 1 : 0) | (r2.y >= halfS.y ? 2 : 0) |
                  (r2.z >= halfS.z ? 4 : 0);
        h = uHandles[bs.child + uChildBase[bs.node + ni] + oct];
        mn += vec3(oct & 1, (oct >> 1) & 1, (oct >> 2) & 1) * halfS;
        sz = halfS;
    }
    return 0xFFu;
}

bool isObjectSurface(vec3 p)
{
    return ((brickMatByte(p) & 0x80u) != 0u) && map(p) < p.y - heightAt(p.xz) + 0.02;
}

uint brickTexByte(vec3 p)
{
    vec3 wmin = vec3(-pc.b.x * 0.5);
    vec3 rel = p - wmin;
    float chunkM = pc.b.x / pc.b.z;
    ivec3 cc = ivec3(floor(rel / chunkM));
    cc = clamp(cc, ivec3(0), ivec3(int(pc.b.z) - 1));
    int ci = (cc.z * int(pc.b.z) + cc.y) * int(pc.b.z) + cc.x;
    int root = uGrid[ci];
    if (root == -1)
        return 0u;
    Bases bs = chunkBases(ci);
    uint h = uint(root);
    vec3 mn = wmin + vec3(cc) * chunkM;
    vec3 sz = vec3(chunkM);
    for (int guard = 0; guard < 12; ++guard) {
        if ((h & 3u) == 1u) {
            uint bi = h >> 2;
            float cellSz = sz.x / float(BRICK_N);
            vec3 g = clamp((p - mn) / cellSz - 0.5, vec3(0.0), vec3(BRICK_N - 1.001));
            ivec3 i0 = ivec3(g);
            uint vi = (bs.brick + bi) * BRICK_WORDS +
                      (uint(i0.z) * BRICK_N * BRICK_N + uint(i0.y) * BRICK_N +
                       uint(i0.x)) *
                          2 + 1;
            return uBricks[vi] & 0xFFu;
        }
        if ((h & 3u) != 0u)
            break; // solid/empty terminal
        uint ni = h >> 2;
        vec3 halfS = sz * 0.5;
        vec3 r2 = p - mn;
        int oct = (r2.x >= halfS.x ? 1 : 0) | (r2.y >= halfS.y ? 2 : 0) |
                  (r2.z >= halfS.z ? 4 : 0);
        h = uHandles[bs.child + uChildBase[bs.node + ni] + oct];
        mn += vec3(oct & 1, (oct >> 1) & 1, (oct >> 2) & 1) * halfS;
        sz = halfS;
    }
    return 0u;
}

uint getMaterialId(vec3 p)
{
    // objects: material baked into each brick cell by the CPU bake
    if (isObjectSurface(p))
        return brickMatByte(p) & 0x7Fu;
    // terrain: material straight from the records-derived height texture
    return heightMatNearest(p.xz);
}

vec3 calcNormal(vec3 p)
{
    // objects get SVO gradient normals; terrain keeps the smooth heightfield normal
    if (isObjectSurface(p)) {
        float eo = 0.03;
        vec3 g = vec3(map(p + vec3(eo, 0, 0)) - map(p - vec3(eo, 0, 0)),
                      map(p + vec3(0, eo, 0)) - map(p - vec3(0, eo, 0)),
                      map(p + vec3(0, 0, eo)) - map(p - vec3(0, 0, eo)));
        // Guard against a degenerate gradient (deep inside a solid terminal
        // where the SDF is flat). Without this, normalize() yields NaN and the
        // face shades black - the "hollow" artefact. Fall back to the dominant
        // world axis so the surface still reads as solid, never as a hole.
        float gl = length(g);
        if (gl < 1e-4)
            return vec3(0.0, 1.0, 0.0);
        return normalize(g);
    }
    // analytic heightfield normal - identical in both backends so shading
    // stays independent of each field's sampling resolution.
    // Two scales: fine detail (grass bumps) blended with broad form.
    float e = 0.35;
    vec3 nWide = normalize(vec3(heightAt(p.xz - vec2(e, 0)) - heightAt(p.xz + vec2(e, 0)),
                                2.0 * e,
                                heightAt(p.xz - vec2(0, e)) - heightAt(p.xz + vec2(0, e))));
    float e2 = 0.10;
    vec3 nFine = normalize(vec3(heightAt(p.xz - vec2(e2, 0)) - heightAt(p.xz + vec2(e2, 0)),
                                2.0 * e2,
                                heightAt(p.xz - vec2(0, e2)) - heightAt(p.xz + vec2(0, e2))));
    return normalize(mix(nFine, nWide, 0.55));
}

// ---------------------------------------------------------------------------
// Exact SVO / DDA traversal
// The previous sphere-trace stepped on an interpolated SDF which over-estimates
// distance in concave / corner regions, so thin voxels were tunnelled and cube
// corners were rounded ("cut off"). This traversal visits every voxel in strict
// ray order (3D-DDA over the chunk grid, then the octree, then the brick's
// voxels) and returns the *first* solid voxel - nothing is skipped, and corners
// are sharp because the test is a per-voxel sign check, not an interpolated SDF.
// ---------------------------------------------------------------------------
void boxTSlab(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, out float tEnter, out float tExit)
{
    vec3 t0 = vec3(-1e30), t1 = vec3(1e30);
    for (int a = 0; a < 3; ++a) {
        if (abs(rd[a]) < 1e-9) {
            if (ro[a] < bmin[a] || ro[a] > bmax[a]) { tEnter = 1e30; tExit = -1e30; return; }
        } else {
            float ta = (bmin[a] - ro[a]) / rd[a];
            float tb = (bmax[a] - ro[a]) / rd[a];
            t0[a] = min(ta, tb);
            t1[a] = max(ta, tb);
        }
    }
    tEnter = max(max(t0.x, t0.y), t0.z);
    tExit  = min(min(t1.x, t1.y), t1.z);
}

bool brickDDAB(vec3 ro, vec3 rd, vec3 rdi, uint bi, uint brickBase, vec3 bmin, float bsz,
               float tA, float tB, out float tHit)
{
    float vsz = bsz / float(BRICK_N);
    float t = max(tA, 0.0);
    vec3 p = ro + rd * t;
    vec3 vcell = floor((p - bmin) / vsz);
    vec3 stp = vec3(rd.x >= 0.0 ? 1.0 : -1.0, rd.y >= 0.0 ? 1.0 : -1.0, rd.z >= 0.0 ? 1.0 : -1.0);
    vec3 tDelta = abs(rdi) * vsz;
    vec3 nextB;
    nextB.x = (stp.x > 0.0) ? (bmin.x + (vcell.x + 1.0) * vsz) : (bmin.x + vcell.x * vsz);
    nextB.y = (stp.y > 0.0) ? (bmin.y + (vcell.y + 1.0) * vsz) : (bmin.y + vcell.y * vsz);
    nextB.z = (stp.z > 0.0) ? (bmin.z + (vcell.z + 1.0) * vsz) : (bmin.z + vcell.z * vsz);
    vec3 tMax = (nextB - ro) * rdi;
    for (int i = 0; i < BRICK_N * BRICK_N * BRICK_N + 16; ++i) {
        if (t > tB) return false;
        ivec3 vc = ivec3(clamp(vcell, vec3(0.0), vec3(float(BRICK_N) - 1.0)));
        float sdf = brickVoxelSdf(bi, brickBase, vc); // signed metres, < 0 inside solid
        if (sdf <= 0.0) { tHit = t; return true; }
        if (tMax.x < tMax.y) {
            if (tMax.x < tMax.z) { t = tMax.x; tMax.x += tDelta.x; vcell.x += stp.x; }
            else { t = tMax.z; tMax.z += tDelta.z; vcell.z += stp.z; }
        } else {
            if (tMax.y < tMax.z) { t = tMax.y; tMax.y += tDelta.y; vcell.y += stp.y; }
            else { t = tMax.z; tMax.z += tDelta.z; vcell.z += stp.z; }
        }
    }
    return false;
}

void traverseSVONode(vec3 ro, vec3 rd, vec3 rdi, uint h, Bases bs, vec3 nmin, float sz,
                     float tEnter, float tExit, inout float bestT, inout bool found)
{
    const int MAXS = 256;
    uint  sh[MAXS]; vec3 smin[MAXS]; float ssz[MAXS]; float se[MAXS]; float sx[MAXS];
    int sp = 0;
    if (sp < MAXS) { sh[sp] = h; smin[sp] = nmin; ssz[sp] = sz; se[sp] = tEnter; sx[sp] = tExit; sp++; }

    while (sp > 0) {
        sp--;
        uint hh = sh[sp];
        vec3 curMin = smin[sp];
        float curSz = ssz[sp];
        float curEn = se[sp];
        float curEx = sx[sp];
        if (found && curEn >= bestT) continue;   // cannot improve best
        if (curEn > curEx) continue;

        uint ty = hh & 3u;
        if (ty == 3u) continue;                  // empty terminal
        if (ty == 2u) {                          // solid terminal
            if (curEn < bestT) { bestT = curEn; found = true; }
            continue;
        }
        if (ty == 1u) {                          // brick -> per-voxel DDA
            float th;
            if (brickDDAB(ro, rd, rdi, hh >> 2u, bs.brick, curMin, curSz, curEn, curEx, th)) {
                if (th < bestT) { bestT = th; found = true; }
            }
            continue;
        }
        // node
        uint ni = hh >> 2u;
        uint pl = uPayload[bs.node + ni];
        uint validMask = pl & 0xFFu;
        uint solidMask = (pl >> 8) & 0xFFu;
        uint cbase = uChildBase[bs.node + ni];
        // distance LOD: a node that projects to <= ~1px can be collapsed to its
        // solid content with no visible change. This is octree LOD in the
        // raymarch - distant solid subtrees stop descending, so far geometry
        // (terrain masses, big objects) costs a fraction of the steps.
        float pixAng = (2.0f * pc.a.x) / max(pc.a.w, 1.0f);
        if (curSz / max(curEn, 1e-3f) < 0.9f * pixAng) {
            if (((solidMask | validMask) != 0u) && curEn < bestT) {
                bestT = curEn; found = true;
            }
            continue;
        }
        float hsz = curSz * 0.5;
        float ten[8]; uint ctgt[8]; vec3 cmin_t[8]; float tex_t[8]; int cnt = 0;
        for (int o = 0; o < 8; ++o) {
            uint om = uint(1 << o);
            bool solid = ((solidMask & om) != 0u);
            bool valid = ((validMask & om) != 0u);
            if (!solid && !valid) continue;
            vec3 cmin_o = curMin + vec3((o & 1) != 0 ? hsz : 0.0,
                                        (o & 2) != 0 ? hsz : 0.0,
                                        (o & 4) != 0 ? hsz : 0.0);
            vec3 cmax_o = cmin_o + vec3(hsz);
            float te, tx;
            boxTSlab(ro, rd, cmin_o, cmax_o, te, tx);
            float tce = max(curEn, te);
            float tcx = min(curEx, tx);
            if (tce > tcx) continue;
            uint chh;
            if (solid) chh = 0xFFFFFFFEu;
            else {
                uint ch = uHandles[bs.child + cbase + uint(o)];
                if (ch == 0xFFFFFFFFu) continue;
                chh = (ch == 0xFFFFFFFEu) ? 0xFFFFFFFEu : ch;
            }
            ten[cnt] = tce; ctgt[cnt] = chh; cmin_t[cnt] = cmin_o; tex_t[cnt] = tcx; cnt++;
        }
        // sort descending by entry t so the LIFO stack pops nearest-first
        for (int a = 0; a < cnt; ++a)
            for (int b = a + 1; b < cnt; ++b)
                if (ten[b] > ten[a]) {
                    float ft = ten[a]; ten[a] = ten[b]; ten[b] = ft;
                    uint ut = ctgt[a]; ctgt[a] = ctgt[b]; ctgt[b] = ut;
                    vec3 vt = cmin_t[a]; cmin_t[a] = cmin_t[b]; cmin_t[b] = vt;
                    float xt = tex_t[a]; tex_t[a] = tex_t[b]; tex_t[b] = xt;
                }
        for (int a = 0; a < cnt; ++a) {
            if (sp < MAXS) {
                sh[sp] = ctgt[a]; smin[sp] = cmin_t[a]; ssz[sp] = hsz;
                se[sp] = ten[a]; sx[sp] = tex_t[a]; sp++;
            }
        }
    }
}

bool exactSVOHit(vec3 ro, vec3 rd, float tStart, float tEnd, out float tHit)
{
    vec3 rdi = 1.0 / rd;
    float W = pc.b.x;
    vec3 wmin = vec3(-W * 0.5);
    float chunkM = W / pc.b.z;
    int GN = int(pc.b.z);
    float t = tStart;
    vec3 p = ro + rd * t;
    vec3 cell = floor((p - wmin) / chunkM);
    vec3 stp = vec3(rd.x >= 0.0 ? 1.0 : -1.0, rd.y >= 0.0 ? 1.0 : -1.0, rd.z >= 0.0 ? 1.0 : -1.0);
    vec3 tDelta = abs(rdi) * chunkM;
    vec3 nextB;
    nextB.x = (stp.x > 0.0) ? (wmin.x + (cell.x + 1.0) * chunkM) : (wmin.x + cell.x * chunkM);
    nextB.y = (stp.y > 0.0) ? (wmin.y + (cell.y + 1.0) * chunkM) : (wmin.y + cell.y * chunkM);
    nextB.z = (stp.z > 0.0) ? (wmin.z + (cell.z + 1.0) * chunkM) : (wmin.z + cell.z * chunkM);
    vec3 tMax = (nextB - ro) * rdi;

    float bestT = 1e30f;
    bool found = false;
    for (int citer = 0; citer < 4096; ++citer) {
        if (t > tEnd) { tHit = bestT; return found; }
        if (found && t >= bestT) { tHit = bestT; return found; }
        ivec3 ci = ivec3(cell);
        if (ci.x >= 0 && ci.y >= 0 && ci.z >= 0 && ci.x < GN && ci.y < GN && ci.z < GN) {
            int idx = ci.z * GN * GN + ci.y * GN + ci.x;
            int root = uGrid[idx];
            if (root >= 0) {
                vec3 cmin = wmin + vec3(ci) * chunkM;
                float tce, tcx;
                boxTSlab(ro, rd, cmin, cmin + vec3(chunkM), tce, tcx);
                float tEn = max(t, tce);
                float tEx = min(tEnd, tcx);
                if (tEn <= tEx)
                    traverseSVONode(ro, rd, rdi, uint(root), chunkBases(idx), cmin, chunkM,
                                    tEn, tEx, bestT, found);
            }
        }
        if (tMax.x < tMax.y) {
            if (tMax.x < tMax.z) { t = tMax.x; tMax.x += tDelta.x; cell.x += stp.x; }
            else { t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; }
        } else {
            if (tMax.y < tMax.z) { t = tMax.y; tMax.y += tDelta.y; cell.y += stp.y; }
            else { t = tMax.z; tMax.z += tDelta.z; cell.z += stp.z; }
        }
    }
    tHit = bestT;
    return found;
}

float softShadow(vec3 ro, vec3 rd)
{
    // PCF soft shadows: 16-tap pattern over the exact SVO/DDA hits.
    // Binary shadows (0 or 1) create hard edges that look unrealistic;
    // PCF produces a penumbra proportional to the distance from the
    // shadow boundary, matching real-world occlusion.
    float shadow = 0.0;
    float t = 0.05;
    for (int i = 0; i < 16; ++i) {
        vec3 sp = ro + rd * t;
        float th;
        if (exactSVOHit(sp, rd, 0.05, 30.0, th))
            shadow += 1.0;
        else
            shadow += 0.5; // partial occlusion at distance
        t += 0.5;
        if (t > 20.0) break;
    }
    shadow /= 16.0;
    // Edge softening: smoothstep at the shadow boundary
    return clamp(1.0 - shadow, 0.0, 1.0);
}

vec3 brickAlbedo(vec3 p)
{
    vec3 wmin = vec3(-pc.b.x * 0.5);
    vec3 rel = p - wmin;
    float chunkM = pc.b.x / pc.b.z;
    ivec3 cc = ivec3(floor(rel / chunkM));
    cc = clamp(cc, ivec3(0), ivec3(int(pc.b.z) - 1));
    int ci = (cc.z * int(pc.b.z) + cc.y) * int(pc.b.z) + cc.x;
    int root = uGrid[ci];
    if (root == -1)
        return vec3(0.5);
    Bases bs = chunkBases(ci);
    uint h = uint(root);
    vec3 mn = wmin + vec3(cc) * chunkM;
    vec3 sz = vec3(chunkM);
    for (int guard = 0; guard < 12; ++guard) {
        if ((h & 3u) == 1u) {
            uint bi = h >> 2;
            float cellSz = sz.x / float(BRICK_N);
            vec3 g = clamp((p - mn) / cellSz - 0.5, vec3(0.0), vec3(BRICK_N - 1.001));
            ivec3 i0 = ivec3(g);
            uint vi = (bs.brick + bi) * BRICK_WORDS +
                      (uint(i0.z) * BRICK_N * BRICK_N + uint(i0.y) * BRICK_N +
                       uint(i0.x)) *
                          2;
            uint v = uBricks[vi];
            return vec3(float(v & 255u), float((v >> 8) & 255u), float((v >> 16) & 255u)) / 255.0;
        }
        if ((h & 3u) != 0u)
            break; // solid/empty terminal
        uint ni = h >> 2;
        vec3 halfS = sz * 0.5;
        vec3 r2 = p - mn;
        int oct = (r2.x >= halfS.x ? 1 : 0) | (r2.y >= halfS.y ? 2 : 0) |
                  (r2.z >= halfS.z ? 4 : 0);
        h = uHandles[bs.child + uChildBase[bs.node + ni] + oct];
        mn += vec3(oct & 1, (oct >> 1) & 1, (oct >> 2) & 1) * halfS;
        sz = halfS;
    }
    return vec3(0.5);
}

vec2 brickReflectivity(vec3 p)
{
    vec3 wmin = vec3(-pc.b.x * 0.5);
    vec3 rel = p - wmin;
    float chunkM = pc.b.x / pc.b.z;
    ivec3 cc = ivec3(floor(rel / chunkM));
    cc = clamp(cc, ivec3(0), ivec3(int(pc.b.z) - 1));
    int ci = (cc.z * int(pc.b.z) + cc.y) * int(pc.b.z) + cc.x;
    int root = uGrid[ci];
    if (root == -1)
        return vec2(0.15, 0.9);
    Bases bs = chunkBases(ci);
    uint h = uint(root);
    vec3 mn = wmin + vec3(cc) * chunkM;
    vec3 sz = vec3(chunkM);
    for (int guard = 0; guard < 12; ++guard) {
        if ((h & 3u) == 1u) {
            uint bi = h >> 2;
            float cellSz = sz.x / float(BRICK_N);
            vec3 g = clamp((p - mn) / cellSz - 0.5, vec3(0.0), vec3(BRICK_N - 1.001));
            ivec3 i0 = ivec3(g);
            uint vi = (bs.brick + bi) * BRICK_WORDS +
                      (uint(i0.z) * BRICK_N * BRICK_N + uint(i0.y) * BRICK_N +
                       uint(i0.x)) *
                          2 + 1;
            uint v = uBricks[vi];
            float refl = float((v >> 8) & 255u) / 255.0;
            float rough = float((v >> 16) & 255u) / 255.0;
            return vec2(refl, rough);
        }
        if ((h & 3u) != 0u)
            break;
        uint ni = h >> 2;
        vec3 halfS = sz * 0.5;
        vec3 r2 = p - mn;
        int oct = (r2.x >= halfS.x ? 1 : 0) | (r2.y >= halfS.y ? 2 : 0) |
                  (r2.z >= halfS.z ? 4 : 0);
        h = uHandles[bs.child + uChildBase[bs.node + ni] + oct];
        mn += vec3(oct & 1, (oct >> 1) & 1, (oct >> 2) & 1) * halfS;
        sz = halfS;
    }
    return vec2(0.15, 0.9);
}

float sceneMap(vec3 p) { return map(p); }

// Sky transmission along the bent normal: 1 = open sky, 0.05 = fully
// enclosed. Used to stop the sky/IBL ambient from washing out caves.
float skyVisibilitySvo(vec3 p, vec3 bent)
{
    vec3 dir = normalize(mix(bent, vec3(0.0, 1.0, 0.0), 0.65));
    float th;
    return exactSVOHit(p + dir * 0.25, dir, 0.05, 24.0, th) ? 0.05 : 1.0;
}

float lightVisibilitySvo(vec3 ro, vec3 rd, float maxDist)
{
    float th;
    return exactSVOHit(ro, normalize(rd), 0.05, maxDist, th) ? 0.0 : 1.0;
}
// multi-scale SDF ambient occlusion with bent normal
void sdfAO(vec3 p, vec3 n, out float ao, out vec3 bent)
{
    const float rad[3] = float[3](0.14, 0.45, 1.25);
    vec3 tv = cross(n, vec3(0.0001, 1.0, 0.0001));
    vec3 tang = normalize(tv);
    vec3 bitan = normalize(cross(n, tang));
    float occ = 0.0, wsum = 0.0;
    vec3 bd = n * 0.5;
    for (int ring = 0; ring < 3; ++ring) {
        float r = rad[ring];
        for (int a = 0; a < 4; ++a) {
            float ang = float(a) * 1.5708 + float(ring) * 0.785;
            vec3 dir = normalize(n * 0.85 + (cos(ang) * tang + sin(ang) * bitan) * 0.7);
            float s = sceneMap(p + dir * r);
            float fall = clamp(1.0 - s / r, 0.0, 1.0);
            fall = fall * fall * (3.0 - 2.0 * fall);
            float w = 1.0 / (1.0 + fall * fall * 4.0);
            occ += w * fall;
            wsum += w;
            bd += dir * w * (1.0 - fall);
        }
    }
    ao = clamp(1.0 - 0.85 * occ / max(wsum, 1e-4), 0.0, 1.0);
    bent = normalize(bd);
}

// shaded submerged terrain floor, reflected by the water surface. Purely
// terrain-derived (heightfield normal, palette material, terrain-only shadow)
// so the water's base look never changes when objects are added or removed.
vec3 shadeFloor(vec3 q, vec3 r)
{
    gTexOv = 0.0; // terrain/water reflections never carry a per-cell override
    uint mId = heightMatNearest(q.xz);
    vec3 n = calcNormal(q);
    float sh = ((gRenderFlags & 2) != 0) ? softShadowTerrain(q + n * 0.3, kSunDir) : 1.0;
    float ndl = max(dot(n, kSunDir), 0.0);
    vec3 alb = kPalette[mId];
    vec2 rr = kMatRefl[mId];
    alb = detailAlbedo(alb, q, n, mId);
    n = detailNormal(n, q, mId);
    vec3 V = -r;
    vec3 h = normalize(kSunDir + V);
    float vdh = max(dot(V, h), 0.0);
    float rough = clamp(rr.y, 0.05, 1.0);
    vec3 f0 = vec3(0.04) + vec3(rr.x) * 0.70;
    vec3 F = fresnelSchlick(f0, vdh);
    float fAvg = (F.r + F.g + F.b) * 0.3333;
    vec3 spec = pbrSpec(n, V, kSunDir, f0, rough);
    vec3 amb = skyIrradiance(n) * 0.5 + moonLight(n, 1.0);
    // IBL: environment contribution for realistic ambient fill
    vec3 ibl = iblContribution(n, V, f0, rough) * 0.5;
    vec3 col = alb * (1.0 - fAvg) * (sunCol() * ndl * sh + amb + ibl)
         + spec * sunCol() * ndl * sh;
    col += emissiveTerm(q, n, mId, alb);
    return col;
}
vec3 shadeTerrain(vec3 p, vec3 rd, vec3 alb, vec2 rr, vec3 ro)
{
    gTexOv = float(brickTexByte(p)); // per-cell texture override (0 = material slot)
    uint mId = getMaterialId(p);
    vec3 n = calcNormal(p);
    alb = detailAlbedo(alb, p, n, mId);
    n = detailNormal(n, p, mId);
    float sh = ((gRenderFlags & 2) != 0) ? softShadow(p + n * 0.35, kSunDir) : 1.0;

    float ao = 1.0;
    vec3 bent = n;
    if ((gRenderFlags & 1) != 0)
        sdfAO(p, n, ao, bent);

    // Bit 8 = enclosed-space sky occlusion: 0 = open sky, 1 = fully enclosed.
    // Daylight ambient is scaled down hard in enclosed space and a dim,
    // albedo-scaled fill replaces it, so caves stop reading as open-sky
    // daylight without collapsing to black.
    float enclosed = 1.0 - ((gRenderFlags & 256) != 0
                            ? skyVisibilitySvo(p, bent) : 1.0);
    // Same carve-aware closure as common_splat.glsl: the SDF fields behind the
    // carve know it, and the product of (1-ao)*(1-sh) isolates "no direct
    // light AND no local sky exposure".
    enclosed = max(enclosed, aoShEnclosure(ao, sh));
    float skyAmb = mix(1.0, 0.16, enclosed);
    float skyIbl = mix(1.0, 0.04, enclosed);

    applyFlora(p, rd, ro, mId, false, 0.0, alb, n, sh, ao);

    float ndl = max(dot(n, kSunDir), 0.0);

    vec3 amb = skyIrradiance(bent) * (0.12 + 0.14 * ao)
               * (1.0 + 0.8 * clamp(n.y, 0.0, 1.0)) * skyAmb * dayAmbient(enclosed);
    // Moon takes over from the sun at night; scaled by skyAmb so a cave still
    // gets almost none of it (the lamp inside is what should read).
    amb += moonLight(n, ao) * skyAmb;
    float fold = clamp(-n.y, 0.0, 1.0);
    // Indirect term - the exact twin of common_splat.glsl's, and the two must
    // stay textually identical: same volume, same gain, same fallback, so the
    // backends cannot disagree about what "indirect light" means. See the
    // long note in common_splat.glsl before changing either (in particular:
    // the zero-volume fallback is the bit-exact OFF state, and a ceiling halo
    // would be a reason to drop the fallback, not to retune the gain).
    vec3 irr = irradianceVolume(p);
    // daylight takes the lamps' share of the bounce too, back to the stand-in
    vec3 standIn = (alb * 0.65 + vec3(0.10, 0.09, 0.07)) * fold * groundBounceLight();
    vec3 bounce = (any(greaterThan(irr, vec3(0.0)))
                       ? mix(standIn, alb * irr, lampGain(enclosed))
                       : standIn) * (0.3 + 0.7 * ao) * skyAmb;

    vec3 V = -rd;
    vec3 h = normalize(kSunDir + V);
    float vdh = max(dot(V, h), 0.0);
    float rough = clamp(rr.y, 0.05, 1.0);
    vec3 f0 = vec3(0.04) + vec3(rr.x) * 0.70;
    vec3 F = fresnelSchlick(f0, vdh);
    float fAvg = (F.r + F.g + F.b) * 0.3333;
    vec3 spec = pbrSpec(n, V, kSunDir, f0, rough);

    // IBL: image-based lighting contribution for realistic ambient
    vec3 ibl = iblContribution(n, V, f0, rough) * (0.12 + 0.14 * ao) * skyIbl;

    vec3 col = alb * (1.0 - fAvg) * (sunCol() * ndl * sh + amb + bounce + ibl)
             + spec * sunCol() * ndl * sh
             + spec * alb * 0.30 * sunCol() * sh; // albedo-scale multi-scatter compensation

    // Enclosed-space fill (see common_splat.glsl's twin for the rationale).
    col += alb * vec3(0.075, 0.080, 0.090) * enclosed * (0.35 + 0.65 * ao);

    // backlit foliage translucency (canopy scatters light through leaves)
    if ((gRenderFlags & 4) != 0 && mId == 8u) {
        float back = pow(1.0 - max(dot(n, kSunDir), 0.0), 2.0);
        float thick = clamp(0.5 - sceneMap(p + n * 0.3) * 2.0, 0.0, 1.0);
        col += alb * sunCol() * back * (1.0 - thick * 0.85) * 0.38;
    }

    // Subsurface scattering for foliage: light transport through thin surfaces
    if ((gRenderFlags & 4) != 0 && mId == 8u) {
        float thickness = clamp(0.5 - sceneMap(p + n * 0.3) * 2.0, 0.0, 1.0);
        float sss = pow(max(1.0 - dot(-rd, n), 0.0), 2.0) * thickness;
        vec3 sssColor = vec3(0.4, 0.7, 0.2) * sss * 0.40; // green-tinted SSS
        col += sssColor * sunCol() * ndl * sh;
    }

    if (p.y < kWaterLevel && underWater(p.xz) && !gUnderwater) {
        float depth = kWaterLevel - p.y;
        col *= exp(-depth * vec3(0.35, 0.18, 0.12) * 3.0);
        col = mix(col, vec3(0.05, 0.14, 0.13), clamp(depth * 0.8, 0.0, 0.85));
        // refracted-sun caustics on the bed (shared with the splat backend)
        col += sunCol() * causticAt(p.xz, pc.misc.y) * ndl * sh
               * 0.25 * exp(-depth * 0.55);
    }
    col += applyLights(p, n, V, rr, alb, enclosed);
    col += emissiveTerm(p, n, mId, alb);
    return col;
}