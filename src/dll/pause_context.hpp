#pragma once

namespace kh2coop {
// Logs the game's menu and pause state (menu, pause list, player actor and weapons, input block) for the crash log's
// command-lookup checks (crash_log.cpp). Read-only; a fault while reading is caught and logged.
void LogPauseContext(const char* reason);
}  // namespace kh2coop
