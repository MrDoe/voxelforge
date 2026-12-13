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
layout(location = 7) flat in vec4 vEndA; // bark: xyz, radius
layout(location = 8) flat in vec4 vEndB;
layout(location = 9) flat in vec2 vRun;

layout(location = 0) out vec4 oA;
layout(location = 1) out vec4 oB;
layout(location = 2) out vec4 oC;
layout(location = 3) out vec4 oD;
layout(location = 4) out vec4 oE;

const float kWaterLevel = -0.9;
const float kCover = 6.0; // 1 - exp(-6): the composite's coverage is whole

bool hidden(vec3 rd, vec3 at, float slack)
{
    const vec4 gp = imageLoad(uOutGPos, ivec2(gl_FragCoord.xy));
    return !(gp.xyz == vec3(0.0)) &&
           dot(at - pc.camPos.xyz, rd) > dot(gp.xyz - pc.camPos.xyz, rd) + slack;
}

// Ray against a rounded cone (Inigo Quilez): returns the distance, or -1.
float roundedCone(vec3 ro, vec3 rd, vec3 pa, vec3 pb, float ra, float rb, out vec3 n)
{
    const vec3 ba = pb - pa, oa = ro - pa, ob = ro - pb;
    const float rr = ra - rb;
    const float m0 = dot(ba, ba), m1 = dot(ba, oa), m2 = dot(ba, rd), m3 = dot(rd, oa);
    const float m5 = dot(oa, oa), m6 = dot(ob, rd), m7 = dot(ob, ob);
    const float d2 = m0 - rr * rr;
    const float k2 = d2 - m2 * m2;
    const float k1 = d2 * m3 - m1 * m2 + m2 * rr * ra;
    const float k0 = d2 * m5 - m1 * m1 + m1 * rr * ra * 2.0 - m0 * ra * ra;
    const float h = k1 * k1 - k0 * k2;
    n = vec3(0.0);
    // one ball holds the other: only the larger one is there
    if (d2 > 0.0) {
        if (h < 0.0)
            return -1.0;
        const float t = (-sqrt(h) - k1) / k2;
        const float y = m1 - ra * rr + t * m2;
        if (y > 0.0 && y < d2) {
            n = normalize(d2 * (oa + t * rd) - ba * y);
            return t;
        }
    }
    const float h1 = m3 * m3 - m5 + ra * ra;
    const float h2 = m6 * m6 - m7 + rb * rb;
    float t = 1e9;
    if (h1 > 0.0) {
        t = -m3 - sqrt(h1);
        n = (oa + t * rd) / ra;
    }
    if (h2 > 0.0) {
        const float tb = -m6 - sqrt(h2);
        if (tb < t) {
            t = tb;
            n = (ob + t * rd) / rb;
        }
    }
    return t < 1e8 ? t : -1.0;
}

// A length of trunk or limb: traced round, textured round its own axis.
void barkMain(vec3 rd)
{
    vec3 n;
    const float t = roundedCone(pc.camPos.xyz, rd, vEndA.xyz, vEndB.xyz, vEndA.w, vEndB.w, n);
    if (t <= 0.05)
        discard;
    const vec3 p = pc.camPos.xyz + rd * t;
    if ((int(pc.misc.x + 0.5) & 65536) != 0 && p.y > kWaterLevel + 0.01)
        discard; // a trunk is cut where it is seen, not where its card hangs
    const vec3 ba = vEndB.xyz - vEndA.xyz;
    const float along = dot(p - vEndA.xyz, ba) / max(dot(ba, ba), 1e-6);
    const float radius = mix(vEndA.w, vEndB.w, clamp(along, 0.0, 1.0));
    // the thinner voxel wood inside may stand out a little: draw over it
    if (hidden(rd, p, 0.02 + 0.5 * radius))
        discard;
    const float vz = dot(p - pc.camPos.xyz, pc.camFwd.xyz);
    gl_FragDepth = vz / (abs(vz) + 1.0);

    const vec3 axis = normalize(ba);
    const vec3 e1 = normalize(cross(axis, abs(axis.x) < 0.9 ? vec3(1, 0, 0) : vec3(0, 0, 1)));
    const float round_ = max(dot(n, -rd), 0.0);
    // the picture goes twice round; its mip from the pixel's size on the bark
    // (screen derivatives break where the angle wraps)
    const float u = atan(dot(n, cross(axis, e1)), dot(n, e1)) / 3.14159265;
    const float texels = float(textureSize(uTexAtlas, 0).x) / (3.14159265 * max(radius, 0.02));
    const float lod = log2(max(t * 2.0 * pc.a.x / pc.a.w * texels, 1.0)) - 0.5;
    // relief: the picture's alpha is the bark's height. A step of parallax
    // shifts what is seen into the furrows, the slope of the height tilts the
    // normal, and the furrows themselves lie in shade.
    const vec3 around = normalize(cross(axis, n));
    const float perU = 3.14159265 * max(radius, 0.02);       // metres per u
    const float perV = max(length(ba), 1e-3) / max(abs(vRun.y), 1e-3) * sign(vRun.y);
    const float relief = min(0.035, 0.35 * radius);          // metres
    vec2 uv = vec2(u + vCard.z, vRun.x + vRun.y * along);
    const float facing = max(dot(n, -rd), 0.35);
    const float h0 = textureLod(uTexAtlas, vec3(uv, vCard.x), lod).a;
    uv -= vec2(dot(-rd, around) / perU, dot(-rd, axis) / perV) * ((1.0 - h0) * relief / facing);
    const float step_ = exp2(max(lod, 0.0)) / float(textureSize(uTexAtlas, 0).x);
    const vec4 here = textureLod(uTexAtlas, vec3(uv, vCard.x), lod);
    const float hu = textureLod(uTexAtlas, vec3(uv + vec2(step_, 0.0), vCard.x), lod).a -
                     textureLod(uTexAtlas, vec3(uv - vec2(step_, 0.0), vCard.x), lod).a;
    const float hv = textureLod(uTexAtlas, vec3(uv + vec2(0.0, step_), vCard.x), lod).a -
                     textureLod(uTexAtlas, vec3(uv - vec2(0.0, step_), vCard.x), lod).a;
    vec2 slope = vec2(hu / (2.0 * step_ * perU), hv / (2.0 * step_ * perV)) * relief;
    const float steep = length(slope);
    if (steep > 1.6)
        slope *= 1.6 / steep;
    n = normalize(n - around * slope.x - axis * slope.y);
    const vec3 tex = here.rgb * (0.55 + 0.6 * here.a);
    const vec3 sun = normalize(pc.sunDir.xyz);
    const float lit = 0.5 * max(dot(n, sun), 0.0) * vCard.y;
    const vec3 alb = tex * vTint * 0.8;
    oA = vec4(kCover, kCover * lit, kCover * (0.35 + 0.35 * round_) * vCard.y, 0.0);
    oB = vec4(kCover * p, kCover); // w: a tree covers this pixel
    oC = vec4(kCover * n, 0.0);
    oD = vec4(kCover * alb, 0.0);
    oE = vec4(kCover * p, 0.0);
}

void main()
{
    const vec2 ndc = gl_FragCoord.xy / vec2(pc.a.z, pc.a.w) * 2.0 - 1.0;
    const vec3 rd = normalize(pc.camFwd.xyz + ndc.x * pc.a.x * pc.a.y * pc.camRight.xyz -
                              ndc.y * pc.a.x * pc.camUp.xyz);
    if (vCard.w > 0.5) {
        barkMain(rd);
        return;
    }
    if ((int(pc.misc.x + 0.5) & 65536) != 0 && vWorld.y > kWaterLevel + 0.01)
        discard; // above the sea, seen from in it (splat.frag draws the surface)
    gl_FragDepth = gl_FragCoord.z;
    // sharper than the default mip: a crown wants its single leaves, and TAA
    // takes care of the sparkle
    const vec4 tex = texture(uTexAtlas, vec3(clamp(vUV, 0.002, 0.998), vCard.x), -0.9);
    // the smaller mips hold less alpha: cut lower there, or far crowns thin out
    const float lod = textureQueryLod(uTexAtlas, vUV).x;
    if (tex.a < max(0.5 - 0.09 * lod, 0.18))
        discard;

    if (hidden(rd, vWorld, 0.02))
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
