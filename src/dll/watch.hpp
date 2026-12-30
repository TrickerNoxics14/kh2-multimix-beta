#pragma once
// Debug-register watcher: tallies the instructions that store to chosen enemy
// actor fields (KH2COOP_WATCH) or touch one global (KH2COOP_READWATCH).
// Completely inactive unless one of those environment variables is set.

#include <cstdint>

namespace kh2coop {

void DebugWatchInit();                                // from OnInit
void DebugWatchOnEnemyUpdate(std::uintptr_t actor);   // from the entity update hook, team-2 actors, game thread
void DebugWatchFrame();                               // from OnFrame (game thread)
extern volatile bool g_swapActive;               // aggro.cpp: the player pointer is swapped right now

}  // namespace kh2coop
