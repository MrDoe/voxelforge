// collision.cpp - the one solidity oracle for the game player, the walkers and
// the WORLD EDITOR's OPT-IN camera sweep (the editor flies free by default; a
// closed door must not lock the user out of an interior).
//
// Two representations answer a world-space point query:
//   * the WORLD is the live ChunkStore, not the load-time VoxelField: an edit
//     has to be collidable the moment it lands (a carved tunnel must be
//     walkable, an added wall must block), and the store already carries the
//     terrain, the objects and every runtime edit;
//   * a MICRO object is its own fine-lattice field, sampled in its BAKED
//     frame after undoing the transforms the renderer applies - the staged
//     Move offset, the behaviour's walk, the staged rotation - so a collision
//     agrees with the pixels rather than with the bake.
//
// The sweep itself lives in voxel/collision.cpp and knows none of this; that
// keeps the response unit-testable against an analytic wall.
#include "app/app.hpp"

#include "game/walk_path.hpp"
#include "voxel/collision.hpp"
#include "voxel/common.hpp"
#include "voxel/worldfile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

namespace {

// The lattice cell containing a world point. (-1,-1,-1) = outside the world.
glm::ivec3 worldCell(glm::vec3 p)
{
    constexpr float kInv = 1.0f / vf::voxel::VOXEL;
    const int n = int(vf::voxel::WORLD / vf::voxel::VOXEL);
    const glm::ivec3 c(
        int(std::floor((p.x + 0.5f * vf::voxel::WORLD) * kInv)),
        int(std::floor((p.y + 0.5f * vf::voxel::WORLD) * kInv)),
        int(std::floor((p.z + 0.5f * vf::voxel::WORLD) * kInv)));
    if (c.x < 0 || c.y < 0 || c.z < 0 || c.x >= n || c.y >= n || c.z >= n)
        return glm::ivec3(-1);
    return c;
}

} // namespace

float App::terrainTopAt(float x, float z)
{
    if (!m_layers.loaded())
        return -1e9f;
    const glm::ivec3 c = worldCell(glm::vec3(x, 0.0f, z));
    if (c.x < 0)
        return -1e9f;
    // The CPU mirror of the height texture the terrain is SHADED from: the
    // bake's column tops, patched synchronously after every live stamp
    // (patchHeightTexture). A store scan would snap to the voxel staircase,
    // up to a cell below the shaded top, and the animal would stand in the
    // ground on every slope. Nearest is safe here because the clamp takes the
    // MAX over the footprint's corners, which is >= the bilinear surface
    // between those texels.
    const int latN = m_layers.store().latN();
    if (latN > 0 && m_heightCpu.size() == size_t(latN) * size_t(latN)) {
        const float top =
            m_heightCpu[size_t(c.z) * size_t(latN) + size_t(c.x)].x;
        return top > -1e29f ? top : -1e9f;
    }
    return -1e9f;
}

float App::supportTopAt(float x, float z, float nearY, int skipMicro)
{
    const float hi = nearY + 0.45f, lo = nearY - 1.05f;
    const float terr = terrainTopAt(x, z);
    float best = (terr > lo && terr < hi) ? terr : -1e9f;
    // Micro fields that can reach this column inside the window. The first
    // person body (pinned to the player) and swimmers are never ground.
    size_t cand[128];
    int ncand = 0;
    for (size_t i = 0; i < m_microFields.size() && ncand < 128; ++i) {
        if (int(i) == skipMicro)
            continue;
        if (i < m_microOccluders.size() &&
            m_microOccluders[i].layerFile == "../../assets/models/player_body.glb")
            continue;
        if (i < m_microBehaviours.size() && m_microBehaviours[i].active &&
            m_microBehaviours[i].kind == vf::voxel::MicroBehaviour::Kind::Swim)
            continue;
        glm::vec3 a, b;
        if (microWorldBounds(i, a, b) && x >= a.x && x <= b.x && z >= a.z &&
            z <= b.z && b.y > lo && a.y < hi)
            cand[ncand++] = i;
    }
    // First solid from the top of the window down: a stair tread, a gallery
    // floor, a threshold. Two discontinuities lived here and sawtoothed her
    // offset.y at stride frequency (measured: hoof deficit alternating
    // +0.027/−0.023, dy saturating the clamp rate both ways):
    //  - the store's own voxel staircase sits up to ~0.1 m above the smooth
    //    heightfield, alternating with it step by step. Only a surface
    //    meaningfully ABOVE the heightfield (>0.12 m: real structure) may
    //    replace it; pebbles and terrain cells never do.
    //  - the 0.05 m scan quantised micro surfaces. World cells return their
    //    exact top; micro fields are bisected to their SDF surface.
    if (terr >= hi)
        return terr; // heightfield above the window (or invalid): settle to it
    const bool terrIn = terr > lo;
    const float scanLo = terrIn ? terr + 0.12f : lo;
    const auto worldCellAt = [this](const glm::vec3& p) {
        // Foliage (mat 8) is not ground: a walker must never come to rest on
        // a canopy the support scan mistook for a floor.
        if (!m_layers.loaded())
            return glm::ivec3(-1);
        const glm::ivec3 c = worldCell(p);
        if (c.x < 0)
            return c;
        const auto cell = m_layers.store().cellAt(c.x, c.y, c.z);
        return (cell.solid && cell.mat != 8) ? c : glm::ivec3(-1);
    };
    float prevAir = hi + 0.05f;
    for (float y = hi; y >= scanLo; y -= 0.05f) {
        const glm::vec3 p(x, y, z);
        const glm::ivec3 wc = worldCellAt(p);
        if (wc.x >= 0)
            return (float(wc.y + 1) * vf::voxel::VOXEL - 0.5f * vf::voxel::WORLD);
        int micro = -1;
        for (int c = 0; c < ncand; ++c)
            if (microFieldSolidAt(cand[c], p)) {
                micro = int(cand[c]);
                break;
            }
        if (micro >= 0) {
            if (prevAir > hi)
                return hi; // solid already at the window top: cap there
            float airY = prevAir, solidY = y;
            for (int it = 0; it < 4; ++it) {
                const float mid = 0.5f * (airY + solidY);
                if (microFieldSolidAt(size_t(micro), { x, mid, z }))
                    solidY = mid;
                else
                    airY = mid;
            }
            return std::max(solidY, best);
        }
        prevAir = y;
    }
    return best > -1e8f ? best : terr;
}

bool App::worldSolidAt(glm::vec3 p)
{
    if (!m_layers.loaded())
        return false;
    const glm::ivec3 c = worldCell(p);
    if (c.x < 0)
        return false;
    return m_layers.store().cellAt(c.x, c.y, c.z).solid;
}

bool App::microFieldSolidAt(size_t index, glm::vec3 p)
{
    if (index >= m_microFields.size())
        return false;
    if (index < m_microHidden.size() && m_microHidden[index])
        return false; // a prop that has been taken
    const vf::voxel::MicroField& f = m_microFields[index];
    const vf::voxel::MicroOccluder& o = m_microOccluders[index];
    if (f.size3() == 0 || o.decor)
        return false;
    glm::vec3 q = p;
    // The live Move preview shifts the RENDERED object; undo it first.
    if ((m_moveStaged || m_moving) && m_moveLayer == o.layerFile)
        q -= m_moveDelta;
    // The behaviour is the OUTERMOST transform (see the shader's
    // microToBaked): undo it, then the rotation preview.
    const bool behaviourHeld = m_moveStaged || m_rotationStaged;
    if (!behaviourHeld && index < m_microBehaviours.size() &&
        m_microBehaviours[index].active)
        q = m_microBehaviours[index].toLocal(q);
    if ((m_rotating || m_rotationStaged || m_rotationPreviewPending) &&
        m_rotateLayer == o.layerFile) {
        const auto it = std::find_if(
            m_worldLayers.begin(), m_worldLayers.end(),
            [&](const vf::voxel::worldfile::WorldLayer& l) {
                return l.file == o.layerFile;
            });
        glm::vec3 pivot;
        if (it != m_worldLayers.end() && layerPivotWorld(o.layerFile, pivot)) {
            // The preview maps the object's CURRENT absolute pose to the
            // staged one about the same pivot - the same helper the trackball
            // uses, so the collided pose cannot drift from the rendered one.
            const glm::mat3 R =
                vf::voxel::worldfile::relativePlacementRotation(
                    it->rotDeg, it->rotX, it->rotZ, it->rotDeg + m_rotateDy,
                    it->rotX + m_rotateDx, it->rotZ + m_rotateDz);
            q = pivot + glm::transpose(R) * (q - pivot);
        }
    }
    return f.sampleSdf(q - o.worldOffset) < 0.0f;
}

bool App::microAnimalAt(size_t index, glm::vec3 p) const
{
    constexpr float kHeight = 2.2f; // above anything a jump reaches
    if (index >= m_microFields.size() || index >= m_microBehaviours.size())
        return false;
    const vf::voxel::MicroBehaviour& b = m_microBehaviours[index];
    if (!b.active || b.rigid || b.kind != vf::voxel::MicroBehaviour::Kind::Grazer)
        return false; // props, rotors, flyers and small scuttlers
    const vf::voxel::MicroField& f = m_microFields[index];
    if (f.solidMax.x < f.solidMin.x)
        return false;
    const glm::vec3 q = b.toLocal(p) - m_microOccluders[index].worldOffset;
    const glm::vec3 lo = f.origin + glm::vec3(f.solidMin) * f.voxel;
    const glm::vec3 hi = f.origin + glm::vec3(f.solidMax + 1) * f.voxel;
    return q.x >= lo.x && q.x <= hi.x && q.z >= lo.z && q.z <= hi.z &&
           q.y >= lo.y - 0.2f && q.y <= lo.y + kHeight;
}

bool App::microSolidAt(glm::vec3 p)
{
    if (m_microFields.empty())
        return false;
    for (size_t i = 0; i < m_microFields.size(); ++i)
        if (microFieldSolidAt(i, p))
            return true;
    return false;
}

bool App::solidAt(glm::vec3 p)
{
    return worldSolidAt(p) || microSolidAt(p);
}

glm::vec3 App::resolveCameraMove(glm::vec3 from, glm::vec3 delta)
{
    if (!m_cameraCollision)
        return from + delta;
    vf::voxel::SolidTest solid = [this](const glm::vec3& p) { return solidAt(p); };
    return vf::voxel::moveSphere(solid, from, delta, vf::voxel::kCameraRadius).pos;
}

bool App::microWorldBounds(size_t j, glm::vec3& outLo, glm::vec3& outHi) const
{
    outLo = glm::vec3(0.f);
    outHi = glm::vec3(0.f);
    if (j >= m_microFields.size() || j >= m_microOccluders.size())
        return false;
    const vf::voxel::MicroField& f = m_microFields[j];
    if (f.solidMax.x < f.solidMin.x || f.size3() == 0)
        return false; // a rejected/empty field has no body to collide
    const vf::voxel::MicroOccluder& o = m_microOccluders[j];

    // The rest pose: the record cells (indexed by their far face, hence +1)
    // plus the grid origin. Two cells of pad, because the trilinear stencil
    // reaches one cell past the sample point and can interpolate to a
    // negative distance just OUTSIDE this box - the filter must never drop a
    // point the full test would have called solid.
    const glm::vec3 grid = o.worldOffset + f.origin;
    const float pad = 2.0f * f.voxel;
    glm::vec3 lo = grid + glm::vec3(f.solidMin) * f.voxel - pad;
    glm::vec3 hi = grid + glm::vec3(f.solidMax + 1) * f.voxel + pad;

    const bool behaviourHeld = m_moveStaged || m_rotationStaged;
    if (!behaviourHeld && j < m_microBehaviours.size() &&
        m_microBehaviours[j].active) {
        // A rigid transform about the pivot (MicroBehaviour::toWorld): the
        // centre follows it, and the extents become the |R| row sums of the
        // rest half-extents - the EXACT AABB of a rotated box, so this is
        // conservative by construction, not by a fudge margin.
        const vf::voxel::MicroBehaviour& b = m_microBehaviours[j];
        const glm::vec3 c = 0.5f * (lo + hi);
        const glm::vec3 e = 0.5f * (hi - lo);
        glm::vec3 he(0.f);
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k)
                he[r] += std::abs(b.rot[k][r]) * e[k];
        const glm::vec3 cw = b.pivot + b.rot * (c - b.pivot) + b.offset;
        lo = cw - he;
        hi = cw + he;
    }
    outLo = lo;
    outHi = hi;
    return true;
}

bool App::microFootprintBlocked(int index, glm::vec3 offset, int* why)
{
    return footprintBlockedBand(index, offset, -1.f, false, 0.02f, -1.f, 32, 3, why);
}

bool App::sophiaFootprintBlocked(int index, glm::vec3 offset, int* why)
{
    return sophiaFootprintBlocked(index, offset, vf::game::kWalkStepUp, why);
}

bool App::sophiaFootprintBlocked(int index, glm::vec3 offset, float stepUp, int* why)
{
    // The band's bottom matches walk_path's footing allowance: footing
    // accepts a solid top up to start.y + stepUp + 0.05 (it tests just
    // above that edge), so a band starting at stepUp+0.03 clipped allowed
    // 0.50 m steps and refused every step onto them. The tiny extra margin
    // keeps the boundary sample off the exact lattice face.
    return footprintBlockedBand(index, offset, vf::game::kWalkBodyRadius, true,
                                stepUp + 0.06f, vf::game::kWalkHeight, 24, 12, why);
}

bool App::footprintBlockedBand(int index, glm::vec3 offset, float radiusOverride,
                               bool navBody, float lowAbove, float highAbove,
                               int sides, int layers, int* why)
{
    // Trace only: `why` says which of the three tests refused the step -
    // 1 water, 2 a world object cell, 3 another micro object - so a stuck
    // animal can be told apart from one standing in the lake. It costs
    // nothing when the caller does not ask (the default), and it never
    // changes the verdict.
    if (why)
        *why = 0;
    if (index < 0 || index >= int(m_microFields.size()))
        return false;
    const vf::voxel::MicroField& f = m_microFields[size_t(index)];
    if (f.solidMax.x < f.solidMin.x || f.size3() == 0)
        return false; // a rejected/empty field has no body to collide
    const vf::voxel::MicroOccluder& o = m_microOccluders[size_t(index)];

    // The object's body at rest, in world metres. solidMin/Max EXCLUDE the
    // grid's air margin, so this is the animal, not its box.
    const glm::vec3 grid = o.worldOffset + f.origin;
    const glm::vec3 lo = grid + glm::vec3(f.solidMin) * f.voxel;
    const glm::vec3 hi = grid + glm::vec3(f.solidMax + 1) * f.voxel;
    const float wx = hi.x - lo.x, wz = hi.z - lo.z;
    const float cx = 0.5f * (lo.x + hi.x) + offset.x;
    const float cz = 0.5f * (lo.z + hi.z) + offset.z;
    // The CIRCUMSCRIBED radius, not half the longer side: the behaviour turns
    // the object about its base, so the footprint sweeps the diagonal. The
    // human walker instead passes the same body radius its path planner uses
    // (her full mesh bbox is arms and coat, not a navigation collision body).
    const float radius = radiusOverride > 0.f
                             ? radiusOverride
                             : 0.5f * std::sqrt(wx * wx + wz * wz) + 0.02f;

    const float ground = terrainTopAt(cx, cz);
    // The human walker's feet are the BEHAVIOUR'S pivot + offset, not the
    // field box's origin (a glTF layer's box has a margin and does not match
    // pivot.y; using it put the probe band ~0.2 m too low and clamped on low
    // props the planner had already stepped over/around).
    const float objFoot = lo.y + offset.y;
    const float footY =
        navBody && index < int(m_microBehaviours.size())
            ? m_microBehaviours[size_t(index)].pivot.y + offset.y
            : objFoot;
    // A walker has no buoyancy: do not stroll into the lake. The water plane
    // is world-wide, so this is cheaper and more honest than a swim state.
    // For the human walker on a bridge/upper floor, the support surface under
    // the candidate pose is what matters, not the lake far below it. Only ask
    // for the support height when the terrain itself says "water" (the common
    // dry-land probe stays one terrain query).
    float waterGround = ground;
    if (navBody && ground > -1e8f && ground < vf::voxel::WATER_LEVEL + 0.01f)
        waterGround = supportTopAt(cx, cz, footY, index);
    if (waterGround > -1e8f && waterGround < vf::voxel::WATER_LEVEL + 0.01f) {
        if (why)
            *why = 1;
        return true;
    }

    // The player is an obstacle too: an animal must not walk into the body
    // and shove it onto its back.
    if (m_game.active) {
        const glm::vec3 p = m_game.player.pos;
        const float reach = radius + m_game.data.player.radius;
        if (std::abs(p.y - (ground > -1e8f ? ground : lo.y)) < 1.8f &&
            (p.x - cx) * (p.x - cx) + (p.z - cz) * (p.z - cz) < reach * reach) {
            if (why)
                *why = 3;
            return true;
        }
    }

    // Test just above the object's own base: low enough to catch a fence or
    // the foot of a wall, high enough that the heightfield it stands on is
    // never the thing that refuses the step. The nav body instead starts
    // above its step-up allowance and reaches head height, matching the
    // planner's Room::column band (low steps/stairs are climbed, walls block).
    const float base = std::max(footY, ground > -1e8f ? ground : lo.y);
    const float y0 = base + lowAbove;
    const float y1 = highAbove > 0.f
                         ? base + highAbove
                         : y0 + std::max(0.10f, std::min(0.45f, (hi.y - lo.y) * 0.6f));

    // BROAD PHASE: WHICH other micro objects can this footprint even reach?
    // Computed ONCE per probe rather than once per sample point: the probe
    // runs 33 times per footprint test and ~2100 times per escape-scan frame,
    // and the per-field loop inside it (a full transform stack plus an
    // 8-tap trilinear SDF fetch each) was the second largest term in perf.
    //
    // Any staged Move/Rotate preview switches the filter OFF, because
    // microFieldSolidAt then applies a transform this box does not model -
    // and a preview only exists during a drag, where the extra tests cost
    // nothing that matters. Over 160 micro objects the filter also gives up
    // (the sample array is fixed) rather than silently dropping one.
    constexpr size_t kMaxCand = 160; // = the micro pass's world limit
    size_t cand[kMaxCand];
    int candN = 0;
    const bool preview = m_moveStaged || m_moving || m_rotating ||
                         m_rotationStaged || m_rotationPreviewPending;
    const bool filter = !preview && m_microFields.size() <= kMaxCand;
    if (filter) {
        // The cylinder's own AABB - every sample point lies inside it, so
        // rejecting on it can miss a point only if the box were wrong.
        const float cLoX = cx - radius, cHiX = cx + radius;
        const float cLoZ = cz - radius, cHiZ = cz + radius;
        for (size_t j = 0; j < m_microFields.size(); ++j) {
            if (int(j) == index)
                continue;
            glm::vec3 blo, bhi;
            if (!microWorldBounds(j, blo, bhi))
                continue;
            if (bhi.x < cLoX || blo.x > cHiX || bhi.y < y0 || blo.y > y1 ||
                bhi.z < cLoZ || blo.z > cHiZ)
                continue;
            cand[size_t(candN++)] = j;
        }
    }

    bool traceWorldHit = false;
    glm::vec3 worldHitPoint { 0.f };
    glm::ivec3 worldHitCell { 0 };
    vf::voxel::SolidTest blocked = [&](const glm::vec3& p) {
        // World objects only. Terrain is excluded BY DESIGN: the walker is
        // clamped to the heightfield, so a raised terrain cell is ground it
        // climbs, not an obstacle. A cabin wall is an object cell and does
        // block.
        const glm::ivec3 c = worldCell(p);
        if (c.x >= 0) {
            if (m_layers.store().solidObjAt(c.x, c.y, c.z)) {
                if (why)
                    *why = 2;
                if (!traceWorldHit) {
                    traceWorldHit = true;
                    worldHitPoint = p;
                    worldHitCell = c;
                }
                return true;
            }
        }
        // Every OTHER micro object, through the same transform stack the
        // camera uses (behaviour + a staged Move/Rotate preview), so a preview
        // cannot collide with a pose that is not on screen - narrowed to the
        // candidates the AABB above could not rule out.
        const int n = filter ? candN : int(m_microFields.size());
        for (int t = 0; t < n; ++t) {
            const size_t j = filter ? cand[size_t(t)] : size_t(t);
            if (int(j) == index || m_microFields[j].size3() == 0)
                continue;
            if (microFieldSolidAt(j, p)) {
                if (why)
                    *why = 3;
                return true;
            }
        }
        return false;
    };
    // 32 rim samples, not the helper's default 10: at a 0.65 m footprint the
    // default ring spaces its samples 0.41 m apart, so a 0.1-0.3 m tree trunk
    // (a cell or three) could sit INSIDE the footprint without touching a
    // sample - the animal then walks through the trunk (and can end up in a
    // hollow one). 32 samples put the spacing at 0.13 m, so a trunk crossing
    // the rim band is caught within a frame or two instead of slipped past.
    // Three height layers stay for the animal's short band; the human nav band
    // is ~1.1 m tall and asks for 12 layers (about one voxel apart). For the
    // human body, sample the FILLED disc at the same world fine-lattice cell
    // centres and the same heights as walk_path's Room::column: centre+rim
    // sampling (cylinderBlocked) skips the disc interior, so a 0.1 m obstacle
    // could sit between them unnoticed while the planner (which samples every
    // column) had gone around it - that discrepancy walked Sophia into a post
    // and left her stepping into it forever.
    bool hit = false;
    if (navBody) {
        const float f = 0.1f;
        const int ix0 = int(std::floor((cx - radius) / f));
        const int ix1 = int(std::floor((cx + radius) / f));
        const int iz0 = int(std::floor((cz - radius) / f));
        const int iz1 = int(std::floor((cz + radius) / f));
        for (float y = y0; y <= y1 + 1e-4f && !hit; y += f)
            for (int ix = ix0; ix <= ix1 && !hit; ++ix)
                for (int iz = iz0; iz <= iz1 && !hit; ++iz) {
                    const glm::vec2 c((float(ix) + 0.5f) * f, (float(iz) + 0.5f) * f);
                    if (glm::distance(c, glm::vec2(cx, cz)) > radius + 0.5f * f)
                        continue;
                    hit = blocked(glm::vec3(c.x, y, c.y));
                }
    } else {
        hit = vf::voxel::cylinderBlocked(blocked, glm::vec3(cx, 0.0f, cz), radius,
                                         y0, y1, sides, layers);
    }
    static const bool traceNavHit = [] {
        const char* e = std::getenv("VF_TRACE_NAV");
        return e && e[0] != '0';
    }();
    if (hit && navBody && traceWorldHit && traceNavHit) {
        static int logged = 0;
        static glm::vec2 lastCentre { 1e9f, 1e9f };
        if (logged < 600 && glm::distance(glm::vec2(cx, cz), lastCentre) > 0.15f) {
            lastCentre = glm::vec2(cx, cz);
            ++logged;
            spdlog::info("nav probe hit: centre ({:.2f},{:.2f}) foot {:.2f} ground {:.2f} "
                         "base {:.2f} band [{:.2f},{:.2f}] r {:.2f} at ({:.2f},{:.2f},{:.2f}) "
                         "cell ({},{},{})",
                         double(cx), double(cz), double(footY), double(ground),
                         double(base), double(y0), double(y1), double(radius),
                         double(worldHitPoint.x), double(worldHitPoint.y),
                         double(worldHitPoint.z), worldHitCell.x, worldHitCell.y,
                         worldHitCell.z);
        }
    }
    return hit;
}

bool App::microNearestFreeOffset(int index, glm::vec3 from, glm::vec3& out,
                                 float maxRadius, bool navBody, float stepUp)
{
    out = from;
    const auto blockedAt = [&](glm::vec3 at) {
        return navBody ? sophiaFootprintBlocked(index, at, stepUp, nullptr)
                       : microFootprintBlocked(index, at);
    };
    if (!blockedAt(from))
        return true;
    // 16 directions on rings 0.1 m apart (one world voxel: the finest step a
    // marginally embedded footprint needs to clear). This only runs when a
    // walker is ALREADY inside geometry (an embedded spawn, or a shape that
    // closed around it), so its cost is a one-off recovery, never a per-frame
    // tax. The probe's own y band comes from the candidate's ground, so the
    // search stays horizontal: the App's ground clamp owns the vertical.
    constexpr int kDirs = 16;
    constexpr float kTwoPi = 6.28318530718f;
    for (float r = 0.1f; r <= maxRadius + 1e-3f; r += 0.1f) {
        for (int k = 0; k < kDirs; ++k) {
            const float a = (float(k) + 0.5f) * (kTwoPi / float(kDirs));
            glm::vec3 cand = from;
            cand.x += std::sin(a) * r;
            cand.z += std::cos(a) * r;
            if (!blockedAt(cand)) {
                out = cand;
                return true;
            }
        }
    }
    return false;
}

} // namespace app
} // namespace vf
