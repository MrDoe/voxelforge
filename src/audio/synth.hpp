#pragma once
// Procedural game sounds: mono float buffers generated at start-up, so the
// game ships no audio files. Pure and deterministic (fixed noise seed per
// sound), which is what lets the unit tests pin them without a sound card.
#include <string>
#include <vector>

namespace vf::audio {

inline constexpr int kSampleRate = 44100;

std::vector<std::string> soundNames();
// True for ambience that is meant to repeat.
bool isLoop(const std::string& name);
// Samples in [-1, 1]; empty for an unknown name.
std::vector<float> synthSound(const std::string& name);

} // namespace vf::audio
