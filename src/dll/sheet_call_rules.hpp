// The rules for a script call that takes a damage sheet (pure, no game).
// trap_obj_sheet (1/84) hands back the handle of the sheet at actor+0x5C0; 14 natives then dereference what that handle
// resolves to with no null test (trap_sheet_set_element_rate exe+0x3C2650 reads [sheet+0x270] at 0x3C2665, then the
// handle stored there). The freed-actor guard answers 1/84 for a removed actor with a value, which a later sheet native
// would fault on. A sheet call is left out unless its sheet is something the game could have made.
#pragma once
#include <cstdint>

#include "freed_actor_rules.hpp"

namespace kh2coop::sheet_call_rules {

// The table-1 calls whose body returns a handle tagged Address (exe scan, findings_sheetnull.md). The freed-actor guard
// must answer these with an Address-tagged 0, the null the game itself returns, never a bare Int 0.
inline constexpr unsigned kHandleProducers[] = {21, 22, 82, 84, 87, 97, 131, 138, 139, 149, 166, 181, 191, 234, 285, 331, 345, 367};

constexpr bool ReturnsHandle(unsigned table, unsigned index) {
    if (table != 1) return false;
    for (unsigned i : kHandleProducers)
        if (i == index) return true;
    return false;
}

// The sheet native 1/311 reads [sheet+0x270] and then resolves that handle (exe+0x3C2650, twice).
constexpr bool NeedsSheetLink(unsigned table, unsigned index) { return table == 1 && index == 311; }

// The verdict: `sheetPtr` = what the handle resolves to (0: nothing), `linkResolves` = [sheet+0x270] resolves to something
// (only asked for 1/311), `inFreedRing` = the actor block the sheet belongs to (sheet - 0x5C0) was removed.
constexpr bool SheetUsable(bool needsLink, std::uintptr_t sheetPtr, bool linkResolves, bool inFreedRing) {
    if (sheetPtr == 0) return false;
    if (needsLink && !linkResolves) return false;
    return !inFreedRing;
}

// `ringed` of SheetUsable comes from the freed-actor guard's own verdict on the sheet's actor block, not from ring membership
// (an entry stays up to kMaxAgeMs after a note even when the block is listed live again): only Freed counts. A reused,
// built but not yet listed block (ReusedUnlisted) is a new actor being set up: its sheet is the game's own, so it is let through.
constexpr bool SheetBlockRinged(freed_actor::Verdict v) { return v == freed_actor::Verdict::Freed; }

constexpr std::uintptr_t kSheetOffsetInActor = 0x5C0;

// Whether the n-th (1-based) refusal gets a log line: the first 8, then one per 100.
constexpr bool ShouldLog(unsigned n) { return n >= 1 && (n <= 8 || n % 100 == 0); }

}  // namespace kh2coop::sheet_call_rules
