#pragma once
// One helper writes every "desync:" line (format and limits live in desync_rules.hpp).
// Game thread only, like LogLine callers; no locks.
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>

#include "desync_rules.hpp"

namespace kh2coop {

// Reads the room and the frame itself, applies the limiter, writes the line with LogLine and keeps the counts.
// ownerPlayer: 0 = host (P1), n = player n+1.
void DesyncNote(desync::Domain what, const char* key, const char* ours, const char* theirs, int ownerPlayer,
                std::uint32_t ageMs);
// Call every frame per compared value; true once when an open difference outlives its grace time.
// Then call DesyncNote. roomInstance changes whenever the room (re)loads.
bool DesyncDiffers(desync::Domain what, const char* key, bool differs, std::uint32_t roomInstance,
                   std::uint32_t& ageMsOut);
unsigned DesyncTotal();
// Copies the last desync line (empty string and false when there is none).
bool DesyncLastLine(char* out, std::size_t cap);
// True when a compare of actors may run: the room is loaded (exe+0x9BA8D0 != 0), no load barrier is holding this game and
// no story cutscene (exe+0xB65210 == 3) or in-field event plays (duringScene = true skips those two, for the scene domain).
bool DesyncGateOpen(bool duringScene = false);
// The same for values no event script moves (room, story, stock, key items, chests): an event does not close it.
bool DesyncDataGateOpen();
// Our room instance counter (changes after every finished load): pass it to DesyncDiffers.
std::uint32_t DesyncRoomInstance();
// Once per frame: writes the held-back summary line when one is due, even after the flood stopped.
void DesyncFrame();
// Milliseconds since the last desync line was written (0xFFFFFFFF when none).
std::uint32_t DesyncLastAgeMs();

// One compared value whose differing place can move (the first differing byte of a table): keeps the key of the open
// difference so it is closed when the place changes or the values agree again. Update(nullptr key) = they agree.
class DesyncSlot {
public:
    // True once when the open difference outlives its grace time; then call DesyncNote with Key().
    bool Update(desync::Domain what, const char* newKey, std::uint32_t roomInstance, std::uint32_t& ageMsOut) {
        ageMsOut = 0;
        if (key_[0] && (!newKey || std::strcmp(key_, newKey) != 0)) {
            std::uint32_t ignored = 0;
            DesyncDiffers(what, key_, false, roomInstance, ignored);
            key_[0] = 0;
        }
        if (!newKey) return false;
        if (!key_[0]) std::snprintf(key_, sizeof key_, "%s", newKey);
        return DesyncDiffers(what, key_, true, roomInstance, ageMsOut);
    }
    const char* Key() const { return key_; }

private:
    char key_[48] = "";
};

}  // namespace kh2coop
