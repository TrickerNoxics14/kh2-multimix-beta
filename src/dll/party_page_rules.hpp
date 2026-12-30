#pragma once
// Who is in the party, whether there is a place for one more and when the host may invite (coop_menu.cpp, party_menu.cpp).
// Plain code with no game memory (tools/test_party_page.cpp).
#include "session_cap_rules.hpp"

namespace kh2coop::party_page {

// Who is in, a bit per player id. A two-player link keeps no mask of its own: the other one counts while heard from.
constexpr unsigned kGoneMs = 10000;
constexpr unsigned MemberMask(bool onlineParty, unsigned partyMask, unsigned me, unsigned peerAgeMs) {
    if (onlineParty) return partyMask | (1u << me);
    return (1u << me) | (peerAgeMs < kGoneMs ? 1u << (me ^ 1u) : 0u);
}

// Is there a place for one more, and if not, what helps. `kept`: places held for players who dropped (place_rules.hpp).
enum class Room { kOpen, kFull, kFullHostMore, kKept };
constexpr Room RoomFor(unsigned hosted, unsigned present, unsigned kept, unsigned buildCap) {
    if (present + kept < hosted) return Room::kOpen;
    if (present < hosted) return Room::kKept;
    return hosted < buildCap ? Room::kFullHostMore : Room::kFull;
}

// Invite a Friend is the host's, over Steam (a network party is found in the friend's own list).
constexpr bool InviteOffered(bool isHost, bool overSteam, bool alone) { return isHost && overSteam && !alone; }

}  // namespace kh2coop::party_page
