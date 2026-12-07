#version 460
#extension GL_GOOGLE_include_directive : require
#ifdef VF_MOBILE
// Textures are sampled with screen-space derivatives after discards. A plain
// discard also ends the helper pixels those derivatives need, which shows as
// dark speckle on AMD and may on phone GPUs; demote keeps them alive.
#extension GL_EXT_demote_to_helper_invocation : require
#define discard demote
#endif
#define SPLAT_BACKEND 1
#include "common_surfel.glsl"
// Voxelforge Gaussian-surfel rasterizer (fragment stage).
// Exact ray/disk intersection gives per-fragment plane depth (no centroid
// z-fighting); each surfel contributes a single pure 2D Gaussian kernel
// (alpha = opacity * exp(-0.5*d2/sigma2)) whose peak sits at the disk centre.
// Back-to-front order + source-over blending accumulates overlapping disks
// into a solid, filled surface with soft 3DGS-style silhouette edges - no
// hard opaque core, no hollow rims. Shading is shadeSurfel() from
// common_splat.glsl - shadeTerrain's twin.

layout(set = 0, binding = 1, rg32f) uniform readonly highp image2D uHeight;
layout(set = 0, binding = 2, r8_snorm) uniform readonly highp image3D uObjVol;

layout(push_constant) uniform PC {
    vec4 camPos;
    vec4 camRight;
    vec4 camUp;
    vec4 camFwd;
    vec4 a; // tanHalfFov, aspect, extentX, extentY
    vec4 b; // worldSize, voxelSize, gridN, frameIdx
    vec4 sunDir;
    vec4 misc; // x=renderFlags, y=animTime, z=tonemapLook, w=exposure
} pc;

// per-frame kernel tuning (HUD): y = Gaussian variance sigma2, z = quad
// extent, w = debug mode. Persistently mapped UBO, flushed by
// SplatPass::record like the SVO highlight feeds.
layout(std140, set = 0, binding = 3) uniform SplatUBO {
    vec4 uSplat;  // x=buried, y=sigma2, z=quad extent, w=debug mode
    vec4 uSplat2; // x=radius scale (hotkeys [/]), y=opacity, z=depth tol,
                       // w=splat edge window start (0 = off, default 0.6,
                       // VF_SPLAT_EDGE): alpha rolls to 0 at the clip radius
    vec4 uSplat3; // x=base-seal alpha threshold (VF_SPLAT_SEAL_ALPHA),
                       // yzw=spare
} sp;

// Brush hover preview (bind 13): the app fills this with the active edit
// brush volume so the splats the next stamp would affect can be tinted
// before the click. The volume is the oriented carve cylinder (w > 0 on the
// axis), the delete/paint ball (w == 0) or the add dome (w < 0, |w| = the
// dome height along the axis -> how far the surface grows). a = 0 disables the preview. Water-plane splats
// are skipped at the tint site (their flag, not a height test: the plane is
// one fixed level a carve exposes instead of removes).
layout(std140, set = 0, binding = 13) uniform BrushUBO {
    vec4 bVolume; // xyz = centre (world), w = radius m
    vec4 bAxis;   // xyz = unit axis, w = half length m (0 = ball, <0 = dome)
    vec4 bTint;   // rgb = tint colour, a = strength
    vec4 bMeta;   // x = optional owning layer ID; 0 = spatial volume only
    vec4 bBoxLo;  // bounding-box selection: INCLUSIVE lattice cell lo, w = 1 active
    vec4 bBoxHi;  // ... and hi. w = 0 on either disables the clip.
} uBrush;

layout(location = 0) in vec3 vCenter;
layout(location = 1) in vec3 vT;
layout(location = 2) in vec3 vB;
layout(location = 3) in vec3 vN;
layout(location = 4) in vec2 vRadii;
layout(location = 5) in vec4 vMat;   // mat, refl, rough, aoB(+2 if water)
layout(location = 6) in vec3 vView;  // interpolated ray (cornerWorld - camPos)
layout(location = 7) in float vFace; // dot(n, camPos-c): <0 would-collapse
layout(location = 8) in vec4 vShade; // xyz = baked bent normal, w = baked shadow
layout(location = 9) in float vTex;  // per-surfel texture override (0 = material slot)
layout(location = 10) flat in float vSoft; // how far this lone disk fades, 0..1

layout(location = 0) out vec4 oHdr;
layout(location = 1) out vec4 oGPos;
layout(location = 2) out vec4 oGNorm; // shading normal (xyz), 0 on sky
// ---- guidance lanes -------------------------------------------------------
// Two attachments that carry what the shading CONSUMED, not what it produced.
// Before these existed the renderer emitted only colour/position/normal, so
// albedo and roughness — which do arrive per surfel as vMat.y/z and get bound
// to the triplanar photo inside shadeSurfel — were multiplied into the lighting
// integral and destroyed. Nothing downstream could recover them, which ruled
// out every relight, every learned refiner, and every AI upscaler that wants
// engine guidance rather than a blurry LDR frame.
//   oGAlb: rgb = the EFFECTIVE material albedo (post-triplanar, pre-flora
//          tint), a = roughness.
//   oGLit: rgb = the shaded surface BEFORE the atmosphere composite, a =
//          reflectance. Distance fog and valley mist are part of the look but
//          not part of a surface's light response, and folding them in here
//          would make the lane useless for anything that reasons about light.
// Both are LINEAR HDR (same rgba16f target format as oHdr) and both never
// blend — the depth test alone decides which fragment's material survives, as
// for oGPos/oGNorm. They are written by every pass that writes the G-buffer,
// and attachment 0 is untouched by this change, so the rendered frame is
// bit-identical with the lanes unread.
layout(location = 3) out vec4 oGAlb;
layout(location = 4) out vec4 oGLit;

layout(constant_id = 0) const int SKY_MODE = 0;
// Pass split for the depth-resolved composite:
//   0 = water path (full disk, planar water shading, uniform alpha),
//   1 = opaque Gaussian band (full disk; straight colour + alpha),
//   3 = depth-only prepass (nearest full-disk plane depth, no shading),
//   4 = base seal (exact nearest fragment, straight colour, own kernel alpha -
//       blended, so a lone silhouette splat fades instead of sealing opaque).
//   5 = OIT accumulation (--mode 3dgs): premultiplied colour + alpha summed
//       additively into attachment 0, alpha written to attachment 1 where the
//       blend state multiplies (1-alpha) to accumulate transmittance. No depth
//       test, so splats BEHIND the nearest surface are shaded too - that is the
//       whole point: a low-alpha front splat reveals the ones behind it, not
//       the sky that was painted first.
//   6 = lone-disk rims (3DGS): the faded outer part of disks with few
//       neighbours, blended over whatever the earlier passes drew behind them.
layout(constant_id = 1) const int PASS_MODE = 0;

// how steeply a lone disk's opacity falls off: exp(-k r^2), shifted to reach
// zero exactly at the rim (4 = 36 % at half the radius, 9 % at three quarters)
const float kLoneFalloff = 4.0;
const float kLoneReach = 0.8; // beyond this share of the fade nothing is drawn

const float kWaterLevel = -0.9;

// Brush hover preview volume test (bind 13): is `p` inside the brush volume?
// The shape lives in common_surfel.glsl so the SVO reference backend tints the
// same volume - it had no preview at all until then. See that header for the
// ball / oriented cylinder / dome / box cases.
bool inBrushVolume(vec3 p, float packedAo)
{
    return sharedInBrushVolume(p, packedAo, uBrush.bVolume, uBrush.bAxis,
                               uBrush.bTint, uBrush.bMeta, pc.b.y, pc.b.x,
                               uBrush.bBoxLo, uBrush.bBoxHi);
}

#include "common_base.glsl"
#include "common_splat.glsl"

void main()
{
    kSunDir = normalize(pc.sunDir.xyz);
    gRenderFlags = int(pc.misc.x + 0.5);
    gTexOv = vTex; // per-surfel override; 0 = use the material's atlas slot
    vec3 ro = pc.camPos.xyz;
    float seaRim = 0.0; // how far a bed fragment is lost at the world's edge

    if (SKY_MODE == 1) {
        // fullscreen sky: vView carries the per-vertex view direction
        vec3 rd = normalize(vView);
        vec3 col = skyColor(rd);
        bool uw = ((gRenderFlags & 8) != 0) && ro.y < kWaterLevel && underWater(ro.xz);
        gUnderwater = uw;
        if (!uw && (gRenderFlags & 8) != 0)
            col = openSea(ro, rd, col);
        if (uw)
            col = seaFromInside(ro, rd);
        oHdr = vec4(col, 1.0);
        oGPos = vec4(0.0, 0.0, 0.0, 0.0);
        oGNorm = vec4(0.0, 0.0, 0.0, 0.0);
        // Sky is not a surface: no albedo, no material, and its colour is
        // already the lighting term, so it reports zero in both lanes.
        oGAlb = vec4(0.0);
        oGLit = vec4(0.0);
        return;
    }

    gUnderwater = ((gRenderFlags & 8) != 0) && ro.y < kWaterLevel && underWater(ro.xz);

    vec3 rd = normalize(vView);
    vec3 n = normalize(vN);
    // two-sided foliage + roof shells (VS never collapses mat 7/8 there):
    // light the visible side so undersides close the silhouette
    if (vFace < 0.0 && (abs(vMat.x - 8.0) < 0.5 || abs(vMat.x - 7.0) < 0.5))
        n = -n;
    float denom = dot(rd, n);
    if (abs(denom) < 1e-6)
        discard;
    float t = dot(vCenter - ro, n) / denom;
    if (t <= 0.0)
        discard;
    vec3 q = ro + rd * t;

    // Single-face clip (NOT APPLIED - measured net loss, 2026-10-21): a disk
    // that stands for one exposed voxel face may not claim the pixels outside
    // that face's square. The bake flags such disks (mat_ao.x = material +
    // 0.25) and guarantees the exact axis normal and the face-centre
    // position, and the clip is two lines:
    //
    //   if (surfelIsSingleFace(vMat.x) && !surfelInsideFace(q, vCenter, n, pc.b.y))
    //       discard;
    //
    // It must discard in EVERY pass, the depth-only prepass included, or the
    // prepass still writes the spilled depth and the base seal still writes
    // the spilled colour at alpha 1 - the clip would be a no-op.
    //
    // MEASURED: it removes only 6% of the tree artifact (21,856 -> 20,476
    // px) and costs MORE black inside the silhouette on every shot (the wall
    // close-up 30.30% -> 31.74%, the house 7.41% -> 8.72%, the water 3.76% ->
    // 4.13%) plus 18-30% of every frame moved and 0.38% more sky. The reason
    // is that the over-coverage is LOAD-BEARING: a face's corners are 0.0707 m
    // from its centre and a 0.0707 m disk would reach them with a Gaussian
    // alpha of ~0.37, so four of them sum to 0.84 and the corners would be a
    // pinhole grid. A disk is a CIRCLE - it cannot cover its own corner
    // without also covering the neighbour's face. The way out is the corner
    // caps (they already exist, default OFF): clip the face AND emit a small
    // unflagged cap at every corner the square cannot cover.

    float extent = max(sp.uSplat.z, 1.0);
    float u = dot(q - vCenter, vT) / max(vRadii.x, 1e-5);
    float v = dot(q - vCenter, vB) / max(vRadii.y, 1e-5);
    float d2 = u * u + v * v;
    if (d2 > extent * extent)
        discard;

    // Pure Gaussian alpha (3DGS-style): a single continuous kernel peaking at
    // the disk centre, clipped at the quad extent. With back-to-front source-
    // over blending, overlapping disks (r = 1.4 cells on a 1-cell grid) sum to
    // a filled, watertight-looking surface without any opaque core - the old
    // step-function core + Gaussian rim left hollow centres wherever a binary
    // core missed the fixed pixel grid. sigma2 sharpens/softens the kernel,
    // opacity caps the centre alpha so neighbours can still accumulate over it.
    const float sigma2 = max(sp.uSplat.y, 1e-3);
    // ---- splat edge window (uSplat2.w, default 0.6; 0 = off) --------------
    // A disk is clipped at `extent` while its Gaussian is still carrying alpha
    // (~0.32 at the default kernel), so the footprint ends in a STEP: alpha
    // 0.32 -> nothing. That step is what makes a splat silhouette read as a
    // hard-edged, opaque blob instead of a soft falloff.
    //
    // The window rolls the kernel to EXACTLY zero at the clip radius, so alpha
    // runs 1 -> 0 across the outer band and the edge is a gradient by
    // construction rather than by tuning a band that stops short of zero.
    //
    // Keyed on the ELLIPSE-normalised radius: u and v above are each divided by
    // their own radius, so sqrt(d2) == 1 exactly on the rim along both the
    // tangent and the bitangent axis (an anisotropic stretched blade fades at
    // the same fraction at its minor and major tips). `extent` is only the
    // corner clip, so VF_SPLAT_EXTENT still means what it says: the window
    // spans [w*extent, extent] whatever the clip is. Scale-invariant too - a
    // 1.4 cm foliage micro loses the same outer FRACTION as a 14 cm parent,
    // which is the whole reason it is keyed on the normalised radius and not
    // on a metric band.
    const float rN = sqrt(d2) / max(extent, 1e-5); // 0 at centre, 1 at the clip
    const bool edgeOn = sp.uSplat2.w > 0.0;
    const float edgeStart = clamp(sp.uSplat2.w, 0.0, 0.999);
    const float edge = edgeOn ? 1.0 - smoothstep(edgeStart, 1.0, rN) : 1.0;
    // Kernel alpha BEFORE the window, kept separate on purpose. The base
    // seal's "is this fragment substantial?" test must see the raw kernel, not
    // the windowed one: testing the windowed value collapses the two decisions
    // into a single radius test (the window dominates alpha at every radius, so
    // the seal threshold stops being a threshold at all — measured: seal
    // thresholds 0.65/0.8/0.9 all produced the same frame).
    const float alphaKernel = sp.uSplat2.y * exp(-0.5 * d2 / sigma2);
    // a face square (the vertex stage already cut the quad to it) is opaque
    const bool exact = surfelIsExactFace(vMat.x);
    float alpha = exact ? 1.0 : alphaKernel * edge;
    // The opacity of a lone disk is a Gaussian from its centre to its rim (a
    // disk with a few neighbours keeps a solid middle and fades outside it).
    // The faded part stays out of the depth buffer and the solid passes, so
    // what is behind it gets drawn; pass 6 then lays it over that.
    float fade = 1.0;
    if (vSoft > 0.0) {
        const float core = 1.0 - vSoft; // solid radius: none for a lone disk
        const bool rim = rN >= core;
        if (PASS_MODE != 5 && rim != (PASS_MODE == 6))
            discard;
        const float out_ = clamp((rN - core) / max(1.0 - core, 1e-3), 0.0, 1.0);
        if (PASS_MODE == 6 && out_ > kLoneReach)
            discard; // under 6 % opacity: not worth shading
        const float tail = exp(-kLoneFalloff);
        fade = (exp(-kLoneFalloff * out_ * out_) - tail) / (1.0 - tail);
        if (PASS_MODE == 5)
            alpha *= fade;
    } else if (PASS_MODE == 6)
        discard;
    if (PASS_MODE == 3) {
        // depth-only prepass: the nearest full-disk plane depth (no core
        // threshold) seeds both the Hi-Z occlusion pyramid and the water
        // depth test. The fixed-function depth from gl_Position is the
        // surfel-plane depth at this pixel; both are written by the same
        // hardware interpolation, so the base pass's EQUAL test stays
        // bit-exact while early-Z rejects occluded fragments (no
        // gl_FragDepth write).
        return;
    }
    // Debug views override alpha to 1.0 below, so skip the alpha discard
    // there (full-coverage flat views).
    if ((PASS_MODE == 1 || PASS_MODE == 5) && sp.uSplat.w < 0.5 && alpha < 0.004)
        discard;

    // Only the water and OIT pipelines are ever given water surfels. PASS_MODE
    // is a specialization constant, so the solid pipelines compile without the
    // water path, which a phone GPU pays for on every pixel even when unused.
    bool isWater = (PASS_MODE == 0 || PASS_MODE == 5) && surfelIsWater(vMat.w);
    float aoBaked = surfelBakedAo(vMat.w);
    vec3 col;
    // Guidance lane payloads, filled in the branch that knows them. Defaults
    // are the values a non-material fragment should report: no albedo, no
    // lighting. The sky path returns before reaching here and is written
    // explicitly at its own site.
    vec3 gAlbedo = vec3(0.0);
    vec3 gLight = vec3(0.0);
    float gRough = 0.0;
    float gRefl = 0.0;
    float hitType = 1.0;
    // The shading normal. It equals the surfel's own normal everywhere
    // except on a terrain fragment that lies on the heightfield, where the
    // continuous heightfield normal replaces it (render flag bit 9).
    vec3 nShade = n;
    float dbg = sp.uSplat.w;
    if (dbg > 0.5) {
        // debug views (flat, no lighting)
        if (dbg > 15.5) {
            // Ownership mask. With a rotate target, GREEN is the exact selected
            // layer, RED is another object layer, and DARK BLUE is terrain/water.
            const bool object = surfelIsObject(vMat.w);
            const uint target = uint(max(0.0, uBrush.bMeta.x));
            const bool selected = target > 0u && surfelBelongsToLayer(vMat.w, target);
            col = selected ? vec3(0.1, 1.0, 0.2)
                 : (object ? (target > 0u ? vec3(0.8, 0.08, 0.05)
                                          : vec3(0.1, 1.0, 0.2))
                           : vec3(0.02, 0.05, 0.3));
            alpha = 1.0;
        } else if (dbg > 14.5) {
            // brush mask: magenta = splat centre inside the edit-brush volume
            col = inBrushVolume(vCenter, vMat.w) ? vec3(1.0, 0.0, 1.0) : vec3(0.06);
            alpha = 1.0;
        } else if (dbg > 13.5) {
            // kernel mask: white = outside one sigma (soft edge region),
            // grey = inside. Shows the Gaussian boundary web directly.
            col = (d2 > sigma2) ? vec3(1.0) : vec3(0.35);
            alpha = 1.0;
        } else if (dbg > 12.5) {
            vec3 roDbg = q + normalize(vN) * 0.35;
            vec3 spDbg = roDbg + kSunDir * 0.05;
            float sDbg = spDbg.y - heightAt(spDbg.xz);
            col = vec3(clamp(sDbg * 2.0, 0.0, 1.0), clamp(0.6 - abs(sDbg - 0.4) * 2.0, 0.0, 1.0), clamp(-sDbg * 4.0 + 0.6, 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 11.5) {
            // heightfield residual at the hit: green = hit ~0.05 above the
            // heightfield (correct), red/blue = mismatch (texture misbound)
            float hd = heightAt(q.xz) - q.y;
            col = vec3(clamp(hd * 2.0 + 0.5, 0.0, 1.0), clamp(0.5 - abs(hd + 0.05) * 4.0, 0.0, 1.0), clamp(-hd * 2.0 + 0.5, 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 10.5) {
            float resDbg = 1.0; float tDbg = 0.05;
            vec3 roDbg = q + normalize(vN) * 0.35;
            for (int i = 0; i < 28; ++i) {
                vec3 spDbg = roDbg + kSunDir * tDbg;
                float sDbg = spDbg.y - heightAt(spDbg.xz);
                resDbg = min(resDbg, 9.0 * max(sDbg, pc.b.y * 0.45) / tDbg);
                tDbg += clamp(max(sDbg, pc.b.y * 0.35) * 0.85, 0.05, 1.2);
                if (resDbg < 0.004 || tDbg > 40.0) break;
            }
            col = vec3(clamp(resDbg, 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 9.5) {
            // object-volume distance at the hit (magenta = no info / far)
            float soDbg = objDist(q);
            col = (soDbg >= kObjVolMax * 0.99) ? vec3(1.0, 0.0, 1.0)
                                               : vec3(clamp(soDbg * 0.5 + 0.5, 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 8.5) {
            // baked AO as grey; layer ownership is metadata, not exposure
            col = vec3(clamp(surfelBakedAo(vMat.w), 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 7.5) {
            // baked shadow factor as grey
            col = vec3(clamp(surfelBakedShadow(vShade.w), 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 6.5) {
            // roughness as grey
            col = vec3(clamp(vMat.z / 255.0, 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 5.5) {
            // albedo as-is
            uint mDbg = uint(vMat.x + 0.5);
            col = kPalette[clamp(mDbg, 0u, 56u)];
            alpha = 1.0;
        } else if (dbg > 4.5) {
            // vTex: per-surfel texture override as a heat ramp
            // (0 = none -> dark blue, 3 -> green, higher -> red/white)
            float tv = clamp(vTex / 8.0, 0.0, 1.0);
            col = mix(vec3(0.02, 0.05, 0.3), vec3(0.1, 1.0, 0.2), tv);
            col = mix(col, vec3(1.0, 0.9, 1.0), clamp((vTex - 4.0) / 4.0, 0.0, 1.0));
            alpha = 1.0;
        } else if (dbg > 3.5) {
            // collapse visualization: RED = would-collapse (facing<0)
            col = (vFace < 0.0) ? vec3(1.0, 0.1, 0.1) : vec3(0.1, 1.0, 0.1);
            alpha = 1.0;
        } else if (dbg < 1.5) {
            col = vec3(0.8, 0.8, 0.8);
            alpha = 1.0;
        } else if (dbg < 2.5) {
            col = normalize(vN) * 0.5 + 0.5;
            alpha = 1.0;
        } else {
            float dd = clamp(t * 0.03, 0.0, 1.0);
            col = mix(vec3(0.0, 1.0, 0.0), vec3(1.0, 0.0, 0.0), dd);
            alpha = 1.0;
        }
    } else if (isWater) {
        // PLANAR water: intersect the global water plane, never the disk.
        // Every water fragment on the plane then shades identically no
        // matter which disk covered it (reflection/shadow marches restart
        // from the same point), so adjacent splats are indistinguishable
        // and no disk borders can form. Disks remain pure coverage stamps.
        float tW = (kWaterLevel - ro.y) / rd.y;
        if (!(tW > 0.0))
            discard;
        vec3 pw = ro + rd * tW;
        float wa = 1.0;
        col = shadeWaterSplat(pw, rd, ro, tW, wa);
        // Planar water carries no material albedo — the reflection and
        // absorption march IS its appearance, and the bed is not its surface.
        // Report albedo 0 and put the composite in the lighting lane; the
        // hitType 2 already written to oGPos.w is what identifies it.
        gLight = col;
        // uniform absorption alpha (no kernel falloff): per-disk rim alpha
        // would mottle overlapping translucent layers; the d2 discard above
        // already clips coverage, TAA resolves the 1px shore step
        alpha = wa;
        hitType = 2.0;
        t = tW;
        q = pw;
    } else {
        if (exact)
            hitType = kHitSolidFace;
        uint mId = uint(vMat.x + 0.5);
        vec3 alb = kPalette[clamp(mId, 0u, 56u)];
        vec2 rr = vec2(vMat.y, vMat.z) / 255.0;
        // TERRAIN NORMAL (render flag bit 9): shade a terrain fragment with
        // the CONTINUOUS heightfield normal instead of the surfel's own.
        //
        // A surfel's normal is one value for a whole 10 cm cell, so a stepped
        // heightfield shades as a field of hard-edged patches - the
        // "cobblestone" read of the terrain. The height texture holds the SAME
        // surface the SVO reference shades, and its analytic normal varies
        // smoothly, so a fragment that lies ON the heightfield is shaded with
        // that normal: the per-surfel patch boundaries disappear and the
        // terrain reads as one interpolated surface.
        //
        // The gate is geometric, not material-based - a material says nothing
        // about which surface a cell is on - and it needs both tests:
        //   - the fragment's height agrees with the height texture at its xz
        //     (a terrain disk's plane deviates from the heightfield by a
        //     centimetre or two; a prop, a stem or a cliff face is elsewhere);
        //   - the surfel's OWN normal agrees with the heightfield's normal,
        //     so a vertical surface standing on the terrain (a grass card, a
        //     fallen log, a reed stem) is never flattened into the ground.
        vec3 nShade = n;
        if ((gRenderFlags & 512) != 0) {
            float hfY = heightAt(q.xz);
            if (abs(hfY - q.y) < 0.25) {
                vec3 hn = splatHeightNormal(q);
                if (dot(n, hn) > 0.7)
                    nShade = hn;
            }
        }
        // baked sun shadow + bent AO (built from the exact oracle); the
        // render-flag gates stay live so keys 1/2 keep working.
        // The shadow GATE stays on the surfel's own normal: the shadow was
        // baked with it, and re-evaluating the gate per fragment would tear
        // the terminator along the surfel boundaries.
        float shB = ((gRenderFlags & 2) != 0 && dot(n, kSunDir) > 0.02) ? surfelBakedShadow(vShade.w) : 1.0;
        // The splat sun shadow is BAKED at the last full bake's sun;
        // uSplat3.z says how far the shown sun still matches it (1 = fully).
        // Under cover (no open sky above) a stale shadow fades to NO sun, since
        // "lit" would remove the roof; and a surface turned from the sun gets
        // none either, or its bumped normal catches it with no shadow test.
        if (surfelIsObject(vMat.w) && surfelBakedSky(vShade.w) < 0.5 && (gRenderFlags & 2) != 0)
            shB = dot(n, kSunDir) > 0.02 ? surfelBakedShadow(vShade.w) * sp.uSplat3.z : 0.0;
        float aoB = ((gRenderFlags & 1) != 0) ? clamp(aoBaked, 0.0, 1.0) : 1.0;
        vec3 bentB = normalize(vShade.xyz);
        vec3 albEff = alb;  // the albedo shadeSurfel actually shaded with
        if (PASS_MODE == 5) {
            // Cheap colour for the --mode 3dgs OIT accumulation. This colour is
            // only ever VISIBLE at sparse-coverage silhouette pixels: the
            // composite picks the base frame wherever T~0 (solid interiors),
            // which is >99% of pixels. Running the full shadeSurfel() below on
            // all surfels meant 3 triplanar albedo fetches + a detail-normal
            // Sobel + applyFlora + up to 16 point-light shadow marches + the
            // sky-visibility march, nearly all of it thrown away. At a
            // feathered edge over the opaque base, palette albedo with the
            // baked sun shadow/AO is indistinguishable, so skip the integral.
            col = alb * (0.45 + 0.55 * shB * aoB);
        } else {
            col = shadeSurfel(q, rd, alb, rr, ro, nShade, bentB, shB, aoB, mId, vShade.w, vMat.w,
                              albEff);
        }
        // The sea bed: pale sand in ripples, as on a reef. Done on the lit colour,
        // because the material's own texture would override an albedo change.
        const bool seaSand = PASS_MODE != 5 && !surfelIsObject(vMat.w) &&
                             q.y < kWaterLevel - 0.25 && underWater(q.xz);
        if (seaSand) {
            const float into = smoothstep(0.25, 0.7, kWaterLevel - q.y);
            const float wave = dot(q.xz, vec2(0.93, 0.37)) * 23.0 +
                               2.3 * sin(q.x * 1.7 + q.z * 0.6) + 1.6 * sin(q.z * 2.9 - q.x * 0.4);
            const float crest = pow(0.5 + 0.5 * sin(wave), 2.0);
            const float near = 1.0 - smoothstep(7.0, 18.0, t); // far ripples would shimmer
            const float luma = dot(col, vec3(0.299, 0.587, 0.114));
            const vec3 sand = luma * vec3(2.25, 2.15, 1.95) * mix(1.0, 0.80 + 0.45 * crest, near);
            col = mix(col, sand, 0.85 * into);
            // towards the end of the world the bed is lost in the water, so it
            // has no straight rim against the open sea (applied after the fog)
            seaRim = smoothstep(5.0, 0.4, 0.5 * pc.b.x - max(abs(q.x), abs(q.z))) * into;
        }
        gAlbedo = albEff;
        gLight = col;  // captured HERE: the fog/mist composite below is a
                       // property of the atmosphere between eye and surface,
                       // not of this surface's light response
        gRough = uTex.matTex[mId].w >= 0.0 ? 2.0 : rr.y; // 2 = grass: no SSR
        gRefl = rr.x;
        if (seaSand) { // sand does not mirror: the reflections drew glassy strips on it
            gRough = 2.0;
            gRefl = 0.0;
        }
        float fog = 1.0 - exp(-t * 0.0016);
        vec3 fc = fogColor(rd, q);
        // valley mist over the stream + damp hollows (reference river mood)
        float mist = mistFactor(ro, q, t);
        fc = mix(fc, fc * vec3(1.04, 0.99, 0.94) + vec3(0.02, 0.015, 0.01), mist);
        col = mix(col, fc, clamp(fog + mist * 0.45, 0.0, 1.0));
    }

    // Under water nothing above the surface is seen: there one sees the surface from
    // below (its own splats face upwards and are not drawn from there, so the island
    // stood clear in front of the sky).
    const bool aboveSea = gUnderwater && !isWater && q.y > kWaterLevel + 0.01;
    if (aboveSea) {
        col = seaFromInside(ro, rd);
        gAlbedo = vec3(0.0);
        gLight = col;
        gRough = 2.0;
        gRefl = 0.0;
    } else if (gUnderwater) {
        col = underwaterFog(col, t);
        if (seaRim > 0.0) // into exactly the colour of the open water behind
            col = mix(col, seaFromInside(ro, vec3(rd.x, min(rd.y, 0.0), rd.z)), seaRim);
    }

    // Brush hover preview: tint the splats whose centre lies inside the
    // active edit-brush volume (carve cylinder / delete+paint ball) so the set
    // the LMB stamp would affect is visible before clicking. Testing the
    // surfel CENTRE (not this fragment) keeps the highlight per-splat and
    // matches the CPU rasterizer's cell membership; the app grows the volume
    // by a small skin so the surface cells' emitter offset stays inside.
    // Applied as a flat overlay after shading/fog so it reads on dark and
    // bright surfaces alike. The water plane is not a splat a stamp can
    // remove (a carve floods it instead), so water splats stay untinted.
    if (!isWater && inBrushVolume(vCenter, vMat.w))
        col = mix(col, uBrush.bTint.rgb, uBrush.bTint.a);

    // Depth resolve: the PASS_MODE 3 prepass holds the nearest full-disk
    // plane depth at this pixel (fixed-function gl_Position depth, no
    // shader write). The opaque band's LESS test uses a negative rasterizer
    // depth bias (-VF_SPLAT_DEPTH_TOL, applied via vkCmdSetDepthBias), so
    // only fragments within [nearest, nearest + tol] pass - the front
    // surface band. Fragments farther behind (a second surface within a
    // chunk, the shadowed side) are rejected by early-Z before shading
    // instead of source-over-ing in draw order, which caused view-dependent
    // dark speckle. No depth write: the prepass depth stays for the water
    // test.
    //
    // The Gaussian band alone can leave accumulated alpha < 1 at disk rims
    // and grazing surfaces, letting the sky (the initial colour target)
    // bleed through as pale fringes. The PASS_MODE 4 base pass fixes that:
    // it EQUAL-tests against the prepass depth (same hardware interpolation,
    // bit-exact), so the nearest fragment at every covered pixel seeds the
    // surface colour, and the band then accumulates the overlapping disks on
    // top of it until the pixel is sealed.
    // Neither pass writes gl_FragDepth, so both keep early-Z: only the
    // nearest fragment (base) and the front surface band (band) shade
    // instead of every overlapping disk fragment.
    // Both passes contribute straight (non-premultiplied) colour + alpha
    // (SRC_ALPHA / ONE_MINUS_SRC_ALPHA source-over). The base contributes
    // its OWN kernel alpha, not alpha 1: sealing at alpha 1 is what turned a
    // lone silhouette splat into a hard-edged opaque blob, and sealing at its
    // own alpha is indistinguishable in the interior - there the band sum
    // reaches 1 either way. Water stays premultiplied.
    if (PASS_MODE == 5) {
        // Weighted-blended OIT accumulation. Attachment 0 sums premultiplied
        // colour and alpha; attachment 1 accumulates transmittance by writing
        // alpha into a target whose blend multiplies the destination by
        // (1 - alpha). The composite pass later computes
        //   colour = accum.rgb / accum.a * (1 - T) + backdrop * T
        // so a low-alpha front splat reveals the accumulated splats behind it
        // instead of the sky. oGNorm/oGAlb/oGLit are not consumed by the
        // two-attachment OIT pipeline (the standard record() already filled
        // the G-buffer lanes this mode needs for the FX chain). oGPos is
        // written at the shared site below so the reveal value is not
        // overwritten by the standard G-buffer position write.
        // Depth weighting: without it every overlapping splat contributes
        // equally to the average, so the BACK of an object bleeds through its
        // front and the frame washes out. exp(-t*k) makes near splats dominate
        // the averaged colour while the reveal sum stays unweighted, which is
        // the standard weighted-blended OIT shape. k = uSplat3.y (VF_OIT_WEIGHT).
        float ow = exp(-t * sp.uSplat3.y) * 64.0;
        oHdr = vec4(col * alpha * ow, alpha * ow);
    } else if (PASS_MODE == 4) {
        // Edge blend (slider > 0): disable the opaque base seal so the band
        // pass draws the full radial gradient (alpha 1 at centre -> 0 at edge)
        // instead of a hard opaque disk. The seal is what otherwise paints
        // every (even rim) fragment at alpha 1, hiding the gradient.
        if (!exact && (sp.uSplat2.w > 0.0 || sp.uSplat3.x > 0.0))
            discard;
        // uSplat3.x = base-seal alpha threshold (VF_SPLAT_SEAL_ALPHA, 0 =
        // seal everything = the previous behaviour exactly).
        const float sealAlpha = max(sp.uSplat3.x, 0.0);
        // The base pass seals the surface at alpha 1 so the sky can never
        // bleed through a low-alpha disk rim. It is doing two jobs: it is the
        // surface's colour, AND it stands in for EVERYTHING BEHIND the front
        // depth band — the band pass rejects anything behind `nearest + tol`,
        // so no occluded geometry is ever drawn and the seal is the only thing
        // covering it.
        //
        // That second job is why a fragment can be too THIN to seal. A rim or
        // overhang fragment sits at the edge of its own disk, with nothing of
        // its own behind it; sealing it at alpha 1 paints the whole outer band
        // of every disk opaque, which is exactly the hard-edged blob
        // silhouette splats used to read as. Sealing is only legitimate while
        // the fragment is substantial, so below sealAlpha the base declines
        // and the band pass draws the fragment at its own (windowed) alpha —
        // a gradient from opaque centre to zero at the clip.
        //
        // This is NOT free, and the cost is not tunable away: the base pass
        // only ever sees the single NEAREST fragment at a pixel, so it cannot
        // know that a different, higher-alpha fragment covers the same pixel.
        // Measured on the reference view (noise floor 0.18/255, interior =
        // pixels >=6px inside the footprint): sealAlpha 0.5 gives the silhouette
        // 1.28x more transparency for interior +5.6/255, 57% of it blue-
        // dominant (the sky showing through). Thresholds 0.65/0.8/0.9 give the
        // SAME frame, and VF_MICRO=0 does not help. Hence DEFAULT OFF; doing it
        // properly needs a coverage count, and the unused D24_S8 stencil
        // (allocated, bound, cleared; see recreateDepth) is where that goes.
        // Thresholding on alpha rather than radius is still right — it decouples
        // the two decisions, since a radius test is what the window already is
        // — but it is not by itself enough to keep the interior untouched.
        //
        // It declines rather than blends the seal down, so the interior keeps
        // the opaque replace bit-for-bit; the fade comes from the band pass,
        // which was already drawing these fragments.
        //
        // sealAlpha is the run-time threshold (uSplat3.x / VF_SPLAT_SEAL_ALPHA,
        // 0 = seal everything = the old behaviour exactly); see the shared
        // common_surfel.glsl note on why it cannot be a literal here.
        if (!exact && sealAlpha > 0.0 && alphaKernel < sealAlpha)
            discard;
        oHdr = vec4(col, 1.0);
    } else if (PASS_MODE == 6) {
        oHdr = vec4(col, fade);
    } else
        oHdr = (PASS_MODE == 1) ? vec4(col, alpha) : vec4(col * alpha, alpha);
    // PASS_MODE 5 writes alpha into attachment 1 (the reveal target) here, at
    // the shared site, so the standard G-buffer position write cannot clobber
    // the transmittance accumulation.
    // (to the screen-space effects the surface in front of the island is background)
    oGPos = (PASS_MODE == 5) ? vec4(alpha) : (aboveSea ? vec4(0.0) : vec4(q, hitType));
    // Shading normal for the screen-space effects (SSAO/SSR). Water writes
    // the flat plane normal: SSR's water reflection must stay plane-stable
    // (the ripple normal is a shading-only detail, applied in-shader).
    oGNorm = aboveSea ? vec4(0.0) : vec4(isWater ? vec3(0.0, 1.0, 0.0) : nShade, 0.0);
    // Guidance lanes. Never blended (see the declaration comment): the base pass
    // writes them opaquely and the band pass's blend state leaves them alone, so
    // the surviving value is the same fragment's that won the depth test.
    oGAlb = vec4(gAlbedo, gRough);
    oGLit = vec4(gLight, gRefl);
}
