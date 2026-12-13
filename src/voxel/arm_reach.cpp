#include "voxel/arm_reach.hpp"

#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>

namespace vf::voxel {
namespace {

// The shortest turn taking direction a onto direction b.
glm::mat3 turnOnto(glm::vec3 a, glm::vec3 b)
{
    a = glm::normalize(a);
    b = glm::normalize(b);
    const float c = glm::dot(a, b);
    if (c < -0.9999f) { // about face: any axis across a
        const glm::vec3 axis = glm::normalize(
            glm::cross(a, std::abs(a.x) < 0.9f ? glm::vec3(1.f, 0.f, 0.f)
                                               : glm::vec3(0.f, 1.f, 0.f)));
        return glm::mat3_cast(glm::angleAxis(3.14159265f, axis));
    }
    const glm::vec3 v = glm::cross(a, b);
    return glm::mat3_cast(glm::normalize(glm::quat(1.f + c, v.x, v.y, v.z)));
}

} // namespace

ArmPose reachArm(glm::vec3 shoulder, glm::vec3 elbow, glm::vec3 wrist, glm::vec3 target,
                 glm::vec3 pole)
{
    ArmPose out;
    const float a = glm::length(elbow - shoulder), b = glm::length(wrist - elbow);
    const glm::vec3 to = target - shoulder;
    if (a < 1e-5f || b < 1e-5f || glm::length(to) < 1e-5f)
        return out;
    const glm::vec3 dir = glm::normalize(to);
    const float len = std::clamp(glm::length(to), std::abs(a - b) + 1e-4f, a + b - 1e-4f);
    // the elbow: off the line to the target, towards the pole
    glm::vec3 side = pole - dir * glm::dot(pole, dir);
    if (glm::length(side) < 1e-5f)
        side = glm::cross(dir, glm::vec3(1.f, 0.f, 0.f));
    side = glm::normalize(side);
    const float cosA = std::clamp((a * a + len * len - b * b) / (2.f * a * len), -1.f, 1.f);
    const glm::vec3 bent = shoulder + dir * (a * cosA) +
                           side * (a * std::sqrt(std::max(0.f, 1.f - cosA * cosA)));
    out.upper = turnOnto(elbow - shoulder, bent - shoulder);
    out.fore = turnOnto(wrist - elbow,
                        glm::transpose(out.upper) * (shoulder + dir * len - bent));
    return out;
}

} // namespace vf::voxel
