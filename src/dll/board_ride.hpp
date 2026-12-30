#pragma once
// A riding player's skateboard on their copy (see board_ride.cpp).

#include <cstdint>

#include "puppet.hpp"

namespace kh2coop {

// world_sync.cpp, every update of a skateboard (F_TT010...) in our game.
void BoardRideNote(std::uintptr_t board, std::uint32_t objectId);
// Our own Sora is riding one (for our pose packet).
bool BoardRideOwn();
// From ProxyFrame, once a frame before the BoardRideFrame calls.
void BoardRideTick(bool roomGone);
// From ProxyFrame, once a frame for every other player: their copy (0 none) and pose (null when stale or elsewhere).
void BoardRideFrame(int player, std::uintptr_t copy, const PeerPose* pose);
// This copy's motion comes from its ride (board_ride.cpp): the pose's own motion must not be set over it.
bool BoardRideMoves(std::uintptr_t copy);
// Called from the SpawnTask hook in spawn_sync.cpp; builds the requested boards.
void BoardRideSpawnStep();

}  // namespace kh2coop
