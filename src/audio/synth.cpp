#include "audio/synth.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vf::audio {

namespace {

constexpr float kTau = 6.28318530718f;

struct Noise {
    uint32_t s;
    float operator()()
    {
        s = s * 1664525u + 1013904223u;
        return float(s >> 8) / float(1u << 23) - 1.f;
    }
};

// One-pole low pass; high pass is the input minus it.
struct LowPass {
    float k, y = 0.f;
    explicit LowPass(float hz) : k(1.f - std::exp(-kTau * hz / float(kSampleRate))) {}
    float operator()(float x)
    {
        y += k * (x - y);
        return y;
    }
};

std::vector<float> buffer(float seconds)
{
    return std::vector<float>(size_t(seconds * float(kSampleRate)), 0.f);
}

float timeOf(size_t i) { return float(i) / float(kSampleRate); }

// Rises over `attack` seconds, then decays exponentially.
float env(float t, float attack, float decay)
{
    return t < attack ? t / attack : std::exp(-(t - attack) / decay);
}

// Scale to `peak` and fade the last 8 ms so no one-shot ends with a click.
std::vector<float> finish(std::vector<float> v, float peak, bool fadeTail = true)
{
    float m = 0.f;
    for (const float x : v)
        m = std::max(m, std::abs(x));
    if (m > 0.f)
        for (float& x : v)
            x *= peak / m;
    if (fadeTail) {
        const size_t n = std::min(v.size(), size_t(kSampleRate / 125));
        for (size_t i = 0; i < n; ++i)
            v[v.size() - 1 - i] *= float(i) / float(n);
    }
    return v;
}

// Band-limited noise with an envelope plus an optional damped tone.
std::vector<float> hit(float seconds, uint32_t seed, float lowHz, float highHz,
                       float attack, float decay, float toneHz, float toneGain, float peak)
{
    std::vector<float> v = buffer(seconds);
    Noise n { seed };
    LowPass lp(lowHz), hp(highHz);
    for (size_t i = 0; i < v.size(); ++i) {
        const float t = timeOf(i);
        const float x = lp(n());
        v[i] = (x - hp(x)) * env(t, attack, decay);
        if (toneHz > 0.f)
            v[i] += toneGain * std::sin(kTau * toneHz * t) * env(t, 0.002f, decay * 0.8f);
    }
    return finish(std::move(v), peak);
}

std::vector<float> chime()
{
    std::vector<float> v = buffer(0.5f);
    for (size_t i = 0; i < v.size(); ++i) {
        const float t = timeOf(i);
        v[i] = std::sin(kTau * 660.f * t) * env(t, 0.005f, 0.09f);
        if (t > 0.11f)
            v[i] += std::sin(kTau * 990.f * (t - 0.11f)) * env(t - 0.11f, 0.005f, 0.12f);
    }
    return finish(std::move(v), 0.5f);
}

std::vector<float> sweep(float seconds, float from, float to, float peak)
{
    std::vector<float> v = buffer(seconds);
    float phase = 0.f;
    for (size_t i = 0; i < v.size(); ++i) {
        const float u = float(i) / float(v.size());
        phase += kTau * (from + (to - from) * u) / float(kSampleRate);
        v[i] = std::sin(phase) * std::sin(u * 3.14159265f);
    }
    return finish(std::move(v), peak);
}

// Static with a few morse-like beeps.
std::vector<float> radio()
{
    std::vector<float> v = buffer(1.6f);
    Noise n { 77u };
    LowPass lp(3200.f), hp(500.f);
    for (size_t i = 0; i < v.size(); ++i) {
        const float t = timeOf(i);
        const float x = lp(n());
        const float gate = std::fmod(t, 0.32f) < (std::fmod(t, 0.96f) < 0.32f ? 0.22f : 0.09f)
            ? 1.f : 0.f;
        const float crackle = (x - hp(x)) * (0.5f + 0.5f * std::sin(kTau * 3.1f * t));
        v[i] = crackle * 0.8f + (t > 0.25f ? 0.35f * gate * std::sin(kTau * 740.f * t) : 0.f);
        v[i] *= std::min(1.f, t / 0.02f) * std::min(1.f, (1.6f - t) / 0.2f);
    }
    return finish(std::move(v), 0.5f);
}

// A small engine catching: a low saw that speeds up.
std::vector<float> generator()
{
    std::vector<float> v = buffer(2.4f);
    Noise n { 5u };
    LowPass lp(900.f);
    float phase = 0.f;
    for (size_t i = 0; i < v.size(); ++i) {
        const float t = timeOf(i);
        phase += (18.f + 40.f * std::min(1.f, t / 1.4f)) / float(kSampleRate);
        const float saw = 2.f * std::fmod(phase, 1.f) - 1.f;
        v[i] = lp(saw + 0.4f * n()) * std::min(1.f, t / 0.15f) *
               std::min(1.f, (2.4f - t) / 0.5f);
    }
    return finish(std::move(v), 0.6f);
}

// A distant ship's horn: two detuned low saws through a low pass.
std::vector<float> horn()
{
    std::vector<float> v = buffer(3.2f);
    LowPass lp(520.f);
    for (size_t i = 0; i < v.size(); ++i) {
        const float t = timeOf(i);
        const float a = 2.f * std::fmod(t * 98.f, 1.f) - 1.f;
        const float b = 2.f * std::fmod(t * 130.6f, 1.f) - 1.f;
        v[i] = lp(a + b) * std::min(1.f, t / 0.35f) * std::min(1.f, (3.2f - t) / 0.9f);
    }
    return finish(std::move(v), 0.6f);
}

// Surf: slow swells of low-passed noise; the tail is cross-faded into the head.
std::vector<float> waves()
{
    constexpr float kLen = 9.f, kFade = 1.f;
    std::vector<float> raw = buffer(kLen + kFade);
    Noise n { 1234u };
    LowPass lp(700.f), foam(2600.f);
    for (size_t i = 0; i < raw.size(); ++i) {
        const float t = timeOf(i);
        const float swell = 0.5f - 0.5f * std::cos(kTau * t / (kLen / 2.f));
        const float x = n();
        raw[i] = lp(x) * (0.25f + 0.75f * swell) + 0.12f * foam(x) * swell * swell;
    }
    std::vector<float> v = buffer(kLen);
    const size_t fade = raw.size() - v.size();
    for (size_t i = 0; i < v.size(); ++i) {
        v[i] = raw[i];
        if (i < fade) {
            const float u = float(i) / float(fade);
            v[i] = raw[i] * u + raw[v.size() + i] * (1.f - u);
        }
    }
    return finish(std::move(v), 0.35f, false);
}

// A gull calling: a few falling "kee-ow" syllables with a nasal edge.
std::vector<float> gull()
{
    std::vector<float> v = buffer(1.35f);
    float phase = 0.f;
    for (size_t i = 0; i < v.size(); ++i) {
        const float t = timeOf(i);
        const int n = int(t / 0.42f);
        const float u = (t - 0.42f * float(n)) / 0.34f; // position in the syllable
        if (n > 2 || u > 1.f)
            continue;
        const float rise = std::min(u / 0.18f, 1.f);
        const float hz = 1250.f + 900.f * rise - 800.f * std::max(0.f, u - 0.18f) -
                         90.f * float(n);
        phase += kTau * hz / float(kSampleRate);
        const float voice = std::sin(phase) + 0.45f * std::sin(2.f * phase) +
                            0.25f * std::sin(3.f * phase);
        const float shape = std::sin(std::min(u, 1.f) * 3.14159265f);
        v[i] = voice * shape * (1.f - 0.22f * float(n));
    }
    return finish(std::move(v), 0.28f);
}

// A wood fire: a low rumble of flame and sparse sharp pops, seamless as a loop.
std::vector<float> crackle()
{
    std::vector<float> v = buffer(3.f);
    Noise n { 5u };
    LowPass rumble(420.f), air(1800.f);
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = 0.35f * rumble(n()) + 0.06f * air(n());
    Noise when { 313u };
    // pops: a few ms of bright noise at random moments, away from the loop's seam
    for (int k = 0; k < 26; ++k) {
        const float start = 0.08f + 2.8f * (when() * 0.5f + 0.5f);
        const float loud = 0.35f + 0.65f * (when() * 0.5f + 0.5f);
        LowPass bright(4200.f);
        const size_t from = size_t(start * float(kSampleRate));
        for (size_t i = 0; i < size_t(0.012f * float(kSampleRate)) && from + i < v.size(); ++i) {
            const float t = timeOf(i);
            v[from + i] += loud * bright(n()) * std::exp(-t / 0.003f);
        }
    }
    for (size_t i = 0; i < v.size(); ++i) { // a fade at both ends makes it loop cleanly
        const float edge = std::min(1.f, std::min(timeOf(i), timeOf(v.size() - 1 - i)) / 0.05f);
        v[i] *= edge;
    }
    return finish(std::move(v), 0.5f, false);
}

} // namespace

std::vector<std::string> soundNames()
{
    return { "step_sand", "step_grass", "step_wood", "step_stone", "step_water",
             "jump",      "land",       "pickup",    "dig",        "radio",
             "generator", "horn",       "waves",     "click",      "gull",
             "chop",      "crackle" };
}

bool isLoop(const std::string& name) { return name == "waves" || name == "crackle"; }

std::vector<float> synthSound(const std::string& name)
{
    //            seconds seed  low    high   attack  decay  tone   gain  peak
    if (name == "step_sand")
        return hit(0.22f, 11u, 1500.f, 180.f, 0.015f, 0.045f, 0.f, 0.f, 0.35f);
    if (name == "step_grass")
        return hit(0.22f, 23u, 5000.f, 900.f, 0.012f, 0.040f, 0.f, 0.f, 0.28f);
    if (name == "step_wood")
        return hit(0.18f, 31u, 2200.f, 300.f, 0.002f, 0.030f, 175.f, 0.5f, 0.40f);
    if (name == "step_stone")
        return hit(0.15f, 41u, 4200.f, 600.f, 0.001f, 0.022f, 420.f, 0.15f, 0.35f);
    if (name == "step_water")
        return hit(0.35f, 53u, 2400.f, 350.f, 0.040f, 0.090f, 0.f, 0.f, 0.35f);
    if (name == "land")
        return hit(0.28f, 61u, 800.f, 60.f, 0.003f, 0.060f, 78.f, 0.8f, 0.55f);
    if (name == "dig")
        return hit(0.32f, 71u, 2600.f, 150.f, 0.008f, 0.075f, 110.f, 0.4f, 0.55f);
    if (name == "click")
        return hit(0.05f, 83u, 6000.f, 1500.f, 0.001f, 0.008f, 900.f, 0.3f, 0.30f);
    if (name == "jump")
        return sweep(0.16f, 180.f, 340.f, 0.22f);
    if (name == "pickup")
        return chime();
    if (name == "radio")
        return radio();
    if (name == "generator")
        return generator();
    if (name == "gull")
        return gull();
    if (name == "horn")
        return horn();
    if (name == "waves")
        return waves();
    if (name == "chop")
        return hit(0.28f, 97u, 1100.f, 80.f, 0.002f, 0.055f, 150.f, 0.9f, 0.6f);
    if (name == "crackle")
        return crackle();
    return {};
}

} // namespace vf::audio
