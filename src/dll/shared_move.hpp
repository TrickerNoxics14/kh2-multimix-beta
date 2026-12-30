#pragma once
// A boss attack that both players experience at once (see shared_move.cpp): Final Xemnas's desperation move.

#include <cstdint>

namespace kh2coop {

void BossMoveShareInit(bool host);                   // called by HostWorldInit when the role is known
void BossMoveShareSetRole(bool host);                // the role changed while co-op is off
void BossMoveShareFrame();                           // per-frame tick from HostWorldFrame (game thread)
void BossMoveShareOnPacket(const char* buf, int n);  // a "KH2X" datagram from the other PC
// Script call thunk (world_census.cpp), runs before the game's function and only observes.
void BossMoveShareOnCall(int table, int index, const std::uint64_t* args);
void BossMoveShareOnScene(const char* name);         // a cutscene begins (cutscene_twin.cpp); name as printed in the scene log
void BossMoveShareForgetActor(std::uintptr_t actor);  // the game frees this actor (world_sync.cpp's hook)
// Friend: true while this enemy (bound to the host's) is running its own logic for the shared attack.
bool BossMoveShareOwnBrain(std::uintptr_t actor);

}  // namespace kh2coop
