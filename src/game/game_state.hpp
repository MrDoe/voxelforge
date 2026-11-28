#pragma once
// The player's progress: flags, inventory, abilities, where they stand. The
// verbs (collect, interact) change it and return the effects the app still has
// to show (paint a light, change the sun, play a sound, print a message).
//
// A save is <dir>/save.json, written temp+rename. A save that cannot be read
// is never overwritten in place: retireSave() moves it aside first.
#include "game/game_data.hpp"

#include <glm/glm.hpp>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace vf::game {

enum class InteractResult { Unknown, Missing, AlreadyDone, Done };
// Outdated: a readable save from an earlier version of the game.
enum class LoadResult { None, Loaded, Corrupt, Outdated };

inline constexpr const char* kSaveFile = "save.json";
inline constexpr const char* kEditsFile = "edits.vxw";

struct GameState {
    std::set<std::string> flags;
    std::vector<std::string> inventory;
    std::set<std::string> abilities;
    std::map<std::string, int> resources; // surface name -> voxels dug
    std::set<std::string> litRegions;
    bool torchOn = false;
    bool night = false; // something has called the night (see advanceClock)
    float clock = 0.f;  // time of day in hours
    glm::vec3 pos { 0.f }; // feet
    float yaw = 0.f, pitch = 0.f;

    static GameState newGame(const GameData& d);

    bool has(const std::string& flag) const { return flags.count(flag) != 0; }
    bool can(const std::string& ability) const { return abilities.count(ability) != 0; }
    bool won() const { return has("won"); }

    // Pick an item up. False when unknown or already carried.
    bool collect(const GameData& d, const std::string& itemId, std::vector<Effect>& out);
    InteractResult interact(const GameData& d, const std::string& id,
                            std::vector<Effect>& out);
    // Let `seconds` of real time pass on the day clock. Once the night has
    // been called it arrives within a few seconds; the time holds at the stop.
    void advanceClock(const ClockDef& day, float seconds);
    // The first objective still open; objectives.size() when all are done.
    int objectiveIndex(const GameData& d) const;

    std::string toJson() const;
    bool fromJson(const std::string& text);

private:
    void apply(const std::vector<Effect>& fx);
};

bool saveGame(const std::string& dir, const GameState& s);
LoadResult loadGame(const std::string& dir, GameState& s);
// Move the slot's files aside as <name>.<tag>-<unix seconds>. True when every
// existing file was moved (also when there was nothing to move).
bool retireSave(const std::string& dir, const char* tag);

} // namespace vf::game
