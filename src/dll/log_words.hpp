// Wording for log lines and notices that name "the other player". With 3 or more players a fixed 2-player sentence is
// wrong ("the other player is still up" with two friends up). Pure text: log only, no rule.
#pragma once

namespace kh2coop {

// players = NetLinkPlayerCount(); 2 keeps the old words.
inline const char* OtherUpWords(unsigned players) { return players > 2 ? "other players are still up" : "the other player is still up"; }
inline const char* OtherDownWords(unsigned players) { return players > 2 ? "other players are down" : "the other player is down"; }
inline const char* AllDownWords(unsigned players) { return players > 2 ? "all players are down: Game Over" : "both players are down: Game Over"; }
inline const char* AllAtGameOverWords(unsigned players) { return players > 2 ? "all players are at Game Over" : "both players are at Game Over"; }

}  // namespace kh2coop
