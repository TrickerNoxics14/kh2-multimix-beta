// Is a Limit file's motion object alive? (pure rules, no game).
// The game's file mover (exe+0x39E690) destroys the type-9 motion objects at a file's OLD place and rebuilds them at the
// new one; the old image keeps its entry table, so a digest of the table (LocateBar) matches it exactly like the live
// file. A destroyed kn::Motion has its vtable reset to the abstract base's (exe+0x5B3F80) whose slots +8..+0x30 are
// _purecall; the setter (exe+0x3C8A40) calls slot +8 with no check -> "pure virtual call" abort (exe+0x3C8B0C). abort() is
// not an SEH exception: nothing in the mod can catch it afterwards.
#pragma once
#include <cstdint>

namespace kh2coop::motion_life {

constexpr std::uint64_t kAbstractMotionVtable = 0x5B3F80;  // kn::Motion (abstract base): what a destroyed object holds

enum class Life { Live, Dead, Unknown };

// The verdict for a motion object from its vtable (exe-relative base given) and whether its slots +8 and +0x20 (the two
// the setter calls) point at _purecall. Only a destroyed object is Dead.
inline Life VtableVerdict(std::uint64_t vtable, std::uint64_t exeBase, bool slot8Purecall, bool slot20Purecall) {
    if (vtable == exeBase + kAbstractMotionVtable) return Life::Dead;
    if (slot8Purecall || slot20Purecall) return Life::Dead;
    return Life::Live;
}

// May a bar be played from? The game's own loaded-file chain is live by construction; every other bar (the sender's
// offset in our exe, a hit of the memory scan, a memoized hit) must not have proven dead. Unknown is let through: only
// the "destroyed" verdict counts as dead.
inline bool AcceptBar(bool fromLoadedChain, Life probe) { return fromLoadedChain || probe != Life::Dead; }

// Do we still need the memory scan? Not when the game's list or the sender's offset gave an acceptable bar.
inline bool NeedScan(bool loaded, bool sameHere, Life sameHereProbe) {
    return !loaded && !(sameHere && AcceptBar(false, sameHereProbe));
}

// Memo rule: a scan hit is remembered as a bar only if it was probed and did not prove dead (a dead hit is remembered
// as a miss, so the whole memory is not scanned again for every event).
inline bool MayMemoizeAsBar(bool probed, Life probe) { return probed && probe != Life::Dead; }

}  // namespace kh2coop::motion_life
