#pragma once
// The authored definition of a game, read from <scenery>/game.json. Everything
// a scenery contributes (positions, materials, props, quest steps, texts) is
// data here; the code only knows the verbs. parseGameData() cross-checks every
// reference, so a typo fails at load with a message naming it instead of
// producing a quest that cannot be finished.
#include "game/player.hpp"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace vf::game {

struct Effect {
    enum class Kind { Flag, Light, Sun, Sound, Message, Win };
    Kind kind = Kind::Message;
    std::string arg;
};

struct SurfaceDef {
    int mat = -1;
    std::string name;
    std::string sound;     // footstep family: "sand", "grass", "wood", "stone"
    bool diggable = false;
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
};

struct ItemDef {
    std::string id, name, prop, prompt, message;
    std::vector<std::string> grants; // abilities: "dig", "compass", "torch"
    std::vector<Effect> effects;
};

struct InteractDef {
    std::string id, prompt, missing;
    glm::vec3 pos { 0.f };
    float radius = 1.2f;
    std::vector<std::string> needs; // flags, e.g. "item:gascan"
    std::vector<Effect> effects;
};

// A box of voxels that glows or not: cells of material `lit` inside it are
// painted `unlit` when a new game starts, and back when the effect fires.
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

struct ObjectiveDef {
    std::string text;
    std::string until;          // flag that completes it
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
    std::vector<SurfaceDef> surfaces;
    std::vector<PropDef> props;
    std::vector<MachineDef> machines;
    ClockDef clock;
    std::vector<ItemDef> items;
    std::vector<InteractDef> interactables;
    std::vector<RegionDef> regions;
    std::vector<MarkDef> marks;
    std::vector<ObjectiveDef> objectives;

    const ItemDef* item(const std::string& id) const;
    const ItemDef* itemForProp(const std::string& propId) const;
    const PropDef* prop(const std::string& id) const;
    const InteractDef* interactable(const std::string& id) const;
    const RegionDef* region(const std::string& id) const;
    const SurfaceDef* surface(int mat) const;
};

bool parseGameData(const std::string& text, GameData& out, std::string& err);
bool loadGameData(const std::string& path, GameData& out, std::string& err);

} // namespace vf::game
