// Limits lane, stage 0: pure rules for the friend's-Limit mirror (no game access). Tested by tools/test_limit_stage0.cpp.
#pragma once
#include <cstdint>
#include <cstring>

namespace kh2coop::limit_stage0 {

// A "file missing" answer is trusted only windowMs: a Limit file that finishes loading 0.3 s later must not stay
// hidden for the old 5 s. Default 250 ms; KH2COOP_LIMIT_MISS_MS=5000 restores the old behaviour (fewer exe-image scans).
constexpr std::uint64_t kMissRecheckMs = 250;
inline bool MissMemoValid(std::uint64_t nowMs, std::uint64_t memoAtMs, std::uint64_t windowMs) {
    return nowMs >= memoAtMs && nowMs - memoAtMs < windowMs;
}

// An event goes out up to 3 times, spread in wall-clock time (not in frames): 0, 33 ms, 150 ms after the first send.
constexpr int kMaxSends = 3;
inline bool ResendDue(int sends, std::uint64_t msSinceFirstSend) {
    if (sends <= 0) return true;
    if (sends == 1) return msSinceFirstSend >= 33;
    if (sends == 2) return msSinceFirstSend >= 150;
    return false;
}

// Wall-clock cadence: due on the first call (lastMs 0), when the period passed, or when the clock went back.
inline bool CadenceDue(std::uint64_t nowMs, std::uint64_t lastMs, std::uint64_t periodMs) {
    return lastMs == 0 || nowMs < lastMs || nowMs - lastMs >= periodMs;
}

// A move that comes due while our own world stands still (our menu, a minigame's instruction page) can't be played yet. It
// waits only as long as its player is still in it, like the pose The Hunny Pot starts with; anything shorter is over by then.
constexpr bool WaitsForOurWorld(bool worldStands, bool sameRoom, int move, bool ownerMoveIsBorrowed, int ownerMove) {
    return worldStands && sameRoom && ownerMoveIsBorrowed && ownerMove == move;
}

enum class SkipClass : unsigned { Other = 0, NoFile, NoActor, Menu, Room, TooMany, Count };

inline bool Has(const char* text, const char* part) { return std::strstr(text, part) != nullptr; }

// Which counter a "not played" reason belongs to.
inline SkipClass ClassifySkip(const char* why) {
    if (!why) return SkipClass::Other;
    if (Has(why, "no file with the same contents") || Has(why, "only dead copies")) return SkipClass::NoFile;
    if (Has(why, "menu is open")) return SkipClass::Menu;
    if (Has(why, "another room")) return SkipClass::Room;
    if (Has(why, "too many waiting")) return SkipClass::TooMany;
    if (Has(why, "companion") || Has(why, "no copy of their Sora") || Has(why, "no Sora copy in this room") ||
        Has(why, "its source actor"))
        return SkipClass::NoActor;
    return SkipClass::Other;
}

}  // namespace kh2coop::limit_stage0
