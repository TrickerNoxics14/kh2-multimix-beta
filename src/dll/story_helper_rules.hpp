// Story characters who fight beside the players without being in the party: Phil in his "protect me" mission, Minnie on
// her way to the throne, Tron, Timon and Pumbaa, Jack's toys. They are on the party's team (1), so the rules for enemies
// and field objects (teams 2 and 3) leave them out; if every game ran its own, they would drift apart in place and HP and
// each player would protect another Phil. So the host's game runs these like its enemies. The same goes for the wardrobe
// of Beast's Castle: moved only in the pusher's game, its mission could not end for both.
#pragma once

#include <cstdint>

namespace kh2coop::story_helper {

// Only characters that walk about and fight. The ones that stand still (Pegasus, Pooh's friends, Hayner's gang) are the
// same in every game already, and Donald, Goofy and the world's own party members have their own way (AllyMirror).
constexpr std::uint32_t kHelpers[] = {
    0x1F, 0x20, 0x21, 0x22,  // N_BB050_BTL (Cogsworth), 060, 070 (Lumiere), 080 (the wardrobe)
    0x16A,                // N_HE010_BTL: Hercules
    0x16E,                // N_HE030_BTL_DEF: Phil, to be protected
    0x4BB,                // N_DC010_BTL: Queen Minnie
    0x4DC,                // B_EX110_FRIEND: Axel at our side
    0x551, 0x552,         // N_LK010_BTL, N_LK020_BTL: Timon and Pumbaa
    0x61C,                // N_HB530_BTL: Tron
    0x875, 0x876, 0x877,  // N_NM050/060/070_BTL_TOY: the toys Jack fights with
};

constexpr bool IsHelper(std::uint32_t objectId) {
    for (const std::uint32_t id : kHelpers)
        if (id == objectId) return true;
    return false;
}

// Timon rides Pumbaa: Pumbaa's own script makes him, attaches him and moves him with Pumbaa's motions, in every game
// before Pumbaa is the host's. A copy made for the host's Timon has none of that and would stand inside Pumbaa, so the
// host's Timon is tied to the one who rides already.
constexpr bool RidesItsMaker(std::uint32_t objectId) { return objectId == 0x551; }

// Does the host's game run this body for everybody? Enemies (team 2), field objects (team 3), and the characters above while
// they are on the party's team (KH2COOP_SHARE_HELPERS=0: each game its own, as before).
constexpr bool HostRuns(std::uint32_t team, std::uint32_t objectId, bool helpers) {
    return team == 2 || team == 3 || (team == 1 && helpers && IsHelper(objectId));
}

static_assert(HostRuns(2, 0x300, false) && HostRuns(3, 0x300, false));
static_assert(HostRuns(1, 0x16E, true) && !HostRuns(1, 0x16E, false) && HostRuns(1, 0x22, true));
static_assert(!HostRuns(1, 0x54, true) && !HostRuns(1, 0x5C, true) && !HostRuns(0, 0x4BB, true));  // Sora, Donald, a scene's Minnie

}  // namespace kh2coop::story_helper
