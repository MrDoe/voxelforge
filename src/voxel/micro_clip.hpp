#pragma once
// micro_clip.hpp - a recorded animation clip for a MICRO object.
//
// A clip is a motion PRIMITIVE, not a puppeteer: it poses the skeleton (per-
// bone rotations plus a small cosmetic body offset) and declares the
// locomotion profile it was authored for (speed, stride). The actual
// displacement of the object is the locomotion code's job, so a clip can
// never walk the object through a wall - collision stays where it lives.
#ifndef VOXELFORGE_MICRO_CLIP_HPP
#define VOXELFORGE_MICRO_CLIP_HPP

#include "voxel/micro_rig.hpp"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace vf::voxel {

enum class ClipEase : int { Step = 0, Linear = 1, Smooth = 2 };

struct BoneKey {
    float t = 0.f;
    glm::vec3 rotDeg { 0.f, 0.f, 0.f };
    ClipEase ease = ClipEase::Smooth;
};

struct BoneTrack {
    uint32_t boneId = 0;
    std::string name;
    std::vector<BoneKey> keys;
};

struct BodyKey {
    float t = 0.f;
    glm::vec3 offset { 0.f, 0.f, 0.f };
    float headingDeg = 0.f;
    ClipEase ease = ClipEase::Smooth;
};

enum class ClipClock : int { Distance = 0, Time = 1 };

struct MicroClip {
    std::string name;
    std::string description;
    std::string layer;

    float length = 1.f;
    float fps = 30.f;
    bool loop = true;

    ClipClock clock = ClipClock::Time;
    float speed = 0.20f;
    float stride = 0.90f;
    float blendIn = 0.20f;

    std::vector<BodyKey> body;
    std::vector<BoneTrack> tracks;

    bool empty() const { return tracks.empty() && body.empty(); }

    void sample(float t, const MicroRig& rig,
                std::vector<glm::mat3>& localRot,
                glm::vec3& bodyOffset, float& bodyHeadingDeg) const;

    std::vector<std::string> validate(const MicroRig& rig) const;
};

bool readMicroClip(const std::string& path, MicroClip& out);
bool writeMicroClip(const std::string& path, const MicroClip& clip);

bool parseMicroClip(const std::string& text, MicroClip& out);
std::string serializeMicroClip(const MicroClip& clip);

float wrapClipTime(float t, float length, bool loop);
glm::vec3 interpEuler(const BoneKey& a, const BoneKey& b, float t);
// Build the pose-path rotation set from a manifest-style pose array: flat
// (boneIndex, rx, ry, rz) quads in degrees, bone-local XYZ Euler. This is the
// ONE construction both the manifest loader and the world editor's live
// preview use, so a previewed pose, a persisted pose and a clip sampled from
// it cannot disagree (all three go through boneEulerMatrix, the same rule
// MicroClip::sample uses).
std::vector<glm::mat3> poseRotFromQuads(size_t boneCount, const std::vector<float>& quads);
// Build a static (single-key) animation clip from a manifest-style pose: one
// key per posed bone at t=0, holding for the whole clip. The persistable form
// of exactly what the pose array does - sampling the clip reproduces
// poseRotFromQuads bit for bit - so "save pose as animation" preserves a
// hand-tuned sit instead of reinterpreting it. Bones read from the rig's
// stable ids (index+1 fallback, the same rule sample uses to resolve them).
MicroClip microClipFromPose(const MicroRig& rig, const std::vector<float>& pose,
                            const std::string& name, const std::string& layerFile,
                            const std::string& description);
// THE bone-track blend at time `t`: clamp at both ends (a lone key holds for
// the whole clip) and interpolate between the bracketing pair with the FIRST
// key's easing. `MicroClip::sample` and the studio's pose readout both call
// this, so what the editor shows at the playhead is exactly what the rig
// poses from.
glm::vec3 sampleTrackEuler(const std::vector<BoneKey>& keys, float t);
// The Euler -> matrix construction `sample` uses (Rx * Ry * Rz), and its
// INVERSE. Exposed because a gizmo works in matrices: it composes a rotation
// about a bone's own axis onto the current pose and must decompose the result
// back into the `rotDeg` the clip stores. Keeping both halves here means the
// round trip is testable, and `sample` cannot drift from the pair.
glm::mat3 boneEulerMatrix(const glm::vec3& rotDeg);
glm::vec3 boneEulerFromMatrix(const glm::mat3& m);
// A right-handed rotation about one of the three basis axes (0=X, 1=Y, 2=Z),
// in the same convention `boneEulerMatrix` builds.
glm::mat3 boneAxisRotation(int axis, float radians);
void interpBody(const BodyKey& a, const BodyKey& b, float t,
                glm::vec3& outOffset, float& outHeadingDeg);

} // namespace vf::voxel

#endif // VOXELFORGE_MICRO_CLIP_HPP