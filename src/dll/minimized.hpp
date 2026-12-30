#pragma once

namespace kh2coop {

// Every frame, co-op on or off: with a party on, the game goes on while its window is minimized (KH2COOP_RUN_MINIMIZED=0:
// as in single player, where it stops).
void MinimizedFrame();

}  // namespace kh2coop
