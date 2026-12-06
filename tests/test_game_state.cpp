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

namespace {
vf::game::NeedsDef needsDef()
{
    vf::game::NeedsDef n;
    n.enabled = true;
    return n;
}
} // namespace

TEST_CASE("needs: thirst empties after 18 minutes, hunger after 25")
{
    GameState s;
    const vf::game::NeedsDef n = needsDef();
    std::vector<Effect> fx;
    s.advanceNeeds(n, 17.9f * 60.f, fx);
    CHECK(s.thirst > 0.f);
    CHECK_FALSE(s.dead());
    s.advanceNeeds(n, 0.2f * 60.f, fx);
    CHECK(s.thirst == 0.f);
    CHECK(s.dead());
    CHECK(s.hunger == doctest::Approx(1.f - 18.1f / 25.f).epsilon(0.01));
}

TEST_CASE("needs: a drink refills thirst and then lasts 20 minutes")
{
    GameState s;
    const vf::game::NeedsDef n = needsDef();
    std::vector<Effect> fx;
    s.advanceNeeds(n, 10.f * 60.f, fx);
    s.drink();
    CHECK(s.thirst == 1.f);
    s.advanceNeeds(n, 19.9f * 60.f, fx);
    CHECK(s.thirst > 0.f);
    s.advanceNeeds(n, 0.2f * 60.f, fx);
    CHECK(s.thirst == 0.f);
}

TEST_CASE("needs: warned once at a third and once at a tenth; weak under a tenth")
{
    GameState s;
    const vf::game::NeedsDef n = needsDef();
    std::vector<Effect> fx;
    s.advanceNeeds(n, 13.f * 60.f, fx); // thirst 0.28
    CHECK(countKind(fx, Effect::Kind::Message) == 1);
    CHECK_FALSE(s.weak());
    s.advanceNeeds(n, 0.1f * 60.f, fx);
    CHECK(countKind(fx, Effect::Kind::Message) == 1);
    fx.clear();
    s.advanceNeeds(n, 3.5f * 60.f, fx); // thirst under 0.1
    CHECK(s.weak());
    CHECK(countKind(fx, Effect::Kind::Message) == 1);
}

TEST_CASE("needs: nothing drains without a needs block")
{
    GameState s;
    std::vector<Effect> fx;
    s.advanceNeeds(vf::game::NeedsDef {}, 3600.f, fx);
    CHECK(s.thirst == 1.f);
    CHECK(s.hunger == 1.f);
}

TEST_CASE("needs: save and load keep both meters and what has been fed")
{
    GameState s;
    s.thirst = 0.4f;
    s.eat();
    s.hunger = 0.7f;
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.thirst == doctest::Approx(0.4f));
    CHECK(t.hunger == doctest::Approx(0.7f));
    CHECK(t.fed);
    CHECK_FALSE(t.watered);
}

TEST_CASE("needs: drink and eat are effects of an interaction")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] },
      "needs": { "thirstMinutes": 4 },
      "interactables": [ { "id": "table", "pos": [0,0,0],
          "effects": [ {"drink": ""}, {"eat": ""} ] } ]
    })", d, err), err);
    CHECK(d.needs.enabled);
    CHECK(d.needs.thirstMinutes == 4.f);
    CHECK(d.needs.hungerMinutes == 25.f);
    CHECK(d.needs.refillMinutes == 20.f);
    GameState s;
    s.thirst = s.hunger = 0.2f;
    std::vector<Effect> fx;
    CHECK(s.interact(d, "table", fx) == InteractResult::Done);
    CHECK(s.thirst == 1.f);
    CHECK(s.hunger == 1.f);
}

TEST_CASE("needs: a needs block with nonsense times is refused")
{
    GameData d;
    std::string err;
    CHECK_FALSE(vf::game::parseGameData(
        R"({ "spawn": { "pos": [0,0,0] }, "needs": { "thirstMinutes": 0 } })", d, err));
    CHECK(err.find("needs") != std::string::npos);
}

namespace {
GameData duskQuest()
{
    GameData d;
    std::string err;
    const bool ok = vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] },
      "clock": { "start": "07:00", "stop": "17:45", "night": "20:00" },
      "needs": {},
      "interactables": [ { "id": "lamp", "pos": [0,0,0], "dusk": true,
          "effects": [ {"sun": "night"} ] } ]
    })", d, err);
    REQUIRE_MESSAGE(ok, err);
    return d;
}
} // namespace

TEST_CASE("dusk: the lamp cannot be lit at noon; after resting it can")
{
    const GameData d = duskQuest();
    GameState s = GameState::newGame(d);
    s.clock = 12.f;
    std::vector<Effect> fx;
    CHECK_FALSE(s.isDusk(d.clock));
    CHECK(s.interact(d, "lamp", fx) == InteractResult::TooEarly);
    CHECK(fx.empty());
    CHECK_FALSE(s.has("done:lamp"));
    s.thirst = s.hunger = 0.5f;
    s.restUntilDusk(d.clock);
    CHECK(s.isDusk(d.clock));
    CHECK(s.thirst == 0.5f); // resting does not drain
    CHECK(s.hunger == 0.5f);
    CHECK(s.interact(d, "lamp", fx) == InteractResult::Done);
}

TEST_CASE("dusk: the day holds at the stop, and runs on to night once night is called")
{
    const GameData d = duskQuest();
    GameState s = GameState::newGame(d);
    CHECK(s.clock == 7.f);
    s.advanceClock(d.clock, 3600.f);
    CHECK(s.clock == doctest::Approx(17.75f));
    CHECK(s.isDusk(d.clock));
    s.night = true;
    s.advanceClock(d.clock, 60.f);
    CHECK(s.clock == doctest::Approx(20.f));
}

TEST_CASE("dusk: without a night hour the clock stops where it did before")
{
    const GameData d = quest(); // 17:00 to 20:00, no "night"
    GameState s = GameState::newGame(d);
    s.night = true;
    s.advanceClock(d.clock, 600.f);
    CHECK(s.clock == doctest::Approx(20.f));
}

namespace {
GameData quarryQuest()
{
    GameData d;
    std::string err;
    const bool ok = vf::game::parseGameData(
        R"({ "spawn": { "pos": [0,0,0] }, "quarry": { "mats": [35], "strikes": 3, "need": 2 } })",
        d, err);
    REQUIRE_MESSAGE(ok, err);
    return d;
}
} // namespace

TEST_CASE("quarry: three strikes on volcanic rock give one stone, up to the need")
{
    const GameData d = quarryQuest();
    GameState s;
    CHECK_FALSE(s.strikeRock(d.quarry, 35));
    CHECK_FALSE(s.strikeRock(d.quarry, 35));
    CHECK(s.strikeRock(d.quarry, 35));
    CHECK(s.stones == 1);
    for (int i = 0; i < 12; ++i)
        s.strikeRock(d.quarry, 35);
    CHECK(s.stones == 2); // no more than the well needs
}

TEST_CASE("quarry: other ground gives nothing, and stones survive a save")
{
    const GameData d = quarryQuest();
    GameState s;
    for (int i = 0; i < 9; ++i)
        CHECK_FALSE(s.strikeRock(d.quarry, 5));
    CHECK(s.stones == 0);
    s.stones = 2;
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.stones == 2);
}

TEST_CASE("bottle: filling needs the bottle and a finished well; drinking empties it")
{
    const GameData d; // a well that asks for nothing more
    GameState s;
    s.thirst = 0.3f;
    CHECK_FALSE(s.fillBottle(d));         // no bottle, no well
    s.flags.insert("item:bottle");
    CHECK_FALSE(s.fillBottle(d));         // no well yet
    s.flags.insert("done:well");
    CHECK_FALSE(s.drinkBottle());         // nothing in it
    CHECK(s.fillBottle(d));
    CHECK_FALSE(s.fillBottle(d));         // already full
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.bottleFull);
    CHECK(s.drinkBottle());
    CHECK_FALSE(s.bottleFull);
    CHECK(s.thirst == 1.f);
    CHECK(s.has("done:drink"));
}

namespace {
GameData campQuest()
{
    GameData d;
    std::string err;
    const bool ok = vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] }, "needs": {},
      "well": { "needs": ["item:rope"], "missing": "No rope." },
      "chop": { "strikes": 2, "need": 4, "blocks": [ { "pos": [1,0,0], "radius": 0.5 } ] },
      "fire": { "pos": [2,0,0], "logs": 2, "burnMinutes": 1, "needs": ["item:torch"],
                "missing": "Nothing to light it with.", "region": "flames" },
      "props": [ { "id": "p1", "file": "micro/a.vxw" }, { "id": "p2", "file": "micro/a.vxw" },
                 { "id": "p3", "file": "micro/a.vxw" }, { "id": "p4", "file": "micro/a.vxw" },
                 { "id": "p5", "file": "micro/a.vxw" } ],
      "items": [
        { "id": "rope", "prop": "p1" },
        { "id": "axe", "prop": "p2", "grants": ["chop"] },
        { "id": "torch", "prop": "p3", "grants": ["torch"] },
        { "id": "corn", "prop": "p4", "meal": true, "cook": true, "eat": "Sweet." },
        { "id": "coconut", "prop": "p5", "meal": true }
      ],
      "regions": [ { "id": "flames", "min": [0,0,0], "max": [1,1,1], "lit": 10, "unlit": 18 } ]
    })", d, err);
    REQUIRE_MESSAGE(ok, err);
    return d;
}
} // namespace

TEST_CASE("well: a finished well gives no water until its rope is found")
{
    const GameData d = campQuest();
    GameState s;
    s.flags.insert("item:bottle");
    s.flags.insert("done:well");
    CHECK_FALSE(s.wellReady(d));
    CHECK_FALSE(s.fillBottle(d));
    CHECK_FALSE(s.bottleFull);
    std::vector<Effect> fx;
    REQUIRE(s.collect(d, "rope", fx));
    CHECK(s.wellReady(d));
    CHECK(s.fillBottle(d));
}

TEST_CASE("chop: the axe is needed, every second blow drops a log, and no more than the cap")
{
    const GameData d = campQuest();
    GameState s;
    CHECK_FALSE(s.chopLog(d.chop)); // no axe
    CHECK(s.wood == 0);
    std::vector<Effect> fx;
    REQUIRE(s.collect(d, "axe", fx));
    CHECK_FALSE(s.chopLog(d.chop));
    CHECK(s.chopLog(d.chop));
    CHECK(s.wood == 1);
    CHECK(s.has("done:wood"));
    for (int i = 0; i < 20; ++i)
        s.chopLog(d.chop);
    CHECK(s.wood == 4);
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.wood == 4);
}

TEST_CASE("fire: needs the torch and enough logs, burns for its time, then goes out")
{
    const GameData d = campQuest();
    GameState s;
    s.wood = 5;
    CHECK(s.layFire(d.fire) == vf::game::FireResult::Missing); // no torch yet
    CHECK(s.wood == 5);
    s.flags.insert("item:torch");
    s.wood = 1;
    CHECK(s.layFire(d.fire) == vf::game::FireResult::NoWood);
    s.wood = 5;
    CHECK(s.layFire(d.fire) == vf::game::FireResult::Laid);
    CHECK(s.wood == 3);
    CHECK(s.fireBurns());
    CHECK(s.has("fire:lit"));
    CHECK(s.has("done:fire"));
    CHECK(s.layFire(d.fire) == vf::game::FireResult::Laid); // more logs add burning time
    CHECK(s.fireLeft == doctest::Approx(120.f));
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.fireBurns());
    CHECK(t.has("fire:lit"));
    CHECK_FALSE(t.advanceFire(100.f));
    CHECK(t.advanceFire(30.f)); // just went out
    CHECK_FALSE(t.fireBurns());
    CHECK_FALSE(t.has("fire:lit"));
    CHECK(t.has("done:fire")); // the deed stays done
    CHECK_FALSE(t.advanceFire(5.f));
}

TEST_CASE("corn: grilled only at a burning fire, without the pickaxe; coconuts need the pickaxe")
{
    const GameData d = campQuest();
    GameState s;
    std::vector<Effect> fx;
    REQUIRE(s.collect(d, "corn", fx));
    REQUIRE(s.collect(d, "coconut", fx));
    s.hunger = 0.2f;
    std::string eaten;
    CHECK_FALSE(s.openMeal(d, true, &eaten)); // the fire is out, no pickaxe
    s.fireLeft = 60.f;
    CHECK_FALSE(s.openMeal(d, false, &eaten)); // burning, but too far from it
    CHECK(s.openMeal(d, true, &eaten));
    CHECK(eaten == "corn");
    CHECK(s.hunger == 1.f);
    CHECK(s.has("done:eat"));
    CHECK_FALSE(s.openMeal(d, true, &eaten)); // the coconut still needs the pickaxe
    s.abilities.insert("pick");
    CHECK(s.openMeal(d, false, &eaten));
    CHECK(eaten == "coconut");
}

TEST_CASE("coconut: picked, opened with the pickaxe and eaten; hangs again after 20 minutes")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] }, "needs": {},
      "props": [ { "id": "p", "file": "micro/a.vxw" } ],
      "items": [ { "id": "coconut", "prop": "p", "meal": true } ]
    })", d, err), err);
    const vf::game::ItemDef& nut = *d.item("coconut");
    CHECK(nut.meal);
    GameState s;
    std::vector<Effect> fx;
    CHECK_FALSE(s.taken(nut));
    REQUIRE(s.collect(d, "coconut", fx));
    CHECK(s.taken(nut));
    s.hunger = 0.2f;
    CHECK_FALSE(s.openMeal(d)); // no pickaxe
    s.abilities.insert("pick");
    CHECK(s.openMeal(d));
    CHECK(s.hunger == 1.f);
    CHECK(s.has("done:eat"));
    CHECK(s.has("item:coconut")); // the objective stays done
    CHECK(s.taken(nut));          // not hanging yet
    CHECK_FALSE(s.openMeal(d));   // nothing left to open
    s.advanceNeeds(d.needs, 19.f * 60.f, fx);
    CHECK(s.taken(nut));
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.taken(nut)); // still growing after a reload
    t.advanceNeeds(d.needs, 1.1f * 60.f, fx);
    CHECK_FALSE(t.taken(nut));
    CHECK(t.collect(d, "coconut", fx));
}

TEST_CASE("kitchen: the barrel takes a full bottle and gives it back later")
{
    GameState s;
    s.flags.insert("item:bottle");
    CHECK(s.useBarrel() == vf::game::BarrelUse::Nothing); // both empty
    s.bottleFull = true;
    CHECK(s.useBarrel() == vf::game::BarrelUse::Stored);
    CHECK(s.barrelFull);
    CHECK_FALSE(s.bottleFull);
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.barrelFull);
    CHECK(t.useBarrel() == vf::game::BarrelUse::Taken);
    CHECK(t.bottleFull);
    CHECK_FALSE(t.barrelFull);
    // a full barrel and a full bottle: nothing moves
    t.barrelFull = true;
    CHECK(t.useBarrel() == vf::game::BarrelUse::Nothing);
    GameState no;
    no.barrelFull = true;
    CHECK(no.useBarrel() == vf::game::BarrelUse::Nothing); // no bottle
}

TEST_CASE("kitchen: spots for the table and the barrel load from the game file")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(vf::game::parseGameData(
        R"({ "spawn": { "pos": [0,0,0] }, "table": { "pos": [1,2,3] },
             "barrel": { "pos": [4,5,6], "radius": 0.5 } })", d, err), err);
    CHECK(d.table.enabled);
    CHECK(d.table.pos.z == 3.f);
    CHECK(d.barrel.radius == 0.5f);
}

TEST_CASE("story: a save from before the survival mission is outdated")
{
    TempDir dir;
    fs::create_directories(dir.path);
    std::ofstream(dir.path / "save.json")
        << "{\"version\": 2, \"pos\": [0,0,0], \"flags\": [\"item:can\"]}";
    GameState s;
    CHECK(vf::game::loadGame(dir.path.string(), s) == LoadResult::Outdated);
}

TEST_CASE("story: a full load of stones and a first picked coconut leave flags")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] }, "quarry": { "mats": [35], "strikes": 1, "need": 2 },
      "props": [ { "id": "p", "file": "micro/a.vxw" } ],
      "items": [ { "id": "nut", "prop": "p", "meal": true } ]
    })", d, err), err);
    GameState s;
    s.strikeRock(d.quarry, 35);
    CHECK_FALSE(s.has("done:stones"));
    s.strikeRock(d.quarry, 35);
    CHECK(s.has("done:stones"));
    std::vector<Effect> fx;
    CHECK_FALSE(s.has("done:picked"));
    REQUIRE(s.collect(d, "nut", fx));
    CHECK(s.has("done:picked"));
}

TEST_CASE("story: objectives may wait for the survival flags the game sets itself")
{
    const char* survival = R"({
      "spawn": { "pos": [0,0,0] }, "quarry": { "mats": [35] }, "well": {},
      "props": [ { "id": "p", "file": "micro/a.vxw" } ],
      "items": [ { "id": "nut", "prop": "p", "meal": true } ],
      "objectives": [
        { "text": "a", "until": "done:wellsite" }, { "text": "b", "until": "done:stones" },
        { "text": "c", "until": "done:well" }, { "text": "d", "until": "done:drink" },
        { "text": "e", "until": "done:picked" }, { "text": "f", "until": "done:eat" } ]
    })";
    GameData d;
    std::string err;
    CHECK_MESSAGE(vf::game::parseGameData(survival, d, err), err);
    // without a well, a quarry or a meal nothing would ever set them
    for (const char* flag : { "done:well", "done:stones", "done:eat" }) {
        const std::string bare = std::string(R"({ "spawn": { "pos": [0,0,0] },
          "objectives": [ { "text": "a", "until": ")") + flag + R"(" } ] })";
        GameData none;
        CHECK_FALSE(vf::game::parseGameData(bare, none, err));
    }
}

TEST_CASE("story: the warnings and the finished well speak the lines the data names")
{
    GameData d;
    std::string err;
    const char* text = R"({ "spawn": { "pos": [0,0,0] },
      "needs": { "thirstVoice": "dry", "hungerVoice": "empty" },
      "well": { "voice": "built" },
      "audio": { "voices": { "dry": "audio/voice/dry.mp3", "empty": "audio/voice/empty.mp3",
                             "built": "audio/voice/built.mp3" } } })";
    REQUIRE_MESSAGE(vf::game::parseGameData(text, d, err), err);
    CHECK(d.well.voice == "built");
    GameState s;
    std::vector<Effect> fx;
    s.advanceNeeds(d.needs, 13.f * 60.f, fx); // thirst under a third
    REQUIRE(countKind(fx, Effect::Kind::Voice) == 1);
    CHECK(fx.back().arg == "dry");
    fx.clear();
    s.advanceNeeds(d.needs, 4.f * 60.f, fx); // thirst under a tenth, hunger a third
    REQUIRE(countKind(fx, Effect::Kind::Voice) == 2);
    // a line the audio does not have is refused, as for pick-ups
    const char* bad = R"({ "spawn": { "pos": [0,0,0] }, "needs": { "thirstVoice": "nosuch" },
      "audio": { "voices": { "dry": "audio/voice/dry.mp3" } } })";
    GameData b;
    CHECK_FALSE(vf::game::parseGameData(bad, b, err));
}

namespace {
GameData toolQuest()
{
    GameData d;
    std::string err;
    const bool ok = vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] },
      "props": [ { "id": "p1", "file": "micro/a.vxw" }, { "id": "p2", "file": "micro/a.vxw" },
                 { "id": "p3", "file": "micro/a.vxw" } ],
      "items": [
        { "id": "backpack", "prop": "p1", "grants": ["dig"], "tool": "dig", "toolName": "Spade" },
        { "id": "pickaxe", "prop": "p2", "grants": ["pick"], "tool": "pick" },
        { "id": "stick", "prop": "p3" }
      ]
    })", d, err);
    REQUIRE_MESSAGE(ok, err);
    return d;
}
} // namespace

TEST_CASE("tools: a tool just found is in the hand; the bag, the keys and the wheel change it")
{
    const GameData d = toolQuest();
    GameState s;
    std::vector<Effect> fx;
    CHECK(s.heldTool(d).empty());
    CHECK_FALSE(s.equip(d, "backpack")); // not carried yet
    REQUIRE(s.collect(d, "backpack", fx));
    CHECK(s.equipped == "backpack");
    CHECK(s.heldTool(d) == "dig");
    REQUIRE(s.collect(d, "pickaxe", fx));
    CHECK(s.heldTool(d) == "pick"); // the newest tool
    REQUIRE(s.collect(d, "stick", fx));
    CHECK(s.equipped == "pickaxe"); // not a tool: the hand stays
    CHECK_FALSE(s.equip(d, "stick"));
    CHECK(s.tools(d) == std::vector<std::string>({ "backpack", "pickaxe" }));
    CHECK(s.equip(d, "backpack"));
    s.cycleTool(d, 1);
    CHECK(s.equipped == "pickaxe");
    s.cycleTool(d, 1);
    CHECK(s.equipped == "backpack"); // round
    s.cycleTool(d, -1);
    CHECK(s.equipped == "pickaxe");
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.equipped == "pickaxe");
}

TEST_CASE("tools: a save without a tool in hand takes the first one carried")
{
    const GameData d = toolQuest();
    GameState s;
    s.inventory = { "stick", "pickaxe", "backpack" };
    s.normaliseEquipped(d);
    CHECK(s.equipped == "pickaxe");
    s.inventory = { "stick" };
    s.normaliseEquipped(d);
    CHECK(s.equipped.empty());
}

namespace {
GameData soupQuest()
{
    GameData d;
    std::string err;
    const bool ok = vf::game::parseGameData(R"({
      "spawn": { "pos": [0,0,0] }, "needs": {},
      "fire": { "pos": [0,0,0], "region": "fl" },
      "regions": [ { "id": "fl", "min": [0,0,0], "max": [1,1,1], "lit": 10, "unlit": 17 } ],
      "props": [ { "id": "p1", "file": "micro/a.vxw" }, { "id": "p2", "file": "micro/a.vxw" },
                 { "id": "p3", "file": "micro/a.vxw" }, { "id": "p4", "file": "micro/a.vxw" },
                 { "id": "p5", "file": "micro/a.vxw" } ],
      "items": [
        { "id": "book", "prop": "p1" },
        { "id": "bottle", "prop": "p5" },
        { "id": "carrot", "prop": "p2", "ingredient": "vegetable", "growMinutes": 2 },
        { "id": "cabbage", "prop": "p3", "ingredient": "vegetable" },
        { "id": "thyme", "prop": "p4", "ingredient": "herb" }
      ],
      "recipe": { "name": "soup", "needs": { "vegetable": 2, "herb": 1 }, "water": true },
      "missions": [
        { "id": "main", "title": "Main" },
        { "id": "soup", "title": "Soup", "unlock": "item:book", "done": "done:cooked" }
      ],
      "objectives": [
        { "text": "main step", "until": "item:bottle" },
        { "mission": "soup", "text": "veg", "until": "have:vegetable" },
        { "mission": "soup", "text": "herb", "until": "have:herb" },
        { "mission": "soup", "text": "cook", "until": "done:cooked" }
      ]
    })", d, err);
    REQUIRE_MESSAGE(ok, err);
    return d;
}
} // namespace

TEST_CASE("missions: the book lists what is open; a mission opens with its flag and is tracked")
{
    GameData d = soupQuest();
    GameState s;
    CHECK(s.missionOpen(d, *d.mission("main")));
    CHECK_FALSE(s.missionOpen(d, *d.mission("soup")));
    CHECK(s.trackedMission(d) == "main");
    CHECK(d.objectives[size_t(s.objectiveIndex(d))].text == "main step");
    CHECK(s.otherObjectiveIndex(d) == -1);
    std::vector<Effect> fx;
    REQUIRE(s.collect(d, "book", fx));
    CHECK(s.missionOpen(d, *d.mission("soup")));
    CHECK(s.trackedMission(d) == "main"); // the new mission does not take the screen
    CHECK(d.objectives[size_t(s.otherObjectiveIndex(d))].text == "veg");
    s.tracked = "soup";
    CHECK(d.objectives[size_t(s.objectiveIndex(d))].text == "veg");
    CHECK(d.objectives[size_t(s.otherObjectiveIndex(d))].text == "main step");
    s.flags.insert("done:cooked");
    CHECK(s.missionDone(d, *d.mission("soup")));
    CHECK(s.trackedMission(d) == "main"); // a finished mission is let go
    GameState t;
    s.tracked = "soup";
    REQUIRE(t.fromJson(s.toJson()));
    CHECK(t.tracked == "soup");
}

TEST_CASE("cooking: enough ingredients, a burning fire and a full bottle; the plants grow again")
{
    const GameData d = soupQuest();
    GameState s;
    std::vector<Effect> fx;
    CHECK_FALSE(s.canCook(d));
    REQUIRE(s.collect(d, "carrot", fx));
    CHECK_FALSE(s.has("have:vegetable")); // two are needed
    REQUIRE(s.collect(d, "cabbage", fx));
    CHECK(s.has("have:vegetable"));
    REQUIRE(s.collect(d, "thyme", fx));
    CHECK(s.has("have:herb"));
    CHECK(s.taken(*d.item("carrot"))); // carried
    s.flags.insert("item:bottle");
    s.bottleFull = true;
    CHECK_FALSE(s.canCook(d));         // the fire is out
    s.fireLeft = 60.f;
    CHECK(s.canCook(d));
    s.bottleFull = false;
    CHECK_FALSE(s.canCook(d));         // no water
    s.bottleFull = true;
    s.hunger = 0.1f;
    REQUIRE(s.cook(d));
    CHECK(s.hunger == 1.f);
    CHECK(s.has("done:cooked"));
    CHECK_FALSE(s.has("have:vegetable"));
    CHECK_FALSE(s.bottleFull);
    CHECK(s.inventory.empty());
    CHECK(s.taken(*d.item("carrot")));    // growing
    s.advanceNeeds(d.needs, 3.f * 60.f, fx);
    CHECK_FALSE(s.taken(*d.item("carrot"))); // two minutes: back
    CHECK(s.taken(*d.item("cabbage")));      // the default is the meals' 20 minutes
}

TEST_CASE("tools: a tool can be put away, and a save that left the hand empty keeps it empty")
{
    const GameData d = toolQuest();
    GameState s;
    std::vector<Effect> fx;
    REQUIRE(s.collect(d, "backpack", fx));
    CHECK(s.heldTool(d) == "dig");
    s.unequip();
    CHECK(s.heldTool(d).empty());
    GameState t;
    REQUIRE(t.fromJson(s.toJson()));
    t.normaliseEquipped(d);
    CHECK(t.equipped.empty()); // the hand stays free after a load
    // an older save without the key takes the first tool in hand
    GameState old;
    old.inventory = { "backpack" };
    old.normaliseEquipped(d);
    CHECK(old.equipped == "backpack");
}
