// A friend's Drive start in our game: their new look asked for in time, and the room darkened as in theirs (drive_start.cpp).
#pragma once

#include <cstdint>

namespace kh2coop {

void DriveStartInit();                      // from OnInit
void DriveStartFrame(bool roomTransition);  // every frame, before FormSkinFrame
void DriveStartOff();                       // co-op is off: a room we darkened gets its light back
// The form (1-6) whose start motion player `player` plays now, on the old body still; 0 when none.
int DriveStartForm(unsigned player);
std::uintptr_t DriveStartLight();  // the light we darken the room with for a friend; 0 = none

}  // namespace kh2coop
