#pragma once
// A magic carpet, light cycle, sled or balloon of their own for every other player's Sora on a ride (see ride_twin.cpp).

#include <cstdint>

namespace kh2coop {

using RideSpawnFn = std::uintptr_t(__fastcall*)(std::uint32_t*, std::uintptr_t);

void RideTwinInit();
// From the spawn hook (solo_copy.cpp): the room's carpet, bike, sled or balloon. Makes one more for each of `others` players, then ours.
std::uintptr_t RideTwinSpawn(std::uint32_t* record, std::uintptr_t group, RideSpawnFn spawn, int others);
// From the spawn hook, for the Soras of the other players on a ride: Begin before the first (always, ride or not),
// Building around each one's spawn, Rider with the result (n-th other player).
void RideTwinBegin();
void RideTwinBuilding(bool on);
// The game took this actor away: the next one can be built at its address, our own Sora too once we play on alone.
void RideTwinForget(std::uintptr_t actor);
void RideTwinRider(int n, std::uintptr_t actor);
// Our own Sora where the game's player is somebody else (Balloon Bounce: Pooh, on Sora's head); 0 everywhere else.
void RideTwinSetOwnSora(std::uint32_t object, std::uintptr_t actor);  // from the spawn hook
std::uintptr_t RideTwinOwnSora();
// The Sora this carpet belongs to while the game updates it, 0 when it isn't one of ours to steer.
std::uintptr_t RideTwinRiderOf(std::uintptr_t vehicle);
std::uintptr_t RideTwinOf(std::uintptr_t rider);  // the other way round
bool RideTwinIsOurs(std::uintptr_t vehicle);      // the one our own Sora rides, while others have theirs
// Around the whole update of an actor (puppet.cpp): the moves of another player's Sora play on its own carpet.
// Before returns what After takes.
std::uintptr_t RideTwinBefore(std::uintptr_t actor);
void RideTwinAfter(std::uintptr_t actor, std::uintptr_t ours);

}  // namespace kh2coop
