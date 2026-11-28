// Quest progress and save files (game/game_state.hpp).
#include <doctest/doctest.h>

#include <game/game_state.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using vf::game::Effect;
using vf::game::GameData;
using vf::game::GameState;
using vf::game::InteractResult;
using vf::game::LoadResult;

namespace {

GameData quest()
{
    GameData d;
    std::string err;
    const bool ok = vf::game::parseGameData(R"({
      "spawn": { "pos": [1, 2, 3], "yaw": 90 },
      "clock": { "start": "17:00", "stop": "20:00", "secondsPerMinute": 2 },
      "props": [ { "id": "p", "file": "micro/a.vxw" } ],
      "items": [ { "id": "can", "prop": "p", "grants": ["dig"], "message": "got it" } ],
      "interactables": [ { "id": "gen", "pos": [0,0,0], "needs": ["item:can"],
          "effects": [ {"sun": "night"}, {"flag": "beacon"}, {"win": "ship!"} ] } ],
      "objectives": [ { "text": "a", "until": "item:can" }, { "text": "b", "until": "beacon" } ]
    })", d, err);
    REQUIRE_MESSAGE(ok, err);
    return d;
}

struct TempDir {
    fs::path path;
    TempDir()
    {
        static int n = 0;
        path = fs::temp_directory_path() /
               ("vf_game_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
        fs::remove_all(path);
    }
    ~TempDir() { fs::remove_all(path); }
};

int countKind(const std::vector<Effect>& fx, Effect::Kind k)
{
    int n = 0;
    for (const Effect& e : fx)
        n += e.kind == k;
    return n;
}

} // namespace

TEST_CASE("game state: a new game starts at the spawn, facing the spawn yaw")
{
    const GameState s = GameState::newGame(quest());
    CHECK(s.pos.z == doctest::Approx(3.f));
    CHECK(s.yaw == doctest::Approx(1.5708f).epsilon(0.001));
    CHECK(s.inventory.empty());
    CHECK(s.objectiveIndex(quest()) == 0);
}

TEST_CASE("game state: picking up grants the ability once")
{
    const GameData d = quest();
    GameState s = GameState::newGame(d);
    std::vector<Effect> fx;
    REQUIRE(s.collect(d, "can", fx));
    CHECK(s.has("item:can"));
    CHECK(s.can("dig"));
    CHECK(s.inventory.size() == 1);
    CHECK(countKind(fx, Effect::Kind::Sound) == 1);
    CHECK(countKind(fx, Effect::Kind::Message) == 1);
    CHECK(s.objectiveIndex(d) == 1);
    fx.clear();
    CHECK_FALSE(s.collect(d, "can", fx));
    CHECK_FALSE(s.collect(d, "nothing", fx));
    CHECK(fx.empty());
    CHECK(s.inventory.size() == 1);
}

TEST_CASE("game state: an interaction needs its items and happens once")
{
    const GameData d = quest();
    GameState s = GameState::newGame(d);
    std::vector<Effect> fx;
    CHECK(s.interact(d, "gen", fx) == InteractResult::Missing);
    CHECK(fx.empty());
    CHECK_FALSE(s.has("done:gen"));
    s.collect(d, "can", fx);
    fx.clear();
    CHECK(s.interact(d, "gen", fx) == InteractResult::Done);
    CHECK(fx.size() == 3);
    CHECK(s.night);
    CHECK(s.has("beacon"));
    CHECK(s.won());
    CHECK(s.objectiveIndex(d) == 2);
    fx.clear();
    CHECK(s.interact(d, "gen", fx) == InteractResult::AlreadyDone);
    CHECK(fx.empty());
    CHECK(s.interact(d, "zzz", fx) == InteractResult::Unknown);
}

TEST_CASE("game state: saves round-trip")
{
    const GameData d = quest();
    GameState s = GameState::newGame(d);
    std::vector<Effect> fx;
    s.collect(d, "can", fx);
    s.resources["sand"] = 41;
    s.litRegions.insert("lamp");
    s.torchOn = true;
    s.night = true;
    s.clock = 18.25f;
    s.pos = { -4.5f, 0.25f, 7.75f };
    s.yaw = 0.5f;
    s.pitch = -0.25f;
    TempDir dir;
    REQUIRE(vf::game::saveGame(dir.path.string(), s));
    GameState back;
    REQUIRE(vf::game::loadGame(dir.path.string(), back) == LoadResult::Loaded);
    CHECK(back.flags == s.flags);
    CHECK(back.inventory == s.inventory);
    CHECK(back.abilities == s.abilities);
    CHECK(back.resources.at("sand") == 41);
    CHECK(back.litRegions.count("lamp") == 1);
    CHECK(back.torchOn);
    CHECK(back.night);
    CHECK(back.clock == doctest::Approx(18.25f));
    CHECK(back.pos.x == doctest::Approx(-4.5f));
    CHECK(back.yaw == doctest::Approx(0.5f));
    CHECK(back.pitch == doctest::Approx(-0.25f));
    // no temp files stay behind
    int files = 0;
    for (const auto& e : fs::directory_iterator(dir.path)) {
        (void)e;
        ++files;
    }
    CHECK(files == 1);
}

TEST_CASE("game state: no save is None, a damaged one is Corrupt and is retired intact")
{
    TempDir dir;
    GameState s;
    CHECK(vf::game::loadGame(dir.path.string(), s) == LoadResult::None);
    fs::create_directories(dir.path);
    {
        std::ofstream(dir.path / "save.json") << "{\"version\": 1, \"flags\": [";
        std::ofstream(dir.path / "edits.vxw") << "terrain";
    }
    s.pos = { 9.f, 9.f, 9.f };
    CHECK(vf::game::loadGame(dir.path.string(), s) == LoadResult::Corrupt);
    CHECK(s.pos.x == doctest::Approx(9.f)); // untouched
    REQUIRE(vf::game::retireSave(dir.path.string(), "unreadable"));
    CHECK_FALSE(fs::exists(dir.path / "save.json"));
    CHECK_FALSE(fs::exists(dir.path / "edits.vxw"));
    int kept = 0;
    for (const auto& e : fs::directory_iterator(dir.path))
        kept += e.path().filename().string().find(".unreadable-") != std::string::npos;
    CHECK(kept == 2);
    // a foreign version is also refused
    std::ofstream(dir.path / "save.json") << "{\"version\": 99, \"pos\": [0,0,0]}";
    CHECK(vf::game::loadGame(dir.path.string(), s) == LoadResult::Corrupt);
}

TEST_CASE("game state: the evening runs faster than real life and holds at night")
{
    const GameData d = quest();
    GameState s = GameState::newGame(d);
    CHECK(s.clock == doctest::Approx(17.f));
    s.advanceClock(d.clock, 120.f); // 60 game minutes at 2 s each
    CHECK(s.clock == doctest::Approx(18.f));
    s.advanceClock(d.clock, 10000.f);
    CHECK(s.clock == doctest::Approx(20.f));
    // a save from before the day changed is pulled back into it
    s.clock = 3.f;
    s.advanceClock(d.clock, 0.f);
    CHECK(s.clock == doctest::Approx(17.f));
    // no clock in the data: nothing moves
    vf::game::ClockDef none;
    s.clock = 17.f;
    s.advanceClock(none, 100.f);
    CHECK(s.clock == doctest::Approx(17.f));
}

TEST_CASE("game state: calling the night brings it on within seconds")
{
    const GameData d = quest();
    GameState s = GameState::newGame(d);
    s.night = true;
    s.advanceClock(d.clock, 2.f);
    CHECK(s.clock > 17.5f);
    s.advanceClock(d.clock, 10.f);
    CHECK(s.clock == doctest::Approx(20.f));
}

TEST_CASE("game state: a save from an earlier version is reported as outdated")
{
    TempDir dir;
    fs::create_directories(dir.path);
    std::ofstream(dir.path / "save.json")
        << "{\"version\": 1, \"pos\": [0,0,0], \"flags\": [\"item:can\"]}";
    GameState s;
    s.pos = { 9.f, 9.f, 9.f };
    CHECK(vf::game::loadGame(dir.path.string(), s) == LoadResult::Outdated);
    CHECK(s.pos.x == doctest::Approx(9.f));
}
