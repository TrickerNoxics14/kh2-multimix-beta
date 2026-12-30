// When the other game is back, the Connection-lost screen is closed with injected Start presses. These are the pure rules
// (no game memory): when to press, how often, how many times, which presses are logged. One press is not enough: it can
// land in a pause menu that is still building.
#pragma once
#include <cstdint>

namespace kh2coop::link_menu_rules {

struct Config {
    std::uint64_t settleTicks;  // the menu byte must have been open this many frames before the first press
    std::uint64_t repeatTicks;  // frames between presses
    int pressLimit;             // presses before giving up (the player can still close it)
};

constexpr Config Fixed() { return {8, 20, 12}; }

enum class Act { None, Press };

struct Dismiss {
    bool open = false;
    int presses = 0;
    std::uint64_t openTick = 0;
    std::uint64_t pressTick = 0;
};

inline void NoteOpen(Dismiss& d, std::uint64_t tick) {
    if (!d.open) {
        d.open = true;
        d.openTick = tick;
    }
}
inline void NoteClosed(Dismiss& d) { d = Dismiss(); }
// The link was lost again while the screen is still up (lost/back flap): the next "back" starts with a fresh press budget.
// The menu itself never closed, so open / openTick stay.
inline void NoteWanted(Dismiss& d) {
    d.presses = 0;
    d.pressTick = 0;
}
inline void NotePress(Dismiss& d, std::uint64_t tick) {
    ++d.presses;
    d.pressTick = tick;
}

inline Act Decide(const Config& c, const Dismiss& d, std::uint64_t tick, bool canPress, bool choiceMade) {
    if (!d.open || !canPress || choiceMade) return Act::None;
    if (d.presses >= c.pressLimit) return Act::None;
    if (d.presses == 0) return tick - d.openTick >= c.settleTicks ? Act::Press : Act::None;
    return tick - d.pressTick >= c.repeatTicks ? Act::Press : Act::None;
}

// Why Decide() says None (for the rate-limited gate log; None = it would press).
enum class Gate { None, NotOpen, NoPad, ChoiceMade, PressLimit, Settling, Repeating };
inline Gate BlockedBy(const Config& c, const Dismiss& d, std::uint64_t tick, bool canPress, bool choiceMade) {
    if (!d.open) return Gate::NotOpen;
    if (!canPress) return Gate::NoPad;
    if (choiceMade) return Gate::ChoiceMade;
    if (d.presses >= c.pressLimit) return Gate::PressLimit;
    if (d.presses == 0) return tick - d.openTick >= c.settleTicks ? Gate::None : Gate::Settling;
    return tick - d.pressTick >= c.repeatTicks ? Gate::None : Gate::Repeating;
}
inline const char* GateName(Gate g) {
    switch (g) {
        case Gate::None: return "none (would press)";
        case Gate::NotOpen: return "menu byte never seen as our list (s_sawOpen / NoteOpen)";
        case Gate::NoPad: return "no pad injection (s_canPress)";
        case Gate::ChoiceMade: return "a choice was already made (s_picked)";
        case Gate::PressLimit: return "press limit reached";
        case Gate::Settling: return "settling after open";
        case Gate::Repeating: return "waiting for the next repeat";
    }
    return "?";
}

// Log lines are rate limited: presses 1, 3, 6 and the last one (12).
inline bool LogThisPress(int pressNo) { return pressNo == 1 || pressNo == 3 || pressNo == 6 || pressNo == 12; }

}  // namespace kh2coop::link_menu_rules
