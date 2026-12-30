#pragma once
// A body character's command menu (playable Riku; see body_commands.cpp).

#include <cstdint>

namespace kh2coop {

void BodyCommandsInit();  // Limit in Drive's place, his moves on the Magic page
// puppet.cpp's execute hook: one of his moves picked on the Magic page. Returns the command to execute in its place
// (an Attack whose first swing becomes the move's motion), or null when it isn't one; refused: execute nothing.
const std::uint16_t* BodyCommandInstead(std::uintptr_t menu, const std::uint16_t* command, bool& refused);
void BodyCommandExecuted(bool ok);  // after that execute: false drops the move
// puppet.cpp's motion hook: the picked move's motion in place of its Attack's first swing (and its MP paid); a blocked
// swing drops the move.
int BodyMotionOverride(std::uintptr_t actor, int motion, bool blocked);

}  // namespace kh2coop
