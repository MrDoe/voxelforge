#pragma once
// The authored definition of a game, read from <scenery>/game.json. Everything
// a scenery contributes (positions, materials, props, quest steps, texts) is
// data here; the code only knows the verbs. parseGameData() cross-checks every
// reference, so a typo fails at load with a message naming it instead of
// producing a quest that cannot be finished.
#include "game/player.hpp"

#include <glm/glm.hpp>

#include <map>
#include <string>
#include <vector>

namespace vf::game {

struct Effect {
    enum class Kind { Flag, Light, Sun, Sound, Message, Win, Voice, Drink, Eat, Stage };
    Kind kind = Kind::Message;
    std::string arg;
};

struct SurfaceDef {
    int mat = -1;
    std::string name;
    std::string sound;     // footstep family: "sand", "grass", "wood", "stone"
    bool diggable = false; // the spade takes it
    bool hard = false;     // rock: only the pickaxe takes it
};

struct PropDef {
    std::string id;
    std::string file;      // micro .vxw, relative to the scenery folder
    glm::vec3 pos { 0.f }; // world position of the object's BASE CENTRE
    float yawDeg = 0.f;
    float tiltDeg = 0.f;   // rotation about X; 90 lays a flat object down
    float scale = 1.f;     // size multiplier about the base centre
};

// A micro layer of the scenery that is broken until the player repairs it:
// until the flag holds, another file stands in its place and nothing moves.
struct MachineDef {
    std::string layer;      // the manifest layer's name
    std::string runsWhen;   // the flag, e.g. "done:windmill"
    std::string brokenFile; // micro .vxw, relative to the scenery folder
};

// The day clock. Without one the sun stays where the scenery puts it.
struct ClockDef {
    bool enabled = false;
    float start = 17.f;            // hours
    float stop = 20.f;             // hours; the evening holds here
    float secondsPerMinute = 3.f;  // real seconds per game minute
    float nightAt = 20.f;          // where a called night ends up (>= stop)
};

// Thirst and hunger. The meters run from 1 (full) to 0, which ends the game.
// Diving: how long a breath lasts below the surface, and how fast it comes back above it.
struct DiveDef {
    bool enabled = false;
    float airSeconds = 45.f;
    float recoverSeconds = 3.f;
};

struct NeedsDef {
    bool enabled = false;
    float thirstMinutes = 18.f; // real minutes from the start until empty
    float hungerMinutes = 25.f;
    float refillMinutes = 20.f; // how long a drink or a meal lasts after that
    std::string thirstVoice, hungerVoice; // spoken with the warnings
};

// Rock the pickaxe breaks stones from.
struct QuarryDef {
    std::vector<int> mats; // terrain materials that yield
    int strikes = 3;       // per stone
    int need = 12;         // no more can be carried
};

// The well the player builds (game/well.hpp).
struct WellDef {
    bool enabled = false;
    std::vector<int> ground { 0, 1, 8, 2 }; // ground a well may be dug in
    std::vector<int> sand { 3, 22, 7 };     // where the water would be salty
    float radius = 0.35f;                   // inside the wall (m)
    int stone = 35;                         // the wall's material
    float waterLevel = -0.9f;
    int rings = 4;
    std::string voice; // spoken when the wall stands
    // What the finished well still asks for before it gives water (flags, e.g.
    // "item:rope"), and what the player is told while one is missing.
    std::vector<std::string> needs;
    std::string missing;
    std::string missingVoice;
};

// The fire the player lays from logs and keeps burning. Its flames are a region
// of the scenery (painted lit while it burns), so they give light like a lamp.
struct FireDef {
    bool enabled = false;
    glm::vec3 pos { 0.f };         // the pit
    float radius = 1.1f;           // how near to it counts as at the fire (m)
    int logs = 3;                  // laid at once
    float burnMinutes = 6.f;       // real minutes one laying burns
    std::vector<std::string> needs; // flags to light it, e.g. "item:torch"
    std::string missing;           // said when one is missing
    std::string region;            // RegionDef of the flames: lit while it burns
    // A log bench on one side of the pit: the direction to it (x, z) and the
    // height of its top. Without one (zero) people sit on the ground.
    glm::vec2 seatDir { 0.f };
    float seatY = 0.f;
    float seatTop = 0.f; // world height of the bench top: the seated are placed from it
    // The companion's wet hair dries once she has sat this long at the fire
    // (the first time she sits there; 0 = never); she then wears the second
    // look of her model.
    float drySeconds = 0.f;
    std::string dryMessage; // said once, when it has
};

// A place that can be used again and again (the kitchen's table and barrel).
struct SpotDef {
    bool enabled = false;
    glm::vec3 pos { 0.f };
    float radius = 0.4f;
};

// Wood the axe chops loose at a chopping block (hold the left mouse button).
struct ChopDef {
    bool enabled = false;
    std::string ability = "chop"; // granted by an item
    int strikes = 3;              // blows per log
    int need = 9;                 // no more can be carried
    std::vector<SpotDef> blocks;
};

struct ItemDef {
    std::string id, name, prop, prompt, message;
    std::vector<std::string> grants; // abilities: "dig", "compass", "torch"
    std::vector<Effect> effects;
    bool buried = false; // may only be taken once it is dug out
    std::string note;    // text to read in a panel once taken
    bool meal = false;   // opened with the pickaxe and eaten; hangs again later
    bool cook = false;   // a meal that is grilled at a burning fire instead
    std::string eatMessage; // shown when it is eaten
    // A tool: it can be equipped (the bag, the number keys, the mouse wheel) and
    // works when used with the left mouse button. `tool` is the ability it
    // grants that the use needs ("dig", "pick", "chop"); `toolName` what the bag
    // calls it when that differs from the item (the spade on the backpack); `held`
    // is a micro file of the model in the player's hand (empty: not shown).
    std::string tool, toolName, held;
    // An ingredient (of a recipe): taken, carried until it is cooked; the plant
    // bears again after `growMinutes` real minutes (0: the needs' refillMinutes).
    std::string ingredient;
    float growMinutes = 0.f;
    // The picture in the bag and on the tool bar (spade, pickaxe, axe, torch, bottle, rope,
    // coconut, corn, carrot, cabbage, herb, book, key, compass, bag, note, cassette, can, cog);
    // empty: a tool takes the picture of its kind, anything else a gem.
    std::string icon;
};

// A sound with a place in the world: either a micro layer that carries it (an
// animal calls from where it stands) or a fixed point.
struct EmitterDef {
    std::string sound;
    std::string layer;        // micro layer of world.json, or
    glm::vec3 pos { 0.f };    // a point
    bool loop = false;        // a continuous sound; otherwise now and then:
    float everyMin = 0.f, everyMax = 0.f; // seconds between calls
    float nearDist = 2.f, farDist = 30.f; // full volume .. silent (m)
    float gain = 1.f;
    std::string when;         // flag it waits for; empty = always
};

// The scenery's audio. Files are paths inside the scenery folder. A sound name
// without files keeps the synthesised sound of that name.
struct AudioDef {
    std::map<std::string, std::vector<std::string>> sounds; // name -> variants
    std::map<std::string, std::string> music;  // "title", "explore", "win"
    std::map<std::string, std::string> voices; // line id -> file
    std::string intro;                         // line read with the intro text
    // What he says at a moment of play: event name -> voice line ids, taken in turn
    // ("fire_lit", "dive_first", ...; the names the game code calls, see gameSay)
    std::map<std::string, std::vector<std::string>> say;
    std::vector<EmitterDef> emitters;
};

struct InteractDef {
    std::string id, prompt, missing;
    std::string missingVoice; // spoken with `missing`
    glm::vec3 pos { 0.f };    // aim point (or the home, when `layer` is set)
    float radius = 1.2f;
    std::vector<std::string> needs; // flags, e.g. "item:gascan"
    bool dusk = false;              // only once the day has reached its stop
    bool enabled = true;            // false: never offered (entry kept in data)
    // A micro layer of world.json (by NAME) whose object this follows - a
    // person who walks about, say. The aim point is the object's centre,
    // wherever it currently stands; `pos` is then only its home.
    std::string layer;
    bool repeat = false; // stays usable: done:<id> is not latched
    std::vector<Effect> effects;
};

// A box of voxels that glows or not: cells of material `lit` inside it are
// painted `unlit` when a new game starts, and back when the effect fires.
// One job Sophia does on her own while the player is away (see the work
// cycle in game_mode): chop wood, fetch water, gather food, tend the fire.
// Outcomes land through the same state the player's own work uses; the line
// and message play when she hands the result over on the player's return.
struct SophWorkDef {
    std::string id;
    float everyLo = 0.1f, everyHi = 0.2f; // game-hours between jobs (random)
    std::vector<std::string> needs;       // flags, like an interactable's
    int wood = 0;                         // logs stacked for the player
    std::string item;                     // item granted on delivery
    bool water = false;                   // fills the bottle (or slakes thirst)
    float fuel = 0.f;                     // layFire worths added at once
    std::string line;                     // voice id spoken on delivery
    std::string message;                  // text shown on delivery
};

// Something Sophia can be asked (or decide) to do. A job has a spot: she walks
// there, works `seconds`, comes back and hands the outcome over.
struct SophActionDef {
    std::string id;
    std::string hint;                 // told to the model: when to pick it
    std::vector<std::string> phrases; // plain requests, without a model
    bool hasSpot = false;
    glm::vec2 spot { 0.f };           // x, z: where she stands to work
    glm::vec2 face { 0.f };           // x, z: what she turns to
    float seconds = 6.f;              // time at work
    std::string clip;                 // her animation while working
    std::string tool;                 // prop model held in her hand on the way and at work
    std::string carry;                // prop model in her hand on the way back
    std::vector<std::string> needs;   // flags, like an interactable's
    int wood = 0;
    std::string item;
    bool water = false;
    float fuel = 0.f;
    std::string line;                 // voice id at delivery
    std::string message;              // text at delivery
};

// What shows while something is chopped open: models parked until needed.
struct ChoppingDef {
    std::string round, roundHalf;
    std::string coconut, coconutHalf;
    float blockTop = 0.f; // world height of the chopping block's top
};

struct SophChatDef {
    std::string system; // persona prompt for the LIVE conversation (Gemma)
};

struct SophTopicDef {
    std::string id;   // an interactable id
    std::string when; // decision-model criteria text for this topic
};

struct SophAffinityDef {
    std::string flag;
    int points = 0;
};

struct RegionDef {
    std::string id;
    glm::vec3 min { 0.f }, max { 0.f };
    int lit = -1, unlit = -1;
};

// A shape painted onto the ground at a new game (marks a buried item): an X
// with arms `half` metres long, or a disk of radius `half`.
struct MarkDef {
    enum class Shape { Cross, Disk };
    Shape shape = Shape::Cross;
    glm::vec3 center { 0.f };
    float half = 0.6f;
    float width = 0.2f; // arm width of a cross (m)
    int mat = -1;
};

// A mission in the mission book: its steps are the objectives that name it.
struct MissionDef {
    std::string id, title, text;
    std::string unlock; // flag that adds it to the book (empty: from the start)
    std::string done;   // flag that completes it (empty: when its last step is done)
};

// What can be cooked at the burning fire from the ingredients carried.
struct RecipeDef {
    bool enabled = false;
    std::string name;
    std::map<std::string, int> needs; // ingredient kind -> how many
    bool water = false;               // also a full bottle, emptied by the cooking
    std::string message;              // shown when it is cooked and eaten
    std::string voice;
};

struct ObjectiveDef {
    std::string text;
    std::string until;          // flag that completes it
    std::string mission = "main"; // the mission it is a step of
    bool hasMarker = false;
    glm::vec3 marker { 0.f };   // compass target
};

struct GameData {
    std::string title = "Game";
    std::string intro;
    glm::vec3 spawn { 0.f };
    float spawnYawDeg = 0.f;
    PlayerParams player;
    float reach = 2.8f;
    float digDiameter = 0.7f;
    float pickDiameter = 0.45f; // one blow of the pickaxe (m)
    std::string animalRefusal = "I don't do things like that.";
    std::vector<SurfaceDef> surfaces;
    std::vector<PropDef> props;
    std::vector<MachineDef> machines;
    ClockDef clock;
    NeedsDef needs;
    DiveDef dive;
    QuarryDef quarry;
    WellDef well;
    ChopDef chop;
    FireDef fire;
    std::vector<Climbable> climbables;
    SpotDef table, barrel;
    std::vector<ItemDef> items;
    std::vector<InteractDef> interactables;
    std::vector<SophWorkDef> sophiaWork;
    std::vector<SophAffinityDef> sophiaAffinity;
    std::vector<SophTopicDef> sophiaTopics;
    SophChatDef sophiaChat; // live-conversation persona (game.json sophia.chat)
    std::vector<SophActionDef> sophiaActions; // game.json sophia.actions
    // She speaks up of her own accord every [min, max] seconds while the
    // player is within `near` metres (game.json sophia.initiative).
    float sophiaTalkMin = 60.f, sophiaTalkMax = 150.f, sophiaTalkNear = 30.f;
    std::vector<std::string> sophiaMoods; // what may be on her mind, one per remark
    // Sitting together (at the start, at the fire) she talks more often and of
    // other things (game.json sophia.initiative.seated).
    float sophiaSeatedMin = 14.f, sophiaSeatedMax = 32.f;
    std::vector<std::string> sophiaSeatedMoods;
    ChoppingDef chopping; // game.json chopping
    // A new game begins with the player sitting beside her (game.json opening).
    bool openingSits = false;
    glm::vec2 openingSeat { 0.f }; // x, z
    float openingYawDeg = 0.f;
    float openingTalkAfter = 4.f; // seconds until the first talk begins by itself
    int sophiaWarmAt = 2, sophiaCloseAt = 5, sophiaLoveAt = 8;
    std::vector<RegionDef> regions;
    std::vector<MarkDef> marks;
    std::vector<ObjectiveDef> objectives;
    std::vector<MissionDef> missions;
    RecipeDef recipe;
    AudioDef audio;

    const ItemDef* item(const std::string& id) const;
    const ItemDef* itemForProp(const std::string& propId) const;
    const PropDef* prop(const std::string& id) const;
    const InteractDef* interactable(const std::string& id) const;
    const RegionDef* region(const std::string& id) const;
    const SurfaceDef* surface(int mat) const;
    const MissionDef* mission(const std::string& id) const;
};

bool parseGameData(const std::string& text, GameData& out, std::string& err);
bool loadGameData(const std::string& path, GameData& out, std::string& err);

} // namespace vf::game
