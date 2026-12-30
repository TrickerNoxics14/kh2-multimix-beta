#pragma once
// Co-op in the pause menu: the game's Config has a ninth row, Co-op, under Game Mode. Confirm on it opens one page with the party, its rules, what only
// this player sees and, for the host, Invite a Friend: the same page as the title's Co-op Config (lobby_page.hpp). Back goes
// back to Config, Start closes the menu.
#include <cstdint>

namespace kh2coop {

void CoopMenuInit();
void CoopMenuFrame();  // every frame: the page goes when its menu closed under it
// The pause menu's list asks for its event (native_config.cpp): true while the page is up, with the page's answer instead.
bool CoopMenuTakes(std::uintptr_t list, int& event);
// What the game gets for the event all others have settled: the Co-op row's own, else as it is.
int CoopMenuAnswer(std::uintptr_t list, int event);
const std::uint8_t* CoopMenuMessage(int id);  // our row's help (0x7C00); null for any other id

}  // namespace kh2coop
