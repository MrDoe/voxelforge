#pragma once
// Which surfels have their sun shadow retested this frame.
//
// The shadows are baked for one sun direction. Once the sun has turned far
// enough from it, a sweep retests every surfel slot, `budget` slots a frame,
// all of them for the one direction the sweep started with. Surfels that were
// rewritten (an edit, a reload, a grown buffer) carry the bake's sun again, so
// the sweep starts over.
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vf::voxel {

struct SweepRange {
    uint32_t first = 0, count = 0;
};

class SunSweep {
public:
    // Shadows move by less than a voxel for a turn this small.
    static constexpr float kTurnDegrees = 0.5f;

    // `slots` surfels, shaded for the sun at `bakedSun` (unit, toward the sun).
    void reset(glm::vec3 bakedSun, uint32_t slots)
    {
        m_done = m_sweep = bakedSun;
        m_slots = slots;
        m_cursor = 0;
        m_running = m_dirty = false;
    }
    void resize(uint32_t slots)
    {
        if (slots != m_slots) {
            m_slots = slots;
            invalidate();
        }
    }
    void invalidate()
    {
        m_dirty = true;
        m_running = false;
    }
    SweepRange next(glm::vec3 sun, uint32_t budget)
    {
        if (!budget || !m_slots)
            return {};
        if (!m_running) {
            const float turned = std::cos(glm::radians(kTurnDegrees));
            if (!m_dirty && glm::dot(sun, m_done) >= turned)
                return {};
            m_sweep = sun;
            m_cursor = 0;
            m_running = true;
            m_dirty = false;
        }
        const SweepRange r { m_cursor, std::min(budget, m_slots - m_cursor) };
        m_cursor += r.count;
        if (m_cursor >= m_slots) {
            m_running = false;
            m_done = m_sweep;
        }
        return r;
    }
    // The direction the last returned range is to be tested against.
    glm::vec3 sweepSun() const { return m_sweep; }

private:
    glm::vec3 m_done { 0.f, 1.f, 0.f }, m_sweep { 0.f, 1.f, 0.f };
    uint32_t m_slots = 0, m_cursor = 0;
    bool m_running = false, m_dirty = false;
};

} // namespace vf::voxel
