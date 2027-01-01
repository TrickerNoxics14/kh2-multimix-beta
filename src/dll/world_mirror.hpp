#pragma once
// World mirror: the host's game runs every enemy's brain and the friend's game replays the visible results (see world_mirror.cpp).

#include <cstdint>

namespace kh2coop {

void EnemyReplayInit(bool host);                          // called by HostWorldInit once the role is known
void EnemyReplaySetRole(bool host);                       // the role changed while co-op was off
bool EnemyReplayWants(int table, int index);              // is this script call one the host forwards? (cheap test)
// Host: a script call from that set has just run (its arguments as the script passed them, plus its result if any).
void EnemyReplayOnTrap(int table, int index, const std::uint64_t* args, int argc, std::uint64_t result);
// Host: `enemy`'s attack landed on somebody and lit flash `mask` of its own effects there (hit_fx_mirror.cpp).
void EnemyReplayHitFlash(std::uintptr_t enemy, std::uint64_t mask, const float place[3], const float turn[2]);
// Host: one of its effects with these numbers runs, still fades or began less than sinceStartMs ago.
bool EnemyReplayRunsOne(std::uintptr_t enemy, int first, int last, std::uint64_t sinceStartMs);
void EnemyReplayOnPacket(const char* buf, int n);         // friend: a "KH2V" packet (script calls) arrived from the host
void EnemyReplayOnCopy(const char* buf, int n);           // friend: a "KH22" message: the same calls again, on the reliable link
void EnemyReplayOnRunning(const char* buf, int n);        // friend: a "KH2=" message: the effects that run at the host, after a gap
void EnemyReplayOnStatePacket(const char* buf, int n);    // friend: a "KH2Y" packet (effect and rotation states) arrived
// Friend side: our game follows a host whose enemy mirror packets arrived within the last 3 s (a mirrored room).
bool EnemyReplayFriendFollowsHost();
void EnemyReplayOnPeerRestart(unsigned id);               // player id's game restarted: the host's event numbers start again (id 0)
void EnemyReplayFrame();                                  // once per frame, from HostWorldFrame on the game thread

}  // namespace kh2coop
