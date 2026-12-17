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
// The studio's reference picture (set 2; the 1x1 black dummy when none).
layout(set = 2, binding = 0) uniform sampler2D uRef;

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec4 vColor;
layout(location = 3) in float vAo;
layout(location = 4) in vec2 vUV;
layout(location = 5) in vec4 vTangent; // xyz tangent, w = handedness sign
layout(location = 6) in float vSkin;    // 0..1: skin, shaded as skin
layout(location = 7) in vec3 vRefH;     // homogeneous reference picture coords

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
    // The studio's reference picture projected onto the rest surface: mix 0
    // leaves the albedo untouched. Faded where the surface turns away from
    // the reference camera, so the back of the head does not carry the face.
    {
        const vec4 refInfo = wt.uWorlds[w].refInfo;
        if (refInfo.x > 1e-4 && abs(vRefH.z) > 1e-5) {
            const vec2 ruv = vRefH.xy / vRefH.z;
            if (all(greaterThanEqual(ruv, vec2(0.0))) && all(lessThanEqual(ruv, vec2(1.0)))) {
                vec3 c = texture(uRef, ruv).rgb;
                // display-referred sRGB -> the linear albedo the lighting wants
                c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)),
                        step(vec3(0.04045), c));
                const float facing =
                    dot(normalize(vNormal), normalize(refInfo.yzw - p));
                const float wMix =
                    clamp(refInfo.x, 0.0, 1.0) * smoothstep(-0.05, 0.20, facing);
                albedo = mix(albedo, c, wMix);
            }
        }
    }
    // Tangent-space normal detail through the file's own vertex tangents
    // (interpolated, hence stable at every distance). Both derivative-frame
    // forms tried before this (height-gradient, then cotangent) built the
    // frame per-pixel from screen derivatives and turned close-up skin
    // into camouflage blotches - the frame flipped per texel where the
    // surface curves. Models without tangents keep the vertex normal.
    const bool eyeball = vSkin < 0.0 && vSkin > -1.5;
    const bool hair = vSkin <= -1.5;
    // a strand runs across its own tangent (u goes over the ribbon)
    const vec3 strand = hair && dot(vTangent.xyz, vTangent.xyz) > 1e-6
                            ? normalize(cross(n, normalize(vTangent.xyz)))
                            : vec3(0.0, 1.0, 0.0);
    if (!hair) {
        vec3 mapN = normalize(texture(uNormal, vUV).rgb * 2.0 - 1.0);
        // (on skin barely at all: the file's relief was made for the face its
        // scan came with, and showed as blotches under the one painted now)
        mapN = eyeball ? vec3(0.0, 0.0, 1.0)
                           : normalize(vec3(mapN.xy * mix(0.5, 0.08, vSkin), mapN.z));
        vec3 T = vTangent.xyz;
        if (dot(T, T) > 1e-6) {
            T = normalize(T - n * dot(n, T));
            const vec3 B = cross(n, T) * (vTangent.w < 0.0 ? -1.0 : 1.0);
            n = normalize(T * mapN.x + B * mapN.y + n * mapN.z);
        }
    }
    // skin is not as matt as cloth: a little sheen, as of damp skin
    const vec2 rr = vec2(0.0, eyeball ? 0.14 : hair ? 0.85 : mix(vColor.a, 0.52, vSkin));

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
    const float open = skyVisibilitySvo(p, n);
    col += albedo * fill * (0.20 + 0.20 * vAo) * open;
    // light that has gone into skin and come out again: shadows on a face are
    // softer and a shade redder than on cloth
    col += max(vSkin, 0.0) * albedo * fill * vec3(0.30, 0.24, 0.22) * (0.35 + 0.65 * open);

    // Hair shines along the strand, not as a surface (Kajiya and Kay): a
    // narrow pale glint and a wider one in the hair's own colour, shifted
    // against each other and broken up from strand to strand.
    if (hair) {
        const vec3 hairBase = col;
        const vec3 V = -rd;
        // The reference-matched hair colour/contrast response is calibrated
        // against the studio stills' lamps. Keep the game's hair lighting
        // exactly as before (lightPosRadius[0].w < 0 marks the studio set).
        const bool studioHair = lights.lightCount > 0 && lights.lightPosRadius[0].w < 0.0;
        // The strand colour is dark brown; brightening every sheen/glint lobe
        // by the full albedo turned it red-orange under the warm studio lamp.
        // A slightly cool neutral tint keeps the highlights in the same hue as
        // the cool-brown reference while the diffuse still carries the locks'
        // photographed variation.
        const float hairY = dot(albedo, vec3(0.30, 0.59, 0.11));
        const vec3 hairLit = studioHair
                                 ? mix(albedo, vec3(hairY) * vec3(0.96, 1.0, 1.03), 0.50)
                                 : albedo;
        const float jitter = fract(sin(floor(vUV.x * 8192.0) * 12.9898) * 43758.5453) * 0.55 - 0.275;
        const vec3 H = normalize(kSunDir + V);
        const float a = dot(normalize(strand + n * (-0.06 + 0.16 * jitter)), H);
        const float b = dot(normalize(strand + n * (0.14 + 0.16 * jitter)), H);
        const float glint = pow(max(1.0 - a * a, 0.0), 55.0);
        const float sheen = pow(max(1.0 - b * b, 0.0), 11.0);
        // (the dark shell under the strands does not gleam: it is baked shut)
        const float side = smoothstep(-0.25, 0.55, dot(n, kSunDir)) * smoothstep(0.58, 0.64, vAo);
        col += sunCol() * gLitSun * side * vAo *
               ((studioHair ? vec3(0.12, 0.125, 0.135) : vec3(0.14)) * glint +
                hairLit * (studioHair ? 0.85 : 0.95) * sheen);
        const vec3 Hs = normalize(vec3(0.0, 1.0, 0.0) + V);
        const float c = dot(normalize(strand + n * (0.10 * jitter)), Hs);
        // the sky's own gloss: in the shade the hair still gleams
        col += fill * (0.35 + 0.65 * open) * vAo * smoothstep(0.58, 0.64, vAo) *
               ((studioHair ? vec3(0.095, 0.100, 0.110) : vec3(0.11)) *
                    pow(max(1.0 - c * c, 0.0), 45.0) +
                hairLit * (studioHair ? 0.40 : 0.45) * pow(max(1.0 - c * c, 0.0), 10.0));
        // The animation studio's lamps (studioLamps) light the hair only as a
        // rough surface: they glint along the strands as the sun does. Only
        // there are lamps marked by a radius below zero, so the game is untouched.
        if (studioHair) {
            for (int i = 0; i < min(lights.lightCount, 8); ++i) {
                const float kind = lights.lightPosRadius[i].w;
                if (kind < -1.5 || kind > -0.5)
                    continue; // the ambient one
                const vec3 l = lights.lightPosRadius[i].xyz;
                const vec3 Hl = normalize(l + V);
                // (narrower and more broken up than the sun's: the pictures show
                // thin cool streaks, not a band)
                const float al = dot(normalize(strand + n * (-0.06 + 0.40 * jitter)), Hl);
                const float bl = dot(normalize(strand + n * (0.14 + 0.40 * jitter)), Hl);
                const float lit = smoothstep(-0.25, 0.55, dot(n, l)) * smoothstep(0.58, 0.64, vAo);
                col += lights.lightColorIntensity[i].rgb * lights.lightColorIntensity[i].w * lit * vAo *
                       ((hairLit * 0.85 + vec3(0.035, 0.038, 0.043)) *
                            pow(max(1.0 - al * al, 0.0), 140.0) +
                        hairLit * 0.55 * pow(max(1.0 - bl * bl, 0.0), 24.0));
            }
        }
        // Lift the diffuse mass toward the reference's medium-dark brown while
        // leaving the glint/sheen additions as they are: the earlier dark pass
        // matched hue (a/b) but left the crown and lengths near black.
        if (studioHair)
            col += hairBase * 0.42;
    }

    imageStore(uOutHdr, pix, vec4(col, 1.0));
    imageStore(uOutGPos, pix, vec4(p, 2.0));
    imageStore(uOutGNorm, pix, vec4(n, 0.0));
}
