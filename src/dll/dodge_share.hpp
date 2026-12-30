#pragma once
#include <cstdint>
// Host: several players save themselves from the same attack at once (Reversal, rc_rules::RcSavesItsPlayer): each one's
// dodge keeps its own goal and speed in the boss's script (own_words.hpp).

namespace kh2coop {

// Around the boss's script taking `user`'s press of such a command (game thread).
void DodgeShareBegins(std::uintptr_t boss, std::uintptr_t user);
void DodgeShareEnds();
// Around one step of the script that holds `actor` (exe+0x3D7280, puppet.cpp).
void HeldStepBegins(std::uintptr_t actor);
void HeldStepEnds(std::uintptr_t actor);
// The player whose hold runs its step right now (0 = none): what the script does then is for them.
std::uintptr_t HeldStepActor();

}  // namespace kh2coop
