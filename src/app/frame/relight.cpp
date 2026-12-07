// The sun shadows following a moving sun (game mode with a day clock).
#include "app/app.hpp"

#include "voxel/micro_field.hpp"
#include "voxel/occluder_bits.hpp"

#include <chrono>
#include <cstdlib>

namespace vf {
namespace app {

bool App::sunShadowsMove() const
{
    return m_game.active && m_game.data.clock.enabled && m_renderMode != RenderMode::Svo;
}

void App::relightShadows(VkCommandBuffer cmd, const vf::RaymarchPush& push)
{
    if (!sunShadowsMove())
        return;
    const glm::vec3 sun = glm::normalize(glm::vec3(m_sunDir));
    if (sun.y < 0.f) // no sun, nothing for it to cast
        return;
    if (!m_relightTried) {
        m_relightTried = true;
        if (!m_relightPass.init(m_ctx, m_svoPass.setLayout()))
            spdlog::error("relight: unavailable, the shadows stay as baked");
    }
    if (m_relightOccludersStale) {
        m_relightOccludersStale = false;
        const auto t0 = std::chrono::steady_clock::now();
        vf::voxel::OccluderSet set;
        for (size_t i = 0; i < m_microOccluders.size(); ++i) {
            const vf::voxel::MicroOccluder& o = m_microOccluders[i];
            if (!o.field || !o.castsBaked || !(o.field->voxel > 0.f))
                continue;
            vf::voxel::OccluderSet& own = m_occluderCache[i];
            if (own.boxes.empty())
                vf::voxel::addOccluder(own, o.aabbMin, o.aabbMax, [&o](glm::vec3 p) {
                    return o.field->sampleSdf(p - o.worldOffset);
                });
            set.boxes.insert(set.boxes.end(), own.boxes.begin(), own.boxes.end());
            set.bits.insert(set.bits.end(), own.bits.begin(), own.bits.end());
        }
        m_relightPass.setOccluders(vf::voxel::packOccluders(set));
        spdlog::info("relight: {} small objects cast shadows ({:.0f} ms)", set.boxes.size() / 2,
                     std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0).count());
    }
    if (!m_relightPass.ready())
        return;
    if (m_splatPass.surfelGeneration() != m_relightGeneration) {
        m_relightGeneration = m_splatPass.surfelGeneration();
        m_sunSweep.resize(m_splatPass.sunSlots());
        m_sunSweep.invalidate(); // rewritten surfels carry the bake's sun
    }
    if (m_microSvoPass.meshGeneration() != m_relightMeshGeneration) {
        m_relightMeshGeneration = m_microSvoPass.meshGeneration();
        m_meshSweep.reset(sun, m_microSvoPass.meshVertexCount());
        m_meshSweep.invalidate();
    }
    // items per frame and per sweep: a whole sweep takes a few seconds, in
    // which the sun turns by a fraction of a degree
    uint32_t budget = 20000;
    if (const char* e = getenv("VF_RELIGHT_BUDGET"))
        budget = uint32_t(std::max(0, atoi(e)));
    m_relightPass.bindTargets(m_splatPass.surfelBuffer(), m_microSvoPass.meshVertexBuffer());
    using Target = vf::RelightPass::Target;
    const vf::voxel::SweepRange r = m_sunSweep.next(sun, budget);
    if (r.count)
        m_relightPass.record(cmd, m_svoPass.set(), Target::Surfels,
                             m_splatPass.surfelBuffer(), push, r.first, r.count,
                             m_sunSweep.sweepSun());
    const vf::voxel::SweepRange m = m_meshSweep.next(sun, budget);
    if (m.count)
        m_relightPass.record(cmd, m_svoPass.set(), Target::MeshCorners,
                             m_microSvoPass.meshVertexBuffer(), push, m.first, m.count,
                             m_meshSweep.sweepSun());
}

} // namespace app
} // namespace vf
