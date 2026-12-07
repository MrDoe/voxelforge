// A gamepad's sticks and buttons as the game's actions. No window here: the app reads
// the device and this says what it asks for (tests/test_game_pad.cpp).
#pragma once

#include <glm/glm.hpp>

namespace vf::game {

// As GLFW reports an Xbox-style pad: sticks -1..1 (up is negative), triggers rest at -1.
struct PadState {
    float leftX = 0.f, leftY = 0.f, rightX = 0.f, rightY = 0.f;
    float leftTrigger = -1.f, rightTrigger = -1.f;
    bool a = false, b = false, x = false, y = false;
    bool leftBumper = false, rightBumper = false, back = false, start = false;
    bool leftThumb = false;
    bool up = false, down = false, left = false, right = false;
};

struct PadInput {
    glm::vec2 move { 0.f }; // x right, y forward, as the keys give it
    glm::vec2 look { 0.f }; // -1..1: x turns right, y looks down
    bool run = false, jump = false, dive = false, use = false, dig = false;
    bool torch = false, drink = false, meal = false, pause = false, bag = false, book = false;
    int wheel = 0; // +1 / -1: the next or previous tool, held as long as the bumper
};

// Left stick walks, right stick looks, A jumps, B dives (in a menu: back), X uses,
// Y opens the bag, RT works the tool, LT or the left stick's click runs, the bumpers
// change tools, Start pauses, Back opens the mission book, and the d-pad has the torch
// (up), a drink (down) and a meal (left).
PadInput readPad(const PadState& pad, bool inMenu);

} // namespace vf::game
