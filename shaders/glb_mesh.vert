#version 460
#extension GL_GOOGLE_include_directive : require
// A binary glTF model drawn as its mesh (src/voxel/glb_mesh.hpp). No voxels:
// the surface, its normals and its colours are the file's. The object uses a
// row of the micro world table only for where it stands and how its bones are
// posed, so the gait drives it like any other animal.

#define VF_MICRO_VERTEX 1
#include "micro_rig.glsl"

// Per-world face animation (binding 15): [anim(jaw,yaw,pitch,lid), jaw
// anchor+radius, eyeL anchor+radius, eyeR anchor+radius] per world. Rest
// space centres from the model's own jaw/eye joints (zero radius = off).
layout(std430, set = 0, binding = 15) readonly buffer FaceTable { vec4 uFace[]; };

mat3 rotAxis(vec3 u, float a)
{
    const float c = cos(a), s = sin(a), ic = 1.0 - c;
    return mat3(c + u.x * u.x * ic, u.y * u.x * ic + u.z * s, u.z * u.x * ic - u.y * s,
                u.x * u.y * ic - u.z * s, c + u.y * u.y * ic, u.z * u.y * ic + u.x * s,
                u.x * u.z * ic + u.y * s, u.y * u.z * ic - u.x * s, c + u.z * u.z * ic);
}

vec3 faceEye(vec3 p, vec3 C, float R, mat3 Rg, float lid)
{
    const float wt = 1.0 - smoothstep(R * 0.35, R, length(p - C));
    if (wt <= 0.0)
        return p;
    vec3 q = C + Rg * (p - C);
    q.y = C.y + (q.y - C.y) * lid;
    return mix(p, q, wt);
}

// GlbGpuVertex
layout(location = 0) in vec3 aPos;    // rest, in the rig's frame (m)
layout(location = 1) in vec4 aNormal; // snorm; w = ambient occlusion
layout(location = 2) in vec4 aColor;  // sqrt(linear albedo), roughness
layout(location = 3) in uvec4 aBone;
layout(location = 4) in vec4 aWeight; // the file's own skinning weights
layout(location = 5) in vec2 aUV;     // TEXCOORD_0, into the material textures
layout(location = 6) in vec4 aTangent; // xyz tangent, w = handedness sign
layout(location = 7) in vec4 aFace;    // x = the file's jaw weight (_JAW)
layout(location = 8) in vec4 aSmile;   // xyz = the offset at a full smile / kSmileReach
const float kSmileReach = 0.016;       // m (voxel::kGlbSmileReach)

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec4 vColor;
layout(location = 3) out float vAo;
layout(location = 4) out vec2 vUV;
layout(location = 5) out vec4 vTangent;
layout(location = 6) out float vSkin;
// Homogeneous coordinates of the studio's reference picture, from the REST
// vertex (see the block at the top of main()).
layout(location = 7) out vec3 vRefH;

// micro_mesh.vert's near clip distance: both write one depth attachment
const float kMeshNear = 0.02;

void main()
{
    const int w = int(pc.b.z + 0.5);
    vec3 restPos = aPos;
    mat3 eyeTurn = mat3(1.0);
    // Reference projection in REST space: the photographs are aligned with
    // the bind pose, so the picture's homogeneous coordinates come from aPos
    // (the untouched rest vertex) - pose, freeze and world placement do not
    // change where the picture lands on the surface.
    {
        const vec4 ap = vec4(aPos, 1.0);
        vRefH = vec3(dot(wt.uWorlds[w].refRow0, ap), dot(wt.uWorlds[w].refRow1, ap),
                     dot(wt.uWorlds[w].refRow2, ap));
    }
    // Face deformation in rest space: her file weights no verts to the jaw
    // or eye joints (every facial vert rides the head bone), so the jaw
    // hinge and eyeballs are posed here about their joint centres with
    // distance falloff, before skinning. Zero params = identity. Normals
    // are left unrotated (small angles; the shading difference is nil).
    // NOTE: the skinning branch below recomputes p from the rest position,
    // so the deformation must happen HERE, on the value fed to microRebone.
    {
        const vec4 f0 = uFace[w * 8 + 0];
        const vec3 jawC = uFace[w * 8 + 1].xyz;
        const float jawR = uFace[w * 8 + 1].w;
        const vec3 eyeL = uFace[w * 8 + 2].xyz;
        const float eyeLR = abs(uFace[w * 8 + 2].w);
        const vec3 eyeR = uFace[w * 8 + 3].xyz;
        const float eyeRR = abs(uFace[w * 8 + 3].w);
        // A negative radius: eyeballs of their own behind cut lids. The ball
        // turns as a whole and the skin round it hardly follows the gaze.
        const bool balls = uFace[w * 8 + 2].w < 0.0;
        const vec4 windV = uFace[w * 8 + 4];
        const vec4 headV = uFace[w * 8 + 5];
        // her smile, before the jaw opens: it moves lips, cheeks and lids
        const float smile = uFace[w * 8 + 6].x;
        if (smile > 1e-4) {
            restPos += aSmile.xyz * (kSmileReach * smile);
            // the lips part: the upper one rises, the lower one drops
            restPos.y += aSmile.w * 0.0115 * smile;
        }
        const float jawOpen = f0.x + 0.07 * smile;
        if (eyeLR > 0.0 && eyeRR > 0.0) {
            const vec3 lat = normalize(eyeR - eyeL);
            // A negative radius: the file paints the lower jaw itself
            // (a cut mouth), else the falloff about the joint guesses it.
            if (jawR != 0.0 && abs(jawOpen) > 1e-4) {
                const float wt =
                    jawR < 0.0 ? aFace.x
                               : 1.0 - smoothstep(jawR * 0.35, jawR, length(restPos - jawC));
                if (wt > 0.0)
                    restPos = mix(restPos, jawC + rotAxis(lat, jawOpen) * (restPos - jawC), wt);
            }
            if (abs(f0.y) > 1e-4 || abs(f0.z) > 1e-4 || f0.w < 0.999) {
                const float follow = balls ? 0.15 : 1.0;
                const mat3 Rg = rotAxis(vec3(0.0, 1.0, 0.0), f0.y * follow) *
                                rotAxis(lat, -f0.z * follow);
                if (aFace.z < 0.5) {
                    restPos = faceEye(restPos, eyeL, eyeLR, Rg, f0.w);
                    restPos = faceEye(restPos, eyeR, eyeRR, Rg, f0.w);
                } else {
                    const vec3 C = distance(aPos, eyeL) < distance(aPos, eyeR) ? eyeL : eyeR;
                    eyeTurn = rotAxis(vec3(0.0, 1.0, 0.0), f0.y) * rotAxis(lat, -f0.z);
                    restPos = C + eyeTurn * (aPos - C);
                }
            }
        }
        // Hair wind: verts in the head shell (below/behind the crown, face
        // front spared) ride gusts by their length below the crown.
        if (headV.w > 0.0 && windV.w > 0.0 && eyeLR > 0.0 && eyeRR > 0.0) {
            const vec3 headC = headV.xyz;
            const float headR = headV.w;
            const vec3 rel = restPos - headC;
            const float dist = length(rel);
            const vec3 fwd = normalize((eyeL + eyeR) * 0.5 - headC + vec3(1e-5));
            float wt = smoothstep(headR * 0.55, headR * 1.15, dist) *
                       (1.0 - smoothstep(headR * 1.7, headR * 2.4, dist));
            wt *= clamp(0.55 - dot(normalize(rel + vec3(1e-6)), fwd) * 0.75, 0.0, 1.0);
            const float len = clamp((headC.y + headR * 0.55 - restPos.y) /
                                        (headR * 2.2) + 0.25,
                                    0.0, 1.0);
            const float gust = 0.6 + 0.4 * sin(dot(restPos.xz, windV.xz) * 1.5 -
                                                 pc.misc.y * 2.4 + restPos.y * 6.0);
            restPos += windV.xyz * (gust * wt * len);
        }
    }
    vec3 p = restPos;
    vec3 n = eyeTurn * aNormal.xyz;
    const float sum = dot(aWeight, vec4(1.0));
    // bones.x is 0 until a pose moves one
    vec3 tan3 = aTangent.xyz;
    if (sum > 0.0 && int(wt.uWorlds[w].bones.x) > 0) {
        p = vec3(0.0);
        n = vec3(0.0);
        tan3 = vec3(0.0);
        for (int i = 0; i < 4; ++i) {
            if (aWeight[i] <= 0.0)
                continue;
            const float k = aWeight[i] / sum;
            p += microRebone(w, restPos, int(aBone[i])) * k;
            n += microDirRebone(w, eyeTurn * aNormal.xyz, int(aBone[i])) * k;
            tan3 += microDirRebone(w, aTangent.xyz, int(aBone[i])) * k;
        }
        if (dot(tan3, tan3) < 1e-8)
            tan3 = aTangent.xyz;
    }
    const vec3 world = microShadeFromBaked(w, p);
    vWorld = world;
    vNormal = microDirFromBaked(w, n);
    vColor = aColor;
    vAo = aNormal.w;
    vSkin = aFace.z > 0.5 ? -1.0 : aFace.w > 0.5 ? -2.0 : aFace.y; // -1: an eyeball, -2: hair
    vUV = aUV;
    vTangent = vec4(dot(tan3, tan3) > 1e-8 ? normalize(tan3) : tan3, aTangent.w);

    // the tracer's own projection (micro_mesh.vert)
    const vec3 d = world - pc.camPos.xyz;
    const float zc = dot(d, pc.camFwd.xyz);
    const float xc = dot(d, pc.camRight.xyz);
    const float yc = dot(d, pc.camUp.xyz);
    gl_Position = vec4(xc / (pc.a.x * pc.a.y), -yc / pc.a.x, zc - kMeshNear, zc);
}
