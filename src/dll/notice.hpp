#pragma once
// The short messages (InfoPanelNotice, diag_hud.hpp) in the game's own letters, over any screen of it.

namespace kh2coop {

void NoticeFrame();              // every frame, co-op on or off (game thread)
void NoticeAfterList();          // after each 2D list the game drew (name_tags.cpp)
bool NoticeDrawnByGame();        // the game shows it: the floating box is not needed (any thread)
void NoticeDebug(int which);     // debug: a short (0) or the longest (1) message

}  // namespace kh2coop
