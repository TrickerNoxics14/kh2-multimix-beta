#pragma once
// Before our own drop(5000) (Drive start, Limit-resource reload, a summon stand-in's area) the copies' form looks are
// released (as ReleaseForShuffle does: the copy goes plain, never a stale pointer into a file the layout moves) and asked
// again after the layout. Pure rules, no game access.

#include <cstdint>

namespace kh2coop::drop_release {

// Who called the game's drop (the return address of the drop hook), by exe RVA. hangrepro5's host log: exe+0x3E772E 9x and
// exe+0x40D108 5x; exe+0x3DE715 is the summon start's (limit_sync.cpp).
enum class Caller : unsigned { Unknown = 0, LimitReload = 1, DriveTask = 2, SummonStart = 3, Mod = 4 };

constexpr std::uint64_t kLimitReloadRet = 0x3E772E;
constexpr std::uint64_t kDriveTaskRet = 0x40D108;
constexpr std::uint64_t kSummonStartRet = 0x3DE715;

constexpr Caller ClassifyCaller(std::uint64_t ret, std::uint64_t exeBase, std::uint64_t exeSize) {
    if (ret < exeBase || ret - exeBase >= exeSize) return Caller::Mod;  // our own DLL (FormLookFreeLimitAreaForStandIn)
    switch (ret - exeBase) {
        case kLimitReloadRet: return Caller::LimitReload;
        case kDriveTaskRet: return Caller::DriveTask;
        case kSummonStartRet: return Caller::SummonStart;
        default: return Caller::Unknown;
    }
}

// Whether the drop's caller can be held back while the copies leave their looks: the Drive task and the Limit reload are
// called again every frame / yield, ours can simply wait. The summon start's (the game's own call chain) cannot.
constexpr bool CallerCanWait(Caller c) { return c == Caller::LimitReload || c == Caller::DriveTask || c == Caller::Mod; }

inline const char* CallerName(Caller c) {
    switch (c) {
        case Caller::LimitReload: return "the Limit-resource reload";
        case Caller::DriveTask: return "the Drive task";
        case Caller::SummonStart: return "a summon's start";
        case Caller::Mod: return "our own drop";
        default: return "an unknown caller";
    }
}

// Release the looks first (or go on waiting for a release that is under way). `from` = the drop's group (>= 5000 = the Drive /
// Limit area and above).
constexpr bool ReleaseBeforeDrop(bool switchOn, int from, bool copyWearsLook, bool releaseUnderWay) {
    return switchOn && from >= 5000 && (copyWearsLook || releaseUnderWay);
}

// The plain-look gap: from the release (tick ms; 0 = none noted) to the look shown again.
constexpr std::uint64_t PlainGapMs(std::uint64_t releasedAt, std::uint64_t shownAt) {
    return releasedAt == 0 || shownAt < releasedAt ? 0 : shownAt - releasedAt;
}
constexpr bool GapIsLong(std::uint64_t gapMs) { return gapMs > 10000; }

// When the copy's look is asked for again after a release for a shuffle. The game's own drop(5000) runs 0 ms (Limit
// reload) or about 500 ms (our Drive) after our release wait ends; once it has run and the layout settled the look can
// come back: drop + settle (400 ms, restarted by every later drop), never below kReaskSettleFloorMs (our own body swap
// comes 115-218 ms after the drop). No drop seen = 1500 ms (kReaskLegacyHoldMs).
constexpr std::uint64_t kReaskLegacyHoldMs = 1500;
constexpr std::uint64_t kReaskSettleDefaultMs = 400;
constexpr std::uint64_t kReaskSettleFloorMs = 300;

// The time the re-ask is due. waitEnd = our release wait ended (tick ms), lastDropAt = the game's latest drop after it (0 none).
constexpr std::uint64_t ReaskAt(std::uint64_t waitEnd, std::uint64_t lastDropAt, std::uint64_t settleMs) {
    if (settleMs >= kReaskLegacyHoldMs || lastDropAt == 0 || lastDropAt < waitEnd) return waitEnd + kReaskLegacyHoldMs;
    return lastDropAt + (settleMs < kReaskSettleFloorMs ? kReaskSettleFloorMs : settleMs);
}

}  // namespace kh2coop::drop_release
