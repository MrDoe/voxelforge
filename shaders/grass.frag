#version 460
#extension GL_GOOGLE_include_directive : require
// Ground foliage cards, RASTER path (fragment stage).
//
// Samples the CC0 photo card from the shared atlas at the layer bound to the
// ground material (no material id is hardcoded here), depth-tests against the
// G-buffer like fur.frag, and adds the SAME alpha-weighted terms to the SAME
// five accumulation targets the fur composite folds into HDR. No new
// composite pass, no new binding except the card SSBO (31) in the vertex
// stage. A card behind the world or behind water is discarded.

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
layout(location = 3) flat in vec4 vCard;  // layer, alpha, material id, tone
layout(location = 4) flat in float vEnergy;
layout(location = 5) flat in vec3 vTint;

// Specialisation constant: the depth PRE-pass of the same shader. The cards are accumulated
// (summed and averaged in the composite), which mixes every card in a pixel, so a daisy in
// front of a blade came out half blade and the shadow of a wall behind showed through the
// grass. The pre-pass writes the depth of the nearest SOLID card only; the colour pass then
// keeps just the fragments at or in front of it. Nearest wins, as it does for a plant.
// Where it wins it also EMPTIES the sums: a trunk behind had already been added there,
// and showed through the blades in front of it.
layout(constant_id = 0) const bool kDepthPass = false;

layout(location = 0) out vec4 oA;
layout(location = 1) out vec4 oB;
layout(location = 2) out vec4 oC;
layout(location = 3) out vec4 oD;
layout(location = 4) out vec4 oE;

const float kWaterLevel = -0.9;

void main()
{
    if ((int(pc.misc.x + 0.5) & 65536) != 0 && vWorld.y > kWaterLevel + 0.01)
        discard; // above the sea, seen from in it (splat.frag draws the surface)

    // Clamp UVs: the atlas sampler is REPEAT, so edge texels would wrap.
    vec2 uv = clamp(vUV, vec2(0.0), vec2(1.0));
    // A card on a plant sheet carries its cell in the fraction of the layer,
    // (cell + 1) / 8; the sheet holds a 2x2 grid of plants, foot at the
    // bottom of each cell, and the card's root edge is vUV.y = 0.
    const float layer = floor(vCard.x);
    const float cell = round(fract(vCard.x) * 8.0) - 1.0;
    if (vCard.w > 0.5)
        uv.x = 1.0 - uv.x; // half the cards are mirrored
    if (cell >= 0.0) {
        uv.y = 1.0 - uv.y;
        uv = (uv + vec2(mod(cell, 2.0), floor(cell * 0.5))) * 0.5;
    }
    vec4 tex = textureLod(uTexAtlas, vec3(uv, layer), 0.0);
    // The photographed blades are a few texels wide and read as haze from any
    // distance: widen them by about a texel on each side. A transparent texel
    // next to a blade takes the blade's colour (its own is the background's).
    {
        const float texel = 1.0 / 512.0;
        const vec2 taps[4] = vec2[4](vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0));
        vec4 best = tex;
        for (int i = 0; i < 4; ++i) {
            const vec4 s = textureLod(uTexAtlas, vec3(clamp(uv + taps[i] * texel, vec2(0.0), vec2(1.0)), layer), 0.0);
            if (s.a * 0.9 > best.a)
                best = vec4(s.rgb, s.a * 0.9);
        }
        tex = best;
    }
    // pc.misc.z is tonemapLook in the shared push, which neither grass stage
    // reads; FurPass re-pushes just the grass draw with the opacity slider
    // there. Scaling here (rather than in the composite) makes every
    // accumulation term — and so the final 1-exp(-sumA) coverage — fade
    // together, and keeps the sun-shadow tagging in oE.w consistent.
    const float opacity = clamp(pc.misc.z, 0.0f, 1.0f);
    // The composite turns the summed alpha into coverage = 1 - exp(-sum), so a
    // card of opacity o must add -ln(1 - o): then one card covers exactly o,
    // where the plain sum left a solid leaf at 60 % and the meadow see-through.
    // The photo's alpha is soft (resampled edges, half-covered interiors):
    // push it toward 0 or 1 so a blade is either there or not, and a card
    // reaches full strength. A blade widened to 1.5 px keeps most of its
    // strength (sqrt of the ink ratio), or distant grass fades to a haze.
    // The wild sheet's flowers and fine blades are mostly half-transparent texels (3 % of it is
    // opaque), so a threshold at 0.5 left daisies and clumps as ghosts that show through each
    // other: anything over about a quarter is a plant, and plant is solid.
    const float crisp = smoothstep(0.04, 0.26, tex.a);
    const float solid = clamp(crisp * max(vCard.y, 0.97), 0.0, 0.995);
    // The root fades in over the first tenth of the card, so no blade shows
    // the card's straight lower edge: it sinks into the turf instead.
    const float rootFade = smoothstep(0.0, 0.14, vUV.y);
    const float alpha = -log(1.0 - solid * rootFade) * sqrt(vEnergy) * opacity;
    if (alpha < 0.01)
        discard;

    // Depth reference: the nearest opaque surface already in the G-buffer.
    const vec2 ndc = gl_FragCoord.xy / vec2(pc.a.z, pc.a.w) * 2.0 - 1.0;
    const vec3 rd = normalize(pc.camFwd.xyz + ndc.x * pc.a.x * pc.a.y * pc.camRight.xyz -
                              ndc.y * pc.a.x * pc.camUp.xyz);
    const vec4 gp = imageLoad(uOutGPos, ivec2(gl_FragCoord.xy));
    const bool hasScene = !(gp.xyz == vec3(0.0));
    const float sceneT = hasScene ? dot(gp.xyz - pc.camPos.xyz, rd) : 1e9;
    if (dot(vWorld - pc.camPos.xyz, rd) > sceneT + 0.02)
        discard;

    if (kDepthPass) {
        if (solid * rootFade < 0.6)
            discard; // an edge or a gap: leave it to the colour pass
        oA = oB = oC = oD = oE = vec4(0.0);
        return;
    }

    // The ground's normal, for every blade and from either side. Turned towards the
    // viewer (as a card's own face would be) it pointed down wherever one looked up at
    // a blade: no sun above eye level, a pale band across the meadow that read as
    // see-through grass.
    const vec3 n = normalize(vN);
    const float ndl = max(dot(n, normalize(pc.sunDir.xyz)), 0.0);
    // A grounded blade has a dark root and a lit tip: the composite's sky
    // term handles the rest. Bake a simple gradient into the AO term.
    const float ao = mix(0.55, 1.05, vUV.y);
    // The photo carries its own colour; a per-card tone keeps clumps from
    // looking like clones. Material id feeds the composite's palette lookup.
    vec3 alb = tex.rgb * (0.92 + 0.36 * vCard.w); // barn look-match 2026-12-04
    // The photos are vivid: a meadow in real light is greyer and yellower.
    const float luma = dot(alb, vec3(0.2126, 0.7152, 0.0722));
    // Measured against the target picture (2026-12-06): its meadow shows about 0.55 of
    // this brightness (the albedo is linear, so that is about 0.3 here), olive rather
    // than lime, while the sky, the sand and the walls stay as they are.
    alb = mix(vec3(luma), alb, 0.62) * vec3(0.27, 0.28, 0.38); // greyer, darker, olive
    // The original tuft is full of straw-coloured blades: in the noon sun the
    // meadow read as a hay field. Pull it towards green (layer 57, grass_cards.hpp).
    if (layer == 57.0)
        alb *= vec3(0.80, 0.97, 0.72);
    alb *= vTint; // dry pasture, clover lawn or lush grass (grass_cards.cpp kBiomes)

    oA = vec4(alpha, alpha * ndl, alpha * ao, alpha * vCard.z);
    oB = vec4(alpha * vWorld, 0.0);
    oC = vec4(alpha * n, 0.0);
    oD = vec4(alpha * alb, 0.0);
    // xyz is the world position (the composite's rest-position stand-in for
    // cards, which have no skeleton). w carries THIS card's raw sun term
    // (alpha * ndl) so the composite can apply sun occlusion to grass cards
    // only: fur cards leave w = 0 and keep their CPU-baked sun shadow. That
    // is why the two card kinds can share one accumulator set and one
    // composite without the grass shadow double-darkening the fleece.
    oE = vec4(alpha * vWorld, alpha * ndl);
}
