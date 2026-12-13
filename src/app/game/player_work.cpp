// The player at work: the first-person body's own arms take the tool for a
// blow (two-bone reach to grips placed before the eyes, so they are in view),
// the chest bowing into it; between blows the tool hangs in the right hand and
// is seen only by looking down. And what gets chopped open - a round of wood
// on the block, a coconut on the ground - is there to be seen.
#include "app/app.hpp"

#include "app/game/player_work.hpp"

#include <glm/gtc/quaternion.hpp>

#include "voxel/arm_reach.hpp"
#include "voxel/micro_clip.hpp"

namespace vf {
namespace app {
namespace {

const char* const kBody = "../../assets/models/player_body.glb";
constexpr float kImpact = 0.55f * kWorkStroke;  // from the swing's start to the hit
constexpr float kNutSplit = 1.0f + kImpact;     // the second blow opens the coconut
constexpr float kBendOver = 0.07f;              // how far the shoulders come into the work (m)

float ease(float x)
{
    x = std::clamp(x, 0.f, 1.f);
    return x * x * (3.f - 2.f * x);
}

// Where the right hand is, which way the haft runs from it and which way the
// blade leads - all as (right, up, ahead) of the eyes.
struct Grip {
    glm::vec3 at, haft, lead;
};

Grip blend(const Grip& a, const Grip& b, float k)
{
    return { glm::mix(a.at, b.at, k), glm::normalize(glm::mix(a.haft, b.haft, k)),
             glm::normalize(glm::mix(a.lead, b.lead, k)) };
}

Grip stroke(float t, const Grip& ready, const Grip& raised, const Grip& struck)
{
    if (t < 0.f || t >= 1.f)
        return ready;
    if (t < 0.35f)
        return blend(ready, raised, ease(t / 0.35f));
    if (t < 0.55f) { // the blow gathers speed
        const float k = (t - 0.35f) / 0.2f;
        return blend(raised, struck, k * k);
    }
    return blend(struck, ready, ease((t - 0.7f) / 0.3f));
}

// a two-handed blow down ahead. High enough to be seen: the lens takes in 30
// degrees below its middle
Grip chopStroke(float t)
{
    const auto at = [](glm::vec3 hand, float lean) { // lean forward from upright
        return Grip { hand, { 0.f, std::cos(lean), std::sin(lean) },
                      { 0.f, -std::sin(lean), std::cos(lean) } };
    };
    return stroke(t, at({ 0.14f, -0.17f, 0.48f }, 0.9f), at({ 0.18f, -0.02f, 0.38f }, -0.35f),
                  at({ 0.06f, -0.22f, 0.52f }, 1.7f));
}

// one hand, from the right, onto what the other holds
Grip nutStroke(float t)
{
    const auto at = [](glm::vec3 hand, float right, float up) {
        const glm::vec3 haft = glm::normalize(glm::vec3(right, up, 0.f));
        return Grip { hand, haft, { -haft.y, haft.x, 0.f } };
    };
    return stroke(t, at({ 0.24f, -0.07f, 0.45f }, -0.45f, 0.9f),
                  at({ 0.28f, 0.03f, 0.40f }, -0.05f, 1.f),
                  at({ 0.24f, -0.05f, 0.46f }, -0.82f, 0.57f));
}

} // namespace

void App::playerHands(float dt)
{
    GameRuntime& g = m_game;
    // the tool: the one in hand, or the pickaxe for a coconut
    const vf::game::ItemDef* tool = nullptr;
    for (const vf::game::ItemDef& item : g.data.items) {
        const bool picks = std::find(item.grants.begin(), item.grants.end(), "pick") !=
                           item.grants.end();
        if (g.nutT >= 0.f ? picks
                          : (item.id == g.state.equipped && !item.tool.empty() &&
                             g.state.heldTool(g.data) == item.tool))
            tool = &item;
    }
    for (const auto& [id, index] : g.heldWorld) { // the others wait out of sight
        const vf::game::ItemDef* item = g.data.item(id);
        if (!item || item->tool.empty() || item == tool)
            continue;
        const vf::voxel::MicroOccluder& o = m_microOccluders[index];
        m_microSvoPass.setWorldAnimation(
            index, glm::vec3(0.f), glm::mat3(1.f),
            { 0.5f * (o.aabbMin.x + o.aabbMax.x), o.aabbMin.y,
              0.5f * (o.aabbMin.z + o.aabbMax.z) },
            false);
    }
    size_t body = m_microBehaviours.size();
    for (size_t i = 0; i < m_microBehaviours.size() && i < m_microOccluders.size(); ++i)
        if (m_microOccluders[i].layerFile == kBody)
            body = i;
    const auto held = tool ? g.heldWorld.find(tool->id) : g.heldWorld.end();
    static const bool noBody = [] { // the body sunk out of sight takes the tool along
        const char* e = std::getenv("VF_FP_BODY");
        return e && e[0] == '0';
    }();
    const bool shows = !noBody && g.worldReady && !g.reloadPending &&
                       (g.screen == GameScreen::Playing || g.screen == GameScreen::Inventory) &&
                       !g.player.inWater && !g.player.onTrunk && !g.player.climbing;
    const bool still = glm::length(glm::vec2(g.player.vel.x, g.player.vel.z)) < 0.4f;
    const bool working =
        shows && tool && still && (g.nutT >= 0.f || g.swing < kWorkStroke + 0.5f);
    g.work += std::clamp((working ? 1.f : 0.f) - g.work, -4.f * dt, 7.f * dt);
    if (held == g.heldWorld.end())
        return;
    const size_t index = held->second;
    const vf::voxel::MicroOccluder& to = m_microOccluders[index];
    const glm::vec3 model(0.5f * (to.aabbMin.x + to.aabbMax.x), to.aabbMin.y,
                          0.5f * (to.aabbMin.z + to.aabbMax.z));
    const auto putAway = [&] {
        m_microSvoPass.setWorldAnimation(index, glm::vec3(0.f), glm::mat3(1.f), model, false);
    };
    if (!shows || body >= m_microBehaviours.size()) {
        putAway();
        return;
    }
    vf::voxel::MicroBehaviour& b = m_microBehaviours[body];
    // the arm bones, right side first (-x of a body facing +z)
    int upper[2] = { -1, -1 }, fore[2] = { -1, -1 }, chest = -1;
    int palm[2] = { -1, -1 };
    glm::vec3 wrist[2] {};
    for (size_t k = 0; k < b.rig.bones.size(); ++k) {
        const vf::voxel::MicroBone& bone = b.rig.bones[k];
        if (bone.role != vf::voxel::BoneRole::Arm || bone.parent < 0)
            continue;
        const int side = bone.a.x < b.rig.center.x ? 0 : 1;
        if (b.rig.bones[size_t(bone.parent)].role == vf::voxel::BoneRole::Arm) {
            fore[side] = int(k);
            wrist[side] = bone.b;
        } else {
            upper[side] = int(k);
            chest = bone.parent;
        }
    }
    for (const vf::voxel::MicroBone& bone : b.rig.bones)
        for (int side = 0; side < 2; ++side)
            if (bone.role == vf::voxel::BoneRole::Hand && bone.parent == fore[side]) {
                wrist[side] = bone.a;
                palm[side] = int(&bone - b.rig.bones.data());
            }
    if (upper[0] < 0 || upper[1] < 0 || fore[0] < 0 || fore[1] < 0 || palm[0] < 0 || palm[1] < 0 ||
        b.boneRot.size() != b.rig.bones.size()) {
        putAway();
        return;
    }
    // a hand's own directions at rest (arm hanging, palm to the body): where the
    // fingers leave it, the thumb's side, and where a haft lies in the fist
    glm::vec3 fingers[2], thumb[2], fist[2];
    for (int side = 0; side < 2; ++side) {
        const vf::voxel::MicroBone& hand = b.rig.bones[size_t(palm[side])];
        fingers[side] = glm::normalize(hand.b - hand.a);
        thumb[side] = glm::normalize(glm::vec3(0.f, 0.f, 1.f) - fingers[side] * fingers[side].z);
        glm::vec3 in(side == 0 ? 1.f : -1.f, 0.f, 0.f);
        in -= fingers[side] * glm::dot(in, fingers[side]);
        in -= thumb[side] * glm::dot(in, thumb[side]);
        fist[side] = fingers[side] * 0.075f + glm::normalize(in) * 0.028f;
    }
    const auto gripOf = [&](int side, const std::vector<glm::mat3>& rot,
                            const std::vector<glm::vec3>& xform) {
        const size_t f = size_t(fore[side]), h = size_t(palm[side]);
        return b.toWorld(rot[f] * wrist[side] + xform[f] + rot[h] * fist[side]);
    };
    // hanging: in the right hand, head forward and down
    const glm::mat3 arm = b.renderRot() * b.boneRot[size_t(fore[0])];
    glm::vec3 haft = arm * glm::normalize(glm::vec3(0.f, -0.35f, 1.f));
    glm::vec3 side = arm * glm::vec3(1.f, 0.f, 0.f);
    // how far up the haft the hands take hold; for a nut close under the head
    const bool nut = g.nutT >= 0.f;
    const float kUpper = nut ? 0.55f : 0.30f, kLower = 0.14f;
    glm::vec3 base = gripOf(0, b.boneRot, b.boneXform) - haft * 0.16f;

    const float w = ease(g.work);
    if (w > 0.001f) {
        const glm::vec3 fwd = m_camera.forward(), right = m_camera.right();
        const glm::vec3 up = glm::normalize(glm::cross(right, fwd));
        const Grip grip = nut ? nutStroke(g.swing / kWorkStroke)
                              : chopStroke(g.swing / kWorkStroke);
        const auto world = [&](const glm::vec3& v) { return right * v.x + up * v.y + fwd * v.z; };
        const glm::vec3 aimed = world(grip.haft);
        const glm::vec3 hand = m_camera.pos + world(grip.at);

        std::vector<glm::mat3> local(b.rig.bones.size(), glm::mat3(1.f));
        for (size_t k = 0; k < b.rig.bones.size(); ++k)
            if (b.rig.bones[k].name == "spine" || b.rig.bones[k].name == "chest")
                local[k] = vf::voxel::boneEulerMatrix({ 13.f * w, 0.f, 0.f });
        std::vector<glm::mat3> rot;
        std::vector<glm::vec3> xform;
        // the shoulders come forward into the work (the arms only: the chest
        // that close to the eyes would cut into the view)
        const glm::vec3 ahead(fwd.x, 0.f, fwd.z);
        const glm::vec3 over =
            b.dirToLocal(glm::dot(ahead, ahead) > 1e-6f ? glm::normalize(ahead) : right) *
            (kBendOver * w);
        const auto compose = [&] {
            vf::voxel::composeBoneChain(b.rig, local, rot, xform);
            for (size_t k = 0; k < xform.size(); ++k)
                for (int at = int(k); at >= 0; at = b.rig.bones[size_t(at)].parent)
                    if (at == upper[0] || at == upper[1]) {
                        xform[k] += over;
                        break;
                    }
        };
        compose();
        const glm::mat3 toChest = glm::transpose(rot[size_t(chest)]);
        const glm::vec3 chestAt = xform[size_t(chest)];
        const auto wristAt = [&](int k) {
            return b.toWorld(rot[size_t(fore[k])] * wrist[k] + xform[size_t(fore[k])]);
        };
        // bring one hand's fist to `at`, closed round a haft that runs `aimed`
        const auto reach = [&](int k, glm::vec3 at, const glm::vec3& haftway) {
            const float out = k == 0 ? 1.f : -1.f;
            const size_t u = size_t(upper[k]), f = size_t(fore[k]), h = size_t(palm[k]);
            local[u] = local[f] = local[h] = glm::mat3(1.f);
            compose();
            const glm::vec3 hanging = wristAt(k);
            glm::vec3 off = fwd * 0.07f; // from the wrist to the middle of the fist
            for (int pass = 0; pass < 3; ++pass) {
                const vf::voxel::ArmPose pose = vf::voxel::reachArm(
                    b.rig.bones[u].a, b.rig.bones[f].a, wrist[k],
                    toChest * (b.toLocal(glm::mix(hanging, at - off, w)) - chestAt),
                    toChest * b.dirToLocal(right * (0.8f * out) - up - fwd * 0.3f));
                local[u] = pose.upper;
                local[f] = pose.fore;
                local[h] = glm::mat3(1.f);
                compose();
                // the hand: thumb up the haft, fingers carrying on from the forearm
                const glm::vec3 along = b.dirToLocal(haftway);
                glm::vec3 go = rot[f] * glm::normalize(wrist[k] - b.rig.bones[f].a);
                go -= along * glm::dot(go, along);
                if (glm::length(go) < 0.1f)
                    break;
                go = glm::normalize(go);
                const glm::mat3 from(fingers[k], thumb[k], glm::cross(fingers[k], thumb[k]));
                const glm::mat3 to(go, along, glm::cross(go, along));
                const glm::mat3 turned = glm::transpose(rot[f]) * to * glm::transpose(from);
                local[h] = glm::mat3_cast(glm::slerp(glm::quat(1.f, 0.f, 0.f, 0.f),
                                                     glm::normalize(glm::quat_cast(turned)), w));
                compose();
                off = gripOf(k, rot, xform) - wristAt(k);
            }
        };
        reach(0, hand, aimed);
        // the haft lies where the right fist really got to
        const glm::vec3 foot = gripOf(0, rot, xform) - aimed * kUpper;
        if (nut) { // the left hand holds it up, palm to the sky, thumb ahead
            reach(1, m_camera.pos + world({ -0.04f, -0.19f, 0.39f }), fwd);
            g.nutPos = gripOf(1, rot, xform);
        } else { // the left takes hold of the haft below the right
            reach(1, foot + aimed * kLower, aimed);
        }
        // held as a pose, so the body's own update composes the same
        b.poseRot = local;
        b.poseActive = true;
        compose();
        b.boneRot = rot;
        b.boneXform = xform;
        m_microSvoPass.setBoneRotations(body, b.boneRot, b.boneXform);
        base = glm::mix(base, foot, w);
        haft = glm::normalize(glm::mix(haft, aimed, w));
        side = glm::normalize(glm::mix(side, glm::cross(aimed, world(grip.lead)), w));
    }
    side = glm::normalize(side - haft * glm::dot(side, haft));
    const glm::mat3 R(side, haft, glm::cross(side, haft));
    m_microSvoPass.setWorldAnimation(index, base - model, R, model, true);
}

void App::playerChopProps(float dt)
{
    GameRuntime& g = m_game;
    const vf::game::ChoppingDef& def = g.data.chopping;
    const std::string* files[] = { &def.round,   &def.roundHalf,   &def.roundHalf,
                                   &def.coconut, &def.coconutHalf, &def.coconutHalf };
    const auto place = [&](int slot, bool shown, glm::vec3 at, const glm::mat3& R) {
        for (size_t i = 0; i < m_microOccluders.size(); ++i) {
            const vf::voxel::MicroOccluder& o = m_microOccluders[i];
            // the box round a model is padded: its true foot is the parking height
            const glm::vec3 base(0.5f * (o.aabbMin.x + o.aabbMax.x), kParkingY,
                                 0.5f * (o.aabbMin.z + o.aabbMax.z));
            if (o.layerFile != *files[slot] || base.x > -40.f ||
                std::abs(base.z - (-49.f + chopSlotZ(slot))) > 1.4f)
                continue;
            m_microSvoPass.setWorldAnimation(i, shown ? at - base : glm::vec3(0.f),
                                             shown ? R : glm::mat3(1.f), base, shown);
        }
    };
    const glm::mat3 I(1.f);
    const auto turnY = [](float a) {
        return glm::mat3(std::cos(a), 0.f, -std::sin(a), 0.f, 1.f, 0.f, std::sin(a), 0.f,
                         std::cos(a));
    };
    const auto turnZ = [](float a) {
        return glm::mat3(std::cos(a), std::sin(a), 0.f, -std::sin(a), std::cos(a), 0.f, 0.f,
                         0.f, 1.f);
    };

    // the round on the block, while there is wood to be had there
    if (g.splitT >= 0.f && (g.splitT += dt) > kImpact + 1.1f)
        g.splitT = -1.f;
    const vf::game::ChopDef& chop = g.data.chop;
    glm::vec3 top(0.f);
    bool atBlock = false;
    if (g.worldReady && !g.reloadPending && chop.enabled && g.state.can(chop.ability))
        for (const vf::game::SpotDef& spot : chop.blocks)
            if (glm::distance(g.player.pos, spot.pos) < 6.f) {
                top = { spot.pos.x, def.blockTop, spot.pos.z };
                atBlock = true;
            }
    const bool split = g.splitT >= kImpact; // the log parts when the axe arrives
    place(0, atBlock && !split && (g.splitT >= 0.f || g.state.wood < chop.need), top, I);
    const float fall = ease((g.splitT - kImpact) / 0.4f);
    for (int k = 0; k < 2; ++k) {
        const float way = k == 0 ? 1.f : -1.f;
        place(1 + k, atBlock && split, top + glm::vec3(way * 0.13f * fall, 0.f, 0.f),
              turnZ(-way * 1.35f * fall) * turnY(k == 0 ? 0.f : 3.14159265f));
    }

    // the coconut in the left hand: whole under the strikes, then one half
    // stays in the palm and the other drops
    const bool held = g.nutT >= 0.25f && g.work > 0.6f;
    place(3, held && g.nutT < kNutSplit, g.nutPos, I);
    const float drop = std::max(0.f, g.nutT - kNutSplit);
    const glm::vec3 right = m_camera.right();
    place(4, held && g.nutT >= kNutSplit, g.nutPos - right * 0.03f, I);
    place(5, held && g.nutT >= kNutSplit && drop < 0.6f,
          g.nutPos + right * (0.05f + 0.35f * drop) - glm::vec3(0.f, 4.9f * drop * drop, 0.f),
          turnZ(-std::min(drop * 6.f, 1.8f)));
}

bool App::playerBreakNut()
{
    GameRuntime& g = m_game;
    bool nut = false, corn = false;
    for (const std::string& id : g.state.inventory)
        if (const vf::game::ItemDef* item = g.data.item(id); item && item->meal)
            (item->cook ? corn : nut) = true;
    const bool atFire = g.data.fire.enabled &&
                        glm::distance(g.player.pos, g.data.fire.pos) <=
                            g.data.fire.radius + 1.2f;
    if (!nut || !g.state.can("pick") || (corn && atFire) || g.player.inWater || g.sitting ||
        g.data.chopping.coconut.empty())
        return false;
    g.nutPitch = m_camera.pitch;
    g.nutT = 0.f;
    spdlog::info("game: breaking a coconut");
    return true;
}

void App::playerNutTick(float dt, GameKeys& keys)
{
    GameRuntime& g = m_game;
    if (g.nutT < 0.f)
        return;
    keys.move = glm::vec2(0.f);
    keys.jump = keys.dig = false;
    const float was = g.nutT;
    g.nutT += dt;
    const auto passed = [&](float at) { return was < at && g.nutT >= at; };
    for (const float blow : { 0.35f, 1.0f }) {
        if (passed(blow))
            g.swing = 0.f;
        if (passed(blow + kImpact))
            g.audio.play(blow < 0.5f ? "step_stone" : "chop");
    }
    if (passed(2.0f)) {
        std::string eaten;
        if (g.state.openMeal(g.data, false, &eaten)) {
            const vf::game::ItemDef* item = g.data.item(eaten);
            g.audio.play("pickup");
            gameMessage(item && !item->eatMessage.empty() ? item->eatMessage : "You eat it.");
            gameSay("eat_" + eaten, 20.f);
            gameSave();
        }
    }
    // the eyes go down to it and come back
    const float down = ease(g.nutT / 0.3f) * (1.f - ease((g.nutT - 2.2f) / 0.4f));
    m_camera.pitch = glm::mix(g.nutPitch, -0.6f, down);
    if (g.nutT >= 2.6f) {
        m_camera.pitch = g.nutPitch;
        g.nutT = -1.f;
    }
}

} // namespace app
} // namespace vf
