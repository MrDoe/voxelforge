// Shadow maps for the point lights. The splat backend has no fine geometry to
// march at shading time (its object volume is 40 cm coarse, so 10 cm walls let
// light through), so each lamp carries a small cube of distances to the first
// voxel in every direction, traced on the CPU against the live voxel store.
// The shaders only compare a distance (lampMapVisibility, common_base.glsl).
#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace vf::voxel {

inline constexpr int kShadowLampSlots = 96; // maps held at once
inline constexpr int kShadowCarried = kShadowLampSlots - 1; // the torch's slot
inline constexpr int kShadowFace = 48;      // texels along a cube face
inline constexpr size_t kShadowMapBytes = size_t(6) * kShadowFace * kShadowFace;
inline constexpr float kShadowSkip = 0.12f; // a lamp's own cells, metres
inline constexpr float kShadowBias = 0.12f; // metres

// True for a lattice cell that stops light (world centred on the origin).
using LightBlocker = std::function<bool(int x, int y, int z)>;

// Distances from `pos` out to `radius` as bytes (255 = nothing in the way).
void bakeLampShadow(const LightBlocker& blocks, glm::vec3 pos, float radius,
                    uint8_t* map);
// How much of the lamp reaches `pos + rel` (0..1); the shader's own rule.
float lampMapVisibility(const uint8_t* map, glm::vec3 rel, float radius);

class LampShadowAtlas {
public:
    // Maps for these lamps (xyz = position, w = radius), keeping the ones
    // already baked. Lamps beyond the slots stay without a map.
    void bake(const LightBlocker& blocks, const std::vector<glm::vec4>& lamps);
    // The carried light: rebaked only when it has moved noticeably.
    void bakeCarried(const LightBlocker& blocks, glm::vec4 lamp);
    void invalidate(glm::vec3 lo, glm::vec3 hi); // geometry changed in this box
    void clear();
    bool anyStale() const;
    int slotOf(glm::vec4 lamp) const; // -1: this light has no map
    const uint8_t* map(int slot) const;

    // The GPU tail behind the light block: a slot per light (int[256]), then
    // the maps. Copies only the maps newer than `seen` says dst holds.
    static constexpr size_t gpuBytes()
    {
        return 256 * sizeof(int32_t) + size_t(kShadowLampSlots) * kShadowMapBytes;
    }
    void upload(uint8_t* dst, const glm::vec4* posRadius, int count,
                std::array<uint32_t, kShadowLampSlots>& seen) const;

private:
    struct Entry {
        glm::vec4 lamp { 0.f };
        bool used = false, stale = false;
        uint32_t version = 0;
    };
    std::array<Entry, kShadowLampSlots> m_entries {};
    std::vector<uint8_t> m_maps = std::vector<uint8_t>(
        size_t(kShadowLampSlots) * kShadowMapBytes, uint8_t(255));
    uint32_t m_version = 0;
};

// The one atlas of the running world; every lit pass uploads from it.
LampShadowAtlas& lampShadows();

} // namespace vf::voxel
