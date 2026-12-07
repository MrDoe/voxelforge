// The gamepad's mapping onto the game's actions (src/game/gamepad.hpp).
#include <doctest/doctest.h>

#include "game/gamepad.hpp"

using vf::game::PadState;
using vf::game::readPad;

TEST_CASE("gamepad: a resting pad asks for nothing, stick drift included")
{
    PadState pad;
    pad.leftX = 0.12f;
    pad.leftY = -0.1f;
    pad.rightY = 0.15f;
    const auto in = readPad(pad, false);
    CHECK(in.move.x == 0.0f);
    CHECK(in.move.y == 0.0f);
    CHECK(in.look.x == 0.0f);
    CHECK(in.look.y == 0.0f);
    CHECK_FALSE(in.dig);
    CHECK_FALSE(in.run);
    CHECK_FALSE(in.pause);
    CHECK(in.wheel == 0);
}

TEST_CASE("gamepad: the left stick walks, forward is up on the stick")
{
    PadState pad;
    pad.leftY = -1.0f; // GLFW: up is negative
    pad.leftX = 0.0f;
    const auto in = readPad(pad, false);
    CHECK(in.move.y == doctest::Approx(1.0f));
    CHECK(in.move.x == 0.0f);
    pad.leftY = -0.59f; // half way past the dead zone: a slow walk
    CHECK(readPad(pad, false).move.y == doctest::Approx(0.5f).epsilon(0.02));
}

TEST_CASE("gamepad: the right stick looks, finer near the middle")
{
    PadState pad;
    pad.rightX = 1.0f;
    CHECK(readPad(pad, false).look.x == doctest::Approx(1.0f));
    pad.rightX = 0.59f;
    CHECK(readPad(pad, false).look.x == doctest::Approx(0.25f).epsilon(0.02));
}

TEST_CASE("gamepad: triggers, buttons and bumpers")
{
    PadState pad;
    pad.rightTrigger = 0.5f; // GLFW rests a trigger at -1
    pad.leftTrigger = 0.2f;
    pad.a = pad.x = pad.y = pad.start = pad.back = true;
    pad.up = pad.down = pad.left = true;
    pad.rightBumper = true;
    const auto in = readPad(pad, false);
    CHECK(in.dig);
    CHECK(in.run);
    CHECK(in.jump);
    CHECK(in.use);
    CHECK(in.bag);
    CHECK(in.pause);
    CHECK(in.book);
    CHECK(in.torch);
    CHECK(in.drink);
    CHECK(in.meal);
    CHECK(in.wheel == 1);
    pad.rightBumper = false;
    pad.leftBumper = true;
    CHECK(readPad(pad, false).wheel == -1);
}

TEST_CASE("gamepad: B dives in play and goes back in a menu")
{
    PadState pad;
    pad.b = true;
    CHECK(readPad(pad, false).dive);
    CHECK_FALSE(readPad(pad, false).pause);
    CHECK(readPad(pad, true).pause);
    CHECK_FALSE(readPad(pad, true).dive);
}
