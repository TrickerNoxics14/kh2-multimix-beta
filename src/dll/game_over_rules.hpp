// What the party does around a Game Over (game_over.cpp, stock_sync.cpp).
// Pure rules, no game access: built and run by tools/test_game_over_rules.cpp.
#pragma once

#include <cstdint>

namespace kh2coop::game_over {

// ---- the host's picks, as a friend counts them

enum class Pick { Old, NotOurs, Use };

// `seen` is the newest pick number heard. A friend that joined late takes none but the host's first. A host that restarted
// counts from 0 again: the caller zeroes `seen` then.
inline Pick TakePick(std::uint32_t& seen, std::uint32_t epoch) {
    if (epoch <= seen) return Pick::Old;
    const bool ours = seen != 0 || epoch == 1;
    seen = epoch;
    return ours ? Pick::Use : Pick::NotOurs;
}

// ---- the host's Load

// The list opening is only a look: the host may back out and pick Continue (the caller zeroes `opened` then). True once,
// when the Game Over screen goes after the list was open: the load has started.
inline bool StepHostLoad(bool& opened, bool screenUp, bool listUp) {
    if (screenUp) {
        opened = opened || listUp;
        return false;
    }
    const bool started = opened;
    opened = false;
    return started;
}

// ---- a friend alone at Game Over

constexpr std::uint64_t kAloneFrames = 10 * 60;

// Press Continue for a locked friend when no choice is coming: the host shows no list and stands in its own game, or
// is at its title, where its HP says nothing. (A host that is down, dead, loading its save or out as somebody's Mickey
// may still choose: we wait.)
inline bool ContinueAlone(bool locked, bool havePick, bool leavingForTitle, bool hostAtMenu, bool hostUp, bool theirMickey,
                          std::uint64_t waitedFrames, bool hostAtTitle = false) {
    return locked && !havePick && !leavingForTitle && !hostAtMenu && (hostAtTitle || (hostUp && !theirMickey)) &&
           waitedFrames >= kAloneFrames;
}

// The host went silent: the friend's locked buttons come back, also after a press that did not close the list.
inline bool GiveButtonsBack(bool locked, bool havePick, bool leavingForTitle, bool hostAlive) {
    return locked && !havePick && !leavingForTitle && !hostAlive;
}

// ---- the white screen without choices (mickey_sync.cpp)

constexpr std::uint32_t kWinnerUpMs = 5000;

// The Mickey player stands and has no Game Over, so he never gets the choices: true once that has lasted kWinnerUpMs.
// `upSince` is zeroed by the caller at each Game Over.
inline bool StepWinnerUp(std::uint32_t& upSince, bool noGameOverThere, bool poseKnown, bool downed, int hp,
                         std::uint32_t nowMs) {
    if (!noGameOverThere || !poseKnown || downed || hp <= 0) {
        upSince = 0;
        return false;
    }
    if (upSince == 0) upSince = nowMs;
    return nowMs - upSince >= kWinnerUpMs;
}

// ---- the shared stock after a Game Over

// Continue may put each game's counts back to the room's entry, so what changed across it is nobody's use or gain. The
// stock is left alone until the game has been calm for a moment, then starts over from the host's table.
constexpr unsigned kSettleFrames = 60;

// Tinker Bell's revival runs in the same screen, but nothing is lost there: from its first moment, when our HP is still 0, to
// its end it is no Game Over.
struct LostScreen {
    bool hers = false;
    bool Up(bool screenUp, bool tinkerBellComes) {
        hers = screenUp && (hers || tinkerBellComes);
        return screenUp && !hers;
    }
};

struct StockHold {
    bool armed = false;
    unsigned calm = 0;
};
enum class Stock { Run, Wait, StartOver };

inline Stock StepStock(StockHold& h, bool saveLoaded, bool gameOverUp, bool calm) {
    if (!saveLoaded) {  // the title: the next save starts over by itself
        h = StockHold{};
        return Stock::Run;
    }
    if (gameOverUp) {
        h = StockHold{true, 0};
        return Stock::Wait;
    }
    if (!h.armed) return Stock::Run;
    h.calm = calm ? h.calm + 1 : 0;
    if (h.calm < kSettleFrames) return Stock::Wait;
    h = StockHold{};
    return Stock::StartOver;
}

}  // namespace kh2coop::game_over
