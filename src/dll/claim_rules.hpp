// Hit claims (a friend's hit on a host enemy, world_sync.cpp HitClaim): the pure rules, tested by
// tools/test_claim_rules.cpp without the game.
//
// ClaimIsNew is the 64-wide serial window the host keeps per sender (moved here unchanged from world_sync.cpp).
// The room-instance test of a claim is entity_id::ClaimTargetsRoom (entity_id_rules.hpp); the room key itself is compared
// in world_sync.cpp ClaimAcceptable.
#pragma once
#include <cstdint>

namespace kh2coop::claim_rules {

struct IdWindow {
    std::uint32_t highestId = 0;
    std::uint64_t recentBits = 0;  // bit n = serial (highestId - n) was seen
};

// True the first time a serial is seen from a sender. Serial 0 is never valid. A serial 64 or more behind the highest
// is refused (it cannot be told from a repeat). A jump of 64 or more clears the window.
inline bool ClaimIsNew(IdWindow& window, std::uint32_t id) {
    if (id == 0) return false;
    if (id > window.highestId) {
        const std::uint32_t shift = id - window.highestId;
        window.recentBits = shift >= 64 ? 0 : window.recentBits << shift;
        window.recentBits |= 1;
        window.highestId = id;
        return true;
    }
    const std::uint32_t back = window.highestId - id;
    if (back >= 64 || (window.recentBits & (1ull << back))) return false;
    window.recentBits |= 1ull << back;
    return true;
}

// A friend that has not bound to a host world yet (its view instance is 0xFFFF) has nothing to name: no claim.
inline bool MaySendClaim(std::uint16_t hostViewInstance) { return hostViewInstance != 0xFFFF; }

// The numbers of a claim a friend sent. dmg 1..kMaxClaimDamage (an enemy's HP never nears it; the cap keeps a forged
// value from overflowing later sums). reaction is the hit record's reaction byte (+0x26): 0..255; our own senders pass
// the game's 0/1 flag. statIdx 0 = HP, 1..partSlots = a boss part.
constexpr std::int32_t kMaxClaimDamage = 10000000;
inline bool ClaimNumbersOk(std::int32_t dmg, std::int32_t reaction, std::int32_t statIdx, std::int32_t partSlots,
                           bool countsWithoutDamage = false) {
    // reaction: the apply-stat call's flag (usually 0/1; a char flag may be negative): the loose range packet_checks.hpp
    // uses for the same value, so no real claim is dropped
    return (dmg > 0 || (dmg == 0 && countsWithoutDamage)) && dmg <= kMaxClaimDamage && reaction >= -128 && reaction <= 0xFFFF && statIdx >= 0 && statIdx <= partSlots;
}

}  // namespace kh2coop::claim_rules
