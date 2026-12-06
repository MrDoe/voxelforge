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

enum class BarrelUse { Nothing, Stored, Taken };
enum class FireResult { Missing, NoWood, Laid };
enum class InteractResult { Unknown, Missing, AlreadyDone, Done, TooEarly };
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
    float thirst = 1.f, hunger = 1.f;   // 1 = full, 0 = the end
    bool watered = false, fed = false;  // had a drink / a meal
    int stones = 0;                     // carried, for the well
    int strikes = 0;                    // on the stone being worked loose
    int wood = 0;                       // logs carried, for the fire
    int chops = 0;                      // blows on the log being chopped
    float fireLeft = 0.f;               // seconds the fire still burns; 0 = out
    // the well: where it is (game/well.hpp WellSite) and how far it is built
    bool hasWell = false;
    glm::ivec3 wellCentre { 0 };
    int wellBottom = 0, wellTop = 0;
    int wellRings = 0;
    bool bottleFull = false;
    bool barrelFull = false; // a bottleful kept in the kitchen
    std::map<std::string, float> regrow; // eaten meals: seconds until back
    std::string equipped;               // the tool in the hand (an item id), or none
    bool equippedSaved = false;         // the save said what is in the hand (empty is an answer)
    std::string tracked;                // the mission whose step is shown first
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
    // The day has all but reached its stop. Without a clock it is always dusk.
    bool isDusk(const ClockDef& day) const
    {
        return !day.enabled || clock >= day.stop - 0.25f;
    }
    // Pass the time to dusk. The meters do not move.
    void restUntilDusk(const ClockDef& day)
    {
        if (day.enabled && clock < day.stop)
            clock = day.stop;
    }
    // Let `seconds` of play pass on the meters. Warnings go to `out`.
    void advanceNeeds(const NeedsDef& needs, float seconds, std::vector<Effect>& out);
    // One blow of the pickaxe on ground of material `mat`. True when it brings
    // a stone loose.
    bool strikeRock(const QuarryDef& quarry, int mat);
    // The tools carried (items with a `tool`), in the order they were found.
    std::vector<std::string> tools(const GameData& d) const;
    // Take a carried tool in the hand; false when it is not carried or no tool.
    bool equip(const GameData& d, const std::string& itemId);
    // The next (+1) or previous (-1) carried tool.
    void cycleTool(const GameData& d, int step);
    // The tool kind in the hand ("dig", "pick", "chop"), empty with nothing.
    std::string heldTool(const GameData& d) const;
    // Put the tool in the hand away.
    void unequip() { equipped.clear(); }
    // After a load: a stale hand takes the first tool carried, and so does an
    // empty one in a save that never said (an older save); a hand the save
    // left empty on purpose stays empty.
    void normaliseEquipped(const GameData& d);
    // One blow of the axe at a chopping block. True when a log falls.
    bool chopLog(const ChopDef& chop);
    // Lay logs on the fire (lighting it, if it is out). Missing = a needed flag
    // is not set (the torch); NoWood = too few logs.
    FireResult layFire(const FireDef& fire);
    bool fireBurns() const { return fireLeft > 0.f; }
    // Let `seconds` of play pass at the fire. True when it has just gone out.
    bool advanceFire(float seconds);
    // Is the item gone from its place: carried, used, or eaten and not back yet?
    bool taken(const ItemDef& item) const;
    // Eat the first meal carried that can be eaten now: a coconut is broken
    // open with the pickaxe (ability "pick"), a "cook" meal is grilled when the
    // player stands at a burning fire. `eaten` receives its id.
    bool openMeal(const GameData& d, bool atFire = false, std::string* eaten = nullptr);
    // What the finished well still lacks to give water (empty when nothing).
    bool wellReady(const GameData& d) const;
    // Fill the bottle at the finished well; false without bottle or well, when
    // something the well asks for is missing, or when it is full already.
    bool fillBottle(const GameData& d);
    // At the barrel: pour a full bottle in, or fill an empty one from it.
    BarrelUse useBarrel();
    // Drink the bottle empty; false when there is nothing in it.
    bool drinkBottle();
    void drink() { thirst = 1.f; watered = true; }
    void eat() { hunger = 1.f; fed = true; }
    bool dead() const { return thirst <= 0.f || hunger <= 0.f; }
    bool weak() const { return thirst < 0.1f || hunger < 0.1f; }
    // The step to show first: the tracked mission's first open objective (with
    // no missions defined: the first open one of all); objectives.size() when
    // there is none.
    int objectiveIndex(const GameData& d) const;
    // A step of another open mission, to show beside it; -1 when there is none.
    int otherObjectiveIndex(const GameData& d) const;

    // ---- the mission book
    bool missionOpen(const GameData& d, const MissionDef& m) const; // in the book
    bool missionDone(const GameData& d, const MissionDef& m) const;
    // The tracked mission if it is open and not done, else the first one that is.
    std::string trackedMission(const GameData& d) const;
    // First open objective of a mission; objectives.size() when all are done.
    int missionStep(const GameData& d, const std::string& mission) const;

    // ---- cooking
    // How many ingredients of a kind are carried.
    int carried(const GameData& d, const std::string& kind) const;
    // Enough for the recipe, a burning fire (and a full bottle if it asks).
    bool canCook(const GameData& d) const;
    // Cook and eat it: the ingredients and the water are used up, the plants
    // grow again, hunger is stilled.
    bool cook(const GameData& d);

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
