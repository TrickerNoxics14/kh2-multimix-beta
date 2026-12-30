#pragma once
// The "Connection lost" screen (see link_menu.cpp) is the game's pause menu, with "Continue Alone" and
// "Title Screen" options, shown while the other game is gone. link_watch.cpp drives it.

namespace kh2coop {

void LostLinkMenuInit(bool host);      // from LinkGuardInit
void LostLinkMenuSetRole(bool host);   // the role changed (title screen only): the "Reconnecting to ..." line
void LostLinkMenuFrame(bool wanted);   // each frame from LinkGuardFrame: open the screen while wanted, close it when not
bool LostLinkMenuUp();                 // our screen is open (pause sync leaves it alone)
int LostLinkMenuTakeChoice();          // 2 Title Screen / 3 Continue Alone, once the menu has closed; else 0

}  // namespace kh2coop
