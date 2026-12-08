#version 460
#extension GL_GOOGLE_include_directive : require
#ifdef VF_MOBILE
#extension GL_EXT_demote_to_helper_invocation : require
#define discard demote
#define VF_MICRO_CHEAP_LIGHT 1
#endif
// A binary glTF model's surface (glb_mesh.vert). Writes the G-buffer the other
// micro paths write (hdr / gpos / gnorm, hit type 2) and is lit by the same
// model; colour and normal come from the file.

#include "micro_shade.glsl"

layout(early_fragment_tests) in;

// the world's own surface, from before any mesh drew (see micro_mesh.frag)
layout(set = 0, binding = 41, rgba16f) uniform readonly highp image2D uSceneGPos;

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec4 vColor;
layout(location = 3) in float vAo;

void main()
{
    const int w = int(pc.b.z + 0.5);
    kSunDir = normalize(pc.sunDir.xyz);
    gRenderFlags = int(pc.misc.x + 0.5);
    gTexOv = 0.0;
#ifdef VF_MICRO_CHEAP_LIGHT
    gMicroBakedAo = vAo;
#endif

    const ivec2 pix = ivec2(gl_FragCoord.xy);
    const vec3 ro = pc.camPos.xyz;
    const vec3 p = vWorld;
    const vec3 rd = normalize(p - ro);
    gUnderwater = ((gRenderFlags & 8) != 0) && ro.y < kWaterLevel && underWater(ro.xz);
    if (gUnderwater && p.y > kWaterLevel + 0.01)
        discard;

    // nearer than the world wins; the slack keeps soles standing on the ground
    const vec4 gp = imageLoad(uSceneGPos, pix);
    const float sceneT = dot(gp.xyz - ro, rd);
    const bool sceneHasGeometry = !(gp.xyz == vec3(0.0)) && sceneT > 0.0;
    if (sceneHasGeometry && length(p - ro) >= sceneT - 0.5 * wt.uWorlds[w].geo.x)
        discard;

    vec3 n = normalize(vNormal);
    const vec3 albedo = vColor.rgb * vColor.rgb;
    const vec2 rr = vec2(0.0, vColor.a);

    gMeshSun = -1.0;
    gMeshAo = vAo;
    gGivenAo = vAo;
    vec3 col = shadeMicroLit(w, p, p, n, rd, albedo, rr, 0u);
    // The fur cards over this surface take more of the sky than a micro
    // object's skin does (fur_composite.comp): without the difference made up,
    // the body shows as dark speckles between them. Only as far as the sky is
    // in sight, so the barn stays dim.
    // (greyed: the clear sky's own blue turned cream wool slate)
    const vec3 sky = skyIrradiance(n);
    const vec3 fill = mix(sky, vec3(dot(sky, vec3(0.30, 0.55, 0.15))) * vec3(1.08, 1.0, 0.88), 0.8);
    col += albedo * fill * (0.20 + 0.20 * vAo) * skyVisibilitySvo(p, n);

    imageStore(uOutHdr, pix, vec4(col, 1.0));
    imageStore(uOutGPos, pix, vec4(p, 2.0));
    imageStore(uOutGNorm, pix, vec4(n, 0.0));
}
