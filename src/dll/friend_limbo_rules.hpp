// Rules that classify a friend-table cell stuck LEAVING. Plain arithmetic, no game access.
//
// A stuck cell (seen with Donald, object 92): +9B8 0x493 (LEAVING), fade 0/0, +120 with bit 28 (0x10000000) set. The
// game's own removal slot (friend vtable +0x38 = exe+0x3C2890 -> 0x3D6770 -> 0x3D36D0 -> 0x3B4700) is what sets bit 28
// ("shutdown started"), so the deletion line already ran for such a cell. What holds it is the per-frame ready-to-free
// test (exe+0x3BFD30 step 1: vcall +0x40 = exe+0x3C28F0 = 3DAC30 AND both child weapons ready): it never turns true, so
// the free (vcall +0x48 = 3C2900) never runs and the cell stays full. 3DAC30 is true only when ALL hold:
//   script  : the +0x5B0 thread has finished AND the +0x5B8 live-child-thread count is 0 (exe+0x3B4420)
//   effects : +0x80 == 0 OR +0x98 == 0 (the effect-record list heads)
//   voice   : the voice component's slot (handle at +0xBB4) has +0x14 == 0
//   weapons : both children (+0xD60 / +0xD68) answer their own +0x40 true
// Which clause stays false is not known. The probe reads the raw values of each (reads only, no game call). Nothing here
// changes the game; a forced free is deliberately not built (under a live effect or thread it crashes).
#pragma once
#include <cstdint>

namespace kh2coop::friend_limbo {

constexpr std::uint32_t kLeavingFlag = 0x10;            // actor +0x9B8 bit: told to leave
constexpr std::uint32_t kShutdownFlag = 0x10000000;     // actor +0x120 bit 28: the game's removal slot ran (3B4700)
constexpr std::uint64_t kReportMs = 1500;               // same bound as summon_start::kStuckMs

constexpr int kClauseEffects = 1;     // +0x80 and +0x98 both non-zero
constexpr int kClauseScript = 2;      // +0x5B8 != 0 (the owner's live-child-thread count; a negative one is a double decrement)
constexpr int kClauseWeapon = 4;      // a child weapon that has not itself started its shutdown
constexpr int kClauseVoice = 8;       // the voice slot still names a sound id (+0x14 != 0)
constexpr int kClauseScriptRoot = 16; // +0x5B0 thread present: liveness is a call result (3E1C80) we do not make: "maybe"

// A child weapon (+0xD60 / +0xD68): a raw pointer to a game object whose first dword is its class id (the free test
// looks the class up and calls ITS +0x40). f120 / f9b8 are read assuming the actor layout (W_EX020_Y0 is an actor);
// classId is logged so a reader can check.
struct Weapon {
    bool present;
    std::uint32_t f120, f9b8;
    std::uint32_t classId = 0;
};

// What the probe reads of one friend actor. scriptRoot / fxFirst / fxNewest are the raw pointers; voiceId is the voice slot's +0x14.
struct View {
    std::uint32_t f120, f9b8, fadeBits;
    std::int32_t scriptCount;
    std::uint64_t scriptRoot, fxFirst, fxNewest;
    std::uint32_t voiceId;
    Weapon weapon[2];
};

enum class Kind {
    NotLeaving,         // not told to leave, or its fade is still running
    DeletionLineGated,  // LEAVING, fade done, the removal slot has NOT run (bit 28 clear)
    FreeTestBlocked,    // LEAVING, fade done, bit 28 set: shutdown started, the ready-to-free test never turns true
};

// Bit 28 is the consequence of the shutdown start, never a gate of the deletion line.
constexpr Kind Classify(const View& v) {
    if ((v.f9b8 & kLeavingFlag) == 0 || v.fadeBits != 0) return Kind::NotLeaving;
    return (v.f120 & kShutdownFlag) != 0 ? Kind::FreeTestBlocked : Kind::DeletionLineGated;
}

// Which readable clauses of the free test are false (bit mask of kClause*). 0 with Kind::FreeTestBlocked means the blocker is a
// call result the probe does not make (the script thread's liveness, a child weapon's own +0x40).
constexpr int Clauses(const View& v) {
    int m = 0;
    if (v.fxFirst != 0 && v.fxNewest != 0) m |= kClauseEffects;
    if (v.scriptCount != 0) m |= kClauseScript;
    else if (v.scriptRoot != 0) m |= kClauseScriptRoot;
    for (const Weapon& w : v.weapon)
        if (w.present && (w.f120 & kShutdownFlag) == 0) m |= kClauseWeapon;
    if (v.voiceId != 0) m |= kClauseVoice;
    return m;
}

// The clause to name first, in the skeptic's order (a caster's effect records and threads, then the staff, then the voice).
constexpr int FirstClause(int mask) {
    constexpr int order[] = {kClauseEffects, kClauseScript, kClauseWeapon, kClauseVoice, kClauseScriptRoot};
    for (int c : order)
        if ((mask & c) != 0) return c;
    return 0;
}

constexpr const char* ClauseName(int clause) {
    switch (clause) {
        case kClauseEffects: return "effect records (+0x80 and +0x98)";
        case kClauseScript: return "script threads (+0x5B8)";
        case kClauseWeapon: return "child weapon not shut down";
        case kClauseVoice: return "voice slot busy (+0x14)";
        case kClauseScriptRoot: return "script thread present (+0x5B0)";
        default: return "none of the readable clauses (a call result: thread liveness or a weapon's own +0x40)";
    }
}

// A cell is reported once it has been seen in limbo this long (the existing WatchStuckFriend age).
constexpr bool Reportable(const View& v, std::uint64_t seenMs) {
    return Classify(v) == Kind::FreeTestBlocked && seenMs >= kReportMs;
}

}  // namespace kh2coop::friend_limbo
