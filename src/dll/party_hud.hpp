#pragma once
// Party HUD widget for the Sora copy (see party_hud.cpp). Adds the copy to the HUD and makes its bar show the
// peer's HP, taken from their packets, instead of our own Sora's HP.

#include <cstdint>
#include <vector>

namespace kh2coop {

void PartyRingsInit();   // from OnInit, after ProxyInit
void PartyRingsFrame();  // from OnFrame (game thread), after ProxyFrame
void PartyRingsOffFrame();  // from OnFrame while co-op is off: the party rings back at the game's own size

// The game's HUD list has this part in it (also one that was let go, until the list's next clean-up).
bool HudListHas(std::uintptr_t part);
// Hides (as the game does, exe+0x167010) every part of the 2D scene that was made after `part` and stands on the layers
// first..last (both in it): how many there are.
int HudListHideAfter(std::uintptr_t part, int first, int last);
// The 2D scene of the moment: a menu's while the menu's own code runs or draws.
std::uintptr_t HudListNow();
// Hides every shown part of `list` on the layers first..last, except those that stand in a block of `keep` (from, to); what it
// hid goes into `hidden`, and HudListShow shows those again that are still there.
struct HudBlock {
    std::uintptr_t from = 0, to = 0;
};
void HudListHideAllBut(std::uintptr_t list, int first, int last, const HudBlock* keep, int blocks, std::vector<std::uintptr_t>& hidden);
void HudListShow(std::uintptr_t list, std::vector<std::uintptr_t>& hidden);
// Says every part of the 2D scene once in the log: its layer, its class, whether it is hidden.
void HudListLog(const char* what);

}  // namespace kh2coop
