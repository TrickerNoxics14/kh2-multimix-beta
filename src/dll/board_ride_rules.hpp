#pragma once

// A riding player's skateboard on their copy (board_ride.cpp): the decisions, without the game.
#include <cstdint>

namespace kh2coop::board_ride {

// The avatar packet's "grounded" byte: bit 0 on the ground, bit 1 riding a skateboard, bit 2 an event (a scene or a camera shot)
// runs in that player's game (grab_orphan_rules.hpp, Shot), bit 3 stands on a body that can move (a boss's back, a platform),
// bit 4 the script that holds that player has hidden them (scene_away_rules.hpp).
constexpr std::uint8_t PoseByte(bool airborne, bool riding, bool event, bool onBody, bool hidden) {
    return static_cast<std::uint8_t>((airborne ? 0 : 1) | (riding ? 2 : 0) | (event ? 4 : 0) | (onBody ? 8 : 0) | (hidden ? 16 : 0));
}
constexpr bool OnGround(std::uint8_t byte) { return (byte & 1) != 0; }
constexpr bool Rides(std::uint8_t byte) { return (byte & 2) != 0; }
constexpr bool EventRuns(std::uint8_t byte) { return (byte & 4) != 0; }
constexpr bool OnBody(std::uint8_t byte) { return (byte & 8) != 0; }
constexpr bool HiddenWhileHeld(std::uint8_t byte) { return (byte & 16) != 0; }

struct Seen {
    bool copy;        // that player's copy is here, with a fresh pose of this room
    bool rides;       // their pose says they ride
    bool downed;
    bool captured;    // a boss holds them: the copy is hidden
    bool boardHere;   // a skateboard of our own game is live in this room, so its files are in
    bool factoryOk;   // the game's actor factory is the build we know
    bool makeFailed;  // the factory made nothing for this player in this room
    bool made;        // we made this player's board in this room and it is live
    bool onCopy;      // that board is shown and attached to this copy
};

enum class Act { Nothing, Make, Attach, Keep, Drop };

constexpr bool Wanted(const Seen& s) { return s.copy && s.rides && !s.downed && !s.captured; }

constexpr Act Decide(const Seen& s) {
    if (!Wanted(s)) return s.made && s.onCopy ? Act::Drop : Act::Nothing;
    if (!s.made) return s.boardHere && s.factoryOk && !s.makeFailed ? Act::Make : Act::Nothing;
    return s.onCopy ? Act::Keep : Act::Attach;
}

// Why a riding copy gets no board (null when nothing is missing).
constexpr const char* Missing(const Seen& s) {
    if (!Wanted(s) || s.made) return nullptr;
    if (!s.boardHere) return "no skateboard of this game is in the room";
    if (!s.factoryOk) return "the actor factory didn't match at start";
    if (s.makeFailed) return "the factory made nothing";
    return nullptr;
}

// A move of the ride (a push, a jump, a trick: motions 253 on) sits in the board's own motion set; the board itself then plays the
// same number less kBoardLess. Nothing announces it, only the rider's pose shows it: played when the copy shows another one, and
// again when its owner's clock fell back (the same trick twice, or a loop coming round, which keeps the two in step).
constexpr int kBoardLess = 101;
constexpr float kAgainFrames = 5.0f;  // two poses out of order are a frame or two apart
constexpr bool PlayMove(bool shown, float lastTime, float time) { return !shown || time + kAgainFrames < lastTime; }

}  // namespace kh2coop::board_ride
