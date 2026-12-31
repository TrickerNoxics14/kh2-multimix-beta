// What a party ring has to be told after its member's HP or down state changed. The game tells a ring only from its own
// hit and gain code (exe+0x1688B0 bit 3, exe+0x168870 bit 4); an ally's HP that we write ourselves, as a friend's game does
// from the host's, empties the arc and leaves the face: no flinch, no low-HP face, no red one for a member that is down.
// Pure: tested by tools/test_hud_ring_rules.cpp.
#pragma once

#include <cstdint>

namespace kh2coop::hud_ring {

constexpr std::uint32_t kHurtBit = 0x8;      // the face flinches, then takes its look (normal, low HP, red)
constexpr std::uint32_t kGainBit = 0x10;     // the face takes its look at once
constexpr std::uint32_t kEventBits = 0x1F;   // any message of the game's own, a new member (bit 0) included
constexpr int kNothingShown = -1;

struct Shown {
    int hp;      // kNothingShown: nothing yet
    bool down;   // the face is the red one
};

// `pending`: the messages already waiting for this ring; the game's own always stand.
constexpr std::uint32_t News(Shown shown, int hp, bool down, std::uint32_t pending) {
    if ((pending & kEventBits) != 0 || (shown.hp == hp && shown.down == down)) return 0;
    if (shown.hp == kNothingShown) return kGainBit;
    return hp < shown.hp || (down && !shown.down) ? kHurtBit : kGainBit;
}

// The place of an animation in a HUD layout: at +0x10, x and y at its start and end (x0 x1 y0 y1), then the same for its centre.
// A sprite's size works on the centre, not on the place. The low-HP warning (group 0x43) has nearly all of the ring's place in
// its centre (-4 + 480, -12 + 300), so a smaller ring jumped up and to the left as long as it warned. All of it in the
// place, as in the ring's other animations: the same at the game's own size, and it stays put at any other.
struct Place {
    int at[4], centre[4];
};
constexpr bool CentreIntoPlace(Place& p) {
    if (p.centre[0] == 0 && p.centre[1] == 0 && p.centre[2] == 0 && p.centre[3] == 0) return false;
    for (int i = 0; i < 4; ++i) p.at[i] += p.centre[i], p.centre[i] = 0;
    return true;
}

}  // namespace kh2coop::hud_ring
