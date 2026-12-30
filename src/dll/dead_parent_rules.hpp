// An actor that dies INSIDE its own update strands every actor attached to it (pure rules, no game access).
//
// The game's per-frame actor walk (exe+0x3BF5E0) updates a parent before its children (exe+0x3BFD30 per actor), then runs the
// removal sweep exe+0x3BEEC0, which finishes a node attached to a parent (+0x6A0) only once the parent carries 0x4000 in +0x9B8.
// An actor that is already dead (+0x120 & 0x10080000, exe+0x3BAA80) at the START of its update gets 0x4100 (the next-frame path);
// one that becomes dead DURING its update (the leave fade reaching 0, copy removal, an enemy fade-out: the removal slot ends in
// exe+0x3B4700, which sets bit 28 of +0x120) is neither put in the work list nor given 0x4000 that frame. A child attached to it
// (Twin Lords' grabbing arm B_AL120: trap_obj_attach(.., 16384)) is appended in the same frame, the sweep skips it for ever and
// restarts while the list is non-empty: the game thread spins, with no crash and no log.
// The rule: after an actor's update, when it is dead and lacks 0x4000, release every actor attached to it with the game's own detach
// (exe+0x3DA250, the call the boss script's trap_obj_detach makes).
#pragma once
#include <cstddef>
#include <cstdint>
#include "offsets.hpp"

namespace kh2coop::dead_parent {

constexpr std::uint32_t kDeadBits = 0x10080000;   // +0x120: what exe+0x3BAA80 tests
constexpr std::uint32_t kDoneFlag = 0x4000;       // +0x9B8: "finished this frame", the sweep's parent rule
constexpr std::uint64_t kFnDetach = static_cast<std::uint64_t>(::kh2coop::offsets::kDetach);     // (child): unlink from the parent's child list, +0x6A0 = 0
constexpr std::uint64_t kOffAttach = 0x6A0;       // handle of the parent
constexpr std::uint64_t kOffFlags120 = 0x120;
constexpr std::uint64_t kOffFlags9B8 = 0x9B8;
constexpr std::uint64_t kOffNextActor = 0xA90;    // active list link (handle)
constexpr std::uint64_t kActorListHead = static_cast<std::uint64_t>(::kh2coop::offsets::kListHead);
constexpr std::uint64_t kOffChildHead = 0x8B8;    // parent: raw pointer to the first child's list node (child + 0x7B0)
constexpr std::uint64_t kOffChildNode = 0x7B0;    // child: its node in the parent's child list
constexpr std::uint64_t kOffChildNext = 0x104;    // node: handle of the next node
constexpr std::size_t kMaxScan = 4096;            // actor-list hops
constexpr std::size_t kMaxChildren = 16;

// The actor ended its update dead without 0x4000: the sweep will never finish a child attached to it.
constexpr bool StrandsChildren(std::uint32_t f120, std::uint32_t f9b8) {
    return (f120 & kDeadBits) != 0 && (f9b8 & kDoneFlag) == 0;
}

// Only a child that is still ALIVE can spin the sweep. The game's body removal (exe+0x3D6770) kills a
// companion's weapons (vcall +0x38 -> exe+0x3B4700, bit 28) before our hook runs; a dead actor takes the 0x4100 path in exe+0x3BFD30
// and is never appended to the work list, so it cannot be skipped for ever; its own update detaches it the game's way (exe+0x3EF520,
// which also unlinks the motion controller exe+0x3C8F20 that our early detach skipped). +0x9C0 is deliberately not part of the
// decision (a live child with collision is skipped by pass 1, releasing it is harmless, a wrong guess is a hang).
constexpr bool ChildCanStrandSweep(std::uint32_t f120, std::uint32_t f9b8) {
    return (f120 & kDeadBits) == 0 && (f9b8 & kDoneFlag) == 0;
}

// The attach-after-death case: a child whose own update attaches it to a parent that already ended its update dead.
constexpr bool ShouldLetGoOfParent(std::uint32_t parentF120, std::uint32_t parentF9b8, std::uint32_t childF120, std::uint32_t childF9b8) {
    return StrandsChildren(parentF120, parentF9b8) && ChildCanStrandSweep(childF120, childF9b8);
}

enum class Verdict { kNone, kRelease, kLeftToGame };
// What the guard does with the children it collected: some can spin the sweep (release), only dead ones (leave them to the game,
// log on its own counter, NOT an event), or nothing.
constexpr Verdict Classify(std::size_t releasable, std::size_t leftToGame) {
    return releasable > 0 ? Verdict::kRelease : (leftToGame > 0 ? Verdict::kLeftToGame : Verdict::kNone);
}

// How the guard behaves: 0 off, 1 act, 2 log only.
constexpr bool Acts(int mode) { return mode == 1; }

// Rate limit for the log line: the first kLogFirst events, then one in kLogEvery.
constexpr unsigned kLogFirst = 12;
constexpr unsigned kLogEvery = 20;
constexpr bool ShouldLog(unsigned eventNumber) {  // eventNumber counts from 1
    return eventNumber <= kLogFirst || (eventNumber % kLogEvery) == 0;
}

}  // namespace kh2coop::dead_parent
