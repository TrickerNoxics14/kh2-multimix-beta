#pragma once
// Every player's LEVEL UP! window on every screen, in that player's color.

namespace kh2coop {

void LevelUpsInit();
void LevelUpsOnPacket(const char* buf, int n);
void LevelUpsFrame();

}  // namespace kh2coop
