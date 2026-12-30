#pragma once
// Endless Void, the Keyblade added as a brand-new item.
// Its rows come with the merged game tables and its files with the mod folder; this module checks they are all there,
// guards the game's row lookups against an item with no row, gives every player one, keeps it out of saves and puts it
// back after a load. While a beta player is in the party it is put away altogether (no worn copy, none in the bag, no
// grant, no Berserking).

#include <cstddef>
#include <cstdint>

namespace kh2coop {

constexpr std::uint16_t kEndlessVoidItem = 602;        // 03system item row (type 2, went sub 25, stat 167, cell 312)
constexpr std::uint32_t kEndlessVoidObject = 0x1301;   // its 00objentry weapon row
constexpr char kEndlessVoidModel[] = "W_EX010_S0";     // obj/W_EX010_S0.mdlx and .a.us in the mod folder
constexpr std::uint16_t kEndlessVoidStandIn = 41;      // the Kingdom Key: what a save holds in its place

void EndlessVoidInit();   // OnInit, after CharacterSkinInit: the item-row guard (always), knob KH2COOP_ENDLESS_VOID (1)
void EndlessVoidFrame();  // every frame (co-op on or off): the self-check, the grant
bool EndlessVoidAway();   // a beta player is here (or was in the last 8 s): a full game has no Endless Void meanwhile
// The save's weapon word at this offset is one that got the stand-in for Endless Void; a look change lists or drops one.
bool EndlessVoidPutAwayAt(std::size_t saveOffset);
void EndlessVoidSetPutAway(std::size_t saveOffset, bool putAway);
bool EndlessVoidReady();  // on, and the self-check passed (item row 602 in the live table, its files in the mod folder)
// An item id another game, a save or a menu hands us is safe to give to the game's own lookups: it has a row in the live
// item table; Endless Void also needs EndlessVoidReady(). 0 is never usable.
bool KeybladeItemUsable(std::uint16_t item);
// The grant (spec section 4): how many Endless Voids the party should own (the players linked, 1 alone), and how many
// it owns (the save's stock plus what every present player wears; -1 while a present friend's gear is not known yet).
int EndlessVoidTarget();
int EndlessVoidOwned();
// The save guard (spec section 6, plan Task 7): a save buffer about to be written (the plain 0x10FC0-byte KH2 save,
// magic 'KH2J') loses every Endless Void: each character record's two weapon words and each form record's Keyblade
// that hold it get the Kingdom Key (kEndlessVoidStandIn), its stock cell 0. The places go to the sidecar
// (kh2coop_endless_void.bin beside our kept gear, OwnGearDir()) under the scrubbed buffer's equipment key, so the load
// can put them back. `slotTag` (PartySaveSlotTag) names the slot it is filed in: that slot's older entry always goes
// (the slot holds this save now). Returns the places changed (0: nothing to scrub, or not a KH2 save); logs them.
std::size_t EndlessVoidScrubSave(std::uint8_t* save, std::size_t size, std::uint32_t slotTag);
// A save the game just read from the slot `slotTag`: the save owner's game puts Endless Void back into these bytes at
// the places its sidecar keeps, and makes the checksum right. The entry stays until that slot is written again.
void EndlessVoidRestoreRead(std::uint8_t* save, std::size_t size, std::uint32_t slotTag);
// A copy of a save sent to friends (the party's late-join live copy): the same places cleared and its checksum made
// right, no sidecar entry. Returns the places changed.
std::size_t EndlessVoidScrubCopy(std::uint8_t* save, std::size_t size);
// The equipment key of a save: CRC32 of Sora's record's gear (+0x24F0: the weapon words +0..+3, armor and accessories
// +0x10..+0x33) and the six form records' Keyblades. Stats and abilities are left out: own_character.cpp puts a
// friend's back after a load, so they need not match.
std::uint32_t EndlessVoidEquipKey(const std::uint8_t* save);

}  // namespace kh2coop
