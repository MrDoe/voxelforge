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

namespace {

std::string withAudio(const std::string& audio)
{
    return replaced(validGame(), "\"marks\"", "\"audio\": " + audio + ", \"marks\"");
}

const char* kAudio = R"({
  "sounds": { "baa": ["audio/a.flac", "audio/b.flac"], "hum": ["audio/h.flac"] },
  "music": { "title": "audio/t.mp3", "explore": "audio/e.mp3" },
  "voices": { "hi": "audio/hi.mp3", "no": "audio/no.mp3" },
  "intro": "hi",
  "emitters": [
    { "layer": "sheep_1", "sound": "baa", "every": [5, 9], "near": 3, "far": 20 },
    { "pos": [1, 2, 3], "sound": "hum", "loop": true, "when": "done:door", "gain": 0.5 }
  ]
})";

} // namespace

TEST_CASE("game data: the audio block names sounds, music, voices and emitters")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(withAudio(kAudio), d, err), err);
    REQUIRE(d.audio.sounds.size() == 2);
    CHECK(d.audio.sounds.at("baa").size() == 2);
    CHECK(d.audio.music.at("explore") == "audio/e.mp3");
    CHECK(d.audio.voices.at("no") == "audio/no.mp3");
    CHECK(d.audio.intro == "hi");
    REQUIRE(d.audio.emitters.size() == 2);
    CHECK(d.audio.emitters[0].layer == "sheep_1");
    CHECK(d.audio.emitters[0].everyMin == doctest::Approx(5.f));
    CHECK(d.audio.emitters[0].everyMax == doctest::Approx(9.f));
    CHECK(d.audio.emitters[0].farDist == doctest::Approx(20.f));
    CHECK_FALSE(d.audio.emitters[0].loop);
    CHECK(d.audio.emitters[1].loop);
    CHECK(d.audio.emitters[1].when == "done:door");
    CHECK(d.audio.emitters[1].gain == doctest::Approx(0.5f));
    // a game without the block is valid and silent about it
    REQUIRE_MESSAGE(parseGameData(validGame(), d, err), err);
    CHECK(d.audio.emitters.empty());
}

TEST_CASE("game data: spoken lines are effects, also as an item's or a refusal's voice")
{
    GameData d;
    std::string err;
    std::string text = withAudio(kAudio);
    text = replaced(text, "\"grants\": [\"dig\"]", "\"grants\": [\"dig\"], \"voice\": \"hi\"");
    text = replaced(text, "\"needs\": [\"item:key\"],",
                    "\"needs\": [\"item:key\"], \"missingVoice\": \"no\",");
    text = replaced(text, "{\"flag\": \"open\"}", "{\"flag\": \"open\"}, {\"voice\": \"no\"}");
    REQUIRE_MESSAGE(parseGameData(text, d, err), err);
    REQUIRE(d.items[0].effects.size() == 1);
    CHECK(d.items[0].effects[0].kind == Effect::Kind::Voice);
    CHECK(d.items[0].effects[0].arg == "hi");
    CHECK(d.interactables[0].missingVoice == "no");
    CHECK(d.interactables[0].effects[1].kind == Effect::Kind::Voice);
}

TEST_CASE("game data: an item can be marked as buried")
{
    GameData plain, d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(validGame(), plain, err), err);
    CHECK_FALSE(plain.items[0].buried);
    REQUIRE_MESSAGE(parseGameData(replaced(validGame(), "\"grants\": [\"dig\"]",
                                           "\"grants\": [\"dig\"], \"buried\": true"),
                                  d, err),
                    err);
    CHECK(d.items[0].buried);
}

TEST_CASE("game data: an item can carry a note to read")
{
    GameData d;
    std::string err;
    REQUIRE_MESSAGE(parseGameData(replaced(validGame(), "\"grants\": [\"dig\"]",
                                           "\"grants\": [\"dig\"], \"note\": \"Dear you\""),
                                  d, err),
                    err);
    CHECK(d.items[0].note == "Dear you");
}

TEST_CASE("game data: broken audio references are refused by name")
{
    const std::string good = withAudio(kAudio);
    const auto broken = [&](const char* from, const char* to) {
        return errorOf(replaced(good, from, to));
    };
    CHECK(mentions(broken("\"intro\": \"hi\"", "\"intro\": \"ghost\""), "ghost"));
    CHECK(mentions(broken("\"sound\": \"baa\"", "\"sound\": \"moo\""), "moo"));
    CHECK(mentions(broken("\"when\": \"done:door\"", "\"when\": \"done:roof\""), "done:roof"));
    CHECK(mentions(broken("audio/b.flac", "../b.flac"), "baa"));
    CHECK(mentions(broken("audio/t.mp3", "/etc/t.mp3"), "title"));
    CHECK(mentions(broken("\"title\": \"audio", "\"finale\": \"audio"), "finale"));
    CHECK(mentions(broken("\"every\": [5, 9], ", ""), "sheep_1"));
    CHECK(mentions(broken("\"every\": [5, 9]", "\"every\": [9, 5]"), "sheep_1"));
    CHECK(mentions(broken("\"layer\": \"sheep_1\", ", ""), "baa"));
    CHECK(mentions(broken("\"near\": 3, \"far\": 20", "\"near\": 30, \"far\": 20"), "sheep_1"));
    CHECK(mentions(errorOf(replaced(good, "{\"flag\": \"open\"}", "{\"voice\": \"ghost\"}")),
                   "ghost"));
    // an emitter may use a synthesised sound without listing files
    GameData d;
    std::string err;
    CHECK_MESSAGE(parseGameData(replaced(good, "\"sound\": \"baa\"", "\"sound\": \"gull\""), d,
                                err),
                  err);
}

TEST_CASE("game data: chop and fire need real blocks, an axe item and a flame region")
{
    GameData d;
    std::string err;
    const char* base = R"({ "spawn": { "pos": [0,0,0] },
      "props": [ { "id": "p", "file": "micro/a.vxw" } ],
      "items": [ { "id": "axe", "prop": "p", "grants": ["chop"] } ],
      "regions": [ { "id": "fl", "min": [0,0,0], "max": [1,1,1], "lit": 10, "unlit": 18 } ],)";
    CHECK(vf::game::parseGameData(std::string(base) +
        R"("chop": { "blocks": [ { "pos": [0,0,0] } ] }, "fire": { "pos": [1,0,0], "region": "fl" } })",
        d, err));
    CHECK_FALSE(vf::game::parseGameData(std::string(base) + R"("chop": { "blocks": [] } })", d, err));
    CHECK_FALSE(vf::game::parseGameData(std::string(base) +
        R"("fire": { "pos": [1,0,0], "region": "nope" } })", d, err));
    CHECK(err.find("nope") != std::string::npos);
    CHECK_FALSE(vf::game::parseGameData(std::string(base) +
        R"("fire": { "pos": [1,0,0], "region": "fl", "needs": ["item:ghost"] } })", d, err));
    CHECK_FALSE(vf::game::parseGameData(
        R"({ "spawn": { "pos": [0,0,0] }, "chop": { "blocks": [ { "pos": [0,0,0] } ] } })", d, err));
    CHECK(err.find("chop") != std::string::npos); // nothing grants the ability
}

TEST_CASE("game data: a tool must be an ability its own item grants")
{
    GameData d;
    std::string err;
    const char* base = R"({ "spawn": { "pos": [0,0,0] }, "props": [ { "id": "p", "file": "micro/a.vxw" } ],)";
    CHECK(vf::game::parseGameData(std::string(base) +
        R"("items": [ { "id": "axe", "prop": "p", "grants": ["chop"], "tool": "chop",
                        "toolName": "Axe", "held": "micro/held.vxw" } ] })", d, err));
    CHECK(d.item("axe")->toolName == "Axe");
    CHECK_FALSE(vf::game::parseGameData(std::string(base) +
        R"("items": [ { "id": "axe", "prop": "p", "tool": "chop" } ] })", d, err));
    CHECK(err.find("axe") != std::string::npos);
    CHECK_FALSE(vf::game::parseGameData(std::string(base) +
        R"("items": [ { "id": "axe", "prop": "p", "grants": ["chop"], "tool": "chop",
                        "held": "../outside.vxw" } ] })", d, err));
}

TEST_CASE("game data: missions, a recipe and the objectives that belong to them are checked")
{
    GameData d;
    std::string err;
    const char* base = R"({ "spawn": { "pos": [0,0,0] },
      "props": [ { "id": "p", "file": "micro/a.vxw" } ],
      "items": [ { "id": "carrot", "prop": "p", "ingredient": "vegetable" } ],)";
    CHECK(vf::game::parseGameData(std::string(base) + R"(
      "recipe": { "needs": { "vegetable": 1 } },
      "missions": [ { "id": "main", "title": "M" }, { "id": "soup", "title": "S", "done": "done:cooked" } ],
      "objectives": [ { "text": "a", "until": "have:vegetable", "mission": "soup" } ] })", d, err));
    CHECK_FALSE(vf::game::parseGameData(std::string(base) + R"(
      "recipe": { "needs": { "herb": 1 } } })", d, err));
    CHECK(err.find("herb") != std::string::npos);
    CHECK_FALSE(vf::game::parseGameData(std::string(base) + R"(
      "missions": [ { "id": "main", "title": "M" } ],
      "objectives": [ { "text": "a", "until": "have:vegetable", "mission": "ghost" } ] })", d, err));
    CHECK_FALSE(vf::game::parseGameData(std::string(base) + R"(
      "missions": [ { "id": "main", "unlock": "item:nothing" } ] })", d, err));
}

TEST_CASE("game data: the say table names events and lines that exist")
{
    const std::string audio =
        R"("audio": { "voices": { "a": "audio/voice/a.mp3", "b": "audio/voice/b.mp3" },
                       "say": { "fire_lit": ["a", "b"], "refuse": "b" } },)";
    GameData d;
    std::string err;
    REQUIRE(parseGameData(replaced(validGame(), "\"title\"", audio + "\"title\""), d, err));
    REQUIRE(d.audio.say.count("fire_lit") == 1);
    CHECK(d.audio.say["fire_lit"].size() == 2);
    CHECK(d.audio.say["refuse"] == std::vector<std::string> { "b" });
    // a line the voices table does not have, and an event with no line at all
    const std::string bad =
        R"("audio": { "voices": { "a": "audio/voice/a.mp3" }, "say": { "fire_lit": ["gone"] } },)";
    CHECK(mentions(errorOf(replaced(validGame(), "\"title\"", bad + "\"title\"")), "gone"));
    const std::string empty =
        R"("audio": { "voices": { "a": "audio/voice/a.mp3" }, "say": { "fire_lit": [] } },)";
    CHECK(mentions(errorOf(replaced(validGame(), "\"title\"", empty + "\"title\"")), "fire_lit"));
}
