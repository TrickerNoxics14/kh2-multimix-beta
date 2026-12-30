#pragma once
// Auto Atlantica (inspired by KSX's Auto Atlantica LuaBackend mod; this implementation is our own, from our own research).
// A hook on the music game's result decision; see auto_atlantica.cpp.
// On by default; AUTO_ATLANTICA=0 (kh2coop_player.ini, the CO-OP CONFIG "Game mods" page, or the environment) turns it off.

namespace kh2coop {

void AutoAtlanticaFrame();  // from OnFrame: installs the hook once (checks the exe bytes), then only logs rule changes

}  // namespace kh2coop
