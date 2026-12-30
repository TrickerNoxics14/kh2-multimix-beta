// Whom Donald and Goofy go with (ally_leads.cpp): the rule without the game, tested by tools/test_ally_leads_rules.cpp.
//
// Alone in a party of one they follow Sora, as the game has it. With friends every new room draws a player for each of them:
// two different ones, so nobody has both while another walks alone. A Limit with one of them takes that ally along: it stays
// with the player who used it until the next room or the next Limit.
#pragma once
#include <cstdint>

namespace kh2coop::ally_leads {

constexpr int kAllies = 2;

// `players`: the ids that play, `count` of them (at least one). `roll`: any random number.
constexpr void Draw(const int* players, int count, std::uint32_t roll, int (&leads)[kAllies]) {
    const std::uint32_t n = static_cast<std::uint32_t>(count);
    const std::uint32_t first = roll % n;
    leads[0] = players[first];
    leads[1] = players[n > 1 ? (first + 1 + (roll / n) % (n - 1)) % n : first];
}

// `limitOf[k]`: the player whose Limit ally k plays in now, -1 none. True when somebody changed sides.
constexpr bool TakeAlong(const int (&limitOf)[kAllies], int (&leads)[kAllies]) {
    bool changed = false;
    for (int k = 0; k < kAllies; ++k) {
        if (limitOf[k] < 0 || limitOf[k] == leads[k]) continue;
        leads[k] = limitOf[k];
        changed = true;
    }
    return changed;
}

}  // namespace kh2coop::ally_leads
