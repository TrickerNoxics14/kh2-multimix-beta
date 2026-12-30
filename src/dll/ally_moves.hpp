// What the host's Donald, Goofy or guest does, shown in the friends' games: see ally_moves.cpp.
#pragma once

#include <cstdint>

#include "copy_clock.hpp"

namespace kh2coop {
void AllyMovesInit(bool host);
void AllyMovesSetRole(bool host);
bool AllyMovesOn();
void AllyMovesFrame();                          // after HostWorldFrame
void AllyMovesOnPacket(const char* buf, int n);  // "KH26", from the host
// Host: a player's reaction command on an ally runs between these two calls; the action it starts is shown to everybody.
void AllyMovesCommand(bool runs);
// Is it an ally of ours (Donald, Goofy or the guest), not a player's copy?
bool AllyMovesIsAlly(std::uintptr_t actor);
// Host: our ally of that object id that our own game drives; 0 = none.
std::uintptr_t AllyMovesOurs(std::uint32_t objectId);
// The same by its place in the party (0 or 1), and the friend's: the host's ally of that object id that we only show.
constexpr int kAllyPlaces = 2;
std::uintptr_t AllyMovesOursAt(int place);
std::uintptr_t AllyMovesShown(std::uint32_t objectId);
std::uint32_t AllyMovesObjectId(std::uintptr_t actor);
// Friend: where the host's ally stands in `motion` at that time of the host's clock; NaN when not known.
float AllyClipTime(std::uint32_t objectId, int motion, std::uint32_t hostMs);
// Friend: may this mirrored ally start `motion`? Only when the script of the host's ability asks for it.
bool AllyMovesLetMotion(std::uintptr_t actor, int motion);
// Friend: does the ability this ally was told to do still wait for the ground?
bool AllyMovesWaits(std::uintptr_t actor);
// Friend: true while the script's animation stays, because the host's picture is not there yet (at most 250 ms).
bool AllyMovesKeepMotion(std::uintptr_t actor, int hostMotion, float hostTime, int& last, copy_clock::ClockState& clock);
}
