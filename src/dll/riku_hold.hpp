// Final Xemnas can catch any player, who then steers Riku, and nobody's fall in there ends the fight: see riku_hold.cpp.
#pragma once

#include <cstdint>

namespace kh2coop {
void RikuHoldInit(bool host);
void RikuHoldSetRole(bool host);
void RikuHoldFrame();                           // every frame, after HostWorldFrame
void RikuHoldOnPacket(const char* buf, int n);  // "KH27"

// Before a script's call runs (world_census.cpp). true = answered or left out here.
bool RikuHoldOnCall(int table, int index, std::uint64_t* args);
// Host: does this script (his, Riku's or the held player's) see a certain player now? `stand`: that player's copy, 0 = our own Sora.
bool RikuHoldPlayerFor(std::uintptr_t actor, std::uintptr_t& stand);
// Host: is he in his laser barrage, which every game plays with its own Sora?
bool RikuHoldOwnMove(std::uintptr_t boss);
// A command of his on a player's press. true = carried out, sent on or left out here.
bool RikuHoldOnCommand(std::uintptr_t target, std::uintptr_t user, std::uint32_t command);
// Host: is this copy in his hold? No time limit ends that one.
bool RikuHoldKeeps(std::uintptr_t copy);
// Is it our own Sora he holds? No time limit for us either, and what he drains counts although nothing else can hit us.
bool RikuHoldHoldsUs();
// Damage to Riku while he is steered: what of `delta` may land (the rest waits until the player is free).
int RikuHoldSpares(std::uintptr_t actor, int delta, int hp);
// Our Sora, held by him or by his lasers, would fall now: true = 1 HP is left, he lets us go first and then we are down.
bool RikuHoldFallsLater();
// Test only (KH2COOP_DEBUG=1): 1 = he begins his grab, 2 = a hit takes all of Riku's HP, 3 = his last attack,
// 652-654 = we give that command.
void RikuHoldDebug(int what);
}  // namespace kh2coop
