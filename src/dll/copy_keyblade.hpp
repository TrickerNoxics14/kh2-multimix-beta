#pragma once
// Each player's own Keyblade on their Sora copy (see copy_keyblade.cpp).

#include <cstdint>

namespace kh2coop {

void CopyKeybladeInit();
// Each copy holds its own player's Keyblades (false with KH2COOP_COPY_KEYBLADE=0: they hold ours).
bool CopyKeybladeOn();
// A player's avatar packet arrived: the Keyblade they have equipped (item id; 0 = an older build sent none).
void CopyKeybladeSeen(unsigned playerId, std::uint16_t item);
// The same packet's six Drive Form Keyblades (forms 1-6, Valor first; item ids, 0 = none).
void CopyKeybladeFormsSeen(unsigned playerId, const std::uint16_t* items);
// The Keyblades that player's avatar packets said they wear (main, and the six Drive Form records'): false before any
// packet. Every co-op mode sends them, so endless_void.cpp counts a friend's worn copies with them when party_gear
// has no view of that player.
bool CopyKeybladeSeenItems(unsigned playerId, std::uint16_t& main, std::uint16_t* forms6);
// The second Keyblade (a form body's weapon 1: Valor, Master, Final) a copy in the form body `formEntry` (its object
// entry) holds for player `playerId` (-1: the canonical copy's player): that player's Keyblade for that form, mapped to
// a weapon object with the form body's weapon kind (entry +0x4E) the way the game maps ours; 0 = none. `known` is
// false until their first packet, for a body that is no Drive Form, or with KH2COOP_COPY_KEYBLADE=0.
std::uint32_t CopyKeybladeFormWeapon(int playerId, std::uintptr_t formEntry, bool& known);
// The same mapping applied to OUR save's form record (form_look.cpp checks it against the game's own pick).
std::uint32_t CopyKeybladeOwnFormWeapon(std::uintptr_t formEntry);
// The room's preload asked for our Sora's body `body` (with our Keyblade); `flags` as that request had them.
// bodies: a body character (Riku) plays in this room: his own weapon's files are asked for too.
void CopyKeybladePreload(std::uint32_t body, int flags, bool bodies = false, bool roomy = true);
// solo_copy.cpp builds the copy of player `playerId` between these two (-1: the two-player copy, the canonical peer).
void CopyKeybladeBuilding(int playerId);
void CopyKeybladeBuilt();
// Dual-wield Roxas's second Keyblade for a body that was built without it (a Revert, a Game Over continue): `row` is
// the body's object row (actor+0x918). 1 built, 0 nothing to do, -1 not built.
int CopyKeybladeGiveDualSecond(std::uintptr_t actor, std::uintptr_t row);

}  // namespace kh2coop
