// The game's own button pictures inside a line of our text ("[L1] or [R1] switches"). In the game's texts they are code
// 0x09 and a number, and these numbers follow the player's device by themselves: keyboard, Xbox or PlayStation (the game's
// own lines use them the same way, "Use [L1][R1] to scroll up and down.").
#pragma once
#include <cstdint>
#include <cstring>

namespace kh2coop {

constexpr std::uint8_t kButtonSignByte = 0x09;

// The number of the button named at `text` ("[L1]"), its word's length in `length`; 0 when no button is named there.
inline std::uint8_t ButtonSignAt(const char* text, unsigned& length) {
    static constexpr struct { const char* word; std::uint8_t number; } kSigns[] = {
        {"[Confirm]", 218}, {"[Back]", 219}, {"[Triangle]", 223}, {"[L1]", 224}, {"[R1]", 225}};
    if (*text != '[') return 0;
    for (const auto& s : kSigns) {
        length = static_cast<unsigned>(std::strlen(s.word));
        if (!std::strncmp(text, s.word, length)) return s.number;
    }
    return 0;
}

}  // namespace kh2coop
