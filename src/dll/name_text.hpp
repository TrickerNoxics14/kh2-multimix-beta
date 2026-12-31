#pragma once
// The player's name in the game's menu font codes (the "Name in Menus" option shows the player's own name instead of
// Sora / Roxas / Riku). Pure helpers with no game access.

#include <cstddef>
#include <cstdint>

namespace kh2coop {

// Writes `utf8` as the game's font codes to `out` (0-terminated, at most cap-1 codes) and returns how many codes it
// wrote. Keeps letters, digits and . ! ? : ' (the menu font's codes); a run of spaces becomes one space; every other
// character, and every UTF-8 multibyte character, is dropped whole (it does not make a space); leading and trailing
// spaces are trimmed. Stops after `maxLetters` codes (0 = no limit), trimming a space the cut leaves at the end.
// 0 = nothing showable.
std::size_t EncodeMenuName(const char* utf8, std::uint8_t* out, std::size_t cap, std::size_t maxLetters);

// How many characters (code points) the name has: the `original` MenuNameUsable compares with.
std::size_t CountNameCharacters(const char* utf8);

// True when the encoded name is worth showing: at least 2 codes and at least half of the name's characters survived
// (a name that is mostly emoji or Cyrillic shows the character's own name instead of a stub).
bool MenuNameUsable(std::size_t showable, std::size_t original);

// The width of one font code in pixels of the 576p menu render (measured: ten W = 178 px, 'ABCDEFGHIJ' = 129,
// 'MEBD Test7' = 131). Estimated from the code's class and rounded UP, W the widest: a name that fits by this count
// fits on screen. Unknown codes count as a wide capital.
std::size_t MenuNameCodeWidth(std::uint8_t code);

// The width of a 0-terminated run of codes.
std::size_t MenuNameWidth(const std::uint8_t* codes);

// The room a name has in the narrowest window that is not listed in name_rooms.hpp (the left-hand lists beside the
// stat column: 'LV' of the Status screen starts 165 px after the name does; 150 keeps a margin: ten W are 178 px and touched
// 'LV' at 9 letters).
inline constexpr std::size_t kMenuNameWidth = 150;

// Cuts the 0-terminated codes in place to the longest prefix no wider than `maxWidth`, dropping a space the cut leaves at
// the end. Returns the new length.
std::size_t FitMenuNameWidth(std::uint8_t* codes, std::size_t maxWidth);

// The codes as plain text for the log (the inverse of the encoding: letters, digits, space, . ! ? : '; any other code is '#').
// Writes at most cap-1 characters and a terminator; returns how many.
std::size_t MenuNameToText(const std::uint8_t* codes, char* out, std::size_t cap);

// The name as codes cut to `maxLetters` codes (0 = no limit) and `maxWidth` pixels (0 = no limit): EncodeMenuName then
// FitMenuNameWidth, except that a name ending in ' <1-2 digits>' (the second game on a PC is '<first name> 2', name_tags.cpp)
// keeps that ending: 'LongerName 2' in 10 letters is 'LongerNa 2', never 'LongerName', which looked the same as the
// first game's name. Returns the number of codes written.
std::size_t CutMenuName(const char* utf8, std::uint8_t* out, std::size_t cap, std::size_t maxLetters, std::size_t maxWidth);

// A name tag only over a player who is here and drawn: elsewhere or loading, its copy is hidden or idle where it
// last stood; in the host's own scene the copy is hidden while the host still reports our room.
inline bool NameTagShown(bool hasActor, std::uint8_t world, std::uint8_t room, std::uint8_t ourWorld, std::uint8_t ourRoom,
                         bool copyHidden) {
    return !copyHidden && hasActor && world == ourWorld && room == ourRoom;
}

// How much of a tag shows (0 to 1) so far from the camera, in world units. Right in front of it a tag is in the way of
// the fight and everybody sees who that is: only a hint of it. Far away it fades a little, so that a room full of
// players stays quiet. The camera is about 420 behind our own Sora.
constexpr float kTagNear = 350.0f, kTagClear = 1100.0f, kTagFar = 3000.0f, kTagGone = 7000.0f;
constexpr float kTagNearShown = 0.2f, kTagFarShown = 0.5f;
constexpr float NameTagPart(float distance) {
    const auto rise = [](float t) { return t <= 0 ? 0.0f : t >= 1 ? 1.0f : t * t * (3 - 2 * t); };
    return distance < kTagFar ? kTagNearShown + (1 - kTagNearShown) * rise((distance - kTagNear) / (kTagClear - kTagNear))
                              : 1 - (1 - kTagFarShown) * rise((distance - kTagFar) / (kTagGone - kTagFar));
}

}  // namespace kh2coop
