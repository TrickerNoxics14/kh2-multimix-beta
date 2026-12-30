#pragma once
// Limit files preload ("limitpreload" lane, stage 1 of the corrected design in coop-anything/local/progress/sync/designs/
// limits.md): every game says rarely which Limit files its player has ("KH2k" packet: their paths), and every
// other game preloads them while it is idle, so the motions of a friend's Limit find their file on the copies (a game
// loads a Limit's files only for the rows of its own player). Pure rules: limit_file.hpp.
// Asking, sending our list and the log lines are always on while co-op is.

#include <cstdint>

namespace kh2coop {

void LimitPreloadInit();  // from LimitShareInit
// Every frame (game thread). own = our Limit is running, remote = another player's Limit runs in our room.
void LimitPreloadFrame(bool own, bool remote, std::uint32_t summonState);
void LimitPreloadOnPacket(const char* buf, int n);  // a "KH2k" packet
// A friend's Limit event was dropped for a missing file (motion_mirror PlayEvent): counts it and writes a short text
// (" ; preload on|OFF, friends announced N file(s): paths") for the skip line.
void LimitPreloadNoteNoFile(char* text, int cap);

}  // namespace kh2coop
