#pragma once
// NEW GAME's Skip the Prologue (prologue_skip.cpp).

namespace kh2coop {

void PrologueSkipArm(bool on, bool warp);  // on: skip in the new game about to start; warp: this game asks for the Dive
bool PrologueSkipArmed();           // the leader's choice, sent to the party with its NEW GAME
void PrologueSkipFrame();           // every frame (co-op on or off)

}  // namespace kh2coop
