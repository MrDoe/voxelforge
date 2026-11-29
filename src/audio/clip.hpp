#pragma once
// A decoded piece of audio held in memory: 16-bit PCM at the mixer's rate,
// mono or stereo.
#include <cstdint>
#include <string>
#include <vector>

namespace vf::audio {

struct Clip {
    int channels = 1;
    std::vector<int16_t> pcm; // interleaved
    size_t frames() const { return channels > 0 ? pcm.size() / size_t(channels) : 0; }
};

// Decode a WAV, FLAC or MP3 file, converted to `channels` (1 or 2) at
// kSampleRate. False with `err` when it cannot be read or holds nothing.
bool decodeClip(const std::string& path, int channels, Clip& out, std::string& err);

// A mono clip from samples in [-1, 1] (the synthesised sounds).
Clip clipFromSamples(const std::vector<float>& samples);

} // namespace vf::audio
