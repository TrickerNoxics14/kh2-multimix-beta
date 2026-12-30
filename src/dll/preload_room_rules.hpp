#pragma once

// The other players' bodies and Keyblades are asked for with the room's preload, on top of what the game loads for us.
// They are left out under the same two rules as our other preload extras (eternal_session.cpp): a Drive Form of ours is
// worn, or the file heap has no room for them and the game's top blocks (heap_guard.hpp). Left out, the others are
// plain Sora holding our Keyblade until the next room. Plain Sora is a load of its own when our look isn't plain, so
// bodies are swapped only where that loads fewer of them. Pure; tools/test_preload_room.cpp.
#include <cstdint>

namespace kh2coop {
namespace preload_room {

constexpr std::uint64_t kBodyBytes = 2560ull << 10;   // one body's files (form_look.cpp kLookBytes)
constexpr std::uint64_t kBladeBytes = 1024ull << 10;  // one Keyblade's (form_look.cpp's second Keyblade)

// Another player's look. needsPlain: a body character or dual wield, which plays on plain Sora's motion set.
struct Look {
    unsigned object;
    bool needsPlain;
};

// The object another player's actor is built from: theirs, or the plain one while theirs was left out. A look that is
// our own came in with our body.
inline unsigned Shown(unsigned theirs, unsigned own, unsigned plain, bool leftOut) {
    return leftOut && theirs != own ? plain : theirs;
}

// The bodies the preload asks for besides our own (character_skin.cpp AskFiles).
inline unsigned ExtraBodies(unsigned own, bool ownNeedsPlain, unsigned plain, const Look* others, unsigned count,
                            bool leftOut) {
    bool wantPlain = ownNeedsPlain;
    unsigned bodies = 0;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned shown = Shown(others[i].object, own, plain, leftOut);
        if (shown == others[i].object && others[i].needsPlain) wantPlain = true;
        if (shown == own) continue;
        if (shown == plain) {
            wantPlain = true;
            continue;
        }
        bool asked = false;
        for (unsigned j = 0; j < i; ++j) asked = asked || others[j].object == shown;
        if (!asked) ++bodies;
    }
    return bodies + (wantPlain && own != plain ? 1 : 0);
}

enum class Others { Ask, DriveWorn, NoRoom };

struct Answer {
    Others why;
    bool bodiesOut, bladesOut;
};

// bodiesAsked / bodiesLeft: ExtraBodies with the others' looks and with them swapped for the plain one.
inline Answer Decide(unsigned bodiesAsked, unsigned bodiesLeft, unsigned blades, bool driveWorn, bool roomKnown,
                     long long room, std::uint64_t reserve) {
    const bool swap = bodiesLeft < bodiesAsked;
    Others why = Others::Ask;
    if (swap || blades != 0) {
        const std::uint64_t need = bodiesAsked * kBodyBytes + blades * kBladeBytes + reserve;
        if (driveWorn) why = Others::DriveWorn;
        else if (roomKnown && room < static_cast<long long>(need)) why = Others::NoRoom;
    }
    const bool out = why != Others::Ask;
    return {why, out && swap, out && blades != 0};
}

}  // namespace preload_room
}  // namespace kh2coop
