// The binaural spatialiser on top of the Spatial Audio Framework (ISC). Built
// only with VF_SPATIAL_AUDIO.
#include "audio/spatial.hpp"

#include <binauraliser.h>

#include <algorithm>
#include <array>

namespace vf::audio {

namespace {

// The head responses are quieter than a hard pan; this keeps a sound ahead at
// about the same loudness with 3D audio on or off.
constexpr float kMakeup = 1.7f;

class Binaural final : public Spatializer {
public:
    explicit Binaural(void* handle) : m_bin(handle) {}
    ~Binaural() override { binauraliser_destroy(&m_bin); }
    Binaural(const Binaural&) = delete;
    Binaural& operator=(const Binaural&) = delete;

    const char* name() const override { return "binaural (SAF)"; }

    void setDirection(int slot, float azimuthDeg, float elevationDeg) override
    {
        binauraliser_setSourceAzi_deg(m_bin, slot, azimuthDeg);
        binauraliser_setSourceElev_deg(m_bin, slot, elevationDeg);
    }

    void process(const float* const* in, float* left, float* right) override
    {
        std::array<float*, 2> out { m_left.data(), m_right.data() };
        binauraliser_process(m_bin, in, out.data(), kSpatialSlots, 2, kBlock);
        for (int i = 0; i < kBlock; ++i) {
            left[i] += m_left[size_t(i)] * kMakeup;
            right[i] += m_right[size_t(i)] * kMakeup;
        }
    }

private:
    void* m_bin = nullptr;
    std::array<float, kBlock> m_left {}, m_right {};
};

} // namespace

std::unique_ptr<Spatializer> makeBinauralSpatializer(int sampleRate)
{
    if (binauraliser_getFrameSize() != kBlock)
        return nullptr;
    void* h = nullptr;
    binauraliser_create(&h);
    if (!h)
        return nullptr;
    binauraliser_init(h, sampleRate);
    binauraliser_setUseDefaultHRIRsflag(h, 1);
    binauraliser_setNumSources(h, kSpatialSlots);
    binauraliser_initCodec(h);
    if (binauraliser_getCodecStatus(h) != CODEC_STATUS_INITIALISED) {
        binauraliser_destroy(&h);
        return nullptr;
    }
    return std::make_unique<Binaural>(h);
}

} // namespace vf::audio
