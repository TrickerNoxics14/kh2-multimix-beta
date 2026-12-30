#pragma once
// Aggro log: records who attacks enemies and which target SetTarget chooses (enabled by KH2COOP_AGGRO_LOG=1).

#include <cstdint>

namespace kh2coop {
// Read-only diagnostic context on the current game thread, zero outside AI VM.
std::uintptr_t AggroCurrentAiThread();

void ThreatInit();   // from OnInit
void ThreatFrame();  // from OnFrame
// Before an actor's update: returns the Sora copy if that enemy should treat it as "the player" for this
// update (our Sora is far away and the copy is closer; KH2COOP_AI_NEAREST_PLAYER), otherwise 0.
std::uintptr_t ThreatPlayerSwapFor(std::uintptr_t actor);
// Host: a boss struck or grabbed a player (`player`: our Sora or any player's Sora copy; other actors are ignored): it
// keeps that player as its player 2 s more (world_mirror.cpp strikes, grab_sync.cpp grabs and let go).
void ThreatBossActedOn(std::uintptr_t boss, std::uintptr_t player, const char* what);
// Host: `user` (our Sora or a copy) starts a reaction command on `enemy`. Until ThreatCommandEnds its script sees that
// player as "the player", whoever it was after, and a boss keeps them as ThreatBossActedOn says: otherwise the prologue's
// Axel, after the friend when the host presses Overtaker, holds the friend's copy and shows the duel on the friend's
// screen.
void ThreatCommandBegins(std::uintptr_t enemy, std::uintptr_t user);
void ThreatCommandEnds();
std::uintptr_t ThreatCommandUser(std::uintptr_t enemy);  // that player while it runs, else 0
// Host side: the target our enemy is heading for right now (world_sync.cpp sends it): 1 = our Sora, 2 = the friend's copy, 0 = neither / not
// known; three or four players: that player's id + 1. A boss: its current pick (the nearest player); others: their
// target slot.
int ThreatTargetOf(std::uintptr_t actor);
// A boss (team 2, model B_*) is in our actor list now.
bool ThreatEnemyAlive();  // some enemy with HP left is in our actor list
bool ThreatBossHere();
// Test only (KH2COOP_DEBUG=1 and KH2COOP_TEST_FLIP_AFTER_FLAG=1): this boss's next pick is another player (it just put
// a flag on its player: a change of players in the middle of a move, on purpose).
void ThreatTestFlip(std::uintptr_t boss);

}  // namespace kh2coop
