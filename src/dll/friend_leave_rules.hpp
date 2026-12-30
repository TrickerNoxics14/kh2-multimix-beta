// The rules for sending a companion away (companion sync, limit sync) and for the game's rebuild list. Plain
// arithmetic.
//
// The game's leave (exe+0x400990) finds its target BY OBJECT ID: the first non-null cell of the two-cell friend table
// (exe+0x2A239B0) whose object id equals the one of the member it was given (exe+0x3C3280; the member argument is only
// used for its id), flags that cell as leaving, and then ALWAYS appends the member's place to the rebuild list
// (exe+0x2AE9788, 2 dwords, its count dword right behind it) with no bound. With two cells holding the same object (an old
// Donald still leaving in cell 0 and a freshly built one in cell 1) the call flags cell 0 again and never cell 1; a loop
// that sends the member away "until it left" calls it every frame and the count walks 1 dword per frame through the game's
// globals: dword 768 is the prize manager pointer, dword 1094 is the table holder the member build reads (crash at
// exe+0x41E910).
#pragma once
#include <cstdint>

namespace kh2coop::friend_leave {

constexpr int kRebuildCap = 2;  // the list holds at most Donald and Goofy
constexpr int kPlaces = 3;      // place numbers: 0 Sora, 1 Donald, 2 Goofy, 3 a world guest are the only valid entries

// What the game's own leave would do with this member.
enum class LeaveTarget {
    NotInTable,        // the member stands in neither cell (or is null): the game's lookup answers for somebody else
    GameFlagsIt,       // the member is the first cell holding its object: the game flags exactly this actor
    GameFlagsAnother,  // an earlier cell holds the same object: the game flags that one, never this actor
};

// cell0 / cell1 = the actors in the friend table (0 = empty), obj0 / obj1 = their object ids, member = the actor to send away.
constexpr LeaveTarget TargetOfLeave(std::uint64_t cell0, std::uint64_t cell1, std::uint32_t obj0, std::uint32_t obj1,
                                    std::uint64_t member) {
    if (member == 0) return LeaveTarget::NotInTable;
    if (member == cell0) return LeaveTarget::GameFlagsIt;  // cell 0 is searched first
    if (member == cell1) {
        return cell0 != 0 && obj0 == obj1 ? LeaveTarget::GameFlagsAnother : LeaveTarget::GameFlagsIt;
    }
    return LeaveTarget::NotInTable;
}

enum class SendAwayAction {
    Skip,          // nothing to do (not held, already leaving, not a table member)
    Leave,         // the game's leave flags this actor
    LeaveSwapped,  // the game's lookup would pick another cell: swap the two cells around the game's call
    AlreadySent,   // this very actor was sent away once in this hold and still stays: the flag did not take, never call again
};

// One member in one frame of the send-away loop. stays = in the actor list and not leaving, placeHeld = another player
// holds its place, sentThisHold = this exact actor already got the call in this hold.
constexpr SendAwayAction DecideSendAway(bool stays, bool placeHeld, LeaveTarget target, bool sentThisHold) {
    if (!stays || !placeHeld || target == LeaveTarget::NotInTable) return SendAwayAction::Skip;
    if (sentThisHold) return SendAwayAction::AlreadySent;
    return target == LeaveTarget::GameFlagsAnother ? SendAwayAction::LeaveSwapped : SendAwayAction::Leave;
}

// rr/small-fixes (3): the memo of the actor we sent away is an ADDRESS; a room change rebuilds the party and the new actor can
// stand where the old one did. It is the same actor only when its handle (+8) is the same too.
constexpr bool SentThisHold(std::uint64_t sentActor, std::uint32_t sentHandle, std::uint64_t actor, std::uint32_t handle) {
    return sentActor != 0 && sentActor == actor && sentHandle == handle;
}

// After a game call that may have flagged another actor: does this member still need the exact-actor call? It does when
// the member stays (in the actor list, no leaving flag) although the game call returned.
constexpr bool NeedsExactLeave(bool memberInTable, bool memberStays) { return memberInTable && memberStays; }

constexpr std::uint32_t kMickeyGoneSilentMs = 10000;  // as long as the party link takes to free a quiet friend's place

// The player whose Mickey we wait for (winnerTag = id + 1) is gone: no message of his will ever lift our lock. His game is
// a new one, he is silent, or he is out of the party. A two-player link's mask never drops him, hence the first two. A mask
// of 0 is "party not known", not "everyone left".
constexpr bool MickeyPlayerGone(bool theirMickeyOut, unsigned winnerTag, unsigned partyMask, bool newGame,
                                std::uint32_t silentMs) {
    if (!theirMickeyOut || winnerTag == 0) return false;
    if (newGame || silentMs >= kMickeyGoneSilentMs) return true;
    return partyMask != 0 && !((partyMask >> (winnerTag - 1u)) & 1u);
}

// ---- The rebuild list ---------------------------------------------------------------------------------------

struct List {
    std::uint32_t entry[kRebuildCap];
    int count;
};

constexpr bool ValidPlace(std::uint32_t place) { return place <= static_cast<std::uint32_t>(kPlaces); }

// The list as the game's memory holds it, made sane: a count outside 0..cap (a walk) keeps only the two real slots, entries that
// are no place number are dropped, every place once. `corrupt` is set when the raw count was outside 0..cap.
inline List Sanitize(const std::uint32_t* raw, int rawCount, bool* corrupt) {
    List out = {};
    const bool bad = rawCount < 0 || rawCount > kRebuildCap;
    if (corrupt) *corrupt = bad;
    int n = rawCount < 0 ? 0 : rawCount > kRebuildCap ? kRebuildCap : rawCount;
    for (int i = 0; i < n; ++i) {
        const std::uint32_t place = raw[i];
        if (!ValidPlace(place)) continue;
        bool seen = false;
        for (int k = 0; k < out.count; ++k) seen = seen || out.entry[k] == place;
        if (seen) continue;
        out.entry[out.count++] = place;
    }
    return out;
}

// The junk the walk left in the two live globals (0x100000001 = two consecutive dwords of value 1).
constexpr bool IsWalkJunk(std::uint64_t value) { return value == 0x100000001ull || value == 0x200000001ull; }

}  // namespace kh2coop::friend_leave
