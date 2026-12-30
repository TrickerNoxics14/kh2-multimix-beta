#pragma once
#include <cstdint>
// A chest any player opens is opened for the whole party: its item goes to everyone and it counts as opened in every
// game. See chest_sync.cpp.

namespace kh2coop {

void ChestSyncInit(bool host);                   // from HostWorldInit, once the role is known
void ChestSyncSetRole(bool host);                // role changed while co-op is off
void ChestSyncFrame();                           // from HostWorldFrame (game thread)
void ChestSyncOnPacket(const char* buf, int n);  // a "KH2t" packet from another game
// A short notice of the mod in the game's own item window (a box like an obtained item's, with that item's icon), when
// the game is in a calm moment in the field. False when it
// couldn't be shown there (the caller falls back to the overlay notice).
bool ChestSyncShowText(const char* text, std::uint16_t iconItem);
// True when chest sync hooks the item get (exe+0x3C3F00): stock_sync.cpp then measures every game's gives through it.
bool ChestSyncOwnsItemGet();
// True while the treasure call running now is one every game makes: an event reward or a shared chest.
bool ChestSyncTreasureEveryGame();

}  // namespace kh2coop
