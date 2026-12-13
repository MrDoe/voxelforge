#version 460
#extension GL_GOOGLE_include_directive : require
// Ground foliage cards, RASTER path (vertex stage), modelled on fur.vert.
//
// One instanced quad per card, four vertices, no vertex buffer. Unlike fur,
// grass has no skeleton: each card is a vertical blade standing on the
// terrain, billboarded about its own strand so it never turns edge-on. The
// data (root, layer, orientation, size, tint) comes from the CPU-generated
// grass-card SSBO at binding 31; the atlas layer is the one bound to the
// ground material in the scenery's "foliageCards" table (matTex[mat].w).
//
// gl_InstanceIndex is the global card index; one draw covers the whole world.

layout(push_constant) uniform PC {
    vec4 camPos;
    vec4 camRight;
    vec4 camUp;
    vec4 camFwd;
    vec4 a; // tanHalfFov, aspect, extentX, extentY
    vec4 b; // this draw only: x = wind strength, yz = wind heading (world x, z)
    vec4 sunDir;
    vec4 misc; // x=renderFlags, y=animTime, z=tonemapLook, w=exposure
} pc;

layout(set = 0, binding = 31, std430) readonly buffer GrassCards {
    vec4 gCards[];
};

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vN;
layout(location = 2) out vec2 vUV;
layout(location = 3) flat out vec4 vCard; // layer, alpha, material id, tone
layout(location = 4) flat out float vEnergy; // ink conservation on widen
layout(location = 5) flat out vec3 vTint;    // the colour of the blades of this stretch of meadow

const float kMinCardPx = 1.5;

// Wind: gust fronts roll across the meadow along the heading, with a quick
// flutter on each blade. Returns how far the tip moves; the root stays put and
// the tip sinks as it leans, so a blade keeps its length. A pure function of
// the root, the clock and the scenery's wind: a pinned clock (headless shots)
// gives the same frame every time.
vec3 windBend(vec3 root, float len, float seed)
{
    const float t = pc.misc.y;
    const vec2 along = pc.b.yz;
    const vec2 across = vec2(-along.y, along.x);
    const float u = dot(root.xz, along);
    const float v = dot(root.xz, across);
    const float front = sin(u * 0.70 - t * 2.2 + 1.4 * sin(v * 0.27 + t * 0.35));
    const float ripple = sin(u * 1.90 - t * 4.1 + v * 0.60);
    const float gust = clamp(0.52 + 0.36 * front + 0.18 * ripple, 0.0, 1.0);
    const float flutter = sin(t * (7.0 + 4.0 * seed) + seed * 39.0);
    // some wind always blows: between gusts the blade still leans downwind and
    // sways on its own
    const float sway = sin(t * (2.6 + 0.8 * seed) + u * 0.80 + seed * 6.28);
    const float lean = 0.23 + 0.26 * gust * gust + 0.065 * sway + 0.05 * flutter * (0.85 + gust);
    vec2 d = (along * lean + across * (0.06 * flutter * gust)) * pc.b.x;
    float k = length(d);
    if (k > 0.75) {
        d *= 0.75 / k;
        k = 0.75;
    }
    return vec3(d.x, sqrt(1.0 - k * k) - 1.0, d.y) * len;
}

invariant gl_Position; // the depth pre-pass and the colour pass must agree to the bit

void main()
{
    const uint ci = uint(gl_InstanceIndex);
    const vec4 rootLen = gCards[ci * 4u + 0u];    // xyz root, w = atlas layer
    const vec4 dirW   = gCards[ci * 4u + 1u];    // xyz strand dir, w = width
    const vec4 nA     = gCards[ci * 4u + 2u];    // xyz normal, w = peak alpha
    const vec4 tintM  = gCards[ci * 4u + 3u];    // rgb tone, w = material id

    const vec3 root = rootLen.xyz;
    const float layer = rootLen.w;
    const vec3 dir = normalize(dirW.xyz);
    const float len = max(length(dirW.xyz), 1e-4); // stored pre-normalised dir*len
    const float wid = max(dirW.w, 1e-4);
    const vec3 n = normalize(nA.xyz);
    const float alpha = nA.w;

    const float seed = fract(sin(float(ci) * 12.9898 + 78.233) * 43758.5453);
    // still air (no "wind" in the scenery) leaves the blade exactly as authored
    const bool windy = pc.b.x > 0.0;
    // Distance LOD for the sway itself: below ~8 px blade height the motion
    // is invisible and only shimmers (temporal aliasing), so fade it out;
    // below ~1.2 px the blade is sub-pixel altogether — collapse the quad to
    // its root (zero area, no fragments, and the wind math is skipped).
    // Measured on the meadow camera: grass is the dominant fragment cost
    // there, and most blades are in the collapsed class.
    const float dist0 = max(length(pc.camPos.xyz - root), 1e-3);
    const float mpp0 = 2.0 * pc.a.x * dist0 / max(pc.a.w, 1.0);
    const float bladePx = len / mpp0;
    const bool buried = bladePx < 1.2;
    const float windFade = smoothstep(2.0, 8.0, bladePx);
    vec3 bend = vec3(0.0);
    if (windy && windFade > 0.0)
        bend = windBend(root, len, seed) * windFade;
    const vec3 axis = (windy && !buried) ? normalize(dir * len + bend) : dir;

    // Billboard the card about its strand: the width axis is perpendicular
    // to the strand AND to the camera, so the blade is never edge-on.
    const vec3 toCam = pc.camPos.xyz - root;
    const float dist = max(length(toCam), 1e-3);
    vec3 side = cross(axis, toCam / dist);
    float sl = length(side);
    if (sl < 1e-4)
        side = cross(axis, n), sl = length(side);
    side = sl > 1e-5 ? side / sl : vec3(1.0, 0.0, 0.0);

    // A sub-pixel blade either misses the pixel grid or lands on it whole:
    // widen it to 1.5 px and scale alpha by the same factor (ink conserved).
    const float mpp = 2.0 * pc.a.x * dist / max(pc.a.w, 1.0);
    const float wEff = max(wid, kMinCardPx * mpp);
    const float energy = wid / wEff;

    const float s = (gl_VertexIndex & 2) == 0 ? 0.0 : 1.0;
    const float us = (gl_VertexIndex & 1) == 0 ? -1.0 : 1.0;
    vec3 pos = root + dir * (s * len) + bend * s + side * (us * wEff * 0.5);
    if (buried)
        pos = root; // sub-pixel blade: degenerate quad at the root

    vWorld = pos;
    vN = n;
    vUV = vec2(us * 0.5 + 0.5, s);
    vCard = vec4(layer, alpha, tintM.w, seed);
    vTint = tintM.xyz;
    vEnergy = energy;

    const vec3 rel = pos - pc.camPos.xyz;
    const float vz = dot(rel, pc.camFwd.xyz);
    const float vx = dot(rel, pc.camRight.xyz);
    const float vy = dot(rel, pc.camUp.xyz);
    const vec2 ndc = vec2(vx / (vz * pc.a.x * pc.a.y), -vy / (vz * pc.a.x));
    // leaf.vert's depth, so that a tree card in front hides the blade
    gl_Position = vec4(ndc * vz, vz * vz / (abs(vz) + 1.0), vz);
}
