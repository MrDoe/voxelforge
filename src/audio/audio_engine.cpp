#include "audio/audio_engine.hpp"

#include "audio/synth.hpp"

#include <spdlog/spdlog.h>

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <mutex>
#include <vector>

namespace vf::audio {

namespace {
constexpr size_t kMaxVoices = 24;
}

struct AudioEngine::Impl {
    struct Voice {
        const std::vector<float>* data = nullptr;
        size_t at = 0;
        float gain = 1.f;
        bool loop = false;
    };

    ma_device device {};
    std::map<std::string, std::vector<float>> sounds; // immutable once started
    std::mutex mtx;                                   // voices + volume
    std::vector<Voice> voices;
    float volume = 1.f;
    float master = 1.f;                               // VF_AUDIO_VOLUME

    static void callback(ma_device* dev, void* output, const void*, ma_uint32 frames)
    {
        auto* self = static_cast<Impl*>(dev->pUserData);
        auto* out = static_cast<float*>(output); // mono, zeroed by miniaudio
        const std::lock_guard<std::mutex> lock(self->mtx);
        for (Voice& v : self->voices) {
            for (ma_uint32 i = 0; i < frames; ++i) {
                if (v.at >= v.data->size()) {
                    if (!v.loop)
                        break;
                    v.at = 0;
                }
                out[i] += (*v.data)[v.at++] * v.gain * self->volume * self->master;
            }
        }
        for (ma_uint32 i = 0; i < frames; ++i)
            out[i] = std::clamp(out[i], -1.f, 1.f);
        std::erase_if(self->voices,
                      [](const Voice& v) { return !v.loop && v.at >= v.data->size(); });
    }
};

AudioEngine::AudioEngine() = default;
AudioEngine::~AudioEngine() { shutdown(); }

bool AudioEngine::active() const { return m_impl != nullptr; }

bool AudioEngine::init()
{
    if (m_impl)
        return true;
    if (std::getenv("VF_NO_AUDIO")) {
        spdlog::info("audio: off (VF_NO_AUDIO)");
        return false;
    }
    auto impl = std::make_unique<Impl>();
    if (const char* v = std::getenv("VF_AUDIO_VOLUME"))
        impl->master = std::clamp(float(std::atof(v)), 0.f, 1.f);
    for (const std::string& n : soundNames())
        impl->sounds[n] = synthSound(n);
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 1;
    cfg.sampleRate = kSampleRate;
    cfg.dataCallback = &Impl::callback;
    cfg.pUserData = impl.get();
    if (ma_device_init(nullptr, &cfg, &impl->device) != MA_SUCCESS) {
        spdlog::warn("audio: no output device, continuing without sound");
        return false;
    }
    if (ma_device_start(&impl->device) != MA_SUCCESS) {
        spdlog::warn("audio: cannot start the output device, continuing without sound");
        ma_device_uninit(&impl->device);
        return false;
    }
    spdlog::info("audio: playing through '{}'", impl->device.playback.name);
    m_impl = std::move(impl);
    return true;
}

void AudioEngine::shutdown()
{
    if (!m_impl)
        return;
    ma_device_uninit(&m_impl->device);
    m_impl.reset();
}

void AudioEngine::play(const std::string& name, float gain)
{
    if (!m_impl)
        return;
    const auto it = m_impl->sounds.find(name);
    if (it == m_impl->sounds.end())
        return;
    const std::lock_guard<std::mutex> lock(m_impl->mtx);
    if (m_impl->voices.size() < kMaxVoices)
        m_impl->voices.push_back({ &it->second, 0, gain, false });
}

void AudioEngine::loop(const std::string& name, float gain)
{
    if (!m_impl)
        return;
    const auto it = m_impl->sounds.find(name);
    if (it == m_impl->sounds.end())
        return;
    const std::lock_guard<std::mutex> lock(m_impl->mtx);
    for (Impl::Voice& v : m_impl->voices) {
        if (v.loop && v.data == &it->second) {
            v.gain = gain;
            return;
        }
    }
    m_impl->voices.push_back({ &it->second, 0, gain, true });
}

void AudioEngine::setVolume(float v)
{
    if (!m_impl)
        return;
    const std::lock_guard<std::mutex> lock(m_impl->mtx);
    m_impl->volume = std::clamp(v, 0.f, 1.f);
}

} // namespace vf::audio
