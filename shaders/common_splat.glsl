// Splats have no SVO behind them: shadow + AO march the records-derived
// heightfield and the coarse object volume instead. Same 9.0*s/t kernel as
// softShadowTerrain so the two backends agree on terrain shadowing.
float splatSceneDist(vec3 p)
{
    return min(p.y - heightAt(p.xz), objDist(p));
}

// Directional-light occlusion for splats: BINARY hit test like the SVO
// backend's exactSVOHit (softShadow), not a penumbra kernel. A 9*s/t kernel
// converts every sub-meter bump of the smoothed heightfield at range into
// grey wash (measured: uniform ~0.55-0.86 floor); binary matches the SVO
// reference (no TAA-visible penumbras in either backend). The -0.03 m
// tolerance absorbs bilinear-smoothing ripple so crests don't acne; contact
// grounding comes from splatAO, same split as the SVO backend.
float softShadowSplat(vec3 ro, vec3 rd)
{
    // PCF soft shadows for splats: 16-tap penumbra pattern.
    float shadow = 0.0;
    float t = 0.05;
    for (int i = 0; i < 16; ++i) {
        vec3 sp = ro + rd * t;
        float sHf = sp.y - heightAt(sp.xz);
        if (sHf < -0.03) { shadow += 1.0; t += 0.5; continue; }
        float sObj = objDist(sp);
        if (sObj < 1.2474 && sObj < -0.05) { shadow += 1.0; t += 0.5; continue; }
        shadow += 0.5;
        t += clamp(max(min(sHf, sObj), pc.b.y * 0.35) * 0.85, 0.05, 1.2);
        if (t > 20.0) break;
    }
    shadow /= 16.0;
    return clamp(1.0 - shadow, 0.0, 1.0);
}
// Few-tap bent-normal AO over the same combined distance field.
void splatAO(vec3 p, vec3 n, out float ao, out vec3 bent)
{
    const float rad[2] = float[2](0.18, 0.60);
    vec3 tv = cross(n, vec3(0.0001, 1.0, 0.0001));
    vec3 tang = normalize(tv + vec3(1e-5));
    vec3 bitan = normalize(cross(n, tang));
    float occ = 0.0, wsum = 0.0;
    vec3 bd = n * 0.5;
    for (int ring = 0; ring < 2; ++ring) {
        float r = rad[ring];
        for (int a = 0; a < 4; ++a) {
            float ang = float(a) * 1.5708 + float(ring) * 0.785;
            vec3 dir = normalize(n * 0.85 + (cos(ang) * tang + sin(ang) * bitan) * 0.7);
            float s = splatSceneDist(p + dir * r);
            float fall = clamp(1.0 - s / r, 0.0, 1.0);
            fall = fall * fall * (3.0 - 2.0 * fall);
            float w = 1.0 / (1.0 + fall * fall * 4.0);
            occ += w * fall;
            wsum += w;
            bd += dir * w * (1.0 - fall);
        }
    }
    ao = clamp(1.0 - 0.85 * occ / max(wsum, 1e-4), 0.0, 1.0);
    bent = normalize(bd + vec3(1e-6));
}

// Sky transmission along the bent normal: 1 = open sky, 0.05 = enclosed.
// OBJECT VOLUME ONLY, deliberately: the splat backend has no SVO, and the
// heightfield says "solid" for ANY point below the terrain surface - which
// makes every room dug into a hillside (and every interior at all, since the
// smoothed height texture can sit above a floor) read as underground. That
// disagreed with the SVO reference by ~40 points of enclosed coverage. The
// object field knows overhangs and cavities; a heightfield cannot have them, so
// terrain can never occlude an upward ray and need not be tested.
float skyVisibilitySPlat(vec3 p, vec3 bent)
{
    // Terrain IS an occluder for an upward ray, and this is the one case the
    // object volume can never see: a cave carved into a hillside sits below
    // its own heightfield column, with no object present at all. Only the
    // START column is tested - a heightfield has no overhangs, so terrain can
    // never hide a ray that has already left the surface, and testing p alone
    // keeps an outdoor point (p.y == heightAt) from being called buried. The
    // 0.35 m clearance absorbs half-voxel quantisation plus the surfel's
    // n*(0.5*VOXEL) offset on a slope; a real cave roof is metres above.
    // Without this the whole product below was 0 for a terrain cave (the
    // caller also forces sh=1 on every backfacing wall), and a carved
    // interior rendered 45.26 mean luma with enclosure ON vs 45.84 OFF.
    if (heightAt(p.xz) - p.y > 0.35)
        return 0.05;

    vec3 dir = normalize(mix(bent, vec3(0.0, 1.0, 0.0), 0.65));
    float t = 0.25;
    for (int i = 0; i < 16; ++i) {
        float sObj = objDist(p + dir * t);
        if (sObj < 1.2474 && sObj < -0.05)
            return 0.05;
        t += clamp(max(sObj, pc.b.y * 0.35) * 0.85, 0.05, 1.2);
        if (t > 24.0)
            return 1.0;
    }
    return 1.0;
}

// Per-light occlusion for the splat backend. Terrain IS included here (unlike
// the sky test): a lamp behind a hill must not light the far side. The march is
// bounded by the coarser of the two fields, as in softShadowSplat.
float lightVisibilitySPlat(vec3 ro, vec3 rd, float maxDist)
{
    vec3 d = normalize(rd);
    // A lamp INSIDE a room or cave cut into a hillside has BOTH endpoints
    // below the heightfield column, and the heightfield can only answer
    // "solid" for both - so the very first tap returned 0 and the light never
    // reached its own room (measured: an interior lamp moved the splat cave
    // frame by 0.00 mean luma, while the SVO backend, which traverses the real
    // carved geometry, moved it by 0.51). A heightfield cannot have overhangs,
    // so a segment that never crosses the surface cannot be crossing terrain
    // either: skipping the terrain tap while BOTH ends stay buried is sound.
    // The moment either end is above ground the normal test resumes, so a lamp
    // behind a hill still does not light the far side. Known limit: two sealed
    // caves in the same hill are treated as connected.
    const vec3 end = ro + d * maxDist;
    const bool buriedBoth = (heightAt(ro.xz) - ro.y > 0.05) &&
                            (heightAt(end.xz) - end.y > 0.05);
    float t = 0.05;
    for (int i = 0; i < 16; ++i) {
        vec3 sp = ro + d * t;
        float sHf = sp.y - heightAt(sp.xz);
        if (!buriedBoth && sHf < -0.03)
            return 0.0;
        float sObj = objDist(sp);
        if (sObj < 1.2474 && sObj < -0.05)
            return 0.0;
        // Underground, sHf is a large negative and would collapse the step to
        // ~a third of a voxel, so the march never reaches the lamp; advance on
        // the object field alone instead.
        t += buriedBoth ? max(sObj, pc.b.y * 0.35)
                        : clamp(max(min(sHf, sObj), pc.b.y * 0.35) * 0.85, 0.05, 1.2);
        if (t >= maxDist)
            return 1.0;
    }
    return 1.0;
}

// Two-scale analytic heightfield normal (same formula as calcNormal's
// terrain branch): used for reflected beds and water where no SVO exists.
vec3 splatHeightNormal(vec3 p)
{
    float e = 0.35;
    vec3 nWide = normalize(vec3(heightAt(p.xz - vec2(e, 0)) - heightAt(p.xz + vec2(e, 0)),
                                2.0 * e,
                                heightAt(p.xz - vec2(0, e)) - heightAt(p.xz + vec2(0, e))));
    float e2 = 0.10;
    vec3 nFine = normalize(vec3(heightAt(p.xz - vec2(e2, 0)) - heightAt(p.xz + vec2(e2, 0)),
                                2.0 * e2,
                                heightAt(p.xz - vec2(0, e2)) - heightAt(p.xz + vec2(0, e2))));
    return normalize(mix(nFine, nWide, 0.55));
}

// Surfel shading: shadeTerrain's exact twin, but the normal comes from the
// surfel (already smooth) and sun shadow + baked AO are baked per-surfel on
// the CPU from the exact oracle (zero march cost per fragment); the flora
// shadow re-evaluation reuses the baked value.
//
// `effAlbedo` returns the albedo this surface ACTUALLY has. It is not a
// convenience: the caller's `alb` is still the bare palette colour at the call
// site, because the triplanar photo sample happens on the line below, so
// nothing outside this function can observe the material colour the shading
// used. A guidance buffer (see `oGAlb` in splat.frag) needs exactly that value,
// and re-deriving it at the call site would grow a second copy of the
// slot/override rule — the same divergence the live-edit surfel parity note
// forbids for normals. Captured AFTER detailAlbedo (the material colour the
// photo binds) and BEFORE applyFlora (which tints for shading, not for
// material identity).
vec3 shadeSurfel(vec3 p, vec3 rd, vec3 alb, vec2 rr, vec3 ro, vec3 n,
                 vec3 bent, float sh, float ao, uint mId, float shRaw,
                 float packedAo, out vec3 effAlbedo)
{
    // Wet shoreline / pit-floor override (render-flag bit 12): terrain near the
    // water plane darkens to wet earth and its roughness drops, so the
    // roughness-aware SSR reflects it. Procedural so the baked world/data and
    // the authored scene are untouched; OFF keeps the shipped look bit-exact.
    // Only terrain (not object/scatter surfels) and only soil/sand/rock.
    if ((gRenderFlags & 4096) != 0 && !surfelIsObject(packedAo) &&
        (mId == 2u || mId == 3u || mId == 4u)) {
        float wet = 1.0 - smoothstep(0.0, 0.55, p.y - kWaterLevel);
        if (wet > 0.0) {
            alb = mix(alb, kPalette[22] * (0.85 + 0.3 * vnoise(p.xz * 6.0)), wet * 0.85);
            rr = mix(rr, kMatRefl[22], wet * 0.9);
        }
    }
    alb = detailAlbedo(alb, p, n, mId);
    effAlbedo = alb;
    n = detailNormal(n, p, mId);
    applyFlora(p, rd, ro, mId, true, sh, alb, n, sh, ao);

    float ndl = max(dot(n, kSunDir), 0.0);
    // Bit 8 = enclosed-space sky occlusion: 0 = open sky, 1 = fully enclosed.
    // Daylight ambient is scaled down hard in enclosed space, and a dim,
    // albedo-scaled fill replaces it so cave rock stays readable instead of
    // collapsing to black (authored lights add on top of that).
    // Object disks carry the exact baked sky verdict: the 0.4 m object volume
    // smeared a sparse canopy into a roof and lit it as a sealed room. Terrain
    // keeps the GPU march - a terrain point under a canopy really is occluded,
    // and the coarse volume answers that case the way the SVO does.
    //
    // "Never darker" union: the two tests fail in OPPOSITE directions. The
    // coarse volume over-occludes a sparse canopy (it calls open sky a roof),
    // and the per-surfel exact test over-occludes the narrow-bent sheltered
    // spots (a porch under an eave). The splat's soft look wants the UNION:
    // a disk counts as open when EITHER test sees sky, so the bake can only
    // BRIGHTEN the baseline and can never push a surface further into
    // enclosure than the volume did. Measured: the exact test alone takes
    // the house shot's black-in-silhouette from 4.91% over the 5% gate to
    // 5.66% (the sheltered spots it newly encloses), and the union keeps
    // the house at its baseline while still rescuing the 44% of object disks
    // the volume wrongly sealed. The cost is that the per-fragment march
    // stays for object disks (the perf win of skipping it is given up).
    // INDOOR disks take neither: the march leaks through a plank roof (hard
    // patches on the walls), and the bake has already looked all round.
    const bool indoors = surfelIsObject(packedAo) && surfelIndoor(shRaw);
    gSoftLampShadows = indoors;
    gSoftLampNormal = n;
    const float skyOpen = indoors ? 0.05
        : surfelIsObject(packedAo)
        ? max(surfelBakedSky(shRaw), skyVisibilitySPlat(p, bent))
        : skyVisibilitySPlat(p, bent);
    float enclosed = 1.0 - ((gRenderFlags & 256) != 0 ? skyOpen : 1.0);
    // A carve brush cuts the cave out of TERRAIN, which the object volume
    // cannot see. The baked sun shadow does know about it, so use it here -
    // but the RAW one: the caller gates `sh` to 1.0 whenever the surfel faces
    // away from the sun (`dot(n, kSunDir) > 0.02`), and that gate fires on
    // almost every wall of a cave, which silently pinned this product to 0.
    // Measured: a carved interior rendered 45.26 mean luma with enclosure ON
    // and 45.84 with it OFF, because `sh` was 1 exactly where it was needed.
    enclosed = max(enclosed, aoShEnclosure(ao, surfelBakedShadow(shRaw)));
    float skyAmb = mix(1.0, 0.16, enclosed);
    float skyIbl = mix(1.0, 0.04, enclosed);

    // DEAD END, measured 2026-10-21: the ambient direction was tried with
    // the GEOMETRIC normal instead of the baked bent normal (a foliage cell
    // is one voxel thick, so the CPU aoBake's bent taps are dominated by the
    // cell's own leaf and the baked bent points along the leaf, into the
    // canopy, where the SVO's per-pixel sdfAO at the exact face sees open
    // sky). It barely moves the tree view's near-black mask: 21,784 ->
    // 21,161 px at the default flags and 11,258 -> 10,965 px with the
    // enclosure and the sun shadow both off, and the luma at the mask does
    // not move at all (19.9 / 21.1). The baked bent is therefore NOT the
    // surviving dark term, and the two backends' twins must stay
    // textually identical, so the bent stays.
    vec3 amb = skyIrradiance(bent) * (0.12 + 0.14 * ao)
               * (1.0 + 0.8 * clamp(n.y, 0.0, 1.0)) * skyAmb * dayAmbient(enclosed);
    // Moon takes over from the sun at night; scaled by skyAmb so a cave still
    // gets almost none of it (the lamp inside is what should read).
    amb += moonLight(n, ao) * skyAmb;
    float fold = clamp(-n.y, 0.0, 1.0);
    // Indirect term. The irradiance volume's RGB is what ARRIVES here from the
    // light set, so an interior is tinted by its own emitters instead of by
    // the old fixed warm constant, and - unlike that stand-in - it applies at
    // every orientation: the volume carries no direction, and folding it to
    // down-facing would drop the FLOORS, which are the main receivers indoors.
    // The .a sky channel is deliberately NOT added here: daylight ambient
    // stays skyIrradiance()'s job above, so the sky term cannot double-count.
    // The zero test is the "term absent" path (never uploaded, VF_NO_IRR_VOLUME
    // or no emitters at all): it reads 0 and falls back to the old stand-in
    // unchanged, which is what keeps that A/B bit-exact. Known trade-off, in
    // case it ever shows on screen: a down-facing surface just OUTSIDE a
    // lamp's radius keeps the old glow while just INSIDE it reads ~0 from the
    // volume, so a ceiling halo would mean "drop the fallback for pure
    // replace", not "turn the gain down".
    vec3 irr = irradianceVolume(p);
    // daylight takes the lamps' share of the bounce too, back to the stand-in
    vec3 standIn = (alb * 0.65 + vec3(0.10, 0.09, 0.07)) * fold * groundBounceLight();
    vec3 bounce = (any(greaterThan(irr, vec3(0.0)))
                       ? mix(standIn, alb * irr, lampGain(enclosed))
                       : standIn) * (0.3 + 0.7 * ao) * skyAmb;

    vec3 V = -rd;
    vec3 h = normalize(kSunDir + V);
    float vdh = max(dot(V, h), 0.0);
    float rough = clamp(rr.y, 0.05, 1.0);
    vec3 f0 = vec3(0.04) + vec3(rr.x) * 0.70;
    vec3 F = fresnelSchlick(f0, vdh);
    float fAvg = (F.r + F.g + F.b) * 0.3333;
    vec3 spec = pbrSpec(n, V, kSunDir, f0, rough);
    // grass (a ground material that grows cards) mirrors nothing
    const bool matte = uTex.matTex[mId].w >= 0.0;
    if (matte)
        spec = vec3(0.0);

vec3 col = alb * (1.0 - fAvg) * (sunCol() * ndl * sh + amb + bounce)
              + spec * sunCol() * ndl * sh
              + spec * alb * 0.30 * sunCol() * sh; // albedo-scale multi-scatter compensation

    // IBL: image-based lighting for realistic ambient fill
    vec3 ibl = (matte ? iblIrradiance(n) * (1.0 - f0) * (1.0 - f0)
                      : iblContribution(n, V, f0, rough)) *
               (0.12 + 0.14 * ao) * skyIbl;
    col += ibl;

    // Enclosed-space fill: a dim, albedo-scaled bounce standing in for the
    // multi-bounce a cave wall would actually return. Without it, removing the
    // daylight ambient just pushes cave surfaces under the black-pixel gate.
    col += alb * vec3(0.075, 0.080, 0.090) * enclosed * (0.35 + 0.65 * ao);

    // backlit foliage translucency (canopy scatters light through leaves)
    if ((gRenderFlags & 4) != 0 && mId == 8u) {
        float back = pow(1.0 - max(dot(n, kSunDir), 0.0), 2.0);
        float thick = clamp(0.5 - splatSceneDist(p + n * 0.3) * 2.0, 0.0, 1.0);
        col += alb * sunCol() * back * (1.0 - thick * 0.85) * 0.38;
    }

    // Subsurface scattering for foliage
    if ((gRenderFlags & 4) != 0 && mId == 8u) {
        float thickness = clamp(0.5 - splatSceneDist(p + n * 0.3) * 2.0, 0.0, 1.0);
        float sss = pow(max(1.0 - dot(-rd, n), 0.0), 2.0) * thickness;
        vec3 sssColor = vec3(0.4, 0.7, 0.2) * sss * 0.40;
        col += sssColor * sunCol() * ndl * sh;
    }

    if (p.y < kWaterLevel && underWater(p.xz) && !gUnderwater) {
        float depth = kWaterLevel - p.y;
        col *= exp(-depth * vec3(0.35, 0.18, 0.12) * 3.0);
        col = mix(col, vec3(0.05, 0.14, 0.13), clamp(depth * 0.8, 0.0, 0.85));
        // refracted-sun caustics on the bed: the brightest thing in shallow
        // water, and the depth cue that tells the eye the water is moving.
        // Fades fast with depth (the focus is lost) and follows the sun.
        col += sunCol() * causticAt(p.xz, pc.misc.y) * ndl * sh
               * 0.25 * exp(-depth * 0.55);
    }
    col += applyLights(p, n, V, rr, alb, enclosed);
    col += emissiveTerm(p, n, mId, alb);
    return col;
}

// Submerged bed as seen through / reflected by water: shadeFloor's twin
// with the analytic heightfield normal (no SVO behind splats).
vec3 shadeFloorSplat(vec3 q, vec3 r)
{
    uint mId = heightMatNearest(q.xz);
    vec3 n = splatHeightNormal(q);
    float sh = ((gRenderFlags & 2) != 0) ? softShadowSplat(q + n * 0.3, kSunDir) : 1.0;
    float ndl = max(dot(n, kSunDir), 0.0);
    vec3 alb = kPalette[mId];
    vec2 rr = kMatRefl[mId];
    alb = detailAlbedo(alb, q, n, mId);
    n = detailNormal(n, q, mId);
    vec3 V = -r;
    vec3 h = normalize(kSunDir + V);
    float vdh = max(dot(V, h), 0.0);
    float rough = clamp(rr.y, 0.05, 1.0);
    vec3 f0 = vec3(0.04) + vec3(rr.x) * 0.70;
    vec3 F = fresnelSchlick(f0, vdh);
    float fAvg = (F.r + F.g + F.b) * 0.3333;
    vec3 spec = pbrSpec(n, V, kSunDir, f0, rough);
    vec3 amb = skyIrradiance(n) * 0.5 + moonLight(n, 1.0);
    vec3 ibl = iblContribution(n, V, f0, rough) * 0.5;
    vec3 col = alb * (1.0 - fAvg) * (sunCol() * ndl * sh + amb + ibl)
         + spec * sunCol() * ndl * sh;
    col += emissiveTerm(q, n, mId, alb);
    return col;
}

// March a reflected ray against the heightfield; returns bed hit distance
// or -1. Water reflections only ever show terrain (objects poke through the
// plane and are handled by depth-tested splats in front).
float splatReflectBed(vec3 pw, vec3 R)
{
    float t = 0.05;
    for (int i = 0; i < 24; ++i) {
        vec3 sp = pw + R * t;
        float s = sp.y - heightAt(sp.xz);
        if (s < 0.02)
            return t;
        t += clamp(s * 0.85, 0.05, 1.2);
        if (t > 60.0)
            break;
    }
    return -1.0;
}

// Simplified reflections: march the COARSE object volume (r8_snorm, 0.4 m
// texels, ±1.26 m) along the reflected ray. It cannot recover object COLOUR —
// only distance — so on a hit it returns a dim sky-tinted silhouette. This is
// the out-of-screen complement to SSR: it lets a pit's water show that the
// cabin/trees are reflected even when they are off-screen, at near-zero cost
// (a handful of trilinear volume taps). Gated by render-flag bit 12; OFF keeps
// the shipped terrain-only reflection bit-exact.
vec3 splatReflectObjects(vec3 pw, vec3 R)
{
    if ((gRenderFlags & 4096) == 0)
        return vec3(-1.0);
    float t = 0.2;
    for (int i = 0; i < 18; ++i) {
        vec3 sp = pw + R * t;
        float d = objDist(sp);            // metres, +kObjVolMax when empty
        if (d < 0.15) {
            // object silhouette: a dim, desaturated sky reflection reads as a
            // shape without pretending the coarse volume carries real colour
            vec3 tint = skyColor(normalize(R)) * vec3(0.32, 0.34, 0.33);
            return tint;
        }
        t += clamp(d * 0.9, 0.2, 2.5);
        if (t > 50.0)
            break;
    }
    return vec3(-1.0);
}

// THE SURFACE SEEN FROM BELOW. Overhead is Snell's window: all the sky, squeezed
// into a bright circle that wobbles with the waves. Outside it the surface mirrors
// the water itself, darker, drawn into bands by the same waves; towards the sun it
// glitters. No textures: this is also painted over whatever of the island a diver
// would otherwise see, and a texture's mip there outlined it.
vec2 seaSlope(vec2 x, float time, float footprint)
{
    vec2 slope = vec2(0.0);
    // bends the crests, so the swell does not stand in straight rows
    x += vec2(sin(x.y * 0.83 + time * 0.31), sin(x.x * 0.71 - time * 0.27)) * 0.45;
    float angle = 0.4, length_ = 2.2, steep = 0.075;
    for (int i = 0; i < 9; ++i) {
        const vec2 dir = vec2(cos(angle), sin(angle));
        const float k = 6.2831853 / length_;
        const float seen = clamp(length_ / max(footprint * 11.0, 1e-4) - 0.5, 0.0, 1.0);
        slope += dir * cos(dot(x, dir) * k + time * sqrt(9.8 * k) * 0.55 + float(i) * 1.7) *
                 steep * seen;
        x += slope * length_ * 0.6; // each train is bent by the ones before: no grid
        angle += 2.399963; // the golden angle: no two trains line up
        length_ *= 0.70;
        steep *= 0.96; // short ripples nearly as steep: they break the window up
    }
    return slope;
}

vec3 seaUnderside(vec3 pw, vec3 rd, float footprint)
{
    const vec2 slope = seaSlope(pw.xz, pc.misc.y, footprint);
    const vec3 face = normalize(vec3(slope.x, -1.0, slope.y)); // towards the diver
    const float cosIn = clamp(dot(-rd, face), 0.0, 1.0);
    const vec3 water = underwaterFog(vec3(0.0), 1000.0);
    // daylight for the window, from the sky overhead (follows dusk and night)
    const vec3 zenith = skyColor(vec3(0.0, 1.0, 0.0));
    const float day = clamp(dot(zenith, vec3(0.2126, 0.7152, 0.0722)) * 1.6, 0.03, 1.0);

    // outside the window: the water mirrored, lighter and darker with the wave faces
    const float tip = clamp(dot(slope, vec2(0.62, 0.78)) * 5.0, -1.0, 1.0);
    vec3 col = water * mix(vec3(0.62, 0.66, 0.78), vec3(1.5, 2.3, 1.75), 0.5 + 0.5 * tip);

    // inside it: the sky, paler towards the window's rim
    const float sin2Out = 1.7769 * (1.0 - cosIn * cosIn); // 1.333^2
    const float window = smoothstep(1.06, 0.86, sin2Out);
    const vec3 out_ = refract(rd, face, 1.333);
    const bool through = dot(out_, out_) > 0.0;
    const float height = through ? clamp(out_.y, 0.0, 1.0) : 0.0;
    vec3 sky = mix(vec3(0.42, 0.86, 0.96), vec3(0.62, 0.80, 0.98), height * height) * day;
    // each wave face is a little lens: lighter and darker flecks all over the window
    sky *= 1.0 + 0.30 * clamp(dot(slope, vec2(-0.8, 0.6)) * 4.0, -1.0, 1.0);
    col = mix(col, sky, window);
    // the rim of the window is a bright seam where the waves cross the critical angle
    col += vec3(0.10, 0.30, 0.34) * day * exp(-pow((sin2Out - 0.97) * 5.0, 2.0));

    // the sun: a hard glint in the window and a wide soft glow round it
    const vec3 up_ = through ? out_ : vec3(0.0, 1.0, 0.0);
    const float toSun = max(dot(normalize(up_), kSunDir), 0.0);
    col += sunCol() * window * (pow(toSun, 260.0) * 2.5 + pow(toSun, 24.0) * 0.22);

    // the net of light the ripples focus along the surface
    const float net = causticAt(pw.xz * 0.8, pc.misc.y);
    col += vec3(0.16, 0.40, 0.42) * day * net * (0.25 + 0.75 * window) *
           clamp(1.0 - footprint * 14.0, 0.0, 1.0);
    return col;
}

// Full water shading for a water-surfel hit (mirrors the SVO waterView
// branch; reflections march the heightfield instead of the SVO). The surface
// itself is in common_base.glsl (seaColor). Returns rgb; alpha via outA.
vec3 shadeWaterSplat(vec3 pw, vec3 rd, vec3 ro, float tWater, out float outA)
{
    bool fromBelow = ro.y < kWaterLevel;
    float footprint = waterFootprint(rd, tWater);
    float roughness;
    vec3 n = waterNormal(pw.xz, footprint, roughness);
    if (!fromBelow) {
        vec3 R = reflect(rd, n);
        R.y = abs(R.y);
        vec3 rc = waterSky(R, roughness);
        float rth = splatReflectBed(pw, R);
        if (rth > 0.0)
            rc = shadeFloorSplat(pw + R * rth, R);
        vec3 objR = splatReflectObjects(pw, R);
        if (objR.x >= 0.0)
            rc = mix(rc, objR, 0.45);
        outA = seaAlpha(pw.xz);
        return seaColor(rd, pw, tWater, n, roughness, rc, footprint);
    }

    outA = 1.0; // (overlapping half-transparent disks showed as rings)
    return seaUnderside(pw, rd, footprint);
}

// Under water the background is the sea itself, never the sky: upwards its surface
// from below, otherwise open water, as past the drop-off of a reef. (A bed carried on
// beyond the world's edge came out lighter than the shaded bed inside it and drew the
// edge as a line across the sea.)
vec3 seaFromInside(vec3 ro, vec3 rd)
{
    // the open water is lighter and greener towards the surface, darker below
    const vec3 water = underwaterFog(vec3(0.0), 1000.0);
    const vec3 deep = water * mix(vec3(0.75, 0.72, 0.80), vec3(1.0, 1.9, 1.45),
                                  smoothstep(-0.25, 0.45, rd.y));
    if (rd.y <= 0.02)
        return deep;
    const float t = (kWaterLevel - ro.y) / rd.y;
    float alpha = 1.0;
    const vec3 surface = underwaterFog(shadeWaterSplat(ro + rd * t, rd, ro, t, alpha), t);
    return mix(deep, surface, smoothstep(0.02, 0.16, rd.y)); // no seam at the horizon
}

// THE SEA TO THE HORIZON. The voxel world is a square and its water ends at
// the edge, so the background paints the rest: the same plane and the same
// shading, analytically, with nothing added to the world. Only a coast that is
// already sea at the edge continues (heightAt clamps to the nearest edge), so
// an inland scenery keeps its sky.
vec3 openSea(vec3 ro, vec3 rd, vec3 sky)
{
    if (ro.y <= kWaterLevel || rd.y > -1e-5)
        return sky;
    float t = (kWaterLevel - ro.y) / rd.y;
    vec3 pw = ro + rd * t;
    // inside the square the water surfels cover the pixel; start just short of
    // the edge so no seam of sky shows between the two
    float outside = max(abs(pw.x), abs(pw.z)) - 0.5 * pc.b.x;
    if (outside < -0.3 || !underWater(pw.xz))
        return sky;
    float alpha = 1.0;
    vec3 sea = shadeWaterSplat(pw, rd, ro, t, alpha);
    // near, it is the water itself (as inside the world); far, it is the sky
    return mix(sea, sky, seaHaze(rd, t));
}