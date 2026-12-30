#pragma once
// The hit bursts of a player's own Limit and of the host's enemies, shown in the other games.

#include <cstdint>

namespace kh2coop {

// From OnInit: hooks the game's hit-burst helper exe+0x3F6410 (KH2COOP_HIT_FX_MIRROR=0: nothing).
void HitFxMirrorInit();
// A "KH2x" packet from the link (game thread): another player's hit burst, made here at the same place.
void HitFxMirrorOnPacket(const char* buf, int n);
// Friend: the host's enemy hit somebody there; our copy of it lights the same flash (world_mirror.cpp, its caller, guards it).
void HitFxMirrorEnemyFlash(std::uintptr_t enemy, std::uint64_t mask, const float place[3], const float turn[2]);
// Every frame (game thread): bursts that arrived before their effect group was here are tried again (400 ms).
void HitFxMirrorFrame();

}  // namespace kh2coop
