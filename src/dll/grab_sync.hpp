#pragma once
// Mirrors enemy grabs of a remote player's Sora copy onto that player's own Sora (details in grab_sync.cpp).

#include <cstdint>

namespace kh2coop {

void GrabShareInit(bool host);                   // once the role is known (called from HostWorldInit)
void GrabShareSetRole(bool host);                // the role changed while co-op is off (docs/ONLINE_INGAME.md)
void GrabShareFrame();                           // every frame while co-op is active, on the game thread
void GrabShareScopeWatch();                      // every frame (co-op on or off): a boss's scope view running here
void GrabShareOnPacket(const char* buf, int n);  // a "KH2B" packet arrived from the other PC
// Hook for script calls (world_census.cpp), runs before the game's own function. Returns true when the call must not
// run here because it was forwarded to the other PC instead.
bool GrabShareHolds(int table, int index, const std::uint64_t* args);
// Host: the running script asks whether its camera shot still runs, and that shot was handed to a friend whose game still shows
// it: the answer is yes (world_census.cpp).
bool GrabShareShotRuns(int table, int index);
// The running script asks whether a player's copy stands on a body that can move (the Groundshaker's back). A copy passes through
// everything and stands on nothing here: its player's game knows, and the answer is yes (world_census.cpp).
bool GrabShareOnBody(int table, int index, const std::uint64_t* args);
// Right after a script stopped everybody but itself and one player for a scene (the Berserker's hammer, a Gambler's game, Demyx's
// dance): the other players play on. The scene is that one player's (world_census.cpp).
void GrabShareAfterStopAll(int table, int index, const std::uint64_t* args);
// Host: an enemy is holding the friend's copy (grab motion, attached or hooked) and still has it. puppet.cpp then lets
// the script drive the copy's motion and position.
bool GrabShareCopyHeld();
// Host: the same question for any remote player's copy (with three or four players the extra copies count too).
bool GrabShareActorHeld(std::uintptr_t actor);
// Host: the hold on this copy is over now, whatever its motion still says (Final Xemnas drops a friend).
void GrabShareLetGo(std::uintptr_t copy);
// A script holds this player right now: by a hook, or by a grab motion that never fills the hook (Axel's duel).
bool GrabShareScriptHolds(std::uintptr_t player);
// Friend: the host's grab of our copy is playing on our Sora (a grab motion began after the last release and is
// younger than the hold limit). world_sync.cpp sends no hit claims meanwhile; the host counts those hits itself.
bool GrabShareOurSoraHeld();
// Host: the player this enemy hooked most recently in this room, as an actor (our Sora or a remote Sora copy), or 0.
// With live set, only while that player is still hooked, meaning the enemy holds them right now.
std::uintptr_t GrabShareHookedActor(std::uintptr_t grabber, bool live);
// Host: the enemy that hooked this player (our Sora or a remote copy) most recently in this room, while the player is
// still hooked, so the one holding them now; 0 when nobody holds them. aggro.cpp: the holder sees them as its player.
std::uintptr_t GrabShareHolderOf(std::uintptr_t player);
// Host: the player an ordinary enemy holds (noted by aggro.cpp each time its script runs), and the one it held up to a second and
// a half ago: its script goes on about them after the hold (the Gambler turns the loser into a die).
void GrabShareNoteHeld(std::uintptr_t enemy, std::uintptr_t player);
std::uintptr_t GrabShareJustHeldBy(std::uintptr_t enemy);
// Host: this enemy hooked our Sora or a friend's copy (trap_obj_hook or a grab) and that player is still hooked, so
// the enemy is holding someone (world_sync.cpp uses it so the friend's hits cannot kill the enemy meanwhile).
bool GrabShareHoldsPlayer(std::uintptr_t enemy);
// Host: the player this enemy holds right now (our Sora or a remote copy), by a hook no later enemy took over or by a grab of
// a copy that is still going on (a grab motion fills no hook); 0 when it holds nobody.
std::uintptr_t GrabShareCaptiveOf(std::uintptr_t enemy);
// Host: this boss's scope (Data Xigbar's sniper view) runs now, from its begin to its end (at most 75 s), whoever it is
// aimed at. aggro.cpp keeps the boss's player meanwhile, so the view and the shot go to the same player.
bool GrabShareScopeBusy(std::uintptr_t boss);
// Set our own Sora idle (STOP_ACTION + SET_ACTION 0, as UnstickOwnSora does) under a fault guard; false = it faulted.
bool GrabIdleOwnSora(std::uintptr_t sora);
// The game's actor free ran on this actor: what is kept under its address goes (the next actor can be built there).
void GrabShareForgetActor(std::uintptr_t actor);
// The party link: player id's game restarted. The host's record numbers start again (friend side, id 0 only).
void GrabShareOnPeerRestart(unsigned id);

}  // namespace kh2coop
