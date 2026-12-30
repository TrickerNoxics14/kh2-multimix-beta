#pragma once
// A Drive Form or summon in either game sends the same companions away in both games, and they return once no one holds
// them anymore (see companion_sync.cpp). For Limits, see limit_sync.cpp.

#include <cstdint>

#include "summon_start_rules.hpp"

namespace kh2coop {

void AllyPlaceInit(bool host);                   // from HostWorldInit, once the role is known
void AllyPlaceSetRole(bool host);                // role changed while co-op is off
void AllyPlaceFrame();                           // from HostWorldFrame (game thread)
void AllyPlaceOnPacket(const char* buf, int n);  // a "KH2O" or "KH2S" packet from the other PC
void AllyPlaceDebugHold(int seconds);            // test only: report a Drive Form holding Goofy's place for that long
void AllyPlaceDebugGain(int hp);                 // test only: a friend sends +hp on its Donald to the host
// (puppet.cpp OnBuildMember) the game's bring-back asked to build this object while both friend-table cells
// were taken, so the build was refused; the place is built again once a cell is free and nothing holds it.
void AllyPlaceBuildRefused(int objectId, bool listWalk);  // listWalk: the build came from the bring-back's list walk (exe+0x400551)
// True when a refused build can be retried: the companion hooks are on, co-op is on and world sync's frame update runs
// (the retry is in it). Only then does the bring-back refuse a build (plain single-player keeps the game's behaviour).
bool AllyPlaceRetryRuns();
void AllyPlaceDebugRestart();                    // test only: our packets count from 1 again, as in a restarted game
// Friend side, for the HP hooks: true means this is our copy of a host's companion, whose HP and MP belong to the host (drop gains go here).
bool AllyPlaceHostOwns(std::uintptr_t actor);
// Friend side: a Cure or item from us (HP stat 0, MP stat 32) used on such a copy is sent to the host's game.
void AllyPlaceForwardGain(std::uintptr_t actor, int delta, int stat, int react);

// Per frame, for a companion whose own brain is skipped here: the stars over its head while it lies knocked out. The
// brain (exe+0x3C3660) shows them, together with its own get-up countdown, which stays the host's.
void AllyPlaceStars(std::uintptr_t actor);

// A friend told to leave can stay in its cell for good (LEAVING, fade finished), which stalls the summon start
// task (exe+0x3DE610 waits for both cells to be empty) and lets the bring-back build a second copy. The two cells as the
// last frame saw them (leavingForMs counts how long a cell was seen LEAVING with a finished fade).
void FriendCellViews(summon_start::CellView* cell0, summon_start::CellView* cell1);

// True when our own party Limit must not start now: another player's Drive Form or summon holds the place of a
// companion still in its cell (RemotePlaces & the cells' places) or a companion of ours is leaving (not a stuck cell). `why` gets the reason text; `mask` / `leaving` the facts (all optional).
// False while our own Limit runs (its partner stays); the callers exempt Eternal Session. Game thread.
bool AllyPlaceBlocksLimit(const char** why, unsigned* mask = nullptr, int* leaving = nullptr);

}  // namespace kh2coop
