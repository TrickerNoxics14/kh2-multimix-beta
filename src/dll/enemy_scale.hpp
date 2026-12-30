#pragma once
// Enemies scale with the party size: extra HP per player beyond the first (ENEMY_SCALE in the
// host's kh2coop_player.ini, percent per player, 0 = off), followed by every game. See enemy_scale.cpp.

#include <cstdint>

namespace kh2coop {

void EnemyScaleInit(bool host);                    // from the world sync init, once the role is known
void EnemyScaleSetRole(bool host);                 // the role changed
void EnemyScaleSeen(std::uintptr_t actor);         // an enemy (team 2) after its update (game thread)
void EnemyScaleFrame();                            // each co-op frame (game thread)
void EnemyScaleAloneFrame();                       // each frame with co-op off: our own rule, counted once
void EnemyScaleOnPacket(const char* buf, int n);   // a "KH2s" packet from the host

}  // namespace kh2coop
