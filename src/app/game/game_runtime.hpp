#pragma once
// The live state of game mode, held by App as `m_game`. The rules live in
// src/game/ (pure, unit-tested); the files in src/app/game/ connect them to
// the engine:
//   game_mode.cpp    start-up, the per-frame update, interaction and effects
//   game_hud.cpp     what is drawn over the view, and the menus
//   game_script.cpp  a scripted, deterministic playthrough (VF_GAME_SCRIPT)
//   game_audio.cpp   music, speech and the sounds around the player
#include "ai/ollama_client.hpp"
#include "audio/audio_engine.hpp"
#include "game/game_state.hpp"
#include "game/present_watch.hpp"
#include "game/settings.hpp"

#include <atomic>
#include <glm/glm.hpp>

#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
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

// Sophia's standing order and the mailbox of her own thoughts.
struct SophiaMind {
    enum class Phase { Idle, Going, Working, Returning };
    std::string order = "none"; // come, follow, stay or a job id
    Phase phase = Phase::Idle;
    bool working = false;       // the job's clip is running
    float t = 0.f;              // time at work
    float stuck = 0.f;          // seconds without getting anywhere
    glm::vec2 last { 0.f };
    std::vector<glm::vec2> path; // way points to the goal (walk_path)
    size_t step = 0;
    glm::vec2 stepFrom { 0.f };  // start of the followed segment (step 0)
    glm::vec2 pathGoal { 1e9f };
    bool pathReached = false;    // adopted route actually reaches the goal
    float pathMetric = 1e9f;     // height-aware distance of the route's end
    float searchWait = 0.f;      // until the route may be searched again
    float pathFromY = -1e9f;     // her feet height when the way was searched
    // Navigation ownership: sophiaWalkTo sets this while it steers; the
    // generic animal obstacle response then only withdraws a refused step
    // (never chooses a heading) and reports it so the follower can respond.
    bool navDriving = false;
    bool navWantWalk = false;
    bool pathBlocked = false;
    float navStepUp = 0.45f;     // step-up band of the adopted route's rules
    float avoidHold = 0.f;       // how long to prefer the chosen side
    float avoidSide = 0.f;       // -1 / +1 relative to the wanted direction
    float doorWait = 0.f;        // inviting him through a door she opened herself
    float doorCooldown = 0.f;    // until she may open another door herself
    glm::vec2 doorGoal { 1e9f }; // doorstep sub-goal while she goes to open a door
    int doorIndex = -1;          // the hinge behaviour of that door
    glm::vec3 progPos { 1e9f };  // centre at the last progress-window sample
    float progClock = 0.f;       // seconds in the current progress window
    glm::vec2 detourGoal { 1e9f }; // sidestep sub-goal around a stalling obstacle
    float detourCooldown = 0.f;
    float stepAccum = 0.f;       // metres walked since her last audible step
    float best = 1e9f, lost = 0.f; // nearest yet to the goal; time without gain
    float baseSpeed = -1.f;     // her own walking speed
    float attention = 0.f;      // seconds she still turns to him
    bool turning = false;       // her body is coming round, not only her head
    float away = 0.f;           // how long he has been out of earshot
    float wave = 0.f;           // seconds of a raised hand left
    float breath = 0.f, look = 0.f; // standing about: breathing clock, head turn
    float talkIn = 25.f;        // until she next thinks of saying something
    uint32_t seed = 40692;
    bool testGiven = false;
    bool toldHowToAnswer = false;
    bool talked = false;        // had the first talk, as last seen
    std::vector<std::string> said; // her last lines, so she does not repeat them
    std::string pendingSay, pendingWav; // said once she has walked up
    float pendingAge = 0.f;
    std::thread thread;
    std::atomic<bool> quit { false };
    std::mutex mtx;             // guards the mailbox below
    bool busy = false, ready = false;
    std::string say, action, wav;
    uint64_t gen = 0;           // bumped when the game changes under her (mtx)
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
    int snapIn = -1;       // snaplater: frames until a screenshot, <0 none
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
    bool sitting = false;    // seated by the fire (spot 5); movement/jump stands
    glm::vec3 sitPos { 0.f }; // feet position while seated
    float sitYaw = 0.f;      // facing while seated (toward the fire)
    float work = 0.f;       // 0 arms hanging .. 1 at work with the tool
    float nutT = -1.f;      // seconds into breaking a coconut open; < 0 none
    glm::vec3 nutPos { 0.f };
    float nutPitch = 0.f;   // where the player looked before
    float splitT = -1.f;    // seconds since a round of wood fell apart
    float openingTalkIn = -1.f; // until the first talk starts by itself; < 0 none
    bool sophiaFireSit = false; // she has taken the seat beside the player
    float sophiaDrying = 0.f;   // seconds she has sat by the burning fire, wet
    bool sophiaSteering = false; // fire-sit steering set her Command::Walk (reset on stand)
    // Live conversation with Sophia (game_chat.cpp): Gemma4 brain off-thread,
    // Chatterbox voice from the local GPU server. Text shows at once; the
    // synthesized line follows when ready.
    bool chatting = false;
    std::vector<std::pair<std::string, std::string>> chatLog; // speaker, text
    std::string chatReply;        // latest Sophia text (shown immediately)
    bool chatTextReady = false;   // chatReply set, not yet logged
    bool chatReplyLogged = false;
    bool chatAudioReady = false;  // chatPendingPath synthesized
    bool chatDone = false;        // worker finished (joinable now)
    std::string chatPendingPath;  // synthesized wav waiting for playback
    std::string chatFail;         // last failure note (shown in the panel)
    int chatState = 0;            // 0 idle, 1 thinking, 2 synthesizing, 3 speaking
    uint64_t chatGen = 0;         // bumped on Close/Send; the worker aborts stale gens (chatMtx)
    uint64_t chatWorkerGen = 0;   // the live worker's generation (chatMtx)
    bool chatWorkerAlive = false; // worker thread still running (chatMtx); Send never joins a live one
    std::thread chatThread;
    std::mutex chatMtx;
    int chatTtsPid = -1;          // TTS server child pid (-1 = not spawned)
    // Embedding-model guard (game_chat.cpp): while the game runs, embedding
    // models reloaded by other clients are unloaded again; on exit the ones
    // loaded at start are restored. Empty/zero = guard not running.
    std::thread embedGuardThread;
    std::atomic<bool> embedGuardStop { false };
    std::vector<std::string> embedModels;    // every embedding id (guard set)
    std::vector<std::string> embedWasLoaded; // loaded at start (restore set)
    std::string embedSupervisorUrl, embedSupervisorKey;
    bool embedGuardOn = false;
    SophiaMind mind;         // her orders and her own initiative (sophia_mind.cpp)
    std::mutex ttsMtx;       // one TTS server, however many threads ask
    std::string chatAction = "none"; // what the last chat reply said she does (chatMtx)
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
    // the file of the layer an interactable follows, parallel to
    // data.interactables (empty for a fixed point, like an emitter's)
    std::vector<std::string> interactLayerFile;
    std::mt19937 rng { 11u };
    GameScreen heardScreen = GameScreen::Win; // for what starts with a screen
    std::string showPage; // Options page to open ("picture", "sound"), once
    bool wasInWater = false;
    bool running = false; // moving at a run: the animals take fright
    float winDelay = -1.f;    // seconds until the win panel, < 0 = none
    // The first-person kiss staging (game_mode.cpp): seconds left of the
    // scripted move to her face and back; the from-pose is the trigger frame.
    bool staging = false;
    float stagingT = 0.f;
    float stagingLen = 3.4f;
    // Sophia's work cycle (sophiaWorkTick): game-hours since her last job,
    // when the next is due, and the undelivered result she hands over when
    // the player comes back to her. Not persisted in v1 (a save/load drops
    // one pending gift; the cycle simply runs again).
    float sophiaWorkT = 0.f;
    float sophiaNextWork = 0.f;
    uint32_t sophiaWorkSeed = 6789;
    std::string sophiaPendingLine, sophiaPendingMsg, sophiaPendingItem;
    int sophiaPendingWood = 0;
    bool sophiaPendingWater = false;
    // Clef steering (sophia_ai.cpp): async topic choice, cached by state hash.
    std::shared_ptr<vf::ai::OllamaClient> sophiaClient;
    std::thread sophiaSteerThread;
    std::mutex sophiaSteerMtx;
    std::string sophiaSteerId;
    std::string sophiaSteerHash;
    float sophiaSteerAge = 1e9f; // seconds since the last completed query
    bool sophiaSteerBusy = false;
    glm::vec3 stagingFromPos { 0.f };
    float stagingFromYaw = 0.f, stagingFromPitch = 0.f;
    std::string stagingLayerFile; // her micro layer file (the face follows it)
    int stagingBehaviour = -1;    // m_microBehaviours index of her, or -1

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
