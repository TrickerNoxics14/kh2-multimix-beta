#pragma once
// Gummi missions together (see gummi_fly.cpp): in a Gummi Ship mission each game shows the other players'
// ships flying beside its own (one more ship each, besides our teeny ships), firing when they fire.

#include "gummi_hud.hpp"

namespace kh2coop {

void GummiFlyInit();                           // from NetLinkInit: the Gummi ship hooks (always on, idle outside missions)
void GummiFlyFrame();                          // from OnFrame every frame (missions run with co-op off)
void GummiFlyOnPacket(const char* buf, int n);  // "KH2f" / "KH2b": another player's ship, its blueprint (also while co-op is off)
// For the HP HUD (gummi_hud.cpp): player `id`'s ship in our Gummi mission, its HP, max HP, HUD icon (1-8, 0 none) and
// what its own HP HUD shows (center, lock-on marks).
struct GummiOtherShip {
    int hp = 0, hpMax = 0, icon = 0;
    GummiHudLook look;
};
// False when there is none to show (not heard flying our mission, or its mission is over).
bool GummiFlyOther(unsigned id, GummiOtherShip* out);

}  // namespace kh2coop
