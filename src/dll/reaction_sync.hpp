#pragma once
// Reaction commands handed to one player at a time, decided by the host's single boss script (details in reaction_sync.cpp).

#include <cstdint>

namespace kh2coop {

void CommandShareInit(bool host);                   // called by HostWorldInit once our role is known
void CommandShareSetRole(bool host);                // our role changed while co-op was off (docs/ONLINE_INGAME.md)
void CommandShareOnPeerRestart(unsigned playerId);  // that player's game is a new one: forget its packet number
void CommandShareFrame();                           // once per frame while co-op is on (game thread)
void CommandShareOnPacket(const char* buf, int n);  // a "KH2C" packet arrived from the other PC
// Called by the script-call thunk (world_census.cpp) before the game's own function; true = swallowed (sent to a friend).
bool CommandShareHolds(int table, int index, const std::uint64_t* args);
// Before the game's own function: answers trap_attack_rc_receiver (2/52) for an attack that ended just before a friend's press.
bool CommandShareLateReceiver(int table, int index, std::uint64_t* args);
bool CommandShareBusy(std::uintptr_t boss);         // host: this boss offered a reaction command within the last second, or runs one
// Friend: true while this field object (bound to the host's) is running its own brain because of our press.
bool CommandShareOwnBrain(std::uintptr_t actor);
// Host: the Sora copy of the friend whose command this field object's script is carrying out now (its press note is
// held by the script or still fresh), else 0. aggro.cpp lets that script see the copy as "the player".
std::uintptr_t CommandShareUserOf(std::uintptr_t object);
// Host: our own player's command on this object runs now (pressed within the last second, or its script holds our Sora).
bool CommandShareHostUses(std::uintptr_t object);
// Hands `command` to `object` with `user` as the acting player, as the game does for ours. false: the game code faulted.
bool CommandShareRunOn(std::uintptr_t object, std::uintptr_t user, std::uint32_t command);
// Host: the copy of the friend whom a command on an object of this model holds now (who rides the Seven Wonders bag), 0 = none.
std::uintptr_t CommandShareRiderOf(const char* model);
// Host: the player (our Sora or a copy) for whom a reaction command's script runs on this boss right now, 0 = nobody.
std::uintptr_t CommandShareHeldBy(std::uintptr_t boss);
void CommandShareOnScene(const char* name);         // a cutscene begins (cutscene_twin.cpp); name as shown in the scene log

}  // namespace kh2coop
