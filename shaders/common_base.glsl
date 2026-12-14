// Coarse irradiance volume (binding 26) - included FIRST, but that is only
// safe because every entry point that includes this file (splat.frag,
// splat_tile_render.comp, svo_raymarch.comp) declares `pc` and its own
// resource bindings BEFORE including it; common_irradiance.glsl reads
// pc.b.x (world size) from inside its functions. It must NOT move into
// common_surfel.glsl, which is included before the push block exists.
#include "common_irradiance.glsl"

int gRenderFlags = 31;

vec3 kSunDir = normalize(vec3(0.42, 0.78, 0.30)); // set from push in main()
const vec3 kSunCol = vec3(1.00, 0.86, 0.76) * 2.5;
const vec3 kZenith = vec3(0.20, 0.36, 0.62);
const vec3 kHorizon = vec3(0.72, 0.80, 0.90);
// The palette's length, named on both sides (src/voxel/common.hpp has the
// same `kPaletteN`): a material byte is range-checked against this before it
// indexes kPalette/kMatRefl, so an out-of-range value can only fall back, never
// read past the end. Change all three together (0..21 is the shipped set).
const int kPaletteN = 57;

// The material tables (albedo, reflectance and roughness, emission) arrive in
// the texture table's uniform buffer, filled from src/voxel/common.hpp
// (render/texture_atlas.cpp). Do NOT turn them back into constant arrays: every
// run-time lookup in one makes a phone GPU compiler (Adreno 810) copy the whole
// table into per-pixel memory, which cost the terrain pass 60 ms a frame.
layout(std140, set = 0, binding = 23) uniform TexTable {
    vec4 matTex[71];   // x = layer index (-1 = none, palette), y = m/tile,
                       // z = emissive scale (0 = this texture does not emit)
    vec3 palette[57];  // albedo per material id
    vec2 matRefl[57];  // reflectance, roughness (0..1)
    vec3 emissive[16]; // self-illumination; materials 9-15 glow
} uTex;
#define kPalette uTex.palette
#define kMatRefl uTex.matRefl
#define kEmissive uTex.emissive

// bilinear height sample from the records-derived terrain texture (.r = top Y)
float heightAt(vec2 xz)
{
    ivec2 sz = imageSize(uHeight);
    vec2 tc = clamp(xz / pc.b.x + 0.5, vec2(0.0), vec2(1.0)) * vec2(sz - 1);
    ivec2 i0 = ivec2(floor(tc));
    ivec2 i1 = min(i0 + 1, sz - 1);
    vec2 f = tc - vec2(i0);
    float h00 = imageLoad(uHeight, ivec2(i0.x, i0.y)).r;
    float h10 = imageLoad(uHeight, ivec2(i1.x, i0.y)).r;
    float h01 = imageLoad(uHeight, ivec2(i0.x, i1.y)).r;
    float h11 = imageLoad(uHeight, ivec2(i1.x, i1.y)).r;
    return mix(mix(h00, h10, f.x), mix(h01, h11, f.x), f.y);
}

// nearest-texel terrain material straight from the baked records (.g)
uint heightMatNearest(vec2 xz)
{
    ivec2 sz = imageSize(uHeight);
    vec2 tc = clamp(xz / pc.b.x + 0.5, vec2(0.0), vec2(1.0)) * vec2(sz - 1);
    ivec2 c = clamp(ivec2(round(tc)), ivec2(0), sz - 1);
    return uint(clamp(imageLoad(uHeight, c).g, 0.0, 1.0) * 255.0 + 0.5);
}

bool underWater(vec2 xz) { return heightAt(xz) < kWaterLevel; }
bool gUnderwater = false; // camera currently below the fixed water plane

// The water seen from inside it: each colour of light dies at its own rate, red first, and what
// is far away is lost in the blue-green of the water itself. In clear daylight water that is
// about ten metres of sight, so a reef shows its colours near and goes blue far; at night the
// water is dark. (The old constants gave a metre, and everything beyond it was one flat teal.)
vec3 underwaterFog(vec3 col, float t)
{
    const vec3 kAbsorb = vec3(0.095, 0.040, 0.022);
    const float day = smoothstep(-0.10, 0.45, kSunDir.y);
    const vec3 deep = vec3(0.003, 0.105, 0.330) * (0.04 + 0.96 * day);
    col *= exp(-t * kAbsorb);
    return mix(col, deep, 1.0 - exp(-t * 0.12)); // post.comp has the same rate
}

// trilinear object-only signed distance (metres) from the coarse bake; the
// CPU clamps at +-1.26 m so empty space reads far away
float objVolAt(ivec3 c)
{
    return float(imageLoad(uObjVol, c).r);
}
// NOTE: uObjVol is r8_snorm holding round(d / kObjVolMax * 127), so the raw
// imageLoad is normalized (-1..1); scale back to metres. Empty space reads
// exactly +kObjVolMax (no information beyond that range).
const float kObjVolMax = 1.26;
float objDist(vec3 p)
{
    ivec3 sz = imageSize(uObjVol);
    vec3 tc = clamp(p / pc.b.x + 0.5, vec3(0.0), vec3(1.0)) * vec3(sz - 1);
    ivec3 i0 = ivec3(floor(tc));
    vec3 f = tc - vec3(i0);
    ivec3 i1 = min(i0 + 1, sz - 1);
    float c00 = mix(objVolAt(ivec3(i0.x, i0.y, i0.z)), objVolAt(ivec3(i1.x, i0.y, i0.z)), f.x);
    float c10 = mix(objVolAt(ivec3(i0.x, i1.y, i0.z)), objVolAt(ivec3(i1.x, i1.y, i0.z)), f.x);
    float c01 = mix(objVolAt(ivec3(i0.x, i0.y, i1.z)), objVolAt(ivec3(i1.x, i0.y, i1.z)), f.x);
    float c11 = mix(objVolAt(ivec3(i0.x, i1.y, i1.z)), objVolAt(ivec3(i1.x, i1.y, i1.z)), f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z) * kObjVolMax;
}

// deterministic value noise (bank foam pattern)
float hashN(vec2 q) { return fract(sin(dot(q, vec2(127.1, 311.7))) * 43758.5453); }
float vnoise(vec2 q)
{
    vec2 i = floor(q), f = fract(q);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hashN(i), hashN(i + vec2(1, 0)), f.x),
               mix(hashN(i + vec2(0, 1)), hashN(i + vec2(1, 1)), f.x), f.y);
}

float fbm(vec2 q)
{
    float v = 0.0;
    float amp = 0.5;
    for (int i = 0; i < 3; ++i) {
        v += amp * vnoise(q);
        q = q * 2.03 + vec2(7.7, 3.1);
        amp *= 0.5;
    }
    return v;
}

// Value noise for the water, hashed in whole numbers. vnoise() above breaks
// into hard-edged squares some tens of metres from the origin (the sine hash
// loses its precision and the compiler reorders it), which showed as square
// patches of foam. Other users of vnoise keep it, so their patterns stay.
float hashI(ivec2 c)
{
    uint n = uint(c.x) * 1597334677u ^ uint(c.y) * 3812015801u;
    n = (n ^ (n >> 16)) * 1274126177u;
    return float(n >> 8) * (1.0 / 16777216.0);
}
float wnoise(vec2 q)
{
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hashI(i), hashI(i + ivec2(1, 0)), f.x),
               mix(hashI(i + ivec2(0, 1)), hashI(i + ivec2(1, 1)), f.x), f.y);
}

// Refracted-sunlight caustics on the submerged bed: a web of the creases of two
// drifting noise fields, warped so that no cell repeats. Pure function of
// (world xz, time) so both backends and every water path agree.
float causticAt(vec2 xz, float t)
{
    vec2 p = xz * 3.1;
    p += 1.1 * vec2(wnoise(p * 0.55 + t * 0.21), wnoise(p * 0.55 - t * 0.19 + 9.1));
    float a = 1.0 - abs(wnoise(p + vec2(t * 0.34, -t * 0.22)) * 2.0 - 1.0);
    float c = 1.0 - abs(wnoise(p * 1.37 + vec2(-t * 0.27, t * 0.30) + 4.7) * 2.0 - 1.0);
    return 0.8 * pow(max(a, c), 7.0) + 0.6 * pow(a * c, 3.0);
}

// The height of the bed averaged over about two metres. It comes in voxel
// steps, and fewer samples left square patches of foam in the shallows.
vec2 gSmoothAt = vec2(1e9); // the last place asked, and its answer
float gSmoothBed = 0.0;
float smoothBedAt(vec2 xz)
{
    if (xz == gSmoothAt)
        return gSmoothBed;
    float sum = 0.0;
    for (int i = 0; i < 12; ++i) {
        float a = float(i) * 2.3999632;
        sum += heightAt(xz + vec2(cos(a), sin(a)) * (0.25 + 0.075 * float(i)));
    }
    gSmoothAt = xz;
    gSmoothBed = sum / 12.0;
    return gSmoothBed;
}

// Breakers running up the beach, from the depth of water under a point: lines
// of surf follow the shore (equal depth), travel towards it about every five
// seconds, burst where the water gets shallow and leave a lacy swash behind.
// Returns x = foam cover, y = the shaded face of the wave just ahead of a line.
// Both water paths call this; it must stay a pure function of (xz, depth, t).
vec2 breakers(vec2 xz, float depth)
{
    if (depth > 1.6)
        return vec2(0.0);
    float t = pc.misc.y;
    // the bed comes in voxel steps: the lines follow its average
    float level = kWaterLevel - smoothBedAt(xz);
    float edge = depth; // the water's edge itself is where it is
    depth = clamp(level, 0.0, 1.6);
    // each stretch of shore breaks a little earlier or later than the next
    float phase = depth * 12.5 + t * 1.35 + 5.5 * wnoise(xz * 0.085) +
                  0.7 * wnoise(xz * 0.6);
    float s = fract(phase / 6.2831853); // 0 = the front of a line, 1 = just before it
    float near = smoothstep(1.45, 0.45, depth);
    float lace = wnoise(xz * 3.4 + vec2(t * 0.45, -t * 0.30)) * 0.65 +
                 wnoise(xz * 9.0 - vec2(t * 0.25, t * 0.5)) * 0.35;
    // a hard front, then foam thinning out into patches behind it
    float line = smoothstep(0.0, 0.035, s) * (1.0 - smoothstep(0.10, 0.62, s));
    float crash = exp(-pow((depth - 0.34) / 0.20, 2.0));
    float cover = line * near *
                  smoothstep(0.62 - 0.45 * crash - 0.35 * (1.0 - s * 2.0), 0.80, lace);
    cover = max(cover, line * near * crash * smoothstep(0.30, 0.65, lace) *
                           (1.0 - smoothstep(0.04, 0.30, s)));
    // the swash: a white hem at the water's edge, surging with every line
    float surge = 0.5 + 0.5 * sin(t * 1.35 + 5.5 * wnoise(xz * 0.085));
    float hem = 1.0 - smoothstep(0.015, 0.05 + 0.10 * surge, edge);
    cover = max(cover, hem * smoothstep(0.18, 0.55, lace + 0.25 * surge));
    float face = smoothstep(0.80, 0.97, s) * near * smoothstep(0.08, 0.25, depth);
    return clamp(vec2(cover, face), 0.0, 1.0);
}


// ---- optional PNG texture atlas (opt-in via world.json "textures") --------
// Material-indexed photo textures sampled triplanar in world space. A material
// whose slot >= 0 replaces the palette base albedo with the texture; the
// universal mottling/grain terms still apply on top (per-material accents are
// skipped for textured materials). Scale is metres per tile. Pure function
// of (p, n) => bit-exact across rebuilds, identical in both backends.
// gTexOv (phase 2) overrides the material slot per surfel: > 0 = atlas layer.
layout(set = 0, binding = 22) uniform sampler2DArray uTexAtlas;
float gTexOv = 0.0;

vec3 texTriplanar(vec3 p, vec3 n, float scale, float slot)
{
    vec3 w = pow(abs(n), vec3(8.0));
    float wsum = w.x + w.y + w.z;
    if (wsum < 1e-6)
        return vec3(0.5);
    w /= wsum;
    // dominant axis: single tap (voxel surfaces are near-axis-aligned, and
    // the projection choice is per-surfel so it cannot shimmer per pixel)
    if (w.x > 0.98) return texture(uTexAtlas, vec3(p.zy / scale, slot)).rgb;
    if (w.y > 0.98) return texture(uTexAtlas, vec3(p.xz / scale, slot)).rgb;
    if (w.z > 0.98) return texture(uTexAtlas, vec3(p.xy / scale, slot)).rgb;
    return w.x * texture(uTexAtlas, vec3(p.zy / scale, slot)).rgb
         + w.y * texture(uTexAtlas, vec3(p.xz / scale, slot)).rgb
         + w.z * texture(uTexAtlas, vec3(p.xy / scale, slot)).rgb;
}

// Atlas slot backing a material: the per-cell override when one is set,
// otherwise the material's own binding. Split out so callers that need the
// slot's OTHER properties (not its texels) cannot drift from sampleTex.
float texSlotFor(uint mId)
{
    return gTexOv > 0.5 ? floor(gTexOv + 0.5) : uTex.matTex[mId].x;
}

// returns the sampled texture colour, or vec3(-1) when the material has none
vec3 sampleTex(vec3 p, vec3 n, uint mId)
{
    float slot = texSlotFor(mId);
    if (slot < 0.0)
        return vec3(-1.0);
    return texTriplanar(p, n, max(uTex.matTex[mId].y, 0.01), slot);
}

// Self-illumination for a surface, ADDED after the lighting terms.
// Two independent sources:
//  * palette emitters (mats 9-15): the hardcoded kEmissive colour, always on;
//  * a texture flagged "emissive" in world.json: its OWN texel colour times
//    the binding's emissiveScale, so lava veins glow and the dark crust
//    between them does not - where a flat kEmissive would wash the whole
//    material out in one hue. Emission follows the slot that produced the
//    albedo (per-cell override included), because emission belongs to what
//    the surface actually shows.
// Bounds on the override: a mis-authored tex byte must not index uTex out of
// range (sampleTex inherits that exposure already; this path must not add it).
vec3 emissiveTerm(vec3 p, vec3 n, uint mId, vec3 alb)
{
    vec3 e = (mId >= 9u && mId <= 15u) ? kEmissive[mId] : vec3(0.0);
    const float slot = texSlotFor(mId);
    if (slot >= 0.0 && slot < 57.0) {
        const float em = uTex.matTex[int(slot)].z;
        if (em > 0.0) {
            const vec3 t = sampleTex(p, n, mId);
            e += (t.r >= 0.0 ? t : alb) * em;
        }
    }
    return e;
}

// ---- landscape helpers ------------------------------------------------------
vec3 grassDetail(vec3 alb, vec3 p, inout vec3 n)
{
    float f = fbm(p.xz * 2.3);
    float blade = vnoise(p.xz * 16.0 + f * 2.4);
    n = normalize(n + 0.22 * vec3(blade - 0.5, 0.0, fract(blade * 7.31) - 0.5));
    return alb * (0.74 + 0.45 * blade) * (0.90 + 0.20 * f);
}

// ---- photoreal albedo grade: shared by SVO + splat so backends stay in sync --
// Tames the neon bake palette toward mossy/earthy tones and adds multi-scale
// detail (large mottling + fine grain + per-material accents like log courses,
// roof moss and shoreline pebbles). Pure function of (matId, worldPos, normal).
vec3 detailAlbedo(vec3 alb, vec3 p, vec3 n, uint mId)
{
    // ---- optional texture override (phase 1: material table) -------------
    // A textured material replaces the palette base; the universal mottling
    // + grain below still runs so the photo is not flat-lit.
    vec3 tex = sampleTex(p, n, mId);
    bool textured = tex.r >= 0.0;
    if (textured)
        alb = tex;
    // large-scale mottling breaks up flat airbrushed fills
    float big = fbm(p.xz * 1.7 + p.y * 1.3);
    alb *= 0.86 + 0.28 * big;
    // fine grain for close-up texture
    alb *= 0.93 + 0.10 * vnoise(p.xz * 23.0 + p.y * 17.0);
    if (textured) {
        // the photo carries its own accents; only the universal terms apply
        return alb;
    }
    if (mId <= 1u) {
        // meadow: desaturate neon greens toward olive, patchy dry spots
        float lum = dot(alb, vec3(0.33));
        alb = mix(vec3(lum), alb, 0.68);
        alb *= vec3(0.86, 0.92, 0.78);
        float dry = smoothstep(0.25, 0.85, fbm(p.xz * 0.9 + 3.7));
        alb = mix(alb, alb * vec3(1.18, 1.02, 0.72), dry * 0.45);
    } else if (mId == 2u || mId == 3u) {
        // soil/sand: pebble speckle + shoreline darkening when damp
        float peb = vnoise(p.xz * 34.0);
        alb *= 0.88 + 0.24 * peb;
        float clod = fbm(p.xz * 5.5);
        alb *= 0.90 + 0.20 * clod;
    } else if (mId == 4u || mId == 5u || mId == 16u || mId == 18u) {
        // rock/snow: strata bands + lichen tint on up-faces
        float strata = vnoise(vec2(p.y * 9.0, dot(p.xz, vec2(0.6, 0.8)) * 2.0));
        alb *= 0.86 + 0.26 * strata;
        float lichen = smoothstep(0.55, 0.85, fbm(p.xz * 4.2 + p.y * 2.0)) * clamp(n.y, 0.0, 1.0);
        alb = mix(alb, vec3(0.35, 0.38, 0.20), lichen * 0.35);
    } else if (mId == 6u || mId == 17u) {
        // weathered logs: horizontal course grooves every 0.27 m + long grain
        float course = fract(p.y / 0.27);
        float groove = smoothstep(0.0, 0.14, course) * smoothstep(1.0, 0.86, course);
        alb *= 0.78 + 0.22 * groove;
        float grain = vnoise(vec2((p.x + p.z) * 34.0, p.y * 7.0));
        alb *= 0.88 + 0.20 * grain;
        alb *= vec3(0.82, 0.78, 0.75); // knock back the orange bake tint
    } else if (mId == 7u || mId == 19u) {
        // shingles with moss creeping on up-faces (reference cabin roof)
        float shingle = vnoise(vec2((p.x + p.z) * 22.0, p.y * 30.0));
        alb *= 0.85 + 0.25 * shingle;
        float moss = smoothstep(0.30, 0.80, fbm(p.xz * 3.0 + p.y * 1.5)) * clamp(n.y * 0.5 + 0.5, 0.0, 1.0);
        alb = mix(alb, vec3(0.26, 0.33, 0.12), moss * 0.60);
    } else if (mId == 8u) {
        // canopy: deep pine variation, sun-flecked
        float lum = dot(alb, vec3(0.33));
        alb = mix(vec3(lum), alb, 0.70);
        alb *= vec3(0.60, 0.70, 0.58);
        alb *= 0.70 + 0.35 * fbm(p.xz * 2.6 + p.y * 2.2);
    }
    return alb;
}

// ---- detail normal from the material texture (render flag bit 7) -----------
// Sobel of the sampled albedo's luminance over the *same* triplanar projection
// texTriplanar uses, turned into a tangent-space perturbation of the shading
// normal. This is what makes a photo texture read as a surface rather than
// painted colour: the eye reads relief from shading, not from albedo. Pure
// function of (p, n, mId) - no extra marches, identical in both backends.
//
// Invariants (do not relax):
//   * the SHADING normal only - never written to the G-buffer, so SSAO keeps
//     the geometric normal and SSR's water reflection stays plane-stable
//     (the water path does not call this at all);
//   * skipped for foliage (mat 8: its random facet normals ARE the canopy
//     volume) and for untextured materials, so VF_TEXTURES=0 stays bit-exact;
//   * the projection axis follows texTriplanar's dominant-axis rule and the
//     step is a fixed world size tied to the material's m/tile, so the
//     perturbation is resolution-independent and cannot shimmer per pixel.
const float kDetailRelief = 0.08; // metres of relief per unit luma (calibrated: 0.06 ~ +29% HF energy, 0.12 ~ +66%; 0.08 ~ +40%)
const vec3 kLumaWeights = vec3(0.2126, 0.7152, 0.0722);

vec3 detailNormal(vec3 n, vec3 p, uint mId)
{
    if ((gRenderFlags & 128) == 0 || mId == 8u)
        return n;
    float slot = gTexOv > 0.5 ? floor(gTexOv + 0.5) : uTex.matTex[mId].x;
    if (slot < 0.0)
        return n;
    float scale = max(uTex.matTex[mId].y, 0.01);
    // in-plane axes of the dominant-axis projection (same choice as
    // texTriplanar): offsetting along uA moves the texture's first coordinate
    vec3 w = pow(abs(n), vec3(8.0));
    vec3 uA, vA;
    if (w.x >= w.y && w.x >= w.z) { uA = vec3(0.0, 0.0, 1.0); vA = vec3(0.0, 1.0, 0.0); }
    else if (w.y >= w.z)          { uA = vec3(1.0, 0.0, 0.0); vA = vec3(0.0, 0.0, 1.0); }
    else                          { uA = vec3(1.0, 0.0, 0.0); vA = vec3(0.0, 1.0, 0.0); }
    float h = scale * 0.004; // ~2 texels at the 512 atlas layer
    float cL = dot(texTriplanar(p - uA * h, n, scale, slot), kLumaWeights);
    float cR = dot(texTriplanar(p + uA * h, n, scale, slot), kLumaWeights);
    float cD = dot(texTriplanar(p - vA * h, n, scale, slot), kLumaWeights);
    float cU = dot(texTriplanar(p + vA * h, n, scale, slot), kLumaWeights);
    // luminance as a height field: slope = dL/dx * relief (metres of relief
    // per unit luminance), so the perturbation is a physical bump, not an
    // arbitrary gain - a full black-to-white edge reads as a kDetailRelief
    // step and the rest scales with local contrast.
    vec2 g = vec2((cR - cL) / (2.0 * h), (cU - cD) / (2.0 * h)) * kDetailRelief;
    // bound the tilt so the perturbation can never invert the normal
    float gl = length(g);
    if (gl > 1.0)
        g *= 1.0 / gl;
    return normalize(n - (uA * g.x + vA * g.y));
}

// ---- flora field (deterministic, shared by both backends) ------------------
// Shading-level micro geometry: tapered grass blades in tufts (kind 0) and
// irregular leaf clusters with random facet normals (kind 1, bushes/canopy).
// Evaluated once per shaded hit, NOT per march step, so it is cheap.

struct FloraInfo {
    vec3  n;     // blade / facet normal (unit)
    float tip;   // height fraction along blade 0..1 (grass) / 1 (leaves)
    float mask;  // 0..1 contribution strength
    float col;   // per-blade color variance
};

FloraInfo floraField(vec3 p, float groundH, uint kind)
{
    FloraInfo fi;
    fi.n = vec3(0.0, 1.0, 0.0);
    fi.tip = 0.0;
    fi.mask = 0.0;
    fi.col = 1.0;
    float cell = (kind == 1u) ? 0.50 : 0.20;
    float dens = (kind == 1u) ? 0.70 : 0.66;
    float reach = (kind == 1u) ? 0.42 : 0.55;
    int ix = int(floor(p.x / cell));
    int iz = int(floor(p.z / cell));
    float bestD = 1e9;
    for (int dz = -1; dz <= 1; ++dz)
    for (int dx = -1; dx <= 1; ++dx) {
        int cx = ix + dx, cz = iz + dz;
        if (hashN(vec2(float(cx) * 19.1, float(cz) * 37.7)) > dens) continue;
        if (kind == 1u) {
            // leaf cluster: irregular ball with a random facet normal
            vec3 c = vec3((float(cx) + 0.5 + (hashN(vec2(float(cx)*41.3, float(cz)*53.7)) - 0.5) * 0.8) * cell,
                          groundH + hashN(vec2(float(cx)*59.9, float(cz)*71.3)) * 0.25,
                          (float(cz) + 0.5 + (hashN(vec2(float(cx)*79.7, float(cz)*83.9)) - 0.5) * 0.8) * cell);
            float r = 0.10 + hashN(vec2(float(cx)*97.3, float(cz)*103.1)) * 0.10;
            float d = length(p - c) - r;
            if (d > 0.05) continue;
            float prof = 1.0 - smoothstep(0.0, 0.05, d);
            if (prof < 0.001) continue;
            vec3 fn = normalize(vec3(hashN(vec2(float(cx)*113.3, float(cz)*127.1)) - 0.5,
                                     hashN(vec2(float(cx)*131.9, float(cz)*139.7)) - 0.5,
                                     hashN(vec2(float(cx)*149.3, float(cz)*151.9)) - 0.5));
            if (d < bestD) { bestD = d; fi.n = fn; fi.tip = 1.0; fi.mask = prof;
                             fi.col = 0.80 + 0.40 * hashN(vec2(float(cx)*157.3, float(cz)*173.9)); }
        } else {
            // grass tuft: 4-7 thin tapered blades (localized sheets, not stripes)
            vec2 tuft = vec2((float(cx) + 0.5 + (hashN(vec2(float(cx)*7.3, float(cz)*11.1)) - 0.5) * 0.7) * cell,
                             (float(cz) + 0.5 + (hashN(vec2(float(cx)*13.7, float(cz)*17.3)) - 0.5) * 0.7) * cell);
            vec2 q = p.xz - tuft;
            if (dot(q, q) > reach * reach) continue;
            int nb = 4 + int(hashN(vec2(float(cx) * 23.1, float(cz) * 29.7)) * 4.0);
            for (int b = 0; b < 8; ++b) {
                if (b >= nb) break;
                float hb1 = hashN(vec2(float(cx) * 43.1 + float(b) * 1.7, float(cz) * 53.3 - float(b) * 0.9));
                float hb2 = hashN(vec2(float(cx) * 61.9 + float(b) * 3.1, float(cz) * 67.3 - float(b) * 1.3));
                float az = hb1 * 6.28318;
                vec2 ldir = vec2(cos(az), sin(az));
                float hBlade = 0.12 + hb2 * 0.28;
                float lean = (hashN(vec2(float(cx)*83.3, float(cz)*97.9 + float(b)*2.7)) - 0.5) * 0.45 * hBlade;
                float wpb = hashN(vec2(float(cx)*89.1 + float(b)*0.5, float(cz)*101.3)) * 6.28318;
                float wind = 0.06 * hBlade * (sin(pc.misc.y * 1.2 + wpb) + 0.4 * sin(pc.misc.y * 3.7 + wpb * 2.1));
                vec3 base = vec3(tuft.x + ldir.x * hb1 * 0.05, groundH - 0.02, tuft.y + ldir.y * hb1 * 0.05);
                vec3 axis = normalize(vec3(ldir.x * (lean + wind), hBlade, ldir.y * (lean + wind)));
                vec3 nPl = normalize(vec3(-axis.z, 0.0, axis.x));
                vec3 rel = p - base;
                float s0 = clamp(dot(rel, axis), 0.0, hBlade);
                float dseg = length(rel - axis * s0);
                // The blade keeps most of its width to the tip: a blade that
                // narrows to a point is a spike, not a blade.
                float wbl = mix(0.007, 0.014, hb2) * (1.0 - 0.38 * s0 / hBlade);
                float dBlade = dseg - wbl;
                float prof = 1.0 - smoothstep(0.0, 0.014, dBlade);
                if (prof < 0.001) continue;
                if (dBlade < bestD) {
                    bestD = dBlade;
                    fi.n = nPl;
                    fi.tip = s0 / hBlade;
                    fi.mask = prof;
                    fi.col = 0.78 + 0.44 * hashN(vec2(float(cx)*157.3 + float(b)*11.3, float(cz)*173.9 - float(b)*7.7));
                }
            }
        }
    }
    return fi;
}

// per-blade hue/luminance variation (grass: dry straw tips; leaves: hue jitter)
vec3 floraColor(vec3 p, uint mId, float tip, float col)
{
    vec3 var = vec3(col);
    vec3 fine = vec3(0.96 + 0.08 * hashN(p.xz * 113.7));
    if (mId <= 1u) {
        float dry = smoothstep(0.40, 0.95, tip) * (0.20 + 0.40 * hashN(p.xz * 91.7));
        var *= vec3(1.0 + 0.35 * dry, 1.0 - 0.08 * dry, 1.0 - 0.45 * dry);
    } else {
        var *= vec3(0.88 + 0.24 * hashN(p.xz * 71.3));
    }
    return var * fine;
}

// ---- high-res grass cards (alpha-tested cross quads) -------------------------
// Classic grass sprite: two vertical quads per tuft, crossed at a hashed angle.
// The alpha pattern is analytic (resolution-independent "texture"); the card
// ray is intersected against the camera ray so cards occlude the terrain.

float tuftAlpha(vec2 uv, float s1, float s2, out float tint)
{
    float a = 0.0;
    tint = 1.0;
    for (int i = 0; i < 9; ++i) {
        float f = fract(s1 * 11.17 + float(i) * 0.61803 + s2 * 0.37);
        float bx = f * 1.25 - 0.125;                  // blade base x offset
        float bh = 0.62 + 0.38 * fract(f * 7.31);     // per-blade height
        if (uv.y > bh) continue;
        // The blade ARCHES and keeps its width.
        //
        // A straight blade whose width tapers to a point reads as a SPIKE,
        // and grass is not a spike: a blade leans over under its own weight
        // and its tip is a wisp. So the centre line bends over (quadratic,
        // so the bend grows toward the tip), the width is kept much longer,
        // and the tip fades over the last fifth instead of the last tenth.
        float curve = (fract(f * 3.77) - 0.5) * 0.42; // wavy centerline
        float v = uv.y / bh;
        float halfw = 0.045 + 0.035 * fract(f * 1.91);
        halfw *= (1.0 - 0.42 * v);                    // taper toward tip
        float arch = (fract(f * 5.13) - 0.5) * 0.55;  // per-blade arch
        float uc = bx + curve * v + arch * v * v;
        float d = abs(uv.x - uc);
        float edge = 1.0 - smoothstep(halfw * 0.50, halfw, d);
        edge *= 1.0 - smoothstep(0.80, 1.0, v);       // wispy rounded tip
        if (edge >= a) { a = edge; tint = 0.70 + 0.62 * fract(f * 5.13); }
    }
    return a;
}

// Photoreal foliage cards (render-flag bit 13, ON by default). A card is a pair
// of CROSSED VERTICAL quads standing on the ground surface: its plane contains
// world +Y and a horizontal tangent, so the plant grows UP out of the texture
// it is bound to. The photo is a CC0 cutout packed by tools/pack_foliage_cards.py
// into atlas layers 23..27 (RGB = photo, A = silhouette); the procedural
// tuftAlpha pattern is the bit-13-off escape hatch.
//
// A card is BOUND TO THE GROUND TEXTURE under the hit: the layer it samples is
// authored in world.json's "foliageCards" table (ground material -> card name),
// resolved to an atlas layer by the shared cards/cards.json and uploaded by
// TexAtlas into matTex[groundMat].w. Nothing about a specific material or card
// is hardcoded here - a material with no binding reads -1 and grows no card.
// The atlas sampler is REPEAT, so cardSample clamps UVs to avoid edge-wrap
// fringes. Returns alpha; `tint`/`photoAlb`/`photoMix` carry the albedo
// modulation (photo RGB when on, procedural tint when off) for the caller.
float groundCardLayer(vec2 xz)
{
    return uTex.matTex[heightMatNearest(xz)].w;
}

float cardSample(vec2 uv, float s1, float s2, float cardLayer,
                 out float tint, out vec3 photoAlb, out float photoMix)
{
    if ((gRenderFlags & 8192) != 0) {
        vec2 cuv = clamp(uv, vec2(0.0), vec2(1.0));
        vec4 c = textureLod(uTexAtlas, vec3(cuv, cardLayer), 0.0);
        photoAlb = c.rgb;
        tint = 1.0;
        photoMix = 1.0;
        return c.a;
    }
    photoAlb = vec3(1.0);
    photoMix = 0.0;
    return tuftAlpha(uv, s1, s2, tint);
}

struct Card {
    bool  hit;
    float alpha;
    vec3  n;
    vec3  alb;
    float tip;
};

void cardPass(vec3 ro, vec3 rd, float tMax, float gh, float cardLayer,
              float cell, float dens, float wBase, float wSpan, float hBase, float hSpan,
              float seedK, float passPhase, inout float bestT, inout Card c0)
{
    vec3 p = ro + rd * tMax;
    int ix = int(floor(p.x / cell));
    int iz = int(floor(p.z / cell));
    float reach2 = (wBase + wSpan) * (wBase + wSpan) * 0.25 + 0.04;
    for (int dz = -1; dz <= 1; ++dz)
    for (int dx = -1; dx <= 1; ++dx) {
        int cx = ix + dx, cz = iz + dz;
        if (hashN(vec2(float(cx) * 19.1 * seedK, float(cz) * 37.7 * seedK)) > dens) continue;
        float s1 = hashN(vec2(float(cx) * 7.3 * seedK, float(cz) * 11.1 * seedK));
        float s2 = hashN(vec2(float(cx) * 13.7 * seedK, float(cz) * 17.3 * seedK));
        vec2 tpos = vec2((float(cx) + s1) * cell, (float(cz) + s2) * cell);
        vec2 dq = p.xz - tpos;
        if (dot(dq, dq) > reach2) continue;
        float ang = hashN(vec2(float(cx) * 23.1 * seedK, float(cz) * 29.7 * seedK)) * 3.14159;
        vec3 e1 = vec3(sin(ang), 0.0, cos(ang));
        vec3 nCard = vec3(e1.z, 0.0, -e1.x);
        float w = wBase + wSpan * hashN(vec2(float(cx) * 41.3 * seedK, float(cz) * 43.1 * seedK));
        float h = hBase + hSpan * hashN(vec2(float(cx) * 53.9 * seedK, float(cz) * 61.7 * seedK));
        vec3 ctr = vec3(tpos.x, gh, tpos.y);
        // near-field coverage: sample the blade pattern at the GROUND HIT so
        // steep/near views (where short cards cannot occlude) still get blades
        vec3 pHit = ro + rd * tMax;
        float halfW = w * 0.5;
        vec2 uvH = vec2(dot(pHit - ctr, e1) / halfW * 0.5 + 0.5, (pHit.y - ctr.y) / h);
        if (uvH.y >= -0.02 && uvH.y <= 1.0) {
            float ttH;
            vec3 paH; float pmH;
            float aaH = cardSample(uvH, s1 * 97.3 + float(cx) * 7.7 + passPhase, s2 * 53.1 + float(cz) * 3.1, cardLayer, ttH, paH, pmH);
            if (aaH > c0.alpha) {
                float v1h = hashN(vec2(float(cx) * 71.9 * seedK, float(cz) * 83.7 * seedK));
                vec3 gDk = vec3(0.07, 0.36, 0.06) * (0.70 + 0.45 * v1h);
                vec3 gLt = vec3(0.36, 0.70, 0.22) * (0.85 + 0.35 * hashN(vec2(float(cx) * 91.3 + passPhase, float(cz) * 97.1)));
                float tgh = 0.84;
                c0.hit = true;
                c0.alpha = aaH;
                c0.n = nCard;
                c0.tip = 0.75;
                vec3 procH = mix(gDk, gLt, tgh) * ttH * (0.72 + 0.55 * aaH);
                c0.alb = mix(procH, min(paH * (0.85 + 0.30 * aaH), vec3(0.90)), pmH);
            }
        }
        float denom = dot(rd, nCard);
        if (abs(denom) < 0.04) continue;
        float tc = dot(ctr - ro, nCard) / denom;
        if (tc <= 0.0 || tc >= bestT) continue;
        vec3 q = ro + rd * tc;
        float du = dot(q - ctr, e1);
        if (abs(du) > halfW) continue;
        float dv = q.y - ctr.y;
        if (dv < -0.02 || dv > h) continue;
        vec2 uv = vec2(du / halfW * 0.5 + 0.5, dv / h);
        float tt; vec3 pa; float pm;
        float aa = cardSample(uv, s1 * 97.3 + float(cx) * 7.7 + passPhase, s2 * 53.1 + float(cz) * 3.1, cardLayer, tt, pa, pm);
        if (aa < 0.04) continue;
        bestT = tc;
        c0.hit = true;
        c0.alpha = aa;
        c0.n = nCard;
        c0.tip = uv.y;
        float v1 = hashN(vec2(float(cx) * 71.9 * seedK, float(cz) * 83.7 * seedK));
        vec3 gDark = vec3(0.07, 0.36, 0.06) * (0.70 + 0.45 * v1);
        vec3 gLit = vec3(0.36, 0.70, 0.22) * (0.85 + 0.35 * hashN(vec2(float(cx) * 91.3 + passPhase, float(cz) * 97.1)));
        float tg = uv.y * uv.y * (3.0 - 2.0 * uv.y);
        vec3 procC = min(mix(gDark, gLit, tg) * tt * (0.72 + 0.55 * aa), vec3(0.90));
        c0.alb = mix(procC, min(pa * (0.85 + 0.30 * aa), vec3(0.90)), pm);
    }
}

Card grassCard(vec3 ro, vec3 rd, float tMax, float gh, float cardLayer, bool photo)
{
    Card c0;
    c0.hit = false; c0.alpha = 0.0; c0.n = vec3(0.0, 1.0, 0.0);
    c0.alb = vec3(0.0); c0.tip = 0.0;
    float bestT = tMax;
    // Two decorrelated grids of crossed VERTICAL cards standing on gh.
    // Photo cards are a dense TALL meadow: finer cells, higher coverage, and
    // roughly 2-3x the blade height of the sparse procedural tufts. The
    // procedural parameter set is kept EXACTLY as-is for the bit-13-off hatch.
    if (photo) {
        cardPass(ro, rd, tMax, gh, cardLayer, 0.30, 0.92, 0.58, 0.42, 0.55, 0.45, 1.000, 0.0, bestT, c0);
        cardPass(ro, rd, tMax, gh, cardLayer, 0.14, 0.96, 0.20, 0.20, 0.26, 0.24, 0.618, 13.37, bestT, c0);
    } else {
        cardPass(ro, rd, tMax, gh, cardLayer, 0.42, 0.66, 0.50, 0.38, 0.28, 0.40, 1.000, 0.0, bestT, c0);
        cardPass(ro, rd, tMax, gh, cardLayer, 0.17, 0.88, 0.14, 0.16, 0.12, 0.18, 0.618, 13.37, bestT, c0);
    }
    return c0;
}

// analytic water surface hit along ray; returns t or -1.
// Global fixed sea level: the plane is hit wherever the ray crosses y =
// kWaterLevel within [0, tMax], regardless of terrain or object presence.
// Terrain/objects still occlude it because the caller only lets the hit win
// when it is in front of the solid surface.
float waterHit(vec3 ro, vec3 rd, float tMax)
{
    if (abs(rd.y) < 0.001) return -1.0;
    float tw = (kWaterLevel - ro.y) / rd.y;
    if (tw < 0.0 || tw > tMax) return -1.0;
    return tw;
}

// ---- Day / night ------------------------------------------------------------
// Everything below derives from ONE number: the sun's own elevation in
// kSunDir. There is no time-of-day state anywhere in the app - the scene sets
// a sun ("sun": {"elev": -14, "azim": 96} in world.json, or --sun) and the
// shader decides day, dusk or night from it. That keeps headless renders and
// the interactive frame identical.
//
// smoothstep window: full day above y=0.06, full night below y=-0.30.
// 0.56 at the default 34 deg -> night = 0, so nothing changes for the gates.
//
// The night edge was -0.14 until the day clock made the twilight reachable.
// At 18:25 (sun -6.5 deg, y = -0.113) that window read 0.95 night, so dusk
// collapsed to near-black before a blue hour existed: a scene-check against
// real dusk photographs measured luma 14..28 where the references sit at
// 71..135. -0.30 puts full night at -17.5 deg, the end of nautical twilight.
// Both pinned gates stay bit-identical: the day preset (34 deg, y = 0.56) is
// above 0.06 under either window, and the night preset (-30 deg, y = -0.50)
// is below both.
float nightFactor()
{
    return 1.0 - smoothstep(-0.30, 0.06, kSunDir.y);
}

// Direct sun fades out as the sun sinks: below the horizon ndl is still
// positive for downward-tilted faces, so the gate has to be explicit.
float sunFade()
{
    return smoothstep(-0.06, 0.04, kSunDir.y);
}

// ---- daylight balance (scene-linear HDR, before the tone map) ----
// Matched by measurement to the barn reference picture at its sun (15:00 on the
// clock arc): a stronger, warmer sun against less sky fill outdoors, so sunlit
// and shaded wood separate. The weight is EXACTLY 0 for kSunDir.y <= 0.27
// (17:00 on the arc and later), so dusk and night are untouched by design.
const float kDaySunGain = 1.65;
const vec3 kDaySunTint = vec3(1.00, 0.955, 0.88);
const float kDaySkyFill = 0.55;

float dayLight()
{
    return smoothstep(0.27, 0.55, kSunDir.y);
}

// Multiplier on the surface sky-ambient term. Enclosed spaces keep their old
// fill: they get no extra sun, so cutting their sky light would only darken.
// Already a quarter enclosed counts as sheltered (a linear blend still took
// light off the stair inside the barn door).
float dayAmbient(float enclosed)
{
    return mix(mix(1.0, kDaySkyFill, dayLight()), 1.0, smoothstep(0.0, 0.25, enclosed));
}

vec3 sunCol()
{
    return kSunCol * sunFade() * mix(vec3(1.0), kDaySunTint * kDaySunGain, dayLight());
}

// How much of the NOON sky is still lit, as a function of sun elevation.
// This exists because the sky used to be dimmed by nothing at all: measured
// away from the sun it read 164 -> 172 -> 161 -> 141 across 34/12/4/0 deg,
// i.e. as bright at the horizon as at noon, merely desaturated to grey.
//
// Shape requirements (all three are load-bearing):
//   * EXACTLY 1.0 at the default 34 deg (kSunDir.y = 0.559), so every
//     reference shot and every visual_check gate stays bit-identical -
//     smoothstep clamps to 1 above y = 0.35, and mix(0.5, 1.0, 1.0) is 1.0.
//   * Monotonically DECREASING as the sun sinks, with no recovery before the
//     horizon: an earlier two-sided bump peaked at 5.7 deg and opened back up
//     to 1.0 at y = 0, which would have made the sky brighten as it set.
//   * It may keep falling below the horizon with no night penalty, because
//     applyNight REPLACES the sky outright once nightFactor() reaches 1 (y <=
//     -0.30), so this factor has no effect on the moonlit night at all. That
//     is what lets the ramp be monotonic instead of having to squeeze a
//     recovery into the twilight band.
// The floor is 0.36, not 0.50: AgX compresses hard, so a scene-space 0.60 at
// the horizon came out at 0.87 of the day value on screen - measured against
// the required 0.75. The floor has to be set in OUTPUT space and then
// converted, which is why it is deeper than a glance at the curve suggests.
float sunDaylight()
{
    return mix(0.36, 1.0, smoothstep(-0.14, 0.35, kSunDir.y));
}

// How much sunlight the ground throws back up onto down-facing surfaces. It
// was a constant, so eaves, canopies and bellies glowed at night as if lit from
// the floor. Exactly 1 while the sun is well up (the day look is unchanged).
float groundBounceLight()
{
    return mix(0.04, 1.0, smoothstep(-0.10, 0.25, kSunDir.y));
}

// Roughly anti-solar, lifted so it clears the horizon exactly as the sun goes
// under it (moon rises when the sun sets). Shared by the sky disc and the
// surface term, so the lit faces match the disc.
vec3 moonDir()
{
    return normalize(vec3(-kSunDir.x, -kSunDir.y * 0.75 + 0.30, -kSunDir.z));
}

const vec3 kMoonCol = vec3(0.62, 0.70, 0.92) * 0.10;

// Moonlight: a second, much dimmer directional light that takes over at night.
// It uses AO only, NEVER the baked sun shadow - the CPU bake marches the sun's
// direction, so applying it to light from the opposite side would put the
// moonlit faces into shadow.
vec3 moonLight(vec3 n, float ao)
{
    float night = nightFactor();
    if (night <= 0.001)
        return vec3(0.0);
    float ndl = max(dot(n, moonDir()), 0.0);
    return kMoonCol * ndl * night * mix(0.35, 1.0, ao);
}

// Day sky -> night sky, plus moon disc/halo and stars. Applied last in both
// sky variants so the cloud deck, golden-hour tint and sun disc all fade with
// it. `withDetail` skips the per-star hash for the cheap irradiance variant.
vec3 applyNight(vec3 d, vec3 col, bool withDetail)
{
    float night = nightFactor();
    if (night <= 0.001)
        return col;
    // Keep a faint horizon glow: silhouettes must stay readable against it.
    vec3 nightBase = mix(vec3(0.024, 0.036, 0.062), vec3(0.004, 0.008, 0.020),
                         pow(max(d.y, 0.0), 0.55));
    col = mix(col, nightBase, night);

    vec3 md = moonDir();
    float cdm = max(dot(d, md), 0.0);
    col += vec3(0.95, 0.96, 1.00) * 1.7 * pow(cdm, 20000.0) * night;   // disc
    col += vec3(0.55, 0.62, 0.85) * 0.30 * pow(cdm, 900.0) * night;    // corona
    col += vec3(0.26, 0.34, 0.58) * 0.05 * pow(cdm, 10.0) * night;     // wash

    if (withDetail && d.y > 0.0) {
        vec3 ip = floor(d * 190.0);
        vec3 fp = fract(d * 190.0) - 0.5;
        float h = fract(sin(dot(ip, vec3(127.1, 311.7, 74.7))) * 43758.5453);
        float star = smoothstep(0.997, 1.0, h) * (1.0 - smoothstep(0.0, 0.5, length(fp)));
        star *= smoothstep(0.02, 0.22, d.y);                        // horizon haze
        star *= 1.0 - smoothstep(0.0, 0.5, pow(cdm, 4.0));          // moon washout
        col += vec3(0.75, 0.82, 1.0) * star * 0.9 * night;
    }
    return col;
}

// How much cloud there is at `p` of the cloud layer, about 0.2..0.9: heaps
// from a slow field, their edges made of finer and finer round billows that
// drift a little faster, so the shapes change as they go. Each octave is
// turned, or the noise's square grid shows. wnoise: vnoise breaks far from the
// origin, and the drift only ever grows.
float cumulusField(vec2 p, float t)
{
    const mat2 turn = mat2(0.80, 0.60, -0.60, 0.80);
    vec2 wind = vec2(0.030, 0.011) * t;
    vec2 q = p + wind;
    q += 0.26 * (vec2(wnoise(q * 1.9), wnoise(q * 1.9 + 19.3)) - 0.5);
    float v = wnoise(q * 0.95 + 3.1) * 0.62;
    q = turn * q;
    v += wnoise(q * 2.2 + wind * 0.3 + 11.7) * 0.22;
    q = turn * q;
    v += abs(wnoise(q * 4.6 + wind * 0.7 + 5.3) * 2.0 - 1.0) * 0.13;
    q = turn * q;
    v += abs(wnoise(q * 10.3 + wind * 1.5 + 29.1) * 2.0 - 1.0) * 0.07;
    q = turn * q;
    v += abs(wnoise(q * 23.0 + wind * 3.0 + 7.7) * 2.0 - 1.0) * 0.035;
    return v;
}

vec3 skyColor(vec3 d)
{
    // Preetham / Hosek-inspired sky with turbidity-controlled Perez distribution
    // Turbidity 2.2 = clear day; Y distribution shared for RGB tint
    float cosTheta = clamp(d.y, 0.0, 1.0);
    float cosGamma = max(dot(d, kSunDir), 0.0);
    float gamma = acos(clamp(cosGamma, 0.0, 1.0));
    const float T = 2.2;
    float Ay = 0.1787 * T - 1.4630;
    float By = -0.3554 * T + 0.4275;
    float Cy = -0.0227 * T + 5.3251;
    float Dy = 0.1206 * T - 2.5771;
    float Ey = -0.0670 * T + 0.3703;
    float cosThetaSafe = max(cosTheta, 0.07);
    float Ftheta = (1.0 + Ay * exp(By / cosThetaSafe)) / (1.0 + Ay * exp(By));
    float Fgamma = 1.0 + Cy * exp(Dy * gamma) + Ey * cosGamma * cosGamma;
    float Y = Ftheta * Fgamma; // luminance distribution, 1 at zenith/sun
    vec3 base = mix(kHorizon * 1.05, kZenith * 0.95, pow(max(cosTheta, 0.0), 0.55));
    vec3 col = base * (0.82 + 0.30 * clamp(Y * 0.08, 0.0, 1.5));
    // sun disc (sharp) and broad glow, both turbidity-scaled
    col += kSunCol * 0.55 * pow(cosGamma, 1150.0) * clamp(Y * 0.15, 0.0, 2.0);
    col += vec3(1.0, 0.85, 0.6) * 0.48 * pow(cosGamma, 6.0) * clamp(Y * 0.06, 0.2, 1.2);
    // ---- golden-hour warmth: low sun tints the horizon amber/pink ----
    // kSunDir.y ~ sin(elev): 0.56 at 34 deg, ~0.31 at 18 deg, ~0.17 at 10 deg.
    // Measured baseline (before this block was strengthened): peak R-B toward
    // the sun was only +12.6/255 at elev 2 against a high sky at R-B -38, i.e.
    // the gradient had the right SIGN and ~1/3 the magnitude needed to read as
    // a sunset rather than as haze. horizBand was pow(...,3.0), confining the
    // warmth to a band too thin to see.
    // The two FLOORS below (0.20 and 0.15) are the anti-solar terms: they used
    // to be 0.55 and 0.35, which lit the whole horizon ring regardless of where
    // the sun was and made the away-from-sun sky BRIGHTER than the daylight
    // dimming took out (measured: away luma rose 155 -> 160 from 34 to 12 deg,
    // so the golden hour brightened the sky opposite the sun). Warmth must be
    // directional; the sums are kept at 1.95/1.00 so the toward-sun glow is
    // unchanged by this rebalance.
    float lowSun = 1.0 - smoothstep(0.08, 0.55, kSunDir.y);
    float horizBand = pow(1.0 - cosTheta, 1.9);
    vec3 sunsetTint = mix(vec3(1.0, 0.47, 0.12), vec3(1.0, 0.34, 0.26),
                          clamp(cosGamma, 0.0, 1.0) * 0.5);
    col += sunsetTint * horizBand * lowSun * (0.20 + 1.75 * pow(cosGamma, 2.0));
    col = mix(col, col * vec3(1.16, 0.87, 0.72) + vec3(0.07, 0.02, 0.0),
              lowSun * 0.80 * horizBand * (0.15 + 0.85 * clamp(cosGamma, 0.0, 1.0)));
    // ---- fair-weather cumulus, drifting (cumulusField above) ----
    if (d.y > 0.0) {
        // a flat layer overhead: clouds shrink and flatten towards the horizon
        vec2 p = d.xz / (d.y + 0.16) * 1.35;
        float t = pc.misc.y;
        float cm = cumulusField(p, t);
        // few clouds right overhead, so the zenith stays blue
        float cover = 0.555 + 0.08 * smoothstep(0.6, 0.95, d.y);
        float a = smoothstep(cover, cover + 0.05, cm);
        a *= smoothstep(0.015, 0.12, d.y); // gone in the haze above the sea
        if (a > 0.001) {
            // A cloud's top faces away from the horizon on screen. Where there
            // is less cloud above (and towards the sun) the light gets in:
            // white heads, grey-blue bellies.
            vec2 up = -p / (length(p) + 1e-4) * 0.16;
            vec2 toSun = kSunDir.xz / (length(kSunDir.xz) + 1e-4) * 0.06;
            float above = cumulusField(p + up + toSun, t);
            float thick = smoothstep(cover + 0.03, cover + 0.2, cm);
            float lit = clamp(0.7 + (cm - above) * 2.4 - 0.3 * thick, 0.0, 1.0);
            // colours relative to the sky behind, so that they hold up under
            // any "skyHdrGain"; warm by a low sun
            float lum = dot(col, vec3(0.3, 0.55, 0.15));
            vec3 belly = mix(col, vec3(lum), 0.55) *
                         mix(vec3(0.46, 0.50, 0.58), vec3(0.60, 0.48, 0.52), lowSun);
            vec3 head = vec3(lum) * mix(vec3(1.85, 1.82, 1.77), vec3(1.7, 1.22, 0.96), lowSun);
            vec3 cloudCol = mix(belly, head, lit);
            cloudCol += sunsetTint * lowSun * pow(cosGamma, 3.0) * 0.45 * lit;
            // the rim glows where one looks towards the sun
            cloudCol += vec3(1.0, 0.92, 0.8) * pow(cosGamma, 12.0) * (1.0 - thick) * 0.5;
            // far clouds take on the colour of the haze
            cloudCol = mix(cloudCol, col, 0.6 * (1.0 - smoothstep(0.03, 0.25, d.y)));
            col = mix(col, cloudCol, a * 0.96);
        }
    }
    col *= sunDaylight(); // after the clouds, so the deck dims with the sky
    return applyNight(d, col, true);
}

// Cloud-free sky variant for indirect taps (irradiance / fog): the fbm
// cloud deck dominates per-fragment ALU but barely modulates diffuse
// ambient, so indirect lighting uses the analytic gradient + sun only.
// Direct sky pixels and reflections keep the full cloudy skyColor.
vec3 skyColorFast(vec3 d)
{
    float cosTheta = clamp(d.y, 0.0, 1.0);
    float cosGamma = max(dot(d, kSunDir), 0.0);
    float gamma = acos(clamp(cosGamma, 0.0, 1.0));
    const float T = 2.2;
    float Ay = 0.1787 * T - 1.4630;
    float By = -0.3554 * T + 0.4275;
    float Cy = -0.0227 * T + 5.3251;
    float Dy = 0.1206 * T - 2.5771;
    float Ey = -0.0670 * T + 0.3703;
    float cosThetaSafe = max(cosTheta, 0.07);
    float Ftheta = (1.0 + Ay * exp(By / cosThetaSafe)) / (1.0 + Ay * exp(By));
    float Fgamma = 1.0 + Cy * exp(Dy * gamma) + Ey * cosGamma * cosGamma;
    float Y = Ftheta * Fgamma; // luminance distribution, 1 at zenith/sun
    vec3 base = mix(kHorizon * 1.05, kZenith * 0.95, pow(max(cosTheta, 0.0), 0.55));
    vec3 col = base * (0.82 + 0.30 * clamp(Y * 0.08, 0.0, 1.5));
    // sun disc (sharp) and broad glow, both turbidity-scaled
    col += kSunCol * 0.55 * pow(cosGamma, 1150.0) * clamp(Y * 0.15, 0.0, 2.0);
    col += vec3(1.0, 0.85, 0.6) * 0.48 * pow(cosGamma, 6.0) * clamp(Y * 0.06, 0.2, 1.2);
    // ---- golden-hour warmth: low sun tints the horizon amber/pink ----
    // Kept byte-identical in shape to skyColor's block: this variant feeds
    // skyIrradiance / fog, so an ambient that did not follow the visible sky
    // would light the ground at noon while the sky it came from had set.
    // The two FLOORS below (0.20 and 0.15) are the anti-solar terms: they used
    // to be 0.55 and 0.35, which lit the whole horizon ring regardless of where
    // the sun was and made the away-from-sun sky BRIGHTER than the daylight
    // dimming took out (measured: away luma rose 155 -> 160 from 34 to 12 deg,
    // so the golden hour brightened the sky opposite the sun). Warmth must be
    // directional; the sums are kept at 1.95/1.00 so the toward-sun glow is
    // unchanged by this rebalance.
    float lowSun = 1.0 - smoothstep(0.08, 0.55, kSunDir.y);
    float horizBand = pow(1.0 - cosTheta, 1.9);
    vec3 sunsetTint = mix(vec3(1.0, 0.47, 0.12), vec3(1.0, 0.34, 0.26),
                          clamp(cosGamma, 0.0, 1.0) * 0.5);
    col += sunsetTint * horizBand * lowSun * (0.20 + 1.75 * pow(cosGamma, 2.0));
    col = mix(col, col * vec3(1.16, 0.87, 0.72) + vec3(0.07, 0.02, 0.0),
              lowSun * 0.80 * horizBand * (0.15 + 0.85 * clamp(cosGamma, 0.0, 1.0)));
    col *= sunDaylight();
    return applyNight(d, col, false);
}

bool rayAABB(vec3 ro, vec3 invRd, out float t0, out float t1)
{
    vec3 half_ = vec3(pc.b.x * 0.5);
    vec3 tv0 = (-half_ - ro) * invRd;
    vec3 tv1 = (half_ - ro) * invRd;
    vec3 tsm = min(tv0, tv1), tbg = max(tv0, tv1);
    t0 = max(max(tsm.x, tsm.y), tsm.z);
    t1 = min(min(tbg.x, tbg.y), tbg.z);
    return t1 >= max(t0, 0.0);
}


vec3 aces(vec3 x){
    return clamp((x*(2.51*x+0.03))/(x*(2.43*x+0.59)+0.14),0.0,1.0);
}

// ---- AgX tonemapping (adapted from vengi _tonemapping.glsl, MIT, B. Wrensch) --
// Scene-referred, filmic, with three looks. Far better hue/contrast handling
// than the old ACES + ad-hoc colour grade, especially for sky and foliage.
const mat3 kAgxMat = mat3(
    0.842479062253094, 0.0423282422610123, 0.0423756549057051,
    0.0784335999999992, 0.878468636469772,  0.0784336,
    0.0792237451477643, 0.0791661274605434, 0.879142973793104);
const mat3 kAgxMatInv = mat3(
    1.19687900512017,  -0.0528968517574562, -0.0529716355144438,
   -0.0980208811401368, 1.15190312990417,   -0.0980434501171241,
   -0.0990297440797205,-0.0989611768448433,  1.15107367264116);
const float kAgxMinEv = -12.47393;
const float kAgxMaxEv = 4.026069;

vec3 agxContrastApprox(vec3 x){
    vec3 x2 = x*x; vec3 x4 = x2*x2;
    return 15.5*x4*x2 - 40.14*x4*x + 31.96*x4 - 6.868*x2*x + 0.4298*x2 + 0.1191*x - 0.00232;
}
vec3 agxVec(vec3 v){
    v = kAgxMat * v;
    v = clamp(log2(v), kAgxMinEv, kAgxMaxEv);
    v = (v - kAgxMinEv) / (kAgxMaxEv - kAgxMinEv);
    v = agxContrastApprox(v);
    return v;
}
// looks: 0 = Default, 1 = Golden, 2 = Punchy
vec3 agxLook(vec3 v, int look){
    float luma = dot(v, vec3(0.2126, 0.7152, 0.0722));
    vec3 offset = vec3(0.0), slope = vec3(1.0), power = vec3(1.0);
    float sat = 1.0;
    if (look == 1) { slope = vec3(1.0,0.9,0.5); power = vec3(0.8); sat = 0.8; }
    else if (look == 2) { power = vec3(1.35); sat = 1.4; }
    v = pow(v*slope + offset, power);
    return luma + sat*(v - luma);
}
vec3 tonemapAgX(vec3 c, int look){
    c = agxVec(c);
    c = agxLook(c, look);
    c = kAgxMatInv * c;
    c = pow(max(c, vec3(0.0)), vec3(2.2)); // display-linear (EOTF); final pow(1/2.2) re-encodes
    return c;
}

// ---- PBR shading helpers (shared identical code in both backends) ----------

const float PI = 3.14159265;

vec3 fresnelSchlick(vec3 f0, float vdh)
{
    return f0 + (1.0 - f0) * pow(1.0 - vdh, 5.0);
}

float ggxD(float ndh, float a2)
{
    float d = ndh * ndh * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

float smithV(float ndl, float ndv, float a2)
{
    float v = 0.5 / max(ndl * sqrt(ndv * ndv * (1.0 - a2) + a2) +
                        ndv * sqrt(ndl * ndl * (1.0 - a2) + a2), 1e-3);
    return min(v, 6.0);
}

vec3 pbrSpec(vec3 n, vec3 v, vec3 l, vec3 f0, float rough)
{
    vec3 h = normalize(v + l);
    float ndl = max(dot(n, l), 0.0);
    float ndv = max(dot(n, v), 0.0);
    float ndh = max(dot(n, h), 0.0);
    float vdh = max(dot(v, h), 0.0);
    float a2 = rough * rough * rough * rough;
    return fresnelSchlick(f0, vdh) * ggxD(ndh, a2) * smithV(ndl, ndv, a2);
}

// ---- Explicit point light sources -----------------------------------------
// The exterior scene is sun/sky driven, but caves/interiors need emitters
// (torches, lanterns, lava) routed through the same PBR model. The app
// uploads them as a tiny std140 UBO bound to binding 25 so both backends
// sample the same data.
layout(std430, set = 0, binding = 25) readonly buffer LightUBO {
    vec4 lightPosRadius[256];   // x/y/z = metres, w = falloff radius
    vec4 lightColorIntensity[256]; // x/y/z = linear-ish colour, w = intensity
    int  lightCount;
    int  lightK;   // per-pixel nearest-K, 1..8 (CPU-clamped)
    int  lightBodyCm; // the shadow ray stops this far short of a light (cm)
    int  lightDayDimPct; // share of a lamp that open daylight removes
    // voxel/lamp_shadow.hpp: a map per light (-1 = none), then the maps - for
    // each cube face kShadowFace^2 distances to the first voxel, a byte each
    int  lampShadowSlot[256];
    uint lampDepth[];
} lights;

const int kShadowFace = 48;     // keep in step with voxel/lamp_shadow.hpp
const float kShadowBias = 0.12;

float lampDepthByte(int at)
{
    return float((lights.lampDepth[at >> 2] >> ((at & 3) * 8)) & 255u);
}

// set by an indoor surface: its lamp shadows get a soft edge. The normal is the
// surface's own, for the receiver-plane distance below.
bool gSoftLampShadows = false;
vec3 gSoftLampNormal = vec3(0.0, 1.0, 0.0);
const float kSoftLampTan = 0.17; // half-width of the soft edge, about 10 degrees

// The map's distance in direction `d` (nearest texel of whichever face it hits).
float lampDepthToward(int slot, vec3 d, float radius)
{
    vec3 m = abs(d);
    int major = m.x >= m.y ? (m.x >= m.z ? 0 : 2) : (m.y >= m.z ? 1 : 2);
    int face = major * 2 + (d[major] < 0.0 ? 1 : 0);
    float inv = 1.0 / max(m[major], 1e-6);
    vec2 at = (vec2(d[(major + 1) % 3], d[(major + 2) % 3]) * inv + 1.0) *
              0.5 * float(kShadowFace);
    ivec2 t = clamp(ivec2(floor(at)), ivec2(0), ivec2(kShadowFace - 1));
    float v = lampDepthByte((slot * 6 + face) * kShadowFace * kShadowFace +
                            t.y * kShadowFace + t.x);
    return v >= 254.5 ? 1e9 : v / 255.0 * radius;
}

// The same comparison over 24 directions around the surface point. Directions,
// not texels of one face: a shadow edge can run right along a face border. Each
// direction is compared with where it meets the receiving plane, so a floor
// seen at a slant does not shadow itself.
float lampMapVisibilitySoft(int slot, vec3 rel, float radius)
{
    float dist = length(rel);
    vec3 d = rel / max(dist, 1e-6);
    vec3 t = normalize(cross(abs(d.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), d));
    vec3 b = cross(d, t);
    float plane = dot(gSoftLampNormal, rel);
    float lit = 0.0;
    for (int k = 0; k < 24; ++k) {
        float r = sqrt((float(k) + 0.5) / 24.0) * kSoftLampTan;
        float a = float(k) * 2.39996323;
        vec3 dir = normalize(d + t * (r * cos(a)) + b * (r * sin(a)));
        float facing = dot(gSoftLampNormal, dir);
        float at = plane / (abs(facing) > 1e-3 ? facing : 1e-3);
        at = at > 0.0 ? clamp(at, dist - 1.0, dist + 1.0) : dist;
        if (at <= lampDepthToward(slot, dir, radius) + kShadowBias)
            lit += 1.0;
    }
    return lit / 24.0;
}

// How much of the lamp reaches `lamp + rel`: four map texels compared with the
// distance (lampMapVisibility on the CPU is the same rule). The soft variant is
// a draw-time filter only.
float lampMapVisibility(int slot, vec3 rel, float radius)
{
    float dist = length(rel);
    vec3 m = abs(rel);
    int major = m.x >= m.y ? (m.x >= m.z ? 0 : 2) : (m.y >= m.z ? 1 : 2);
    int face = major * 2 + (rel[major] < 0.0 ? 1 : 0);
    float inv = 1.0 / max(m[major], 1e-6);
    vec2 at = (vec2(rel[(major + 1) % 3], rel[(major + 2) % 3]) * inv + 1.0) *
              0.5 * float(kShadowFace) - 0.5;
    ivec2 c = ivec2(floor(at));
    vec2 f = at - vec2(c);
    int first = (slot * 6 + face) * kShadowFace * kShadowFace;
    float lit = 0.0;
    for (int k = 0; k < 4; ++k) {
        ivec2 t = clamp(c + ivec2(k & 1, k >> 1), ivec2(0), ivec2(kShadowFace - 1));
        float v = lampDepthByte(first + t.y * kShadowFace + t.x);
        if (v >= 254.5 || dist <= v / 255.0 * radius + kShadowBias)
            lit += ((k & 1) != 0 ? f.x : 1.0 - f.x) * ((k >> 1) != 0 ? f.y : 1.0 - f.y);
    }
    return lit;
}

// Defined later by common_svo.glsl / common_splat.glsl.
#ifdef SPLAT_BACKEND
float lightVisibilitySPlat(vec3 ro, vec3 rd, float maxDist);
#else
float lightVisibilitySvo(vec3 ro, vec3 rd, float maxDist);
#endif

// Enclosure estimated from the two fields every backend already has. A cave
// is BOTH fully sun-shadowed and locally occluded; an outdoor alcove is
// shadowed but still sees the sky (AO stays high), and open ground is neither.
// The product therefore isolates "no direct light AND no local sky exposure"
// without any extra data — and, crucially, WITHOUT the heightfield, which the
// splat backend cannot trust for cavities carved into terrain.
float aoShEnclosure(float ao, float sh)
{
    // Needs BOTH the master enclosure switch (bit 8) and the two fields it is
    // derived from (bits 0/1). Without the bit-8 term VF_RENDER_FLAGS=255 did
    // NOT restore the pre-enclosure behaviour: this proxy kept darkening every
    // shadowed+occluded surface, and a cave A/B came back identical either way
    // (measured 45.26 mean luma, bit 8 on vs off).
    if ((gRenderFlags & (256 | 3)) != (256 | 3))
        return 0.0;
    return clamp((1.0 - ao) * (1.0 - sh), 0.0, 1.0);
}

// How much of a lamp's light is left once daylight has taken its share: all of
// it at night and in enclosed space, 1 - lightDayDimPct in the open under a
// high sun. The ramp follows the sun's height, so lamps come on gradually
// through the evening.
float lampGain(float enclosed)
{
    float day = smoothstep(0.0, 0.35, kSunDir.y);
    return 1.0 - float(lights.lightDayDimPct) * 0.01 * day * (1.0 - enclosed);
}

vec3 applyLights(vec3 p, vec3 n, vec3 V, vec2 reflRough, vec3 alb,
                 float enclosed)
{
    int count = clamp(lights.lightCount, 0, 256);
    float gain = lampGain(enclosed);
    if (count <= 0 || gain <= 0.0)
        return vec3(0.0);
    // Adjustable cost control: shade at most K nearest in-range lights.
    // Phase 1 is pure ALU (distance + facing); only the K winners pay the
    // 16-step visibility march in phase 2, so the worst case is K marches
    // no matter how large the global emitter budget grows.
    int K = clamp(lights.lightK, 1, 8);
    int sel[8];
    float selD[8];
    for (int s = 0; s < 8; ++s) { sel[s] = -1; selD[s] = 1e30; }
    for (int i = 0; i < 256; ++i) {
        if (i >= count)
            break;
        if (lights.lightPosRadius[i].w < 0.0)
            continue; // one of the studio's lamps (studioLamps)
        vec3 toLight = lights.lightPosRadius[i].xyz - p;
        float radius = max(lights.lightPosRadius[i].w, 0.001);
        float dist = length(toLight);
        if (dist <= 0.001 || dist >= radius)
            continue;
        if (max(dot(n, toLight / dist), 0.0) <= 0.0)
            continue;
        // insertion into the K-nearest set (K <= 8, linear is cheapest)
        for (int s = 0; s < 8; ++s) {
            if (s >= K)
                break;
            if (dist < selD[s]) {
                for (int t = 7; t > s; --t) {
                    sel[t] = sel[t - 1];
                    selD[t] = selD[t - 1];
                }
                sel[s] = i;
                selD[s] = dist;
                break;
            }
        }
    }
    if (sel[0] < 0)
        return vec3(0.0);
    float rough = clamp(reflRough.y, 0.05, 1.0);
    vec3 f0 = vec3(0.04) + vec3(reflRough.x) * 0.70;
    vec3 total = vec3(0.0);
    for (int s = 0; s < 8; ++s) {
        if (s >= K || sel[s] < 0)
            break;
        int i = sel[s];
        vec3 lightPos = lights.lightPosRadius[i].xyz;
        float radius = max(lights.lightPosRadius[i].w, 0.001);
        vec3 toLight = lightPos - p;
        float dist = length(toLight);
        vec3 l = toLight / dist;
        float ndl = max(dot(n, l), 0.0);
        float atten = clamp(1.0 - dist / radius, 0.0, 1.0);
        atten *= atten;
        vec3 ro = p + n * 0.15;
        // "Shadows" (bit 1) governs EVERY occlusion march, not only the sun's.
        // Point lights used to march unconditionally, so the toggle could be
        // off with every lamp still casting - a label saying Shadows would
        // have been untrue. Off = the light passes through geometry, the same
        // reading the sun march has when the bit is clear.
        float vis = 1.0;
        if ((gRenderFlags & 2) != 0) {
            // a lamp's own glass and post must not shadow what is under it
            float reach = max(dist - float(lights.lightBodyCm) * 0.01, 0.06);
            int slot = lights.lampShadowSlot[i];
            // the map sees every voxel, however thin
            float mapped = slot < 0 ? 1.0
                           : gSoftLampShadows && s < 2 // the two nearest: cost
                               ? lampMapVisibilitySoft(slot, ro - lightPos, radius)
                               : lampMapVisibility(slot, ro - lightPos, radius);
#ifdef SPLAT_BACKEND
            // the coarse march stands in only for a light without a map
            vis = slot >= 0 ? mapped : lightVisibilitySPlat(ro, l, reach);
#else
            // exact voxel march here; micro objects add their own through it
            vis = mapped > 0.0 ? mapped * lightVisibilitySvo(ro, l, reach) : 0.0;
#endif
        }
        if (vis <= 0.0)
            continue;
        vec3 spec = pbrSpec(n, V, l, f0, rough);
        vec3 colLight = lights.lightColorIntensity[i].rgb *
                        lights.lightColorIntensity[i].w;
        total += (alb * ndl * 0.55 + spec * ndl) * colLight * atten * vis;
    }
    return total * gain;
}

// The animation studio's lamps (app/world/studio_lamps.cpp), marked by a radius
// below zero: -1 shines from the direction in xyz, -2 from everywhere. No
// shadows: they stand for a soft set, not for the sun. They fill the buffer
// alone, so the first one tells whether there are any.
vec3 studioLamps(vec3 n, vec3 V, vec2 reflRough, vec3 alb)
{
    if (lights.lightCount <= 0 || lights.lightPosRadius[0].w >= 0.0)
        return vec3(0.0);
    const float rough = clamp(reflRough.y, 0.05, 1.0);
    const vec3 f0 = vec3(0.04) + vec3(reflRough.x) * 0.70;
    vec3 total = vec3(0.0);
    for (int i = 0; i < min(lights.lightCount, 8); ++i) {
        const float kind = lights.lightPosRadius[i].w;
        const vec3 light = lights.lightColorIntensity[i].rgb * lights.lightColorIntensity[i].w;
        if (kind < -1.5) {
            total += alb * light;
            continue;
        }
        const vec3 l = lights.lightPosRadius[i].xyz;
        total += (alb + pbrSpec(n, V, l, f0, rough)) * max(dot(n, l), 0.0) * light;
    }
    return total;
}

// 3-tap analytic-sky irradiance: full hemisphere integral approximated by
// tilted taps so the ambient follows the sun direction and sky gradient.
vec3 skyIrradiance(vec3 n)
{
    vec3 up = vec3(0.0, 1.0, 0.0);
    vec3 a = normalize(n * 0.6 + up * 0.4);
    vec3 b = normalize(n * 0.7 + kSunDir * 0.3);
    vec3 c = normalize(n * 0.15 + up * 0.85);
    return skyColorFast(a) * 0.42 + skyColorFast(b) * 0.28 + skyColorFast(c) * 0.30;
}

// aerial-perspective fog: sky-tinted, sun-warmed, altitude-attenuated
vec3 fogColor(vec3 rd, vec3 p)
{
    vec3 fc = skyColorFast(rd) * 0.88;
    float sunAmt = pow(clamp(dot(rd, kSunDir), 0.0, 1.0), 3.0);
    float lowSun = 1.0 - smoothstep(0.08, 0.55, kSunDir.y);
    fc += mix(vec3(1.0, 0.75, 0.45), vec3(1.0, 0.55, 0.30), lowSun) * (0.10 + 0.12 * lowSun) * sunAmt;
    fc *= clamp(0.60 + 0.40 * clamp((p.y + 1.5) * 0.08, 0.0, 1.0), 0.0, 1.0);
    return fc;
}

// valley/river mist factor: dense near the water table, fading with height.
// Shared by both backends so mist over the stream matches the reference mood.
float mistFactor(vec3 ro, vec3 p, float t)
{
    float h = max(p.y + 0.9, 0.0);
    float lowBand = exp(-h * 0.55);
    float dist = 1.0 - exp(-t * 0.006);
    float drift = 0.75 + 0.25 * vnoise(p.xz * 0.8 + vec2(pc.misc.y * 0.05, 0.0));
    return clamp(lowBand * dist * drift, 0.0, 1.0);
}

// ---- IBL infrastructure (environment cubemap + BRDF LUT) ----------

// IBL: pre-filtered environment cubemap + BRDF LUT
//
// NOT in the micro shaders. The micro set uses binding 11 for the mesh
// vertices (a storage buffer) and 12 for uOutHdr (a storage image), so a
// sampler declared there reads the wrong descriptor type. In the raster mesh
// pipeline the vertex stage then sees binding 11 as a buffer and the fragment
// stage as a cubemap, and Adreno's compiler (libllvm-qgl) segfaults in
// vkCreateGraphicsPipelines. The environment is black in this renderer (the
// fur pass binds a 1x1 black cubemap/LUT), so the micro IBL term is zero.
#if !defined(VOXELFORGE_MICRO_BACKEND) && !defined(VOXELFORGE_NO_ENV)
layout(set = 0, binding = 11) uniform samplerCube uEnvCubemap;
layout(set = 0, binding = 12) uniform sampler2D uBRDFLUT;
#endif
const float kIBLIntensity = 1.0;

// Grazing-reflectance ceiling (the Schlick "F90" endpoint).
//
// The textbook value is 1.0, which makes every surface a near-perfect mirror
// of the environment as it turns away from the camera. A silhouette IS that
// case: ndv -> 0 on the outline, so pow(1 - ndv, 5) -> 1 exactly where the
// object meets the background, and kS -> 1.0 hands the pixel fully to the sky
// cubemap. That is the white "wet" rim. Clamping F90 turns the environment
// into a TINT at the outline instead of a replacement, while leaving the
// face-on response alone (there pow -> 0 and kS stays at f0, so a flat wall
// keeps its own colour). Raise it to make reflections read stronger again.
const float kIblF90 = 0.32;

// Pre-filtered mip levels for IBL (0 = rough, 5 = smooth)
const float kEnvMipLevels = 5.0;

#if defined(VOXELFORGE_MICRO_BACKEND) || defined(VOXELFORGE_NO_ENV)
vec3 sampleEnv(vec3 d) { return vec3(0.0); }
vec3 iblIrradiance(vec3 n) { return vec3(0.0); }
vec3 iblContribution(vec3 n, vec3 V, vec3 f0, float rough) { return vec3(0.0); }
#else
vec3 sampleEnv(vec3 d)
{
    return textureLod(uEnvCubemap, d, 0.0).rgb * kIBLIntensity;
}

vec3 iblIrradiance(vec3 n)
{
    vec3 irr = textureLod(uEnvCubemap, n, 1.0).rgb * PI;
    return irr;
}

vec3 iblContribution(vec3 n, vec3 V, vec3 f0, float rough)
{
    vec3 R = reflect(-V, n);
    float vdh = max(dot(R, V), 0.0);
    float envRough = max(rough, 0.05);
    vec3 prefiltered = sampleEnv(R);
    vec2 brdf = texture(uBRDFLUT, vec2(vdh, envRough)).rg;
    vec3 kS = f0 + (vec3(kIblF90) - f0) * pow(1.0 - vdh, 5.0);
    vec3 kD = (1.0 - kS) * (1.0 - f0);
    vec3 diffuse = iblIrradiance(n) * kD;
    vec3 specular = prefiltered * (kS * envRough + (1.0 - envRough) * vec3(brdf, 0.0));
    return kD * diffuse + specular;
}
#endif // VOXELFORGE_MICRO_BACKEND

// terrain-only shadow: same march but occluders are the records-derived
// heightfield only (no object volume). Used for the submerged lake bed so its
// reflected appearance stays independent of object add/remove.
float softShadowTerrain(vec3 ro, vec3 rd)
{
    float res = 1.0;
    float t = 0.05;
    for (int i = 0; i < 62; ++i) {
        vec3 sp = ro + rd * t;
        float s = sp.y - heightAt(sp.xz);
        res = min(res, 9.0 * max(s, pc.b.y * 0.45) / t);
        t += clamp(max(s, pc.b.y * 0.35) * 0.85, 0.05, 1.2);
        if (res < 0.004 || t > 40.0)
            break;
    }
    return clamp(res, 0.0, 1.0);
}


// Vegetation + flora micro detail shared by the SVO and splat backends.
// The second shadow evaluation runs after grassDetail perturbs the normal
// (same order as the original inline code). SPLAT_BACKEND selects the march
// (preprocessor: the other branch is removed before compilation, so each
// backend only needs its own shadow function defined).
float softShadow(vec3 ro, vec3 rd);
float softShadowSplat(vec3 ro, vec3 rd);
void applyFlora(vec3 p, vec3 rd, vec3 ro, uint mId, bool useBaked, float shBaked,
                inout vec3 alb, inout vec3 n, inout float sh, inout float ao)
{
    // ---- backlit transmission (render-flag bit 11) ------------------------
    // Thin organic matter passes light: the "hair and leaves glow when the sun
    // is behind them" cue that a more physically-correct diffuse lobe still
    // cannot produce, because when a leaf faces away from the sun N.L is zero
    // and no gain on that lobe lights it. This adds a warm tint to the material
    // that the existing terms then carry. Strongest when looking toward the sun
    // (rd is camera -> surface, kSunDir is surface -> sun) and when the surface
    // normal faces away from it. OFF by default so the shipped look and every
    // gate stay bit-exact until this has been measured.
    if ((gRenderFlags & 2048) != 0 &&
        (mId <= 1u || mId == 8u || mId == 21u)) {
        const float back = pow(max(dot(rd, -kSunDir), 0.0), 3.0);
        const float away = 1.0 - max(dot(n, kSunDir), 0.0);
        alb += vec3(0.30, 0.20, 0.08) * (back * away) * alb;
    }

    if ((gRenderFlags & 4) != 0 && alb.g > alb.r * 1.15) { // vegetation micro detail
        alb = grassDetail(alb, p, n);
        float shR = 1.0;
        if (useBaked) {
            shR = shBaked;
        } else if ((gRenderFlags & 2) != 0) {
#ifdef SPLAT_BACKEND
            shR = softShadowSplat(p + n * 0.35, kSunDir);
#else
            shR = softShadow(p + n * 0.35, kSunDir);
#endif
        }
        sh = min(sh, shR + 0.15);
    }

    // ---- flora field: ground-bound foliage cards + leaf clusters (near-field) ----
    // A card stands vertically on the ground and is bound to the GROUND TEXTURE
    // under the hit, by the authored "foliageCards" table (groundCardLayer).
    // Small-voxel plants are gone; these photo cutouts are the ground cover for
    // every bound ground material. The bit-13-off path is the byte-exact
    // procedural escape hatch.
    // Bit 13 now drives the RASTER ground-foliage cards in FurPass (real
    // quads, per-fragment alpha, G-buffer depth test - the micro-object card
    // approach). The old shading-level photo path is disabled so the two do
    // not stack; keeping `photoOn` false also keeps this block byte-identical
    // to the pre-card renderer for every view.
    bool photoOn = false;
    float cardLayer = groundCardLayer(p.xz); // authored binding, -1 = no card
    bool cardGround = cardLayer >= 0.0;
    // The virtual blade cards and tufts trace rays for every grass and leaf
    // pixel: about 45 ms a frame on a phone (Adreno 810) and 11 ms at 1080p on
    // an RTX 4090 laptop. They follow the "Grass and leaves" switch (render
    // flag bit 13); the blade streaks, which cost nothing measurable, stay.
    const bool tufts = (gRenderFlags & 8192) != 0;
    if ((gRenderFlags & 4) != 0 &&
        ((mId <= 1u) || (mId == 8u) || (photoOn && cardGround))) {
        float lod = 1.0 - smoothstep(12.0, 40.0, length(p - ro));
        if (lod > 0.001) {
            if (mId <= 1u) {
                // vertical blade streaks: anisotropic world-space texture (3-4 cm
                // wide, tall) - reads as blades from every angle, unlike isotropic
                // per-pixel noise. Wind-sheared via pc.misc.y.
                float ghS = heightAt(p.xz);
                float hgt = clamp((p.y - ghS) * 2.2, 0.0, 1.0);
                float sx1 = p.x * 26.0 + p.z * 13.0;
                float streak = vnoise(vec2(sx1 + pc.misc.y * 0.45 + fbm(p.xz * 2.1) * 2.0, p.y * 2.9));
                float blade = 0.55 + 0.45 * fract(hashN(p.xz * 31.7) + streak * 13.1);
                vec3 gshade = mix(vec3(0.78, 0.90, 0.70), vec3(1.16, 1.19, 0.96), blade);
                alb *= mix(vec3(1.0), gshade, lod);
                vec3 bn = normalize(vec3(0.0, 0.85, 0.0)
                     + 0.45 * vec3(fract(streak * 7.31) - 0.5, 0.0, fract(streak * 11.7) - 0.5));
                n = normalize(mix(n, bn, 0.60 * lod * hgt * smoothstep(0.20, 0.85, streak)));
                ao *= mix(0.55, 1.05, hgt);          // dark roots, lit tips
                // silhouette cards (ray-space crossed alpha sprites) -- the
                // procedural escape hatch. Also the fallback when bit 13 is on
                // but this ground material has no foliage-card binding.
                if (tufts && (!photoOn || !cardGround)) {
                    Card cd = grassCard(ro, rd, length(p - ro), ghS, 57.0, false);
                    if (cd.hit) {
                        float m = cd.alpha * lod;
                        vec3 bn2 = normalize(cd.n * 0.50 + vec3(0.0, 0.80, 0.0));
                        bn2 = normalize(bn2 + 0.40 * vec3(fract(streak * 7.31) - 0.5, 0.0, fract(streak * 3.17) - 0.5));
                        n = normalize(mix(n, bn2, m * 0.92));
                        alb *= cd.alb * (0.90 + 0.20 * streak);
                        float tg = cd.tip * cd.tip * (3.0 - 2.0 * cd.tip);
                        ao *= mix(0.50, 1.05, tg);
                    }
                }
            }
            // Ground-bound photographic cards (bit 13): crossed VERTICAL quads
            // standing on the ground texture, sampled by the card layer the
            // author bound to that ground material in world.json. Skipped
            // entirely with bit 13 off, so the escape hatch is byte-exact.
            if (photoOn && cardGround) {
                float ghC = heightAt(p.xz);
                float sc = 0.5 + 0.5 * fract(hashN(p.xz * 31.7));
                Card cd = grassCard(ro, rd, length(p - ro), ghC, cardLayer, true);
                if (cd.hit) {
                    float m = cd.alpha * lod;
                    vec3 bn2 = normalize(cd.n * 0.50 + vec3(0.0, 0.80, 0.0));
                    bn2 = normalize(bn2 + 0.40 * vec3(fract(sc * 7.31) - 0.5, 0.0, fract(sc * 3.17) - 0.5));
                    n = normalize(mix(n, bn2, m * 0.92));
                    // A photo card CARRIES its own green/straw colour: blend
                    // the photographic blade over the ground rather than
                    // multiply (brown floodplain soil * green photo = mud).
                    alb = mix(alb, cd.alb, clamp(m * 1.15, 0.0, 1.0));
                    float tg = cd.tip * cd.tip * (3.0 - 2.0 * cd.tip);
                    ao *= mix(0.50, 1.05, tg);
                }
            }
            if (!tufts)
                return;
            float gh = (mId == 8u) ? p.y - 0.12 : heightAt(p.xz);
            FloraInfo fi = floraField(p, gh, (mId == 8u) ? 1u : 0u);
            // Photo cards own a bound ground material when enabled; keep
            // procedural tufts for the escape hatch, unbound ground, and
            // canopy leaf clusters.
            if (fi.mask * lod > 0.02 && (!photoOn || !cardGround || mId == 8u)) {
                vec3 bn = fi.n;
                if (mId == 8u) {               // two-sided leaves: face the viewer
                    if (dot(bn, rd) > 0.0) bn = -bn;
                    bn = normalize(bn * 0.75 + vec3(0.0, 0.25, 0.0));
                } else {                       // blades: wall-like, up near the base
                    bn = normalize(mix(vec3(0.0, 0.40, 0.0), bn, 0.35 + fi.tip * 0.65));
                }
                float m = fi.mask * lod;
                n = normalize(mix(n, bn, m * m * (3.0 - 2.0 * m) * 0.9));
                alb *= floraColor(p, mId, fi.tip, fi.col);
                // height-graded self-occlusion: dark roots, lit tips
                float t2 = fi.tip * fi.tip * (3.0 - 2.0 * fi.tip);
                ao *= mix(0.68, 1.08, t2);
            }
        }
    }
}

// ---- the sea's surface -----------------------------------------------------
// Both water paths (splat and SVO) call these, never a private copy.

#ifdef VF_MOBILE
const int kWaveCount = 9;
const int kBedSpots = 1;
#else
const int kWaveCount = 22;
const int kBedSpots = 3;
#endif

// How much of the water one pixel covers, metres, at distance t along rd.
float waterFootprint(vec3 rd, float t)
{
    return t * 2.0 * pc.a.x / max(pc.a.w, 1.0) / sqrt(max(abs(rd.y), 0.03));
}

// The normal of the sea at xz: travelling waves from a long swell down to
// ripples, with peaked crests, bent by slow noise so that no row repeats.
// Waves too short for the pixel are left out of the normal and returned as
// `roughness` (the variance of the slopes they would have had), which widens
// the glitter and the reflection instead of shimmering.
vec3 waterNormal(vec2 xz, float footprint, out float roughness)
{
    float t = pc.misc.y;
    vec2 q = xz + 3.2 * (vec2(wnoise(xz * 0.071 + t * 0.021),
                              wnoise(xz * 0.071 - t * 0.017 + 17.3)) - 0.5);
    // gusts: patches of rougher and of calmer water
    float gust = 0.55 + 0.9 * wnoise(xz * 0.045 + vec2(t * 0.06, t * 0.025));
    vec2 slope = vec2(0.0);
    roughness = 0.0004;
    float len = 9.0;
    for (int i = 0; i < kWaveCount; ++i) {
        float h = fract(float(i) * 0.61803399 + 0.17);
        // the swell holds its course; short waves run every which way
        float spread = mix(0.5, 2.6, min(float(i) / 12.0, 1.0));
        float angle = 1.22 + (h - 0.5) * 2.0 * spread;
        vec2 d = vec2(cos(angle), sin(angle));
        float k = 6.2831853 / len;
        float phase = k * dot(d, q) + sqrt(9.81 * k) * t * 0.82 + h * 40.0;
        float steep = (i < 3 ? 0.036 : 0.046) * (len < 1.2 ? gust : 1.0);
        float seen = smoothstep(2.0, 5.0, len / max(footprint, 1e-4));
        // peaked crests and broad troughs
        float peak = exp(sin(phase) - 1.0) * 2.0;
        slope += d * (steep * seen * peak * cos(phase));
        roughness += 0.5 * steep * steep * (1.0 - seen * seen);
        len *= 0.81;
    }
    return normalize(vec3(-slope.x, 1.0, -slope.y));
}

// Where the open sea melts into the sky: 0 near, 1 at the horizon. post.comp
// has the same two lines (its sky gain must follow the same haze).
float seaHaze(vec3 rd, float t)
{
    return max(1.0 - smoothstep(0.0, 0.03, -rd.y), smoothstep(80.0, 500.0, t));
}

// The sky as the water mirrors it, blurred by the waves not resolved.
vec3 waterSky(vec3 R, float roughness)
{
    R.y = abs(R.y) + 0.6 * sqrt(roughness);
    return skyColor(normalize(R));
}

// The sun (or the moon) broken into glitter on the facets that mirror it.
vec3 waterGlitter(vec3 rd, vec3 n, float roughness, vec3 toLight, vec3 light)
{
    vec3 h = normalize(toLight - rd);
    if (h.y <= 0.05 || toLight.y <= -0.02)
        return vec3(0.0);
    vec2 off = h.xz / h.y - n.xz / n.y;
    float var = roughness + 0.0012;
    float d = exp(-dot(off, off) / (2.0 * var)) / (6.2831853 * var);
    float f = 0.02 + 0.98 * pow(1.0 - max(dot(h, -rd), 0.0), 5.0);
    return light * min(f * d / (4.0 * max(dot(-rd, n), 0.12)), 14.0);
}

// The height texture holds the world only and repeats its rim outwards. Past
// (and just before) the rim the sea is taken to get deeper, or every shoal on
// the rim would run on to the horizon, surf and all. Returns metres inwards.
float seaOffshore(vec2 xz)
{
    return max(max(abs(xz.x), abs(xz.y)) - 0.5 * pc.b.x + 6.0, 0.0);
}

// The bed comes in voxel steps: away from the water's edge its depth is taken
// as the average over a metre.
float seaDepth(vec2 xz)
{
    float here = max(kWaterLevel - heightAt(xz), 0.0);
    float around = max(kWaterLevel - smoothBedAt(xz), 0.0);
    float depth = mix(here, around, smoothstep(0.0, 0.08, here));
    return depth + seaOffshore(xz) * 0.22;
}

vec2 seaSurf(vec2 xz, float depth)
{
    float shore = 1.0 - smoothstep(0.0, 5.0, seaOffshore(xz));
    return shore > 0.0 ? breakers(xz, depth) * shore : vec2(0.0);
}

// The water seen from above at `pw`: `reflected` is what the surface mirrors
// (the sky, or what the backend's reflection ray hit). The bed is drawn here,
// seen through the water along the refracted ray, so that the surface can be
// opaque: half-transparent water disks that overlap would show as patches.
vec3 seaColor(vec3 rd, vec3 pw, float tWater, vec3 n, float roughness, vec3 reflected,
              float footprint)
{
    float depth = seaDepth(pw.xz);
    vec3 down = refract(rd, n, 0.75);
    down.y = min(down.y, -0.25);
    // the bed under the bent ray (its depth is taken twice: it slopes)
    float reach = depth / -down.y;
    float bedDepth = seaDepth(pw.xz + down.xz * reach);
    reach = 0.5 * (reach + bedDepth / -down.y);
    vec3 bedAt = vec3(pw.x + down.x * reach, kWaterLevel - bedDepth, pw.z + down.z * reach);

    float day = sunFade() * max(kSunDir.y, 0.0);
    vec3 skyFill = skyIrradiance(vec3(0.0, 1.0, 0.0));
    // red goes first, then green, so shallows are turquoise and depths blue
    vec3 through = exp(-(reach + bedDepth * 0.7) * vec3(0.62, 0.17, 0.13));
    // what the water itself sends back, lit from above
    vec3 body = vec3(0.010, 0.085, 0.105) * (sunCol() * (0.25 + 0.9 * day) + skyFill * 0.8);
    // looking into a wave against the sun lights it from within
    body += sunCol() * vec3(0.01, 0.10, 0.08) * pow(max(dot(rd, kSunDir), 0.0), 3.0) *
            (1.0 - n.y) * 6.0;
    vec3 col = body * (1.0 - through);
    if (through.g > 0.03) {
        // the bed's materials lie in squares: blend those of a few spots
        vec3 alb = vec3(0.0);
        float turn = 6.2831853 * wnoise(bedAt.xz * 1.9);
        for (int i = 0; i < kBedSpots; ++i) {
            float a = turn + float(i) * 6.2831853 / float(kBedSpots);
            vec2 at = bedAt.xz + (0.35 + 0.4 * float(i)) * vec2(cos(a), sin(a));
            uint mId = heightMatNearest(at);
            alb += detailAlbedo(kPalette[mId], bedAt, vec3(0.0, 1.0, 0.0), mId) /
                   float(kBedSpots);
        }
        float web = causticAt(bedAt.xz, pc.misc.y) * (1.0 - smoothstep(0.03, 0.12, footprint)) *
                    smoothstep(0.02, 0.25, bedDepth) * exp(-bedDepth * 0.8);
        col += alb * through * (sunCol() * day * (0.85 + 1.0 * web) + skyFill * 0.45);
    }

    float facing = max(dot(-rd, n), 0.0);
    float fres = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
    fres = mix(fres, min(fres, 0.55), min(roughness * 18.0, 1.0)); // rough water mirrors less
    col = mix(col, reflected, fres);
    col += waterGlitter(rd, n, roughness, kSunDir, sunCol());
    col += waterGlitter(rd, n, roughness, moonDir(), vec3(0.10, 0.13, 0.20) * nightFactor());

    // surf and the swash along the shore
    vec2 surf = seaSurf(pw.xz, depth);
    col *= 1.0 - 0.22 * surf.y;
    vec3 foam = skyFill * 0.55 + sunCol() * (0.18 + 0.55 * day);
    foam *= 0.82 + 0.3 * wnoise(pw.xz * 14.0 + pc.misc.y * 0.4);
    col = mix(col, foam, surf.x * 0.9);

    return mix(col, fogColor(rd, pw), 1.0 - exp(-tWater * 0.0025));
}

// The water surface is opaque but for the last centimetres at its edge:
// half-transparent disks overlap and would show as patches.
float seaAlpha(vec2 xz)
{
    if (kWaterLevel - heightAt(xz) > 0.15)
        return 1.0;
    float depth = seaDepth(xz);
    return max(smoothstep(0.0, 0.035, depth), seaSurf(xz, depth).x * 0.95);
}
