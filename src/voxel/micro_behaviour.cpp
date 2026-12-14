// micro_behaviour.cpp - the walk and the graze.
#include "voxel/micro_behaviour.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <functional>
#include <cmath>
#include <sstream>

namespace vf::voxel {

namespace {

// How long the graze takes to lean down and to straighten up (seconds).
constexpr float kGrazeEase = 2.5f;
// The state machine's durations. A grazer holds its head down for a good
// stretch (12-20 s) and walks 5-11 s between grazes: the old 3-8 s graze
// read as restless and hid the bow almost as soon as it began. ONE source for
// the timer and the bow blend (see grazeBlend), so the neck cannot start
// coming up while the state still says Graze.
constexpr float kGrazeMin = 12.0f, kGrazeVar = 8.0f;
constexpr float kWalkMin = 5.0f, kWalkVar = 6.0f;
// The lateral-sequence walk: the fraction of the cycle each hoof is on the
// ground. A walk, not a trot - camelids keep three feet down most of the
// time. The swing is the remaining 36 %.
constexpr float kWalkDuty = 0.64f;
// The embedded-recovery pace (m/s): a brisk step out of the obstacle, not a
// teleport, so the motion reads as the animal walking clear.
constexpr float kEscapeSpeed = 1.4f;
// The share of a leg's length the foot placement may use: a leg at its very
// full stretch has no give, and the solver's acos is all rounding there.
constexpr float kReach = 0.995f;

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
    homeOffset = glm::vec3(0.f);
    rot = glm::mat3(1.f);
    // A reset RE-ANCHORS the animal and zeroes its offset, so the cached
    // escape direction and the pose it was measured from both describe the
    // old anchor - every staleness test would be comparing against a pose that
    // no longer exists. Drop it and let the next collision ask again.
    scanValid = false;
    scanAge = 1e9f;
    escapeValid = false;
    turnLean = 0.f;
    slopePitch = slopeRoll = slopePitchTarget = slopeRollTarget = 0.f;
    yawVel = 0.f;
    pivoting = false;
    setOff = 1.f;
    yawTotal = 0.f;
    watching = false;
    watchBlend = 0.f;
    fleeLeft = 0.f;
    approaching = false;
    interestLeft = 0.f;
    boredLeft = 0.f;
    talkLeft = 0.f;
    talkTo = glm::vec2(0.f);
    clipReleased = false;
    legMotion = 0.f;
    grazeShuffle = 0.f;
    trot = 0.f;
    flockView = FlockView();
    footLock = true;
    clockIdle = 1.f;
    for (Foot& f : feet)
        f = Foot();
    footGait = 0.f;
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
        // the optional words after the numbers
        in.clear();
        std::string opt;
        while (in >> opt) {
            if (opt == "flock")
                in >> flock;
            else if (opt == "curious")
                curious = true;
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
        sideways = true;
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
    if (word == "swim") {
        // swim RADIUS SPEED [START_DEG [BOB_M]]: a fish on a circle about its place, rising and
        // sinking a little, its whole body beating from side to side. It moves as one piece.
        float r = 0.f, s = 0.f, start = 0.f, bob = 0.35f;
        if (!(in >> r >> s) || !(r > 0.f) || !(s > 0.f))
            return false;
        in >> start;
        in >> bob;
        float w = 0.17f; // a small fish; a shark beats less, a ray hardly at all
        wag = (in >> w) ? std::max(0.f, w) : 0.17f;
        kind = Kind::Swim;
        orbit = r;
        speed = s;
        bobAmp = std::max(0.f, bob);
        startAngle = glm::radians(start);
        rigid = true;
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
    if (kind == Kind::Swim) {
        angle = std::fmod(angle + speed / orbit * dt, kTau);
        // the beat quickens with the pace; each fish has its own phase, and a big
        // swimmer (a small wag) beats more slowly
        const float rate = (4.5f + 2.2f * speed) * (wag < 0.1f ? 0.45f : 1.f);
        const float beat = std::sin(airTime * rate + startAngle * 3.f);
        offset = glm::vec3(orbit * std::cos(angle),
                           bobAmp * std::sin(airTime * 0.45f + startAngle * 1.7f),
                           orbit * std::sin(angle));
        heading = std::atan2(-std::sin(angle), std::cos(angle)) + wag * beat;
        // the nose goes where the fish goes: up while it rises, down while it sinks
        const float climb = bobAmp * 0.45f * std::cos(airTime * 0.45f + startAngle * 1.7f);
        rot = axisRotation(glm::vec3(0, 1, 0), heading) *
              axisRotation(glm::vec3(0, 0, 1), 0.06f * std::sin(airTime * 0.9f + startAngle)) *
              axisRotation(glm::vec3(1, 0, 0), -std::atan2(climb, speed) + 0.3f * wag * beat);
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

float MicroBehaviour::walkSeconds() const
{
    return kWalkMin + kWalkVar * hash01(seed + 1.0f);
}

float MicroBehaviour::grazeSeconds() const
{
    return kGrazeMin + kGrazeVar * hash01(seed + 2.0f);
}

float MicroBehaviour::grazeBlend() const
{
    if (grazeOverride >= 0.f)
        return std::clamp(grazeOverride, 0.f, 1.f);
    if (state != State::Graze)
        return 0.f;
    // A COMMAND is a hold, not a timer: an animal told to graze keeps its
    // head down, and `Command::Stop` resets stateT every frame so it stands.
    if (command == Command::Graze)
        return 1.f;
    if (command == Command::Stop)
        return 0.f;
    return std::min(smoothstep01(stateT / kGrazeEase),
                    smoothstep01((grazeSeconds() - stateT) / kGrazeEase)) *
           (1.f - smoothstep01(watchBlend));
}

void MicroBehaviour::notice(glm::vec2 to, bool running)
{
    constexpr float kNear = 2.2f, kRunsAt = 4.0f; // metres
    constexpr float kSeesFrom = 7.0f, kStopsAt = 1.5f; // a curious one
    watching = false;
    approaching = false;
    if (kind != Kind::Grazer || command != Command::Auto || frozen || (clip && clipActive))
        return;
    const float distance = glm::length(to);
    if (distance < 1e-3f)
        return;
    const float towards = std::atan2(to.x, to.y);
    if (running && distance <= kRunsAt) {
        fleeLeft = 3.0f;
        fleeYaw = std::remainder(towards + 3.14159265f, 6.28318531f);
        interestLeft = 0.f;
        boredLeft = 25.f; // a fright cures curiosity for a while
        return;
    }
    if (curious && !running && fleeLeft <= 0.f && distance < kSeesFrom) {
        if (interestLeft <= 0.f && boredLeft <= 0.f)
            interestLeft = 9.f + 5.f * hash01(seed + 7.f);
        if (interestLeft > 0.f) {
            if (distance > kStopsAt) {
                approaching = true;
                approachYaw = towards;
            } else {
                watching = true;
                watchYaw = towards;
            }
            return;
        }
    }
    if (distance < kNear) {
        watching = true;
        watchYaw = towards;
    }
}

void MicroBehaviour::converse(glm::vec2 to, float seconds)
{
    // A conversation hold, refreshed by the game while a dialogue plays. It
    // deliberately bypasses the `curious`/command/clip guards in notice():
    // a seated actor turns to the person talking to it, and a wandering one
    // stops where it is instead of strolling out of the conversation.
    if (glm::length(to) < 1e-4f)
        return;
    talkTo = to;
    talkLeft = std::max(talkLeft, seconds);
}

void MicroBehaviour::flockWith(const FlockView& v)
{
    flockView = v;
    if (kind != Kind::Grazer || command != Command::Auto || frozen || (clip && clipActive))
        return;
    // Fear spreads: a sheep does not wait to see what frightened the others.
    // Each runs its own way, roughly with them.
    if (v.mateFleeing && fleeLeft <= 0.f) {
        fleeLeft = 2.5f + 0.8f * hash01(seed + 5.f);
        fleeYaw = std::remainder(v.mateFleeYaw + 0.5f * (hash01(seed + 6.f) - 0.5f),
                                 6.28318531f);
        boredLeft = std::max(boredLeft, 20.f);
        interestLeft = 0.f;
    }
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
    // A ONE-SHOT clip (the stand-up) ENDS at its length. `clipMode` was
    // captured above, so the pose the clip yields this frame is still used
    // and the hand-over happens at the end of update().
    const bool clipFinishes =
        clipMode && clipPlaying && clip->clock == ClipClock::Time &&
        !clip->loop && clip->length > 0.f && clipTime >= clip->length - 1e-4f;

    // FROZEN: skip locomotion, heading wander and the state machine. The
    // clip clock above still advances (the studio owns the phase), so the
    // bones keep animating while the object stays put.
    if (frozen)
        return;
    if (kind != Kind::Grazer) {
        updateAirborne(dt);
        return;
    }

    // EMBEDDED RECOVERY: the App's geometry oracle found the nearest free
    // pose for a walker whose own footprint is inside solid geometry. Walk
    // there with the gait running - a slide would read as a glitch - and let
    // the App keep its obstacle probe suppressed until the footprint clears.
    // The ground clamp still runs afterwards, and `heading`/`rot` stay one
    // consistent pose, so the animal faces where it is stepping out.
    if (escapeValid) {
        glm::vec3 d = escapeTarget - offset;
        d.y = 0.f;
        const float dist = glm::length(d);
        if (dist < 0.02f) {
            // The walk-out is complete. RE-HOME on the spot it reached: the
            // authored home can be inside the shape that trapped it (the isle
            // goat's is inside the barn tree), and the wander's pull would
            // otherwise drag it straight back in. Only the HOME moves -
            // `offset` is the world transform, so resetting it would teleport
            // the animal back to the authored placement.
            homeOffset = offset;
            escapeValid = false;
        } else {
            const glm::vec3 dir = d / dist;
            const float out = std::min(dist, kEscapeSpeed * dt);
            offset.x += dir.x * out;
            offset.z += dir.z * out;
            heading = std::atan2(dir.x, dir.z);
            gait += (out / std::max(0.05f, stride)) * 6.28318531f;
            rot = axisRotation(glm::vec3(0, 1, 0), heading + (sideways ? 1.5707963f : 0.f));
            bodyOffset = glm::vec3(0.f);
            bodyRot = glm::mat3(1.f);
            gaitBob = std::sin(gait * 2.f) * bob;
            turnLean = 0.f;
            state = State::Walk;
            stateT = 0.f;
            return;
        }
    }

    const float prevHeading = heading;
    const float gaitBefore = gait;
    stateT += dt;
    wander += dt;
    interestLeft = std::max(0.f, interestLeft - dt);
    if (interestLeft <= 0.f && !approaching)
        boredLeft = std::max(0.f, boredLeft - dt);
    if (interestLeft > 0.f && interestLeft - dt <= 0.f)
        boredLeft = 30.f + 20.f * hash01(seed + 8.f);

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
    } else if (fleeLeft > 0.f) {
        fleeLeft = std::max(0.f, fleeLeft - dt);
        state = State::Walk;
        stateT = 0.f;
        // away from him, unless it is already turning round something in the way
        if (!hasHeadingTarget) {
            headingTarget = fleeYaw;
            hasHeadingTarget = std::abs(std::remainder(fleeYaw - heading, 6.28318531f)) > 0.1f;
        }
    } else if (approaching) {
        // over to him at an easy walk, the head already turned his way
        state = State::Walk;
        stateT = 0.f;
        if (!hasHeadingTarget || std::abs(std::remainder(approachYaw - headingTarget, 6.28318531f)) > 0.3f) {
            headingTarget = approachYaw;
            hasHeadingTarget = std::abs(std::remainder(approachYaw - heading, 6.28318531f)) > 0.1f;
        }
    } else if (watching) {
        if (state != State::Graze) {
            state = State::Graze;
            stateT = 0.f;
        }
        // the head alone looks as far as it reaches; further round, the body helps
        if (!hasHeadingTarget && std::abs(std::remainder(watchYaw - heading, 6.28318531f)) > 0.9f) {
            headingTarget = watchYaw;
            hasHeadingTarget = true;
        }
    } else if (state == State::Walk) {
        // a flock animal left behind keeps walking until it has caught up
        const bool behind = flockView.mates > 0 && glm::length(flockView.toCentre) > 3.5f;
        if (stateT > walkSeconds() && !(behind && stateT < 2.5f * walkSeconds())) {
            state = State::Graze;
            stateT = 0.f;
        }
    } else {
        // Sheep move off together: one that has eaten a while gets up and
        // follows when a mate walks away.
        const bool follow = flockView.mateWalking && stateT > 0.35f * grazeSeconds() &&
                            glm::length(flockView.toCentre) > 1.8f;
        if (stateT > grazeSeconds() || follow) {
            state = State::Walk;
            stateT = 0.f;
        }
    }

    // A CONVERSATION: while it lasts the object stands still and turns to
    // the speaker. It runs after the state machine and after notice() (the
    // App calls that first this frame), so it wins over both, and it applies
    // in clip mode too - a seated actor turns where it sits instead of
    // ignoring the person talking to it.
    const bool talking = talkLeft > 0.f;
    if (talking) {
        talkLeft = std::max(0.f, talkLeft - dt);
        watching = true;
        approaching = false;
        watchYaw = std::atan2(talkTo.x, talkTo.y);
        if (!clipMode && state != State::Graze) {
            state = State::Graze;
            stateT = 0.f;
        }
        headingTarget = watchYaw;
        hasHeadingTarget =
            std::abs(std::remainder(watchYaw - heading, 6.28318531f)) > 0.1f;
    }
    watchBlend += std::clamp((watching && fleeLeft <= 0.f ? 1.f : 0.f) - watchBlend,
                             -1.2f * dt, 1.2f * dt);

    // A distance-clocked clip TRAVELS; a time-clocked one performs in place.
    // Stop and Graze commands still hold it, and a fully-blocked scan parks
    // it (the response sets Graze).
    const bool walking =
        clipMode ? (clip->clock == ClipClock::Distance && clipPlaying &&
                    state == State::Walk && command != Command::Stop &&
                    command != Command::Graze)
                 : (state == State::Walk);
    // A seated performance clip (bench/sit at the fire): she sits still.
    // The heading wander + home pull below must not swing her body while
    // the clip owns the pose; the head stays free via converse/look.
    const bool seatedClip = clipMode && clip->clock == ClipClock::Time &&
                            (clip->name == "bench" || clip->name == "sit");

    // The heading: a slow wander, plus a pull back toward the HOME when the
    // animal has strayed too far. The home starts at the authored placement
    // and follows an embedded recovery, so the pull cannot drag an animal
    // back into the trunk it walked out of. Both terms are smooth, so the
    // turn eases rather than snapping.
    const glm::vec3 toHome = homeOffset - offset;
    const float dist = std::sqrt(toHome.x * toHome.x + toHome.z * toHome.z);
    // A yaw error towards a direction (x, z), clamped.
    const auto pullTowards = [&](glm::vec2 v) {
        return std::clamp(std::remainder(std::atan2(v.x, v.y) - heading, 6.28318531f), -1.2f, 1.2f);
    };
    float pull = 0.f;
    if (flockView.mates > 0) {
        // A flock animal circles the others, not its own spot; the home only
        // keeps the whole flock from drifting off (a much longer leash).
        const float apart = glm::length(flockView.toCentre);
        const float keep = 1.2f + 0.6f * float(flockView.mates);
        if (apart > keep)
            pull = pullTowards(flockView.toCentre) * smoothstep01((apart - keep) / 2.f);
        if (dist > 2.5f * radius)
            pull = pullTowards(glm::vec2(toHome.x, toHome.z));
        // room: it does not walk into a mate's flank
        if (flockView.nearest < 1.0f && glm::length(flockView.toNearest) > 1e-4f)
            pull += pullTowards(-flockView.toNearest) * (1.f - flockView.nearest);
    } else if (dist > radius && dist > 1e-4f) {
        // The direction home, as a yaw.
        pull = pullTowards(glm::vec2(toHome.x, toHome.z));
    }
    // A pending target (the collision response) wins over the wander, and
    // the turn is RATE LIMITED: the animal swings its body round instead of
    // snapping, and the wander resumes when it has arrived.
    //
    // The yaw RATE is what is eased, not the heading: it follows the wanted rate
    // with a limited acceleration, and the wanted rate towards a target is
    // proportional to the angle left, so the body speeds up into the turn and
    // slows into its end. A sheep turns about 60 degrees a second, not 115 as
    // the old fixed rate said, and a small crab twice as fast.
    const float hurry = fleeLeft > 0.f ? 2.5f : 1.f; // startled: quicker in everything
    // Two legs turn far quicker than four: a person faces about in a second
    // and a half, a sheep takes its time.
    // (only a turn towards something: idle weaving stays unhurried, or the
    // planted feet slide)
    const bool upright = !rigid && rig.legCount == 2;
    const bool brisk = upright && hasHeadingTarget;
    const float maxTurn = (rigid ? 2.6f : brisk ? 2.3f : 1.05f) * hurry;  // rad/s
    const float turnAccel = (rigid ? 10.f : brisk ? 6.f : 3.2f) * hurry; // rad/s^2
    float remaining = 0.f; // the angle left to a target, signed
    float wantRate = 0.f;
    if (hasHeadingTarget) {
        remaining = headingTarget - heading;
        while (remaining > 3.14159265f) remaining -= 6.28318531f;
        while (remaining < -3.14159265f) remaining += 6.28318531f;
        wantRate = glm::clamp(remaining * 2.2f, -maxTurn, maxTurn);
        if (upright) // quick through the middle, settling softly without overshoot
            wantRate = std::copysign(std::min({ maxTurn, 5.f * std::abs(remaining),
                                                std::sqrt(9.f * std::abs(remaining)) }),
                                     remaining);
    } else {
        // The wander bends the path in curves of a few metres (the rate is
        // the speed over the radius): 0.45 rad/s at a sheep's 0.18 m/s was a
        // circle 0.4 m across, the body swinging 40 degrees under each
        // planted foot. A pull home or to the flock may bend it more.
        const float pace = speed * (fleeLeft > 0.f ? 5.f : 1.f);
        const float curve = std::min(0.45f, pace / 2.5f);
        wantRate = curve * std::sin(wander * 0.6f + seed) +
                   glm::clamp(1.1f * pull, -pace / 0.8f, pace / 0.8f);
        // Grazing it stands, its head down, and only now and then turns a
        // little to the next tuft; the walk's wander kept it swinging round,
        // and its legs stepping, the whole time it ate.
        if (state == State::Graze)
            wantRate *= 0.2f;
        if (seatedClip)
            wantRate = 0.f;
    }
    // no faster than the body can turn: the wander and the pulls asked up to
    // 1.8 rad/s, a spin no sheep makes and no planted foot can follow
    wantRate = glm::clamp(wantRate, -maxTurn, maxTurn);
    const float maxDv = turnAccel * dt;
    yawVel += glm::clamp(wantRate - yawVel, -maxDv, maxDv);
    heading += yawVel * dt;
    if (hasHeadingTarget && std::abs(remaining - yawVel * dt) < 0.03f &&
        std::abs(yawVel) < 0.2f) {
        heading = headingTarget; // arrived
        hasHeadingTarget = false;
    }
    if (heading > 3.14159265f) heading -= 6.28318531f;
    if (heading < -3.14159265f) heading += 6.28318531f;

    // The yaw rate this frame, and the body's lean into it. A yaw-only turn
    // reads as a spin about a vertical pole; a small bank makes the animal
    // CORNER, and the lean eases back out when the turn ends.
    float yawDelta = heading - prevHeading;
    while (yawDelta > 3.14159265f) yawDelta -= 6.28318531f;
    while (yawDelta < -3.14159265f) yawDelta += 6.28318531f;
    yawTotal += yawDelta;
    const float turnRate = yawDelta / std::max(dt, 1e-4f);
    const float turning = smoothstep01((std::abs(turnRate) - 0.02f) / 0.10f);
    turnStep += std::clamp(turning - turnStep, -2.5f * dt, 2.5f * dt);
    trot += std::clamp((fleeLeft > 0.f ? 1.f : 0.f) - trot, -2.0f * dt, 3.0f * dt);
    legMotion += std::clamp((walking ? 1.f : 0.f) - legMotion, -4.f * dt, 4.f * dt);
    // A grazer does not stand on one spot for its whole meal: every few
    // seconds it shuffles a step or two on to fresh grass, head still down.
    {
        const bool eating = !clipMode && state == State::Graze && command == Command::Auto &&
                            !watching && fleeLeft <= 0.f && grazeBlend() > 0.7f;
        const float t = std::fmod(stateT + seed * 5.3f, 6.5f);
        const float want = (eating && t > 4.6f && t < 6.0f) ? 1.f : 0.f;
        grazeShuffle += std::clamp(want - grazeShuffle, -3.f * dt, 3.f * dt);
    }
    // How much of its walking speed the animal keeps: it turns first and walks
    // after - the further round it still has to go, the less it advances, until
    // it all but pivots on the spot (with its feet stepping, see below). A
    // gentle wander curve costs only a little speed.
    float moveFrac = 1.f;
    if (hasHeadingTarget && upright) // a person walks on through a bend
        moveFrac = 1.f - 0.9f * smoothstep01((std::abs(remaining) - 0.5f) / 1.1f);
    else if (hasHeadingTarget)
        moveFrac = 1.f - 0.92f * smoothstep01((std::abs(remaining) - 0.2f) / 0.8f);
    else
        moveFrac = 1.f - 0.5f * std::min(1.f, std::abs(yawVel) / 0.6f);
    // What lies behind is not walked to in an arc: stop, step round, set off.
    const float toGo = upright && hasHeadingTarget ? std::abs(remaining) : 0.f;
    pivoting = upright && (pivoting ? toGo > 0.3f : toGo > 1.3f);
    setOff = pivoting ? 0.f : std::min(1.f, setOff + 4.f * dt);
    if (upright)
        moveFrac *= setOff;
    // A body banks into a corner it is walking through, not into a turn on the spot.
    const float leanTarget =
        glm::clamp(-turnRate * 0.12f * std::max(moveFrac, 0.25f), -0.12f, 0.12f);
    turnLean += (leanTarget - turnLean) * std::min(1.f, dt * 7.f);

    // Smooth the head turn toward its target so the head eases rather than
    // snapping. The head LEADS a turn - it looks where the body is about to
    // go - so a turning animal reads as deciding, not pivoting.
    {
        // A glance at a near speaker (App-fed lookEye) wins over the
        // lead-the-turn default while he is within reach of the neck.
        float glance = 0.f;
        bool glancing = false;
        if (hasLook) {
            const glm::vec3 hw = pivot + offset + glm::vec3(0.f, 1.5f, 0.f);
            glance = std::remainder(std::atan2(lookEye.x - hw.x, lookEye.z - hw.z) -
                                        heading,
                                    6.28318531f);
            glancing = std::abs(glance) < 1.2f;
        }
        if (glancing) {
            headTurn = glm::clamp(glance, -0.7f, 0.7f);
        } else if (hasHeadingTarget) {
            float d = headingTarget - heading;
            while (d > 3.14159265f) d -= 6.28318531f;
            while (d < -3.14159265f) d += 6.28318531f;
            headTurn = glm::clamp(d, -0.6f, 0.6f);
        } else if (watching) {
            headTurn = glm::clamp(std::remainder(watchYaw - heading, 6.28318531f), -0.9f, 0.9f);
        } else {
            headTurn = glm::clamp(turnRate * 0.45f, -0.4f, 0.4f);
        }
        float d = headTurn - headTurnCur;
        const float maxH = 3.0f * dt;
        if (std::abs(d) <= maxH)
            headTurnCur = headTurn;
        else
            headTurnCur += (d > 0.f ? maxH : -maxH);
    }

    // The walk: the offset advances along the heading. The gait phase is
    // driven by the DISTANCE the feet travel, not by the time, so the feet keep
    // their rhythm when the animal turns or slows. A STOP freezes it (the
    // animal stands, it does not skate).
    float travelled = 0.f; // m the body went this frame
    if (walking) {
        // A clip carries the speed it was authored for, so playback and
        // travel stay in step; `clipSpeed` is the studio's transport control
        // (a slower playback must also cover less ground).
        const float step = (clipMode ? clip->speed * clipSpeed : speed * (fleeLeft > 0.f ? 5.f : approaching ? 1.6f : 1.f)) *
                           dt * moveFrac *
                           // a crab goes in dashes and stops between them
                           (sideways ? std::max(0.f, 2.6f * std::sin(wander * 2.3f + seed)) : 1.f);
        offset.x += std::sin(heading) * step;
        offset.z += std::cos(heading) * step;
        travelled = step;
    } else if (grazeShuffle > 0.f) {
        // the shuffle: slow, and the legs step with it (legIK)
        const float step = 0.35f * speed * grazeShuffle * dt;
        offset.x += std::sin(heading) * step;
        offset.z += std::cos(heading) * step;
        travelled = step;
    }
    if (!clipMode) {
        // ONE clock for walking and turning: the feet's mean way is the body's
        // step and the turn about the middle together (not the two counted
        // one after the other, which stepped a sheep on a gentle curve twice as
        // fast as it walked). On the spot a turn takes short, quick steps; the
        // more of the way is walking, the nearer the stride is to the walk's.
        const float turned = std::abs(yawDelta) * footArm;
        const float way = std::sqrt(travelled * travelled + turned * turned);
        if (way > 0.f) {
            const float walkShare = travelled / way;
            const float strideEff = glm::mix(0.35f * stride, strideNow(), walkShare);
            float cycles = way / std::max(0.05f, strideEff);
            // a person coming round steps often enough to keep their feet
            // under them, however little ground the turn itself covers
            if (upright)
                cycles = std::max(cycles, std::abs(yawDelta) / 1.3f);
            gait += cycles * 6.28318531f;
        }
    }
    clockIdle += std::clamp((gait - gaitBefore > 1e-4f ? 0.f : 1.f) - clockIdle, -8.f * dt, 3.f * dt);

    // CLIP MODE: the clip supplies the body pose; the procedural sway/bob/
    // graze would be a SECOND, conflicting pose. The locomotion yaw stays the
    // object's own rotation, and the clip's cosmetic body pose composes on
    // top of it through renderRot()/renderOffset().
    if (clipMode) {
        rot = axisRotation(glm::vec3(0, 1, 0), heading);
        if (clipFinishes) {
            // The motion primitive is over: the gait owns the stance again.
            // A stand-up hands over into a WALK (it was a sit animation that
            // kept her in the Graze stance, and a fresh graze timer would
            // park her where she got up).
            startClip(nullptr);
            clipReleased = true;
            state = State::Walk;
            stateT = 0.f;
        }
        return;
    }

    // The graze bow: a blend that eases in over a couple of seconds and out
    // over the last two, so the animal leans down and straightens up rather
    // than jerking. ONE implementation (grazeBlend) is shared with
    // animateBones, so the neck and the state timer can never disagree.
    const float graze = grazeBlend();

    // The transform. The rotation is a yaw (the heading), a roll (the gait
    // sway) and a pitch (the graze bow), about the object's pivot - the
    // same bottom-centre pivot the placement uses.
    // `this->` is load-bearing: a bare `sway` here names the local being
    // declared, so the initializer read an uninitialised value (gcc's
    // -Wmaybe-uninitialized said so) and the gait roll was garbage instead of
    // the configured peak. Same for `bob`.
    // The slope tilt eases toward the App's targets (the terrain gradient
    // under the stance, recomputed every frame there): a step limit instead
    // of a snap, so walking over a texel step tilts the body over a few
    // frames rather than jerking it. Zero targets (a pinned pose, a unit
    // test, the studio) keep the body level, exactly as before.
    {
        const float step = 1.5f * dt;
        slopePitch += std::clamp(slopePitchTarget - slopePitch, -step, step);
        slopeRoll += std::clamp(slopeRollTarget - slopeRoll, -step, step);
    }
    const float sway = walking ? std::sin(gait) * this->sway : 0.f;
    const float bob = walking ? std::sin(gait * 2.f) * this->bob : 0.f;
    const float pitch = graze * grazePitch + slopePitch;

    const glm::mat3 yaw = axisRotation(glm::vec3(0, 1, 0), heading + (sideways ? 1.5707963f : 0.f));
    const glm::mat3 roll =
        axisRotation(glm::vec3(0, 0, 1), sway + turnLean + slopeRoll);
    const glm::mat3 tilt = axisRotation(glm::vec3(1, 0, 0), pitch);
    rot = yaw * roll * tilt;
    // The bob is COSMETIC: it lives in its own field, never in `offset.y`.
    // `offset` is the locomotion channel the App's ground clamp accumulates
    // in, and writing the per-frame bob there used to wipe the clamp's lift
    // every frame - so an animal authored above the terrain stayed floating
    // (the clamp could add at most one frame's 0.03 m before update() reset
    // it). renderOffset() folds the bob back in, so the rendered pose is the
    // same; only the ownership of the y channel changed.
    // a trot throws the body up; walking it sinks a little so a planted leg
    // can reach half a stance ahead and behind (legIK)
    gaitLift = bob * (1.f + 2.f * trot);
    gaitBob = gaitLift - std::max(walkDrop * dropFactor(), footDrop);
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
    // A pinned pose must be exactly reproducible: no bank, no recovery step.
    turnLean = 0.f;
    turnStep = 0.f;
    slopePitch = slopeRoll = slopePitchTarget = slopeRollTarget = 0.f;
    trot = 0.f;
    // a pinned pose steps as far as its graze blend lets it (see animateBones),
    // on the analytic stride: it has no history to lock its feet to
    legMotion = 1.f;
    footLock = false;
    grazeShuffle = 0.f;
    escapeValid = false;
    // The same yaw the walk applies; the sway/bob are gait-driven and are
    // deliberately left out - a pinned pose must be exactly reproducible.
    rot = axisRotation(glm::vec3(0, 1, 0), heading);
    // A clip clock pinned past a one-shot clip's end is a finished clip:
    // release it so the pinned gait poses (the frozen update path never
    // reaches the natural hand-over at the end of update()).
    if (clip && clipActive && clip->clock == ClipClock::Time && !clip->loop &&
        clipTime >= clip->length - 1e-4f) {
        startClip(nullptr);
        clipReleased = true;
        state = State::Walk;
    }
    animateBones();
    gaitBob = -walkDrop * dropFactor(); // the stride's own sink, so the feet are on the ground
    footDrop = 0.f;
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
    // A LATERAL-SEQUENCE WALK: left-hind, left-front, right-hind, right-front,
    // a quarter cycle apart (camelids walk this way; Pfau et al. 2011). It is
    // not a trot (diagonal pairs) and not a pace (same-side pairs): the four
    // distinct beats are what put three hooves on the ground and make the
    // motion read as walking. Each hoof is on the floor for most of the cycle
    // and sweeps backwards at the speed the body advances, so it PLANTS; the
    // short swing arc lifts it and carries it forward again. The tail sways
    // with the gait.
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

    // How many links the front extension is made of (Neck links + the Head
    // tip). The bend is spread over them, so a three-link neck curves instead
    // of hinging at the shoulder; a rig with one Head bone divides by one and
    // behaves exactly as before.
    int neckLinks = 0;
    for (size_t i = 0; i < n; ++i)
        if (rig.bones[i].role == BoneRole::Neck ||
            rig.bones[i].role == BoneRole::Head)
            ++neckLinks;
    const float gaitPhase = gait;
    // How far down the animal is leaning (0 = standing, 1 = fully bowed).
    // `grazeBlend()` is the ONE implementation, shared with update(), so the
    // neck and the state timer cannot disagree; a pinned pose overrides it.
    // A biped does not graze: its "graze" beat is standing and looking about,
    // so the bow shrinks to a slight bend (the head still dips to look at
    // what is at its feet). The state machine in update() keeps the shared
    // grazeBlend() timings - only the posed bend is scaled, here.
    const float grazeBlend = this->grazeBlend() * (rig.legCount == 2 ? 0.12f : 1.f);
    // The head/neck chain's TOTAL tip angle. The links share it, so the neck
    // curves; see the Neck/Head case below.
    // A grazing sheep does not hold its nose to the ground like a statue: it tugs at
    // the grass in short bouts and now and then lifts its head to look about.
    float lookUp = 0.f, nibble = 0.f;
    if (grazeOverride < 0.f && kind == Kind::Grazer) {
        const float t = std::fmod(wander + seed * 3.7f, 11.f);
        lookUp = smoothstep01((t - 7.5f) / 0.9f) * smoothstep01((10.6f - t) / 0.9f);
        const float bout = smoothstep01(std::sin(wander * 1.7f + seed) * 3.f);
        nibble = 0.07f * std::sin(wander * 14.f) * bout * (1.f - lookUp);
    }
    // A sheep or a goat nods a little in its walk, twice a stride, with the
    // front feet (a camelid hardly does; this is kept small for both).
    const float nod = 0.045f * legMotion * (1.f - grazeBlend) * (1.f - 0.6f * trot) *
                      (0.5f + 0.5f * std::sin(2.f * gait - 0.9f));
    const float headTotal = grazeBlend * (1.60f * (1.f - 0.75f * lookUp) + nibble) + nod; // the walk nod is small: a real walk
                                               // keeps the head steady; only
                                               // the graze bows it down. 1.6 rad
                                               // reaches the ground (3 links
                                               // x ~30 deg each)
    std::vector<glm::mat3> localRot(n, glm::mat3(1.f));
    // Which bone is the lower part of each leg (-1: none, or not a leg).
    std::vector<int> lowerOf(n, -1);
    for (size_t i = 0; i < n; ++i)
        if (rig.bones[i].role == BoneRole::LowerLeg && rig.bones[i].parent >= 0 &&
            size_t(rig.bones[i].parent) < n)
            lowerOf[size_t(rig.bones[i].parent)] = int(i);
    // How much the legs step at all: a grazing animal STANDS on four feet,
    // unless it is turning or shuffling on to the next tuft; a standing one's
    // legs come to rest.
    const float stepping =
        std::max({ legMotion * (1.f - grazeBlend), 0.7f * turnStep, grazeShuffle });
    // Which beat a leg takes: its own body end and side decide, from the rig's
    // geometry (the derivation's order is not a contract). Lateral sequence
    // LH, LF, RH, RF at 0, 1/4, 1/2, 3/4; a trot pairs the diagonals.
    struct LegBeat {
        bool front;
        float u;    // 0..1 through this leg's cycle; < duty = on the ground
        float duty;
    };
    const auto legBeat = [&](const MicroBone& hip) {
        LegBeat r;
        // A biped has no front/hind: both hips sit over the centre, and one
        // classifying by a centimetre of stance would put the beats a quarter
        // cycle apart - both feet in the air for a ninth of every stride.
        r.front = rig.legCount != 2 && glm::dot(hip.a, fwd) > glm::dot(rig.center, fwd);
        const bool leftSide = glm::dot(hip.a - rig.center, side) >= 0.f;
        // WHEN in the cycle each hoof lands. A beat is taken FROM the clock:
        // added to it, the order ran backwards, left hind then RIGHT front.
        const float walkBeat = (r.front ? 0.25f : 0.f) + (leftSide ? 0.f : 0.5f);
        // the front right's trot beat is 1, not 0 (the same instant), so that
        // easing into a trot moves it a quarter cycle and not three quarters
        const float trotBeat = r.front ? (leftSide ? 0.5f : 1.f) : (leftSide ? 0.f : 0.5f);
        // Human walk duty ~0.62: always a foot down, brief double support,
        // no flight phase (the quadruped 0.64 was close but biped-specific).
        r.duty = glm::mix(rig.legCount == 2 ? 0.62f : kWalkDuty, 0.48f, trot);
        r.u = gaitPhase / 6.28318531f - glm::mix(walkBeat, trotBeat, trot);
        r.u -= std::floor(r.u);
        return r;
    };
    // Biped arm swing: each arm counterswings against the OPPOSITE leg.
    // The sweeps are precomputed with the same beat math the Leg case uses,
    // keyed by the legBeat leftSide classification so arms pair by side.
    float armSweepSide[2] = { 0.f, 0.f };
    float armForeSweepSide[2] = { 0.f, 0.f };
    float legSweepByIndex[2] = { 0.f, 0.f };
    if (rig.legCount == 2) {
        for (size_t li = 0; li < rig.bones.size(); ++li) {
            const MicroBone& lb = rig.bones[li];
            if (lb.role != BoneRole::Leg)
                continue;
            const LegBeat beat = legBeat(lb);
            // The WHOLE leg (thigh + shin) sets the sweep amplitude: the
            // thigh alone overstates it ~2x, which over-swung the arms
            // and flapped the old foot compensation.
            float legLen = glm::length(lb.b - lb.a);
            if (lowerOf[li] >= 0)
                legLen += glm::length(rig.bones[size_t(lowerOf[li])].b -
                                      rig.bones[size_t(lowerOf[li])].a);
            legLen = std::max(0.05f, legLen);
            const float amp =
                glm::clamp(0.5f * strideNow() * beat.duty / legLen, 0.10f, 0.55f);
            auto sweepAt = [&](float u) {
                if (u < beat.duty)
                    return -1.f + 2.f * (u / beat.duty);
                const float s = (u - beat.duty) / (1.f - beat.duty);
                return 1.f - 2.f * smoothstep01(s);
            };
            const float sweep = sweepAt(beat.u);
            const bool ls = glm::dot(lb.a - rig.center, side) >= 0.f;
            armSweepSide[ls ? 1 : 0] = sweep * amp;
            if (lb.legIndex >= 0 && lb.legIndex < 2)
                legSweepByIndex[lb.legIndex] = sweep * amp;
            // Lagged copy for the forearm: the elbow trails the shoulder by
            // ~0.6 rad of gait phase instead of moving as one rigid piece.
            float u2 = beat.u - 0.0955f;
            u2 -= std::floor(u2);
            armForeSweepSide[ls ? 1 : 0] = sweepAt(u2) * amp;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        const MicroBone& b = rig.bones[i];
        float angle = 0.f;
        glm::vec3 axis = side;
        bool isNeckHead = false;
        float extraRoll = 0.f, extraYaw = 0.f; // biped spine sway (fwd/up axes)
        switch (b.role) {
        case BoneRole::Leg: {
            // A two-part leg is posed after this loop, by reaching its hoof
            // (legIK below); this is the one-piece leg of a rig without knees.
            if (lowerOf[i] >= 0)
                break;
            const LegBeat lb = legBeat(b);
            const float u = lb.u;
            const float duty = lb.duty;
            // STANCE: the hoof sweeps backwards at the speed the body advances.
            // SWING: it returns forwards quickly, eased at both ends. A rigid leg
            // can only turn at the hip, so the amplitude is matched to the
            // distance the body covers while that hoof is down:
            //   2 * legLen * sin(A) = stride * duty.
            const float legLen = std::max(0.05f, glm::length(b.b - b.a));
            const float amp = glm::clamp(0.5f * strideNow() * duty / legLen, 0.10f, 0.55f);
            float sweep;
            if (u < duty) {
                sweep = -1.f + 2.f * (u / duty);
            } else {
                const float s = (u - duty) / (1.f - duty);
                sweep = 1.f - 2.f * smoothstep01(s);
            }
            angle = sweep * amp * stepping;
            break;
        }
        case BoneRole::LowerLeg:
            break; // posed with its Leg (legIK below)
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
            // A biped carries a slight constant forward lean while walking
            // (~1deg here, on top of the model's own rest lean); more reads
            // as bending over the stride (user call, 2026-12-12).
            if (rig.legCount == 2)
                angle += 0.015f * stepping;
            // NOTE: no pelvis roll/yaw sway at this base bone — measured
            // 2026-12-13, sway here breaks the planted-foot slip budget
            // (mean 7.3 -> 16.1 mm) through legIK's spine-frame target
            // transform. The visible sway lives at the chest instead
            // (the Neck case below), which costs no slip.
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
            // Shoulder sway (reference front sheet): a biped's chest counter-
            // rolls twice per cycle and counter-yaws once against the (here
            // unswayed, see the Spine case) pelvis, so the shoulders stay
            // alive over level hips. On the FIRST neck link only — the GLB
            // rig hangs the arms off it, so arms and chest sway together.
            if (rig.legCount == 2 && b.role == BoneRole::Neck && b.parent >= 0 &&
                rig.bones[size_t(b.parent)].role == BoneRole::Spine) {
                extraRoll =
                    -0.030f * std::sin(2.f * gaitPhase - 2.33f) * stepping;
                extraYaw = -0.045f * std::cos(gaitPhase) * stepping;
            }
            // A biped carries its head a touch forward of vertical so the
            // gaze sits slightly down against the torso lean (net of the
            // two pitches, the head stays near level, chin just down).
            if (rig.legCount == 2)
                angle += 0.02f / float(std::max(1, neckLinks));
            // Eye contact: while talked to (or glancing past him), pitch the
            // chain toward the speaker's eyes (yaw comes from the heading
            // hold / the glance above).
            if (hasLook) {
                const MicroBone* hb = nullptr;
                for (const MicroBone& bb : rig.bones)
                    if (bb.role == BoneRole::Head) {
                        hb = &bb;
                        break;
                    }
                if (hb) {
                    const glm::vec3 hw = toWorld(hb->a) + glm::vec3(0.f, 0.14f, 0.f);
                    const glm::vec3 dd = lookEye - hw;
                    const float hd =
                        std::max(0.05f, glm::length(glm::vec2(dd.x, dd.z)));
                    const float want =
                        std::clamp(-std::atan2(dd.y, hd), -0.35f, 0.40f);
                    angle += want / float(std::max(1, neckLinks));
                }
            }
            axis = side;
            isNeckHead = true;
            break;
        }
        case BoneRole::Tail: {
            const float flick = grazeOverride < 0.f
                ? smoothstep01(std::sin(wander * 1.3f + seed * 2.f) * 6.f - 5.f) : 0.f;
            angle = 0.22f * std::sin(gaitPhase + 1.1f) + 0.45f * std::sin(wander * 12.f) * flick;
            axis = up;
            break;
        }
        case BoneRole::Arm: {
            // Biped arm swing (GLB rigs only; quadrupeds have no Arm bones):
            // the upper arm counterswings against the opposite leg, the
            // forearm adds a small constant bend that lags the swing.
            if (rig.legCount == 2) {
                const bool ls = glm::dot(b.a - rig.center, side) >= 0.f;
                const float opp = armSweepSide[ls ? 0 : 1];
                const float foreOpp = armForeSweepSide[ls ? 0 : 1];
                const bool fore = b.parent >= 0 &&
                                  rig.bones[size_t(b.parent)].role == BoneRole::Arm;
                // Elbow flexion is NEGATIVE in this axis (positive rotates
                // the forearm BACKWARD): a soft ~17deg bend that deepens
                // as the arm swings forward and eases as it swings back.
                // The old +0.22 base bent the elbow backwards.
                angle = fore ? (-0.30f * (0.35f + 0.65f * stepping) +
                                0.35f * foreOpp * stepping)
                             : opp * 0.90f * stepping;
                axis = side;
                // Hang close to the torso (reference standing pose): the
                // rest pose abducts the arms ~25 deg, so roll the upper arm
                // in by ~17 deg; the forearm inherits it through the chain.
                // Fades by half as the gait swing takes over.
                if (!fore)
                    extraRoll = (ls ? -0.30f : 0.30f) * (1.f - 0.5f * stepping);
            }
            break;
        }
        case BoneRole::Foot: {
            // Ankle through the stride: flat sole in stance (counter the
            // shin pitch: its leg's sweep plus a nominal knee bend), toe
            // clearance in swing. A rigid shin-foot reads as toe-dragging.
            // A biped is posed AFTER legIK below, from the IK-solved shin
            // pitch (the sweep approximation alone landed heel- or
            // toe-only): this case is then only a placeholder.
            if (rig.legCount == 2)
                break;
            if (b.legIndex >= 0 && b.legIndex < 2 && stepping > 0.f) {
                const MicroBone* legBone = nullptr;
                for (const MicroBone& lb : rig.bones)
                    if (lb.role == BoneRole::Leg && lb.legIndex == b.legIndex)
                        legBone = &lb;
                float u = 0.f, duty = 0.5f;
                if (legBone) {
                    const LegBeat beat = legBeat(*legBone);
                    u = beat.u;
                    duty = beat.duty;
                }
                if (u < duty) {
                    angle = -(legSweepByIndex[b.legIndex] + 0.10f) * stepping;
                } else {
                    const float s = (u - duty) / std::max(1e-4f, 1.f - duty);
                    angle = (0.45f * std::sin(s * 3.14159265f) - 0.08f) * stepping;
                }
            }
            axis = side;
            break;
        }
        case BoneRole::Hand: {
            // Wrist: the hand trails the forearm's lagged swing with a soft
            // extension instead of continuing the forearm line rigidly (the
            // reference hands hang loose, lagging the swing).
            if (rig.legCount == 2) {
                const bool ls = glm::dot(b.a - rig.center, side) >= 0.f;
                const float foreOpp = armForeSweepSide[ls ? 0 : 1];
                angle = (-0.30f * foreOpp - 0.04f) * stepping;
                axis = side;
            }
            break;
        }
        default:
            angle = 0.f;
            break;
        }
        boneJoint[i] = b.a;
        // The LOCAL transform: a rotation about the bone's own joint, in the
        // rest frame.
        glm::mat3 R = isNeckHead
            ? axisRotation(side, angle) *
              axisRotation(up, headTurnCur / float(std::max(1, neckLinks)))
            : axisRotation(axis, angle);
        if (extraRoll != 0.f || extraYaw != 0.f)
            R = axisRotation(up, extraYaw) * axisRotation(fwd, extraRoll) * R;
        localRot[i] = R;
    }
    legIK(localRot, lowerOf, stepping, up, fwd, side, [&](const MicroBone& hip) {
        const LegBeat r = legBeat(hip);
        return glm::vec3(r.u, r.duty, r.front ? 1.f : 0.f);
    });
    if (rig.legCount == 2) {
        // BIPED ANKLE + KNEE, posed from the IK solution (not the sweep
        // approximation, which landed heel- or toe-only): the foot's local
        // angle is the desired ABSOLUTE pitch change minus the shin
        // absolute pitch legIK just solved, so a flat stance stays flat
        // whatever the thigh/knee did. Positive angle about `side` =
        // toe DOWN (plantarflexion).
        const auto planarAngle = [&](const glm::mat3& R) {
            const glm::vec3 Ru = R * up;
            return std::atan2(glm::dot(glm::cross(up, Ru), side), glm::dot(up, Ru));
        };
        const auto composedRot = [&](int idx) {
            int chain[16];
            int cn = 0;
            for (int k = idx; k >= 0 && cn < 16; k = rig.bones[size_t(k)].parent)
                chain[cn++] = k;
            glm::mat3 R(1.f);
            for (int ci = cn - 1; ci >= 0; --ci)
                R = R * localRot[size_t(chain[ci])];
            return R;
        };
        const auto pitchAt = [](const float* xs, const float* ys, int cnt, float x) {
            if (x <= xs[0])
                return ys[0];
            for (int k = 1; k < cnt; ++k) {
                if (x <= xs[k]) {
                    float t = (x - xs[k - 1]) / (xs[k] - xs[k - 1]);
                    t = t * t * (3.f - 2.f * t);
                    return ys[k - 1] + (ys[k] - ys[k - 1]) * t;
                }
            }
            return ys[cnt - 1];
        };
        // Desired absolute pitch change from the rest (flat-foot) pose:
        // stance = flat through mid-stance, heel rise in the last third
        // to a plantarflexed toe-off; swing = dorsiflexed (toe up) for
        // clearance, settling flat at the next contact. The magnitudes
        // are changes from REST, and the rest toe already points ~35deg
        // below horizontal (toe joint 9cm below the ankle), so a +0.62
        // toe-off change would drive the toe decimetres into the floor
        // at the ankle height the fiction-point IK gives: measured toe
        // joint dig was 6.5cm at +0.32. Toe-off peaks at +0.20 here, with
        // the ankle raised by the heel-rise target lift in legIK.
        static const float kStanceX[] = { 0.f, 0.12f, 0.50f, 0.75f, 0.90f, 1.f };
        static const float kStanceP[] = { 0.18f, 0.04f, 0.f, 0.04f, 0.12f, 0.20f };
        static const float kSwingX[] = { 0.f, 0.12f, 0.35f, 0.70f, 1.f };
        static const float kSwingP[] = { 0.20f, -0.10f, -0.35f, -0.28f, -0.08f };
        for (size_t i = 0; i < n; ++i) {
            const MicroBone& b = rig.bones[i];
            if (b.role == BoneRole::Knee) {
                // Half the shin bend, as clips do, so the back of the knee
                // blends thigh -> helper -> shin instead of pinching.
                int shin = -1;
                for (size_t k = 0; k < n; ++k)
                    if (rig.bones[k].role == BoneRole::LowerLeg &&
                        rig.bones[k].legIndex == b.legIndex)
                        shin = int(k);
                if (shin >= 0)
                    localRot[i] = axisRotation(
                        side, 0.5f * planarAngle(localRot[size_t(shin)]));
            } else if (b.role == BoneRole::Foot && b.parent >= 0) {
                int legBone = -1;
                for (size_t k = 0; k < n; ++k)
                    if (rig.bones[k].role == BoneRole::Leg &&
                        rig.bones[k].legIndex == b.legIndex)
                        legBone = int(k);
                float desired = 0.f;
                if (legBone >= 0) {
                    const LegBeat lb = legBeat(rig.bones[size_t(legBone)]);
                    desired = lb.u < lb.duty
                        ? pitchAt(kStanceX, kStanceP, 6, lb.u / lb.duty)
                        : pitchAt(kSwingX, kSwingP, 5,
                                  (lb.u - lb.duty) / std::max(1e-4f, 1.f - lb.duty));
                }
                const float shinPitch = planarAngle(composedRot(b.parent));
                const float local = glm::clamp(desired * stepping - shinPitch,
                                               -1.1f, 1.1f);
                localRot[i] = axisRotation(side, local);
            }
        }
    }
    composeBones(localRot);
}

void MicroBehaviour::legIK(std::vector<glm::mat3>& localRot, const std::vector<int>& lowerOf,
                           float stepping, glm::vec3 up, glm::vec3 fwd, glm::vec3 side,
                           const std::function<glm::vec3(const MicroBone&)>& beatOf)
{
    const size_t n = rig.bones.size();
    if (feet.size() != n)
        feet.assign(n, Foot());
    // The body is lowered a little while it walks (gaitBob, see update()):
    // the legs stand straight, and a straight leg cannot reach a hoof that is
    // half a stance ahead of or behind the hip. The same drop puts the ground
    // that much higher in the body's frame.
    float dropNeed = 0.f, armSum = 0.f;
    int legCount = 0;
    const float sNow = strideNow();
    const float duty = glm::mix(rig.legCount == 2 ? 0.62f : kWalkDuty, 0.48f, trot);
    // The spine is the root: the legs hang off it, so their targets are put
    // into its frame (a grazing bow then does not lift the hind feet).
    const glm::mat3 spineR = localRot.empty() ? glm::mat3(1.f) : localRot[0];
    const glm::vec3 spineJ = rig.bones.empty() ? glm::vec3(0.f) : rig.bones[0].a;
    const glm::mat3 toWorldR = renderRot();
    for (size_t i = 0; i < n; ++i) {
        if (lowerOf[i] < 0)
            continue;
        const MicroBone& up1 = rig.bones[i];
        const MicroBone& lo1 = rig.bones[size_t(lowerOf[i])];
        const float L = glm::length(up1.b - up1.a) + glm::length(lo1.b - lo1.a);
        const float half = 0.5f * duty * sNow;
        dropNeed = std::max(dropNeed, L - std::sqrt(std::max(0.f, L * L - half * half)));
        armSum += glm::length(glm::vec2(lo1.b.x - rig.center.x, lo1.b.z - rig.center.z));
        ++legCount;
    }
    if (legCount == 0)
        return;
    walkDrop = dropNeed;
    footArm = armSum / float(legCount);
    const float drop = walkDrop * dropFactor();

    // The world height of the rest plane under ONE hoof at (wx, wz): flat
    // (F.y + offset.y), or — when the App fed terrain — that hoof's own ground
    // corrected by the body's height error at the PIVOT (the rest plane's
    // height there minus the terrain under it). The correction is one number
    // for the whole body and vanishes as the clamp settles, so a settled
    // walker plants its hooves exactly on the surface; while the clamp is
    // still descending from an authored height it keeps the leg geometry it
    // had on the flat instead of over-extending toward a ground it has not
    // reached yet. (Anchoring the correction at each hoof's REST spot drifts
    // mid-stance — the rest spot walks away from the planted spot — which
    // lifted planted hooves off a slope by the slope's drop over the stance.)
    const auto groundY = [&](const glm::vec3& restTip, float wx, float wz) {
        const float flat = restTip.y + offset.y;
        if (!groundAt)
            return flat;
        const float gHere = groundAt(wx, wz);
        const float gPivot = groundAt(pivot.x + offset.x, pivot.z + offset.z);
        if (!std::isfinite(gHere) || !std::isfinite(gPivot) || gHere <= -1e8f ||
            gPivot <= -1e8f)
            return flat;
        return gHere + (flat - gPivot);
    };

    // How far each foot's neutral spot moved since the last frame; their mean
    // is what the gait clock counts (update()), so a foot that travels further
    // than the mean (the outside of a turn) takes a longer step.
    float moveSum = 0.f;
    int moveCount = 0;
    std::vector<float> moved(n, 0.f);
    for (size_t i = 0; i < n; ++i) {
        if (lowerOf[i] < 0)
            continue;
        const glm::vec3 home = toWorld(rig.bones[size_t(lowerOf[i])].b);
        Foot& f = feet[i];
        if (f.valid) {
            glm::vec3 d = home - f.home;
            d.y = 0.f;
            moved[i] = glm::length(d);
            if (moved[i] > 1e-5f)
                f.dir = glm::mix(f.dir, d / moved[i], 0.35f);
        } else {
            f.dir = toWorldR * fwd;
        }
        f.dir.y = 0.f;
        f.dir = glm::length(f.dir) > 1e-4f ? glm::normalize(f.dir) : toWorldR * fwd;
        f.home = home;
        moveSum += moved[i];
        ++moveCount;
    }
    // The gait the clock advanced since the last call: with what each foot's
    // spot travelled, it gives the foot's own step length, however the clock
    // was driven (a walk, a turn, a shuffle, a trot).
    const float dGait = gait - footGait;
    footGait = gait;
    for (size_t i = 0; i < n; ++i) {
        if (lowerOf[i] < 0)
            continue;
        Foot& f = feet[i];
        if (f.cycle <= 0.f)
            f.cycle = sNow;
        if (dGait > 1e-4f) {
            const float c = glm::clamp(moved[i] * 6.28318531f / dGait, 0.f, 2.f * stride);
            f.cycle = glm::mix(f.cycle, c, 0.5f);
        }
    }
    (void)moveSum;
    float needDrop = 0.f; // how low the body must stay for its planted feet
    // THE SINK FIRST. How low the hips must be depends only on how far each
    // planted foot is (and will be, at the end of its stance) ahead of or
    // behind its hip, not on the sink itself - so it is set here, before the
    // feet are posed in this frame's body (a frame late, a foot falling behind
    // fell short and dragged).
    if (footLock) {
        for (size_t i = 0; i < n; ++i) {
            if (lowerOf[i] < 0)
                continue;
            const Foot& f = feet[i];
            if (!f.valid)
                continue;
            const MicroBone& ub = rig.bones[i];
            // the hip where the (possibly bowed) spine carries it
            const glm::vec3 H = spineR * (ub.a - spineJ) + spineJ;
            const glm::vec3 F = rig.bones[size_t(lowerOf[i])].b;
            // the reach the solver allows (see below), not the bare length:
            // on a near-upright leg 2 mm of length is centimetres of stride
            const float L = kReach * (glm::length(ub.b - ub.a) + glm::length(F - ub.b));
            const float half = 0.5f * duty * (f.cycle > 0.f ? f.cycle : sNow);
            const glm::vec3 dirL = glm::transpose(toWorldR) * f.dir;
            // planted: where it is and where it will be when it lifts; in the
            // air: where it is going to land
            const glm::vec3 now = f.stance ? toLocal(f.at) : F + dirL * half;
            // the hip's height over the ground the rest hoof stands on (a bowed
            // spine lifts the hind hips a little)
            const float height = glm::dot(H - F, up);
            // A biped's sink is phase-shaped (dropFactor): only the planted
            // foot's CURRENT reach needs drop here; the future
            // end-of-stance sample would pin the sink at full walkDrop
            // all cycle and erase the pelvis bob.
            const glm::vec3 ends[2] = { now, F - dirL * half };
            const int nEnds = rig.legCount == 2 ? 1 : 2;
            for (int ei = 0; ei < nEnds; ++ei) {
                const glm::vec3& p = ends[ei];
                glm::vec3 o = p - H;
                o -= up * glm::dot(o, up);
                const float hz = glm::length(o);
                needDrop = std::max(needDrop, height - std::sqrt(std::max(0.f, L * L - hz * hz)));
            }
        }
        footDrop = std::min(needDrop * 1.05f + (needDrop > 0.f ? 0.002f : 0.f), 1.5f * walkDrop);
        gaitBob = gaitLift - std::max(walkDrop * dropFactor(), footDrop);
    }

    for (size_t i = 0; i < n; ++i) {
        if (lowerOf[i] < 0)
            continue;
        const size_t j = size_t(lowerOf[i]);
        const MicroBone& ub = rig.bones[i];
        const MicroBone& lb = rig.bones[j];
        const glm::vec3 beat = beatOf(ub);
        const float u = beat.x;
        // A biped's knee bends FORWARD like a front leg's, not backward
        // like a hind leg's hock: the beat's front flag is false for a
        // biped (it only times the beats), so the knee direction needs
        // this override or the swing knee folds the wrong way.
        const bool front = beat.z > 0.5f || rig.legCount == 2;
        const glm::vec3 H = ub.a, K = ub.b, F = lb.b;
        const float L1 = std::max(1e-3f, glm::length(K - H));
        const float L2 = std::max(1e-3f, glm::length(F - K));
        // the foot's neutral spot, on the ground the lowered body stands on
        glm::vec3 home = F;
        home.y += drop;
        Foot& f = feet[i];
        // Half the way this foot's spot travels while the foot is down. NOT
        // scaled by how much the legs step: a stance always carries a planted
        // foot a whole stance back, and one planted short of +half ends out of
        // reach behind the hip. Pinned (no history) it is the analytic stride.
        const float cyc = footLock && f.valid ? f.cycle : sNow;
        const float half = 0.5f * duty * cyc;
        const float liftH = ((rig.legCount == 2 ? 0.105f : 0.16f) + 0.06f * trot) * (L1 + L2) * stepping;
        const bool stance = u < duty;
        const float sw = stance ? 0.f : (u - duty) / (1.f - duty);

        // The analytic stride, in the body's frame: what the locked foot does
        // on a straight walk. A pinned pose uses it as it is.
        glm::vec3 target;
        if (stance)
            target = home + fwd * (stepping * half * (1.f - 2.f * u / duty));
        else
            target = home + fwd * (stepping * half * (-1.f + 2.f * smoothstep01(sw))) +
                     up * (std::sin(3.14159265f * sw) * liftH);

        if (footLock) {
            const glm::vec3 homeW = toWorld(home);
            if (stance) {
                // It stays where it came down until it lifts: a landing foot keeps
                // the spot its swing brought it to (f.at follows the swing); a foot
                // with no history (it has just appeared) stands under its hip.
                if (!f.valid)
                    f.at = homeW;
                // a foot left far behind (a teleport, a reload) is put back
                glm::vec3 off = f.at - homeW;
                off.y = 0.f;
                if (glm::length(off) > 0.7f * (L1 + L2)) {
                    f.at = homeW + f.dir * (half * (1.f - 2.f * u / duty));
                }
                // on the ground in the WORLD: the clamp's height (offset.y) under
                // the rest hoof — or this hoof's own terrain when the App fed
                // groundAt — so a rolled, lowered or slope-tilted body keeps
                // it there
                target = toLocal(glm::vec3(f.at.x, groundY(F, f.at.x, f.at.z), f.at.z));
                // OUT OF REACH. A few millimetres short (the body sinks for it
                // from the next frame, footDrop): the target is drawn in towards
                // the hip, so the hoof hovers a hair for a moment and does not
                // move over the ground (drawn in sideways, a few millimetres of
                // length on an upright leg were centimetres of slide). Far out of
                // reach (the stride changed under it, a teleport) it is put back
                // at the edge of the reach, sliding once rather than hanging.
                const glm::vec3 fromHip = glm::transpose(spineR) * (target - spineJ) + spineJ - H;
                const float reach = kReach * (L1 + L2);
                const float dist = glm::length(fromHip);
                if (dist > reach) {
                    const float excess = dist - reach;
                    if (excess > 0.01f) {
                        const float vert = glm::dot(fromHip, up);
                        const glm::vec3 hv = fromHip - up * vert;
                        const float horiz = glm::length(hv);
                        const float maxH = std::sqrt(std::max(0.f, reach * reach - vert * vert));
                        if (horiz > 1e-5f)
                            target += spineR * (hv * (maxH / horiz - 1.f));
                        f.at = toWorld(target);
                    } else {
                        target -= spineR * (fromHip * (1.f - reach / dist));
                    }
                }
            } else {
                if (!f.valid || f.stance)
                    f.liftAt = f.valid ? f.at : homeW - f.dir * half;
                // where it must come down: ahead of its spot by half a stance,
                // plus what the spot still travels before the landing
                const float still = (1.f - sw) * (1.f - duty) * cyc;
                const glm::vec3 landW = homeW + f.dir * (still + half);
                // A swing always finishes its path while the clock runs; only
                // when it has stopped does a raised foot come down at its spot.
                const float going = 1.f - clockIdle;
                const glm::vec3 w = glm::mix(homeW, glm::mix(f.liftAt, landW, smoothstep01(sw)), going);
                const float lift = std::sin(3.14159265f * sw) * ((rig.legCount == 2 ? 0.105f : 0.16f) + 0.06f * trot) * (L1 + L2) * going;
                target = toLocal(glm::vec3(w.x, groundY(F, w.x, w.z) + lift, w.z));
                f.at = w;
            }
            f.stance = stance;
            f.valid = true;
        } else {
            f.valid = false;
        }

        // THE TWO-JOINT REACH, in the spine's frame. The leg turns out from the
        // body (about the forward axis) to meet the target's sideways offset,
        // then bends in its own plane: law of cosines for the angle at the hip.
        // The front leg's knee (carpus) points forwards and the hind leg's hock
        // backwards, as they do on a sheep or a goat. Angles are measured from
        // straight down, positive towards the tail.
        // A leg steps under the body, not out to the side: a foot that the
        // turn carried sideways is kept within a short reach of its spot
        // (sideways only; along the body the stride decides).
        {
            const float lat = glm::dot(target - home, side);
            const float maxLat = 0.4f * (L1 + L2);
            if (std::abs(lat) > maxLat) {
                target -= side * (lat - std::copysign(maxLat, lat));
                if (footLock && f.valid && stance) {
                    f.at = toWorld(target);
                }
            }
        }
        if (rig.legCount == 2 && stance) {
            // Heel rise: raising the fiction-point target in late stance
            // lifts the ankle (and folds the pre-swing knee) so the toe
            // can plantarflex to the ground instead of digging through
            // it at the ankle height a ground-level target gives.
            const float xs = u / std::max(1e-4f, duty);
            target.y += 0.075f * smoothstep01(glm::clamp((xs - 0.62f) / 0.38f, 0.f, 1.f));
        }
        f.target = target;
        const glm::vec3 T = glm::transpose(spineR) * (target - spineJ) + spineJ;
        const glm::vec3 v = T - H;
        const glm::vec3 rest = F - H;
        const float tl = glm::dot(v, side), tv = glm::dot(v, up), tf = glm::dot(v, fwd);
        const float rl = glm::dot(rest, side), rv = glm::dot(rest, up);
        const float abduct = std::atan2(tl, std::max(1e-4f, -tv)) - std::atan2(rl, std::max(1e-4f, -rv));
        const float down = std::sqrt(tv * tv + tl * tl);
        float d = std::sqrt(tf * tf + down * down);
        d = glm::clamp(d, std::abs(L1 - L2) + 1e-3f, L1 + L2);
        const float gT = std::atan2(-tf, down);
        const float cosA = glm::clamp((L1 * L1 + d * d - L2 * L2) / (2.f * L1 * d), -1.f, 1.f);
        // (a leg at full stretch is straight: acos near 1 is all rounding)
        const float alpha = d >= (L1 + L2) * (1.f - 1e-5f) ? 0.f : std::acos(cosA);
        const float gU = front ? gT - alpha : gT + alpha;
        const glm::vec2 knee(-L1 * std::sin(gU), -L1 * std::cos(gU)); // (fwd, up)
        const glm::vec2 tip(-d * std::sin(gT), -d * std::cos(gT));
        const glm::vec2 shin = tip - knee;
        const float gL = std::atan2(-shin.x, -shin.y);
        const float gU0 = std::atan2(-glm::dot(K - H, fwd), -glm::dot(K - H, up));
        const float gL0 = std::atan2(-glm::dot(F - K, fwd), -glm::dot(F - K, up));
        const float dU = gU - gU0;
        localRot[i] = axisRotation(fwd, abduct) * axisRotation(side, dU);
        localRot[j] = axisRotation(side, (gL - gL0) - dU);
    }
    if (!footLock)
        footDrop = 0.f;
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

int MicroBehaviour::hoofTips(std::vector<glm::vec3>& restOut,
                             std::vector<glm::vec3>& posedOut) const
{
    restOut.clear();
    posedOut.clear();
    const size_t n = rig.bones.size();
    const bool posed = boneRot.size() == n && boneXform.size() == n;
    for (size_t k = 0; k < n; ++k) {
        const MicroBone& b = rig.bones[k];
        bool tip = b.role == BoneRole::LowerLeg;
        if (b.role == BoneRole::Leg && !tip) {
            // a one-piece leg: its tip is the hoof, unless a LowerLeg hangs
            // off it (that child's tip is the hoof instead)
            tip = true;
            for (const MicroBone& o : rig.bones)
                if (o.role == BoneRole::LowerLeg && o.parent == int(k))
                    tip = false;
        }
        if (!tip)
            continue;
        restOut.push_back(b.b);
        posedOut.push_back(posed ? boneRot[k] * b.b + boneXform[k] : b.b);
    }
    return int(restOut.size());
}

glm::vec3 MicroBehaviour::toWorld(glm::vec3 p) const
{
    // The forward transform: the rotation about the pivot first, then the
    // offset.
    p = pivot + renderRot() * (p - pivot);
    return p + renderOffset();
}

} // namespace vf::voxel
