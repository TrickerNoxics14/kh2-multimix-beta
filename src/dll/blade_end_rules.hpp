#pragma once
// When the mod may touch or end the second Keyblade it built (pure, no game).
// The game's actor blocks carry no generation: a block it freed can be handed to another actor at the same address, and
// the address still sits on the actor list. So "the address is on the list" is not identity. The blade's own handle (read
// when it was built) must still resolve to the same address before the blade's handler, vtable or +0x38 is read.
#include <cstdint>

namespace kh2coop::blade_end {

struct Facts {
    std::uint32_t storedHandle;  // the blade's own handle (exe+0x4AD240 of it) taken when we built it; 0 = unknown
    std::uintptr_t resolved;     // what the handle table gives for storedHandle now (exe+0x4AD270)
    std::uintptr_t blade;        // the address we hold
    bool inActorList;            // the address is on the active actor list
    bool endedFlag;              // +0x120 bit 28 or 19: the game ended it already, it only waits for its delete
    bool ownedByCopy;            // +0xBF8 names the copy (its teardown empties that owner's slot)
    bool handlerOk;              // the handler resolved and its vtable +0x38 is set
};

// The block is still the blade we built. Anything else (freed, reused, off the list) must not be written or read for its words.
constexpr bool SameBlade(const Facts& f) {
    return f.blade != 0 && f.storedHandle != 0 && f.resolved == f.blade && f.inActorList;
}
// The weapon class's end (handler +0x38) may run.
constexpr bool MayEnd(const Facts& f) { return SameBlade(f) && !f.endedFlag && f.ownedByCopy && f.handlerOk; }
// Its file places (+0x920..+0x930) are let go by us: only while it is the same blade and the game has not ended it (its
// end lets them go already). A blade another actor owns now (+0xBF8 not the copy) is not ours: its file places and words
// are left alone.
constexpr bool ReleasePlaces(const Facts& f) { return SameBlade(f) && !f.endedFlag && f.ownedByCopy; }
// Its words (+0x920..+0x930, the controller) may be written at all.
constexpr bool MayWriteBlade(const Facts& f) { return SameBlade(f) && f.ownedByCopy; }

// A held look actor (form_look.cpp g_heldLook) still is the block we held: its stored handle resolves to it
// (exe+0x4AD270). Resolving the stored handle reads only the handle table, never the possibly freed block.
constexpr bool HeldStillOurs(std::uint32_t storedHandle, std::uintptr_t resolved, std::uintptr_t actor) {
    return actor != 0 && storedHandle != 0 && resolved == actor;
}

}  // namespace kh2coop::blade_end
