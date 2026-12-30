#pragma once
// Link watcher (implementation in link_watch.cpp): detects when the other player's game stops
// sending packets (closed, crashed, network down) and when it returns.

#include <cstdint>

namespace kh2coop {

constexpr std::uint32_t kSilenceLimitMs = 3000;         // co-op on: the other game counts as gone
constexpr std::uint32_t kSilenceLimitCoopOffMs = 5000;  // co-op off (a movie): only lobby packets, every 2 s

// The host is not in the game when it is gone or back at its title. A movie, a Gummi mission, a pause or a load is still
// there. Judged on the packets' age now: the polled state stands still while co-op is off.
constexpr bool HostHereRule(bool connected, std::uint32_t ageMs, bool coopOn, bool peerInMission, bool atTitle) {
    if (peerInMission) return connected;  // silent on purpose during a Gummi mission
    return !atTitle && ageMs < (coopOn ? kSilenceLimitMs : kSilenceLimitCoopOffMs);
}

// The room reload that brings a returned player's copy starts a running fight over, so it waits for the fight's end.
constexpr bool CopyReloadWaits(bool bossHere, bool missionRunning, bool inBattle) {
    return bossHere || missionRunning || inBattle;
}

void LinkGuardInit(bool host);     // called from NetLinkInit once the role is known
void LinkGuardSetRole(bool host);  // role changed (title screen only): remember it and go back to waiting
void LinkGuardFrame();             // called from OnFrame, after NetLinkFrame
bool LinkGuardLost();                   // true once the other game was connected and went quiet (also while playing on with Donald/Goofy)
// Friend: the host is there to answer our buttons (false: gone, at its title or never heard, so we play on alone). The one
// place that decides it; a busy host is only the host's to know.
bool LinkGuardHostHere();
bool LinkGuardHostAtTitle();            // friend: the host's newest pose says its game is at the title
void LinkGuardLeaveForPartyLoad();      // the host loaded: our game goes to its title (game_over, party_save)
void LinkGuardReturnToTitle();          // our player's own wish at Game Over; it stays in the party there
// Applies the player's pick while the other game is gone: 1 wait, 2 leave to the title screen,
// 3 play on with Donald and Goofy. Comes from the 'Connection lost' screen (link_menu.cpp) or from
// the debug command (tools/debug_cmd.py link).
void LinkGuardChoose(int choice);

}  // namespace kh2coop
