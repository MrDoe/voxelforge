// The game's mixer (audio/mixer.hpp), checked by rendering into buffers. No
// sound device is involved.
#include <core/camera.hpp>
#include <doctest/doctest.h>

#include <audio/mixer.hpp>
#include <audio/synth.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unistd.h>

using namespace vf::audio;

namespace {

Clip tone(float seconds, float level = 0.5f, int channels = 1, float hz = 700.f)
{
    Clip c;
    c.channels = channels;
    const size_t n = size_t(seconds * kSampleRate);
    for (size_t i = 0; i < n; ++i)
        for (int k = 0; k < channels; ++k)
            c.pcm.push_back(int16_t(std::sin(6.2831853f * hz * float(i) / kSampleRate) *
                                    level * 32767.f));
    return c;
}

struct Level {
    float left = 0.f, right = 0.f;
};

Level rms(Mixer& m, float seconds)
{
    std::vector<float> out(size_t(seconds * kSampleRate) * 2);
    m.render(out.data(), out.size() / 2);
    Level l;
    for (size_t i = 0; i < out.size(); i += 2) {
        l.left += out[i] * out[i];
        l.right += out[i + 1] * out[i + 1];
    }
    l.left = std::sqrt(l.left / float(out.size() / 2));
    l.right = std::sqrt(l.right / float(out.size() / 2));
    return l;
}

constexpr float kNorth = 1.5707963f;

} // namespace

TEST_CASE("mixer: distance fades from full to nothing")
{
    CHECK(distanceGain(0.5f, 2.f, 30.f) == 1.f);
    CHECK(distanceGain(2.f, 2.f, 30.f) == 1.f);
    CHECK(distanceGain(30.f, 2.f, 30.f) == 0.f);
    CHECK(distanceGain(99.f, 2.f, 30.f) == 0.f);
    CHECK(distanceGain(10.f, 2.f, 30.f) > distanceGain(20.f, 2.f, 30.f));
}

TEST_CASE("mixer: what is on the right of the screen sounds on the right")
{
    for (const float yaw : { 0.0f, 1.5707963f, 3.0f, -2.2f }) {
        CAPTURE(yaw);
        vf::Camera eye; // what the renderer draws with
        eye.yaw = yaw;
        eye.pitch = 0.0f;
        Listener l;
        l.yaw = yaw;
        // azimuth is positive to the left
        CHECK(directionOf(l, eye.right() * 5.0f).x == doctest::Approx(-90.0f));
        CHECK(directionOf(l, eye.right() * -5.0f).x == doctest::Approx(90.0f));
    }
}

TEST_CASE("mixer: directions are measured from where the listener looks")
{
    Listener l;
    l.yaw = kNorth; // facing +z
    CHECK(directionOf(l, { 0, 0, 5 }).x == doctest::Approx(0.f).epsilon(0.01));
    CHECK(directionOf(l, { 5, 0, 0 }).x == doctest::Approx(90.f));   // +x is on screen left
    CHECK(directionOf(l, { -5, 0, 0 }).x == doctest::Approx(-90.f)); // -x on screen right
    CHECK(std::abs(directionOf(l, { 0, 0, -5 }).x) == doctest::Approx(180.f));
    CHECK(directionOf(l, { 0, 5, 5 }).y == doctest::Approx(45.f));
    l.pitch = 0.7853982f; // looking up at it
    CHECK(directionOf(l, { 0, 5, 5 }).y == doctest::Approx(0.f).epsilon(0.01));
}

TEST_CASE("mixer: a sound in the head plays once on both sides, and ends")
{
    Mixer m;
    m.define("beep", { tone(0.2f) });
    m.play("beep");
    m.play("unknown");
    CHECK(m.soundCount() == 1);
    CHECK(m.timesPlayed("beep") == 1);
    const Level on = rms(m, 0.1f);
    CHECK(on.left > 0.2f);
    CHECK(on.left == doctest::Approx(on.right));
    rms(m, 0.3f);
    CHECK(m.soundCount() == 0);
    CHECK(rms(m, 0.1f).left == 0.f);
}

TEST_CASE("mixer: placed sounds come from their side and fade with distance")
{
    Mixer m;
    m.setSpatial(false); // plain panning, so the levels are exact
    m.define("beep", { tone(1.0f) });
    Listener l;
    l.yaw = kNorth;
    m.setListener(l);
    m.playAt("beep", { { 3.f, 0.f, 0.f }, 2.f, 30.f }); // facing +z, +x is left
    const Level left = rms(m, 0.2f);
    CHECK(left.left > 5.f * left.right);
    rms(m, 1.0f);
    m.playAt("beep", { { -12.f, 0.f, 0.f }, 2.f, 30.f }); // far to the right
    const Level right = rms(m, 0.2f);
    CHECK(right.right > 5.f * right.left);
    CHECK(right.right < left.left);
    rms(m, 1.0f);
    m.playAt("beep", { { -90.f, 0.f, 0.f }, 2.f, 30.f }); // out of earshot
    CHECK(m.soundCount() == 0);
}

TEST_CASE("mixer: more placed sounds than slots keeps the nearest and stays bounded")
{
    Mixer m;
    m.setSpatial(false);
    m.define("beep", { tone(0.5f, 0.9f) });
    for (int i = 0; i < 30; ++i)
        m.playAt("beep", { { float(i % 5) - 2.f, 0.f, 1.f }, 4.f, 30.f });
    std::vector<float> out(4096 * 2);
    m.render(out.data(), 4096);
    for (const float v : out)
        REQUIRE(std::abs(v) <= 1.0f);
    rms(m, 0.6f);
    CHECK(m.soundCount() == 0);
}

TEST_CASE("mixer: a loop repeats until stopped and follows its gain")
{
    Mixer m;
    m.define("surf", { tone(0.05f) });
    m.loop("shore", "surf", 1.f);
    CHECK(rms(m, 0.5f).left > 0.2f);
    CHECK(m.looping("shore"));
    m.loop("shore", "surf", 0.25f);
    rms(m, 0.05f);
    CHECK(rms(m, 0.3f).left < 0.12f);
    CHECK(m.timesPlayed("surf") == 1);
    m.stopLoop("shore");
    CHECK(rms(m, 0.1f).left < 0.01f);
}

TEST_CASE("mixer: spoken lines queue up, music steps back for them, hush drops them")
{
    Mixer m;
    m.define("song", { tone(1.f, 0.4f, 2, 220.f) });
    m.define("one", { tone(0.3f, 0.01f) }); // quiet, so the music is measured
    m.define("two", { tone(0.3f, 0.01f) });
    m.music("song");
    rms(m, 3.f);
    const float alone = rms(m, 0.5f).left;
    m.say("one");
    m.say("two");
    CHECK(m.speaking() == "one");
    CHECK(m.queued("two"));
    rms(m, 0.25f);
    CHECK(rms(m, 0.04f).left < 0.6f * alone);
    rms(m, 0.4f);
    CHECK(m.speaking() == "two");
    m.hush();
    CHECK(m.speaking().empty());
    rms(m, 1.f);
    CHECK(rms(m, 0.5f).left == doctest::Approx(alone).epsilon(0.1));
    // paused speech waits
    m.say("one");
    m.setSpeechPaused(true);
    rms(m, 1.f);
    CHECK(m.speaking() == "one");
    m.setSpeechPaused(false);
    rms(m, 1.f);
    CHECK(m.speaking().empty());
}

TEST_CASE("mixer: music cross-fades and each volume turns down its own kind")
{
    Mixer m;
    m.define("a", { tone(1.f, 0.4f, 2, 220.f) });
    m.define("b", { tone(1.f, 0.4f, 2, 330.f) });
    m.music("a");
    CHECK(rms(m, 0.1f).left < 0.05f); // fades in
    rms(m, 3.f);
    CHECK(rms(m, 0.2f).left > 0.2f);
    m.music("b");
    CHECK(m.musicName() == "b");
    CHECK(rms(m, 0.2f).left > 0.15f); // no gap
    rms(m, 3.f);
    m.setVolumes(0.f, 1.f, 1.f);
    rms(m, 0.05f);
    CHECK(rms(m, 0.2f).left == 0.f);
    m.define("beep", { tone(0.4f) });
    m.play("beep");
    CHECK(rms(m, 0.1f).left > 0.2f); // effects are not music
    rms(m, 0.5f);
    m.setVolumes(1.f, 0.f, 1.f);
    m.play("beep");
    rms(m, 0.05f);
    CHECK(m.soundCount() == 1);
    m.music("");
    rms(m, 3.f);
    CHECK(rms(m, 0.05f).left == 0.f);
}

TEST_CASE("mixer: redefining a sound while it plays is safe")
{
    Mixer m;
    m.define("beep", { tone(0.5f) });
    m.play("beep");
    m.loop("x", "beep", 1.f);
    m.music("beep");
    m.say("beep");
    m.define("beep", { tone(0.1f) });
    CHECK(m.soundCount() == 0);
    CHECK(m.speaking().empty());
    rms(m, 0.1f);
}

TEST_CASE("mixer: files decode to the mixer's rate; missing ones fail with a message")
{
    namespace fs = std::filesystem;
    const fs::path p = fs::temp_directory_path() /
                       ("vf_clip_" + std::to_string(getpid()) + ".wav");
    // 0.1 s of 16-bit mono at 22050 Hz
    {
        const uint32_t n = 2205, data = n * 2, rate = 22050;
        std::FILE* f = std::fopen(p.string().c_str(), "wb");
        REQUIRE(f);
        const auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
        const auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
        std::fputs("RIFF", f); u32(36 + data); std::fputs("WAVEfmt ", f);
        u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
        std::fputs("data", f); u32(data);
        for (uint32_t i = 0; i < n; ++i)
            u16(uint16_t(int16_t(8000 * std::sin(float(i) * 0.1f))));
        std::fclose(f);
    }
    Clip c;
    std::string err;
    REQUIRE(decodeClip(p.string(), 2, c, err));
    CHECK(c.channels == 2);
    CHECK(c.frames() == doctest::Approx(4410).epsilon(0.02));
    CHECK_FALSE(decodeClip(p.string() + ".missing", 1, c, err));
    CHECK_FALSE(err.empty());
    fs::remove(p);
}

TEST_CASE("mixer: the binaural spatialiser, when built, places a source on its side")
{
    auto bin = makeBinauralSpatializer(kSampleRate);
#ifdef VF_HAS_SAF
    REQUIRE(bin);
#endif
    if (!bin) {
        MESSAGE("built without the Spatial Audio Framework");
        return;
    }
    Mixer m;
    m.setBinaural(std::move(bin));
    m.setSpatial(true);
    m.define("beep", { tone(1.0f, 0.5f, 1, 3000.f) });
    Listener l;
    l.yaw = kNorth;
    m.setListener(l);
    const auto at = [&](glm::vec3 pos) {
        m.playAt("beep", { pos, 2.f, 30.f });
        rms(m, 0.2f);
        const Level v = rms(m, 0.4f);
        rms(m, 1.0f);
        return v;
    };
    const Level left = at({ 1.5f, 0.f, 0.f });
    const Level right = at({ -1.5f, 0.f, 0.f });
    const Level ahead = at({ 0.f, 0.f, 1.5f });
    CHECK(left.left > 2.f * left.right);
    CHECK(right.right > 2.f * right.left);
    CHECK(ahead.left == doctest::Approx(ahead.right).epsilon(0.35));
    // about as loud as the stereo pan, so switching 3D audio is not a jump
    m.setSpatial(false);
    const Level pan = at({ 0.f, 0.f, 1.5f });
    MESSAGE("ahead: binaural " << ahead.left << ", pan " << pan.left);
    CHECK(ahead.left > 0.5f * pan.left);
    CHECK(ahead.left < 2.0f * pan.left);
}
