#pragma once
// A hit on a HELD copy must not run its reaction. The hold (form_look.cpp HoldLookActor) only skips the actor's own
// update; the game's global attack pass still applies hits to it, and the class reaction (exe+0x3D2FE0 -> 3D43B0 ->
// 3C7D30) reads the copy's motion controller (copy+0x158), which still names the old places while a layout moves the
// files (crash exe+0x3A6425, BarFind(-1, 9, 0)). Bit 0 of the hit's flag word (hit+0x18, "reaction done") is the first
// test of both reaction entries (exe+0x3D2FE0, exe+0x3A73D0) and is read by nothing in the stat apply (exe+0x3D3BA0
// reads bits 1 and 2): setting it leaves the damage (already sent to the owner) alone and drops only the flinch.
// Pure rules, no game access.

#include <cstddef>
#include <cstdint>

namespace kh2coop::hit_hold {

constexpr std::uint32_t kReactionDoneBit = 1;

enum class Verdict : unsigned {
    Leave = 0,         // the hit goes on as the game has it
    SkipReaction = 1,  // set bit 0 of hit+0x18 before the game's apply
    LogStale = 2,      // mode 2 only: the copy is not held but its controller names no live file start (log, no change)
};

// mode: 0 off, 1 held actors only (default), 2 also log a stale controller of a copy that is not held. Our own Sora is
// never flagged (its reaction is the player's own).
constexpr Verdict HeldHitVerdict(bool held, bool own, int mode, bool setsStale) {
    if (mode <= 0 || own) return Verdict::Leave;
    if (held) return Verdict::SkipReaction;
    if (mode >= 2 && setsStale) return Verdict::LogStale;
    return Verdict::Leave;
}

constexpr std::uint32_t FlagsAfter(std::uint32_t flags, Verdict v) {
    return v == Verdict::SkipReaction ? (flags | kReactionDoneBit) : flags;
}

// True when the verdict changes the flags (bit 0 was clear): the count and the log are for those.
constexpr bool NewlySkipped(std::uint32_t flags, Verdict v) {
    return v == Verdict::SkipReaction && (flags & kReactionDoneBit) == 0;
}

// The reaction's own entry (exe+0x3D2FE0): a hit can reach it without OnApplyHit (a local hit does not pass the player class's
// +0xC8 entry: puppet.cpp), so the entry holds the same test and counts apart from the apply door.
enum class EntryDoor : unsigned {
    None = 0,       // not a held victim (or off, or our own Sora)
    ViaApply = 1,   // held, and OnApplyHit has already set the bit
    EntryOnly = 2,  // held and the bit is clear: this door set it
};
constexpr EntryDoor ClassifyEntry(bool held, bool own, int mode, std::uint32_t flags) {
    if (mode <= 0 || own || !held) return EntryDoor::None;
    return (flags & kReactionDoneBit) ? EntryDoor::ViaApply : EntryDoor::EntryOnly;
}

// The controller's two set pointers (+0 the body's mset, +8 the second set) must each be 0 or the exact start of a live file
// entry's place (entry +0x58; an exact test). `places`: the starts of the live entries.
inline bool SetsAreExactStarts(std::uint64_t ctrl0, std::uint64_t ctrl8, const std::uint64_t* places, std::size_t n) {
    const auto listed = [&](std::uint64_t p) {
        if (p == 0) return true;
        for (std::size_t i = 0; i < n; ++i)
            if (places[i] == p) return true;
        return false;
    };
    return listed(ctrl0) && listed(ctrl8);
}

// Log the first 16 of a count, then every 50th.
constexpr bool ShouldLog(unsigned count) { return count != 0 && (count <= 16 || count % 50 == 0); }

}  // namespace kh2coop::hit_hold
