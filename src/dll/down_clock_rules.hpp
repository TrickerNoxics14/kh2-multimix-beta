// The clock a down is counted with (downed.cpp: the calm after a fight, how long nobody is here to help, the protection after getting up).
// Pure rules, tested by tools/test_down_clock_rules.cpp without the game.
#pragma once

namespace kh2coop::down_clock {

constexpr unsigned kPerSecond = 60;

// The party's pause holds our own game: the fight stands still. Not a pause that only the host's game is in (outside a fight
// it stops nobody else), and not a downed player's own pause window (the fight goes on for the others).
constexpr bool Held(bool partyPaused, bool menuOpen) { return partyPaused && menuOpen; }

// How far the clock moves in one frame. frameTime is what the game itself counts for the frame, in 1/60 s and 6 at most: more
// than 1 on a slow PC, where the fight keeps its speed too. Anything else counts as one.
constexpr unsigned Step(float frameTime, bool held) {
    if (held) return 0;
    return frameTime >= 1.0f && frameTime <= 6.0f ? static_cast<unsigned>(frameTime) : 1u;
}

}  // namespace kh2coop::down_clock
