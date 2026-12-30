// The rules for effects that read a file that moves (pure, no game).
// A particle system (ps) reads its data block (ps+0x98, equal to its instance's +0x20) every step. Its handle array
// (ps+0x80) sits right behind a count word: *(int*)(ps+0x80 - 4) == *(int*)(ps+0x64) for a healthy system. When the
// block's file moved or was freed and other bytes lie there, the step faults in the handler walk (exe+0x4B0FFF).
#pragma once
#include <cstdint>

namespace kh2coop::fx_range {

// True when `data` lies inside [from, from + size).
constexpr bool RangeHolds(std::uint64_t data, std::uint64_t from, std::uint64_t size) {
    return data >= from && data - from < size;
}

// True when a system's handle array no longer matches its count word: count > 0 and the array pointer is null or
// unreadable, or the word in front of the array differs from the count.
constexpr bool PsStale(int count, std::uint64_t array, bool arrayReadable, int wordBefore) {
    if (count <= 0) return false;
    if (array == 0 || !arrayReadable) return true;
    return wordBefore != count;
}

// The step guard's verdict on one particle system (fix round: the count-word invariant comes from one disassembly and is
// not proven for every system kind, so a mismatch alone acts only when the data block lies in a file the mod moved).
enum class StepAction { Step, Skip, StepSuspect };
// psReadable: the system's 0xB0 bytes can be read. dataInMovedFile: its data block (ps+0x98) lies in a range a recorded
// move left. Unreadable system, or a null/unreadable array behind a positive count: Skip (the step would fault).
// A count-word mismatch with a readable array: Skip when the data is in a moved file, else StepSuspect (stepped under the
// SEH net, counted and logged separately so a false positive of the invariant shows).
constexpr StepAction StepVerdict(bool psReadable, int count, std::uint64_t array, bool arrayReadable, int wordBefore,
                                 bool dataInMovedFile) {
    if (!psReadable) return StepAction::Skip;
    if (!PsStale(count, array, arrayReadable, wordBefore)) return StepAction::Step;
    if (array == 0 || !arrayReadable) return StepAction::Skip;
    return dataInMovedFile ? StepAction::Skip : StepAction::StepSuspect;
}

// The audit's "still reads the old range": data in the old place but not in the new place of the same move (the layout
// compacts by small shifts, so the new file's own instances lie in the overlap of old and new).
constexpr bool StillInOldRange(std::uint64_t data, std::uint64_t oldFrom, std::uint64_t size, std::uint64_t newFrom) {
    return RangeHolds(data, oldFrom, size) && !RangeHolds(data, newFrom, size);
}

// Log budget: the first 16 events, then every 100th.
constexpr bool ShouldLog(unsigned n) { return n < 16 || n % 100 == 0; }

}  // namespace kh2coop::fx_range
