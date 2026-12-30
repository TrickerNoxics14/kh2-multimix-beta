#pragma once
// Title Screen Skip (the "Title Screen Skip.lua" LuaBackend mod by KSX, built in; see title_skip.cpp).
// On by default; TITLE_SKIP=0 (kh2coop_player.ini, the CO-OP CONFIG "Game mods" page, or the environment) turns it off.

namespace kh2coop {

void TitleSkipInit();  // from OnInit, before TitleRowsInit

}  // namespace kh2coop
