// micro_behaviour.cpp - the walk and the graze.
#include "voxel/micro_behaviour.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace vf::voxel {

namespace {

// How long the graze takes to lean down and to straighten up (seconds), and
// how long it stays down before it wanders off again.
constexpr float kGrazeEase = 2.5f;
constexpr float kGrazeHold = 3.0f;

// A deterministic 0..1 value from a seed, so a behaviour is reproducible:
// the same animal grazes at the same moments on every run (a gate that
// measures the motion needs that).
float hash01(float s)
{
    const float x = std::fmod(std::sin(s * 12.9898f) * 43758.5453f, 1.0f);
    return x < 0.f ? x + 1.f : x;
}

// A smooth 0..1 ramp (the Hermite smoothstep). Used to blend the graze in
// and out: a state that snaps on looks like a glitch, a state that eases in
// looks like an animal deciding to stop.
float smoothstep01(float t)
{
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// A rotation about an axis (Rodrigues' formula), written out rather than
// taken from glm: the extension header is not part of the core build, and
// three rotations do not justify a dependency.
glm::mat3 axisRotation(glm::vec3 axis, float angle)
{
    axis = glm::normalize(axis);
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    const float t = 1.f - c;
    const glm::vec3 k = axis;
    return glm::mat3(
        t * k.x * k.x + c,        t * k.x * k.y + s * k.z,  t * k.x * k.z - s * k.y,
        t * k.x * k.y - s * k.z,  t * k.y * k.y + c,        t * k.y * k.z + s * k.x,
        t * k.x * k.z + s * k.y,  t * k.y * k.z - s * k.x,  t * k.z * k.z + c);
}

} // namespace

void MicroBehaviour::reset(glm::vec3 pos, float seedIn)
{
    anchor = pos;
    seed = seedIn;
    state = State::Walk;
    stateT = 0.f;
    gait = 0.f;
    wander = hash01(seedIn) * 6.28f;
    // Start facing a random-ish direction, so two animals do not set off
    // in the same direction.
    heading = hash01(seedIn + 3.7f) * 6.28f;
    offset = glm::vec3(0.f);
    rot = glm::mat3(1.f);
    // A reset RE-ANCHORS the animal and zeroes its offset, so the cached
    // escape direction and the pose it was measured from both describe the
    // old anchor - every staleness test would be comparing against a pose that
    // no longer exists. Drop it and let the next collision ask again.
    scanValid = false;
    scanAge = 1e9f;
    angle = startAngle;
    airTime = 0.f;
    if (kind != Kind::Grazer) {
        heading = 0.f;
        updateAirborne(0.f);
    }
}

bool MicroBehaviour::configure(const std::string& spec)
{
    std::istringstream in(spec);
    std::string word;
    if (!(in >> word))
        return false;
    if (word == "grazer") {
        kind = Kind::Grazer;
        float s = 0.f, r = 0.f, st = 0.f;
        if (in >> s >> r >> st && s >= 0.f && r > 0.f && st > 0.f) {
            speed = s;
            radius = r;
            stride = st;
            followGround = true;
        }
        return true;
    }
    if (word == "scuttle") {
        float s = 0.f, r = 0.f;
        if (!(in >> s >> r) || !(s > 0.f) || !(r > 0.f))
            return false;
        kind = Kind::Grazer;
        speed = s;
        radius = r;
        stride = 0.15f;
        bob = 0.006f;
        sway = 0.05f;
        rigid = true;
        followGround = true;
        return true;
    }
    if (word == "spin") {
        glm::vec3 a(0.f);
        float degrees = 0.f;
        if (!(in >> a.x >> a.y >> a.z >> degrees) || glm::length(a) < 1e-4f)
            return false;
        kind = Kind::Spin;
        spinAxis = glm::normalize(a);
        turnRate = glm::radians(degrees);
        return true;
    }
    if (word == "hinge") {
        glm::vec2 at(0.f);
        float degrees = 0.f, seconds = 0.f;
        std::string name;
        if (!(in >> name >> at.x >> at.y >> degrees))
            return false;
        if (in >> seconds && seconds > 0.f)
            swingSeconds = seconds;
        kind = Kind::Hinge;
        group = name;
        hinge = at;
        openAngle = glm::radians(degrees);
        rigid = true;
        return true;
    }
    if (word == "soar") {
        float r = 0.f, s = 0.f, start = 0.f;
        if (!(in >> r >> s) || !(r > 0.f) || !(s > 0.f))
            return false;
        in >> start;
        kind = Kind::Soar;
        orbit = r;
        speed = s;
        startAngle = glm::radians(start);
        return true;
    }
    return false;
}

void MicroBehaviour::updateAirborne(float dt)
{
    constexpr float kTau = 6.28318531f;
    airTime += dt;
    if (kind == Kind::Hinge) {
        const float step = dt / swingSeconds;
        swing = glm::clamp(swing + (open ? step : -step), 0.f, 1.f);
        offset = glm::vec3(0.f);
        // eased: a heavy leaf starts and stops gently
        rot = axisRotation(glm::vec3(0.f, 1.f, 0.f),
                           openAngle * swing * swing * (3.f - 2.f * swing));
        return;
    }
    if (kind == Kind::Spin) {
        angle = std::fmod(angle + turnRate * dt, kTau);
        offset = glm::vec3(0.f);
        rot = axisRotation(spinAxis, angle);
        return;
    }
    angle = std::fmod(angle + speed / orbit * dt, kTau);
    offset = glm::vec3(orbit * std::cos(angle),
                       0.5f * std::sin(airTime * 0.7f + startAngle),
                       orbit * std::sin(angle));
    // the nose follows the circle; the back leans towards its centre
    heading = std::atan2(-std::sin(angle), std::cos(angle));
    const float bank = std::min(std::atan(speed * speed / (9.8f * orbit)) + 0.12f, 0.6f);
    rot = axisRotation(glm::vec3(0, 1, 0), heading) *
          axisRotation(glm::vec3(0, 0, 1), bank);
}

void MicroBehaviour::startClip(const MicroClip* c)
{
    clip = c;
    clipActive = c != nullptr;
    clipTime = 0.f;
    clipPlaying = c != nullptr;
    bodyOffset = glm::vec3(0.f);
    bodyRot = glm::mat3(1.f);
    clipLocalRot.clear();
    if (c)
        state = (c->clock == ClipClock::Distance) ? State::Walk
                                                  : State::Graze;
}

void MicroBehaviour::advanceClipDistance(float metres)
{
    if (!clip || metres <= 0.f || clip->length <= 0.f)
        return;
    // One clip cycle per `stride` metres. A clip that never authored a stride
    // keeps a sane one so a missing field cannot freeze the phase at 0.
    const float stride = std::max(0.05f, clip->stride);
    clipTime = wrapClipTime(clipTime + (metres / stride) * clip->length,
                            clip->length, clip->loop);
}

void MicroBehaviour::update(float dt)
{
    // A long frame (a reload, a stall) must not teleport the animal: the
    // step is clamped, so a 5 s hitch advances the walk by one frame's
    // worth, not by five seconds'.
    dt = std::min(dt, 0.1f);

    // CLIP MODE: the policy has chosen a clip. The clip owns the BONES (and
    // a cosmetic body pose); this function still owns the LOCOMOTION and the
    // heading, because the collision response steers through those and a clip
    // must never be able to walk an object through a wall.
    const bool clipMode = clip && clipActive;

    // The clip clock. A TIME-clocked clip (graze, look around) advances with
    // the frame. A DISTANCE-clocked one advances in advanceClipDistance()
    // from the step the collision response ACCEPTED, so a blocked step holds
    // mid-stride instead of skating the feet.
    if (clipMode && clipPlaying && clip->clock == ClipClock::Time &&
        clip->length > 0.f)
        clipTime = wrapClipTime(clipTime + dt * clipSpeed, clip->length,
                                clip->loop);

    // FROZEN: skip locomotion, heading wander and the state machine. The
    // clip clock above still advances (the studio owns the phase), so the
    // bones keep animating while the object stays put.
    if (frozen)
        return;
    if (kind != Kind::Grazer) {
        updateAirborne(dt);
        return;
    }

    const float prevHeading = heading;
    stateT += dt;
    wander += dt;

    // The state machine. The durations come from the seed, so two alpacas
    // do not graze in lockstep. A COMMAND overrides it: the animal keeps
    // walking when it is told to, and keeps grazing when it is told to
    // (the AI can say "let the alpaca run" and it runs).
    // In clip mode the clip decides the stance (startClip), and the collision
    // response may park it by setting Graze; the wander's own state machine
    // is off so a walk cycle cannot be interrupted by a graze timer.
    if (clipMode) {
        // (stance is startClip's / the collision response's)
    } else if (command == Command::Walk) {
        state = State::Walk;
    } else if (command == Command::Graze) {
        state = State::Graze;
    } else if (command == Command::Stop) {
        state = State::Graze;
        stateT = 0.f;
    } else if (state == State::Walk) {
        if (stateT > 5.0f + 6.0f * hash01(seed + 1.0f)) {
            state = State::Graze;
            stateT = 0.f;
        }
    } else {
        if (stateT > 3.0f + 5.0f * hash01(seed + 2.0f)) {
            state = State::Walk;
            stateT = 0.f;
        }
    }
    // A distance-clocked clip TRAVELS; a time-clocked one performs in place.
    // Stop and Graze commands still hold it, and a fully-blocked scan parks
    // it (the response sets Graze).
    const bool walking =
        clipMode ? (clip->clock == ClipClock::Distance && clipPlaying &&
                    state == State::Walk && command != Command::Stop &&
                    command != Command::Graze)
                 : (state == State::Walk);

    // The heading: a slow wander, plus a pull back toward the anchor when
    // the animal has strayed too far. Both terms are smooth, so the turn
    // eases rather than snapping.
    const float dist = std::sqrt(offset.x * offset.x + offset.z * offset.z);
    float pull = 0.f;
    if (dist > radius && dist > 1e-4f) {
        // The direction home, as a yaw.
        const float home = std::atan2(-offset.x, -offset.z);
        float d = home - heading;
        while (d > 3.14159265f) d -= 6.28318531f;
        while (d < -3.14159265f) d += 6.28318531f;
        pull = std::clamp(d, -1.2f, 1.2f);
    }
    // A pending target (the collision response) wins over the wander, and
    // the turn is RATE LIMITED: the animal swings its body round instead of
    // snapping, and the wander resumes when it has arrived.
    if (hasHeadingTarget) {
        float d = headingTarget - heading;
        while (d > 3.14159265f) d -= 6.28318531f;
        while (d < -3.14159265f) d += 6.28318531f;
        const float maxTurn = 2.0f * dt;   // rad/s (faster turn, less spinning)
        if (std::abs(d) <= maxTurn) {
            heading = headingTarget;
            hasHeadingTarget = false;
        } else {
            heading += (d > 0.f ? maxTurn : -maxTurn);
        }
    } else {
        heading += (0.45f * std::sin(wander * 0.6f + seed) + 1.1f * pull) * dt;
    }
    if (heading > 3.14159265f) heading -= 6.28318531f;
    if (heading < -3.14159265f) heading += 6.28318531f;

    // Smooth the head turn toward its target so the head eases rather than
    // snapping. When there is no target it eases back to centre.
    {
        float d = headTurn - headTurnCur;
        const float maxH = 3.0f * dt;
        if (std::abs(d) <= maxH)
            headTurnCur = headTurn;
        else
            headTurnCur += (d > 0.f ? maxH : -maxH);
        // Ease the target back to zero when not turning.
        if (!hasHeadingTarget)
            headTurn *= 0.92f;
        // The head does not turn independently of the body: a turning alpaca
        // looks where it is going through its whole body, not by craning its
        // neck, so the head stays aligned with the spine.
        headTurn = 0.f;
        headTurnCur = 0.f;
    }

    // The walk: the offset advances along the heading. The gait phase is
    // driven by the DISTANCE travelled, not by the time, so the feet keep
    // their rhythm when the animal turns or slows. A STOP freezes it (the
    // animal stands, it does not skate).
    if (walking) {
        // A clip carries the speed it was authored for, so playback and
        // travel stay in step; `clipSpeed` is the studio's transport control
        // (a slower playback must also cover less ground).
        const float step = (clipMode ? clip->speed * clipSpeed : speed) * dt;
        offset.x += std::sin(heading) * step;
        offset.z += std::cos(heading) * step;
        if (!clipMode) {
            // Gait advances with DISTANCE (so feet keep rhythm). A turn is also
            // a step: when the animal spins in place the gait must still advance,
            // otherwise the legs freeze and the body slides. Add a contribution
            // proportional to the yaw change, so a turn looks like stepping
            // around rather than pivoting on frozen feet.
            float turnDelta = heading - prevHeading;
            while (turnDelta > 3.14159265f) turnDelta -= 6.28318531f;
            while (turnDelta < -3.14159265f) turnDelta += 6.28318531f;
            const float turnStep = std::abs(turnDelta) * 0.35f; // metres-equivalent
            gait += ((step + turnStep) / std::max(0.05f, stride)) * 6.28318531f;
        }
    }

    // CLIP MODE: the clip supplies the body pose; the procedural sway/bob/
    // graze would be a SECOND, conflicting pose. The locomotion yaw stays the
    // object's own rotation, and the clip's cosmetic body pose composes on
    // top of it through renderRot()/renderOffset().
    if (clipMode) {
        rot = axisRotation(glm::vec3(0, 1, 0), heading);
        return;
    }

    // The graze: a bow that eases in over the first second and out over the
    // last. The blend is the smoothstep, so the animal leans down and
    // straightens up rather than jerking.
    // The graze eases IN and OUT over a couple of seconds each: an animal
    // that snaps its head down reads as a glitch, one that leans down
    // slowly reads as an animal deciding to eat.
    float graze = 0.f;
    if (state == State::Graze) {
        const float inT = smoothstep01(stateT / kGrazeEase);
        const float outT = smoothstep01((kGrazeHold + 5.0f * hash01(seed + 2.0f) -
                                         stateT) / kGrazeEase);
        graze = std::min(inT, outT);
    }

    // The transform. The rotation is a yaw (the heading), a roll (the gait
    // sway) and a pitch (the graze bow), about the object's pivot - the
    // same bottom-centre pivot the placement uses.
    // `this->` is load-bearing: a bare `sway` here names the local being
    // declared, so the initializer read an uninitialised value (gcc's
    // -Wmaybe-uninitialized said so) and the gait roll was garbage instead of
    // the configured peak. Same for `bob`.
    const float sway = walking ? std::sin(gait) * this->sway : 0.f;
    const float bob = walking ? std::sin(gait * 2.f) * this->bob : 0.f;
    const float pitch = graze * grazePitch;

    const glm::mat3 yaw = axisRotation(glm::vec3(0, 1, 0), heading);
    const glm::mat3 roll = axisRotation(glm::vec3(0, 0, 1), sway);
    const glm::mat3 tilt = axisRotation(glm::vec3(1, 0, 0), pitch);
    rot = yaw * roll * tilt;
    // The bob is COSMETIC: it lives in its own field, never in `offset.y`.
    // `offset` is the locomotion channel the App's ground clamp accumulates
    // in, and writing the per-frame bob there used to wipe the clamp's lift
    // every frame - so an animal authored above the terrain stayed floating
    // (the clamp could add at most one frame's 0.03 m before update() reset
    // it). renderOffset() folds the bob back in, so the rendered pose is the
    // same; only the ownership of the y channel changed.
    gaitBob = bob;
}

void MicroBehaviour::pinPose(glm::vec3 offsetIn, float headingDeg,
                              float gaitPhase, float grazeBlend)
{
    state = State::Walk;
    offset = offsetIn;
    heading = glm::radians(headingDeg);
    gait = gaitPhase;
    grazeOverride = glm::clamp(grazeBlend, 0.f, 1.f);
    headTurn = 0.f;
    headTurnCur = 0.f;
    // The same yaw the walk applies; the sway/bob are gait-driven and are
    // deliberately left out - a pinned pose must be exactly reproducible.
    rot = axisRotation(glm::vec3(0, 1, 0), heading);
    animateBones();
}

void MicroBehaviour::animateBones()
{
    if (rig.bones.empty())
        return;

    // A FLYER beats its wings in bursts and glides between them.
    if (kind == Kind::Soar) {
        const float t = std::fmod(airTime + startAngle, 6.0f);
        const float burst = smoothstep01(t / 0.3f) * smoothstep01((2.4f - t) / 0.5f);
        const float beat = 0.08f + 0.5f * burst * std::sin(t * 6.28318531f * 2.2f);
        std::vector<glm::mat3> localRot(rig.bones.size(), glm::mat3(1.f));
        for (size_t i = 0; i < rig.bones.size(); ++i) {
            const MicroBone& b = rig.bones[i];
            if (b.role == BoneRole::Wing)
                localRot[i] = axisRotation(glm::vec3(0, 0, 1),
                                           b.b.x < b.a.x ? -beat : beat);
        }
        composeBones(localRot);
        return;
    }

    // CLIP MODE: sample the clip into local rotations and compose. The sample
    // also yields the cosmetic body pose, which lives on bodyOffset/bodyRot -
    // NOT on the locomotion offset/heading (see the fields' comment).
    if (clip && clipActive) {
        const size_t n = rig.bones.size();
        if (clipLocalRot.size() != n)
            clipLocalRot.assign(n, glm::mat3(1.f));
        float bodyHdg = 0.f;
        clip->sample(clipTime, rig, clipLocalRot, bodyOffset, bodyHdg);
        bodyRot = axisRotation(glm::vec3(0, 1, 0), glm::radians(bodyHdg));
        composeBones(clipLocalRot);
        return;
    }

    // No clip: drop a stale cosmetic pose, or a clip switched off would keep
    // the last body transform applied forever.
    bodyOffset = glm::vec3(0.f);
    bodyRot = glm::mat3(1.f);

    // STATIC POSE: wire the (previously dead) pose path.
    if (poseActive && !poseRot.empty()) {
        std::vector<glm::mat3> localRot = poseRot;
        if (localRot.size() != rig.bones.size())
            localRot.resize(rig.bones.size(), glm::mat3(1.f));
        composeBones(localRot);
        return;
    }

    // The GAIT, driven by the rig's roles.
    //
    // The legs swing about their joints, in DIAGONAL pairs (a walk, not a
    // trot): the pairs come from the rig's own leg order, which the
    // derivation sorted along the spine, so the front-left swings with the
    // back-right. The head nods with the stride and dips further when the
    // animal grazes; the tail sways.
    const size_t n = rig.bones.size();
    if (boneRot.size() != n) {
        boneRot.assign(n, glm::mat3(1.f));
        boneXform.assign(n, glm::vec3(0.f));
        boneJoint.resize(n);
        for (size_t i = 0; i < n; ++i)
            boneJoint[i] = rig.bones[i].a;
    }
    // The frame: up and forward come from the derivation, and the side axis
    // (across the body) is their cross product.
    const glm::vec3 up = rig.up;
    glm::vec3 fwd = rig.forward;
    glm::vec3 side = glm::cross(up, fwd);
    if (glm::length(side) < 1e-5f)
        side = glm::vec3(1.f, 0.f, 0.f);
    side = glm::normalize(side);
    fwd = glm::normalize(glm::cross(side, up));

    // The legs, sorted along the spine, so the pairs are diagonal.
    std::vector<size_t> legs;
    for (size_t i = 0; i < n; ++i)
        if (rig.bones[i].role == BoneRole::Leg)
            legs.push_back(i);
    std::sort(legs.begin(), legs.end(), [&](size_t a, size_t b) {
        const float fa = glm::dot(rig.bones[a].a, fwd);
        const float fb = glm::dot(rig.bones[b].a, fwd);
        if (std::abs(fa - fb) > 1e-3f)
            return fa > fb; // the front legs first
        return glm::dot(rig.bones[a].a, side) > glm::dot(rig.bones[b].a, side);
    });

    // How many links the front extension is made of (Neck links + the Head
    // tip). The bend is spread over them, so a three-link neck curves instead
    // of hinging at the shoulder; a rig with one Head bone divides by one and
    // behaves exactly as before.
    int neckLinks = 0;
    for (size_t i = 0; i < n; ++i)
        if (rig.bones[i].role == BoneRole::Neck ||
            rig.bones[i].role == BoneRole::Head)
            ++neckLinks;
    const float stride = gait;
    // How far down the animal is leaning (0 = standing, 1 = fully bowed).
    // A pinned pose overrides it, so a screenshot of the graze is exact.
    const float grazeBlend =
        (grazeOverride >= 0.f)
            ? grazeOverride
            : ((state == State::Graze)
                   ? std::min(smoothstep01(stateT / kGrazeEase),
                              smoothstep01((kGrazeHold +
                                            5.0f * hash01(seed + 2.0f) -
                                            stateT) /
                                           kGrazeEase))
                   : 0.f);
    // The head/neck chain's TOTAL tip angle. The links share it, so the neck
    // curves; see the Neck/Head case below.
    const float headTotal = grazeBlend * 1.60f; // no walk nod: a real walk
                                               // keeps the head steady; only
                                               // the graze bows it down. 1.6 rad
                                               // reaches the ground (3 links
                                               // x ~30 deg each)
    std::vector<glm::mat3> localRot(n, glm::mat3(1.f));
    for (size_t i = 0; i < n; ++i) {
        const MicroBone& b = rig.bones[i];
        float angle = 0.f;
        glm::vec3 axis = side;
        bool isNeckHead = false;
        switch (b.role) {
        case BoneRole::Leg: {
            // Lateral sequence (alpaca gait): same-side limbs swing together,
            // not diagonal pairs (a trot). Alpacas are camelids and use a
            // lateral sequence walk (Pfau et al. 2011): left-hind, left-front,
            // right-hind, right-front, with the hind leg leading the front on
            // each side. Pairing same-side legs (ranks 0&2, 1&3) instead of
            // diagonal ones gives that lateral coupling.
            size_t rank = 0;
            for (size_t k = 0; k < legs.size(); ++k)
                if (legs[k] == i)
                    rank = k;
            const bool phase0 = (rank % 2 == 0);
            const float ph = phase0 ? 0.f : 3.14159265f;
            // The swing is about the leg's own axis across the body.
            angle = std::sin(stride + ph) * 0.22f;
            // TURNING: when the animal swings round toward a target, the legs
            // on the inside of the turn shorten their step and the outside
            // legs lengthen, so the hooves plant and push off instead of
            // pivoting in place (which reads as sliding feet).
            if (hasHeadingTarget) {
                float td = headingTarget - heading;
                while (td > 3.14159265f) td -= 6.28318531f;
                while (td < -3.14159265f) td += 6.28318531f;
                const float sideSign = (glm::dot(rig.bones[i].a, side) >
                                        glm::dot(rig.center, side))
                                           ? 1.f
                                           : -1.f;
                angle += td * 0.15f * sideSign;
            }
            // A grazing animal STANDS on four feet.
            angle *= (1.f - grazeBlend);
            break;
        }
        case BoneRole::Spine: {
            // The BOW. The spine's segment starts at the body's BACK, so a
            // pitch about it drops the FRONT - the animal leans over its
            // front legs to reach the grass, the way a grazing quadruped
            // does. Without it the head can only dip by the length of its
            // neck (0.32 m on the alpaca), which is nowhere near the ground.
            // The body stays LEVEL while grazing: a spine bow tips the body and
            // lifts the back feet off the ground (rigid legs cannot extend), so
            // the animal would no longer stand on four feet. The head reaches
            // down through the neck instead.
            angle = grazeBlend * 0.15f;
            axis = side;
            break;
        }
        case BoneRole::Neck:
        case BoneRole::Head: {
            // The neck reaches down and forward, on top of the bow. The angle
            // is SHARED by the chain's links (the tip's total is their sum),
            // so the bend is a curve along the neck, not a hinge at its base.
            // The head also TURNS (a yaw relative to the body) so it can look
            // where the animal is going - shared across the links like the
            // pitch, so the neck curves rather than kinking.
            angle = headTotal / float(std::max(1, neckLinks));
            axis = side;
            isNeckHead = true;
            break;
        }
        case BoneRole::Tail: {
            angle = 0.22f * std::sin(stride + 1.1f);
            axis = up;
            break;
        }
        default:
            angle = 0.f;
            break;
        }
        boneJoint[i] = b.a;
        // The LOCAL transform: a rotation about the bone's own joint, in the
        // rest frame.
        const glm::mat3 R = isNeckHead
            ? axisRotation(side, angle) *
              axisRotation(up, headTurnCur / float(std::max(1, neckLinks)))
            : axisRotation(axis, angle);
        localRot[i] = R;
    }
    composeBones(localRot);
}

glm::vec3 MicroBehaviour::toLocal(glm::vec3 p) const
{
    // The inverse of the animated transform: the offset comes off first,
    // then the rotation about the pivot.
    p -= renderOffset();
    return pivot + glm::transpose(renderRot()) * (p - pivot);
}

glm::vec3 MicroBehaviour::dirToLocal(glm::vec3 d) const
{
    return glm::transpose(renderRot()) * d;
}

void MicroBehaviour::composeBones(const std::vector<glm::mat3>& localRot)
{
    const size_t n = rig.bones.size();
    if (boneJoint.size() != n) {
        boneJoint.resize(n);
        for (size_t i = 0; i < n; ++i)
            boneJoint[i] = rig.bones[i].a;
    }
    // The chain rule itself lives in micro_rig (composeBoneChain) so the app
    // and the offline proof tool cannot diverge: a bone's transform is its
    // parent's composed with its own.
    composeBoneChain(rig, localRot, boneRot, boneXform);
}

glm::vec3 MicroBehaviour::toWorld(glm::vec3 p) const
{
    // The forward transform: the rotation about the pivot first, then the
    // offset.
    p = pivot + renderRot() * (p - pivot);
    return p + renderOffset();
}

} // namespace vf::voxel
