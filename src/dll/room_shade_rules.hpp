// The light a Limit darkens the room with, as the friends' games get it: the rules without game (tools/test_room_shade_rules.cpp).
//
// The game's Limit makes one light over the room's own (exe+0x3D81FE) and its script colors it, or makes one more. strength runs from 0 to 1 by
// `step` a frame; a step below 0 means it is on its way out.
#pragma once
#include <cstdint>

namespace kh2coop::room_shade {

constexpr std::uint32_t kNone = 0x80808080;  // 0x80 in every channel leaves the picture as it is
constexpr int kMostFrames = 120;

struct Shade {
    std::uint32_t color = kNone;
    std::uint8_t frames = 0;  // to full strength
    constexpr bool Dark() const { return color != kNone; }
};

// What to tell the others about our Limit's light. `before` = what we told them last: once the light stands, its step is gone.
constexpr Shade Of(std::uint32_t color, float strength, float step, const Shade& before) {
    if (color == kNone || !(strength >= 0.0f && strength <= 1.0f) || !(step >= 0.0f)) return {};
    if (color == before.color) return before;
    const float frames = step > 0.0f ? 1.0f / step : 1.0f;
    return {color, static_cast<std::uint8_t>(frames < 1.0f ? 1.0f : frames > kMostFrames ? static_cast<float>(kMostFrames) : frames + 0.5f)};
}

// The lights our Limit's script made itself (Trinity Limit): those in use that were not there before it. One bit a light of the 32.
constexpr std::uint32_t MadeByLimit(std::uint32_t& before, std::uint32_t used, bool limit) {
    before = limit ? before & used : used;
    return used & ~before;
}

}  // namespace kh2coop::room_shade
