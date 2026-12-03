#version 460
#extension GL_GOOGLE_include_directive : require
// Voxelforge Gaussian-surfel rasterizer (vertex stage).
// One instanced TRIANGLE_STRIP quad (4 verts) per surfel; surfel data comes
// from the chunk-sorted SSBO, indexed by gl_InstanceIndex (the draw's
// firstInstance is the chunk's start index, so one vkCmdDraw per chunk).
// The quad is the surfel disk's in-plane bounding box; the fragment shader
// does the exact ray/disk intersection, kernel falloff and plane depth.

#include "common_surfel.glsl"

layout(set = 0, binding = 0) readonly buffer Surfels {
    Surfel uSurfels[];
};

// compaction indirection: slot -> surfel index. Identity-filled at upload;
// the GPU cull pre-pass (splat_cull.comp) rewrites each chunk's range with
// only the surviving surfel indices, so the indirect draws consume fewer
// instances for the same image.
layout(set = 0, binding = 4) readonly buffer Compact {
    uint uCompact[];
};

layout(push_constant) uniform PC {
    vec4 camPos;
    vec4 camRight;
    vec4 camUp;
    vec4 camFwd;
    vec4 a; // tanHalfFov, aspect, extentX, extentY
    vec4 b; // worldSize, voxelSize, gridN, frameIdx
    vec4 sunDir;
    vec4 misc; // x=renderFlags, y=animTime, z=tonemapLook, w=exposure
} pc;

// quad extent mirror of the fragment UBO (z lane); flushed per record.
layout(std140, set = 0, binding = 3) uniform SplatUBO {
    vec4 uSplat;  // x=buried, y=sigma2 (fragment), z=quad extent, w=debug mode
    vec4 uSplat2; // x=radius scale (hotkeys [/]), y=opacity, z/w=spare
    vec4 uSplat3; // x=base-seal alpha threshold (VF_SPLAT_SEAL_ALPHA), yzw=spare
} sp;

// Live trackball rotation (drag preview): only surfels whose packed layer ID
// matches uRotRow2.w move. uRot.x enables the preview; rows 0..2 are the
// relative old-absolute -> new-absolute transform, and uMove carries the
// optional Move-mode world translation.
layout(std140, set = 0, binding = 14) uniform RotUBO {
    vec4 uRot;        // x = enabled, yzw = pivot (world m)
    vec4 uRotRow0;    // rotation matrix rows (3x3, row-major)
    vec4 uRotRow1;
    vec4 uRotRow2;    // xyz = third matrix column; w = target layer ID
    vec4 uMove;       // xyz = optional world translation for Move mode
} rp;

layout(location = 0) out vec3 vCenter;
layout(location = 1) out vec3 vT;
layout(location = 2) out vec3 vB;
layout(location = 3) out vec3 vN;
layout(location = 4) out vec2 vRadii;
layout(location = 5) out vec4 vMat;   // mat, refl, rough, aoB(+2 if water)
layout(location = 6) out vec3 vView;  // cornerWorld - camPos (ray, perspective-correct)
layout(location = 7) out float vFace; // dot(n, camPos-c): <0 would-collapse
layout(location = 8) out vec4 vShade; // xyz = baked bent normal, w = baked shadow
layout(location = 9) out float vTex;  // per-surfel texture override (0 = material slot)
layout(location = 10) flat out float vSoft; // how far this lone disk fades, 0..1
layout(constant_id = 1) const int PASS_MODE = 0; // see splat.frag
layout(constant_id = 2) const int FLOAT_DEPTH = 0; // the depth buffer is a float one
const float kLoneReach = 0.8; // the same constant as splat.frag

layout(constant_id = 0) const int SKY_MODE = 0;

void main()
{
    if (SKY_MODE == 1) {
        // fullscreen triangle: NDC corners (-1,-1), (3,-1), (-1,3); the
        // interpolated vView is the exact per-pixel view direction.
        vec2 ndc = vec2(gl_VertexIndex == 1 ? 3.0 : -1.0,
                        gl_VertexIndex == 2 ? 3.0 : -1.0);
        vView = pc.camFwd.xyz + ndc.x * pc.a.x * pc.a.y * pc.camRight.xyz
                                - ndc.y * pc.a.x * pc.camUp.xyz;
        vCenter = vec3(0.0); vT = vec3(1.0, 0.0, 0.0); vB = vec3(0.0, 0.0, 1.0);
        vN = vec3(0.0, 1.0, 0.0); vRadii = vec2(1.0); vMat = vec4(0.0); vFace = 1.0;
        vShade = vec4(0.0, 1.0, 0.0, 1.0);
        vTex = 0.0;
        vSoft = 0.0;
        gl_Position = vec4(ndc, 0.5, 1.0);
        return;
    }
    // The depth prepass and the coverage pass (PASS_MODE 3) draw BEFORE this
    // frame's cull has written uCompact, so the list there still describes the
    // previous view: they read the whole chunk run instead. Through the list
    // they missed what a turn had just brought into view, and the EQUAL-tested
    // base pass then left the sky showing through it for a frame.
    const uint index = PASS_MODE == 3 ? uint(gl_InstanceIndex) : uCompact[gl_InstanceIndex];
    Surfel s = uSurfels[index];
    vec3 c = s.pos_rU.xyz;
    vec3 n = normalize(s.normal_rV.xyz);

    // Exact per-layer preview. Other object files, terrain, water and unowned
    // live geometry share neither the target ID nor the transform.
    if (rp.uRot.x > 0.5 &&
        surfelBelongsToLayer(s.mat_ao.w, uint(max(0.0, rp.uRotRow2.w)))) {
        mat3 R = mat3(rp.uRotRow0.xyz, rp.uRotRow1.xyz, rp.uRotRow2.xyz);
        c = rp.uRot.yzw + R * (c - rp.uRot.yzw) + rp.uMove.xyz;
        n = R * n;
        s.bent_sh.xyz = R * s.bent_sh.xyz;
        s.tan_aspect.xyz = R * s.tan_aspect.xyz;
    }
    // Footprint frame: the bake stores an in-plane tangent for anisotropic
    // disks (radiusU stretches along it); isotropic surfels store xyz == 0,
    // for which a derived orthonormal frame is used. Either way the frame
    // matches the baked disk.
    vec3 tProj = s.tan_aspect.xyz - n * dot(s.tan_aspect.xyz, n);
    vec3 t;
    if (dot(tProj, tProj) < 1e-8) {
        vec3 up = abs(n.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        t = normalize(cross(n, up));
    } else {
        t = normalize(tProj);
    }
    vec3 b = normalize(cross(n, t));
    // runtime radius scale (hotkeys [/]): grows/shrinks disk AND quad
    // together (vRadii carries the scaled radii so d2 stays consistent)
    float rScale = clamp(sp.uSplat2.x, 0.5, 2.0);
    float rU = max(s.pos_rU.w, 1e-4) * rScale;
    float rV = max(s.normal_rV.w, 1e-4) * rScale;

    // Opaque surfels are single-sided: backfaces collapse to a zero-area
    // quad (reliably culled). Skipped in debug views, when the camera is
    // buried inside solid (uSplat.x), and for foliage (mat 8) + roof slabs
    // (mat 7): leaf shells are sparse, so the far side must still cover
    // sightlines through near-side gaps (SVO hits both sides
    // indiscriminately); stepped roof slabs are thin shells whose top faces
    // collapse when viewed from below the eaves, leaving see-through slits
    // between steps unless both sides render.
    float facing = dot(n, pc.camPos.xyz - c);
    bool exact = surfelIsExactFace(s.mat_ao.x);
    bool foliage = abs(s.mat_ao.x - 8.0) < 0.5;
    // a face square is closed geometry: its backface never has to cover a gap
    bool thinShell = !exact && (foliage || abs(s.mat_ao.x - 7.0) < 0.5);
    vec2 corner = vec2((gl_VertexIndex & 1) == 0 ? -1.0 : 1.0,
                       (gl_VertexIndex & 2) == 0 ? -1.0 : 1.0);
    float extent = max(sp.uSplat.z, 1.0);
    // How lonely the disk is: the fraction of tan_aspect.w (surfelLoneFraction
    // in surfelize.hpp, 0.1 per level, three levels). Disks only a few pixels
    // wide stay solid: nobody sees their rim, and fading them is what costs.
    float tex = floor(s.tan_aspect.w + 0.02);
    float depth = max(dot(c - pc.camPos.xyz, pc.camFwd.xyz), 0.1);
    float pixels = max(rU, rV) * 0.5 * pc.a.w / (pc.a.x * depth);
    float soft = sp.uSplat3.w * smoothstep(3.0, 6.0, pixels) *
                 clamp(floor((s.tan_aspect.w - tex) * 10.0 + 0.5) / 3.0, 0.0, 1.0);
    // the rim pass ends where the Gaussian has all but died out
    if (PASS_MODE == 6)
        extent *= mix(1.0, kLoneReach, soft);
    vec3 q = c + (t * (corner.x * rU) + b * (corner.y * rV)) * extent;
    if (exact) {
        // the quad IS the face; the radii only keep the fragment's disk test
        // true everywhere on it
        float h = kExactFaceHalf * pc.b.y;
        q = c + (t * corner.x + b * corner.y) * h;
        rU = rV = 2.0 * h;
        soft = 0.0;
    }
    if (facing < 0.0 && sp.uSplat.w < 0.5 && sp.uSplat.x < 0.5 && !thinShell)
        q = c;

    vCenter = c;
    vT = t;
    vB = b;
    vN = n;
    vRadii = vec2(rU, rV);
    vMat = s.mat_ao;
    vFace = facing;
    vShade = s.bent_sh;
    vTex = tex; // per-cell texture override (phase 2)
    vSoft = soft;
    // the rim pass draws nothing but lone disks, and the solid passes nothing
    // of a disk that has no solid part left
    if (PASS_MODE == 6 ? soft <= 0.0 : (PASS_MODE != 5 && soft > 0.999))
        q = c;
    vView = q - pc.camPos.xyz;

    // Manual projection with the shared camera convention. w = view depth
    // EXACTLY (no near-plane clamp): the GPU clips near-straddling quads
    // itself, which is exact; clamping w > 0 smears behind-camera corners
    // across the whole screen (giant blob artefacts when looking up past
    // nearby geometry). Fully-behind quads are culled by the clipper.
    // NDC z is any monotonic function of view depth (only relative order
    // matters - the fragment shader overwrites depth with the exact plane
    // hit anyway).
    vec3 rel = q - pc.camPos.xyz;
    float vz = dot(rel, pc.camFwd.xyz);
    float vx = dot(rel, pc.camRight.xyz);
    float vy = dot(rel, pc.camUp.xyz);
    float w = vz;
    vec2 ndc = vec2(vx / (w * pc.a.x * pc.a.y), -vy / (w * pc.a.x));
    // DEAD END, measured 2026-10-21: the depth was tried FLAT at the surfel's
    // centre (z/w = depC at every corner, so the winner would be the surfel
    // whose CENTRE is nearest - Voronoi ownership). It does not help: the
    // near-black mask at the tree view went 21,703 -> 22,526 px at 640x400
    // and 94,116 -> 97,090 px at 1280x800, i.e. slightly WORSE, with 8,179
    // new sky pixels. The ranking metric is therefore not what makes the
    // canopy dark, and the plane depth stays.
    //
    // A flat per-quad depth is also systematically NEARER than the true
    // surface depth for a tilted disk (by up to rMax*sin(tilt)), which would
    // have pulled the water plane toward the camera and let it occlude the
    // shore it should be behind. The plane depth is the water's true depth.
    float dep = 1.0 - exp(-max(vz, 0.0) * 0.02);
    // The band passes sit uSplat2.z / 2 in front of the prepass depth. With
    // 24-bit depth the rasterizer's depth bias does that; a float buffer scales
    // that bias with the depth value, so there the offset is applied here.
    if (FLOAT_DEPTH == 1 && (PASS_MODE == 1 || PASS_MODE == 6))
        dep = max(dep - 0.5 * sp.uSplat2.z, 0.0);
    gl_Position = vec4(ndc * w, dep * w, w);
}
