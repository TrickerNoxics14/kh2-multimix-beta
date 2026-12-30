#pragma once
// Gummi missions together: the other players' ship HP as small gauges next to ours (see gummi_hud.cpp).

#include <cstdint>

namespace kh2coop {

// What our HP HUD shows besides the HP: sent with our ship in "KH2f", so the others' small gauge of it looks the same.
struct GummiHudLook {
    std::uint8_t body = 0;       // its center's sequence: 0x28, or 0x23-0x25 while a hit flashes it red (0: none)
    std::uint8_t marks = 0;      // its lock-on marks (0-32: the lock-on's entries in use)
    std::uint64_t markBits = 0;  // mark i at bits 2i, 2i + 1: 0 free (seq 0x1B), 1 locked (0x1A), 2 firing (0x19)
};

void GummiHudInit();  // from GummiFlyInit: the HP HUD hooks (idle outside missions)
int GummiHudIcon();   // our HP HUD's ship icon (its sequence 1-8), 0 if none: sent with our ship in "KH2f"
GummiHudLook GummiHudOwnLook();  // our HP HUD's center and lock-on marks now (all 0 while it isn't up)

}  // namespace kh2coop
