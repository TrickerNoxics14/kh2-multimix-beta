#pragma once
// The game's per-frame update (exe+0x3C73C0) clones the OLD pose of an actor's render instance when a motion starts
// with a cross-fade (ctrl+0x48 > 0), ctrl+0x34 bit 0 is set and ctrl+0x168 bit 1 says "the instance holds a pose". The
// clone calls through the instance's motion object (instance+0x28, written only by the pose step exe+0x3C6AA0 and by
// the blend branch itself). A HELD actor skips the update, so it never gets the pose step: after a layout moved or
// re-used its motion file the word names old data, and the first update after the release calls a "vtable" read from
// file bytes (crash at exe+0x1C5DFB). Clearing bit 1 of ctrl+0x168 makes the game skip that clone and rebuild the
// instance's pose from the new motion (instance+0x28 is rewritten by exe+0x1A4D40). Pure rules, no game access.

#include <cstdint>

namespace kh2coop::pose_reset {

constexpr std::uint32_t kPoseFlag = 2;                  // ctrl+0x168 bit 1
constexpr std::uintptr_t kActorFlagsOffset = 0x158 + 0x168;  // ctrl = actor+0x158

enum class Action : unsigned { Off = 0, Nothing = 1, Clear = 2 };

// Clear the flag of every released (or motion-set-changed) actor that has it set. No "is the word stale" test on purpose: a word naming a
// re-used place is inside a LIVE file (the crash's was inside P_EX100_KH1F.mset), so no liveness rule can tell it from a good one.
constexpr Action PoseFlagAction(bool enabled, std::uint32_t flags) {
    if (!enabled) return Action::Off;
    return (flags & kPoseFlag) ? Action::Clear : Action::Nothing;
}
constexpr std::uint32_t ClearedFlags(std::uint32_t flags) { return flags & ~kPoseFlag; }

// Census of the render instance's motion word (instance+0x28) against the actor's current motion (actor+0x170): the invariant outside an
// update is word == +0x170. Log only.
enum class Word : unsigned { Fresh = 0, Empty = 1, DiffersInOwnFile = 2, StaleElsewhere = 3 };

constexpr Word ClassifyInstanceWord(std::uint64_t word, std::uint64_t current, std::uint64_t ownFile, std::uint64_t ownSize) {
    if (word == 0) return Word::Empty;
    if (word == current) return Word::Fresh;
    if (ownFile && word >= ownFile && word - ownFile < ownSize) return Word::DiffersInOwnFile;
    return Word::StaleElsewhere;
}
constexpr bool WordIsStale(Word w) { return w == Word::DiffersInOwnFile || w == Word::StaleElsewhere; }

}  // namespace kh2coop::pose_reset
