// Procedural game sounds (audio/synth.hpp): every sound exists, is audible,
// stays inside [-1, 1], is deterministic, and the ambience loops cleanly.
#include <doctest/doctest.h>

#include <audio/synth.hpp>

#include <algorithm>
#include <cmath>

using vf::audio::kSampleRate;
using vf::audio::soundNames;
using vf::audio::synthSound;

TEST_CASE("game audio: every named sound is audible and in range")
{
    const auto names = soundNames();
    for (const char* need : { "step_sand", "step_grass", "step_wood", "step_stone",
                              "step_water", "jump", "land", "pickup", "dig", "radio",
                              "generator", "horn", "waves", "click", "gull" })
        CHECK_MESSAGE(std::find(names.begin(), names.end(), need) != names.end(), need);
    for (const std::string& n : names) {
        const std::vector<float> s = synthSound(n);
        REQUIRE_MESSAGE(s.size() > size_t(kSampleRate / 50), n);
        CHECK_MESSAGE(s.size() <= size_t(kSampleRate * 12), n);
        float peak = 0.f;
        bool finite = true;
        for (const float v : s) {
            finite = finite && std::isfinite(v);
            peak = std::max(peak, std::abs(v));
        }
        CHECK_MESSAGE(finite, n);
        CHECK_MESSAGE(peak > 0.05f, n);
        CHECK_MESSAGE(peak <= 1.0f, n);
        CHECK_MESSAGE(synthSound(n) == s, n);
    }
}

TEST_CASE("game audio: one-shots end quietly and the ambience loops without a jump")
{
    for (const std::string& n : soundNames()) {
        const std::vector<float> s = synthSound(n);
        if (vf::audio::isLoop(n)) {
            float typical = 0.f;
            for (size_t i = 1; i < s.size(); ++i)
                typical = std::max(typical, std::abs(s[i] - s[i - 1]));
            CHECK_MESSAGE(std::abs(s.front() - s.back()) <= typical, n);
        } else {
            CHECK_MESSAGE(std::abs(s.back()) < 0.02f, n);
        }
    }
    CHECK(vf::audio::isLoop("waves"));
    CHECK_FALSE(vf::audio::isLoop("pickup"));
    CHECK(synthSound("no such sound").empty());
}
