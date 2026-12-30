#pragma once
// Stitch refills the HP and MP of the whole party, not only of the player who called him. Every game does it for its own
// player (summon_refill.cpp). KH2COOP_SUMMON_REFILL=0: only the caller's. Tinker Bell stays the caller's.

namespace kh2coop {

void SummonRefillInit();
void SummonRefillFrame(bool roomTransition);  // once per logic frame

}  // namespace kh2coop
