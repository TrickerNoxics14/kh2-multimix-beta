#pragma once
// Name tags (optional): each other player's name above their Sora, in that player's color, drawn with the game's own text
// routine. NAME_TAGS in kh2coop_player.ini (0 = off, 1 = on, empty = kNameTagsDefault), each player decides for their own
// screen. See name_tags.cpp.

#include <cstdint>

namespace kh2coop {

#ifdef KH2COOP_BETA
constexpr int kNameTagsDefault = 1;  // new players tell each other apart at once
#else
constexpr int kNameTagsDefault = 0;
#endif

void NameTagsInit();                              // from the world sync init
void NameTagsFrame();                             // each co-op frame (game thread)
void NameTagsOnPacket(const char* buf, int n);    // a "KH2n" packet: another player's name
// A player's name as the tags show it (NAME, the Steam name, else "Player N"), plain ASCII; our own id gives our name.
void NameTagsPlayerName(unsigned playerId, char* out, int size);
// Our own name only when it has letters the menu font can show (false, out empty: a Japanese, Arabic or emoji-only
// name has none: no "Player N" stand-in). The "Name in Menus" option (link_menu.cpp) shows it instead of Sora.
bool NameTagsOwnRealName(char* out, int size);
std::uint32_t NameTagsPlayerColor(unsigned playerId);  // that player's text color (the lock-on colors, A B G R)

// Screen text for the other co-op modules: a line in the game's font, kept until it is changed or cleared, drawn in
// the game's own text pass (like the tags) and never while a menu is open; menuTextY: only while one is, right after
// the menu's own text at about (x, menuTextY), centered as that text is (the ready menu's tags); kScreenTextAlways: with a
// menu or without, and also where the game draws no text of its own (a scene). Call from the co-op frame (game thread).
// x, y are the game's 2D UI space (the space the tags are projected into: 512 x 416, centre x 256, widened to the
// window's shape, as measured); align 0 = from x to the right, 2 = centred
// on x; color A B G R with alpha 0x80 = opaque. Letters, digits, space and . - / ! ? , : ( ) ' only (others are left out).
// kScreenTextByCaller: laid out each frame, drawn only by ScreenTextDrawNow (a sprite of ours that has the text on it).
// kScreenTextOverFade: like kScreenTextAlways, but over a screen that has faded to white or black.
// Slots: 0-3 spectate (downed.cpp); 40-45 the ready menu (ready_menu.cpp); 46, 47 the votes (party_vote.cpp); 48 Mickey's white screen (mickey_sync.cpp).
constexpr int kScreenTextSlots = 64;
constexpr int kScreenTextAlways = -1;
constexpr int kScreenTextByCaller = -2;
constexpr int kScreenTextOverFade = -3;
void ScreenTextSet(int slot, const char* plain, int x, int y, std::uint32_t color, int size = 0x18, int align = 2,
                   int menuTextY = 0);
void ScreenTextClear(int first, int count = 1);
// A line on a drawing of our own, laid out once and drawn in its sprite's draw, by its top left (align 0), its right end
// (1) or its middle (2). The layout keeps pointers into the line: it stays where it was made. Title screen too.
struct ScreenTextLine {
    alignas(16) std::uint8_t layout[0x100];
    std::uint8_t text[72];
    int x, y;
    std::uint32_t color;
};
float ScreenTextMake(ScreenTextLine& line, const char* plain, int size, int align);  // how wide it is; 0: nothing to draw
void ScreenTextDraw(ScreenTextLine& line);
bool ScreenTextDrawOver(ScreenTextLine* lines, int count, std::uint32_t edge);  // after a 2D list, with a dark edge around the letters
void ScreenTextDrawNow(int slot);  // in a 2D sprite's draw: a kScreenTextByCaller line, on top of what was drawn so far

}  // namespace kh2coop
