// The game's model heap (the allocator at *(exe+0x9BA920), first-fit exe+0x19C2B0) is about 7 MB and shared by
// every render instance of the game: both copies' looks, leaked old instances, Heartless, Keyblades, our own body. The
// game's own make of our Drive / Revert / Limit body (exe+0x3B3200 -> 0x1C21E0 -> 0x1A4570) does not check the allocator's
// answer: a full or fragmented heap returns null and the constructor writes through 0x70 (exe+0x14228E). The mod cannot
// wrap that make, so the heap itself is made bigger: exe+0x19C3A0 (the allocator's maker) is called from three places for
// the model heap, and for those the mod hands it a bigger buffer of its own. Header-only, no game access.
#pragma once
#include <cstdint>

namespace kh2coop::model_heap_grow {

// Return addresses (exe-relative) of the three calls to exe+0x19C3A0 whose result is stored in exe+0x9BA920: exe+0x15246B
// (size is a parameter), exe+0x152737 (0x380000), exe+0x15285C (two globals). Each is followed by a store to the global.
inline bool IsModelHeapMake(std::uintptr_t callerRva) {
    return callerRva == 0x152470 || callerRva == 0x15273C || callerRva == 0x152861;
}

constexpr std::uint64_t kMinHeapBytes = 0x100000;       // 1 MB: smaller requests are not a model heap
constexpr std::uint64_t kMaxGameBytes = 0x2000000;      // 32 MB: a bigger game request is left alone
constexpr std::int64_t kMaxExtraKb = 65536;             // 64 MB of extra at most
constexpr std::uint64_t kMaxHeapBytes = 0x40000000;     // 1 GB: the allocator's hole math is 32-bit (differences of pointers)

// extraKb: how much the heap grows; 0 or less = not at all.
inline int ExtraKbFromSetting(long long kb) {
    if (kb <= 0) return 0;
    return kb > kMaxExtraKb ? static_cast<int>(kMaxExtraKb) : static_cast<int>(kb);
}

// The size to make the heap with: the game's size plus the extra; the game's own size when it is no model heap's size.
inline std::uint64_t GrownSize(std::uint64_t gameSize, long long extraKb) {
    const int extra = ExtraKbFromSetting(extraKb);
    if (extra == 0 || gameSize < kMinHeapBytes || gameSize > kMaxGameBytes) return gameSize;
    const std::uint64_t grown = gameSize + static_cast<std::uint64_t>(extra) * 1024;
    return grown > kMaxHeapBytes ? gameSize : grown;
}

// Two buffers of ours take turns: the game re-makes the heap at every mode change, and a heap still registered in
// *(exe+0x9BA920) must never be overwritten by the next one.
struct Slot {
    std::uintptr_t base = 0;
    std::uint64_t bytes = 0;
};
inline bool InSlot(const Slot& s, std::uintptr_t address) {
    return s.base && address >= s.base && address < s.base + s.bytes;
}
// `last` = the slot the previous heap went into (-1: none yet). The next slot takes the heap, unless a heap is still
// registered in it (then the other one).
inline int PickSlot(const Slot* slots, std::uintptr_t liveAllocator, int last) {
    int next = last == 0 ? 1 : 0;
    if (InSlot(slots[next], liveAllocator)) next ^= 1;
    return next;
}
inline bool SlotFits(const Slot& s, std::uint64_t want) { return s.base && s.bytes >= want; }

// The creation lines: the first 8, then every 10th.
constexpr bool ShouldLogMake(unsigned n) { return n <= 8 || n % 10 == 0; }

}  // namespace kh2coop::model_heap_grow
