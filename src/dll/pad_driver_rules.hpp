// The answer of the Xbox pad driver (pad_driver.cpp), stand-alone.
#pragma once
#include <cstdint>
#include <cstring>

namespace kh2coop::pad_driver {

constexpr int kAnswerSize = 29;    // IOCTL_XUSB_GET_STATE, version 1.1

struct Pad {
    std::uint32_t packet;
    std::uint16_t buttons;
    std::uint8_t lt, rt;
    std::int16_t lx, ly, rx, ry;    // the last 12 bytes: XINPUT_GAMEPAD as it is
};

// False: too short, or no pad behind the receiver.
inline bool ReadAnswer(const std::uint8_t* b, int n, Pad& out) {
    if (n < kAnswerSize || b[2] != 1) return false;
    std::memcpy(&out.packet, b + 5, 4);
    std::memcpy(&out.buttons, b + 11, 2);
    out.lt = b[13];
    out.rt = b[14];
    std::memcpy(&out.lx, b + 15, 8);
    return true;
}

constexpr std::uint16_t kGuide = 0x0400;    // XInputGetState leaves it out too

// Somebody holds this pad: a button, a trigger, or a stick pushed further than a worn one drifts.
constexpr bool InHand(const Pad& p) {
    constexpr int kStick = 12000, kTrigger = 30;
    const auto pushed = [](int v) { return v > kStick || v < -kStick; };
    return (p.buttons & ~kGuide) != 0 || p.lt > kTrigger || p.rt > kTrigger || pushed(p.lx) || pushed(p.ly) || pushed(p.rx) || pushed(p.ry);
}

// XInput says "no pad" for a moment while Steam sets one up: only a lasting one counts.
constexpr std::uint64_t kGoneMs = 1000;
struct Gone {
    std::uint64_t since = 0;
    bool Lasts(bool gone, std::uint64_t now) {
        if (!gone) since = 0;
        else if (since == 0) since = now;
        return gone && now - since >= kGoneMs;
    }
};

}  // namespace kh2coop::pad_driver
