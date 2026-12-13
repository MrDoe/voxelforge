#pragma once
// The player's display settings: fullscreen and the live rendering options of
// the Options menu. Kept next to the saves (never in the scenery's manifest),
// so starting a new game keeps them.
#include <cstdint>
#include <string>

namespace vf::game {

enum class Preset { Low, Medium, High };

// How the world is drawn: Gaussian surfels, the voxel raymarcher, 3DGS (voxels
// with few neighbours fade out as soft Gaussians), or the hybrid of the two (as
// 3DGS, but one-voxel sticks are drawn as solid voxel faces).
enum class Renderer { Surfels, Voxels, Gaussians, Hybrid };
// The name in settings.json and scripts: "surfels", "voxels", "3dgs", "hybrid".
const char* rendererName(Renderer r);
// The 3D view is drawn at this share of the screen's width and height and
// scaled up to it; the HUD keeps the full resolution.
inline constexpr float kDefaultResolutionScale = 1.0f;
inline constexpr float kMinResolutionScale = 0.2f, kMaxResolutionScale = 1.0f;
// The steps the Options menu offers.
inline constexpr float kResolutionSteps[] = { 0.2f, 0.25f, 0.35f, 0.5f, 0.75f, 1.0f };

struct RenderSize {
    uint32_t width = 1, height = 1;
};
// The 3D view's size on a screen: the scale kept in range, never below a pixel.
RenderSize renderSize(uint32_t screenWidth, uint32_t screenHeight, float scale);

inline constexpr int kSaveSlots = 3;

struct Settings {
    int saveSlot = 1; // which saved game is played, 1..kSaveSlots
    float resolutionScale = kDefaultResolutionScale;
    // A time of day (hours) the player picked for the look of the island;
    // negative = follow the story's clock, which runs on underneath either way.
    static constexpr float kLastTimeOfDay = 24.0f - 1.0f / 60.0f; // 23:59
    float timeOfDay = -1.0f;
    float shownTime(float storyClock) const
    {
        return timeOfDay >= 0.0f ? timeOfDay : storyClock;
    }
    Renderer renderer = Renderer::Surfels;
    // size of the surfel disks (surfels, 3DGS and hybrid), the editor's "Splat radius"
    static constexpr float kMinSplatSize = 0.5f, kMaxSplatSize = 2.0f;
    float splatSize = 1.0f;
    // Fur coat detail; the on/off switch is `animalFur` below. These three
    // change the CPU card build, so the game menu rebuilds the coat on
    // release (a few tens of milliseconds for all five animals).
    int furDensity = 5;        // cards per surface cell, 1..12
    float furLength = 0.040f;  // metres; 40 mm strands
    float furOpacity = 0.9f;   // peak card alpha, 0..1
    bool fullscreen = true;
    bool shadows = true;
    bool ao = true;          // ambient occlusion
    bool ssao = true;        // contact shading
    bool reflections = true;
    bool detail = true;      // surface detail normals
    bool grass = true;       // grass and leaf cards
    bool grassShadows = true;
    bool animalFur = true;   // the fur coats of the animals
    bool motionBlur = false;
    bool depthOfField = false;
    float exposure = 1.15f;  // brightness
    // sound, each 0..1
    float musicVolume = 0.5f;
    float effectsVolume = 0.8f;
    float voiceVolume = 1.0f;
    bool spatialAudio = true; // binaural 3D audio, made for headphones
    // which music plays: "auto" follows the game (title, exploring, ending);
    // "title", "explore" or "win" keeps that piece playing
    std::string musicTrack = "auto";
    // Sophia's live-chat LLM (Options -> Chat): "openai" = any OpenAI-
    // compatible endpoint (llama.cpp/llama-swap at llmUrl), "opencode" = the
    // local OpenCode service (model is "provider/id"). Env VF_LLM_URL /
    // VF_LLM_MODEL still override the OpenAI endpoint when set.
    std::string llmProvider = "openai";
    std::string llmModel = "gemma-4-12b-uncensored";
    std::string llmUrl = "http://127.0.0.1:8080/v1";
    // Sophia's live-chat voice (Options -> Chat): TTS provider + voice.
    // "chatterbox"/"turbo" clone a named breeze_voices reference clip
    // ("clio" default); "phonon" (31M) and "kokoro" (82M) use preset
    // voices. VF_TTS_PORT still overrides the chatterbox port.
    std::string ttsProvider = "chatterbox";
    std::string ttsVoice = "clio";

    // The switch a name in settings.json / a script refers to; null if none.
    bool* option(const std::string& name);
    // "music", "effects" or "voice"; null for another name.
    float* volume(const std::string& name);
    // False for an unknown name; the renderer then stays as it is.
    bool setRenderer(const std::string& name);
    // False for an unknown name; the choice then stays as it is.
    bool setMusicTrack(const std::string& name);
    void apply(Preset p); // quality only: not the renderer
    // `base` with the bits these options own set from them (see the shader's
    // render flags).
    int renderFlags(int base) const;

    std::string toJson() const;
    // False for text that is not a JSON object; the values then stay as they are.
    bool fromJson(const std::string& text);
};

bool saveSettings(const std::string& file, const Settings& s); // temp + rename
bool loadSettings(const std::string& file, Settings& s);

} // namespace vf::game
