// The pure rules of the Drive Form look's outcome log and re-ask. No game access.
#pragma once
#include <cstdint>

namespace kh2coop {

// What became of a look the copy was asked to wear (one log line each, with running totals).
enum class LookOutcome : int { Shown = 0, RoomRefused, FilesTimedOut, NoEntry, SwapFailed, BladeGivenUp, GateEnded, Count };

inline const char* LookOutcomeName(LookOutcome o) {
    switch (o) {
        case LookOutcome::Shown: return "shown";
        case LookOutcome::RoomRefused: return "room-refused";
        case LookOutcome::FilesTimedOut: return "files-timed-out";
        case LookOutcome::NoEntry: return "no-entry";
        case LookOutcome::SwapFailed: return "swap-failed";
        case LookOutcome::BladeGivenUp: return "blade-given-up";
        case LookOutcome::GateEnded: return "gate-ended";  // the peer's Drive ended while our own Limit held the ask
        default: return "?";
    }
}

struct LookTotals {
    unsigned n[static_cast<int>(LookOutcome::Count)] = {};
};
inline void NoteLookOutcome(LookTotals& t, LookOutcome o) { ++t.n[static_cast<int>(o)]; }

// Measured size in KB of one Drive Form's files; `dual` = a dual-wield Roxas's files. 0 = unknown (form 6, Anti, is not
// measured). Logging only: the room rule uses its flat 2560 KB.
inline int MeasuredFormKb(int form, bool dual) {
    switch (form) {
        case 1: return 2224;
        case 2: return 2282;
        case 3: return dual ? 2462 : 2346;
        case 4: return 2692;
        case 5: return dual ? 3666 : 3048;
        default: return 0;
    }
}

// Re-ask after a failure that left the copy on its base look (no object entry, files timed out, swap failed): back-off
// 1 s, 2 s, 4 s, at most 3 tries per form change.
constexpr int kReaskMaxTries = 3;
constexpr std::uint64_t kReaskBackoffMs[kReaskMaxTries] = {1000, 2000, 4000};

enum class ReaskVerdict : int { Armed, NotOnBase, GaveUp, GaveUpQuiet };

struct LookReask {
    std::uint32_t form = 0;   // the look the state belongs to
    int tries = 0;            // re-asks armed for it
    bool armed = false;
    bool gaveUp = false;      // the give-up was logged
    std::uint64_t dueAt = 0;
};

// A failure for look `form`. `onBase`: the copy is back on its base look. GaveUp is returned once (to log it), then
// GaveUpQuiet.
inline ReaskVerdict ReaskNoteFailure(LookReask& r, std::uint32_t form, bool onBase, std::uint64_t now) {
    if (r.form != form) r = LookReask{};
    r.form = form;
    r.armed = false;
    if (!onBase) return ReaskVerdict::NotOnBase;
    if (r.tries >= kReaskMaxTries) {
        if (r.gaveUp) return ReaskVerdict::GaveUpQuiet;
        r.gaveUp = true;
        return ReaskVerdict::GaveUp;
    }
    r.dueAt = now + kReaskBackoffMs[r.tries++];
    r.armed = true;
    return ReaskVerdict::Armed;
}

// True once (and disarms) when a re-ask for `form` is due.
inline bool ReaskTake(LookReask& r, std::uint32_t form, std::uint64_t now) {
    if (!r.armed || r.form != form || now < r.dueAt) return false;
    r.armed = false;
    return true;
}

// The look was shown: the next failure starts over.
inline void ReaskShown(LookReask& r) { r = LookReask{}; }

}  // namespace kh2coop
