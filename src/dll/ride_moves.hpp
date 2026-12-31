#pragma once
// The moves another player makes with its own glider in the ship fight (The World That Never Was): Drain and Laser.

#include <cstdint>

namespace kh2coop {

void RideMovesOurs(std::uintptr_t ride, std::uint32_t command);  // our own player just ran this command on its own glider
void RideMovesOnPacket(const char* buf, int n);
void RideMovesFrame();
// The ship fight's laser is not on offer from this glider: it is another player's, or somebody's laser is still running.
bool RideMovesHoldLaser(std::uintptr_t ride);

}  // namespace kh2coop
