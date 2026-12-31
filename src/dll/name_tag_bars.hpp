#pragma once
// The bars under the name tags: each player's name stands on a see-through bar of their colour, round on the left and
// fading out on the right, so it can be read on any floor (see name_tag_bars.cpp).

#include <cstdint>

namespace kh2coop {

struct NameTagBar {
    int left, middle;     // 2D units: its left end, the middle of its height
    float wide;
    std::uint32_t color;  // the player's (A B G R)
    float part;           // how much of it shows, 0 to 1
};
constexpr float kTagBarHigh = 9.5f, kTagBarRound = 4.4f;  // its height, and how wide the round end is
constexpr float kTagBarFade = 11.0f;                       // how much of the right end fades

void NameTagBarsHudBuilt();  // party_hud.cpp, when the game has built its HUD (co-op on)
void NameTagBarsHudGone();   // ... and before it takes it down
// This frame's bars, none: hidden. `text` is called right after they are drawn and puts the names on them. False: there
// are no bars in this HUD, and the names are the caller's to draw.
bool NameTagBarsShow(const NameTagBar* bars, int count, void (*text)());

}  // namespace kh2coop
