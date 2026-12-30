#pragma once
// The look release for a shuffle (ReleaseForShuffle). If look 0 goes to its base look and lets its files go before look 1
// swaps (a layout: every file above a freed one slides down), look 1's swap releases the old places named by the copy's
// file-slot fields (+0x920/+0x928/+0x930), which have moved: the file release guard skips them.
// Two rules, no game access:
//  1. every look swaps to its base first, the let-go of the slots comes after the loop (DeferLetGo);
//  2. a layout's moves repoint the file-slot fields at once, from the snapshot, without waiting for the loader
//     (FollowedPlace).

#include <cstdint>

namespace kh2coop::look_slot {

// While the release loop runs, the let-go tail of ApplyWornLook waits.
constexpr bool DeferLetGo(bool switchOn, bool releaseLoopRunning) { return switchOn && releaseLoopRunning; }

// The actor fields the game's refill (exe+0x3E63D0) releases by place: actor +0x920 / +0x928 / +0x930.
constexpr bool IsPlaceFieldOffset(unsigned fieldOffset) { return fieldOffset >= 0x920 && fieldOffset <= 0x930 && (fieldOffset & 7) == 0; }
// A snapshot entry is a file place when its field is one of those and its value is exactly the file's start.
constexpr bool IsPlaceCapture(unsigned fieldOffset, std::uint64_t offsetInFile) { return IsPlaceFieldOffset(fieldOffset) && offsetInFile == 0; }

// The place to write into a place field after a layout, or 0 to leave it. `fieldNow` = what the field holds, `snapValue` = what it
// held before the layout, `live` = the resource is still in the list (state 3), `resourceStart` = its place now.
constexpr std::uint64_t FollowedPlace(bool isPlace, std::uint64_t fieldNow, std::uint64_t snapValue, bool live, std::uint64_t resourceStart) {
    if (!isPlace || !live || resourceStart == 0) return 0;
    if (fieldNow != snapValue) return 0;      // the game (or something else) already changed it
    if (resourceStart == snapValue) return 0; // the file did not move
    return resourceStart;
}

// The pre-layout snapshot holds this many entries and used to drop the rest without a word.
constexpr bool SnapshotFull(unsigned count, unsigned cap) { return count >= cap; }

}  // namespace kh2coop::look_slot
