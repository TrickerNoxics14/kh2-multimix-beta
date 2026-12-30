#pragma once
// Eternal Session with the other player: a player who wears Riku (the body look) is Sora's Limit partner in the other
// games, so Session is on Sora's Limit page (see eternal_session.cpp).

#include <cstdint>

namespace kh2coop {

void EternalSessionInit();  // from OnInit, after ProxyInit
// The game's running Limit has this actor as a partner (the Limit's own motions are made for it).
bool EternalSessionLimitPartner(std::uintptr_t actor);
void EternalSessionOnPacket(const char* buf, int n);  // a "KH2e" packet
void EternalSessionFrame();                           // each co-op frame (game thread)
// The Riku player's game: the Sora player's Session with us runs (motion_mirror.cpp plays its Riku motions on our own).
bool EternalSessionMirroring();
bool EternalSessionFollows(unsigned playerId);  // that player runs the Session our own Riku is in
void EternalSessionPreload();
// The Riku player's game: our own Riku carries out this command (puppet.cpp): true = Dark Cannon, sent to the Sora game.
bool EternalSessionPlayerCommand(std::uint16_t command);
// The Riku player's game: Dark Cannon, the Sora game's Session's, is usable here (no Limit of ours, no allies).
bool EternalSessionOurCommand(std::uint16_t command);
// motion_mirror.cpp's Limit-motion call: Sora Riku plays Session from the converted riku.bar.
std::uintptr_t EternalSessionBarFor(std::uintptr_t bar, std::uintptr_t target);  // a room's preload (character_skin.cpp)

}  // namespace kh2coop
