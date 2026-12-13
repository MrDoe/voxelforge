#pragma once
// What the player's work with a tool shares between game_mode and player_work.
namespace vf::app {

inline constexpr float kWorkStroke = 0.62f; // one blow that can be watched (s)
// height at which the game parks its spare models (game_mode.cpp kHeldParking)
inline constexpr float kParkingY = 38.f;
// where the models of chopped things wait, along z from the held tools
inline float chopSlotZ(int slot) { return 40.f + 3.f * float(slot); }

} // namespace vf::app
