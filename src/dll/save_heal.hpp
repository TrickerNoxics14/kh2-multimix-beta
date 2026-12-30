#pragma once
// A save point heals the whole party, every player (see save_heal.cpp).

namespace kh2coop {

void SaveHealFrame();  // from OnFrame (game thread)

// A save point refills the Drive gauge too. Our own save point fills our gauge one bar at a time (SaveHealFrame,
// co-op on or off); another player's save point heal fills it at once (puppet.cpp). Not during a Drive Form (the gauge is
// then the form's time). Game thread.
// Returns true when the gauge rose; `bars` = how many bars at most (9 = to the maximum).
bool SavePointFillDrive(int bars, const char* why);

}  // namespace kh2coop
