#pragma once
// Co-op Mickey rescue (see mickey_sync.cpp). Active unless KH2COOP_MICKEY_SYNC=0.

#include <cstdint>

namespace kh2coop {

void RescueShareInit(bool host);                   // from NetLinkInit
void RescueShareSetRole(bool host);                // the role changed on the title screen (co-op off)
void RescueShareOnPeerRestart(unsigned id);        // that player's game is a new one: we stop waiting for its Mickey
void RescueShareOnHostRestart();                   // the host's game is a new one: its roll numbers start again
void RescueShareOnPacket(const char* buf, int n);  // a "KH2Z" packet arrived
void RescueShareFrame();                           // once per frame, from OnFrame, on the game thread
// Our own Sora (lying down) while a Mickey is out; her pose is what we broadcast instead of Mickey's. 0 otherwise.
std::uintptr_t RescueTakeSora();
// Our Sora right after our Mickey left: she is the player again, though Mickey is still first in the actor list.
// Returns her so her pose can be sent.
std::uintptr_t RescueHandBackSora();
// A losing player's own Mickey mimics the winner's. After each of his updates (called from the entity update hook in
// puppet.cpp) he is moved to the winner's pose; the game's own motion changes and hits on him are dropped there.
void RescueAfterUpdate(std::uintptr_t actor);
// True for our stand-in Mickey, and for our Sora while she keeps lying after his exit until the down logic resumes.
// puppet.cpp ignores the game's motion changes and hits for these actors.
bool RescueSubstitute(std::uintptr_t actor);
// True while somebody else's Mickey is out (we lost the draw): from their 'I won't give up' until 'revived'.
bool RescueTheirsOut();
bool RescueOwnRunning();
// True once our hook on the command menu build (exe+0x3F29E0) is installed; item_targets.cpp adds its entries from it.
bool RescueShareHooksMenuBuild();

}  // namespace kh2coop
