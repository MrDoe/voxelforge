#pragma once
// The live state of game mode, held by App as `m_game`. The rules live in
// src/game/ (pure, unit-tested); the files in src/app/game/ connect them to
// the engine:
//   game_mode.cpp    start-up, the per-frame update, interaction and effects
//   game_hud.cpp     what is drawn over the view, and the menus
//   game_script.cpp  a scripted, deterministic playthrough (VF_GAME_SCRIPT)
//   game_audio.cpp   music, speech and the sounds around the player
#include "audio/audio_engine.hpp"
#include "game/game_state.hpp"
#include "game/present_watch.hpp"
#include "game/settings.hpp"

#include <glm/glm.hpp>

#include <map>
#include <random>
#include <string>
#include <vector>

namespace vf {
namespace app {

enum class GameScreen { Title, Intro, Playing, Paused, ConfirmNew, Options, Win, Note, GameOver, Rest, Inventory, Missions, Slots };

// What the player is asking for this frame. Movement is held state; the
// actions are edges the update consumes once.
struct GameKeys {
    glm::vec2 move { 0.f };
    bool run = false, jump = false, dive = false;
    bool use = false, dig = false, torch = false, pause = false, drink = false, meal = false;
    bool fullscreen = false;
    bool book = false;  // the mission book opens or closes
    bool bag = false;   // the bag (inventory) opens or closes
    int slot = 0;       // a tool slot asked for, 1 = the first tool; 0 = none
    int wheel = 0;      // +1 / -1: the next or previous tool
    glm::vec2 look { 0.f }; // a gamepad's right stick, -1..1
};

// One scripted playthrough (see game_script.cpp for the commands).
struct GameScript {
    struct Step {
        int line = 0;
        std::string text;
    };
    std::vector<Step> steps;
    size_t at = 0;
    float elapsed = 0.f;   // simulated seconds in the current step
    int tick = 0;          // frames in the current step
    int count = 0;         // repetitions done (dig N)
    glm::vec2 lastPos { 0.f };
    float stuckFor = 0.f;
    float closest = 1e9f;  // charge: how near the animal was reached
    bool finished = false;
    bool passed = false;
};

struct GameMessage {
    std::string text;
    float ttl = 0.f;
};

// A placed sound of the scenery while the game runs (game_audio.cpp).
struct GameEmitter {
    std::string layerFile; // the micro object that carries it, if any
    float timer = 0.f;     // seconds until its next call
};

struct GameRuntime {
    bool active = false;
    bool worldReady = false;  // the player has been placed in the loaded world
    bool prepareWorld = false;// a new game still has to paint beacon + marks
    bool quit = false;
    int exitStatus = 0;

    vf::game::GameData data;
    vf::game::GameState state;
    vf::game::Player player;
    std::string root;         // scenery folder
    std::string saveDir;                 // the folder of the slot played
    std::string saveBase;                // slot 1's folder is saves/slot1, or VF_SAVE_DIR
    int slot = 1;
    std::vector<std::string> slotText;   // what the Saved games screen says of each

    GameScreen screen = GameScreen::Intro;
    // where Options and "start over?" return to
    GameScreen optionsBack = GameScreen::Paused;
    GameScreen confirmBack = GameScreen::Paused;
    bool started = false;     // there is progress to continue
    vf::game::Settings settings;
    std::string settingsFile;
    bool prevFullscreen = false;
    // fullscreen that never shows a frame is left for this run (the saved
    // setting stays); asking for fullscreen again clears it
    vf::game::PresentWatch presentWatch;
    bool fullscreenRefused = false;
    // crosshair targets, refreshed every playing frame
    int targetDoor = -1; // a hinged micro object under the view
    std::string targetItem, targetInteract, prompt;
    bool targetWell = false; // the unfinished well is in view
    int targetSpot = 0;      // 1 = the kitchen table, 2 = the barrel, 3 = the fire pit
    int grassStrokes = 0;    // spade strokes without a well yet (for a hint)
    std::string hint; // why the thing in view cannot be taken yet
    std::string noteTitle, noteText; // the paper being read
    std::vector<GameMessage> messages;
    std::string winText;

    // input edges
    bool prevUse = false, prevDig = false, prevTorch = false, prevPause = false;
    bool prevDrink = false, prevMeal = false, prevBag = false, prevBook = false;
    int prevSlot = 0;
    int prevPadWheel = 0; // a bumper changes the tool once per press
    // the tool in the hand: seconds since the last blow, and the held models
    // (micro worlds of the items' `held` files, parked until they are shown)
    float swing = 9.f;
    std::map<std::string, size_t> heldWorld; // item id -> micro world index
    std::map<std::string, size_t> propWorld; // prop id -> micro world index
    std::vector<char> microIsHeld;           // per micro world
    float digCooldown = 0.f;
    std::string bookSel; // the mission shown in the mission book
    float stepAccum = 0.f;    // metres walked since the last footstep
    float autosaveIn = 5.f;
    float time = 0.f;
    // the scenery's emitters, parallel to data.audio.emitters
    std::vector<GameEmitter> emitters;
    std::mt19937 rng { 11u };
    GameScreen heardScreen = GameScreen::Win; // for what starts with a screen
    std::string showPage; // Options page to open ("picture", "sound"), once
    bool wasInWater = false;
    bool running = false; // moving at a run: the animals take fright
    float winDelay = -1.f;    // seconds until the win panel, < 0 = none

    // a sun change asked for a world reload that has not landed yet
    bool reloadPending = false;
    // light upload bookkeeping (torch over the base set)
    uint64_t lightSerial = 0;
    bool torchApplied = false;

    GameScript script;
    bool scripted = false;
    bool headless = false;

    vf::audio::AudioEngine audio;
    // gameSay: when each event was last spoken (real seconds) and which line is next
    std::map<std::string, double> saidAt;
    std::map<std::string, size_t> saidNext;
    // diving: the breath left (1 = full), whether it ran out, and how long the head was under
    float air = 1.f;
    bool panic = false;
    float underTime = 0.f;
};

} // namespace app
} // namespace vf
