#include "game/settings.hpp"

#include "game/json.hpp"
#include "voxel/worldfile.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;

namespace vf::game {

namespace {

struct Switch {
    const char* name;
    bool Settings::* field;
    int flag; // render-flag bit this switch owns, 0 = not a render flag
};

constexpr Switch kSwitches[] = {
    { "fullscreen", &Settings::fullscreen, 0 },
    { "shadows", &Settings::shadows, 1 << 1 },
    { "ao", &Settings::ao, 1 << 0 },
    { "ssao", &Settings::ssao, 1 << 6 },
    { "reflections", &Settings::reflections, 1 << 5 },
    { "detail", &Settings::detail, 1 << 7 },
    { "grass", &Settings::grass, 1 << 13 },
    { "grassShadows", &Settings::grassShadows, 1 << 14 },
    { "animalFur", &Settings::animalFur, 0 },
    { "motionBlur", &Settings::motionBlur, 0 },
    { "depthOfField", &Settings::depthOfField, 0 },
    { "spatialAudio", &Settings::spatialAudio, 0 },
};

struct Volume {
    const char* name; // as a script names it
    const char* key;  // in settings.json
    float Settings::* field;
};

constexpr Volume kVolumes[] = {
    { "music", "musicVolume", &Settings::musicVolume },
    { "effects", "effectsVolume", &Settings::effectsVolume },
    { "voice", "voiceVolume", &Settings::voiceVolume },
};

constexpr Renderer kRenderers[] = { Renderer::Surfels, Renderer::Voxels,
                                    Renderer::Gaussians, Renderer::Hybrid };

} // namespace

const char* rendererName(Renderer r)
{
    switch (r) {
    case Renderer::Surfels: return "surfels";
    case Renderer::Voxels: return "voxels";
    case Renderer::Gaussians: return "3dgs";
    case Renderer::Hybrid: return "hybrid";
    }
    return "surfels";
}

RenderSize renderSize(uint32_t screenWidth, uint32_t screenHeight, float scale)
{
    const float s = std::clamp(scale, kMinResolutionScale, kMaxResolutionScale);
    return { std::max(uint32_t(float(screenWidth) * s), 1u),
             std::max(uint32_t(float(screenHeight) * s), 1u) };
}

bool* Settings::option(const std::string& name)
{
    for (const Switch& s : kSwitches)
        if (name == s.name)
            return &(this->*s.field);
    return nullptr;
}

float* Settings::volume(const std::string& name)
{
    for (const Volume& v : kVolumes)
        if (name == v.name)
            return &(this->*v.field);
    return nullptr;
}

bool Settings::setRenderer(const std::string& name)
{
    for (Renderer r : kRenderers)
        if (name == rendererName(r)) {
            renderer = r;
            return true;
        }
    return false;
}

bool Settings::setMusicTrack(const std::string& name)
{
    for (const char* known : { "auto", "title", "explore", "win" })
        if (name == known) {
            musicTrack = name;
            return true;
        }
    return false;
}

void Settings::apply(Preset p)
{
    const bool medium = p != Preset::Low, high = p == Preset::High;
    shadows = true;
    ao = true;
    ssao = medium;
    reflections = medium;
    detail = medium;
    grass = medium;
    grassShadows = high;
    animalFur = medium;
    motionBlur = false;
    depthOfField = false;
}

int Settings::renderFlags(int base) const
{
    for (const Switch& s : kSwitches) {
        if (!s.flag)
            continue;
        base = this->*s.field ? base | s.flag : base & ~s.flag;
    }
    return base;
}

std::string Settings::toJson() const
{
    Json root = Json::makeObject();
    for (const Switch& s : kSwitches)
        root.set(s.name, Json::makeBool(this->*s.field));
    root.set("saveSlot", Json::makeNumber(saveSlot));
    root.set("renderer", Json::makeString(rendererName(renderer)));
    root.set("musicTrack", Json::makeString(musicTrack));
    root.set("llmProvider", Json::makeString(llmProvider));
    root.set("llmModel", Json::makeString(llmModel));
    root.set("llmUrl", Json::makeString(llmUrl));
    root.set("ttsProvider", Json::makeString(ttsProvider));
    root.set("ttsVoice", Json::makeString(ttsVoice));
    root.set("resolutionScale", Json::makeNumber(resolutionScale));
    root.set("timeOfDay", Json::makeNumber(timeOfDay));
    root.set("splatSize", Json::makeNumber(splatSize));
    root.set("furDensity", Json::makeNumber(furDensity));
    root.set("furLength", Json::makeNumber(furLength));
    root.set("furOpacity", Json::makeNumber(furOpacity));
    root.set("exposure", Json::makeNumber(exposure));
    for (const Volume& v : kVolumes)
        root.set(v.key, Json::makeNumber(this->*v.field));
    return root.dump();
}

bool Settings::fromJson(const std::string& text)
{
    Json root;
    std::string err;
    if (!Json::parse(text, root, err) || root.type != Json::Type::Object)
        return false;
    for (const Switch& s : kSwitches)
        if (const Json* v = root.find(s.name))
            this->*s.field = v->boolean(this->*s.field);
    if (const Json* v = root.find("saveSlot"))
        saveSlot = std::clamp(int(std::lround(float(v->num(saveSlot)))), 1, kSaveSlots);
    if (const Json* v = root.find("renderer"))
        setRenderer(v->str());
    if (const Json* v = root.find("musicTrack"))
        setMusicTrack(v->str());
    if (const Json* v = root.find("llmProvider")) {
        const std::string p = v->str();
        if (p == "openai" || p == "opencode")
            llmProvider = p;
    }
    if (const Json* v = root.find("llmModel")) {
        const std::string m = v->str();
        if (!m.empty())
            llmModel = m;
    }
    if (const Json* v = root.find("llmUrl")) {
        const std::string u = v->str();
        if (!u.empty())
            llmUrl = u;
    }
    if (const Json* v = root.find("ttsProvider")) {
        const std::string p = v->str();
        if (p == "chatterbox" || p == "turbo" || p == "phonon" || p == "kokoro")
            ttsProvider = p;
    }
    if (const Json* v = root.find("ttsVoice")) {
        const std::string t = v->str();
        if (!t.empty())
            ttsVoice = t;
    }
    if (const Json* v = root.find("resolutionScale"))
        resolutionScale = std::clamp(float(v->num(resolutionScale)), kMinResolutionScale,
                                     kMaxResolutionScale);
    if (const Json* v = root.find("timeOfDay")) {
        const float t = float(v->num(timeOfDay));
        timeOfDay = t < 0.0f ? -1.0f : std::min(t, kLastTimeOfDay);
    }
    if (const Json* v = root.find("splatSize"))
        splatSize = std::clamp(float(v->num(splatSize)), kMinSplatSize, kMaxSplatSize);
    if (const Json* v = root.find("furDensity"))
        furDensity = std::clamp(int(std::lround(float(v->num(furDensity)))), 1, 12);
    if (const Json* v = root.find("furLength"))
        furLength = std::clamp(float(v->num(furLength)), 0.008f, 0.060f);
    if (const Json* v = root.find("furOpacity"))
        furOpacity = std::clamp(float(v->num(furOpacity)), 0.0f, 1.0f);
    if (const Json* v = root.find("exposure"))
        exposure = std::clamp(float(v->num(exposure)), 0.5f, 2.0f);
    for (const Volume& vol : kVolumes)
        if (const Json* v = root.find(vol.key))
            this->*vol.field =
                std::clamp(float(v->num(this->*vol.field)), 0.0f, 1.0f);
    return true;
}

bool saveSettings(const std::string& file, const Settings& s)
{
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    const std::string tmp = vf::voxel::worldfile::tempPathFor(file);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        spdlog::error("game: cannot write '{}'", tmp);
        return false;
    }
    const std::string text = s.toJson();
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = (std::fclose(f) == 0) && ok;
    if (ok)
        fs::rename(tmp, file, ec);
    if (!ok || ec) {
        spdlog::error("game: saving '{}' failed", file);
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

bool loadSettings(const std::string& file, Settings& s)
{
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f)
        return false;
    std::string text;
    char buf[2048];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);
    if (!s.fromJson(text)) {
        spdlog::warn("game: '{}' cannot be read - using the defaults", file);
        return false;
    }
    return true;
}

} // namespace vf::game
