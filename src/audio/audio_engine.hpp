#pragma once
// The game's mixer behind one miniaudio device. Sound is decoration: every
// failure is logged once and the game runs on silently. The mixer works with or
// without a device, so what the game asks to be heard can be tested.
#include "audio/mixer.hpp"

#include <memory>
#include <mutex>
#include <string>

namespace vf::audio {

class AudioEngine {
public:
    AudioEngine(); // the synthesised sounds are defined, nothing plays yet
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Open the default output device. False when there is none or VF_NO_AUDIO
    // is set.
    bool init();
    // Set up binaural rendering (once); false leaves the stereo pan.
    bool initSpatial();
    void shutdown();
    bool active() const;

    // The mixer, held against the device thread while the handle lives.
    class Locked {
    public:
        Locked(std::mutex& m, Mixer& mixer) : m_lock(m), m_mixer(mixer) {}
        Mixer* operator->() const { return &m_mixer; }

    private:
        std::unique_lock<std::mutex> m_lock;
        Mixer& m_mixer;
    };
    Locked mixer();

    // Without a device, lets `seconds` of sound pass unheard, so lines end and
    // music fades as they would. With a device it does nothing.
    void update(float seconds);

    // A sound in the head; unknown names are ignored.
    void play(const std::string& name, float gain = 1.f);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace vf::audio
