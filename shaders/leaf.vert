#version 460
// Tree leaf cards (vertex stage): one quad per spray of leaves or length of
// palm frond, written by a scenery's tree tool ("treeCards" in world.json) and
// stored after the grass cards in the same buffer. A card keeps its own axis
// and turns about it to the viewer, so it is never seen edge-on; the wind only
// makes its far end flutter, since it hangs on a branch.

layout(push_constant) uniform PC {
    vec4 camPos;
    vec4 camRight;
    vec4 camUp;
    vec4 camFwd;
    vec4 a; // tanHalfFov, aspect, extentX, extentY
    vec4 b; // x = wind strength, yz = wind heading (world x, z)
    vec4 sunDir;
    vec4 misc; // x=renderFlags, y=animTime
} pc;

// per card: base.xyz + atlas layer; axis * length + width;
// outward normal + openness (0 deep inside the crown, 1 at its skin);
// colour tint + flutter in metres
// A layer of 1000 or more marks a length of trunk or limb: a bark picture
// bent round, with (width at the far end, picture's v at the base, v along the
// length) where the leaves have their normal.
layout(set = 0, binding = 31, std430) readonly buffer GrassCards {
    vec4 gCards[];
};

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vN;
layout(location = 2) out vec2 vUV;
layout(location = 3) flat out vec4 vCard; // layer, openness, seed, -
layout(location = 4) flat out vec3 vTint;
// bark: the length of limb the quad has to cover
layout(location = 7) flat out vec4 vEndA; // xyz, radius
layout(location = 8) flat out vec4 vEndB; // xyz, radius
layout(location = 9) flat out vec2 vRun;  // picture's v at A, v from A to B

void main()
{
    const uint ci = uint(gl_InstanceIndex);
    const vec4 base = gCards[ci * 4u + 0u];
    const vec4 axisW = gCards[ci * 4u + 1u];
    const vec4 nOpen = gCards[ci * 4u + 2u];
    const vec4 tint = gCards[ci * 4u + 3u];

    const float len = max(length(axisW.xyz), 1e-4);
    const vec3 axis = axisW.xyz / len;
    const float width = axisW.w;
    const float seed = fract(sin(float(ci) * 12.9898 + 78.233) * 43758.5453);

    const bool bark = base.w > 999.5;
    const float s = (gl_VertexIndex & 2) == 0 ? 0.0 : 1.0;
    const float us = (gl_VertexIndex & 1) == 0 ? -1.0 : 1.0;
    const vec3 toCam = normalize(pc.camPos.xyz - (base.xyz + axisW.xyz * 0.5));
    vec3 side = cross(axis, toCam);
    const float sl = length(side);
    side = sl > 1e-4 ? side / sl : vec3(1.0, 0.0, 0.0);
    vec3 pos = base.xyz + axisW.xyz * s + side * (us * width * 0.5);

    // A length of limb is a rounded cone, traced in the fragment stage; the
    // quad only has to cover it: a square to the viewer round its bounding
    // ball. (The tool writes the axis 8% long.)
    const vec3 endB = base.xyz + axisW.xyz / 1.08;
    vEndA = vec4(base.xyz, width * 0.5);
    vEndB = vec4(endB, nOpen.x * 0.5);
    vRun = vec2(nOpen.y, nOpen.z / 1.08);
    if (bark) {
        const vec3 mid = (base.xyz + endB) * 0.5;
        const float ball = len / 2.16 + 0.5 * max(width, nOpen.x);
        const float dist = length(mid - pc.camPos.xyz);
        // the ball's outline seen from near by is wider than the ball
        const float grow = ball * min(dist / sqrt(max(dist * dist - ball * ball, 1e-4)), 4.0);
        pos = mid + (pc.camRight.xyz * us + pc.camUp.xyz * (s * 2.0 - 1.0)) * grow * 1.15;
    }

    const float t = pc.misc.y;
    const float sway = sin(t * 1.4 + dot(base.xz, pc.b.yz) * 0.5) +
                       0.5 * sin(t * (4.0 + 3.0 * seed) + seed * 40.0);
    pos += (vec3(pc.b.y, 0.0, pc.b.z) * 0.6 + vec3(0.0, 0.4, 0.0)) *
           (sway * (bark ? 0.0 : tint.w) * pc.b.x * s);

    vWorld = pos;
    vN = nOpen.xyz;
    // the picture's top is the card's base
    vUV = vec2(us * 0.5 + 0.5, s);
    vCard = vec4(bark ? base.w - 1000.0 : base.w, nOpen.w, seed, bark ? 1.0 : 0.0);
    vTint = tint.rgb;

    const vec3 rel = pos - pc.camPos.xyz;
    const float vz = dot(rel, pc.camFwd.xyz);
    const float vx = dot(rel, pc.camRight.xyz);
    const float vy = dot(rel, pc.camUp.xyz);
    const vec2 ndc = vec2(vx / (vz * pc.a.x * pc.a.y), -vy / (vz * pc.a.x));
    // a depth in 0..1 that grows with the distance, for the leaves' own test
    gl_Position = vec4(ndc * vz, vz * vz / (abs(vz) + 1.0), vz);
}
