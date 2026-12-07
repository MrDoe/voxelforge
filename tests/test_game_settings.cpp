// The player's display settings (game/settings.hpp).
#include <doctest/doctest.h>

#include <game/present_watch.hpp>
#include <game/settings.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using vf::game::Preset;
using vf::game::Settings;

TEST_CASE("game settings: fullscreen is the default and saving round-trips")
{
    Settings s;
    CHECK(s.fullscreen);
    CHECK(s.splatSize == doctest::Approx(1.0f));
    CHECK(s.furOpacity == doctest::Approx(0.9f)); // shipped coat look
    CHECK(s.furLength == doctest::Approx(0.040f)); // 40 mm strands
    s.fullscreen = false;
    s.reflections = false;
    s.taa = true;
    s.exposure = 1.4f;
    s.splatSize = 1.6f;
    s.animalFur = false;
    s.furDensity = 9;
    s.furLength = 0.042f;
    s.furOpacity = 0.75f;
    const fs::path dir = fs::temp_directory_path() /
                         ("vf_settings_" + std::to_string(getpid()));
    const std::string file = (dir / "sub" / "settings.json").string();
    REQUIRE(vf::game::saveSettings(file, s));
    Settings back;
    REQUIRE(vf::game::loadSettings(file, back));
    CHECK_FALSE(back.fullscreen);
    CHECK_FALSE(back.reflections);
    CHECK(back.taa);
    CHECK(back.exposure == doctest::Approx(1.4f));
    CHECK(back.splatSize == doctest::Approx(1.6f));
    CHECK_FALSE(back.animalFur);
    CHECK(back.furDensity == 9);
    CHECK(back.furLength == doctest::Approx(0.042f));
    CHECK(back.furOpacity == doctest::Approx(0.75f));
    fs::remove_all(dir);
}

TEST_CASE("game settings: sound volumes are saved, bounded and left alone by presets")
{
    Settings s;
    CHECK(s.spatialAudio);
    CHECK(s.musicVolume < s.voiceVolume); // the music stays in the background
    REQUIRE(s.volume("music") != nullptr);
    REQUIRE(s.volume("effects") != nullptr);
    REQUIRE(s.volume("voice") != nullptr);
    CHECK(s.volume("bass") == nullptr);
    *s.volume("music") = 0.25f;
    *s.volume("voice") = 0.0f;
    *s.option("spatialAudio") = false;
    s.apply(Preset::High);
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK(back.musicVolume == doctest::Approx(0.25f));
    CHECK(back.voiceVolume == 0.0f);
    CHECK_FALSE(back.spatialAudio);
    REQUIRE(back.fromJson("{ \"musicVolume\": 7, \"effectsVolume\": -3 }"));
    CHECK(back.musicVolume == 1.0f);
    CHECK(back.effectsVolume == 0.0f);
}

TEST_CASE("game settings: the music track can be chosen, is saved and kept by presets")
{
    Settings s;
    CHECK(s.musicTrack == "auto"); // the game picks: title, explore, ending
    CHECK(s.setMusicTrack("win"));
    CHECK_FALSE(s.setMusicTrack("polka"));
    CHECK(s.musicTrack == "win");
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK(back.musicTrack == "win");
    back.apply(Preset::Low);
    CHECK(back.musicTrack == "win");
    REQUIRE(back.fromJson("{ \"musicTrack\": \"nonsense\" }"));
    CHECK(back.musicTrack == "win");
    CHECK(back.setMusicTrack("auto"));
    CHECK(back.musicTrack == "auto");
}

TEST_CASE("game settings: a missing or damaged file leaves the values alone")
{
    Settings s;
    s.ssao = false;
    CHECK_FALSE(vf::game::loadSettings("/no/such/settings.json", s));
    CHECK_FALSE(s.ssao);
    CHECK_FALSE(s.fromJson("{ \"ssao\": tr"));
    CHECK_FALSE(s.ssao);
    // unknown keys are ignored, absent ones keep their value, brightness is bounded
    REQUIRE(s.fromJson("{ \"shadows\": false, \"future\": 3, \"exposure\": 99 }"));
    CHECK_FALSE(s.shadows);
    CHECK_FALSE(s.ssao);
    CHECK(s.exposure <= 2.0f);
    REQUIRE(s.fromJson("{ \"splatSize\": 99 }"));
    CHECK(s.splatSize <= vf::game::Settings::kMaxSplatSize);
    REQUIRE(s.fromJson("{ \"furDensity\": 99, \"furLength\": 99, "
                       "\"furOpacity\": 99 }"));
    CHECK(s.furDensity <= 12);
    CHECK(s.furLength <= 0.060f);
    CHECK(s.furOpacity <= 1.0f);
}

TEST_CASE("game settings: render flags replace only the options' own bits")
{
    Settings s;
    const int untouched = (1 << 2) | (1 << 3) | (1 << 8) | (1 << 11);
    s.shadows = false;
    s.grass = true;
    const int flags = s.renderFlags(untouched | (1 << 1));
    CHECK((flags & untouched) == untouched);
    CHECK((flags & (1 << 1)) == 0);   // shadows off
    CHECK((flags & (1 << 0)) != 0);   // ambient occlusion on
    CHECK((flags & (1 << 13)) != 0);  // grass cards on
}

TEST_CASE("game settings: the quality presets step down from high to low")
{
    Settings s;
    s.fullscreen = false;
    s.exposure = 1.3f;
    s.apply(Preset::Low);
    CHECK_FALSE(s.reflections);
    CHECK_FALSE(s.ssao);
    CHECK_FALSE(s.grass);
    s.apply(Preset::High);
    CHECK(s.reflections);
    CHECK(s.grassShadows);
    CHECK(s.taa);
    s.apply(Preset::Medium);
    CHECK(s.grass);
    CHECK_FALSE(s.grassShadows);
    // a preset leaves the display and brightness choices alone
    CHECK_FALSE(s.fullscreen);
    CHECK(s.exposure == doctest::Approx(1.3f));
}

TEST_CASE("game settings: the renderer is one of four, saved and kept by presets")
{
    using vf::game::Renderer;
    Settings s;
    CHECK(s.renderer == Renderer::Surfels);
    CHECK_FALSE(s.setRenderer("raytraced"));
    CHECK(s.renderer == Renderer::Surfels);
    REQUIRE(s.setRenderer("3dgs"));
    CHECK(s.renderer == Renderer::Gaussians);
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK(back.renderer == Renderer::Gaussians);
    REQUIRE(back.setRenderer("voxels"));
    back.apply(Preset::Low);
    CHECK(back.renderer == Renderer::Voxels);
    // a file without the key, or with an unknown value, changes nothing
    REQUIRE(back.fromJson("{ \"shadows\": false }"));
    CHECK(back.renderer == Renderer::Voxels);
    REQUIRE(back.fromJson("{ \"renderer\": \"nope\" }"));
    CHECK(back.renderer == Renderer::Voxels);
    // "hybrid": soft splats with one-voxel sticks drawn as voxel faces
    REQUIRE(back.setRenderer("hybrid"));
    CHECK(back.renderer == Renderer::Hybrid);
    CHECK(std::string(vf::game::rendererName(Renderer::Hybrid)) == "hybrid");
    Settings again;
    REQUIRE(again.fromJson(back.toJson()));
    CHECK(again.renderer == Renderer::Hybrid);
}

TEST_CASE("game settings: the splat size is saved, bounded and kept by presets")
{
    Settings s;
    CHECK(s.splatSize == doctest::Approx(1.0f));
    s.splatSize = 1.4f;
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK(back.splatSize == doctest::Approx(1.4f));
    back.apply(Preset::Low);
    CHECK(back.splatSize == doctest::Approx(1.4f));
    REQUIRE(back.fromJson("{ \"shadows\": false }"));
    CHECK(back.splatSize == doctest::Approx(1.4f));
    // the same range as the editor's slider
    REQUIRE(back.fromJson("{ \"splatSize\": 9 }"));
    CHECK(back.splatSize == doctest::Approx(2.0f));
    REQUIRE(back.fromJson("{ \"splatSize\": -1 }"));
    CHECK(back.splatSize == doctest::Approx(0.5f));
}

TEST_CASE("game settings: animal fur is on, saved, and left off by the low preset")
{
    Settings s;
    CHECK(s.animalFur);
    REQUIRE(s.option("animalFur") != nullptr);
    s.apply(Preset::Low);
    CHECK_FALSE(s.animalFur);
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK_FALSE(back.animalFur);
    back.apply(Preset::Medium);
    CHECK(back.animalFur);
}

TEST_CASE("present watch: a window that shows frames is never reported stuck")
{
    vf::game::PresentWatch w;
    for (int i = 0; i < 1000; ++i)
        CHECK_FALSE(w.stuck(uint64_t(i), i * 0.1, true));
}

TEST_CASE("present watch: tries without a new frame report stuck once, after two seconds")
{
    vf::game::PresentWatch w;
    int fired = 0;
    double firedAt = 0.0;
    for (int i = 0; i <= 250; ++i) { // 2.5 s of tries, 10 ms apart
        if (w.stuck(0, 10.0 + i * 0.01, true)) {
            ++fired;
            firedAt = i * 0.01;
        }
    }
    CHECK(fired == 1);
    CHECK(firedAt >= 1.99);
    CHECK(firedAt < 2.1);
}

TEST_CASE("present watch: one long stall, such as loading, is not stuck")
{
    vf::game::PresentWatch w;
    CHECK_FALSE(w.stuck(5, 0.0, true));
    CHECK_FALSE(w.stuck(5, 15.0, true));
    CHECK_FALSE(w.stuck(6, 15.1, true));
}

TEST_CASE("present watch: not watching and new frames both start the wait again")
{
    vf::game::PresentWatch w;
    for (int i = 0; i < 500; ++i) // minimised or windowed: no picture expected
        CHECK_FALSE(w.stuck(0, i * 0.01, false));
    for (int i = 0; i < 150; ++i) // 1.5 s stuck, then a frame arrives
        CHECK_FALSE(w.stuck(0, 5.0 + i * 0.01, true));
    for (int i = 0; i < 150; ++i)
        CHECK_FALSE(w.stuck(1, 6.5 + i * 0.01, true));
}

TEST_CASE("game settings: the resolution scale is saved, bounded and kept by presets")
{
    Settings s;
    CHECK(s.resolutionScale == vf::game::kDefaultResolutionScale);
    s.resolutionScale = 0.5f;
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK(back.resolutionScale == doctest::Approx(0.5f));
    // presets are about quality: they leave the resolution alone
    back.apply(Preset::Low);
    back.apply(Preset::High);
    CHECK(back.resolutionScale == doctest::Approx(0.5f));
    REQUIRE(back.fromJson("{ \"shadows\": false }"));
    CHECK(back.resolutionScale == doctest::Approx(0.5f));
    REQUIRE(back.fromJson("{ \"resolutionScale\": 9 }"));
    CHECK(back.resolutionScale == doctest::Approx(1.0f));
    REQUIRE(back.fromJson("{ \"resolutionScale\": -1 }"));
    CHECK(back.resolutionScale == doctest::Approx(0.2f));
}

TEST_CASE("game settings: the 3D view's size is the screen's times the resolution scale")
{
    // a quarter of a wide phone panel
    const auto phone = vf::game::renderSize(2772, 1280, 0.25f);
    CHECK(phone.width == 693);
    CHECK(phone.height == 320);
    const auto native = vf::game::renderSize(1920, 1080, 1.0f);
    CHECK(native.width == 1920);
    CHECK(native.height == 1080);
    // out-of-range values and tiny windows still give a drawable size
    CHECK(vf::game::renderSize(1920, 1080, 7.0f).width == 1920);
    CHECK(vf::game::renderSize(1000, 500, 0.0f).width == 200);
    CHECK(vf::game::renderSize(1, 1, 0.2f).width == 1);
    CHECK(vf::game::renderSize(1, 1, 0.2f).height == 1);
}

TEST_CASE("game settings: the time of day follows the story unless one is picked")
{
    Settings s;
    CHECK(s.timeOfDay < 0.0f); // follow the story's clock
    CHECK(s.shownTime(18.5f) == doctest::Approx(18.5f));
    s.timeOfDay = 12.25f;
    CHECK(s.shownTime(18.5f) == doctest::Approx(12.25f));
    Settings back;
    REQUIRE(back.fromJson(s.toJson()));
    CHECK(back.timeOfDay == doctest::Approx(12.25f));
    back.apply(Preset::Low);
    CHECK(back.timeOfDay == doctest::Approx(12.25f));
    REQUIRE(back.fromJson("{ \"timeOfDay\": 99 }"));
    CHECK(back.timeOfDay < 24.0f);
    CHECK(back.timeOfDay > 23.0f);
    REQUIRE(back.fromJson("{ \"timeOfDay\": -7 }"));
    CHECK(back.shownTime(18.5f) == doctest::Approx(18.5f));
}

TEST_CASE("game settings: the save slot is remembered and kept in range")
{
    vf::game::Settings s;
    CHECK(s.saveSlot == 1);
    s.saveSlot = 3;
    vf::game::Settings back;
    CHECK(back.fromJson(s.toJson()));
    CHECK(back.saveSlot == 3);
    CHECK(back.fromJson("{\"saveSlot\": 9}"));
    CHECK(back.saveSlot == vf::game::kSaveSlots);
    CHECK(back.fromJson("{\"saveSlot\": 0}"));
    CHECK(back.saveSlot == 1);
}
