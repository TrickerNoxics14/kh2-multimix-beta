#pragma once
// Which physical XInput pad the game's vibration goes to (XInputSetState redirected as XInputGetState is: kh2coop.cpp).

namespace kh2coop::pad_seat {

// `seatSlot`: the XInput slot this game reads (0-3), -1 = every pad. `keyboard`: this game reads no pad at all.
// `asked`: the controller index the game names; a game with one seat only knows its pad as controller 0.
// Returns the XInput index to shake, or -1 for none.
constexpr int RumbleSlot(int seatSlot, bool keyboard, unsigned asked) {
    if (keyboard) return -1;
    if (seatSlot < 0) return static_cast<int>(asked);
    return asked == 0 ? seatSlot : -1;
}

}  // namespace kh2coop::pad_seat
