#pragma once
// The name bar while a player who is down watches a friend: the friend's face in a ring and their name on a plate in
// their color, at the bottom of the screen (see watch_bar.cpp). KH2COOP_WATCH_BAR=0: the plain name.

#include <cstdint>

namespace kh2coop {

void WatchBarHudBuilt();  // party_hud.cpp, when the game has built its HUD (co-op on)
void WatchBarHudGone();   // ... and before it takes it down

// Each frame while player `player` (called `name`) is watched; `actor` is their body here, whose face it shows. The name
// is screen text line `textSlot` (name_tags.hpp). False: no bar in this HUD, nothing is shown.
bool WatchBarShow(int textSlot, unsigned player, const char* name, std::uintptr_t actor);
void WatchBarHide();

constexpr int kWatchBarPlateX = 264;  // the plate's middle, between the ring and the slanted end (2D units)
constexpr int kWatchBarHintY = 383;   // a small line under the plate, centred on the same x

}  // namespace kh2coop
