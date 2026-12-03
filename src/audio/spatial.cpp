#include "audio/spatial.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace vf::audio {

glm::vec2 directionOf(const Listener& l, glm::vec3 pos)
{
    const float cy = std::cos(l.yaw), sy = std::sin(l.yaw);
    const float cp = std::cos(l.pitch), sp = std::sin(l.pitch);
    const glm::vec3 ahead(cp * cy, sp, cp * sy);
    const glm::vec3 up(-sp * cy, cp, -sp * sy);
    // The camera's right (core/camera.cpp): what is drawn on the right of the
    // screen is heard on the right.
    const glm::vec3 right(-sy, 0.f, cy);
    const glm::vec3 rel = pos - l.pos;
    if (glm::dot(rel, rel) < 1e-8f)
        return { 0.f, 0.f };
    const float f = glm::dot(rel, ahead), r = glm::dot(rel, right),
                u = glm::dot(rel, up);
    return { glm::degrees(std::atan2(-r, f)),
             glm::degrees(std::atan2(u, std::sqrt(f * f + r * r))) };
}

namespace {

class Pan final : public Spatializer {
public:
    const char* name() const override { return "stereo pan"; }

    void setDirection(int slot, float azimuthDeg, float elevationDeg) override
    {
        const float a = glm::radians(azimuthDeg);
        const float flat = std::cos(glm::radians(elevationDeg));
        const float pan = -std::sin(a) * flat; // -1 left .. 1 right
        const float behind = 1.f - 0.2f * std::max(0.f, -std::cos(a)) * flat;
        const float t = (pan + 1.f) * 0.25f * 3.14159265f;
        m_want[size_t(slot)] = { std::cos(t) * behind, std::sin(t) * behind };
    }

    void process(const float* const* in, float* left, float* right) override
    {
        for (size_t s = 0; s < kSpatialSlots; ++s) {
            const glm::vec2 from = m_now[s], to = m_want[s];
            for (int i = 0; i < kBlock; ++i) {
                const glm::vec2 g = glm::mix(from, to, float(i + 1) / float(kBlock));
                left[i] += in[s][i] * g.x;
                right[i] += in[s][i] * g.y;
            }
            m_now[s] = to;
        }
    }

private:
    std::array<glm::vec2, kSpatialSlots> m_now {}, m_want {};
};

} // namespace

std::unique_ptr<Spatializer> makePanSpatializer() { return std::make_unique<Pan>(); }

#ifndef VF_HAS_SAF
std::unique_ptr<Spatializer> makeBinauralSpatializer(int) { return nullptr; }
#endif

} // namespace vf::audio
