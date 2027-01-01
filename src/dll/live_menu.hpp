// The game keeps running behind our menu, shop, save screen and the worlds' lists while other players are here (live_menu.cpp, docs/LIVE_MENU.md).
// KH2COOP_LIVE_MENU=0 switches it off: a menu then stops our game, as when playing alone.
#pragma once

#include <cstdint>

namespace kh2coop {

void LiveMenuInit();            // from ConnectionInit, with the other hooks
void LiveMenuFrame(bool coop);  // first in the mod's frame: decides whether the field runs behind our menu this frame
bool LiveMenuRuns();            // the field takes a step behind our menu this frame (false: no menu, or it waits)
bool LiveMenuStepping();       // inside that step: what the game never does behind a menu can wait (limit_sync.cpp)
bool LiveMenuOn();              // the same, a short wait (the menu's files load) counted as running
bool LiveMenuBehindScenes();    // Start in a story scene opens the small menu and the scene plays on
bool LiveMenuInScene();         // that menu is up now
bool LiveMenuHidesList(std::uintptr_t task);  // a 2D list about to be drawn (name_tags.cpp): true when it was the field's
                                              // behind our menu: its pictures are dropped, no fight display there
int LiveMenuEvent(int event);   // the list input of every menu goes through here (native_config.cpp): Start while we close it

int MainMenuCloseEvent();       // what closes the full menu from the page it shows, for its list input (ready_menu.cpp)

// While one of these lives, the game's shared values are as in the field, so the mod may start motions and effects behind
// our menu. Nothing when no menu runs live. Game thread, inside one call.
class LiveMenuField {
public:
    LiveMenuField();
    ~LiveMenuField();
    LiveMenuField(const LiveMenuField&) = delete;
    LiveMenuField& operator=(const LiveMenuField&) = delete;

private:
    std::uintptr_t modeState_;  // the state word of the menu's mode, set aside (0: nothing to put back)
};

}  // namespace kh2coop
