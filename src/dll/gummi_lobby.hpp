#pragma once
// Gummi missions together (see gummi_lobby.cpp): in the Gummi Menu each player picks a mission and a ship;
// in the hangar the friend's Start reads "Ready", and the host's Start launches only when the friend is ready on the
// same mission. Both games then launch together.

#include <cstdint>

namespace kh2coop {

void GummiLobbyInit(bool host);  // from NetLinkInit: hooks the hangar's last screen (gm::LASTCHECK)
void GummiLobbySetRole(bool host);  // role chosen at run time (title menu): stores it, clears the ready state and the peers
void GummiLobbyFrame();         // from OnFrame every frame (the Gummi Menu after a mission runs with co-op off)
// From the input hook (scene_guard.cpp, also while co-op is off), raw slot 0: true while this game is in the Gummi
// Menu (the World Map relay stands down there); holds back the presses the ready check doesn't let through and plays
// the host's launch.
bool GummiLobbyInput(std::uint8_t* pad);
void GummiLobbyOnPacket(const char* buf, int n);       // "KH2g": the other game's Gummi Menu state (also while co-op is off)
const std::uint8_t* GummiLobbyMessage(int id);         // the message lookup (link_menu.cpp): the mission list's note, or null
bool GummiLobbyOnReady();  // this game is on the hangar's READY screen (both ships picked; gummi_fly.cpp sends ours)

}  // namespace kh2coop
