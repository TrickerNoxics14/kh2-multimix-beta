// The rules for the game's two-cell friend table (exe+0x2A239B0, 0x2A239B8: the actors of Donald's and Goofy's places),
// plain arithmetic.
//
// The party member's base constructor (exe+0x3C2DB0) takes the first empty cell and stores its index at actor+0xDD0; with
// both cells taken it writes index 2, which is the float timer at exe+0x2A239C0, and the member constructor (exe+0x1B06E0)
// then never sets the formation index +0xE0C (it stays 0xEFACCAFE: only an actor found in cell 0 or 1 gets it, and the
// per-frame update repairs only those). The follower AI (exe+0x1B41A0) reads it about 2 s later and faults.
#pragma once
#include <cstdint>

namespace kh2coop::friend_table {

constexpr int kCells = 2;
constexpr std::uint32_t kLeavingFlag = 0x10;  // actor +0x9B8: being removed; it still holds its cell

// The two bring-back builders' return addresses (RVAs): after the calls in exe+0x400440 and exe+0x4008B0.
constexpr std::uint32_t kBringBackCallers[2] = {0x400551, 0x40093F};

// Cells holding no actor. A leaving actor still holds its cell until its destructor (exe+0x3C3470) clears it.
constexpr int FreeCells(std::uint64_t cell0, std::uint64_t cell1) { return (cell0 == 0 ? 1 : 0) + (cell1 == 0 ? 1 : 0); }

constexpr bool MayBuild(std::uint64_t cell0, std::uint64_t cell1) { return FreeCells(cell0, cell1) > 0; }

constexpr bool IsBringBackCaller(std::uint32_t callerRva) {
    return callerRva == kBringBackCallers[0] || callerRva == kBringBackCallers[1];
}

// A member the bring-back builds is refused (not built) when no cell is free, and only while a co-op session is active:
// the retry (companion sync's frame update) runs only then. In plain single-player the game's own behaviour stays, so
// nothing can be lost without a retry.
constexpr bool RefuseBuild(std::uint32_t callerRva, std::uint64_t cell0, std::uint64_t cell1, bool sessionActive) {
    return sessionActive && IsBringBackCaller(callerRva) && !MayBuild(cell0, cell1);
}

// The cell index a built member holds (actor +0xDD0) is valid when it names one of the two cells.
constexpr bool IndexValid(std::int32_t index) { return index >= 0 && index < kCells; }

// The companion places: 1 Donald, 2 Goofy, 3 every other friend (a world guest), as the game's place function
// (exe+0x3E31C0) answers. Row 0 of the party table is Sora's.
constexpr int kPlaces = 3;
constexpr std::uint32_t PendingBit(int place) { return place >= 1 && place <= kPlaces ? 1u << (place - 1) : 0u; }

// The place whose member the bring-back was building when the build was refused, from the object id: the party table's
// object ids per row (exe+0x2A252F0 +0x10 + row*2, rows 0..3, row = place). Exactly one row of 1..3 must carry the id;
// the same id in several rows is narrowed by the places in the list the bring-back walks (exe+0x2AE9788) when the call
// is that walk (listWalk), and an id no row carries is the list's single place when the list holds exactly one. Anything
// else answers 0: the caller logs it loudly and marks nothing (no guessing).
constexpr int PlaceOfRefusedBuild(const std::uint16_t* rows, int objectId, const std::uint32_t* listed, int listedCount,
                                  bool listWalk) {
    if (objectId == 0) return 0;
    const auto inList = [&](int place) {
        for (int i = 0; listWalk && i < listedCount; ++i)
            if (static_cast<int>(listed[i]) == place) return true;
        return false;
    };
    int matches = 0, first = 0, listedMatches = 0, listedFirst = 0;
    for (int place = 1; place <= kPlaces; ++place) {
        if (rows[place] != objectId) continue;
        ++matches;
        if (first == 0) first = place;
        if (inList(place)) {
            ++listedMatches;
            if (listedFirst == 0) listedFirst = place;
        }
    }
    if (matches == 1) return first;
    if (matches > 1) return listedMatches == 1 ? listedFirst : 0;
    if (listWalk && listedCount == 1 && listed[0] >= 1 && listed[0] <= static_cast<std::uint32_t>(kPlaces))
        return static_cast<int>(listed[0]);
    return 0;
}

// A refused place is rebuilt again once nothing else will: the place is still without its member, a cell is free,
// nothing holds the place (our own summon / Drive Form / Limit / Mickey, a friend's hold) and the game is ready (our
// player actor exists, no room load, no cutscene).
constexpr bool RetryNow(bool placeEmpty, int freeCells, bool held, bool ready) {
    return placeEmpty && freeCells > 0 && !held && ready;
}

// A place marked pending gets its clocks (since / last try / loud line) unless it already has them, or it is the very
// place the running retry is refused for again (its wait is not extended). A different place newly marked while a
// retry runs is new: it gets its clocks.
constexpr bool InitClocks(bool alreadyPending, bool inRetry, int retryPlace, int place) {
    return !alreadyPending && !(inRetry && place == retryPlace);
}

// A world guest (place 3) is built at most once per refusal: the guest is not always found by the cell scan that
// PlaceHasMember does, and a second build would then duplicate it. Places 1 and 2 (Donald, Goofy) are always found.
constexpr bool RetryAllowed(int place, std::uint32_t attemptsSoFar) { return place != 3 || attemptsSoFar < 1; }

// A log line with a budget: the first `first`, then one per `every`.
constexpr bool ShouldLogBudget(std::uint32_t count, std::uint32_t first, std::uint32_t every) {
    return count < first || (count - first) % every == 0;
}

// A pending place is never dropped (a member would stay missing until the next room change, which clears it): after the
// fast bound it is only tried less often. The interval to wait between two tries, given how long the place has waited.
constexpr std::uint64_t RetryInterval(std::uint64_t waitedFrames, std::uint64_t fastBoundFrames, std::uint64_t fastEvery,
                                      std::uint64_t slowEvery) {
    return waitedFrames >= fastBoundFrames ? slowEvery : fastEvery;
}

// The loud "member still missing" line is logged once, when the fast bound passes.
constexpr bool PastFastBound(std::uint64_t waitedFrames, std::uint64_t fastBoundFrames) {
    return waitedFrames >= fastBoundFrames;
}

}  // namespace kh2coop::friend_table
