#pragma once
// Shows the other player's die or card on the copy we draw of them (see stand_in.cpp).

#include <cstdint>

#include "puppet.hpp"

namespace kh2coop {

// From ProxyFrame (game thread), once a frame before the SubstituteFrame calls: the setting and our own capture.
void SubstituteTick(bool roomGone);
// From ProxyFrame, once a frame for every other player (by player id): the copy of that player (0 none), their last
// pose (null when stale or elsewhere), and whether the room has changed or is loading, since its actors are gone by then.
void SubstituteFrame(int player, std::uintptr_t copy, const PeerPose* pose, bool roomGone);
// Called from the SpawnTask hook in spawn_sync.cpp; builds the requested body using the game's actor factory.
void SubstituteSpawnStep();
// Called from grab_sync.cpp: a boss's trap_player_capture_form (1/242) is currently capturing our own player (the die or card).
void SubstituteOurCapture();
// Used for our pose packet: our player is captured right now, from that call until its body is restored to what it was before.
bool SubstituteWeAreCaptured();
// Shows or hides an actor through the game's own script call (the one used for the stand-in above).
bool StandInShowActor(std::uintptr_t actor, bool show);
// Brings an actor back that a script faded out, at once (trap_sysobj_fadein). Its body stays hidden while a stand-in hides it.
void StandInFadeIn(std::uintptr_t actor);
// This actor is a player's copy that a stand-in hid (the player's die or card shows in its place): nothing else may show
// it again until the stand-in lets go (StandDown shows it then).
bool StandInHidesCopy(std::uintptr_t actor);
// The actor is still on the game's actor chain.
bool StandInActorLive(std::uintptr_t actor);

}  // namespace kh2coop
