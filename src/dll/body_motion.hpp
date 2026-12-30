#pragma once
// A body character's moves (playable Riku; see body_motion.cpp).

#include <cstdint>

#include "motion_life.hpp"

namespace kh2coop {

void BodyMotionInit();   // hooks the motion setter's guard
void BodyMotionFrame();  // each co-op frame: every body character's actor gets its composite motion set
// Is the motion object behind a motion of this BAR (the Limit file) alive? Probes the entry `motionId`, then the first
// entries that give an answer. Dead only for a destroyed object (abstract kn::Motion vtable or a _purecall slot the setter
// calls). *vtableOut gets the vtable read (0 when none). Reads memory under its own __try.
// Our own composite motion set (dual-wield Roxas, Riku) lives in one VirtualAlloc'd region, and the game's motion
// controller +0x160 (the second motion set, never a file place) points into it. lo = hi = 0 before the region exists.
bool IsCompositeAddress(std::uintptr_t p);
void CompositeRegion(std::uintptr_t& lo, std::uintptr_t& hi);
motion_life::Life BodyMotionBarLife(std::uintptr_t bar, int motionId, std::uintptr_t* vtableOut);

}  // namespace kh2coop
