// The player's display settings (game/settings.hpp).
#include <doctest/doctest.h>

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
    s.fullscreen = false;
    s.reflections = false;
    s.taa = true;
    s.exposure = 1.4f;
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
    fs::remove_all(dir);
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

TEST_CASE("game settings: the renderer is one of three, saved and kept by presets")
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
}
