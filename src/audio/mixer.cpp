#include "audio/mixer.hpp"

#include "audio/synth.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace vf::audio {

namespace {

constexpr size_t kMaxShots = 32;
constexpr float kFadeSeconds = 2.5f; // music cross-fade
constexpr size_t kLineGap = size_t(kSampleRate) * 35 / 100;
constexpr float kDuckMusic = 0.35f, kDuckEffects = 0.6f;
constexpr float kBlockSeconds = float(kBlock) / float(kSampleRate);
constexpr float kPcm = 1.f / 32768.f;

// Above 0.9 the mix bends instead of clipping.
float soften(float v)
{
    const float a = std::abs(v);
    if (a <= 0.9f)
        return v;
    return std::copysign(0.9f + 0.1f * std::tanh((a - 0.9f) * 10.f), v);
}

} // namespace

float distanceGain(float distance, float nearDist, float farDist)
{
    if (distance <= nearDist)
        return 1.f;
    if (distance >= farDist || farDist <= nearDist)
        return 0.f;
    const float t = (farDist - distance) / (farDist - nearDist);
    return t * t;
}

Mixer::Mixer()
    : m_pan(makePanSpatializer()), m_slotBuf(size_t(kSpatialSlots * kBlock), 0.f),
      m_left(kBlock, 0.f), m_right(kBlock, 0.f)
{
}

void Mixer::define(const std::string& name, std::vector<Clip> variants)
{
    std::erase_if(variants, [](const Clip& c) { return c.frames() == 0; });
    const auto plays = [&](const Sound& s) { return s.name == name; };
    std::erase_if(m_shots, plays);
    std::erase_if(m_loops, [&](const auto& kv) { return plays(kv.second); });
    std::erase_if(m_decks, [&](const Deck& d) { return d.name == name; });
    std::erase_if(m_speech, [&](const Line& l) { return l.name == name; });
    if (variants.empty())
        m_bank.erase(name);
    else
        m_bank[name] = std::move(variants);
}

const Clip* Mixer::pick(const std::string& name)
{
    const auto it = m_bank.find(name);
    if (it == m_bank.end())
        return nullptr;
    const std::vector<Clip>& v = it->second;
    return &v[v.size() == 1 ? 0 : size_t(m_rng() % uint32_t(v.size()))];
}

void Mixer::play(const std::string& name, float gain)
{
    const Clip* c = pick(name);
    if (!c || m_shots.size() >= kMaxShots)
        return;
    ++m_played[name];
    Sound s;
    s.clip = c;
    s.name = name;
    s.gain = gain;
    m_shots.push_back(std::move(s));
}

void Mixer::playAt(const std::string& name, const Place& place, float gain)
{
    // a call nobody can hear is not started at all
    if (distanceGain(glm::distance(m_listener.pos, place.pos), place.nearDist,
                     place.farDist) <= 0.f)
        return;
    const size_t before = m_shots.size();
    play(name, gain);
    if (m_shots.size() == before)
        return;
    m_shots.back().placed = true;
    m_shots.back().place = place;
}

void Mixer::loop(const std::string& key, const std::string& name, float gain,
                 const Place* place)
{
    auto it = m_loops.find(key);
    if (it == m_loops.end() || it->second.name != name) {
        const Clip* c = pick(name);
        if (!c)
            return;
        ++m_played[name];
        Sound s;
        s.clip = c;
        s.name = name;
        s.loop = true;
        it = m_loops.insert_or_assign(key, std::move(s)).first;
    }
    it->second.gain = gain;
    it->second.placed = place != nullptr;
    if (place)
        it->second.place = *place;
}

void Mixer::stopLoop(const std::string& key) { m_loops.erase(key); }

void Mixer::music(const std::string& name)
{
    if (name == m_musicName)
        return;
    const Clip* c = name.empty() ? nullptr : pick(name);
    if (!name.empty() && !c)
        return;
    m_musicName = name;
    if (!c)
        return;
    // a piece that is still fading out comes back where it is
    for (const Deck& d : m_decks)
        if (d.name == name)
            return;
    m_decks.push_back({ name, c, 0, 0.f });
}

void Mixer::say(const std::string& name)
{
    if (const Clip* c = pick(name)) {
        ++m_played[name];
        m_speech.push_back({ name, c });
    }
}

void Mixer::hush()
{
    m_speech.clear();
    m_speechAt = 0;
    m_speechGap = 0;
}

std::string Mixer::speaking() const
{
    return m_speech.empty() ? std::string() : m_speech.front().name;
}

float Mixer::speakingLevel() const
{
    if (m_speech.empty())
        return -1.f;
    const Clip* c = m_speech.front().clip;
    if (!c || c->frames() == 0 || m_speechGap > 0)
        return 0.f;
    const size_t ch = size_t(c->channels);
    const auto rms = [&](size_t from, size_t to) {
        double sum = 0.0;
        size_t n = 0;
        for (size_t f = from; f < to && f < c->frames(); f += 4, ++n) {
            const double v = c->pcm[f * ch] / 32768.0;
            sum += v * v;
        }
        return n ? float(std::sqrt(sum / double(n))) : 0.f;
    };
    // the loudest 40 ms stretch of the line sets the scale
    const size_t win = size_t(kSampleRate) / 25;
    float peak = 0.f;
    for (size_t f = 0; f < c->frames(); f += win)
        peak = std::max(peak, rms(f, f + win));
    if (peak < 1e-4f)
        return 0.f;
    const size_t at = m_speechAt > win / 2 ? m_speechAt - win / 2 : 0;
    return std::clamp(rms(at, at + win) / (0.7f * peak), 0.f, 1.f);
}

bool Mixer::queued(const std::string& name) const
{
    return std::any_of(m_speech.begin(), m_speech.end(),
                       [&](const Line& l) { return l.name == name; });
}

unsigned Mixer::timesPlayed(const std::string& name) const
{
    const auto it = m_played.find(name);
    return it == m_played.end() ? 0u : it->second;
}

void Mixer::setVolumes(float music, float effects, float voice)
{
    m_musicVol = std::clamp(music, 0.f, 1.f);
    m_effectsVol = std::clamp(effects, 0.f, 1.f);
    m_voiceVol = std::clamp(voice, 0.f, 1.f);
}

void Mixer::setBinaural(std::unique_ptr<Spatializer> binaural)
{
    m_binaural = std::move(binaural);
}

void Mixer::renderBlock(float* left, float* right)
{
    std::fill(left, left + kBlock, 0.f);
    std::fill(right, right + kBlock, 0.f);
    const bool speaking = !m_speech.empty() && !m_speechPaused;
    // the duck follows in about a third of a second
    m_duck += ((speaking ? 0.f : 1.f) - m_duck) * (kBlockSeconds / 0.12f);
    const float duckMusic = kDuckMusic + (1.f - kDuckMusic) * m_duck;
    const float effects = m_effectsVol * m_worldLevel *
                          (kDuckEffects + (1.f - kDuckEffects) * m_duck);

    // ---- placed sounds: the loudest ones get the spatialiser's slots
    std::vector<std::pair<float, Sound*>> placed;
    const auto each = [&](const auto& fn) {
        for (Sound& s : m_shots)
            fn(s);
        for (auto& kv : m_loops)
            fn(kv.second);
    };
    each([&](Sound& s) {
        if (!s.placed)
            return;
        const float g = s.gain * distanceGain(glm::distance(m_listener.pos, s.place.pos),
                                              s.place.nearDist, s.place.farDist);
        if (g > 0.f)
            placed.push_back({ g, &s });
    });
    std::stable_sort(placed.begin(), placed.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    if (placed.size() > size_t(kSpatialSlots))
        placed.resize(size_t(kSpatialSlots));
    std::array<bool, kSpatialSlots> taken {};
    const auto chosen = [&](const Sound* s) {
        return std::any_of(placed.begin(), placed.end(),
                           [&](const auto& p) { return p.second == s; });
    };
    each([&](Sound& s) {
        if (!s.placed)
            return;
        if (s.slot >= 0 && chosen(&s) && !taken[size_t(s.slot)]) {
            taken[size_t(s.slot)] = true;
        } else {
            s.slot = -1;
            s.level = -1.f;
        }
    });
    std::fill(m_slotBuf.begin(), m_slotBuf.end(), 0.f);
    for (auto& [g, s] : placed) {
        if (s->slot < 0) {
            const auto free = std::find(taken.begin(), taken.end(), false);
            s->slot = int(free - taken.begin());
            *free = true;
        }
        const glm::vec2 dir = directionOf(m_listener, s->place.pos);
        spatializer().setDirection(s->slot, dir.x, dir.y);
    }

    // ---- advance every effect; unheard ones keep their time
    each([&](Sound& s) {
        const size_t n = s.clip->frames();
        float target = s.gain * effects;
        float* slot = nullptr;
        if (s.placed) {
            target *= distanceGain(glm::distance(m_listener.pos, s.place.pos),
                                   s.place.nearDist, s.place.farDist);
            if (s.slot >= 0)
                slot = m_slotBuf.data() + size_t(s.slot) * kBlock;
        }
        const float from = s.level < 0.f ? target : s.level;
        const bool heard = !s.placed || slot;
        for (int i = 0; i < kBlock; ++i) {
            if (s.at >= n) {
                if (!s.loop)
                    break;
                s.at = 0;
            }
            if (heard) {
                const float v = float(s.clip->pcm[s.at * size_t(s.clip->channels)]) *
                                kPcm * (from + (target - from) * float(i + 1) / kBlock);
                if (slot) {
                    slot[i] += v;
                } else {
                    left[i] += v;
                    right[i] += v;
                }
            }
            ++s.at;
        }
        s.level = heard ? target : -1.f;
    });
    std::erase_if(m_shots,
                  [](const Sound& s) { return s.at >= s.clip->frames(); });
    if (!placed.empty())
        m_tail = 16;
    if (m_tail > 0) {
        --m_tail;
        std::array<const float*, kSpatialSlots> in {};
        for (int i = 0; i < kSpatialSlots; ++i)
            in[size_t(i)] = m_slotBuf.data() + size_t(i) * kBlock;
        spatializer().process(in.data(), left, right);
    }

    // ---- music
    const float step = kBlockSeconds / kFadeSeconds;
    for (Deck& d : m_decks) {
        const float from = d.level;
        d.level = std::clamp(d.level + (d.name == m_musicName ? step : -step), 0.f, 1.f);
        const size_t n = d.clip->frames();
        const int ch = d.clip->channels;
        for (int i = 0; i < kBlock; ++i) {
            if (d.at >= n)
                d.at = 0;
            const float g = (from + (d.level - from) * float(i + 1) / kBlock) *
                            m_musicVol * duckMusic * kPcm;
            left[i] += float(d.clip->pcm[d.at * size_t(ch)]) * g;
            right[i] += float(d.clip->pcm[d.at * size_t(ch) + size_t(ch - 1)]) * g;
            ++d.at;
        }
    }
    std::erase_if(m_decks, [&](const Deck& d) {
        return d.level <= 0.f && d.name != m_musicName;
    });

    // ---- speech, one line after another
    if (!m_speechPaused) {
        for (int i = 0; i < kBlock && !m_speech.empty(); ++i) {
            if (m_speechGap > 0) {
                --m_speechGap;
                continue;
            }
            const Clip& c = *m_speech.front().clip;
            if (m_speechAt >= c.frames()) {
                m_speech.pop_front();
                m_speechAt = 0;
                m_speechGap = m_speech.empty() ? 0 : kLineGap;
                continue;
            }
            const float v = float(c.pcm[m_speechAt++ * size_t(c.channels)]) * kPcm *
                            m_voiceVol;
            left[i] += v;
            right[i] += v;
        }
    }

    for (int i = 0; i < kBlock; ++i) {
        left[i] = soften(left[i] * m_master);
        right[i] = soften(right[i] * m_master);
    }
}

void Mixer::render(float* out, size_t frames)
{
    for (size_t i = 0; i < frames; ++i) {
        if (m_blockAt >= size_t(kBlock)) {
            renderBlock(m_left.data(), m_right.data());
            m_blockAt = 0;
        }
        out[2 * i] = m_left[m_blockAt];
        out[2 * i + 1] = m_right[m_blockAt];
        ++m_blockAt;
    }
}

} // namespace vf::audio
