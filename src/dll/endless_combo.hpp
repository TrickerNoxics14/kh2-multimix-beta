#pragma once
// Endless Void's ability, "Berserking" ("Endless Combo" in the code's names):
// while our own Sora holds Endless Void, a ground or air combo never ends on its own, at any MP; when the enemy he is
// hitting is at its last HP, the next attack is a finisher, so a boss can be finished.

#include <cstdint>

namespace kh2coop {

void EndlessComboInit();  // OnInit, after EndlessVoidInit: hooks the game's combo-end tests exe+0x3D7780 / 0x3D7850
// From the hit apply hook (puppet.cpp OnApplyHit): `attacker` (the hit's +0x10 handle, resolved) just hit `victim`.
void EndlessComboNoteHit(std::uintptr_t attacker, std::uintptr_t victim);

enum class ComboVerdict { Original, Continue, Finish };

}  // namespace kh2coop
