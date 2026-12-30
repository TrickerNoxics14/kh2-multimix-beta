#pragma once
// Infinite Health + Drive (the "invincibility.lua" LuaBackend mod by JS, built in; see invincibility.cpp).
// KH2COOP_INVINCIBLE=1 turns it on; the launchers set it from --invincible (off by default in the DLL).

namespace kh2coop {

void InvincibilityFrame();  // from OnFrame (every frame; does nothing unless switched on)

}  // namespace kh2coop
