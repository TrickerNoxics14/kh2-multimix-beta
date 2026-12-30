#pragma once
// Who may take which place in a party (pure; tools/test_place_rules.cpp tests it). A player who falls silent without
// saying goodbye keeps the place for kHoldMs; Leave the Party and the host's own leave give it up at once. A player's
// own place (Steam ID, or address on a network) is theirs again; a newcomer gets a never-used one, else an expired one.
#include <cstdint>

namespace kh2coop::places {

constexpr std::uint64_t kGoneMs = 10000;            // quiet this long: the player is not in the game
constexpr std::uint64_t kHoldMs = 5 * 60 * 1000;    // and then the place is kept this long

enum class Place : std::uint8_t { Unused, Live, Held, Expired };

constexpr Place AfterQuiet(std::uint64_t quietMs) {
    return quietMs <= kGoneMs ? Place::Live : quietMs <= kGoneMs + kHoldMs ? Place::Held : Place::Expired;
}

// bound: the place has had a player (not given up). heardMs 0: bound, but left or never heard.
constexpr Place Of(bool bound, std::uint64_t heardMs, std::uint64_t nowMs) {
    return !bound ? Place::Unused : heardMs == 0 ? Place::Expired : AfterQuiet(nowMs - heardMs);
}

// Only a member's place is kept: one that sent a packet of this build. Anyone else who falls silent holds none.
constexpr Place ForMember(Place p, bool member) { return p == Place::Held && !member ? Place::Expired : p; }

// A friend told "full" on the two-player link sends no welcome back: the host's poses or party state mean it is in.
constexpr bool HostDataEndsRefusal(bool partyLink, bool hosting) { return !partyLink && !hosting; }

// Counts toward the party size and the list's free places.
constexpr bool Taken(Place p) { return p == Place::Live || p == Place::Held; }

constexpr unsigned CountTaken(const Place* place, unsigned first, unsigned count) {
    unsigned n = 0;
    for (unsigned i = first; i < count; ++i) n += Taken(place[i]) ? 1u : 0u;
    return n;
}

// The place for a player: `own` (the one it had, -1 none), else the one it asks for if never used (0: none), else the
// first never used one, else the first expired one; -1: none. A held place only ever goes to its own player.
constexpr int Pick(const Place* place, unsigned first, unsigned count, int own, unsigned wish) {
    if (own >= 0) return own;
    if (wish >= first && wish > 0 && wish < count && place[wish] == Place::Unused) return static_cast<int>(wish);
    for (unsigned i = first; i < count; ++i)
        if (place[i] == Place::Unused) return static_cast<int>(i);
    for (unsigned i = first; i < count; ++i)
        if (place[i] == Place::Expired) return static_cast<int>(i);
    return -1;
}

// A two-player network link: may a datagram from this sender be applied? A host (its partner's address came from a
// packet) keeps the partner's place from any other machine while it is taken. The lock (on, except for testing) also keeps
// another game on the partner's machine out until the partner has been quiet for `lockQuietMs`, and never changes a
// friend's host.
constexpr bool TwoPlayerSourceAllowed(bool hosting, bool partnerKnown, bool fromPartner, bool sameMachine,
                                      std::uint64_t quietMs, bool lock, std::uint64_t lockQuietMs) {
    if (!partnerKnown || fromPartner) return true;
    if (!hosting) return !lock;
    if (!sameMachine && Taken(AfterQuiet(quietMs))) return false;
    return !lock || quietMs >= lockQuietMs;
}

}  // namespace kh2coop::places
