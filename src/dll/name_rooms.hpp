#pragma once
// The rooms of the windows that lay a name out beside other text: the one table of letter caps. The DLL (link_menu.cpp)
// answers the text 'Sora' from it. The test tools parse the lines of kNameRooms below, so each entry stays on one line in
// this form.
//
// A window is listed by the return address of the call that asks for the name (a call of the game's name function
// exe+0x3E6090), as an offset from the exe base.
//   letters       the longest character name the window has room for (0 = no limit known): the Riku look's 'Sora Riku'
//                 is cut to the look's one-word name in a window that has less
//   playerLetters the longest player name (MY_NAME_IN_MENUS) the window has room for. A letter count, not a pixel
//                 width: 'W' is the widest letter, so an entry is only trusted after checking the window with ten capital W.
//                 A window that asks and is not listed here gets kMenuNameCap.
//   playerWidth   the most pixels (576p render, see MenuNameCodeWidth) of the player's name; 0 = kMenuNameWidth. Letters
//                 are not pixels: seven W overlap GET BONUS!'s title, so it has 100.
//                 The party card has 132: its name plate is only 142 px wide and the game centres the name, so eight W
//                 (144 px) would touch both frames; 132 keeps seven W at least 9 px clear.

#include <cstddef>
#include <cstdint>

#include "name_text.hpp"

namespace kh2coop {

// The most letters of the player's name any window gets (a longer name runs the party card into the next card, the
// Status row into 'LV' and GET BONUS! out of its frame; ten capitals fill the party card).
inline constexpr std::size_t kMenuNameCap = 10;

struct NameRoom {
  std::uintptr_t caller;      // return address of the call, as an offset from the exe base
  std::size_t letters;        // the longest character name this window has room for (0 = no limit known)
  std::size_t playerLetters;  // the longest player name (1..kMenuNameCap)
  std::size_t playerWidth;    // its widest, in pixels (0 = kMenuNameWidth)
  const char* window;         // what it is, for the logs
};

inline constexpr NameRoom kNameRooms[] = {
    {0x3ED9C0, 5, 5, 0, "LEVEL UP! (the builder exe+0x3ED7D0, called when the level goes up)"},
    {0x3EDAEA, 5, 5, 0, "LEVEL UP! (the same window, the second builder exe+0x3EDA60)"},
    {0x3EDB68, 0, 7, 100, "GET BONUS! (exe+0x3EDB20)"},
    {0x2FC432, 0, 10, 132, "the pause menu's party card"},
    {0x3534E0, 0, 10, 0, "the Status screen and the left-hand lists of Items, Abilities, Customize (one name call)"},
};

// The most characters of a character name the window has room for (0 = no limit known).
constexpr std::size_t NameRoomOf(std::uintptr_t callerRva) {
  for (const NameRoom& room : kNameRooms)
    if (room.caller == callerRva) return room.letters;
  return 0;
}

// The most letters of the player's name the window has room for: its own entry, else the generic cap.
constexpr std::size_t PlayerRoomOf(std::uintptr_t callerRva) {
  for (const NameRoom& room : kNameRooms)
    if (room.caller == callerRva) return room.playerLetters;
  return kMenuNameCap;
}

// The most pixels of the player's name the window has room for.
constexpr std::size_t PlayerWidthOf(std::uintptr_t callerRva) {
  for (const NameRoom& room : kNameRooms)
    if (room.caller == callerRva) return room.playerWidth != 0 ? room.playerWidth : kMenuNameWidth;
  return kMenuNameWidth;
}

}  // namespace kh2coop
