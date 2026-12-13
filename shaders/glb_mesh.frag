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

// The model's own material textures (set 1, bound per world at draw time):
// base colour (sRGB) and tangent-space normal (linear). Untextured models
// bind a 1x1 white / flat-normal dummy, so the multiplies below are identity.
layout(set = 1, binding = 0) uniform sampler2D uAlbedo;
layout(set = 1, binding = 1) uniform sampler2D uNormal;

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec4 vColor;
layout(location = 3) in float vAo;
layout(location = 4) in vec2 vUV;
layout(location = 5) in vec4 vTangent; // xyz tangent, w = handedness sign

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
    vec3 albedo = vColor.rgb * vColor.rgb * texture(uAlbedo, vUV).rgb;
    // Tangent-space normal detail through the file's own vertex tangents
    // (interpolated, hence stable at every distance). Both derivative-frame
    // forms tried before this (height-gradient, then cotangent) built the
    // frame per-pixel from screen derivatives and turned close-up skin
    // into camouflage blotches - the frame flipped per texel where the
    // surface curves. Models without tangents keep the vertex normal.
    {
        vec3 mapN = normalize(texture(uNormal, vUV).rgb * 2.0 - 1.0);
        mapN = normalize(vec3(mapN.xy * 0.5, mapN.z));
        vec3 T = vTangent.xyz;
        if (dot(T, T) > 1e-6) {
            T = normalize(T - n * dot(n, T));
            const vec3 B = cross(n, T) * (vTangent.w < 0.0 ? -1.0 : 1.0);
            n = normalize(T * mapN.x + B * mapN.y + n * mapN.z);
        }
    }
    const vec2 rr = vec2(0.0, vColor.a);

    gMeshSun = -1.0;
    gSkipOwnShadow = 1.0; // our field is a coarse collision box, not geometry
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
