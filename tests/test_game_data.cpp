// The game's data files: the JSON reader and game.json validation.
#include <doctest/doctest.h>

#include <game/game_data.hpp>
#include <game/json.hpp>

#include <string>

using vf::game::Effect;
using vf::game::GameData;
using vf::game::Json;
using vf::game::parseGameData;

namespace {

// A complete, valid definition; cases below break one thing at a time.
std::string validGame()
{
    return R"({
      // comments are allowed
      "title": "T", "intro": "hello",
      "spawn": { "pos": [1, 2, 3], "yaw": 90 },
      "player": { "walkSpeed": 2.5 },
      "surfaces": [ { "mat": 3, "name": "sand", "sound": "sand", "diggable": true } ],
      "props": [ { "id": "p1", "file": "micro/a.vxw", "pos": [0, 1, 0] } ],
      "items": [ { "id": "key", "name": "Key", "prop": "p1", "grants": ["dig"] } ],
      "regions": [ { "id": "lamp", "min": [0,0,0], "max": [1,1,1], "lit": 10, "unlit": 20 } ],
      "interactables": [ { "id": "door", "pos": [4,0,4], "needs": ["item:key"],
          "effects": [ {"flag": "open"}, {"light": "lamp"}, {"sun": "night"}, {"win": "done"} ] } ],
      "marks": [ { "center": [2,0,2], "half": 0.5, "mat": 5 } ],
      "objectives": [ { "text": "get key", "until": "item:key", "marker": [0,1,0] },
                      { "text": "open", "until": "done:door" } ]
    })";
}

std::string replaced(std::string s, const std::string& from, const std::string& to)
{
    const size_t at = s.find(from);
    REQUIRE(at != std::string::npos);
    s.replace(at, from.size(), to);
    return s;
}

std::string errorOf(const std::string& text)
{
    GameData d;
    std::string err;
    CHECK_FALSE(parseGameData(text, d, err));
    return err;
}

bool mentions(const std::string& err, const char* what)
{
    return err.find(what) != std::string::npos;
}

} // namespace

TEST_CASE("game json: nested values, escapes and comments parse")
{
    Json j;
    std::string err;
    REQUIRE(Json::parse(
        "{ // c\n \"a\": [1, -2.5e1, true, null, \"x\\n\\\"y\\u00e9\"], \"o\": {} }", j, err));
    const Json* a = j.find("a");
    REQUIRE(a);
    REQUIRE(a->arr.size() == 5);
    CHECK(a->arr[1].num(0) == doctest::Approx(-25.0));
    CHECK(a->arr[2].boolean(false));
    CHECK(a->arr[3].type == Json::Type::Null);
    CHECK(a->arr[4].str() == "x\n\"y\xc3\xa9");
    CHECK(j.find("missing") == nullptr);
}

TEST_CASE("game json: truncated, trailing garbage and deep nesting are errors")
{
    Json j;
    std::string err;
    CHECK_FALSE(Json::parse("{\"a\": [1, 2", j, err));
    CHECK_FALSE(err.empty());
    CHECK_FALSE(Json::parse("{} x", j, err));
    CHECK_FALSE(Json::parse("", j, err));
    CHECK_FALSE(Json::parse("{\"a\": \"open", j, err));
    CHECK_FALSE(Json::parse(std::string(200, '['), j, err));
}

TEST_CASE("game json: dump round-trips")
{
    Json o = Json::makeObject();
    Json a = Json::makeArray();
    a.push(Json::makeNumber(1.25));
    a.push(Json::makeString("q\"\\\n\x01"));
    a.push(Json::makeBool(false));
    o.set("list", std::move(a));
    Json back;
    std::string err;
    REQUIRE(Json::parse(o.dump(), back, err));
    CHECK(back.find("list")->arr[0].num(0) == doctest::Approx(1.25));
    CHECK(back.find("list")->arr[1].str() == "q\"\\\n\x01");
    CHECK_FALSE(back.find("list")->arr[2].boolean(true));
}

TEST_CASE("game data: a full definition loads with defaults filled in")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(validGame(), d, err), err);
    CHECK(d.title == "T");
    CHECK(d.spawn.y == doctest::Approx(2.f));
    CHECK(d.spawnYawDeg == doctest::Approx(90.f));
    CHECK(d.player.walkSpeed == doctest::Approx(2.5f));
    CHECK(d.player.height == doctest::Approx(1.7f));
    REQUIRE(d.item("key"));
    CHECK(d.itemForProp("p1") == d.item("key"));
    REQUIRE(d.surface(3));
    CHECK(d.surface(3)->diggable);
    REQUIRE(d.interactable("door"));
    REQUIRE(d.interactable("door")->effects.size() == 4);
    CHECK(d.interactable("door")->effects[1].kind == Effect::Kind::Light);
    REQUIRE(d.objectives.size() == 2);
    CHECK(d.objectives[0].hasMarker);
    CHECK_FALSE(d.objectives[1].hasMarker);
}

TEST_CASE("game data: broken references fail with the offending name")
{
    CHECK(mentions(errorOf(replaced(validGame(), "\"prop\": \"p1\"", "\"prop\": \"nope\"")),
                   "nope"));
    CHECK(mentions(errorOf(replaced(validGame(), "{\"light\": \"lamp\"}", "{\"light\": \"gone\"}")),
                   "gone"));
    CHECK(mentions(errorOf(replaced(validGame(), "[\"item:key\"]", "[\"item:lost\"]")),
                   "item:lost"));
    CHECK(mentions(errorOf(replaced(validGame(), "\"until\": \"done:door\"",
                                    "\"until\": \"done:no\"")),
                   "done:no"));
    CHECK(mentions(errorOf(replaced(validGame(), "\"props\": [ {",
                                    "\"props\": [ { \"id\": \"p1\", \"file\": \"b.vxw\" }, {")),
                   "p1"));
    CHECK(mentions(errorOf(replaced(validGame(), "\"spawn\"", "\"spwn\"")), "spawn"));
    CHECK(mentions(errorOf(replaced(validGame(), "\"unlit\": 20", "\"unlit\": 999")), "lamp"));
    CHECK(mentions(errorOf(replaced(validGame(), "{\"sun\": \"night\"}", "{\"dance\": \"x\"}")),
                   "dance"));
    CHECK(mentions(errorOf(replaced(validGame(), "\"half\": 0.5",
                                    "\"half\": 0.5, \"shape\": \"star\"")),
                   "star"));
    CHECK_FALSE(errorOf("[1,2]").empty());
}

TEST_CASE("game data: a file path that escapes the scenery is refused")
{
    CHECK(mentions(errorOf(replaced(validGame(), "micro/a.vxw", "../../etc/x.vxw")), "p1"));
}

TEST_CASE("game data: a prop can be scaled and tilted; a scale of zero is refused")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(validGame(), d, err), err);
    CHECK(d.prop("p1")->scale == doctest::Approx(1.f));
    CHECK(d.prop("p1")->tiltDeg == doctest::Approx(0.f));
    REQUIRE_MESSAGE(parseGameData(replaced(validGame(), "\"pos\": [0, 1, 0]",
                                           "\"pos\": [0, 1, 0], \"scale\": 2, \"tilt\": 90"),
                                  d, err),
                    err);
    CHECK(d.prop("p1")->scale == doctest::Approx(2.f));
    CHECK(d.prop("p1")->tiltDeg == doctest::Approx(90.f));
    CHECK(mentions(errorOf(replaced(validGame(), "\"pos\": [0, 1, 0]",
                                    "\"pos\": [0, 1, 0], \"scale\": 0")),
                   "p1"));
}

TEST_CASE("game data: a machine names its layer, its broken look and a real flag")
{
    const std::string with = replaced(
        validGame(), "\"marks\"",
        "\"machines\": [ { \"layer\": \"rotor\", \"runsWhen\": \"done:door\", "
        "\"brokenFile\": \"micro/broken.vxw\" } ], \"marks\"");
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(with, d, err), err);
    REQUIRE(d.machines.size() == 1);
    CHECK(d.machines[0].layer == "rotor");
    CHECK(mentions(errorOf(replaced(with, "\"runsWhen\": \"done:door\"",
                                    "\"runsWhen\": \"done:never\"")),
                   "done:never"));
    CHECK(mentions(errorOf(replaced(with, "micro/broken.vxw", "/etc/passwd")), "rotor"));
    CHECK(mentions(errorOf(replaced(with, "\"layer\": \"rotor\"", "\"layer\": \"\"")),
                   "machine"));
}

TEST_CASE("game data: the clock reads times of day and refuses nonsense")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(validGame(), d, err), err);
    CHECK_FALSE(d.clock.enabled);
    const std::string with = replaced(
        validGame(), "\"marks\"",
        "\"clock\": { \"start\": \"17:30\", \"stop\": \"20:00\", "
        "\"secondsPerMinute\": 3 }, \"marks\"");
    REQUIRE_MESSAGE(parseGameData(with, d, err), err);
    CHECK(d.clock.enabled);
    CHECK(d.clock.start == doctest::Approx(17.5f));
    CHECK(d.clock.stop == doctest::Approx(20.f));
    CHECK(d.clock.secondsPerMinute == doctest::Approx(3.f));
    CHECK(mentions(errorOf(replaced(with, "17:30", "25:00")), "clock"));
    CHECK(mentions(errorOf(replaced(with, "20:00", "16:00")), "clock"));
    CHECK(mentions(errorOf(replaced(with, "\"secondsPerMinute\": 3",
                                    "\"secondsPerMinute\": 0")),
                   "clock"));
}
