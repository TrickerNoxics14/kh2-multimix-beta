// Which menus the field may run behind, and how each of their pages is closed when a fight begins (docs/LIVE_MENU.md).
// Pure: tested by tools/test_live_menu_rules.cpp.
#pragma once

#include <cstdint>

namespace kh2coop::live_menu {

enum class Screen : std::uint8_t { kNone, kBetween, kMain, kJournal, kList, kSave, kShop, kScene };  // kScene: Continue / Skip Scene

// What closes a page. The game's pages differ: six windows of the main menu refuse Start with an error sound, some read the
// pad and no list, and one (help) reads nothing but its own two buttons.
enum class Press : std::uint8_t {
    kPlayers,   // leave the player's own press: a save file is being checked or written
    kNothing,   // swallow it: the page moves on by itself
    kStart, kBack,
    kPadStart,            // Start in the list and on the pad: many pages of the Journal read only the pad
    kCloseFlag,           // the menu's closing flag, which its other pages set themselves
    kShopLeaves,          // the shop's own way out of every page (it takes it before a soft reset)
};

// menuId exe+0x7435D0, page exe+0x744A50 (the page that menu 10 hosts; -1 while it changes).
constexpr Screen ScreenOf(int menuId, int hosted) {
    if (menuId == 1) return Screen::kSave;
    if (menuId == 5) return Screen::kShop;  // synthesis too
    if (menuId != 10) return Screen::kNone;
    if (hosted == -1) return Screen::kBetween;
    if (hosted == 0) return Screen::kMain;
    if (hosted == 2) return Screen::kJournal;
    return hosted >= 0x64 && hosted <= 0x6E ? Screen::kList : Screen::kNone;  // the worlds' lists: the Colosseum's cups, ...
}

constexpr Press PressFor(Screen screen, int page) {
    switch (screen) {
        case Screen::kMain:
            switch (page) {
                case 0x03: case 0x04: case 0x0D: case 0x0E: case 0x15: case 0x1C: return Press::kBack;
                case 0x25: return Press::kCloseFlag;
                default: return Press::kStart;
            }
        case Screen::kJournal:
            switch (page) {
                case 0x11: case 0x14: case 0x17: return Press::kBack;
                case 0x20: return Press::kCloseFlag;
                default: return Press::kPadStart;
            }
        case Screen::kList: return Press::kBack;  // from "enter?" back to the list, from the list out
        case Screen::kSave:
            switch (page) {
                case 0x00: case 0x0C: return Press::kStart;
                case 0x05: case 0x07: case 0x0A: case 0x13: case 0x16: case 0x19: return Press::kBack;
                default: return Press::kPlayers;
            }
        case Screen::kShop:
            switch (page) {  // 0x12-0x16: the result of a synthesis; leaving early would lose the item
                case 0x12: case 0x13: case 0x14: case 0x16: return Press::kBack;
                case 0x15: return Press::kNothing;
                default: return Press::kShopLeaves;
            }
        default: return Press::kPlayers;
    }
}

// A page that did not take its press. The Journal frees all it has once its closing flag is set, from any page.
constexpr Press PressWhenLate(Screen screen, Press press) { return screen == Screen::kJournal ? Press::kCloseFlag : press; }
constexpr unsigned kLateMs = 1000;

// A save file must hold one moment: the field stands still while it is checked and written.
constexpr bool FieldMayRun(Screen screen, int page) {
    if (screen == Screen::kNone || screen == Screen::kBetween) return false;
    return screen != Screen::kSave || PressFor(screen, page) != Press::kPlayers;
}

}  // namespace kh2coop::live_menu
