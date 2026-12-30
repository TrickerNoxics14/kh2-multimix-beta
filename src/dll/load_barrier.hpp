#pragma once
// Room-load barrier: every game waits for the others before leaving a room load (see load_barrier.cpp).

namespace kh2coop {

void LoadGateInit(bool host);                 // from NetLinkInit, once the role is known
void LoadGateSetRole(bool host);              // title screen only: sets the role, resets the load state
void LoadGateFrame();                        // from OnFrame (game thread)
void LoadGateOnPacket(const char* buf, int n);  // "KH2L" packets from the other game
bool LoadGateHeld();                          // this game is held in a room load (guest holding, or host engaged in a barrier)

}  // namespace kh2coop
