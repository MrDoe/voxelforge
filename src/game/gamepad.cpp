#include "game/gamepad.hpp"

#include <algorithm>

namespace vf::game {

namespace {

// Nothing inside the dead zone (worn sticks drift), then from 0 up to 1.
glm::vec2 stick(float x, float y)
{
    constexpr float kDead = 0.18f;
    const glm::vec2 v(x, y);
    const float len = glm::length(v);
    if (len <= kDead)
        return glm::vec2(0.f);
    return v / len * std::min((len - kDead) / (1.f - kDead), 1.f);
}

} // namespace

PadInput readPad(const PadState& pad, bool inMenu)
{
    PadInput in;
    const glm::vec2 walk = stick(pad.leftX, pad.leftY);
    in.move = { walk.x, -walk.y };
    const glm::vec2 turn = stick(pad.rightX, pad.rightY);
    in.look = turn * glm::length(turn); // squared: fine aim near the middle
    in.run = pad.leftTrigger > -0.5f || pad.leftThumb;
    in.dig = pad.rightTrigger > 0.f;
    in.jump = pad.a;
    in.dive = pad.b && !inMenu;
    in.use = pad.x;
    in.bag = pad.y;
    in.pause = pad.start || (pad.b && inMenu);
    in.book = pad.back;
    in.torch = pad.up;
    in.drink = pad.down;
    in.meal = pad.left;
    in.wheel = pad.rightBumper ? 1 : pad.leftBumper ? -1 : 0;
    return in;
}

} // namespace vf::game
