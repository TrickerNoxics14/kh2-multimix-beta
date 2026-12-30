// Hit storm after a Limit: the pure rules, no game access.
//
// The game's player protection check (exe+0x3D65A0) reads +0x126 bit 0, which is set only when the Limit object is built
// (exe+0x3D809B for the user, 0x3D8121 for partners) and cleared only by the Limit end handler exe+0x3D8240, reached
// through a vtable when the object is destroyed. The object can outlive its end flag by minutes, and the bit stays set:
// every hit on the player is voided, the player is never staggered, and the boss locked on the copy keeps hitting it
// many times a second.
//
// The fix: once the end flag has been up for more than kStuckMs and the object is still alive, clear the user's +0x126 bit 0
// exactly as exe+0x3D8240 does (and dword [user+0x124], 0xFFFEFFFF). Nothing sets the bit again, so it cannot loop. The
// object is never freed.
// Only the LOG lines of a storm are rate limited, never the hit packets.
#pragma once
#include <cstdint>

namespace kh2coop::hit_storm {

constexpr std::uint64_t kStuckMs = 1500;           // the end handler normally clears the bit within 0.5 s of the end flag
constexpr std::uint32_t kProtectDwordMask = 0x10000u;  // +0x124 bit 16 = +0x126 bit 0

// The user's protection dword after the end handler's `and dword [user+0x124], 0xFFFEFFFF`.
inline std::uint32_t ClearedProtect(std::uint32_t dword124) { return dword124 & ~kProtectDwordMask; }

enum class StuckAct : unsigned { None = 0, Clear };

struct StuckTracker {
    std::uintptr_t object = 0;
    std::uint64_t since = 0;  // when this object's end flag was first seen (0 = not seen)
    bool done = false;        // this episode was handled (cleared, or there was nothing to clear)
};

// Called every frame with the game's Limit object (0 = none), whether its end flag is up, and whether the user's +0x126 bit 0 is set.
// Returns Clear once per object, when the end flag has been up for more than kStuckMs and the bit is still set.
inline StuckAct StuckNote(StuckTracker& t, std::uintptr_t object, bool endFlagUp, bool bitSet, std::uint64_t nowMs,
                          std::uint64_t limitMs = kStuckMs) {
    if (object == 0 || !endFlagUp) {
        t.object = object;
        t.since = 0;
        t.done = false;
        return StuckAct::None;
    }
    if (object != t.object) {
        t.object = object;
        t.since = nowMs;
        t.done = false;
    } else if (t.since == 0) {
        t.since = nowMs;
    }
    if (t.done) return StuckAct::None;
    if (!bitSet) {
        t.done = true;  // nothing sets the bit after the object is built: with it clear there is nothing to unstick
        return StuckAct::None;
    }
    if (nowMs <= t.since || nowMs - t.since <= limitMs) return StuckAct::None;
    t.done = true;
    return StuckAct::Clear;
}

// A log line limit: `perWindow` lines per one-second window pass, the rest are only counted. The first line of the next window gets the
// count of the lines lost before (written to `lostBefore`), so one summary line says what was left out. perWindow 0 = no limit.
struct LogGate {
    std::uint64_t windowStart = 0;
    unsigned passed = 0;
    unsigned lost = 0;
};
inline bool LogGateNote(LogGate& g, std::uint64_t nowMs, unsigned perWindow, unsigned& lostBefore) {
    lostBefore = 0;
    if (perWindow == 0) return true;
    if (g.windowStart == 0 || nowMs >= g.windowStart + 1000) {
        lostBefore = g.lost;
        g.windowStart = nowMs;
        g.passed = 0;
        g.lost = 0;
    }
    if (g.passed < perWindow) {
        ++g.passed;
        return true;
    }
    ++g.lost;
    return false;
}

}  // namespace kh2coop::hit_storm
