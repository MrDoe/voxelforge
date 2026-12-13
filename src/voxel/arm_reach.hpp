#pragma once
// Two-bone reach: how an upper arm and forearm turn so that the wrist is at a
// point. Rotations are in the sense of composeBoneChain (the forearm's one on
// top of the upper arm's), points in the frame of the bone the arm hangs from.
#include <glm/glm.hpp>

namespace vf::voxel {

struct ArmPose {
    glm::mat3 upper { 1.f };
    glm::mat3 fore { 1.f };
};

// `shoulder`, `elbow`, `wrist` are the joints at rest; `target` is where the
// wrist should go; `pole` is the way the elbow bends. A target out of reach
// gives a straight arm towards it.
ArmPose reachArm(glm::vec3 shoulder, glm::vec3 elbow, glm::vec3 wrist, glm::vec3 target,
                 glm::vec3 pole);

} // namespace vf::voxel
