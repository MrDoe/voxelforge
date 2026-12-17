// micro_objects.cpp - load "role":"micro" layers into SEPARATE micro SVO worlds.
//
// A micro layer is a high-detail object authored on its OWN fine lattice (a 30
// cm vase at 5 mm voxels). It is deliberately NOT merged into the world record
// set: the world lattice is fixed at 0.1 m and merging would quantise the object
// away. Instead each micro layer becomes its own SVO world (micro_svo.hpp) that
// MicroSvoPass owns and renders as a GPU overlay.
//
// What is loaded, and where it lives:
//   manifest "role":"micro" -> MicroField -> MicroWorld -> MicroSvoPass
// The world path never sees any of it: no VoxelField, no ChunkStore, no SVO
// pool, no live-edit overlay. A carve through the base world cannot disturb it,
// and it cannot be resampled onto the world lattice by accident (guarded in
// layered_world.cpp).
#include "game/player.hpp"
#include "app/app.hpp"
#include "game/walk_path.hpp"

#include "voxel/parallel_for.hpp"
#include "voxel/glb_mesh.hpp"
#include "voxel/micro_mesh.hpp"
#include "voxel/surfelize.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <spdlog/spdlog.h>

namespace vf {
namespace app {

bool App::setMicroBehaviour(const std::string& file, const std::string& command,
                             float speed)
{
    // Tell a micro object what to do: "run", "walk", "graze", "stop". It is
    // how the AI drives the animal ("let the alpaca run") and how a user
    // would do it from a panel.
    //
    // The file may be a manifest file ("micro/alpaca.vxw") or a layer NAME
    // ("alpaca") - the assistant knows the name, the app knows the file.
    for (size_t i = 0; i < m_microBehaviours.size(); ++i) {
        const std::string& layerFile = m_microOccluders[i].layerFile;
        const std::string stem = layerFile.substr(layerFile.find_last_of('/') + 1);
        const std::string name = stem.substr(0, stem.find_last_of('.'));
        if (layerFile != file && name != file)
            continue;
        vf::voxel::MicroBehaviour& b = m_microBehaviours[i];
        if (command == "run") {
            b.command = vf::voxel::MicroBehaviour::Command::Walk;
            b.speed = std::max(0.05f, speed > 0.f ? speed : b.speed * 2.5f);
        } else if (command == "walk") {
            b.command = vf::voxel::MicroBehaviour::Command::Walk;
            if (speed > 0.f)
                b.speed = speed;
        } else if (command == "graze" || command == "eat" || command == "grass") {
            b.command = vf::voxel::MicroBehaviour::Command::Graze;
        } else if (command == "stop" || command == "stand" || command == "halt") {
            b.command = vf::voxel::MicroBehaviour::Command::Stop;
        } else if (command == "auto" || command.empty()) {
            b.command = vf::voxel::MicroBehaviour::Command::Auto;
        } else {
            return false;
        }
        spdlog::info("micro: '{}' -> {} (speed {:.2f} m/s)", layerFile, command,
                     double(b.speed));
        return true;
    }
    return false;
}

namespace {

struct FreezePose {
    glm::vec3 offset { 0.f };
    float headingDeg = 0.f;
    float gait = 0.f;
    float graze = 0.f;
    // The CLIP's own clock, in seconds. A clip-driven object (the alpaca
    // plays graze/walk clips) ignores gait/graze entirely, so pinning the
    // transform alone still leaves the POSE advancing with the frame clock -
    // i.e. a shader A/B on a clip-driven object had no way to hold still. The
    // 7th field pins it; 0 is the clip's first frame.
    float clipTime = 0.f;
    bool hasClipTime = false;
};

// VF_TEST_BEHAVIOUR_FREEZE="name:dx,dy,dz:headingDeg:gait[:graze[:clipTime]][;...]"
//
// `clipTime` pins the CLIP's clock. A clip-driven object ignores gait/graze
// (the clip poses the bones), so without it the pose keeps advancing with the
// frame clock and even a pinned transform is not a fixed image.
//
// A headless `--shot` of an ANIMATED micro object is NOT deterministic: the
// behaviour advances with the frame clock (the step is clamped to 0.1 s) for
// every frame before the shot, so two runs of the identical binary differ by
// tens of thousands of pixels. That makes a shader A/B on the alpaca pose
// noise. Pinning the transform, the gait phase and the graze blend makes the
// render exact.
const std::map<std::string, FreezePose>& freezePoses()
{
    static std::map<std::string, FreezePose> poses;
    static const bool once = [] {
        const char* spec = std::getenv("VF_TEST_BEHAVIOUR_FREEZE");
        if (!spec || !*spec)
            return true;
        const std::string all(spec);
        size_t pos = 0;
        while (pos < all.size()) {
            size_t end = all.find(';', pos);
            if (end == std::string::npos)
                end = all.size();
            const std::string item = all.substr(pos, end - pos);
            pos = end + 1;
            char name[64] = {};
            float x = 0.f, y = 0.f, z = 0.f, hd = 0.f, gait = 0.f, graze = 0.f;
            float ct = 0.f;
            const int got = std::sscanf(item.c_str(), "%63[^:]:%f,%f,%f:%f:%f:%f:%f",
                                        name, &x, &y, &z, &hd, &gait, &graze, &ct);
            if (got >= 5) {
                FreezePose p;
                p.offset = glm::vec3(x, y, z);
                p.headingDeg = hd;
                p.gait = gait;
                p.graze = got >= 6 ? graze : 0.f;
                p.hasClipTime = got >= 7;
                p.clipTime = ct;
                poses[name] = p;
            }
        }
        return true;
    }();
    (void)once;
    return poses;
}

} // namespace

void App::sophiaFace(vf::voxel::MicroBehaviour& b, float dt)
{
    // Speech: the mixer's current line, or the test hook outside the game
    // (VF_TEST_SOPHIA_SPEAK forces a speaking loop for headless captures).
    std::string line;
    float level = -1.f;
    if (m_game.active) {
        auto mix = m_game.audio.mixer();
        line = mix->speaking();
        level = mix->speakingLevel();
    }
    if (getenv("VF_TEST_SOPHIA_SPEAK"))
        line = "voice:test_sophia";
    if (line != m_sophiaLine) {
        m_sophiaLine = line;
        m_sophiaLineT = 0.f;
    }
    m_sophiaLineT += dt;
    float env = 0.f;
    if (m_sophiaLine.find("sophia") != std::string::npos && level >= 0.f) {
        env = std::sqrt(level); // the recording itself, quiet syllables lifted
    } else if (m_sophiaLine.find("sophia") != std::string::npos) {
        // Syllable-ish envelope with phrase gaps (deterministic; the mixer
        // exposes speaking() but no RMS getter).
        const float t = m_sophiaLineT;
        if (std::fmod(t, 3.4f) < 2.9f)
            env = std::clamp(0.55f + 0.45f * std::sin(t * 12.7f) *
                                          std::sin(t * 5.3f + 1.7f),
                             0.f, 1.f);
    }
    m_jawAngle += (env * 0.30f - m_jawAngle) * std::min(1.f, dt * 16.f);
    // test hook: hold the mouth at a given opening for headless captures
    static const char* const hold = getenv("VF_TEST_SOPHIA_JAW");
    if (hold)
        m_jawAngle = std::clamp(float(std::atof(hold)), 0.f, 0.5f);
    // (jaw angle itself is applied in-shader; see glb_mesh.vert)
    // Gaze: pursue the camera with saccade jitter; blink by squashing the
    // eye bones about their joints in anchored-frame Y.
    m_saccadeT -= dt;
    auto nextRand = [&]() {
        m_saccadeSeed = m_saccadeSeed * 1664525u + 1013904223u;
        return float(m_saccadeSeed >> 8) / 16777216.f;
    };
    if (m_saccadeT <= 0.f) {
        m_saccadeT = 1.6f + nextRand() * 2.2f;
        m_saccadeOff = glm::vec2((nextRand() - 0.5f) * 0.35f,
                                  (nextRand() - 0.5f) * 0.22f);
    }
    m_blinkT -= dt;
    if (m_blinkT <= 0.f) {
        m_blinkT = 2.8f + nextRand() * 2.8f;
        m_blinkPhase = 0.22f;
    }
    float lid = 1.f;
    if (m_blinkPhase > 0.f) {
        m_blinkPhase -= dt;
        const float u = std::clamp(1.f - std::max(m_blinkPhase, 0.f) / 0.22f, 0.f, 1.f);
        lid = 1.f - 0.85f * std::sin(u * 3.14159f);
    }
    // Gaze angles in world terms (the shader applies them in rest space;
    // her behaviour rotation is yaw-only, so the angles carry over), from
    // her head to the camera (+ saccade offset), smoothed pursuit.
    glm::vec3 headA = 0.5f * (m_microOccluders[size_t(m_sophiaMicro)].aabbMin +
                              m_microOccluders[size_t(m_sophiaMicro)].aabbMax);
    for (const auto& bone : b.rig.bones)
        if (bone.name == "head") {
            headA = bone.a;
            break;
        }
    const glm::vec3 headW = b.toWorld(headA);
    // While she speaks, hold eye contact: shrink the saccade wander so the
    // gaze stays on the speaker's face instead of roaming.
    const float gazeAmp =
        (!line.empty() && line.find("sophia") != std::string::npos) ? 0.3f : 1.f;
    const glm::vec3 toCam = m_camera.pos +
                            glm::vec3(m_saccadeOff.x, m_saccadeOff.y, 0.f) * gazeAmp -
                            headW;
    float yawT = 0.f, pitchT = 0.f;
    const float wl = glm::length(toCam);
    if (wl > 1e-4f) {
        const glm::vec3 d = toCam / wl;
        const glm::vec3 fwdW = glm::normalize(b.rot * b.rig.forward);
        const float crossY = fwdW.z * d.x - fwdW.x * d.z;
        const float dotH = fwdW.x * d.x + fwdW.z * d.z;
        yawT = std::clamp(std::atan2(crossY, dotH), -0.32f, 0.32f);
        pitchT = std::clamp(std::asin(std::clamp(d.y, -1.f, 1.f)), -0.2f, 0.2f);
    }
    const float sm = std::min(1.f, dt * 9.f);
    m_gazeYaw += (yawT - m_gazeYaw) * sm;
    m_gazePitch += (pitchT - m_gazePitch) * sm;
    // test hook: "yaw,pitch[,lid]" holds the eyes there for headless captures
    static const char* const look = getenv("VF_TEST_SOPHIA_GAZE");
    if (look) {
        float y = 0.f, p = 0.f, open = 1.f;
        if (std::sscanf(look, "%f,%f,%f", &y, &p, &open) >= 2) {
            m_gazeYaw = y;
            m_gazePitch = p;
            lid = open;
        }
    }
    // test hook: the dry model from the start, for captures
    static const bool dryHook = getenv("VF_TEST_SOPHIA_DRY") != nullptr;
    const bool dry = dryHook || (m_game.active && m_game.state.has("sophia:dry"));
    m_microSvoPass.setGlbVariant(size_t(m_sophiaMicro), dry);
    if (size_t(m_sophiaMicro) < m_furIndexOfMicro.size() && m_furIndexOfMicro[size_t(m_sophiaMicro)] >= 0)
        m_furPass.setWorldHidden(size_t(m_furIndexOfMicro[size_t(m_sophiaMicro)]), !dry);
    // SMILING. She smiles while what she has just said is cheerful, and, once
    // she is fond of him, now and then for a moment when he is close and she
    // looks at him.
    if (m_game.active && m_game.chatLog.size() != m_sophiaChatSeen) {
        static const char* const cheer[] = {
            "haha", "glad", "happy", "love", "thank", "great", "wonderful", "lovely", "nice",
            "fun", "laugh", "smile", "beautiful", "perfect", "sweet", "delight", "yay", ":)",
            "good to", "well done", "brilliant", "amazing", "hehe", "of course!" };
        for (size_t i = m_sophiaChatSeen; i < m_game.chatLog.size(); ++i) {
            const auto& [who, text] = m_game.chatLog[i];
            if (who != "Sophia")
                continue;
            std::string low = text;
            for (char& c : low)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            for (const char* w : cheer)
                if (low.find(w) != std::string::npos) {
                    m_sophiaSmileFor = std::max(m_sophiaSmileFor, 2.5f + float(text.size()) / 14.f);
                    break;
                }
        }
        m_sophiaChatSeen = m_game.chatLog.size();
    }
    m_sophiaSmileFor = std::max(0.f, m_sophiaSmileFor - dt);
    m_sophiaGlance = std::max(0.f, m_sophiaGlance - dt);
    m_sophiaGlanceIn -= dt;
    const bool fond = m_game.active && (m_game.state.has("love:warm") || m_game.state.has("love:close") ||
                                        m_game.state.has("love:inlove"));
    if (fond && m_sophiaGlanceIn <= 0.f && glm::length(toCam) < 3.5f && std::fabs(m_gazeYaw) < 0.25f) {
        m_sophiaGlance = 1.8f + 1.6f * nextRand();
        m_sophiaGlanceIn = (m_game.state.has("love:inlove") ? 9.f : 18.f) + 14.f * nextRand();
    }
    float smileWant = m_sophiaSmileFor > 0.f ? 1.f : (m_sophiaGlance > 0.f ? 0.45f : 0.f);
    static const char* const smileHook = getenv("VF_TEST_SOPHIA_SMILE");
    if (smileHook)
        smileWant = std::clamp(float(std::atof(smileHook)), 0.f, 1.f);
    m_sophiaSmile += (smileWant - m_sophiaSmile) * std::min(1.f, dt * (smileWant > m_sophiaSmile ? 5.f : 2.5f));
    if (smileHook)
        m_sophiaSmile = smileWant;
    m_microSvoPass.setFaceSmile(size_t(m_sophiaMicro), m_sophiaSmile);
    m_microSvoPass.setFaceAnim(size_t(m_sophiaMicro),
                               glm::vec4(m_jawAngle, m_gazeYaw, m_gazePitch, lid));
    // Hair wind: scenery wind direction into rest space (her behaviour
    // rotation is yaw-only), scaled to a tip displacement in the shader.
    if (m_windStrength > 0.f) {
        const float a = glm::radians(m_windHeadingDeg);
        const glm::vec3 windW(std::cos(a), 0.f, std::sin(a));
        const glm::vec3 windRest = glm::transpose(b.rot) * windW;
        m_microSvoPass.setFaceWind(size_t(m_sophiaMicro),
                                   glm::vec4(windRest * (m_windStrength * 0.06f), 1.f));
    }
}


void App::updateMicroBehaviours(float dt)
{
    // VF_TRACE_BEHAVIOUR cost accounting: cumulative milliseconds per frame
    // bucket, printed every 600 frames. The animation's own maths is a
    // fraction of a percent; the collision probing around it is not, so
    // measure it rather than guess.
    static double cScan = 0, cAnim = 0, cUpload = 0, cProbe = 0;
    static long cFrames = 0, cProbeCalls = 0, cScanRuns = 0, cBlocked = 0;
    // Which staleness test asked for the rescan (a rescan can trip several).
    static long cRNever = 0, cRMove = 0, cRSwing = 0, cRArrive = 0, cRAge = 0;
    // getenv() walks environ; measured 1.01 % of CPU when these ran per
    // frame (and two of them ran before the `m_frameIdx == 0` gate that
    // makes them once-per-run diagnostics). Read each once per process.
    static const bool costTrace = getenv("VF_TRACE_BEHAVIOUR") != nullptr;
    static const bool noFurAnim = getenv("VF_FUR_NOANIM") != nullptr;
    static const bool furStat = getenv("VF_TEST_FUR_STAT") != nullptr;
    static const bool traceRig = getenv("VF_TRACE_RIG") != nullptr;
    static const bool traceNav = getenv("VF_TRACE_NAV") != nullptr;
    auto nowMs = []() {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };

    // The autonomous behaviours, once per frame. Each one produces a
    // transform (an offset and a rotation about the pivot) and the micro
    // pass applies it when the field is sampled - so a walk costs no
    // re-bake and the object keeps its exact geometry.
    //
    // A behaviour is SUSPENDED while the user manipulates that object (a
    // staged move or a staged rotation): then the transform is the user's,
    // not the animal's.
    std::string shut; // the door group heard falling shut this frame

    // GAME: is a dialogue playing? The game's own notion is the voice line
    // being said plus the authored messages still on screen. Both advance in
    // updateGame, so this reads last frame's state - one frame is nothing.
    const bool dialoguePlaying =
        m_game.active && (m_game.audio.mixer()->speaking() != "" ||
                          !m_game.messages.empty());

    // THE FLOCKS: what each flock animal sees of the others, from last
    // frame's poses (the order of the loop below must not matter).
    {
        std::vector<vf::voxel::MicroBehaviour::FlockView> views(m_microBehaviours.size());
        for (size_t i = 0; i < m_microBehaviours.size(); ++i) {
            const auto& b = m_microBehaviours[i];
            if (!b.active || b.flock.empty() ||
                b.kind != vf::voxel::MicroBehaviour::Kind::Grazer)
                continue;
            const glm::vec3 me = b.pivot + b.offset;
            glm::vec2 sum(0.f);
            auto& v = views[i];
            for (size_t j = 0; j < m_microBehaviours.size(); ++j) {
                const auto& o = m_microBehaviours[j];
                if (j == i || !o.active || o.flock != b.flock)
                    continue;
                const glm::vec3 d3 = (o.pivot + o.offset) - me;
                const glm::vec2 d(d3.x, d3.z);
                const float dist = glm::length(d);
                if (dist > 25.f)
                    continue; // out of sight: a flock on the far side is another flock
                ++v.mates;
                sum += d;
                if (dist < v.nearest) {
                    v.nearest = dist;
                    v.toNearest = d;
                }
                if (dist < 8.f && o.state == vf::voxel::MicroBehaviour::State::Walk &&
                    o.legMotion > 0.5f && o.fleeLeft <= 0.f)
                    v.mateWalking = true;
                // only a fright that has just begun spreads, so it cannot echo
                // back and forth between two animals
                if (dist < 10.f && o.fleeLeft > 2.4f) {
                    v.mateFleeing = true;
                    v.mateFleeYaw = o.fleeYaw;
                }
            }
            if (v.mates > 0)
                v.toCentre = sum / float(v.mates);
        }
        for (size_t i = 0; i < m_microBehaviours.size(); ++i)
            if (!m_microBehaviours[i].flock.empty())
                m_microBehaviours[i].flockWith(views[i]);
    }

    for (size_t i = 0; i < m_microBehaviours.size(); ++i) {
        vf::voxel::MicroBehaviour& b = m_microBehaviours[i];
        if (!b.active)
            continue;
        // sophiaWalkTo marks navigation ownership when it steers her this
        // frame (order, fire seat or ignition steering). Reset before either
        // steering branch below gets a chance to set it again.
        if (int(i) == m_sophiaMicro) {
            m_game.mind.navDriving = false;
            m_game.mind.navWantWalk = false;
        }
        // Studio mode: while a CLIP is being edited the animal stays put (the
        // clip drives the bones by its own clock, in place). Without one it
        // does what the studio's action buttons say (studioStep) and moves.
        if (m_studio.active && b.clip && b.clipActive) {
            b.command = vf::voxel::MicroBehaviour::Command::Stop;
            b.frozen = true;
        } else {
            b.frozen = false;
        }
        // Studio mode: while a CLIP is being edited the animal stays put (the
        // clip drives the bones by its own clock, in place). Without one it
        // does what the studio's action buttons say (studioStep) and moves.
        if (m_studio.active && b.clip && b.clipActive) {
            b.command = vf::voxel::MicroBehaviour::Command::Stop;
            b.frozen = true;
        } else {
            b.frozen = false;
        }
        // A pinned pose wins over both the state machine and the user's
        // manipulation: it exists so a render is exactly reproducible. It
        // does NOT skip the ground clamp below - a pinned pose still stands
        // on the terrain, and the clamp is deterministic for a fixed offset.
        bool frozen = false;
        {
            const auto& poses = freezePoses();
            if (!poses.empty() && i < m_microOccluders.size()) {
                std::string stem = m_microOccluders[i].layerFile;
                const size_t slash = stem.find_last_of('/');
                if (slash != std::string::npos)
                    stem = stem.substr(slash + 1);
                if (stem.size() > 4)
                    stem.resize(stem.size() - 4);
                const auto fit = poses.find(stem);
                if (fit != poses.end()) {
                    // The clip's clock is pinned BEFORE pinPose, because
                    // pinPose poses the bones from it. A clock pinned past
                    // the clip's end finishes it — including a LOOPING clip
                    // (the beach sit): pinPose only releases one-shots, so
                    // without this the frozen pose is the clip's loop pose
                    // at every gait value (identical shots for gait
                    // 0/pi/2/pi — measured). An explicit pin past the end
                    // means "pose by gait", so release here too.
                    if (fit->second.hasClipTime) {
                        b.clipTime = fit->second.clipTime;
                        if (b.clip && b.clipActive &&
                            fit->second.clipTime >= b.clip->length - 1e-4f) {
                            b.startClip(nullptr);
                            b.clipReleased = true;
                        }
                    }
                    b.pinPose(fit->second.offset, fit->second.headingDeg,
                              fit->second.gait, fit->second.graze);
                    frozen = true;
                }
            }
        }

        // The fur pass has its OWN table, so the coat's index is the micro
        // world's index mapped through the fur mapping (-1 when that object
        // grows no coat).
        const int fi = (i < m_furIndexOfMicro.size()) ? m_furIndexOfMicro[i] : -1;
        const bool held = !frozen && (m_moveStaged || m_rotationStaged);
        if (held) {
            if (fi >= 0)
                m_furPass.setWorldAnimation(size_t(fi), glm::vec3(0.f),
                                            glm::mat3(1.f), glm::vec3(0.f), false);
            m_microSvoPass.setWorldAnimation(i, glm::vec3(0.f), glm::mat3(1.f),
                                             b.pivot, false);
            continue;
        }

        // A rotor or a flyer meets neither the ground nor obstacles.
        if (b.kind != vf::voxel::MicroBehaviour::Kind::Grazer) {
            const float was = b.swing;
            const glm::mat3 wasRot = b.rot;
            if (!frozen)
                b.update(dt);
            // a door waits rather than closing on the player
            if (b.kind == vf::voxel::MicroBehaviour::Kind::Hinge && b.swing != was &&
                m_game.active &&
                vf::game::boxBlocked(
                    [this, i](const glm::vec3& p) { return microFieldSolidAt(i, p); },
                    m_game.player.pos, m_game.data.player.radius,
                    m_game.data.player.height)) {
                b.swing = was;
                b.rot = wasRot;
            }
            // one thud for all the leaves that close together
            if (b.kind == vf::voxel::MicroBehaviour::Kind::Hinge && m_game.active &&
                was > 0.f && b.swing <= 0.f && b.group != shut) {
                shut = b.group;
                m_game.audio.play("barn_shut");
            }
            b.animateBones();
            m_microSvoPass.setWorldAnimation(
                i, b.renderOffset(), b.rot, b.pivot, true,
                b.kind == vf::voxel::MicroBehaviour::Kind::Hinge);
            if (!b.boneRot.empty())
                m_microSvoPass.setBoneRotations(i, b.boneRot, b.boneXform);
            if (fi >= 0)
                m_furPass.setWorldAnimation(size_t(fi), b.renderOffset(), b.rot, b.pivot, true);
            continue;
        }

        // Snapshot the pose before update(): the state machine advances
        // regardless, but a REFUSED step must not move the animal (and must
        // not advance the gait, or the feet skate in place against a wall).
        const glm::vec3 prevOffset = b.offset;
        const float prevHeading = b.heading;
        const float prevGait = b.gait;
        if (!frozen) {
            if (m_game.active) { // an animal sees the player on its own level
                const glm::vec3 to = m_game.player.pos - (b.pivot + b.offset);
                const glm::vec2 flat(to.x, to.z);
                if (std::abs(to.y) < 2.0f)
                    b.notice(flat, m_game.running);
                // AN ORDER (hers or the player's) owns her feet: see
                // sophia_mind.cpp.
                // (only her own voice holds her up - a note on screen does not)
                // Read first, in a statement of its own: mixer() holds the audio
                // lock until its expression ends, and she plays sounds herself.
                const bool herVoice =
                    int(i) == m_sophiaMicro &&
                    m_game.audio.mixer()->speaking().find("sophia") != std::string::npos;
                const bool minded =
                    int(i) == m_sophiaMicro && sophiaMindSteer(i, b, dt, herVoice);
                // THE CONVERSATION. The character the dialogue belongs to
                // (the manifest layer named "sophia") holds still and faces
                // the speaker while a line sounds or a message is on screen -
                // even while a clip owns her stance (the opening sit).
                if (int(i) == m_sophiaMicro &&
                    !minded && (dialoguePlaying || m_game.chatting) &&
                    glm::length(flat) < 8.0f) {
                    // Sophia turns her whole body only when her neck cannot.
                    bool round = int(i) != m_sophiaMicro;
                    if (!round && !(b.clip && b.clipActive)) {
                        const float off =
                            std::remainder(std::atan2(flat.x, flat.y) - b.heading, 6.28318531f);
                        m_game.mind.turning = vf::game::turnsBody(off, m_game.mind.turning);
                        round = m_game.mind.turning;
                    }
                    if (round)
                        b.converse(flat);
                    // Eye contact: the head pitches toward the speaker's
                    // eyes while she speaks (cleared when the dialogue ends).
                    b.lookEye = m_camera.pos;
                    b.hasLook = true;
                } else if (int(i) == m_sophiaMicro &&
                           glm::length(flat) < 4.f && std::abs(to.y) < 1.5f) {
                    // Passing near him: glance over (head yaw+pitch in the
                    // behaviour), even mid-stride on an order.
                    b.lookEye = m_camera.pos;
                    b.hasLook = true;
                } else if (int(i) == m_sophiaMicro) {
                    b.hasLook = false;
                }
                // FIRE SIT: while the fire burns, Sophia keeps it — she
                // walks over and sits at the pit, beside the player when he
                // sits there (as close as the pit allows), else at her own
                // seat on the approach side, facing the flames; when the
                // fire dies (or he stands) she rises through her stand clip.
                // Steering is App-side (heading target + walker response).
                const bool benchSeat = m_game.data.fire.seatY > 0.f;
                const std::string seatClip = benchSeat ? "bench" : "sit";
                if (int(i) == m_sophiaMicro && m_game.active && !herVoice &&
                    !minded && !m_game.chatting && m_game.data.fire.enabled &&
                    m_game.state.fireBurns() &&
                    (m_game.sitting || m_game.state.has("done:sophia_talk"))) {
                    const glm::vec3 firePos = m_game.data.fire.pos;
                    const glm::vec3 centre0 =
                        0.5f * (m_microOccluders[i].aabbMin + m_microOccluders[i].aabbMax);
                    const glm::vec3 cur = centre0 + b.offset;
                    glm::vec2 spot;
                    if (m_game.sitting) {
                        glm::vec2 toFire(m_game.sitPos.x - firePos.x,
                                         m_game.sitPos.z - firePos.z);
                        const float fl = glm::length(toFire);
                        toFire = fl > 1e-4f ? toFire / fl : glm::vec2(1.f, 0.f);
                        glm::vec2 lat(-toFire.y, toFire.x);
                        if (glm::dot(lat, glm::vec2(cur.x, cur.z) -
                                              glm::vec2(m_game.sitPos.x,
                                                        m_game.sitPos.z)) < 0.f)
                            lat = -lat;
                        spot = glm::vec2(m_game.sitPos.x + lat.x * 0.62f,
                                         m_game.sitPos.z + lat.y * 0.62f);
                    } else if (benchSeat) {
                        spot = glm::vec2(firePos.x, firePos.z) +
                               m_game.data.fire.seatDir * (m_game.data.fire.radius + 0.45f);
                    } else {
                        glm::vec2 fromFire(cur.x - firePos.x, cur.z - firePos.z);
                        if (glm::length(fromFire) < 1e-4f)
                            fromFire = glm::vec2(0.f, 1.f);
                        fromFire = glm::normalize(fromFire);
                        const float r = m_game.data.fire.radius + 0.55f;
                        spot = glm::vec2(firePos.x + fromFire.x * r,
                                         firePos.z + fromFire.y * r);
                    }
                    const float dist =
                        glm::length(glm::vec2(cur.x, cur.z) - spot);
                    const bool seatedHere = m_game.sophiaFireSit && b.clip &&
                                            b.clipActive && b.clip->name == seatClip;
                    auto findClip = [&](const char* nm) {
                        const vf::voxel::MicroClip* found = nullptr;
                        if (i < m_microClips.size())
                            for (const auto& c : m_microClips[i])
                                if (c->name == nm) {
                                    found = c.get();
                                    break;
                                }
                        return found;
                    };
                    if (seatedHere) {
                        // the first time she sits at the fire her hair dries;
                        // the flag goes into the save
                        const auto& fire = m_game.data.fire;
                        if (fire.drySeconds > 0.f &&
                            !m_game.state.has("sophia:dry") &&
                            (m_game.sophiaDrying += dt) >= fire.drySeconds) {
                            m_game.state.flags.insert("sophia:dry");
                            if (!fire.dryMessage.empty())
                                gameMessage(fire.dryMessage);
                            spdlog::info("game: sophia's hair has dried");
                        }
                        b.converse(glm::vec2(firePos.x, firePos.z) -
                                   glm::vec2(cur.x, cur.z));
                        // the last of the way onto the seat, eased
                        const float k = std::min(1.f, dt * 4.f);
                        b.offset.x += (spot.x - cur.x) * k;
                        b.offset.z += (spot.y - cur.z) * k;
                    } else if (dist < 0.85f) {
                        if (const vf::voxel::MicroClip* sit = findClip(seatClip.c_str())) {
                            b.startClip(sit);
                            m_game.sophiaFireSit = true;
                            spdlog::info("game: sophia sits by the fire");
                        }
                    } else if (b.clip && b.clipActive && b.clip->name == "sit") {
                        // Seated somewhere else (the beach): stand first.
                        b.startClip(findClip("stand"));
                        b.clipReleased = true;
                    } else {
                        // round whatever is between, not straight at it
                        m_game.sophiaSteering = true;
                        sophiaWalkTo(i, b, dt, spot, 0.6f);
                    }
                } else if (int(i) == m_sophiaMicro &&
                           (m_game.sophiaFireSit || m_game.sophiaSteering) &&
                           !m_game.chatting && !herVoice && !minded) {
                    if (m_game.sophiaFireSit) {
                        const vf::voxel::MicroClip* stand = nullptr;
                        if (i < m_microClips.size() && !benchSeat) // off a log: just up
                            for (const auto& c : m_microClips[i])
                                if (c->name == "stand") {
                                    stand = c.get();
                                    break;
                                }
                        b.startClip(stand);
                        spdlog::info("game: sophia rises from the fire");
                    }
                    // Steering that never arrived (the player stood first)
                    // must not leak Command::Walk forever.
                    m_game.sophiaFireSit = false;
                    m_game.sophiaSteering = false;
                    b.hasHeadingTarget = false;
                    if (b.command == vf::voxel::MicroBehaviour::Command::Walk)
                        b.command = vf::voxel::MicroBehaviour::Command::Auto;
                }
                // GETTING UP. A `stage:"stand"` effect (gameUse) recorded
                // the intent; once the talking is over she stands. The stand
                // clip is an authored one-shot motion primitive; without one
                // the stance simply hands back to the gait.
                if (int(i) == m_sophiaMicro && !dialoguePlaying &&
                    !m_game.sophiaFireSit &&
                    m_game.state.has("stood:" + m_microOccluders[i].layerFile) &&
                    b.clip && b.clipActive && b.clip->name == "sit") {
                    const vf::voxel::MicroClip* stand = nullptr;
                    if (i < m_microClips.size())
                        for (const auto& c : m_microClips[i])
                            if (c->name == "stand") {
                                stand = c.get();
                                break;
                            }
                    const std::string was = b.clip->name;
                    b.startClip(stand);
                    b.clipReleased = true;
                    spdlog::info("micro: '{}' {} ({})",
                                 m_microOccluders[i].layerFile,
                                 stand ? "stands up" : "released its clip",
                                 was);
                }
            }
            // FIRST-PERSON BODY: pin this behaviour to the player. The feed
            // runs before update() so the gait poses from the speed actually
            // walked (the previous frame's final transform — behaviours
            // update before the game moves the player, and the render lands
            // on the camera either way).
            if (m_game.active &&
                m_microOccluders[i].layerFile ==
                    "../../assets/models/player_body.glb") {
                const vf::voxel::MicroOccluder& oc = m_microOccluders[i];
                const glm::vec3 size = oc.aabbMax - oc.aabbMin;
                const glm::vec3 cRel(0.5f * size.x, 0.f, 0.5f * size.z);
                const glm::vec3 fwd = m_camera.forward();
                b.heading = std::atan2(fwd.x, fwd.z);
                b.hasHeadingTarget = false;
                const float hy = b.heading;
                const glm::mat3 Ry(glm::vec3(std::cos(hy), 0.f, -std::sin(hy)),
                                   glm::vec3(0.f, 1.f, 0.f),
                                   glm::vec3(std::sin(hy), 0.f, std::cos(hy)));
                // seated a little behind the eyes: the chest must never stand
                // in the forward view, and looking down still finds it
                constexpr float kBehindEyes = 0.22f;
                b.offset = m_game.player.pos - oc.aabbMin - Ry * cRel -
                           glm::vec3(std::sin(hy), 0.f, std::cos(hy)) * kBehindEyes;
                static float lastWalked = -1.f;
                const float walked = m_game.player.walked;
                const float speedInst =
                    (lastWalked >= 0.f && dt > 1e-4f && walked >= lastWalked)
                        ? (walked - lastWalked) / dt
                        : 0.f;
                lastWalked = walked;
                if (m_game.sitting) {
                    b.command = vf::voxel::MicroBehaviour::Command::Stop;
                    // hips on the ground, so the folded legs lie below the view
                    // (on a log: hips on its top, which is where he stands)
                    const bool bench = m_game.data.fire.seatY > 0.f &&
                                       glm::distance(glm::vec2(m_game.sitPos.x, m_game.sitPos.z),
                                                     glm::vec2(m_game.data.fire.pos.x,
                                                               m_game.data.fire.pos.z)) < 3.f;
                    b.offset.y -= bench ? 0.84f : 0.62f;
                    {
                        b.poseRot.assign(b.rig.bones.size(), glm::mat3(1.f));
                        auto setPose = [&](const char* nm, glm::vec3 deg) {
                            for (size_t bi = 0; bi < b.rig.bones.size(); ++bi)
                                if (b.rig.bones[bi].name == nm)
                                    b.poseRot[bi] = vf::voxel::boneEulerMatrix(
                                        b.rig.bones[bi].role ==
                                                vf::voxel::BoneRole::Knee
                                            ? deg * 0.5f
                                            : deg);
                        };
                        // Floor sit, legs crossed: thighs forward+out, shins
                        // folded back under, hands resting toward the knees.
                        setPose("thigh_l", bench ? glm::vec3(-104.f, -8.f, 0.f)
                                                 : glm::vec3(-95.f, -38.f, 14.f));
                        setPose("thigh_r", bench ? glm::vec3(-104.f, 8.f, 0.f)
                                                 : glm::vec3(-95.f, 38.f, -14.f));
                        setPose("shin_l", glm::vec3(bench ? 104.f : 128.f, 0.f, 0.f));
                        setPose("shin_r", glm::vec3(bench ? 104.f : 128.f, 0.f, 0.f));
                        setPose("foot_l", glm::vec3(-18.f, 0.f, 0.f));
                        setPose("foot_r", glm::vec3(-18.f, 0.f, 0.f));
                        setPose("spine", glm::vec3(9.f, 0.f, 0.f));
                        setPose("chest", glm::vec3(7.f, 0.f, 0.f));
                        setPose("neck", glm::vec3(2.f, 0.f, 0.f));
                        setPose("head", glm::vec3(-12.f, 0.f, 0.f));
                        setPose("upperarm_l", glm::vec3(-34.f, 0.f, 8.f));
                        setPose("upperarm_r", glm::vec3(-34.f, 0.f, -8.f));
                        setPose("forearm_l", glm::vec3(-42.f, 0.f, 0.f));
                        setPose("forearm_r", glm::vec3(-42.f, 0.f, 0.f));
                        b.poseActive = true;
                    }
                } else {
                    const bool moving =
                        speedInst > 0.15f && m_game.player.onGround;
                    // standing still, hold the body upright: left to itself a
                    // grazer's idle bends it forward, into the eyes
                    b.poseActive = !moving;
                    if (!moving)
                        b.poseRot.assign(b.rig.bones.size(), glm::mat3(1.f));
                    b.command = moving
                                    ? vf::voxel::MicroBehaviour::Command::Walk
                                    : vf::voxel::MicroBehaviour::Command::Stop;
                    if (moving) {
                        b.speed = std::clamp(speedInst, 0.2f, 6.f);
                        b.stride = std::clamp(speedInst * 0.55f, 0.7f, 1.7f);
                    }
                }
                // Swimming/climbing: the camera IS the body then, own limbs
                // would block the view — sink it out of sight.
                static const bool hidden = [] {
                    const char* e = getenv("VF_FP_BODY");
                    return e && e[0] == '0';
                }();
                if (hidden || m_game.player.inWater || m_game.player.onTrunk ||
                    m_game.player.climbing)
                    b.offset.y -= 60.f;
            }
            if (m_game.active && int(i) == m_sophiaMicro)
                sophiaStance(b, dt);
            b.update(dt);
            // How long the cached escape answer has stood unanswered.
            b.scanAge += dt;
            // Her footsteps: one soft step per stride-half travelled, the
            // surface family read under her feet like the player's.
            if (int(i) == m_sophiaMicro && m_game.active &&
                b.state == vf::voxel::MicroBehaviour::State::Walk) {
                SophiaMind& mind = m_game.mind;
                mind.stepAccum += std::hypot(b.offset.x - prevOffset.x,
                                             b.offset.z - prevOffset.z);
                const float stepLen = std::max(0.3f, 0.5f * b.stride);
                if (mind.stepAccum >= stepLen) {
                    mind.stepAccum = 0.f;
                    std::string family = "wood"; // on a small object / indoors
                    const glm::vec3 feetPos(b.pivot.x + b.offset.x,
                                            b.pivot.y + b.renderOffset().y,
                                            b.pivot.z + b.offset.z);
                    const vf::game::CellQuery query = gameCellQuery();
                    for (float depth = 0.05f; depth <= 0.25f; depth += 0.1f) {
                        const glm::ivec3 c =
                            vf::game::cellOf(feetPos - glm::vec3(0.f, depth, 0.f));
                        const vf::game::DigCell cell = query(c.x, c.y, c.z);
                        if (!cell.solid)
                            continue;
                        if (const vf::game::SurfaceDef* s =
                                m_game.data.surface(cell.mat))
                            family = s->sound;
                        break;
                    }
                    m_game.audio.mixer()->playAt(
                        "step_" + family,
                        vf::audio::Place { feetPos, 2.f, 25.f }, 0.55f);
                }
            }
        }

        // OBSTACLE RESPONSE. The behaviour itself has no notion of geometry
        // (it is a pure transform), so the collision lives here: a candidate
        // step that overlaps a world object or another micro object is
        // withdrawn, and the heading is turned toward the first free retry.
        // If every retry is blocked the animal stops to graze, which is also
        // the only state that cannot walk into the obstacle next frame.
        const double tObst0 = costTrace ? nowMs() : 0.0;
        double probeMs = 0.0;
        bool blockedNow = false;
        int whyNow = 0; // 1 water, 2 world object cell, 3 another micro object
        const bool navOwned = int(i) == m_sophiaMicro && m_game.mind.navDriving;
        if (!frozen && i < m_microFields.size() &&
            m_microOccluders[i].layerFile !=
                "../../assets/models/player_body.glb") {
            // (the first-person body is pinned to the player by the feed
            // above; obstacle withdrawal/escape would fight it every frame)
            // Sophia under navigation uses the SAME body radius and height
            // band as her path planner (walk_path), so the search, the
            // reactive steering and this movement gate agree. Off-path she
            // falls back to the animal's circumscribed footprint.
            blockedNow =
                navOwned ? sophiaFootprintBlocked(int(i), b.offset, m_game.mind.navStepUp,
                                                  &whyNow)
                         : microFootprintBlocked(int(i), b.offset, &whyNow);
            if (costTrace) {
                probeMs = nowMs() - tObst0;
                cProbe += probeMs;
                ++cProbeCalls;
            }
        }
        if (blockedNow) {
            if (costTrace)
                ++cBlocked;
            // EMBEDDED RECOVERY. Probe the pose the animal is STANDING in. If
            // that is blocked too, turning cannot help: every candidate step
            // lies inside the same shape. The old response then pinned Graze
            // with stateT = 0 on EVERY blocked frame, so a goat spawned inside
            // a hollow tree trunk treadmilled there forever (measured on
            // LighthouseIsle: goat_1 at (-17.19, 1.1, -12.03) inside the barn
            // tree's interior, 181/181 frames blocked, 0 m travelled). Find
            // the nearest free pose and hand it to the behaviour, which walks
            // there; the refused step is withdrawn. This must come BEFORE the
            // scan: all 16 scan directions start inside the obstacle.
            if (!frozen && i < m_microFields.size() &&
                i < m_microOccluders.size() && !b.escapeValid &&
                (navOwned ? sophiaFootprintBlocked(int(i), prevOffset,
                                                   m_game.mind.navStepUp, nullptr)
                          : microFootprintBlocked(int(i), prevOffset))) {
                glm::vec3 target;
                if (microNearestFreeOffset(int(i), prevOffset, target, 3.0f,
                                           navOwned, m_game.mind.navStepUp)) {
                    b.escapeValid = true;
                    b.escapeTarget = target;
                    b.state = vf::voxel::MicroBehaviour::State::Walk;
                    b.scanValid = false;
                    spdlog::info("micro: '{}' embedded at ({:+.2f},{:+.2f},"
                                 "{:+.2f}); walking out to ({:+.2f},{:+.2f})",
                                 m_microOccluders[i].layerFile,
                                 double(b.offset.x), double(b.offset.y),
                                 double(b.offset.z), double(target.x),
                                 double(target.z));
                }
                // Do not accept the step into solid: the recovery starts from
                // the pose the animal actually occupied.
                b.offset = prevOffset;
                b.gait = prevGait;
            }
            if (b.escapeValid) {
                // The recovery owns the pose this frame: update() already
                // stepped toward the free spot. Do not withdraw, scan or
                // graze - the App re-probes the pose next frame, and a free
                // verdict ends the recovery.
            } else if (navOwned) {
                // Sophia's path follower owns the heading. Movement collision
                // only refuses the step and reports it; running the generic
                // scatter scan here made two controllers fight (heading
                // toward the path vs the scan target = in-place jitter).
                const glm::vec3 attempted = b.offset;
                b.offset = prevOffset;
                b.gait = prevGait;
                if (m_game.mind.navWantWalk)
                    m_game.mind.pathBlocked = true;
                if (traceNav)
                    spdlog::info("nav: step refused why={} attempted ({:.2f},{:.2f},{:.2f}) "
                                 "prev ({:.2f},{:.2f},{:.2f}) heading {:.2f} target {:.2f} "
                                 "hasTarget={}",
                                 whyNow, double(attempted.x), double(attempted.y),
                                 double(attempted.z), double(prevOffset.x),
                                 double(prevOffset.y), double(prevOffset.z), double(b.heading),
                                 double(b.headingTarget), b.hasHeadingTarget ? 1 : 0);
            } else {
            // The animal is touching something. It must TURN AWAY, and the
            // turn must be a TARGET, not a jump: a jump is applied on every
            // frame while the obstacle is still there, so the heading
            // advanced +1.2 rad EVERY FRAME and the animal span in place -
            // which is what the flickering and the "moving too fast" turned
            // out to be. With a target the animal swings round at a limited
            // rate and walks off once it faces clear ground.
            //
            // The scan's LATER rungs are the animal's own FOOTPRINT, not the
            // frame's: with a frame step of a fraction of a millimetre in a
            // headless run, rungs that close all give the same verdict and the
            // scan could not tell a clear corridor from a blocked one. The
            // FIRST rung is deliberately the frame's step - see below.
            const float step = std::max(b.speed * std::min(dt, 0.1f), 0.55f);
            // Withdraw the refused step FIRST: everything below starts from
            // where the animal actually is, not from where it wished to be.
            b.offset = prevOffset;
            // Keep the gait moving slowly so the legs don't freeze mid-turn.
            b.gait = prevGait + step * 0.5f;

            // RE-RUN THE CLEARANCE SCAN ONLY WHEN ITS ANSWER CAN BE WRONG.
            // The scan is 64 footprint probes and cost ~0.19 ms - by far the
            // most expensive thing this function does - while it only ever
            // picks a DIRECTION. Its answer is stale when the pose moved
            // (the footprint is a circumscribed cylinder around the offset,
            // so the offset is the only thing that moves it), when the body
            // has swung far enough that the cached absolute angle no longer
            // means "where I point now", when the cached direction was
            // reached (then ask again from here), or when it has timed out
            // (the world can change under a still animal).
            const float moved =
                std::hypot(b.offset.x - b.scanOffset.x,
                           b.offset.z - b.scanOffset.z);
            float swung = b.heading - b.scanHeading;
            while (swung > 3.14159265f) swung -= 6.28318531f;
            while (swung < -3.14159265f) swung += 6.28318531f;
            // "We are AT the direction we picked and still stuck": the cached
            // answer has been used up, so ask again. Measured against the
            // heading rather than against hasHeadingTarget, because the
            // unblocked branch below clears that flag on every free frame -
            // keying the rescan off it collapsed the throttle back into a
            // rescan per blocked frame.
            float arrivedAt = b.scanAngle - b.heading;
            while (arrivedAt > 3.14159265f) arrivedAt -= 6.28318531f;
            while (arrivedAt < -3.14159265f) arrivedAt += 6.28318531f;
            const bool arrived =
                b.scanClear > 0.f && std::abs(arrivedAt) <= 0.20f;
            const bool needNever = !b.scanValid;
            const bool needMove = moved > 0.25f;
            const bool needSwing = std::abs(swung) > 0.6f;
            const bool needArrive = arrived;
            const bool needAge = b.scanAge > 0.4f;
            if (needNever || needMove || needSwing || needArrive || needAge) {
                if (costTrace) {
                    ++cScanRuns;
                    cRNever += needNever ? 1 : 0;
                    cRMove += needMove ? 1 : 0;
                    cRSwing += needSwing ? 1 : 0;
                    cRArrive += needArrive ? 1 : 0;
                    cRAge += needAge ? 1 : 0;
                }
                constexpr int N = 16;
                float clears[N] = {};
                float bestClear = -1.f;
                float bestAngle = prevHeading;
                int bestK = 0;
                // The first rung is the FRAME'S OWN STEP, and that is
                // load-bearing. Measured 2026-10-25 (VF_TRACE_BEHAVIOUR): the
                // animal stood in free space (`hereBlocked=false`), the step
                // 3 mm ahead was inside a world object (`stepWhy=2`), and the
                // scan - whose first rung was at 0.5*step = 0.275 m - still
                // called that direction clear for the whole 1.1 m. So k=0
                // won, the target equalled the current heading, the heading
                // never turned, the refused step was withdrawn every frame,
                // and the animal sat in a limit cycle until the state machine
                // happened to choose Graze. Testing the position the animal
                // will ACTUALLY occupy next frame makes k=0's verdict equal
                // the probe's verdict, so a refused step always loses and the
                // animal turns toward a direction whose near field is free.
                const float fstep = b.speed * std::min(dt, 0.1f);
                for (int k = 0; k < N; ++k) {
                    const float a =
                        prevHeading + (float(k) / float(N)) * 6.28318531f;
                    // How far can we step in this direction before hitting?
                    float clear = 0.f;
                    for (int s = 0; s <= 4; ++s) {
                        const float d = (s == 0) ? fstep
                                                 : step * float(s) * 0.5f;
                        glm::vec3 cand = prevOffset;
                        cand.x += std::sin(a) * d;
                        cand.z += std::cos(a) * d;
                        if (microFootprintBlocked(int(i), cand))
                            break;
                        clear = float(s + 1);
                    }
                    clears[k] = clear;
                    if (clear > bestClear) {
                        bestClear = clear;
                        bestAngle = a;
                        bestK = k;
                    }
                }
                if (costTrace && cScanRuns <= 60) {
                    // Trace only: is the spot we are STANDING on blocked too,
                    // or only the few millimetres we tried to advance? That is
                    // the difference between "already inside the obstacle" and
                    // "a hair's breadth from it" - and if we are standing free
                    // while stepping 3 mm forward is blocked, no amount of
                    // turning can ever clear the step.
                    int whyHere = 0;
                    const bool hereBlocked =
                        microFootprintBlocked(int(i), prevOffset, &whyHere);
                    spdlog::info(
                        "rescan#{:d} k={} clear={} clears={:.0f}{:.0f}{:.0f}"
                        "{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}{:.0f}"
                        "{:.0f}{:.0f}{:.0f}{:.0f}{:.0f} heading={:+.3f} "
                        "stepWhy={} hereBlocked={} hereWhy={} "
                        "at=({:+.3f},{:+.3f},{:+.3f})",
                        int(cScanRuns), bestK, bestClear, clears[0], clears[1],
                        clears[2], clears[3], clears[4], clears[5], clears[6],
                        clears[7], clears[8], clears[9], clears[10],
                        clears[11], clears[12], clears[13], clears[14],
                        clears[15], double(prevHeading), whyNow, hereBlocked,
                        whyHere, double(b.offset.x), double(b.offset.y),
                        double(b.offset.z));
                }
                b.scanValid = true;
                b.scanAngle = bestAngle;
                b.scanClear = bestClear;
                b.scanOffset = prevOffset;
                b.scanHeading = prevHeading;
                b.scanAge = 0.f;
            }

            // APPLY the decision, cached or fresh - the same writes a fresh
            // scan would make, so a throttled animal behaves like a scanned
            // one, only cheaper. Re-asserting it on every blocked frame also
            // keeps stateT pinned in Graze exactly as before, so a cached
            // graze cannot expire halfway round the obstacle.
            if (b.scanClear > 0.f) {
                // Convert to a relative turn, wrapped.
                float d = b.scanAngle - b.heading;
                while (d > 3.14159265f) d -= 6.28318531f;
                while (d < -3.14159265f) d += 6.28318531f;
                b.headingTarget = b.heading + d;
                b.hasHeadingTarget = true;
                // The head leads the turn.
                b.headTurn = glm::clamp(d, -0.8f, 0.8f);
            } else {
                b.hasHeadingTarget = false;
                b.state = vf::voxel::MicroBehaviour::State::Graze;
                b.stateT = 0.0f;
            }
            } // !b.escapeValid
        } else {
            b.hasHeadingTarget = false;
            b.escapeValid = false;
            // The cache is NOT dropped here. It is the whole point of the
            // throttle: a turning animal alternates free/blocked frames (the
            // probe position moves every frame), so invalidating on every
            // free frame collapsed the throttle back to a rescan per blocked
            // frame - measured: 775 rescans over 2400 frames, i.e. no better
            // than the 832 it replaced. The three staleness tests above are
            // what expire it: a still world expires with scanAge (0.4 s), a
            // moving pose with `moved`, a turning body with `swung`.
        }
        const double tObst1 = costTrace ? nowMs() : 0.0;
        if (costTrace)
            cScan += tObst1 - tObst0 - probeMs;

        // Pose-aware ground clamp: animate the bones FIRST so the clamp can
        // account for a swinging leg that dips below the rest bottom (the
        // animal's feet must not sink into the terrain). The bone transforms
        // are in the ANCHORED frame and independent of the locomotion offset,
        // so re-running animateBones after the clamp would be identical.
        // SLOPE FEED. A legged `followGround` walker gets the terrain under
        // its hooves BEFORE the bones are posed: groundAt makes legIK plant
        // each hoof on its own ground, and the slope targets (the terrain
        // gradient across the stance, recomputed every frame) tilt the body
        // onto the local slope — eased inside update(), so this frame's pose
        // uses last frame's tilt and the targets apply from the next. Without
        // it a rigid flat body touches a slope with only its highest hoof.
        // Skipped for a frozen (pinned) pose, whose determinism is the point.
        // (The studio target needs no exemption: with no world loaded every
        // terrainTopAt sample is invalid and both the targets and legIK's
        // groundY fall back to the flat plane; with --anim-world the terrain
        // is real and the feed is correct there too.)
        {
            const bool slopeWanted = b.followGround && !frozen;
            // Sophia walks indoors: her ground is whatever she stands ON
            // (stairs, gallery floors), not only the heightfield — the
            // terrain-only feed sank her through every floor above it.
            const bool isSophia = int(i) == m_sophiaMicro;
            const float supportNearY = b.pivot.y + b.offset.y;
            const int sophiaIdx = int(i);
            const auto topAt = [this, isSophia, supportNearY, sophiaIdx](float x, float z) {
                return isSophia ? supportTopAt(x, z, supportNearY, sophiaIdx)
                                : terrainTopAt(x, z);
            };
            b.groundAt =
                slopeWanted ? std::function<float(float, float)>(topAt)
                            : std::function<float(float, float)>();
            b.slopePitchTarget = 0.f;
            b.slopeRollTarget = 0.f;
            if (slopeWanted && !b.rig.bones.empty()) {
                thread_local std::vector<glm::vec3> restTips, posedTips;
                const int nh = b.hoofTips(restTips, posedTips);
                glm::vec3 fwdR = b.rig.forward;
                const float fl = glm::length(fwdR);
                if (nh > 0 && fl > 1e-4f) {
                    fwdR /= fl;
                    glm::vec3 sideR = glm::cross(b.rig.up, fwdR);
                    const float sl = glm::length(sideR);
                    if (sl > 1e-4f) {
                        sideR /= sl;
                        float halfL = 0.f, halfW = 0.f;
                        for (const glm::vec3& t : restTips) {
                            const glm::vec3 d = t - b.rig.center;
                            halfL = std::max(halfL, std::abs(glm::dot(d, fwdR)));
                            halfW = std::max(halfW, std::abs(glm::dot(d, sideR)));
                        }
                        if (halfL > 0.05f && halfW > 0.03f) {
                            const float yaw =
                                b.heading + (b.sideways ? 1.5707963f : 0.f);
                            const glm::vec3 fwdW(std::sin(yaw), 0.f, std::cos(yaw));
                            const glm::vec3 sideW(std::cos(yaw), 0.f, -std::sin(yaw));
                            const float cx = b.pivot.x + b.offset.x;
                            const float cz = b.pivot.z + b.offset.z;
                            const float gF = topAt(cx + fwdW.x * halfL,
                                                   cz + fwdW.z * halfL);
                            const float gB = topAt(cx - fwdW.x * halfL,
                                                   cz - fwdW.z * halfL);
                            const float gS = topAt(cx + sideW.x * halfW,
                                                   cz + sideW.z * halfW);
                            const float gO = topAt(cx - sideW.x * halfW,
                                                   cz - sideW.z * halfW);
                            if (gF > -1e8f && gB > -1e8f && gS > -1e8f && gO > -1e8f) {
                                b.slopePitchTarget =
                                    std::clamp(-std::atan2(gF - gB, 2.f * halfL),
                                               -0.35f, 0.35f);
                                b.slopeRollTarget =
                                    std::clamp(std::atan2(gS - gO, 2.f * halfW),
                                               -0.35f, 0.35f);
                            }
                        }
                    }
                }
            }
        }
        b.animateBones();
        // GROUND CLAMP. A grazing animal stands on the terrain. For a legged
        // rig the clamp is PER-HOOF (below): each posed hoof bottom against
        // the terrain under itself, tightest constraint wins. `followGround`
        // walkers correct BOTH ways - an animal authored a little above the
        // heightfield must settle onto it, not hover - and do so gently so a
        // step in the terrain eases the body instead of snapping it.
        // `offset.y` is the locomotion channel: it is NOT reset by the gait
        // bob (which lives in `bodyOffset`), so this correction accumulates
        // across frames. A rig with no legs (a rigid scuttler) keeps the
        // older AABB rule: lowest posed AABB corner to the highest corner
        // ground, which is exact for a single rigid box.
        // On the log her height comes from the log, not from her feet or from
        // what the footprint's corners happen to touch.
        const vf::game::FireDef& fire = m_game.data.fire;
        const bool onBench = int(i) == m_sophiaMicro && m_game.sophiaFireSit &&
                             fire.seatTop > 0.f && b.clip && b.clipActive &&
                             b.clip->name == "bench";
        if (onBench) {
            // the clip is made for feet `seatY` under the top (its body key
            // lowers her from there; a last step's pelvis sink is taken out)
            const float seat = fire.seatTop - fire.seatY - b.pivot.y - b.gaitBob;
            b.offset.y += (seat - b.offset.y) * std::min(1.f, dt * 4.f);
        }
        if (!onBench && i < m_microFields.size() && i < m_microOccluders.size()) {
            const vf::voxel::MicroField& f = m_microFields[i];
            const vf::voxel::MicroOccluder& o = m_microOccluders[i];
            if (f.size3() > 0 && f.solidMax.x >= f.solidMin.x) {
                // solidMin/Max EXCLUDE the grid's air margin; adding origin +
                // worldOffset turns them into metres in the world.
                const glm::vec3 grid = o.worldOffset + f.origin;
                const glm::vec3 lo = grid + glm::vec3(f.solidMin) * f.voxel;
                const glm::vec3 hi =
                    grid + glm::vec3(f.solidMax + 1) * f.voxel;
                // PER-HOOF GROUND CONTACT, the normal path for a legged
                // walker: each hoof's posed bottom (tip minus the skirt below
                // the joint, measured against the rest AABB bottom `lo.y`, so
                // at rest every hoof bottom IS lo.y) against the terrain under
                // itself; offset.y moves by the tightest constraint. A lifted
                // swing hoof never binds. The rule this replaces — lowest
                // posed AABB corner vs highest corner ground — held the isle's
                // sheep and goats 0.2–0.6 m in the air (VF_TRACE_GROUND,
                // measured 2026-12-09): the corners are EMPTY points, and
                // rotating them by their nearest bone (a grazing head chain, a
                // swinging leg) drags the phantom bottom decimetres below any
                // real hoof, while the highest AABB corner sits beyond the
                // stance on ground no hoof ever stands on.
                bool hoofClamped = false;
                {
                    thread_local std::vector<glm::vec3> restTips, posedTips;
                    const int nh = b.hoofTips(restTips, posedTips);
                    float deficit = -1e9f, clearMin = 1e9f, clearMax = -1e9f;
                    for (int k = 0; k < nh; ++k) {
                        const float skirt = restTips[size_t(k)].y - lo.y;
                        const glm::vec3 w =
                            b.rot * (posedTips[size_t(k)] - b.pivot) + b.pivot;
                        const float g =
                            int(i) == m_sophiaMicro
                                ? supportTopAt(w.x + b.offset.x, w.z + b.offset.z,
                                               w.y - skirt + b.renderOffset().y, int(i))
                                : terrainTopAt(w.x + b.offset.x, w.z + b.offset.z);
                        if (g <= -1e8f)
                            continue;
                        const float clear =
                            (w.y - skirt + b.renderOffset().y) - g;
                        clearMin = std::min(clearMin, clear);
                        clearMax = std::max(clearMax, clear);
                        deficit = std::max(deficit, 0.002f - clear);
                    }
                    if (deficit > -1e8f) {
                        hoofClamped = true;
                        float applied = 0.f;
                        if (b.followGround)
                            applied = std::clamp(deficit, -0.02f, 0.03f);
                        else if (deficit > 0.f)
                            applied = std::min(deficit, 0.03f);
                        b.offset.y += applied;
                        static const bool traceHoof =
                            getenv("VF_TRACE_GROUND") != nullptr;
                        if (traceHoof && b.followGround) {
                            static int seen[512] = {};
                            if (i < 512 && (++seen[i] % 60) == 0)
                                spdlog::info(
                                    "ground[{}] '{}' hoof deficit={:+.3f} applied={:+.3f} "
                                    "hoofClear[min={:+.3f} max={:+.3f} n={}] gaitBob={:+.3f} "
                                    "slope=({:+.3f},{:+.3f}) state={} off.y={:+.3f}",
                                    i, o.layerFile, double(deficit), double(applied),
                                    double(clearMin + applied), double(clearMax + applied),
                                    nh, double(b.gaitBob), double(b.slopePitch),
                                    double(b.slopeRoll), int(b.state), double(b.offset.y));
                        }
                    }
                }
                if (!hoofClamped) {
                const bool isSophiaClamp = int(i) == m_sophiaMicro;
                const float clampNearY = b.renderOffset().y + lo.y;
                const auto groundXZ = [&](float x, float z) {
                    return isSophiaClamp ? supportTopAt(x, z, clampNearY, int(i))
                                         : terrainTopAt(x, z);
                };
                float ground =
                    groundXZ(0.5f * (lo.x + hi.x) + b.offset.x,
                             0.5f * (lo.z + hi.z) + b.offset.z);
                const float xs[2] = { lo.x + b.offset.x, hi.x + b.offset.x };
                const float zs[2] = { lo.z + b.offset.z, hi.z + b.offset.z };
                for (float x : xs)
                    for (float z : zs)
                        ground = std::max(ground, groundXZ(x, z));
                if (ground > -1e8f) {
                    // Pose-aware bottom: transform the 8 corners of the rest
                    // solid AABB by their nearest bone + the behaviour
                    // rotation, so a swinging leg that dips below the rest
                    // bottom is caught (feet must not sink or slide).
                    float posedLowest = lo.y;
                    if (!b.rig.bones.empty()) {
                        float minY = 1e9f;
                        for (int cx = 0; cx < 2; ++cx)
                            for (int cy = 0; cy < 2; ++cy)
                                for (int cz = 0; cz < 2; ++cz) {
                                    glm::vec3 c(
                                        lo.x + (cx ? (hi.x - lo.x) : 0.f),
                                        lo.y + (cy ? (hi.y - lo.y) : 0.f),
                                        lo.z + (cz ? (hi.z - lo.z) : 0.f));
                                    // The rig's joints and the bone transforms
                                    // are in the ANCHORED frame (the loader
                                    // shifted the derived rig by worldOffset).
                                    // `lo`/`hi` are already world metres, so
                                    // keep them there: converting c back to
                                    // the field's local frame made the
                                    // nearest-bone test pick an arbitrary bone
                                    // and posedLowest read ~0 instead of the
                                    // animal's real base height - the clamp
                                    // then "lifted" a walker that was already
                                    // standing on the terrain.
                                    int bn = 0;
                                    float bd = 1e9f;
                                    for (int k = 0; k < (int)b.rig.bones.size(); ++k) {
                                        const glm::vec3 ab =
                                            b.rig.bones[size_t(k)].b -
                                            b.rig.bones[size_t(k)].a;
                                        const float t = glm::clamp(
                                            glm::dot(c - b.rig.bones[size_t(k)].a, ab) /
                                                glm::max(glm::dot(ab, ab), 1e-12f),
                                            0.0f, 1.0f);
                                        const float d = glm::length(
                                            c - (b.rig.bones[size_t(k)].a + ab * t));
                                        if (d < bd) {
                                            bd = d;
                                            bn = k;
                                        }
                                    }
                                    glm::vec3 posed =
                                        b.boneRot[size_t(bn)] * c +
                                        b.boneXform[size_t(bn)];
                                    glm::vec3 world =
                                        b.rot * (posed - b.pivot) + b.pivot;
                                    minY = std::min(minY, world.y);
                                }
                        if (minY < 1e8f)
                            posedLowest = minY;
                    }
                    const float bottom = b.renderOffset().y + posedLowest;
                    if (b.followGround) {
                        // both ways, gently: a walker on a slope neither
                        // sinks in nor floats off it
                        const float need = ground + 0.002f - bottom;
                        b.offset.y += std::clamp(need, -0.02f, 0.03f);
                    } else if (ground > bottom) {
                        // Rate-limit the lift so a sudden step in the terrain
                        // (a slope under the footprint) eases the body up
                        // instead of snapping it - snapping reads as a jump.
                        // Lift-only: a dip is never a fall, and an authored
                        // platform height survives.
                        const float need = ground - bottom + 0.002f;
                        const float cap = 0.03f; // m per frame
                        b.offset.y += std::min(need, cap);
                    }
                    // VF_TRACE_GROUND: what the clamp SERVED vs what the hooves
                    // actually got. `ground` is the max over the rest AABB's
                    // corners and `posedLowest` the lowest posed AABB corner -
                    // neither is a hoof. Compare both against the posed leg
                    // tips and the terrain under each, and the hover (or sink)
                    // decomposes into corner-max vs phantom-corner terms.
                    static const bool traceGround = getenv("VF_TRACE_GROUND") != nullptr;
                    if (traceGround && b.followGround) {
                        static int seen[512] = {};
                        if (i < 512 && (++seen[i] % 60) == 0) {
                            float hoofMin = 1e9f, hoofMax = -1e9f;
                            int hooves = 0;
                            for (size_t k = 0; k < b.rig.bones.size(); ++k) {
                                const auto& rb = b.rig.bones[k];
                                const bool lower = rb.role == vf::voxel::BoneRole::LowerLeg;
                                bool isParent = false;
                                if (rb.role == vf::voxel::BoneRole::Leg)
                                    for (const auto& ob : b.rig.bones)
                                        if (ob.role == vf::voxel::BoneRole::LowerLeg &&
                                            ob.parent == int(k))
                                            isParent = true;
                                if (!lower && !(rb.role == vf::voxel::BoneRole::Leg && !isParent))
                                    continue;
                                if (k >= b.boneRot.size() || k >= b.boneXform.size())
                                    continue;
                                const glm::vec3 posed = b.boneRot[k] * rb.b + b.boneXform[k];
                                const glm::vec3 w = b.rot * (posed - b.pivot) + b.pivot;
                                const float g = terrainTopAt(w.x + b.offset.x, w.z + b.offset.z);
                                if (g <= -1e8f)
                                    continue;
                                const float clear =
                                    w.y + b.renderOffset().y - g;
                                hoofMin = std::min(hoofMin, clear);
                                hoofMax = std::max(hoofMax, clear);
                                ++hooves;
                            }
                            spdlog::info(
                                "ground[{}] '{}' groundMax={:+.3f} lo.y={:+.3f} "
                                "posedLowest={:+.3f} phantom={:+.3f} bottomGround={:+.3f} "
                                "hoofClear[min={:+.3f} max={:+.3f} n={}] gaitBob={:+.3f} "
                                "state={} off.y={:+.3f}",
                                i, o.layerFile, double(ground), double(lo.y),
                                double(posedLowest), double(lo.y - posedLowest),
                                double(b.renderOffset().y + posedLowest - ground),
                                hooves ? hoofMin : 0.0, hooves ? hoofMax : 0.0, hooves,
                                double(b.gaitBob), int(b.state), double(b.offset.y));
                        }
                    }
                }
                } // !hoofClamped (the AABB fallback above)
            }
        }
        if (costTrace)
            cAnim += nowMs() - tObst1;
        if (costTrace)
            spdlog::info("behaviour {} frame {} offset=({:+.4f},{:+.4f},{:+.4f}) "
                         "heading={:+.2f} gait={:+.2f} state {}",
                         i, m_frameIdx, double(b.offset.x), double(b.offset.y),
                         double(b.offset.z), double(b.heading), double(b.gait),
                         int(b.state));
        const double tUp0 = costTrace ? nowMs() : 0.0;
        // The RENDERED offset, not `offset`: legIK plants hooves in the
        // renderOffset frame (toWorld/toLocal fold the gait bob in), so
        // uploading bare `offset` here rendered every walking hoof
        // |gaitBob| above its planted spot — the sink the legs were posed
        // for never reached the screen.
        m_microSvoPass.setWorldAnimation(i, b.renderOffset(), b.rot, b.pivot, true);
        // The SKELETON's bones: the gait drives them, and the pass rewrites
        // their rotations (the segments and the joints stay as they were
        // uploaded). Sophia's face augments hers in place first (jaw/gaze).
        if (int(i) == m_sophiaMicro)
            sophiaFace(b, dt);
        m_microSvoPass.setBoneRotations(i, b.boneRot, b.boneXform);
        // The COAT follows the walk: the behaviour moves the animal, and a
        // coat left in the rest pose would hang in the air where the animal
        // used to be.
        if (fi >= 0 && !noFurAnim) {
            m_furPass.setWorldAnimation(size_t(fi), b.renderOffset(), b.rot, b.pivot, true);
            // Per-bone: the bones' transforms are in the WORLD frame (the rig
            // was shifted by the layer's offset); the fur cards live in the
            // object's LOCAL frame. The translation must be converted with
            // the rotation applied: t_local = R*frame + t_world - frame.
            //
            // NOTE the two indices: `fi` is the FUR row (only objects that
            // grow a coat get one) and `i` is the MICRO world. They differ as
            // soon as a furless object precedes the furry one - the vase and
            // urn are micro worlds 0/1, the alpaca is 2 but fur row 0 - so
            // indexing the field with `fi` reads ANOTHER OBJECT's frame and
            // throws the whole coat metres away from the body.
            const glm::vec3 frame =
                m_microFields[size_t(i)].origin +
                m_microOccluders[size_t(i)].worldOffset;
            std::vector<glm::vec3> xformLocal = b.boneXform;
            for (size_t k = 0; k < xformLocal.size() && k < b.boneRot.size(); ++k)
                xformLocal[k] = b.boneRot[k] * frame + b.boneXform[k] - frame;
            m_furPass.setBoneRotations(size_t(fi), b.boneRot, xformLocal);
        }
        // DIAGNOSTIC (VF_TEST_FUR_STAT=1, frame 0 only): measures the rule
        // the SHADER uses on the POSED surface, and how far that rule moves
        // the fur's texture coordinate when the animal MOVES.
        //
        // The texture is sampled at the point UN-BONED into the rest pose
        // (microBoneAt -> microUnbone), so the fur stays glued to the skin
        // only if the bone rule is stable. The shader's rule un-bones the
        // POSED point with EACH bone's own transform and measures the result
        // against THAT bone's rest segment, then takes the nearest.
        //
        // This probe poses each exposed rest cell by its REST-POSE owner (the
        // bone whose segment is nearest the cell at rest - the truth), then
        // reports three comparisons:
        //   shader    - the shader rule's bone flips and texture drift against
        //               the rest assignment;
        //   old rule  - the same for the retired "nearest REST segment to the
        //               POSED point" rule (it reclassifies what the pose moved);
        //   walk A->B - the shader rule's bone flips and texture drift between
        //               the pinned pose and the same pose a quarter stride
        //               later - FUR SLIDE WHILE THE ANIMAL MOVES, as a number.
        // Feeding the REST position straight to a non-rest pose (the old
        // probe) measures a configuration the renderer never visits.
        if (furStat && m_frameIdx == 0 &&
            i < m_microFields.size() && i < m_microOccluders.size()) {
            const vf::voxel::MicroField& f = m_microFields[i];
            const glm::vec3 frame = m_microOccluders[i].worldOffset + f.origin;
            const int nb = int(b.rig.bones.size());
            if (nb > 0 && f.size3() > 0) {
                auto segDist = [](const glm::vec3& p, const glm::vec3& a,
                                  const glm::vec3& c) {
                    const glm::vec3 ab = c - a;
                    const float t = glm::clamp(
                        glm::dot(p - a, ab) / glm::max(glm::dot(ab, ab), 1e-12f),
                        0.0f, 1.0f);
                    return glm::length(p - (a + ab * t));
                };
                // A second pose a quarter stride later. animateBones() reads
                // only gait/graze/state, so a copy is enough.
                vf::voxel::MicroBehaviour poseB = b;
                poseB.gait = b.gait + 1.5707963f;
                poseB.animateBones();
                auto shaderRule = [&](const glm::vec3& p,
                                      const std::vector<glm::mat3>& rot,
                                      const std::vector<glm::vec3>& xf,
                                      int& boneOut, glm::vec3& restOut) {
                    boneOut = -1;
                    float bestD = 1e30f;
                    for (int k = 0; k < nb; ++k) {
                        const glm::vec3 q =
                            glm::transpose(rot[size_t(k)]) * (p - xf[size_t(k)]);
                        const float d = segDist(q, b.rig.bones[size_t(k)].a,
                                                b.rig.bones[size_t(k)].b);
                        if (d < bestD) {
                            bestD = d;
                            boneOut = k;
                            restOut = q;
                        }
                    }
                };
                auto oldRule = [&](const glm::vec3& p, int& boneOut,
                                   glm::vec3& restOut) {
                    boneOut = -1;
                    float bestD = 1e30f;
                    for (int k = 0; k < nb; ++k) {
                        const float d = segDist(p, b.rig.bones[size_t(k)].a,
                                                b.rig.bones[size_t(k)].b);
                        if (d < bestD) {
                            bestD = d;
                            boneOut = k;
                            restOut = glm::transpose(b.boneRot[size_t(k)]) *
                                      (p - b.boneXform[size_t(k)]);
                        }
                    }
                };
                size_t surf = 0, newFlip = 0, oldFlip = 0, driftFlip = 0;
                size_t neckSurf = 0, neckNewFlip = 0, neckDriftFlip = 0;
                double newSum = 0.0, newMax = 0.0;
                double oldSum = 0.0, oldMax = 0.0;
                double driftSum = 0.0, driftMax = 0.0;
                // Where the drift lives, by the owner's role.
                size_t roleSurf[5] = { 0, 0, 0, 0, 0 };
                size_t roleFlip[5] = { 0, 0, 0, 0, 0 };
                double roleDrift[5] = { 0, 0, 0, 0, 0 };
                size_t pairFlip[5][5] = {};
                glm::vec3 maxDriftRest(0.0f);
                for (int z = 1; z + 1 < f.dim.z; ++z)
                    for (int y = 1; y + 1 < f.dim.y; ++y)
                        for (int x = 1; x + 1 < f.dim.x; ++x) {
                            const size_t ci = f.idx(x, y, z);
                            if (!f.solid[ci])
                                continue;
                            const bool exposed =
                                !f.solid[f.idx(x + 1, y, z)] ||
                                !f.solid[f.idx(x - 1, y, z)] ||
                                !f.solid[f.idx(x, y + 1, z)] ||
                                !f.solid[f.idx(x, y - 1, z)] ||
                                !f.solid[f.idx(x, y, z + 1)] ||
                                !f.solid[f.idx(x, y, z - 1)];
                            if (!exposed)
                                continue;
                            const glm::vec3 rest =
                                frame + (glm::vec3(x, y, z) + 0.5f) * f.voxel;
                            // The truth: the bone nearest the cell AT REST.
                            int owner = 0;
                            float ownerD = 1e30f;
                            for (int k = 0; k < nb; ++k) {
                                const float d =
                                    segDist(rest, b.rig.bones[size_t(k)].a,
                                            b.rig.bones[size_t(k)].b);
                                if (d < ownerD) {
                                    ownerD = d;
                                    owner = k;
                                }
                            }
                            const glm::vec3 pA =
                                b.boneRot[size_t(owner)] * rest +
                                b.boneXform[size_t(owner)];
                            const glm::vec3 pB =
                                poseB.boneRot[size_t(owner)] * rest +
                                poseB.boneXform[size_t(owner)];
                            int newA = -1, newB = -1, oldA = -1;
                            glm::vec3 qA(0.0f), qB(0.0f), qOld(0.0f);
                            shaderRule(pA, b.boneRot, b.boneXform, newA, qA);
                            shaderRule(pB, poseB.boneRot, poseB.boneXform, newB, qB);
                            oldRule(pA, oldA, qOld);
                            const double eNew = glm::length(qA - rest);
                            const double eOld = glm::length(qOld - rest);
                            const double eDrift = glm::length(qA - qB);
                            ++surf;
                            newSum += eNew;
                            newMax = std::max(newMax, eNew);
                            oldSum += eOld;
                            oldMax = std::max(oldMax, eOld);
                            driftSum += eDrift;
                            driftMax = std::max(driftMax, eDrift);
                            if (newA != owner) ++newFlip;
                            if (oldA != owner) ++oldFlip;
                            if (newA != newB) ++driftFlip;
                            const auto role = b.rig.bones[size_t(owner)].role;
                            const int roleIdx = int(role);
                            if (roleIdx >= 0 && roleIdx < 5) {
                                ++roleSurf[roleIdx];
                                if (newA != newB) {
                                    ++roleFlip[roleIdx];
                                    roleDrift[roleIdx] += eDrift;
                                    const int ra = int(b.rig.bones[size_t(newA)].role);
                                    const int rb = int(b.rig.bones[size_t(newB)].role);
                                    if (ra >= 0 && ra < 5 && rb >= 0 && rb < 5)
                                        ++pairFlip[ra][rb];
                                }
                            }
                            if (eDrift > double(driftMax) - 1e-9)
                                maxDriftRest = rest - frame;
                            const bool neck =
                                role == vf::voxel::BoneRole::Neck ||
                                role == vf::voxel::BoneRole::Head;
                            if (neck) {
                                ++neckSurf;
                                if (newA != owner) ++neckNewFlip;
                                if (newA != newB) ++neckDriftFlip;
                            }
                        }
                const double inv = 1.0 / double(std::max<size_t>(surf, 1));
                {
                    static const char* rn[5] = { "spine", "leg", "head",
                                                "tail", "neck" };
                    std::string pairs;
                    for (int ra = 0; ra < 5; ++ra)
                        for (int rb = 0; rb < 5; ++rb)
                            if (pairFlip[ra][rb]) {
                                pairs += rn[ra];
                                pairs += "->";
                                pairs += rn[rb];
                                pairs += ":";
                                pairs += std::to_string(pairFlip[ra][rb]);
                                pairs += " ";
                            }
                    spdlog::info("furstat walk pairs: {}", pairs);
                }
                spdlog::info(
                    "furstat walk by owner: spine {}/{} ({:.1f}%) {:.1f} mm | "
                    "leg {}/{} ({:.1f}%) {:.1f} mm | head {}/{} tail {}/{} "
                    "at rest ({:+.3f},{:+.3f},{:+.3f})",
                    roleFlip[0], roleSurf[0],
                    100.0 * double(roleFlip[0]) /
                        double(std::max<size_t>(roleSurf[0], 1)),
                    roleDrift[0] * 1000.0 /
                        double(std::max<size_t>(roleFlip[0], 1)),
                    roleFlip[1], roleSurf[1],
                    100.0 * double(roleFlip[1]) /
                        double(std::max<size_t>(roleSurf[1], 1)),
                    roleDrift[1] * 1000.0 /
                        double(std::max<size_t>(roleFlip[1], 1)),
                    roleFlip[2], roleSurf[2], roleFlip[3], roleSurf[3],
                    double(maxDriftRest.x), double(maxDriftRest.y),
                    double(maxDriftRest.z));
                spdlog::info(
                    "furstat origin=({:+.3f},{:+.3f},{:+.3f}) surface {} | "
                    "shader flips {} ({:.1f}%) drift {:.1f}/{:.1f} mm | "
                    "old-rule flips {} ({:.1f}%) drift {:.1f}/{:.1f} mm | "
                    "walk A->B flips {} ({:.1f}%) drift {:.1f}/{:.1f} mm | "
                    "neck/head surface {} shader flips {} A->B flips {}",
                    double(frame.x), double(frame.y), double(frame.z), surf,
                    newFlip, 100.0 * double(newFlip) * inv,
                    newSum * inv * 1000.0, newMax * 1000.0,
                    oldFlip, 100.0 * double(oldFlip) * inv,
                    oldSum * inv * 1000.0, oldMax * 1000.0,
                    driftFlip, 100.0 * double(driftFlip) * inv,
                    driftSum * inv * 1000.0, driftMax * 1000.0,
                    neckSurf, neckNewFlip, neckDriftFlip);
            }
        }
        if (costTrace) {
            cUpload += nowMs() - tUp0;
            if (++cFrames % 600 == 0)
                spdlog::info(
                    "behaviour cost over {} frames: probe {:.4f} ms/f "
                    "({} calls), escape-scan {:.4f} ms/f ({} runs of {} "
                    "blocked frames), animate+clamp {:.4f} ms/f, "
                    "upload {:.4f} ms/f, TOTAL {:.4f} ms/f "
                    "[rescan reasons: never {} move {} swing {} arrive {} "
                    "age {}]",
                    cFrames, cProbe / double(cFrames), cProbeCalls,
                    cScan / double(cFrames), cScanRuns, cBlocked,
                    cAnim / double(cFrames), cUpload / double(cFrames),
                    (cProbe + cScan + cAnim + cUpload) / double(cFrames),
                    cRNever, cRMove, cRSwing, cRArrive, cRAge);
        }
        if (traceRig && m_frameIdx == 0) {
            spdlog::info("rig{} fwd=({:+.2f},{:+.2f},{:+.2f}) up=({:+.2f},{:+.2f},{:+.2f}) "
                         "center=({:+.2f},{:+.2f},{:+.2f})",
                         i, double(b.rig.forward.x), double(b.rig.forward.y),
                         double(b.rig.forward.z), double(b.rig.up.x),
                         double(b.rig.up.y), double(b.rig.up.z),
                         double(b.rig.center.x), double(b.rig.center.y),
                         double(b.rig.center.z));
            for (size_t k = 0; k < b.rig.bones.size(); ++k) {
                const auto& mb = b.rig.bones[k];
                const glm::vec3 tip = b.boneRot[k] * mb.b + b.boneXform[k];
                spdlog::info("  bone {} role {} parent {} a=({:+.3f},{:+.3f},{:+.3f}) "
                             "b=({:+.3f},{:+.3f},{:+.3f}) posedTip=({:+.3f},{:+.3f},{:+.3f})",
                             k, int(mb.role), mb.parent,
                             double(mb.a.x), double(mb.a.y), double(mb.a.z),
                             double(mb.b.x), double(mb.b.y), double(mb.b.z),
                             double(tip.x), double(tip.y), double(tip.z));
            }
        }
    }
}

// The studio's accessors. Every studio site goes through these, so the
// target can never drift back to "index 0" - which is the vase in the
// shipped manifest, not the animal the user named.

} // namespace app
} // namespace vf
