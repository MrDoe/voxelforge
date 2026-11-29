#include "audio/audio_engine.hpp"

#include "audio/synth.hpp"

#include <spdlog/spdlog.h>

#include <miniaudio.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace vf::audio {

struct AudioEngine::Impl {
    ma_device device {};
    bool open = false;
    bool spatialTried = false;
    std::mutex mtx; // the mixer
    Mixer mixer;
    double unheard = 0.0; // frames owed to update()
    std::vector<float> scratch;
    std::FILE* record = nullptr; // VF_AUDIO_RECORD: the unheard sound, as raw
                                 // 32-bit float stereo

    static void callback(ma_device* dev, void* output, const void*, ma_uint32 frames)
    {
        auto* self = static_cast<Impl*>(dev->pUserData);
        const std::lock_guard<std::mutex> lock(self->mtx);
        self->mixer.render(static_cast<float*>(output), frames);
    }
};

AudioEngine::AudioEngine() : m_impl(std::make_unique<Impl>())
{
    for (const std::string& n : soundNames())
        m_impl->mixer.define(n, { clipFromSamples(synthSound(n)) });
    if (const char* path = std::getenv("VF_AUDIO_RECORD"); path && *path)
        m_impl->record = std::fopen(path, "wb");
}

AudioEngine::~AudioEngine()
{
    shutdown();
    if (m_impl->record)
        std::fclose(m_impl->record);
}

bool AudioEngine::active() const { return m_impl->open; }

bool AudioEngine::initSpatial()
{
    if (!m_impl->spatialTried) {
        m_impl->spatialTried = true;
        auto binaural = makeBinauralSpatializer(kSampleRate);
        if (!binaural) {
            spdlog::info("audio: no binaural renderer, placed sounds pan in stereo");
            return false;
        }
        spdlog::info("audio: 3D audio ready ({})", binaural->name());
        const std::lock_guard<std::mutex> lock(m_impl->mtx);
        m_impl->mixer.setBinaural(std::move(binaural));
    }
    return true;
}

bool AudioEngine::init()
{
    if (m_impl->open)
        return true;
    if (std::getenv("VF_NO_AUDIO")) {
        spdlog::info("audio: off (VF_NO_AUDIO)");
        return false;
    }
    float master = 1.f;
    if (const char* v = std::getenv("VF_AUDIO_VOLUME"))
        master = std::clamp(float(std::atof(v)), 0.f, 1.f);
    m_impl->mixer.setMaster(master);
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = kSampleRate;
    cfg.dataCallback = &Impl::callback;
    cfg.pUserData = m_impl.get();
    if (ma_device_init(nullptr, &cfg, &m_impl->device) != MA_SUCCESS) {
        spdlog::warn("audio: no output device, continuing without sound");
        return false;
    }
    if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
        spdlog::warn("audio: cannot start the output device, continuing without sound");
        ma_device_uninit(&m_impl->device);
        return false;
    }
    spdlog::info("audio: playing through '{}'", m_impl->device.playback.name);
    m_impl->open = true;
    return true;
}

void AudioEngine::shutdown()
{
    if (!m_impl->open)
        return;
    ma_device_uninit(&m_impl->device);
    m_impl->open = false;
}

AudioEngine::Locked AudioEngine::mixer() { return { m_impl->mtx, m_impl->mixer }; }

void AudioEngine::update(float seconds)
{
    if (m_impl->open || seconds <= 0.f)
        return;
    m_impl->unheard += double(seconds) * kSampleRate;
    const auto frames = size_t(m_impl->unheard);
    m_impl->unheard -= double(frames);
    m_impl->scratch.resize(frames * 2);
    const std::lock_guard<std::mutex> lock(m_impl->mtx);
    m_impl->mixer.render(m_impl->scratch.data(), frames);
    if (m_impl->record)
        std::fwrite(m_impl->scratch.data(), sizeof(float), frames * 2, m_impl->record);
}

void AudioEngine::play(const std::string& name, float gain)
{
    mixer()->play(name, gain);
}

} // namespace vf::audio
