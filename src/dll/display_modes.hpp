#pragma once
namespace kh2coop {
// The game's screen size list (exe+0x11C970, int ListScreenModes(graphics, float* out, int max, bool only16x9)): it
// asks Windows for the display modes of the screen its window is on (EnumDisplaySettingsA), keeps those of 800x600 or
// more (only 16:9 ones when asked), writes them as float pairs and returns how many. When none is left it calls itself
// again for every size, and when that finds none either it calls itself again, forever: the stack runs out and the
// game closes before its title (0xC00000FD, exe+0x11CB77 thousands of times on the stack). A virtual display that
// lists no modes does this (for example one left behind by a remote-desktop tool: its current mode still reads fine).
// The guard lets the game's own first and second try run; at the second try's own retry it writes the screen's current
// mode instead, so the game starts at the screen's size. Always on (co-op on or off); a screen that lists its modes
// never reaches it. KH2COOP_SCREEN_MODES_GUARD=0 turns it off.
// Testing: KH2COOP_TEST_NO_SCREEN_MODES=1 makes Windows' mode list empty for the game (EnumDisplaySettingsA fails for
// every mode number, the current mode still reads), the case above on any screen.
void DisplayModesInit();
}  // namespace kh2coop
