// Who is in the game. A player who quit to the title still sends poses, but in no world. A game started again and
// waiting to join says hello, so it keeps its place in the party, but sends no pose at all. Neither counts in a party
// wipe or in Enemy HP. Pure, for tools/test_party_presence.cpp.
#pragma once

#include <cstdint>

namespace kh2coop::presence {

constexpr bool InGame(std::uint8_t poseWorld) { return poseWorld != 0xFF; }

// No pose for this long from a player still in the party: not in the game. The party drops a game that sends nothing
// at all for as long, so this one is only saying hello.
constexpr unsigned kAwayMs = 10000;

struct Mate {
    bool inParty;            // another player with a place in the party
    bool hasPose;            // heard from just now
    std::uint8_t poseWorld;
    bool downHere;           // down or dead, in our room
    bool away = false;       // no pose for kAwayMs
};

// True when at least one other player is in the game and every one of them is down or dead in our room. A player with
// no pose just now may be standing, unless away.
// A teammate at 0 HP is lost, unless it is getting up: Peter Pan's Tinker Bell lets its summoner die and brings them back.
constexpr bool IsDown(bool downed, int hp, bool gettingUp) { return downed || (hp <= 0 && !gettingUp); }

constexpr bool AllMatesDown(const Mate* mates, unsigned count) {
    unsigned down = 0;
    for (unsigned i = 0; i < count; ++i) {
        const Mate& m = mates[i];
        if (!m.inParty) continue;
        if (m.hasPose ? !InGame(m.poseWorld) : m.away) continue;
        if (!m.hasPose) return false;
        if (!m.downHere) return false;
        ++down;
    }
    return down > 0;
}

}  // namespace kh2coop::presence
