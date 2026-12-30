#pragma once
// When a player's copy is not drawn although the player is here.
// 1. The host is in a story scene that this game is not in: the scene moves the host's Sora to places that mean nothing in the
//    field, so the copy is not drawn until the scene ends. A reaction command with its own camera (Axel's duel) sets the same
//    flag, but there the host's Sora is in the field, held by the boss: he stays visible. So do Final Xemnas's throw and the
//    Twilight Thorn's grab. In a story scene the host's motion never comes from another file: 5,100 poses in 212 test logs.
// 2. The script that holds the player has hidden them: Final Xemnas ties the hidden Sora to Riku, whom the pad moves meanwhile.
//    The copy follows, so it stood inside Riku on the friend's screen. The name tag and a spectator's camera stay with them.
#include <cstdint>

namespace kh2coop::scene_away {

constexpr std::uint32_t kHiddenBit = 0x100;  // actor_field::kDrawFlags: trap_obj_hide (1/133) sets it, trap_obj_show clears it
constexpr std::uint64_t kAfterMs = 500;  // two games start a shared scene a moment apart

enum class Why { kNone, kScene, kHeld };

struct State {
    std::uintptr_t actor = 0;  // the copy whose owner is away
    std::uint64_t since = 0;
    bool hidden = false;  // set by the caller once the hide call has worked
    Why why = Why::kNone;
};

enum class Act { kNone, kHide, kShow };

constexpr int kHeldMotionFirst = 250, kHeldMotionLast = 399;  // what a grabber's file holds for the player it has

// otherFile: the motion is one of another file's (PeerPose::otherBank). 252 to 256 are the grabbers' without it too.
constexpr bool HeldByAScript(int motion, bool otherFile) {
    return motion >= kHeldMotionFirst && motion <= (otherFile ? kHeldMotionLast : 256);
}

// poseCurrent: the owner's pose is fresh and from this room, so its scene flag still says something.
// ownerHeld: a boss's script holds the owner (his motion is one of the grabber's file). ownerHidden: and has hidden them.
constexpr Why Away(bool ownerInScene, bool ownerHeld, bool ownerHidden, bool poseCurrent, bool viewerInScene) {
    if (!poseCurrent) return Why::kNone;
    if (ownerHidden) return Why::kHeld;
    return ownerInScene && !ownerHeld && !viewerInScene ? Why::kScene : Why::kNone;
}

constexpr bool Hides(const State& s, std::uintptr_t actor) { return s.hidden && actor == s.actor; }
constexpr bool HidesForScene(const State& s, std::uintptr_t actor) { return Hides(s, actor) && s.why == Why::kScene; }

// The state of this copy: its own, or a free one (one per player; a copy that is gone leaves its state until the next room).
template <int kCount>
State& StateOf(State (&states)[kCount], std::uintptr_t actor) {
    State* free = nullptr;
    for (State& s : states) {
        if (s.actor == actor) return s;
        if (!s.actor && !free) free = &s;
    }
    return free ? *free : states[0];
}

// Called for every copy. A copy that isn't away leaves another's timer alone.
inline Act Step(State& s, std::uintptr_t actor, Why why, std::uint64_t nowMs) {
    if (why == Why::kNone) {
        if (actor != s.actor) return Act::kNone;
        const bool wasHidden = s.hidden;
        s = State{};
        return wasHidden ? Act::kShow : Act::kNone;
    }
    if (actor != s.actor) s = State{actor, nowMs, false, why};
    s.why = why;
    return !s.hidden && (why == Why::kHeld || nowMs - s.since >= kAfterMs) ? Act::kHide : Act::kNone;
}

// A downed friend's camera left a standing player because their copy was hidden (`left`, -1 none): who to watch now.
// Back to them as soon as they can be watched again; `want` until then.
inline int WatchAfterHide(int& left, int want, bool leftWatchable) {
    if (left < 0 || !leftWatchable) return want;
    const int back = left;
    left = -1;
    return back;
}

}  // namespace kh2coop::scene_away
