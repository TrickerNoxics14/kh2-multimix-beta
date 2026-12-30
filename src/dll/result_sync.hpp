#pragma once
// A mission's Retry / Quit chosen by the leader for every game (result_sync.cpp). RESULT_SYNC=0 turns it off.

#include <cstdint>

namespace kh2coop {

// A friend's own Retry / Quit waits for the leader's, unless a pick of the leader's was given up in this visit of the
// room (the leader has already chosen and sends no other).
constexpr bool OwnResultRefused(bool leaderHere, bool gaveUp, std::uint32_t roomsAtGiveUp, std::uint32_t roomsNow) {
    return leaderHere && !(gaveUp && roomsAtGiveUp == roomsNow);
}

void ResultSyncInit(bool host);                   // from NetLinkInit
void ResultSyncSetRole(bool host);                // role change at the title (co-op off)
void ResultSyncOnPacket(const char* buf, int n);  // a "KH2r" packet from the leader
void ResultSyncFrame();                           // from OnFrame (game thread, co-op on)
std::uint32_t ResultSyncMission();                // which mission runs (0: none)
bool ResultSyncOwnAllowed();                      // friend: our own Retry / Quit counts (the leader is gone, or its pick was given up)
bool ResultSyncPressing(int kind);                // friend: the leader's pick is on its way through our list
bool ResultSyncDebugPressing();                   // the debug pick is on its way: it needs no vote
// Debug command 39 (resultpick <3|4>): our player picks Retry / Quit now, as from a mission's menu (game thread).
void ResultSyncDebugPick(int kind);

}  // namespace kh2coop
