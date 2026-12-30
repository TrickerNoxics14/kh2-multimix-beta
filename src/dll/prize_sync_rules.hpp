// The rules for the game's drop entry points on the friend (pure, no game;
// tested by tools/test_prize_sync.cpp).
//
// The host's script calls that make prizes are replayed on the friend through four game functions:
//     exe+0x3DC170 (place, id)      table 6 / 1          exe+0x3DC3D0 (place, id, n)  table 1 / 342
//     exe+0x42A980 (place, n)       table 1 / 279        exe+0x42AD40 (place, n)      table 1 / 363
// The friend's own copy of a host-killed enemy also dies through the game's native death, which may call the same
// functions (a second set of drops on top of the replay). KH2COOP_DROP_FRIEND_SKIP=1 (default off) skips the friend's
// native calls while the replay keeps working.
#pragma once
#include <cstdint>

namespace kh2coop::prize_sync {

enum class Entry : std::uint8_t { DropById, DropTr, DropCount, DropXaldin, kCount };
enum class Kind : std::uint8_t { Native, Replayed, Skipped, kCount };

struct SkipInputs {
    bool switchOn = false;     // KH2COOP_DROP_FRIEND_SKIP=1
    bool friendRole = false;   // this game is a friend (not the host)
    bool hostHeard = false;    // a packet of the host's enemy mirror arrived recently (we are in a mirrored room)
    bool missionHere = false;  // a mission or team minigame is live (Struggle orbs, Phil's pots): left alone
    bool replaying = false;    // the call comes from the host's replayed script call
};

// A friend's native drop call is skipped only when everything holds; the host never skips.
constexpr bool ShouldSkip(const SkipInputs& in) {
    return in.switchOn && in.friendRole && in.hostHeard && !in.missionHere && !in.replaying;
}

// What a call counts as. The replay wins: a replayed call is never counted as skipped.
constexpr Kind KindOf(bool replaying, bool skipped) {
    return replaying ? Kind::Replayed : skipped ? Kind::Skipped : Kind::Native;
}

struct Counters {
    std::uint32_t n[static_cast<int>(Entry::kCount)][static_cast<int>(Kind::kCount)];
    void Add(Entry e, Kind k) { ++n[static_cast<int>(e)][static_cast<int>(k)]; }
    std::uint32_t Total(Kind k) const {
        std::uint32_t t = 0;
        for (int e = 0; e < static_cast<int>(Entry::kCount); ++e) t += n[e][static_cast<int>(k)];
        return t;
    }
    std::uint32_t All() const { return Total(Kind::Native) + Total(Kind::Replayed) + Total(Kind::Skipped); }
};

// A summary line at most every 20 s, and only when something changed.
constexpr bool ShouldLogSummary(std::uint64_t lastMs, std::uint64_t nowMs, bool changed) {
    return changed && (lastMs == 0 || nowMs < lastMs || nowMs - lastMs >= 20000);
}

// The host's mirror packets are fresh: the last one arrived (GetTickCount64 ms, 0 = never) at most 3 s ago.
constexpr bool HostHeard(std::uint64_t nowMs, std::uint64_t lastPacketMs) {
    return lastPacketMs != 0 && nowMs >= lastPacketMs && nowMs - lastPacketMs <= 3000;
}

}  // namespace kh2coop::prize_sync
