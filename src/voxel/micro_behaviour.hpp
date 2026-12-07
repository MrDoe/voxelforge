// micro_behaviour.hpp - an autonomous behaviour for a MICRO object.
//
// A micro object is a separate SVO world on its own fine lattice, placed by
// an explicit world position. That position is STATIC, so a high-detail
// animal stands like a prop. This is the behaviour layer that lets it move:
// the object walks on its own, with a gait, and stops to graze.
//
// The behaviour is a CPU-side state machine that produces a TRANSFORM (an
// offset and a rotation about the object's pivot) - NOT a re-bake. The field
// is baked once; the transform is applied where the field is sampled, so a
// walk costs nothing per frame and the object keeps its exact geometry.
//
// The motion is CONTINUOUS on purpose. A walker that hops in quantised
// steps, or that teleports from one spot to the next, reads as a glitch;
// here the gait phase, the heading and the graze blend are all smooth
// functions of time, so every frame is a small step from the one before it.
//
// The behaviour is suspended while the user manipulates the object (a
// staged move or a staged rotation), because then the transform is the
// user's, not the animal's.
#pragma once

#include "voxel/micro_rig.hpp"
#include "voxel/micro_clip.hpp"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace vf::voxel {

struct MicroBehaviour {
    // WHAT KIND of motion. A grazer walks the ground and minds obstacles (all
    // of the above); a spinner turns about an axis through its centre (a
    // windmill rotor); a soarer circles in the air, flapping now and then.
    // A hinge is a door: it turns about an upright axis between shut and open
    // when told to, and otherwise stays where it is.
    enum class Kind { Grazer, Spin, Soar, Hinge, Swim };
    Kind kind = Kind::Grazer;
    glm::vec3 spinAxis { 0.f, 0.f, 1.f };
    float turnRate = 0.f;   // Spin: radians per second
    float orbit = 0.f;      // Soar / Swim: the circle's radius (m), flown at `speed`
    float bobAmp = 0.f;     // Swim: how far it rises and sinks about its depth (m)
    float startAngle = 0.f; // Soar: where on the circle it starts (rad)
    float angle = 0.f;      // Spin / Soar: the current turn (rad)
    float airTime = 0.f;    // Spin / Soar: seconds in motion

    std::string group;              // Hinge: leaves of one group move together
    glm::vec2 hinge { 0.f };        // Hinge: the axis (world x, z)
    float openAngle = 0.f;          // Hinge: the turn when fully open (rad)
    float swingSeconds = 1.2f;      // Hinge: from shut to open
    float swing = 0.f;              // Hinge: 0 shut .. 1 open
    bool open = false;              // Hinge: where it is heading

    bool rigid = false;        // no skeleton: the body moves as one piece
    bool followGround = false; // walks down slopes as well as up

    // Configure from a manifest "behaviour" string:
    //   grazer [speed radius stride]
    //   scuttle speed radius       (a small rigid walker, e.g. a crab)
    //   spin ax ay az degreesPerSecond
    //   soar radius speed [startDegrees]
    //   hinge group x z openDegrees [seconds]  (a door; starts shut)
    // False when it names no motion performed here.
    bool configure(const std::string& spec);

    enum class State {
        Walk,   // it wanders, with a gait
        Graze,  // it has stopped and is grazing
    };

    // What the behaviour is TOLD to do. Auto is the animal's own choice (it
    // walks and grazes as it pleases); the others are an instruction - from
    // the user or from the AI ("let the alpaca run") - and it holds until it
    // is changed.
    enum class Command {
        Auto,   // the animal decides
        Walk,   // keep walking
        Graze,  // stop and graze
        Stop,   // stand still
    };
    Command command = Command::Auto;

    // Someone is about (game mode): `to` is from the animal to him over the ground
    // (x, z), `running` that he moves at a run. A grazer deciding for itself looks
    // up at him when he is close, and makes off when he runs at it. Call every
    // frame before update().
    void notice(glm::vec2 to, bool running);
    bool watching = false;   // stands and looks
    float watchYaw = 0.f;    // towards him
    float watchBlend = 0.f;  // 0 head as the graze has it .. 1 head up, eased
    float fleeLeft = 0.f;    // seconds it still hurries away
    float fleeYaw = 0.f;

    // The configuration. The defaults suit a 1.3 m animal; a manifest can
    // override them through the layer's "behaviour" block.
    float speed = 0.20f;       // m/s - a calm alpaca walk
    float radius = 1.2f;       // the wander radius around the anchor (m)
    float bob = 0.004f;        // the gait bob (m, peak) - kept small so the
                               // back stays level (a real alpaca does not
                               // bounce); the ground clamp handles slopes
    float sway = 0.025f;       // the gait sway (radians, peak) - gentle roll
    float grazePitch = 0.0f;   // the graze bow (radians, peak); 0 keeps all
                               // four feet planted (rigid legs cannot extend)
    float stride = 0.90f;      // the distance per gait cycle (m)

    // HEAD TURNING. The head can look in a direction independently of the
    // body's yaw - toward a target, an obstacle, or the direction of travel.
    // It is a yaw relative to the body, smoothed so the head eases rather
    // than snapping. The neck links share it, like the pitch.
    float headTurn = 0.f;      // target (radians, relative to body)
    float headTurnCur = 0.f;   // smoothed current (radians)

    // A STATIC POSE: per-bone rotations (in the bone's own frame) that
    // override the gait. Empty = the gait drives the bones. Set from the
    // manifest's "pose" field or by an MCP pose command.
    std::vector<glm::mat3> poseRot;
    bool poseActive = false;

    // A CLIP: a recorded motion primitive. When set and active, it drives
    // the bones (and a cosmetic body offset) instead of the gait. The policy
    // (the real game) decides which clip plays; this struct just holds the
    // current one and its playback state.
    const vf::voxel::MicroClip* clip = nullptr;
    // FROZEN: locomotion and heading wander are suspended (the object stays
    // put) while the clip still drives the bones through its own clock. Used
    // by the animation studio so the target never drifts.
    bool frozen = false;
    bool clipActive = false;
    float clipTime = 0.f;
    float clipSpeed = 1.f;
    bool clipPlaying = true;
    // The COSMETIC body pose (a small bob/lean): authored by a clip OR the
    // procedural gait. It is deliberately NOT `offset`/`heading`: those are
    // the LOCOMOTION state the collision response owns and withdraws, and
    // `offset.y` in particular carries the App's accumulated ground clamp.
    // The first version wrote the clip's body values into them, so an
    // unpinned playing clip read bodyHdg = 0 every frame and snapped the
    // object to +X; writing the gait bob into `offset.y` erased the ground
    // clamp's lift every frame and left walkers floating above the terrain.
    glm::vec3 bodyOffset { 0.f };
    glm::mat3 bodyRot { 1.f };
    // The procedural walk's cosmetic bob, separate from `bodyOffset` (which
    // belongs to clips and the animation studio) and from `offset.y` (which
    // the App's ground clamp accumulates in). Mixing either pair used to wipe
    // the clamp's lift every frame or seed a studio keyframe with a bob.
    float gaitBob = 0.f;
    // The body's lean INTO a turn (a roll about the forward axis, radians),
    // eased from the yaw rate. A turning quadruped banks into the corner;
    // without it a turn reads as a spin about a vertical pole.
    float turnLean = 0.f;
    // Scratch for the clip sample, so playback does not allocate each frame.
    std::vector<glm::mat3> clipLocalRot;

    // The runtime state.
    State state = State::Walk;
    float stateT = 0.f;       // the seconds in the current state
    float gait = 0.f;         // the gait phase (radians)
    float heading = 0.f;      // the wander heading (radians)
    // A heading the animal is TURNING TOWARD, at a limited rate. The
    // collision response sets it (a direction the animal must try) instead
    // of jumping the heading: a jump is applied EVERY frame while the
    // obstacle is still there, and the animal spins in place.
    // The yaw RATE (rad/s), eased: a turn starts and ends gently, like a body
    // with weight, instead of changing speed from one frame to the next.
    float yawVel = 0.f;
    // The yaw turned through so far, unwrapped (rad). A foot at a distance `s` from the
    // body's middle moves yawTotal * s relative to it, forwards on one side and backwards
    // on the other: the legs read this to step round correctly.
    float yawTotal = 0.f;
    // 0..1: how much the animal is turning, eased. Grazing it stands on four still legs,
    // but not while it swings round: then it takes small steps.
    float turnStep = 0.f;
    float headingTarget = 0.f;
    bool hasHeadingTarget = false;

    // THE ESCAPE-SCAN CACHE. When the footprint probe reports a collision,
    // the response samples 16 directions x 4 substeps - 64 more footprint
    // probes, each of them a store lookup plus a transform stack plus a
    // trilinear SDF fetch per micro object. Measured: ~0.19 ms a run, which
    // was ~90 % of this behaviour's whole per-frame cost (it ran on every
    // blocked frame, and a blocked animal sits still, so that is most of the
    // frames it is stuck for).
    //
    // The scan only picks a DIRECTION, so its answer goes stale exactly when
    // one of these changes: the pose moved, the body swung far enough that
    // the cached direction no longer means where it points, the cached
    // direction was reached (ask again), or time passed (the world can move
    // under a stationary animal). Nothing else is cached - the animation
    // itself is 0.006 ms a frame and is not worth pre-recording.
    bool scanValid = false;
    float scanAngle = 0.f;      // the cached escape heading (absolute rad)
    float scanClear = 0.f;      // its clearance in substeps; <= 0 = "graze"
    float scanAge = 1e9f;       // seconds since the scan was taken
    glm::vec3 scanOffset { 0.f }; // the pose it was taken at
    float scanHeading = 0.f;    // the heading it was taken at

    // EMBEDDED RECOVERY. A walker whose OWN footprint already overlaps solid
    // geometry cannot turn out of it: every candidate step lies inside the
    // same shape, and the old response pinned it to Graze forever. The App's
    // geometry oracle finds the nearest free pose and stores it here; update()
    // walks there (geometry-free, like the rest of this transform) while the
    // App suppresses the normal probe. Cleared on arrival, on reset, and by
    // pinPose so a screenshot is never on an escape path.
    bool escapeValid = false;
    glm::vec3 escapeTarget { 0.f };

    float wander = 0.f;       // the wander phase (drives the heading)
    float seed = 0.f;         // the per-object phase offset
    glm::vec3 anchor { 0.f }; // the placed AABB min (world), for diagnostics
    glm::vec3 offset { 0.f }; // the animated displacement from the placement
    // The WANDER HOME, as a displacement from the authored placement. It
    // starts at zero (the animal is placed at home) and moves to the pose an
    // embedded recovery reached: the pull must not drag the animal back into
    // the shape it just walked out of (an authored anchor can be INSIDE a
    // hollow trunk). Kept separate from `offset` because `offset` is also the
    // world transform - zeroing it would teleport the animal back.
    glm::vec3 homeOffset { 0.f };
    glm::mat3 rot { 1.f };    // the animated rotation about the pivot
    glm::vec3 pivot { 0.f };  // the rotation pivot (the bottom-centre)
    bool active = false;      // the layer asked for a behaviour

    // A PINNED graze blend (0 = standing, 1 = fully bowed), or -1 to take it
    // from the state machine. The deterministic pose hook sets it: the blend
    // otherwise depends on stateT and the object's seed, so a "grazing"
    // screenshot could not be reproduced.
    float grazeOverride = -1.f;

    // The SKELETON. The rig is DERIVED from the object's own voxels (so a
    // newly imported model animates too) and the gait below drives it by
    // ROLE, not by a hand-written bone list.
    MicroRig rig;
    // The per-bone transform, filled by animateBones(): the CHAINED rotation
    // and the translation that goes with it. A bone's transform is its
    // parent's composed with its own rotation about its joint, so a limb
    // follows the body it hangs off (without this the head keeps turning
    // about its rest joint while the body bows under it, and the neck tears
    // away from the shoulders).
    std::vector<glm::mat3> boneRot;
    std::vector<glm::vec3> boneXform;   // the translation of each transform
    std::vector<glm::vec3> boneJoint;

    // The transform the renderer applies: locomotion (offset/rot) with the
    // cosmetic body pose and the gait bob folded in. The body pose lives in
    // the object's own frame, so its translation is rotated by the heading:
    //   world = pivot + renderRot() * (p - pivot) + renderOffset()
    glm::vec3 renderOffset() const
    {
        return offset + glm::vec3(0.f, gaitBob, 0.f) + rot * bodyOffset;
    }
    glm::mat3 renderRot() const { return rot * bodyRot; }

    // Start (or clear, with nullptr) a clip. Resets the clip clock and picks
    // the locomotion stance from the clip's clock: a distance-clocked clip
    // travels, a time-clocked one performs in place.
    void startClip(const MicroClip* c);

    // Advance a DISTANCE-clocked clip by the displacement the collision
    // response actually accepted. A refused step therefore holds the clip
    // mid-stride instead of skating the legs in place.
    void advanceClipDistance(float metres);

    // Set the behaviour up for an object placed at `pos`. `seed` makes two
    // animals of the same kind behave differently (they do not graze in
    // lockstep and they do not turn the same way).
    void reset(glm::vec3 pos, float seed);

    // Advance by dt seconds and recompute the transform.
    void update(float dt);
    // The Spin / Soar part of update().
    void updateAirborne(float dt);

    // The STATE MACHINE's durations (seconds), one source for the timer AND
    // the bow blend. A grazer eats for a good stretch (12-20 s), walks 5-11 s;
    // shares `seed`, so two animals never graze in lockstep.
    float walkSeconds() const;
    float grazeSeconds() const;
    // The current graze bow (0 = standing, 1 = fully down). Respects a pinned
    // override, holds for a told-to-graze animal, and otherwise eases in and
    // out over the state's own duration. `update()` and `animateBones()` both
    // call this, so the neck cannot straighten while the state says Graze.
    float grazeBlend() const;

    // The GAIT: the legs swing in diagonal pairs, the head nods, the tail
    // sways. It is driven by the rig's roles, so it works on any rig - an
    // imported cat animates the same way an imported horse does.
    void animateBones();

    // Chain a set of LOCAL rotations into the composed boneRot/boneXform.
    // Parents must come before children (guaranteed by the rig's ordering).
    void composeBones(const std::vector<glm::mat3>& localRot);

    // PIN a pose: the transform, the gait phase and (optionally) the graze
    // blend, with no state machine and no wandering. A headless `--shot` of an
    // animated object is otherwise non-deterministic (the behaviour advances
    // with the frame clock before the shot), so a shader A/B has to freeze it
    // first.
    void pinPose(glm::vec3 offsetIn, float headingDeg, float gaitPhase,
                 float grazeBlend = 0.f);

    // The INVERSE of the animated transform: a world point (or a direction)
    // into the object's own frame. The pick needs it - a moving object is
    // picked where it IS, not where it was baked.
    glm::vec3 toLocal(glm::vec3 p) const;
    glm::vec3 dirToLocal(glm::vec3 d) const;
    // The forward transform: the object's own frame back into the world.
    glm::vec3 toWorld(glm::vec3 p) const;
};

} // namespace vf::voxel
