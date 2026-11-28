#pragma once
// Playback of the synthesised sounds through one miniaudio device. Sound is
// decoration: every failure is logged once and the game runs on silently, and
// an engine that was never initialised ignores every call.
#include <memory>
#include <string>

namespace vf::audio {

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Open the default output device and synthesise the sounds. False when
    // there is no device, or VF_NO_AUDIO is set.
    bool init();
    void shutdown();
    bool active() const;

    // A one-shot; unknown names are ignored.
    void play(const std::string& name, float gain = 1.f);
    // Start a looping sound, or change its volume.
    void loop(const std::string& name, float gain);
    // Master volume 0..1 (the pause menu turns it down).
    void setVolume(float v);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace vf::audio
