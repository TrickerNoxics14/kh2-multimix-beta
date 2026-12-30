// Sender-trust rules (pure, no game calls; tested by tools/test_sender_rules.cpp).
//
// The link binds every envelope's sender to the real transport (avatar_link.cpp OnlineReceive / UnwrapPartyDatagram):
// NetLinkReceivePlayerId() is who really sent the packet being handled. A "from" / "sender" field INSIDE a payload is only
// what that sender claims, so a handler must compare it with the envelope sender, and a host-only message (an equipment
// edit, a skip, a cutscene page, a Retry / Quit pick, the World Map pad) must come from player 0. Between two friends
// only the kinds in avatar_link.cpp GuestMayRelay get through, but the host takes every kind from every friend, and two
// friends relay gear / Session messages to each other, so a forged id would otherwise act as another player.
#pragma once
#include <cmath>
#include <cstdint>

namespace kh2coop::sender_rules {

constexpr unsigned kMaxPlayers = 6;  // party_link.hpp kPartyPlayerCount
constexpr unsigned kHostId = 0;

// A message only the host may send (equipment edits, skip notices, dialogue pages, result picks, the map pad).
inline bool FromHost(unsigned sender) { return sender == kHostId; }

// A real friend of this party: not the host, not us, inside the party.
inline bool KnownFriend(unsigned sender, unsigned self, unsigned count) {
    return sender != kHostId && sender != self && sender < count && sender < kMaxPlayers;
}

// A message that carries its own player id ("from") and that every player may send: the id must be the envelope's sender
// (a player speaks only as itself), a player of this party, and not us.
inline bool ClaimsOwnId(unsigned sender, unsigned claimedFrom, unsigned self) {
    return claimedFrom == sender && claimedFrom < kMaxPlayers && claimedFrom != self;
}

// An equipment edit: the host's, for us.
inline bool EditAccepted(unsigned sender, unsigned claimedFrom, unsigned claimedTo, unsigned self, bool weAreHost) {
    return !weAreHost && FromHost(sender) && claimedFrom == sender && claimedTo == self;
}

// The Gummi mission heartbeat ("the other game is in a mission, silent on purpose") only counts from the peer whose silence
// the link watch judges: a friend hears the host; the host (which judges its freshest friend) hears any friend of the
// party. Friend B's heartbeat, relayed to friend A, must not hide that the host is lost.
inline bool HeartbeatCounts(bool weAreHost, unsigned sender, unsigned self, unsigned count) {
    return weAreHost ? KnownFriend(sender, self, count) : FromHost(sender);
}

// A contribution to a team minigame, friend to host: one friend's repeated datagrams count once per serial, keyed by the
// envelope sender (a payload id is the sender's own pick: two friends could share one, or claim 0 = "unused slot").
inline bool ContribSenderOk(unsigned sender, unsigned count) {
    return sender != kHostId && sender < count && sender < kMaxPlayers;
}

constexpr std::int32_t kMaxCountDelta = 100000;  // a minigame's count never moves by more per call
constexpr float kMaxGaugeDelta = 100000.0f;

inline std::int32_t ClampCountDelta(std::int32_t delta) {
    return delta > kMaxCountDelta ? kMaxCountDelta : delta < -kMaxCountDelta ? -kMaxCountDelta : delta;
}

// before + delta without wrapping around (a clamped delta added to a counter near the limit).
inline std::int32_t AddCount(std::int32_t before, std::int32_t delta) {
    const long long sum = static_cast<long long>(before) + delta;
    return sum > INT32_MAX ? INT32_MAX : sum < INT32_MIN ? INT32_MIN : static_cast<std::int32_t>(sum);
}

inline bool GaugeDeltaOk(float delta) { return std::isfinite(delta) && std::fabs(delta) <= kMaxGaugeDelta; }

// A Party-screen entry (world party entry u8[4]: player, two members in the field, the bench; the low 5 bits are the
// character, 0x12 = none). Bytes written into the live entry must name a character the game has, or the empty value.
constexpr std::uint8_t kEmptyMember = 0x12;
inline bool LineupEntryOk(const std::uint8_t* entry) {
    for (int i = 0; i < 4; ++i)
        if ((entry[i] & 0x1F) > kEmptyMember) return false;
    return true;
}

// Who may send a lineup entry: the host's stream comes from player 0 to a friend; a friend's request comes from a friend
// of the party to the host.
inline bool LineupSenderOk(bool request, unsigned sender, unsigned self, unsigned count) {
    return request ? KnownFriend(sender, self, count) : FromHost(sender);
}

// The two in the field and the one on the bench, each in its place (entry[0] is the player).
inline bool LineupSameMembers(const std::uint8_t* a, const std::uint8_t* b) {
    for (int i = 1; i < 4; ++i)
        if ((a[i] & 0x1F) != (b[i] & 0x1F)) return false;
    return true;
}

// A friend's Party screen choice that the host has not taken yet; `now` is the host's entry. It waits as long as that
// entry is what it was at the asking (the host may be in a menu or a cutscene), so a later change of the host's wins.
enum class LineupAsk { Waiting, Done, Dropped };
inline LineupAsk LineupAskState(const std::uint8_t* now, const std::uint8_t* base, const std::uint8_t* asked,
                                std::uint64_t ageMs, std::uint64_t limitMs) {
    if (LineupSameMembers(now, asked)) return LineupAsk::Done;
    return !LineupSameMembers(now, base) || ageMs > limitMs ? LineupAsk::Dropped : LineupAsk::Waiting;
}

}  // namespace kh2coop::sender_rules
