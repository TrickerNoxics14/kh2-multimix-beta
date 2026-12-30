#pragma once
// Readers of a HELD copy's motion sets that are not the hit guard's two doors.
// The hold skips only the copy's own update; while a layout moves the files its controller (copy+0x158) names old places,
// and the game's set lookup (exe+0x40D7A0 -> BarFind -> decode of entry+8) can answer -1 (an unmapped handle slot passes
// every `!= 0` test), which exe+0x3C7D30 hands to BarFind(-1, 9, 0) (crash at exe+0x3A6425). Pure rules, no game access.
// KH2COOP_SET_LOOKUP_GUARD: 0 off, 1 default (every junk result is made 0: no call site can consume -1), 2 same as 1,
// 3 diagnostic (count and log only, the game's -1 goes through).

#include <cstdint>

namespace kh2coop::held_reader {

// Highest user-mode address; a result above it is never a pointer (-1 included).
constexpr std::uint64_t kUserMax = 0x00007FFFFFFFFFFFull;
constexpr bool IsJunkPointer(std::uint64_t raw) { return raw > kUserMax; }

enum class SetVerdict : unsigned {
    Keep = 0,       // the result goes back to the caller as it is
    Sanitize = 1,   // a junk result becomes 0 ("motion not in the set"; every caller handles 0)
    CountOnly = 2,  // a junk result on an actor that is not known to be stale: only counted + logged (never measured as harmless)
};

// The 32 call sites of exe+0x40D7A0 either test the result for 0 and then use it as a BAR pointer (BarFind(-1,..) faults
// at exe+0x3A6425), store it, or pass it untested on: none can consume -1, and the primary/fallback site pairs even take
// their fallback set on a 0. So every junk result is made 0 by default; mode 3 = count only. holdOpen / derefSite only
// shape the log line.
constexpr SetVerdict SetLookupVerdict(std::uint64_t raw, int mode, bool /*holdOpen*/, bool /*derefSite*/) {
    if (mode <= 0 || !IsJunkPointer(raw)) return SetVerdict::Keep;
    if (mode >= 3) return SetVerdict::CountOnly;
    return SetVerdict::Sanitize;
}

// A SET argument that is 0, a small value or above the user range makes the original fault inside BarFind (BarFind(0)
// reads [0+4], exactly like BarFind(-1)). Such a lookup is answered 0 without calling the original.
constexpr bool SetArgIsJunk(std::uint64_t set) { return set < 0x10000ull || set > kUserMax; }
constexpr bool SetArgGuarded(std::uint64_t set, int mode) { return mode > 0 && SetArgIsJunk(set); }

// A motion file, or one clip in it, that can be read as one. A file the game has read but not laid out yet still holds
// plain offsets where its handles go, so a clip of it resolves to an address with nothing behind it (exe+0x3A648A).
// readable(address, bytes) tests without raising; read32 is called only on an address it accepted.
template <typename Readable, typename Read32>
bool IsLoadedBar(std::uint64_t at, Readable&& readable, Read32&& read32) {
    return !SetArgIsJunk(at) && readable(at, 0x10) && (read32(at) & 0xFFFFFFu) == 0x524142u;  // "BAR"
}

// Call sites of exe+0x40D7A0 that pass the result UNTESTED to exe+0x3C64A0 -> 0x3C65E0 -> 0x3A6480 (movsxd rdi,[rcx+4]): a 0
// faults there just like -1. A clip that is no loaded BAR becomes an empty BAR for them: the game finds no motion in it and
// takes its own way out (exe+0x3C665F). `ret` is the return address (call site + 5): a window of 8 bytes after each site.
constexpr bool IsKnownUntestedSite(std::uint64_t retRva) {
    constexpr std::uint64_t sites[] = {0x3C6444, 0x3C6999, 0x3C6D48, 0x3C6D5A, 0x3C7223};
    for (std::uint64_t s : sites)
        if (retRva >= s && retRva < s + 8) return true;
    return false;
}
// The one of them that tries the actor's other set on a 0 (exe+0x3C6D50), so it gets the 0.
constexpr bool TriesOtherSet(std::uint64_t retRva) { return retRva >= 0x3C6D48 && retRva < 0x3C6D48 + 8; }
constexpr std::uint64_t ResultAfter(std::uint64_t raw, SetVerdict v) { return v == SetVerdict::Sanitize ? 0 : raw; }

// The caller's return address as an exe RVA: inside exe+0x3C7D30..0x3C7DDF (the body of the function that dereferences).
constexpr bool IsDerefSite(std::uint64_t rva) { return rva >= 0x3C7D30 && rva < 0x3C7DE0; }

// The mod's own diagnostic / probe readers (WatchCopyPose, ActorHasMotion) do not touch a held copy's controller.
constexpr bool ReaderSkipsHeld(bool held, int mode) { return held && mode > 0; }

// The script native exe+0x431C40 -> 0x3D4260 (reaction + knockback on an actor the script names): skipped for a held victim,
// never for our own Sora. hit+0x18 bit 0 ("reaction done") is set so a script that polls it does not wait.
constexpr bool NativeDoor(bool held, bool own, int mode) { return mode > 0 && held && !own; }
constexpr std::uint32_t NativeFlagsAfter(std::uint32_t flags) { return flags | 1u; }

}  // namespace kh2coop::held_reader
