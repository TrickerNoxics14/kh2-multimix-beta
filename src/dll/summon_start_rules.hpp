// Rules for a summon whose start task waits on a friend cell that never frees. Plain arithmetic, no game access.
//
// The game's summon start task (exe+0x3DE610) loops while exe+0x3C33A0 says "a friend-table cell holds an actor" before it
// builds the summon actor. A friend told to leave stays in its cell until the per-actor update (exe+0x3BFD30) deletes it
// (fade at +0xA08 == 0 and +0x9B8 bit 0x10). A friend can stay LEAVING with fade 0 for 90 s, and the summon then has
// state 2 and no actor. Which gate holds the actor is not proven (the probe in companion_sync logs the candidates);
// these rules only name the stall and refuse to pile a second copy of the stuck friend on it.
#pragma once
#include <cstdint>

namespace kh2coop::summon_start {

constexpr std::uint32_t kLeavingFlag = 0x10;       // actor +0x9B8 bit
constexpr std::uint64_t kStuckMs = 1500;           // LEAVING with a finished fade for this long: stuck, not leaving
constexpr std::uint64_t kProbeFirstMs = 2000;      // the stalled start is reported when it is this old
constexpr std::uint64_t kProbeEveryMs = 5000;
constexpr unsigned kProbeMax = 12;

// What one friend-table cell looks like. fadeBits = the raw float word at actor +0xA08 (0 = the fade finished);
// leavingForMs = how long the cell has been seen LEAVING with fade 0 (0 when not).
struct CellView {
    bool present;
    std::uint32_t object;
    std::uint32_t flags;
    std::uint32_t fadeBits;
    std::uint64_t leavingForMs;
};

constexpr bool CellStuckLeaving(const CellView& c) {
    return c.present && (c.flags & kLeavingFlag) != 0 && c.fadeBits == 0 && c.leavingForMs >= kStuckMs;
}

enum class StartVerdict { NotAStart, Wait, StallFriend, CancelOwed };

// state = summon state (exe+0x2A24EDC); slot0Empty = no summon actor; taskAlive = exe+0x2A24EF8 non-null.
// State 3 (dismissed) with the start task still alive and no actor: the task was never cancelled (CancelOwed).
constexpr StartVerdict ClassifyStart(std::uint32_t state, bool slot0Empty, bool taskAlive, const CellView& c0, const CellView& c1) {
    if (!slot0Empty || !taskAlive) return StartVerdict::NotAStart;
    if (state == 3) return StartVerdict::CancelOwed;
    if (state != 2) return StartVerdict::NotAStart;
    return (CellStuckLeaving(c0) || CellStuckLeaving(c1)) ? StartVerdict::StallFriend : StartVerdict::Wait;
}

// The bring-back must not build a second copy of an object that stands stuck LEAVING in a cell (the DUPLICATE flood).
constexpr bool RefuseDuplicateBuild(std::uint32_t buildObject, const CellView& c0, const CellView& c1, bool sessionActive, bool enabled) {
    if (!enabled || !sessionActive) return false;
    return (CellStuckLeaving(c0) && c0.object == buildObject) || (CellStuckLeaving(c1) && c1.object == buildObject);
}

// The debug summon pick (a real player's menu has no such check): refused while a cell stands stuck LEAVING or an
// earlier start task is alive.
constexpr bool DebugSummonRefused(const CellView& c0, const CellView& c1, bool startTaskAlive) {
    return startTaskAlive || CellStuckLeaving(c0) || CellStuckLeaving(c1);
}

// Report the stalled start: first at kProbeFirstMs, then every kProbeEveryMs, at most kProbeMax.
constexpr bool ProbeDue(std::uint64_t stallMs, std::uint64_t msSinceLast, unsigned reports) {
    if (reports >= kProbeMax) return false;
    if (reports == 0) return stallMs >= kProbeFirstMs;
    return msSinceLast >= kProbeEveryMs;
}

}  // namespace kh2coop::summon_start
