// Rules for the game's model heap and for a look swap that can fail. Header-only, no game.
//
// The game makes a render instance (model vtable +0x40, exe+0x1C21E0) with two allocations from a first-fit allocator
// (exe+0x19C2B0): size1 = (bones + 0x13) * 0x30 + 2 * (vcall +8) + round16(vcall +0x58), then bones * 0xC0. Neither is
// null-checked: a null block makes the constructor write through 0x70 (exe+0x14228E). The allocator takes the hole after
// its last block (the hint) when it fits, else the first hole in list order whose size is >= need = round16(size) + 0x30.
#pragma once
#include <cstdint>
#include <type_traits>
#include <vector>

namespace kh2coop::model_heap {

constexpr std::uint32_t kBlockHeader = 0x30;

// The bytes the allocator looks for in one hole for a request of `size`.
constexpr std::uint32_t Need(std::uint32_t size) { return ((size + 0xF) & ~0xFu) + kBlockHeader; }

// Index of the hole the allocator takes for `need` (-1: none, the allocator returns 0). `hint` is the hole after its last
// block, or -1 when the hint cannot be used.
inline int FirstFit(const std::uint32_t* holes, int count, int hint, std::uint32_t need) {
    if (hint >= 0 && hint < count && holes[hint] >= need) return hint;
    for (int i = 0; i < count; ++i)
        if (holes[i] >= need) return i;
    return -1;
}

// True when size1 and then size2 (the game's two requests, in that order) both get a block. The hole size1 is cut from
// becomes smaller and is the new hint (the new block is the last block).
inline bool FitsTwo(const std::uint32_t* holes, int count, int hint, std::uint32_t size1, std::uint32_t size2) {
    if (!holes || count <= 0) return false;
    std::vector<std::uint32_t> left(holes, holes + count);
    const std::uint32_t need1 = Need(size1);
    const int first = FirstFit(left.data(), count, hint, need1);
    if (first < 0) return false;
    left[first] -= need1;
    return FirstFit(left.data(), count, first, Need(size2)) >= 0;
}

enum class SwapStep { Done, NoRoom, Failed };

// A look swap puts the new object into the copy's resource set first (refill) and then builds its model. When the build
// does not finish (no room, no model, no instance, a fault) the set goes back to the old object, so the copy is whole on
// its old look and the caller's re-ask can try again. `refill(obj, entry)` fills the set; `build()` returns the step.
template <typename Entry, typename Refill, typename Build>
SwapStep SwapWithRollback(std::uint32_t oldObj, std::type_identity_t<Entry> oldEntry, std::uint32_t newObj,
                          std::type_identity_t<Entry> newEntry, Refill&& refill, Build&& build) {
    refill(newObj, newEntry);
    const SwapStep step = build();
    if (step != SwapStep::Done && oldObj) refill(oldObj, oldEntry);
    return step;
}

// The 'already wearing it' shortcut of ApplyWornLook. A copy whose last swap could not be put back (`unsure`) never takes it.
constexpr bool ShortcutAllowed(std::uint32_t worn, std::uint32_t wanted, bool repeat, bool unsure) {
    return !repeat && !unsure && worn == wanted;
}

// A refusal log line: the first 8, then every 50th.
constexpr bool ShouldLogRefusal(unsigned n) { return n <= 8 || n % 50 == 0; }

}  // namespace kh2coop::model_heap
