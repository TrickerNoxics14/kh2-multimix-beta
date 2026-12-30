// An actor that dies inside its own update lets go of the actors attached to it. Rules: dead_parent_rules.hpp.
#pragma once
#include <cstdint>

namespace kh2coop::dead_parent {

void DeadParentInit();                                // from OnInit: logs that the guard is on
void DeadParentAfterUpdate(std::uintptr_t actor);     // from the per-entity update hook, right after the game's own update of `actor`

}  // namespace kh2coop::dead_parent
