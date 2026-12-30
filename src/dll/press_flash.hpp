#pragma once
// Who pressed a reaction command, seen by everybody: every press lights ten spikes around the button's
// sign in the presser's color, and a prompt that a friend's press takes away leaves in that friend's color, with a sound.
// See press_flash.cpp; the picture is press_flash_art.hpp.

#include <cstdint>

namespace kh2coop {

void PressFlashHudBuilt();  // party_hud.cpp, when the game has built its HUD (co-op on)
void PressFlashHudGone();   // ... and before it takes it down

bool PressFlashPromptIs(std::uint32_t command);  // our own prompt shows this command now
void PressFlash(unsigned player);                // this player pressed what our prompt shows
void PressFlashTaken(unsigned player);           // ... and with that our prompt goes

}  // namespace kh2coop
