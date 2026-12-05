#version 460
// Tree leaf cards (fragment stage): the photo is cut out by its alpha, hidden
// behind whatever the world has already drawn, and depth tested against the
// other leaves. What survives goes into the targets of the card composite
// (fur_composite.comp) with a large alpha, so that it covers its pixel.

layout(set = 0, binding = 14, rgba16f) uniform readonly highp image2D uOutGPos;
layout(set = 0, binding = 22) uniform sampler2DArray uTexAtlas;

layout(push_constant) uniform PC {
    vec4 camPos;
    vec4 camRight;
    vec4 camUp;
    vec4 camFwd;
    vec4 a;
    vec4 b;
    vec4 sunDir;
    vec4 misc;
} pc;

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vN;
layout(location = 2) in vec2 vUV;
layout(location = 3) flat in vec4 vCard; // layer, openness, seed, -
layout(location = 4) flat in vec3 vTint;
layout(location = 5) in vec3 vSide;
layout(location = 6) in vec3 vFront;

layout(location = 0) out vec4 oA;
layout(location = 1) out vec4 oB;
layout(location = 2) out vec4 oC;
layout(location = 3) out vec4 oD;
layout(location = 4) out vec4 oE;

const float kCover = 6.0; // 1 - exp(-6): the composite's coverage is whole

// A length of trunk or limb: the flat card shaded and textured as a cylinder.
void barkMain(vec3 rd)
{
    const float u = clamp(vUV.x * 2.0 - 1.0, -0.999, 0.999);
    const float round_ = sqrt(1.0 - u * u);
    const vec3 n = normalize(vSide * u + vFront * round_);
    // half the way round is seen: the picture wraps once over it
    const vec3 tex = texture(uTexAtlas, vec3(asin(u) / 3.14159265 + 0.5 + vCard.z,
                                             vUV.y, vCard.x), -0.5).rgb;
    const vec3 sun = normalize(pc.sunDir.xyz);
    const float lit = 0.5 * max(dot(n, sun), 0.0) * vCard.y;
    const vec3 alb = tex * vTint * 0.8;
    oA = vec4(kCover, kCover * lit, kCover * (0.35 + 0.35 * round_) * vCard.y, 0.0);
    oB = vec4(kCover * vWorld, kCover); // w: a tree covers this pixel
    oC = vec4(kCover * n, 0.0);
    oD = vec4(kCover * alb, 0.0);
    oE = vec4(kCover * vWorld, 0.0);
}

bool hidden(vec3 rd)
{
    const vec4 gp = imageLoad(uOutGPos, ivec2(gl_FragCoord.xy));
    return !(gp.xyz == vec3(0.0)) &&
           dot(vWorld - pc.camPos.xyz, rd) > dot(gp.xyz - pc.camPos.xyz, rd) + 0.02;
}

void main()
{
    const vec2 ndc = gl_FragCoord.xy / vec2(pc.a.z, pc.a.w) * 2.0 - 1.0;
    const vec3 rd = normalize(pc.camFwd.xyz + ndc.x * pc.a.x * pc.a.y * pc.camRight.xyz -
                              ndc.y * pc.a.x * pc.camUp.xyz);
    if (vCard.w > 0.5) {
        if (hidden(rd))
            discard;
        barkMain(rd);
        return;
    }
    // sharper than the default mip: a crown wants its single leaves, and TAA
    // takes care of the sparkle
    const vec4 tex = texture(uTexAtlas, vec3(clamp(vUV, 0.002, 0.998), vCard.x), -0.9);
    // the smaller mips hold less alpha: cut lower there, or far crowns thin out
    const float lod = textureQueryLod(uTexAtlas, vUV).x;
    if (tex.a < max(0.5 - 0.09 * lod, 0.18))
        discard;

    if (hidden(rd))
        discard;

    const vec3 sun = normalize(pc.sunDir.xyz);
    const vec3 n = normalize(vN);
    const float open = vCard.y;
    // lit on the sunny side of the crown; light through the leaves when one
    // looks towards the sun
    float lit = open * open * (0.02 + 0.36 * max(dot(n, sun), 0.0));
    lit += 0.22 * open * pow(max(dot(rd, sun), 0.0), 3.0);

    // a little greyer than the photo: living crowns are duller than one leaf
    const float lum = dot(tex.rgb, vec3(0.3, 0.55, 0.15));
    const vec3 alb = mix(vec3(lum), tex.rgb, 0.78) * 0.66 * vTint * (0.55 + 0.9 * vCard.z);

    // the third term is how much sky light reaches this leaf
    oA = vec4(kCover, kCover * lit, kCover * open * open * 0.8, 0.0);
    oB = vec4(kCover * vWorld, kCover); // w: a tree covers this pixel
    oC = vec4(kCover * n, 0.0);
    oD = vec4(kCover * alb, 0.0);
    oE = vec4(kCover * vWorld, 0.0); // w = 0: not shadow-marched as grass is
}
