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

#include <cmath>
#include <functional>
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
    //   grazer [speed radius stride] [flock NAME] [curious]
    //     flock: keeps to the other animals of that flock, and runs when they run
    //     curious: comes over to look at someone who walks up quietly (a goat)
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
    // A CURIOUS animal walks up to someone who comes quietly, stops a little
    // short and looks; after a while it loses interest for a good while.
    bool curious = false;
    bool approaching = false; // walking over to him
    float approachYaw = 0.f;
    float interestLeft = 0.f; // seconds it still finds him interesting
    float boredLeft = 0.f;    // seconds before it may come over again

    // SOMEONE IS TALKING TO IT (game mode). A conversation hold: while it
    // lasts the object STANDS STILL and TURNS TO FACE the speaker - even
    // when a clip owns its stance (a seated actor turns where it sits), and
    // independently of the curiosity/distance rules above. The game
    // refreshes it every frame the dialogue plays; it expires on its own.
    // Call before update(), like notice().
    void converse(glm::vec2 to, float seconds = 0.25f);
    float talkLeft = 0.f;     // seconds the hold still lasts
    glm::vec2 talkTo { 0.f }; // from the object to the speaker (x, z)

    // THE FLOCK. Animals that share a flock name keep together: the wander
    // circles the others instead of a fixed home, a mate that comes too close
    // is given room, a grazer gets up and follows when the others move off,
    // and when one of them bolts the rest run too. The App fills this in
    // every frame (flockWith) before update().
    std::string flock;
    struct FlockView {
        int mates = 0;              // how many others it can see
        glm::vec2 toCentre { 0.f }; // from it to the others' middle (x, z)
        glm::vec2 toNearest { 0.f };
        float nearest = 1e9f;       // metres to the nearest mate
        bool mateWalking = false;   // one of the others is moving off
        bool mateFleeing = false;   // one of them has just bolted
        float mateFleeYaw = 0.f;
    } flockView;
    void flockWith(const FlockView& v);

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
    // Eye contact: a world-space point the head pitches toward while a
    // conversation hold is active (the App feeds the speaker's eyes and
    // clears it when the dialogue ends). Yaw comes from the heading.
    glm::vec3 lookEye { 0.f };
    bool hasLook = false;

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
    // The FIRST clip in the set is the manifest default (a seated actor's
    // pose). `clipReleased` records that the policy ended it for good, so a
    // micro reload (a prop picked up) does not put it back on. The App
    // carries it across reloads; the game's persistent "stood" intent is the
    // cross-process source of truth.
    bool clipReleased = false;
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
    // SLOPE FOLLOWING, fed by the App from the terrain (empty = flat ground):
    // `groundAt(x, z)` gives the terrain height at a world xz, and legIK then
    // plants each hoof on THAT surface instead of the rest plane. The slope
    // targets are the body pitch/roll that lays the rest plane onto the local
    // slope; update() eases the current tilt toward them. Without this a
    // rigid flat body can only touch a slope with its highest hoof — every
    // downhill hoof hovers by the slope's drop across the stance.
    std::function<float(float, float)> groundAt;
    float slopePitch = 0.f, slopeRoll = 0.f;
    float slopePitchTarget = 0.f, slopeRollTarget = 0.f;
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
    // Two legs: told to go somewhere behind, one steps round first and only
    // then sets off.
    bool pivoting = false;
    float setOff = 1.f; // 0 standing to turn .. 1 walking freely
    // The yaw turned through so far, unwrapped (rad). A foot at a distance `s` from the
    // body's middle moves yawTotal * s relative to it, forwards on one side and backwards
    // on the other: the legs read this to step round correctly.
    float yawTotal = 0.f;
    // 0..1: how much the animal is turning, eased. Grazing it stands on four still legs,
    // but not while it swings round: then it takes small steps.
    float turnStep = 0.f;
    float trot = 0.f;      // 0..1 eased: fleeing, the four-beat walk becomes a trot
    // 0..1 eased: how much the legs step. 1 while walking; standing, the legs
    // come to rest straight under the body instead of freezing mid-stride.
    float legMotion = 0.f;
    // 0..1 eased: a grazer shuffles on to the next tuft every few seconds,
    // head still down, a couple of slow steps.
    float grazeShuffle = 0.f;

    // THE FEET. A two-part leg (Leg + LowerLeg) is posed by reaching its hoof
    // to a target with a two-joint solve. A hoof on the ground is LOCKED to its
    // spot in the world until it lifts, so it cannot slide whatever the body
    // does (walk, turn, slow down, be stopped by a wall); a swinging hoof
    // travels from where it lifted to where the stance needs it to land.
    struct Foot {
        bool valid = false;   // the world positions below mean something
        bool stance = false;  // on the ground last frame
        glm::vec3 at { 0.f };     // planted: where (world)
        glm::vec3 liftAt { 0.f }; // swinging: where it left the ground (world)
        glm::vec3 home { 0.f };   // its neutral spot under the hip, last frame (world)
        glm::vec3 dir { 0.f, 0.f, 1.f }; // which way that spot is travelling (world, xz)
        glm::vec3 target { 0.f }; // where the hoof was sent, in the body's frame
        float cycle = 0.f;        // m its spot travels in one gait cycle (measured)
    };
    std::vector<Foot> feet;   // by bone index (the Leg's)
    bool footLock = true;     // off for a pinned pose: then the analytic stride
    float walkDrop = 0.f;     // m the body sinks while walking, so a planted leg can reach
    float footArm = 0.3f;     // mean distance of the feet from the body's middle (m)
    float footGait = 0.f;     // the gait phase legIK last saw
    float footDrop = 0.f;     // m the planted feet need the body lowered (legIK)
    float gaitLift = 0.f;     // the gait's own bob (m), before the sink
    // 0..1 eased: the gait clock has stopped (no walk, turn or shuffle), so a
    // foot caught in the air comes down where it stands.
    float clockIdle = 1.f;
    bool sideways = false; // a crab: it walks with its flank first
    float wag = 0.17f;     // Swim: how far the body beats from side to side (rad)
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
    // The stride the body is taking now (m a cycle): longer at a trot, short
    // while it shuffles on grazing.
    float strideNow() const
    {
        return stride * (1.f + 0.6f * trot) * (grazeShuffle > legMotion ? 0.6f : 1.f);
    }
    // How far the body is sunk for the stride (0..1 of walkDrop): walking, or
    // shuffling while it grazes.
    float dropFactor() const
    {
        const float base =
            std::min(1.f, std::max(legMotion * (1.f - grazeBlend()), grazeShuffle));
        // NOTE: a phase-shaped biped variant (pelvis sink varying over the
        // cycle) was tried 2026-12-12 and reverted the same day: constant
        // sink reads more upright/natural for her than the bobbing crouch
        // the shaped drop produced at long stride. Baseline behaviour wins.
        // The 0.55 cap keeps that upright CONSTANT sink at long stride:
        // the IK reach deficit is absorbed by knee flex (and the App ground
        // clamp) instead of by dropping the pelvis the full walkDrop.
        // 2026-12-13: a GENTLE phase term on top of the cap (sink peaks at
        // double support, eases at midstance) — ~2 cm bob at stride 1.24,
        // straighter passing legs, matched to the reference sheets. The
        // full-amplitude shape from Dec 12 stays reverted.
        if (rig.legCount == 2) {
            const float shape = 0.5f + 0.5f * std::cos(2.f * gait);
            return base * (0.50f + 0.22f * shape * shape * shape);
        }
        return base;
    }
    // Pose the two-part legs by reaching each hoof (animateBones' last step).
    void legIK(std::vector<glm::mat3>& localRot, const std::vector<int>& lowerOf,
               float stepping, glm::vec3 up, glm::vec3 fwd, glm::vec3 side,
               const std::function<glm::vec3(const MicroBone&)>& beatOf);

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

    // The leg-chain END tips (the hooves): rest positions and their posed
    // positions (the bone chain transforms applied, still in the anchored
    // frame — rot/offset NOT applied). The App's ground clamp compares these
    // against the terrain under each hoof: a posed AABB corner is NOT a hoof,
    // and rotating empty corners by the nearest bone (a grazing head, a
    // swinging leg) dips the phantom bottom decimetres below the real one.
    // Returns the count; 0 when the rig has no legs. Posed falls back to rest
    // until the bones have been posed once.
    int hoofTips(std::vector<glm::vec3>& restOut, std::vector<glm::vec3>& posedOut) const;
};

} // namespace vf::voxel
