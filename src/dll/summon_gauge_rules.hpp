#pragma once
// The summoner's time bar on the friends' screens: how it goes over the link and into the game's own gauge
// (summon_gauge.cpp; tools/test_summon_gauge_rules.cpp). No game calls here.

#include <cstdint>

namespace kh2coop::summon_gauge {

// What the gauge under our ring shows: the game's byte at stat block +0x1AF.
enum Mode : std::uint8_t { kNothing = 0, kDrivePoints = 1, kFormTime = 2, kSummonTime = 3, kHidden = 4 };

struct Bar {
    std::uint8_t bars = 0;   // the bar's length in the number the gauge shows; 0 = no summon time runs
    std::uint16_t left = 0;  // the share of the whole bar that is left, 65535 = all of it
};

inline constexpr int kMostBars = 9;           // the gauge has one digit
inline constexpr float kFramesPerBar = 1000;  // the gauge only looks at shares, so any length will do

// The summoner's own bar for the packet.
inline Bar Pack(std::uint8_t mode, std::uint8_t bars, float now, float full) {
    if (mode != kSummonTime || bars == 0 || bars > kMostBars || !(full > 0) || !(now >= 0)) return {};
    const float share = now >= full ? 1.0f : now / full;
    return {bars, static_cast<std::uint16_t>(share * 65535.0f + 0.5f)};
}

// Our gauge shows a friend's summon time in place of our Drive points; the time of our own form stays.
inline bool Borrows(std::uint8_t ownMode, const Bar& friends) {
    return ownMode == kDrivePoints && friends.bars != 0 && friends.bars <= kMostBars;
}

inline float FullOf(const Bar& bar) { return bar.bars * kFramesPerBar; }
inline float NowOf(const Bar& bar) { return FullOf(bar) * bar.left / 65535.0f; }

}  // namespace kh2coop::summon_gauge
