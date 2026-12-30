#pragma once
// The save point menu's Character row (pick who you play as and how you look) and its Online row (see save_look.cpp).

#include <cstdint>

namespace kh2coop {

void SaveLookInit();   // hooks the save menu's first list
void SaveLookFrame();  // each co-op frame: after a pick, reloads our room and puts us back at the save point
// Our texts for the message lookup exe+0x3AD9A0 (link_menu.cpp's hook), null for any other id.
const std::uint8_t* SaveLookMessage(int id);

}  // namespace kh2coop
