#pragma once
// Mirrors a running mission from the host's game to the friend's: the host is the source of the clock, counters and
// gauges, and the friend's game shows them (implementation in mission_sync.cpp).

#include <cstdint>

namespace kh2coop {

void MissionShareInit(bool host);                   // called from HostWorldInit once the role is known
void MissionShareSetRole(bool host);                // role changed while co-op is off
void MissionShareFrame();                           // called from HostWorldFrame on the game thread
void MissionShareOnPeerRestart(unsigned playerId);  // that player's game restarted or a new one took its place
void MissionShareOnPacket(const char* buf, int n);  // handles a "KH2N" packet from the host (friend side)
// Friend side: the host's game runs the same mission in this room (a short silence included).
bool MissionShareHostOwnsHere();
// Each player plays a whole round of their own here: nothing of it is shared, its end neither (mission_rules::IsOwnRound).
bool MissionShareOwnRound();
// Host side: a friend's game is about to end our mission; logs it for a score-attack minigame.
void MissionShareNoteFriendEnd(const char* ending);
bool MissionShareRunningHere();  // a mission or minigame object is live in our game now
bool MissionShareFinishedHere();  // ... and it is over: FINISH, and its Retry / Quit menu if it has one
bool MissionShareRunHere();      // ... and it is a run (a minigame, a clock, a count or gauge): a newcomer waits until it is over
// Friend side, called from the script call thunks (world_census.cpp): returns true when one of our scripts' mission
// value calls (set, or add to a count or gauge) should be skipped, because the host's values count here.
bool MissionShareHolds(int table, int index, const std::uint64_t* args);
// Covers mission calls handled by this module or scene_sync.cpp (values, their getters, the endings). The host's log
// of unsent calls leaves these out.
bool MissionShareCovers(int table, int index);
// The host's or a friend's player carried out `command`, which starts this mission: the game tells only the presser's own
// room scripts (signal 31), and the mission shows its clock and counts on that word. No effect once they are shown.
void MissionShareCommandStarted(int command);
void MissionShareDebugSignal(int signal, int arg);  // debug: send that script signal in our game on the next frame

}  // namespace kh2coop
