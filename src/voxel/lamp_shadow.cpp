#include "voxel/lamp_shadow.hpp"

#include "voxel/common.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>

namespace vf::voxel {

namespace {

// The first blocking voxel along a ray, walked cell by cell so that nothing
// thin can be stepped over. Returns `radius` when the way is free.
float march(const LightBlocker& blocks, glm::vec3 pos, glm::vec3 dir, float radius)
{
    const glm::vec3 at = (pos + 0.5f * WORLD) / VOXEL;
    glm::ivec3 cell(glm::floor(at));
    glm::ivec3 step(0);
    glm::vec3 next(1e30f), delta(1e30f);
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dir[a]) < 1e-6f)
            continue;
        step[a] = dir[a] > 0.f ? 1 : -1;
        delta[a] = VOXEL / std::abs(dir[a]);
        const float edge = dir[a] > 0.f ? float(cell[a] + 1) - at[a] : at[a] - float(cell[a]);
        next[a] = edge * delta[a];
    }
    float t = 0.f; // where the ray entered the current cell
    while (t < radius) {
        if (t >= kShadowSkip && blocks(cell.x, cell.y, cell.z))
            return t;
        const int a = next.x < next.y ? (next.x < next.z ? 0 : 2)
                                      : (next.y < next.z ? 1 : 2);
        t = next[a];
        next[a] += delta[a];
        cell[a] += step[a];
    }
    return radius;
}

bool sameLamp(glm::vec4 a, glm::vec4 b)
{
    return glm::distance(glm::vec3(a), glm::vec3(b)) < 0.02f && std::abs(a.w - b.w) < 0.1f;
}

} // namespace

void bakeLampShadow(const LightBlocker& blocks, glm::vec3 pos, float radius, uint8_t* map)
{
    for (int face = 0; face < 6; ++face) {
        const int major = face / 2, b = (major + 1) % 3, c = (major + 2) % 3;
        for (int j = 0; j < kShadowFace; ++j)
            for (int i = 0; i < kShadowFace; ++i) {
                glm::vec3 dir;
                dir[major] = (face & 1) ? -1.f : 1.f;
                dir[b] = (float(i) + 0.5f) / float(kShadowFace) * 2.f - 1.f;
                dir[c] = (float(j) + 0.5f) / float(kShadowFace) * 2.f - 1.f;
                const float d = march(blocks, pos, glm::normalize(dir), radius);
                map[(face * kShadowFace + j) * kShadowFace + i] =
                    d >= radius ? uint8_t(255)
                                : uint8_t(std::min(254.f, std::round(d / radius * 255.f)));
            }
    }
}

float lampMapVisibility(const uint8_t* map, glm::vec3 rel, float radius)
{
    const float dist = glm::length(rel);
    const glm::vec3 m = glm::abs(rel);
    const int major = m.x >= m.y ? (m.x >= m.z ? 0 : 2) : (m.y >= m.z ? 1 : 2);
    const int face = major * 2 + (rel[major] < 0.f ? 1 : 0);
    const int b = (major + 1) % 3, c = (major + 2) % 3;
    const float inv = 1.f / std::max(m[major], 1e-6f);
    const float x = (rel[b] * inv + 1.f) * 0.5f * float(kShadowFace) - 0.5f;
    const float y = (rel[c] * inv + 1.f) * 0.5f * float(kShadowFace) - 0.5f;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const float fx = x - float(x0), fy = y - float(y0);
    float lit = 0.f;
    for (int k = 0; k < 4; ++k) {
        const int i = std::clamp(x0 + (k & 1), 0, kShadowFace - 1);
        const int j = std::clamp(y0 + (k >> 1), 0, kShadowFace - 1);
        const uint8_t v = map[(face * kShadowFace + j) * kShadowFace + i];
        const bool open = v == 255 || dist <= float(v) / 255.f * radius + kShadowBias;
        if (open)
            lit += ((k & 1) ? fx : 1.f - fx) * ((k >> 1) ? fy : 1.f - fy);
    }
    return lit;
}

void LampShadowAtlas::bake(const LightBlocker& blocks, const std::vector<glm::vec4>& lamps)
{
    // keep what is already there, then place the rest into free slots
    std::array<bool, kShadowLampSlots> wanted {};
    std::vector<glm::vec4> missing;
    for (const glm::vec4& lamp : lamps) {
        const int s = slotOf(lamp);
        if (s >= 0 && s != kShadowCarried)
            wanted[size_t(s)] = true;
        else
            missing.push_back(lamp);
    }
    std::vector<int> work;
    for (int s = 0; s < kShadowCarried; ++s)
        if (wanted[size_t(s)] && m_entries[size_t(s)].stale)
            work.push_back(s);
    size_t placed = 0;
    for (const bool reuse : { false, true }) { // unused slots before old ones
        for (int s = 0; s < kShadowCarried && placed < missing.size(); ++s) {
            Entry& e = m_entries[size_t(s)];
            if (wanted[size_t(s)] || (!reuse && e.used))
                continue;
            e.lamp = missing[placed++];
            e.used = true;
            wanted[size_t(s)] = true;
            work.push_back(s);
        }
    }
    // maps nobody asked for stay stale until they are wanted again
    std::atomic<size_t> next { 0 };
    const auto run = [&] {
        for (size_t i = next++; i < work.size(); i = next++) {
            const int s = work[i];
            const Entry& e = m_entries[size_t(s)];
            bakeLampShadow(blocks, glm::vec3(e.lamp), e.lamp.w,
                           m_maps.data() + size_t(s) * kShadowMapBytes);
        }
    };
    std::vector<std::thread> threads;
    const size_t n = std::min<size_t>(work.size(),
                                      std::max(1u, std::thread::hardware_concurrency() / 2));
    for (size_t i = 1; i < n; ++i)
        threads.emplace_back(run);
    run();
    for (std::thread& t : threads)
        t.join();
    for (const int s : work) {
        m_entries[size_t(s)].stale = false;
        m_entries[size_t(s)].version = ++m_version;
    }
}

void LampShadowAtlas::bakeCarried(const LightBlocker& blocks, glm::vec4 lamp)
{
    Entry& e = m_entries[kShadowCarried];
    if (e.used && !e.stale && glm::distance(glm::vec3(e.lamp), glm::vec3(lamp)) < 0.06f) {
        e.lamp = lamp; // close enough: keep the map, follow the light
        return;
    }
    e = { lamp, true, false, ++m_version };
    bakeLampShadow(blocks, glm::vec3(lamp), lamp.w,
                   m_maps.data() + size_t(kShadowCarried) * kShadowMapBytes);
}

void LampShadowAtlas::invalidate(glm::vec3 lo, glm::vec3 hi)
{
    for (Entry& e : m_entries) {
        const glm::vec3 p(e.lamp);
        const glm::vec3 near = glm::clamp(p, lo, hi);
        if (e.used && glm::distance(near, p) <= e.lamp.w)
            e.stale = true;
    }
}

void LampShadowAtlas::clear()
{
    for (Entry& e : m_entries)
        e.used = e.stale = false;
}

bool LampShadowAtlas::anyStale() const
{
    return std::any_of(m_entries.begin(), m_entries.end(),
                       [](const Entry& e) { return e.used && e.stale; });
}

int LampShadowAtlas::slotOf(glm::vec4 lamp) const
{
    for (int s = 0; s < kShadowLampSlots; ++s)
        if (m_entries[size_t(s)].used && sameLamp(m_entries[size_t(s)].lamp, lamp))
            return s;
    return -1;
}

const uint8_t* LampShadowAtlas::map(int slot) const
{
    return m_maps.data() + size_t(slot) * kShadowMapBytes;
}

void LampShadowAtlas::upload(uint8_t* dst, const glm::vec4* posRadius, int count,
                             std::array<uint32_t, kShadowLampSlots>& seen) const
{
    int32_t table[256];
    for (int i = 0; i < 256; ++i)
        table[i] = i < count ? slotOf(posRadius[i]) : -1;
    std::memcpy(dst, table, sizeof(table));
    uint8_t* maps = dst + sizeof(table);
    for (int s = 0; s < kShadowLampSlots; ++s)
        if (seen[size_t(s)] != m_entries[size_t(s)].version) {
            std::memcpy(maps + size_t(s) * kShadowMapBytes, map(s), kShadowMapBytes);
            seen[size_t(s)] = m_entries[size_t(s)].version;
        }
}

LampShadowAtlas& lampShadows()
{
    static LampShadowAtlas atlas;
    return atlas;
}

} // namespace vf::voxel
