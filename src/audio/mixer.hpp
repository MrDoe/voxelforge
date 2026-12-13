#pragma once
// The game's software mixer: effects heard "in the head", effects and loops
// placed in the world, music with cross-fades, and a queue of spoken lines.
// Pure (no device, no files), so it is tested by rendering into buffers.
#include "audio/clip.hpp"
#include "audio/spatial.hpp"

#include <deque>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace vf::audio {

// A point in the world a sound comes from: full volume within `nearDist`,
// silent from `farDist` on.
struct Place {
    glm::vec3 pos { 0.f };
    float nearDist = 2.f;
    float farDist = 30.f;
};

float distanceGain(float distance, float nearDist, float farDist);

class Mixer {
public:
    Mixer();

    // The recordings heard under a name; one is picked each time it plays.
    // Define before playing: replacing a name stops what plays it.
    void define(const std::string& name, std::vector<Clip> variants);
    bool has(const std::string& name) const { return m_bank.count(name) != 0; }

    void setListener(const Listener& l) { m_listener = l; }
    void play(const std::string& name, float gain = 1.f);
    void playAt(const std::string& name, const Place& place, float gain = 1.f);
    // Start or update the looping sound `key`; without a place it is ambience.
    void loop(const std::string& key, const std::string& name, float gain,
              const Place* place = nullptr);
    void stopLoop(const std::string& key);
    // Cross-fade to this piece ("" fades to silence); it repeats.
    void music(const std::string& name);
    // Queue a spoken line; hush() drops the current one and the queue.
    void say(const std::string& name);
    void hush();
    void setSpeechPaused(bool paused) { m_speechPaused = paused; }

    // 0..1 each. `world` further turns down effects (the pause menu).
    void setVolumes(float music, float effects, float voice);
    void setMaster(float v) { m_master = v; }
    void setWorldLevel(float v) { m_worldLevel = v; }

    // How placed sounds are rendered; `binaural` may be null.
    void setBinaural(std::unique_ptr<Spatializer> binaural);
    void setSpatial(bool binauralWanted) { m_wantBinaural = binauralWanted; }
    const char* spatializerName() const { return spatializer().name(); }

    // Interleaved stereo; overwrites `out`.
    void render(float* out, size_t frames);

    // What is going on (for the game's tests).
    const std::string& musicName() const { return m_musicName; }
    std::string speaking() const;          // the current line, "" if silent
    // How loud that line is right now, 0..1 of its own loud passages; -1 when
    // nothing is being spoken. Drives a speaking mouth.
    float speakingLevel() const;
    bool queued(const std::string& name) const; // current or waiting
    size_t soundCount() const { return m_shots.size() + m_loops.size(); }
    unsigned timesPlayed(const std::string& name) const;
    bool looping(const std::string& key) const { return m_loops.count(key) != 0; }

private:
    struct Sound {
        const Clip* clip = nullptr;
        std::string name;
        size_t at = 0;
        float gain = 1.f;
        bool loop = false;
        bool placed = false;
        Place place;
        int slot = -1;       // spatialiser slot while audible
        float level = -1.f;  // gain of the last block (ramped), < 0 = new
    };
    struct Deck {
        std::string name;
        const Clip* clip = nullptr;
        size_t at = 0;
        float level = 0.f;
    };
    struct Line {
        std::string name;
        const Clip* clip = nullptr;
    };

    const Clip* pick(const std::string& name);
    Spatializer& spatializer() const
    {
        return m_wantBinaural && m_binaural ? *m_binaural : *m_pan;
    }
    void renderBlock(float* left, float* right);

    std::map<std::string, std::vector<Clip>> m_bank;
    std::map<std::string, unsigned> m_played;
    std::vector<Sound> m_shots;
    std::map<std::string, Sound> m_loops;
    std::vector<Deck> m_decks;
    std::string m_musicName;
    std::deque<Line> m_speech;
    size_t m_speechAt = 0;
    size_t m_speechGap = 0;
    bool m_speechPaused = false;
    float m_musicVol = 1.f, m_effectsVol = 1.f, m_voiceVol = 1.f;
    float m_master = 1.f, m_worldLevel = 1.f;
    float m_duck = 1.f; // music and effects step back while someone speaks
    Listener m_listener;
    std::unique_ptr<Spatializer> m_pan, m_binaural;
    bool m_wantBinaural = true;
    int m_tail = 0;     // blocks the spatialiser still rings
    std::mt19937 m_rng { 7u };
    std::vector<float> m_slotBuf;                 // kSpatialSlots * kBlock
    std::vector<float> m_left, m_right;           // the current block
    size_t m_blockAt = kBlock;                    // frames of it already out
};

} // namespace vf::audio
