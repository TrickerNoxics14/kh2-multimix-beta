#pragma once
// Companions on the host's side heal the other player's Sora copy (see companion_heal.cpp).

#include <cstdint>

namespace kh2coop {

void AllyHealInit(bool host);  // from NetLinkInit, once the role is known
void AllyHealSetRole(bool host);  // role chosen at run time (title menu); resets the module's state
// puppet.cpp, HookItemApply: `user` (a companion) chose this HP item for the copy; fires once per pick.
bool AllyHealItemForCopy(std::uintptr_t user, int* peer = nullptr);  // *peer: the copy's player (-1: two players)
bool AllyHealItemIsForCopy(std::uintptr_t user, int* peer);  // the same, only asked: the item has not landed yet
// puppet.cpp: a Cure or item used on the copy was just sent to the other player, who needs a moment to show it.
void AllyHealSentToCopy();

}  // namespace kh2coop
