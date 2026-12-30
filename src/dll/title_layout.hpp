#pragma once
// The title screen's ONLINE button, as data: takes the game's loaded title.2ld layout (the "LAYD" part) and returns a copy
// with a second button next to GAME SETTINGS (see title_button.cpp, tools/title_button.py). No Windows or game calls here,
// so tools/test_title_layout.cpp can run it against the game's files.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kh2coop {

struct OnlineButtonArt {
    // The button's picture on the 256x256 UV sheet of title texture 8 (tools/title_button.py STRIP_*; 4 HD pixels per unit).
    int u = 12, v = 162, width = 116, height = 22;
    // Where the button sits in the title layout (tools/title_button.py BUTTON_X / BUTTON_Y); GAME SETTINGS is at 344, 14. The
    // title shows layout x from about -86 to 590: the strip starts off the left edge, its picture 8 units inside it.
    int x = -90, y = 14;
};

// `layd` points at the game's loaded layout, of which `available` bytes may be read. On success `out` holds the new layout
// (about 1 KB larger: one sprite, its part and group, five animations, three animation groups and one layout entry beside
// each GAME SETTINGS entry, so it appears and fades exactly when GAME SETTINGS does). On failure `why` says what differed
// (a layout that is not the title's is the usual, quiet case).
bool BuildTitleLayoutWithButton(const std::uint8_t* layd, std::size_t available, const OnlineButtonArt& art,
                                std::vector<std::uint8_t>& out, std::string& why);

}  // namespace kh2coop
