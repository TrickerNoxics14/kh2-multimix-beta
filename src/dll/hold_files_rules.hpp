// When does the hold "an ended Keyblade of ours waits for its deletion" end? (pure rules, no game access). The game
// deletes an ended weapon a few frames later; until then our files stay where they are (no drop, no new request, no file
// shuffle). The hold ends when the blade it was set for is gone, never before a floor of 150 ms and 4 game frames, never
// later than the cap. A fixed wait instead would make our own Drive start slow whenever a released look wore a
// two-Keyblade form.
#pragma once

#include <cstdint>

namespace kh2coop::hold_files {

constexpr std::uint64_t kCapMs = 500;    // the longest a hold lasts (a blade the game never deletes)
constexpr std::uint64_t kFloorMs = 150;  // not before this long after the end (the renderer crash came 35 ms after it)
constexpr unsigned kMinFrames = 4;       // ... and not before this many game frames (a stalled frame is not 150 ms)
constexpr unsigned kTrackedBlades = 2;   // blades a hold follows; more = cap only
constexpr std::uint64_t kPastCapPollMs = 3000;  // after the cap the blades are still read for the log, this long

// True once the hold set at heldAt is over. slackMs is added to the cap only (the Drive start's +100 ms);
// early false = the cap alone ends it. heldAt == 0: no hold.
inline bool HoldOver(std::uint64_t now, std::uint64_t heldAt, std::uint64_t slackMs, bool early, bool bladesAlive,
                     unsigned framesSince) {
    if (heldAt == 0) return true;
    if (now >= heldAt + kCapMs + slackMs) return true;
    if (!early) return false;
    return now >= heldAt + kFloorMs && framesSince >= kMinFrames && !bladesAlive;
}

// After the cap (the hold is over, FilesHeld() is false whatever the blade does) the tracked blades are still polled so
// the log can say when the game finally deleted one: a Final Form blade can live 855 ms, past the 600 ms of a Drive start.
// Log only: the hold itself never reads the result.
inline bool PastCapPoll(std::uint64_t now, std::uint64_t heldAt, bool enabled) {
    return enabled && heldAt != 0 && now >= heldAt + kCapMs && now < heldAt + kPastCapPollMs;
}

// Are the blades the hold was set for still alive? Only those: a long-lived blade the game took off a copy (another
// hold's) must not keep this one. More blades than the hold can track: alive (the cap decides).
inline bool TrackedAlive(const bool* alive, unsigned count, bool overflow) {
    if (overflow) return true;
    for (unsigned i = 0; i < count; ++i)
        if (alive[i]) return true;
    return false;
}

// One blade, from non-mutating reads. A read fault counts as alive. An address reused by another actor (other render
// instance or object) is a different actor: this blade is gone.
inline bool BladeAlive(bool readFault, bool onActorList, bool sameInstance, bool sameObject) {
    if (readFault) return true;
    return onActorList && sameInstance && sameObject;
}

}  // namespace kh2coop::hold_files
