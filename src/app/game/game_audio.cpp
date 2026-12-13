// What the game sounds like: loading the scenery's recordings, and each frame
// telling the mixer where the ears are, which music fits, what speaks and which
// animals and machines are calling. The files and places are game.json data.
#include "app/app.hpp"

#include "audio/synth.hpp"
#include "voxel/worldfile.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>

namespace vf {
namespace app {

namespace {

constexpr const char* kMusic = "music:";
constexpr const char* kVoice = "voice:";

} // namespace

bool App::gameLoadAudio()
{
    GameRuntime& g = m_game;
    const vf::game::AudioDef& a = g.data.audio;
    size_t loaded = 0, failed = 0;
    // a file that cannot be read is reported and left out: the synthesised
    // sound of that name (if any) stays, and the game goes on
    const auto load = [&](const std::string& name, const std::vector<std::string>& files,
                          int channels) {
        std::vector<vf::audio::Clip> variants;
        for (const std::string& file : files) {
            vf::audio::Clip c;
            std::string err;
            if (vf::audio::decodeClip(g.root + "/" + file, channels, c, err)) {
                variants.push_back(std::move(c));
                ++loaded;
            } else {
                spdlog::warn("game audio: {}", err);
                ++failed;
            }
        }
        if (!variants.empty())
            g.audio.mixer()->define(name, std::move(variants));
    };
    for (const auto& [name, files] : a.sounds)
        load(name, files, 1);
    for (const auto& [role, file] : a.music)
        load(kMusic + role, { file }, 2);
    for (const auto& [id, file] : a.voices)
        load(kVoice + id, { file }, 1);

    // emitters on a micro layer follow that layer's object
    std::vector<vf::voxel::worldfile::WorldLayer> layers;
    vf::voxel::worldfile::loadManifest(g.root + "/world.json", layers);
    g.emitters.assign(a.emitters.size(), {});
    for (size_t i = 0; i < a.emitters.size(); ++i) {
        const vf::game::EmitterDef& e = a.emitters[i];
        GameEmitter& live = g.emitters[i];
        live.timer = e.everyMax * float(g.rng() % 1000u) / 1000.0f;
        if (e.layer.empty())
            continue;
        const auto it = std::find_if(layers.begin(), layers.end(),
                                     [&](const auto& l) { return l.name == e.layer; });
        if (it == layers.end()) {
            spdlog::critical("game audio: emitter on unknown layer '{}'", e.layer);
            return false;
        }
        live.layerFile = it->file;
    }
    // interactables on a micro layer follow that layer's object
    g.interactLayerFile.assign(g.data.interactables.size(), {});
    for (size_t i = 0; i < g.data.interactables.size(); ++i) {
        const vf::game::InteractDef& it = g.data.interactables[i];
        if (it.layer.empty())
            continue;
        const auto fit = std::find_if(layers.begin(), layers.end(),
                                      [&](const auto& l) { return l.name == it.layer; });
        if (fit == layers.end()) {
            spdlog::critical("game: interactable '{}' on unknown layer '{}'", it.id, it.layer);
            return false;
        }
        g.interactLayerFile[i] = fit->file;
    }
    if (!a.sounds.empty() || !a.voices.empty()) {
        spdlog::info("game audio: {} files loaded, {} failed, {} emitters", loaded, failed,
                     a.emitters.size());
        g.audio.initSpatial();
    }
    gameChatPreloadTts(); // eager-load the selected TTS model in the background
    return true;
}

void App::gameSpeak(const std::string& line)
{
    if (!line.empty())
        m_game.audio.mixer()->say(kVoice + line);
}

void App::gameSay(const std::string& event, float cooldown)
{
    GameRuntime& g = m_game;
    const auto it = g.data.audio.say.find(event);
    if (it == g.data.audio.say.end())
        return;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto last = g.saidAt.find(event);
    if (last != g.saidAt.end() && now - last->second < double(cooldown))
        return;
    const std::vector<std::string>& lines = it->second;
    size_t& next = g.saidNext[event];
    const std::string& id = lines[next % lines.size()];
    if (g.audio.mixer()->queued(kVoice + id))
        return;
    ++next;
    g.saidAt[event] = now;
    gameSpeak(id);
}

// Where an emitter is heard from now; false while its object is not there.
bool App::gameEmitterPlace(size_t i, vf::audio::Place& out)
{
    const vf::game::EmitterDef& e = m_game.data.audio.emitters[i];
    out = { e.pos, e.nearDist, e.farDist };
    const std::string& file = m_game.emitters[i].layerFile;
    if (e.layer.empty())
        return true;
    for (size_t k = 0; k < m_microOccluders.size(); ++k) {
        const vf::voxel::MicroOccluder& o = m_microOccluders[k];
        if (o.layerFile != file)
            continue;
        out.pos = 0.5f * (o.aabbMin + o.aabbMax);
        if (k < m_microBehaviours.size() && m_microBehaviours[k].active)
            out.pos += m_microBehaviours[k].renderOffset();
        return true;
    }
    return false;
}

void App::gameUpdateAudio(float dt)
{
    GameRuntime& g = m_game;
    const bool fromTitle = g.screen == GameScreen::Options &&
                           g.optionsBack == GameScreen::Title;
    const bool title = g.screen == GameScreen::Title || g.screen == GameScreen::Intro ||
                       g.screen == GameScreen::Slots ||
                       (g.screen == GameScreen::ConfirmNew &&
                        g.confirmBack == GameScreen::Title) ||
                       fromTitle;
    const bool playing = g.screen == GameScreen::Playing;

    // the intro is read when its panel opens; leaving for the menu ends talk
    if (g.screen != g.heardScreen) {
        if (g.screen == GameScreen::Intro) {
            g.audio.mixer()->hush();
            gameSpeak(g.data.audio.intro);
        } else if (g.screen == GameScreen::Title) {
            g.audio.mixer()->hush();
        }
        g.heardScreen = g.screen;
    }

    // places first: they need no lock
    const vf::game::AudioDef& a = g.data.audio;
    std::vector<vf::audio::Place> places(a.emitters.size());
    std::vector<bool> present(a.emitters.size(), false);
    for (size_t i = 0; i < a.emitters.size(); ++i)
        present[i] = (a.emitters[i].when.empty() || g.state.has(a.emitters[i].when)) &&
                     g.worldReady && gameEmitterPlace(i, places[i]);

    {
        auto mix = g.audio.mixer();
        mix->setListener({ m_camera.pos, m_camera.yaw, m_camera.pitch });
        mix->setVolumes(g.settings.musicVolume, g.settings.effectsVolume,
                        g.settings.voiceVolume);
        mix->setSpatial(g.settings.spatialAudio);
        mix->setWorldLevel(playing || g.screen == GameScreen::Win ? 1.0f : 0.4f);
        mix->setSpeechPaused(g.screen == GameScreen::Paused ||
                             (g.screen == GameScreen::Options && !fromTitle));
        std::string piece = title ? "title" : g.state.won() ? "win" : "explore";
        // the player's own choice, if the scenery has that piece
        if (mix->has(kMusic + g.settings.musicTrack))
            piece = g.settings.musicTrack;
        mix->music(mix->has(kMusic + piece) ? kMusic + piece : std::string());

        // surf is louder near the water
        const float above = std::max(0.0f, g.player.pos.y - g.data.player.waterLevel);
        mix->loop("shore", "waves",
                  0.12f + 0.45f * std::clamp(1.0f - above / 8.0f, 0.0f, 1.0f));

        for (size_t i = 0; i < a.emitters.size(); ++i) {
            const vf::game::EmitterDef& e = a.emitters[i];
            const std::string key = "emitter" + std::to_string(i);
            if (e.loop) {
                if (present[i])
                    mix->loop(key, e.sound, e.gain, &places[i]);
                else
                    mix->stopLoop(key);
                continue;
            }
            if (!present[i] || !playing)
                continue;
            float& timer = g.emitters[i].timer;
            timer -= dt;
            if (timer > 0.0f)
                continue;
            timer = e.everyMin +
                    (e.everyMax - e.everyMin) * float(g.rng() % 1000u) / 1000.0f;
            mix->playAt(e.sound, places[i], e.gain);
        }
    }
    g.audio.update(dt);
}

} // namespace app
} // namespace vf
