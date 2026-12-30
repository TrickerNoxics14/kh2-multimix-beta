#pragma once
// Lock-on colors: every player's target marker has that player's color, and every game shows the other players'
// markers on the enemies they target (see lockon_sync.cpp).

#include <cstdint>

namespace kh2coop {

void LockonSyncInit(bool host);                   // from HostWorldInit, once the role is known
void LockonSyncSetRole(bool host);                // role changed while co-op is off
void LockonSyncFrame();                           // from HostWorldFrame (game thread)
void LockonSyncOnPacket(const char* buf, int n);  // a "KH2l" packet from another player
bool LockonSyncTargetOf(unsigned player, std::uintptr_t& enemy, int& point);  // the enemy a friend in our room aims at
// Test only (debug command lockmarks): up to four marker styles (one per byte, 0xFF = none) around our Sora, tinted with
// player `tint`'s color (-1 = the game's own); -1 as `styles` removes them.
void LockonSyncDebugGallery(int styles, int tint);
// Test only (debug command locktint): the colors of "player 5" for the gallery, r | g << 8 | b << 16 in hundredths.
void LockonSyncDebugTint(int rgb);

}  // namespace kh2coop
