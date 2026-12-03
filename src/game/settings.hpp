#pragma once
// The player's display settings: fullscreen and the live rendering options of
// the Options menu. Kept next to the saves (never in the scenery's manifest),
// so starting a new game keeps them.
#include <string>

namespace vf::game {

enum class Preset { Low, Medium, High };

// How the world is drawn: Gaussian surfels, the voxel raymarcher, 3DGS (voxels
// with few neighbours fade out as soft Gaussians), or the hybrid of the two (as
// 3DGS, but one-voxel sticks are drawn as solid voxel faces).
enum class Renderer { Surfels, Voxels, Gaussians, Hybrid };
// The name in settings.json and scripts: "surfels", "voxels", "3dgs", "hybrid".
const char* rendererName(Renderer r);

struct Settings {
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
    bool taa = false;        // temporal anti-aliasing
    bool fog = false;        // volumetric mist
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
