#pragma once
// The ready system in the menu the game opens by itself before a fight (ready_menu.cpp, docs/READY_MENU.md; its rules:
// ready_rules.hpp). KH2COOP_READY_MENU=0 switches it off.

#include <cstdint>

namespace kh2coop {

void ReadyMenuInit();                            // once, with the other modules
void ReadyMenuFrame();                           // every co-op frame (game thread)
void ReadyMenuOnPacket(const char* buf, int n);  // a "KH25" packet: a friend's seat, or the host's table
// The list input of every menu goes through here (native_config.cpp's hook on exe+0x2F9440): what the game gets.
int ReadyMenuEvent(std::uintptr_t list, int event);
bool ReadyMenuArmed();          // the menu a scene's end opens is on its way or up, alone or not
bool ReadyMenuClosing();                         // our menu closes now because everybody goes on
const std::uint8_t* ReadyMenuMessage(int id);    // our texts (link_menu.cpp's hook on the game's message lookup)

}  // namespace kh2coop
